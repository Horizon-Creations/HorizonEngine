#include "Backends/Metal/MetalLandscape.h"

#include <HorizonRendering/LandscapeShaderSource.h>

#import <Metal/Metal.h>
#include <TargetConditionals.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace HE;

namespace
{
// The C++ mirror of LsGlobals / LsPatch in kLandscapeMSL. Every member is 16-byte aligned in both languages (float4x4, float4, int4).
struct alignas(16) Globals
{
	float   viewProj[16];
	float   cameraRel[4];
	float   world[4];
	float   heightInfo[4];
	float   origin[4];
	int32_t tile[4];
	int32_t heightRect[8][4];
	int32_t coarseGrid[16][4];
	float   layerColor[12][4];
	float   sunDir[4];
	float   sunColor[4];
	float   ambient[4];
	float   texMaps[4];
	float   tex[4];
	float   aux0[16];
	float   aux1[16];
};
struct alignas(16) PatchData
{
	int32_t patch[4];
	float   patchPos[4];
	float   morph[4];
};
static_assert(sizeof(Globals) == 64 + 4 * 16 + 16 + 8 * 16 + 16 * 16 + 12 * 16 + 5 * 16 + 2 * 64, "LsGlobals: the MSL struct and this one have to be the same size");
static_assert(sizeof(PatchData) == 48, "LsPatch: the MSL struct and this one have to be the same size");

constexpr NSUInteger kBuf = 20, kPatchBuf = 21;      // constant buffers (vertex: 20, 21; fragment: 20)
constexpr NSUInteger kTex = 20;                       // first texture index (vertex: 20-22; fragment: 20-30, 27-29 = the albedo, normal and mask arrays, 30 = the baked far image)
} // namespace

struct MetalLandscape::Impl
{
	id<MTLDevice> device = nil;
	id<MTLRenderPipelineState> pipeline = nil;
	id<MTLDepthStencilState> depth = nil;
	id<MTLBuffer> indices = nil, skirtIndices = nil;
	id<MTLTexture> tileHeights = nil, slotTable = nil, coarseHeights = nil;
	id<MTLTexture> weights[3] = { nil, nil, nil };
	id<MTLTexture> coarseWeights[3] = { nil, nil, nil };
	id<MTLTexture> farAlbedo = nil;   // the baked far image (sRGB8 + A, mipped), fragment texture 30; nil = the world has none
	id<MTLTexture> noArray = nil;   // bound at 27 when there is no albedo array: the shader does not read it, Metal wants something there
	std::shared_ptr<const LandscapeRenderStatic> world;
	uint64_t coarseRevision = 0;   // the coarse world's state the images hold
	Stats stats;
	bool ok = false;

	void destroyImages()
	{
		tileHeights = slotTable = coarseHeights = farAlbedo = nil;
		for (int i = 0; i < 3; ++i) weights[i] = coarseWeights[i] = nil;
		indices = skirtIndices = nil;
		world.reset();
	}

	MTLStorageMode storage() const
	{
#if TARGET_OS_IPHONE   // no Managed mode on iOS, and the memory is unified anyway
		return MTLStorageModeShared;
#else
		return device.hasUnifiedMemory ? MTLStorageModeShared : MTLStorageModeManaged;
#endif
	}

	id<MTLTexture> make2D(MTLPixelFormat fmt, int w, int h, int layers)
	{
		MTLTextureDescriptor* d = [[MTLTextureDescriptor alloc] init];
		d.textureType = layers > 0 ? MTLTextureType2DArray : MTLTextureType2D;
		d.pixelFormat = fmt;
		d.width = static_cast<NSUInteger>(std::max(w, 1));
		d.height = static_cast<NSUInteger>(std::max(h, 1));
		d.arrayLength = static_cast<NSUInteger>(std::max(layers, 1));
		d.mipmapLevelCount = 1;
		d.usage = MTLTextureUsageShaderRead;
		d.storageMode = storage();
		return [device newTextureWithDescriptor:d];
	}
};

MetalLandscape::MetalLandscape() : m_impl(std::make_unique<Impl>()) {}
MetalLandscape::~MetalLandscape() = default;
bool MetalLandscape::ready() const { return m_impl->ok; }
const MetalLandscape::Stats& MetalLandscape::stats() const { return m_impl->stats; }

bool MetalLandscape::init(void* devicePtr, unsigned long colorFormat, unsigned long depthFormat, std::string* error)
{
	Impl& m = *m_impl;
	if (m.ok) return true;
	@autoreleasepool
	{
		m.device = (__bridge id<MTLDevice>)devicePtr;
		if (!m.device) { if (error) *error = "landscape: no MTLDevice"; return false; }
		NSError* err = nil;
		id<MTLLibrary> lib = [m.device newLibraryWithSource:[NSString stringWithUTF8String:glsl::kLandscapeMSL] options:nil error:&err];
		if (!lib)
		{
			if (error) *error = std::string("landscape shader: ") + (err ? [[err localizedDescription] UTF8String] : "unknown");
			return false;
		}
		MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
		pd.vertexFunction = [lib newFunctionWithName:@"vertexMain"];
		pd.fragmentFunction = [lib newFunctionWithName:@"fragmentMain"];
		pd.colorAttachments[0].pixelFormat = static_cast<MTLPixelFormat>(colorFormat);
		pd.depthAttachmentPixelFormat = static_cast<MTLPixelFormat>(depthFormat);
		m.pipeline = [m.device newRenderPipelineStateWithDescriptor:pd error:&err];
		if (!m.pipeline)
		{
			if (error) *error = std::string("landscape pipeline: ") + (err ? [[err localizedDescription] UTF8String] : "unknown");
			return false;
		}
		MTLDepthStencilDescriptor* dd = [[MTLDepthStencilDescriptor alloc] init];
		dd.depthCompareFunction = MTLCompareFunctionGreater;   // the camera passes' reversed-Z (shadow layers keep their own state)
		dd.depthWriteEnabled = YES;
		m.depth = [m.device newDepthStencilStateWithDescriptor:dd];
		m.noArray = m.make2D(MTLPixelFormatRGBA8Unorm, 1, 1, 1);
	}
	m.ok = true;
	return true;
}

void* MetalLandscape::makePassPipeline(const char* vertex, const char* fragment, const unsigned long* colorFormats, int colorCount, unsigned long depthFormat, std::string* error)
{
	Impl& m = *m_impl;
	if (!m.ok) return nullptr;
	@autoreleasepool
	{
		NSError* err = nil;
		id<MTLLibrary> lib = [m.device newLibraryWithSource:[NSString stringWithUTF8String:glsl::kLandscapeMSL] options:nil error:&err];
		MTLRenderPipelineDescriptor* pd = [[MTLRenderPipelineDescriptor alloc] init];
		pd.vertexFunction = [lib newFunctionWithName:[NSString stringWithUTF8String:vertex ? vertex : "vertexMain"]];
		if (fragment) pd.fragmentFunction = [lib newFunctionWithName:[NSString stringWithUTF8String:fragment]];
		for (int i = 0; i < colorCount; ++i) pd.colorAttachments[static_cast<NSUInteger>(i)].pixelFormat = static_cast<MTLPixelFormat>(colorFormats[i]);
		pd.depthAttachmentPixelFormat = static_cast<MTLPixelFormat>(depthFormat);
		id<MTLRenderPipelineState> pso = lib && (!fragment || pd.fragmentFunction) ? [m.device newRenderPipelineStateWithDescriptor:pd error:&err] : nil;
		if (!pso)
		{
			if (error) *error = std::string("landscape pass pipeline: ") + (err ? [[err localizedDescription] UTF8String] : "no such function");
			return nullptr;
		}
		return (void*)CFBridgingRetain(pso);
	}
}

void MetalLandscape::shutdown()
{
	Impl& m = *m_impl;
	m.destroyImages();
	m.pipeline = nil;
	m.depth = nil;
	m.device = nil;
	m.ok = false;
}

void MetalLandscape::encode(void* renderEncoder, const LandscapeRenderFrame& f, const glm::mat4& viewProj, const Shading& shading)
{
	Impl& m = *m_impl;
	m.stats.patches = m.stats.drawCalls = 0;
	if (!m.ok || !f.active || !f.world || !renderEncoder) return;
	const LandscapeRenderStatic& w = *f.world;

	@autoreleasepool
	{
		// The baked far image, when the world has one: the only image of ours that is filtered, with the mip chain the runtime made. Made
		// with the landscape's images, and again whenever the coarse revision says the far data changed (an edit, a window that moved).
		// Always a NEW texture: a frame in flight keeps the one it was encoded with.
		const auto makeFar = [&] {
			m.farAlbedo = nil;
			if (w.farW <= 0 || w.farH <= 0 || w.farMips.empty()) return;
			bool whole = true;
			for (size_t l = 0; l < w.farMips.size(); ++l)
				whole = whole && w.farMips[l].size() == static_cast<size_t>(std::max(1, w.farW >> l)) * static_cast<size_t>(std::max(1, w.farH >> l)) * 4;
			if (!whole) { ++m.stats.rejected; return; }   // a level of the wrong size: drawn from the coarse weights instead
			MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB
			                                                                              width:static_cast<NSUInteger>(w.farW)
			                                                                             height:static_cast<NSUInteger>(w.farH) mipmapped:NO];
			d.mipmapLevelCount = w.farMips.size();
			d.usage = MTLTextureUsageShaderRead;
			d.storageMode = m.storage();
			m.farAlbedo = [m.device newTextureWithDescriptor:d];
			for (size_t l = 0; l < w.farMips.size(); ++l)
			{
				const NSUInteger lw = static_cast<NSUInteger>(std::max(1, w.farW >> l)), lh = static_cast<NSUInteger>(std::max(1, w.farH >> l));
				[m.farAlbedo replaceRegion:MTLRegionMake2D(0, 0, lw, lh) mipmapLevel:l withBytes:w.farMips[l].data() bytesPerRow:lw * 4];
			}
		};

		// ── the images of a landscape that began (or the first frame) ─────────────
		if (m.world != f.world && (!m.world || m.world->generation != w.generation))
		{
			m.destroyImages();
			m.tileHeights = m.make2D(MTLPixelFormatR16Uint, w.heightW, w.heightH, w.slotCapacity);
			for (int p = 0; p < 3; ++p) m.weights[p] = m.make2D(MTLPixelFormatRGBA8Unorm, w.weightW, w.weightH, w.slotCapacity);
			m.slotTable = m.make2D(MTLPixelFormatR16Uint, w.tableWindow, w.tableWindow, 0);
			const std::vector<uint16_t> empty(static_cast<size_t>(w.tableWindow) * static_cast<size_t>(w.tableWindow), 0xFFFF);
			[m.slotTable replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.tableWindow), static_cast<NSUInteger>(w.tableWindow))
			               mipmapLevel:0 withBytes:empty.data() bytesPerRow:static_cast<NSUInteger>(w.tableWindow) * 2];
			m.coarseHeights = m.make2D(MTLPixelFormatR16Uint, w.coarseW, w.coarseH, 0);
			if (w.coarseHeights.size() == static_cast<size_t>(w.coarseW) * static_cast<size_t>(w.coarseH))
				[m.coarseHeights replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.coarseW), static_cast<NSUInteger>(w.coarseH))
				                   mipmapLevel:0 withBytes:w.coarseHeights.data() bytesPerRow:static_cast<NSUInteger>(w.coarseW) * 2];
			else
				++m.stats.rejected;
			for (int p = 0; p < 3; ++p)
			{
				m.coarseWeights[p] = m.make2D(MTLPixelFormatRGBA8Unorm, w.coarseWeightW, w.coarseWeightH, 0);
				const bool have = static_cast<size_t>(p) < w.coarseWeights.size()
				                  && w.coarseWeights[static_cast<size_t>(p)].size() == static_cast<size_t>(w.coarseWeightW) * static_cast<size_t>(w.coarseWeightH) * 4;
				const std::vector<uint8_t> none(have ? 0 : static_cast<size_t>(std::max(w.coarseWeightW, 1)) * static_cast<size_t>(std::max(w.coarseWeightH, 1)) * 4, 0);
				[m.coarseWeights[p] replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(std::max(w.coarseWeightW, 1)), static_cast<NSUInteger>(std::max(w.coarseWeightH, 1)))
				                      mipmapLevel:0 withBytes:(have ? w.coarseWeights[static_cast<size_t>(p)].data() : none.data())
				                      bytesPerRow:static_cast<NSUInteger>(std::max(w.coarseWeightW, 1)) * 4];   // a page the world does not have is zero
			}
			makeFar();
			m.indices =[m.device newBufferWithBytes:w.patchIndices.data() length:w.patchIndices.size() * sizeof(uint16_t) options:MTLResourceStorageModeShared];
			if (!w.skirtIndices.empty())
				m.skirtIndices = [m.device newBufferWithBytes:w.skirtIndices.data() length:w.skirtIndices.size() * sizeof(uint16_t) options:MTLResourceStorageModeShared];
			m.world = f.world;
			m.coarseRevision = w.coarseRevision;
			++m.stats.generations;
		}
		else if (m.coarseRevision != w.coarseRevision)
		{
			// The far data changed and nothing else: an edited tile, or the render window moved (then the coarse images may have another
			// size). New coarse images and a new far image; the tile atlas and the slot table stay exactly as they are, which is the
			// point: the near ground never falls back to the far levels for this. New textures, not new contents: a frame in flight
			// keeps the ones it was encoded with.
			if (w.coarseHeights.size() == static_cast<size_t>(w.coarseW) * static_cast<size_t>(w.coarseH))
				m.coarseHeights = m.make2D(MTLPixelFormatR16Uint, w.coarseW, w.coarseH, 0);
			for (int p = 0; p < 3; ++p)
				if (static_cast<size_t>(p) < w.coarseWeights.size()
				    && w.coarseWeights[static_cast<size_t>(p)].size() == static_cast<size_t>(w.coarseWeightW) * static_cast<size_t>(w.coarseWeightH) * 4)
					m.coarseWeights[p] = m.make2D(MTLPixelFormatRGBA8Unorm, w.coarseWeightW, w.coarseWeightH, 0);
			makeFar();
			m.world = f.world;   // the constants below come from `w` anyway; this lets the previous window's data go
			if (w.coarseHeights.size() == static_cast<size_t>(w.coarseW) * static_cast<size_t>(w.coarseH))
				[m.coarseHeights replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.coarseW), static_cast<NSUInteger>(w.coarseH))
				                   mipmapLevel:0 withBytes:w.coarseHeights.data() bytesPerRow:static_cast<NSUInteger>(w.coarseW) * 2];
			for (int p = 0; p < 3; ++p)
				if (static_cast<size_t>(p) < w.coarseWeights.size()
				    && w.coarseWeights[static_cast<size_t>(p)].size() == static_cast<size_t>(w.coarseWeightW) * static_cast<size_t>(w.coarseWeightH) * 4)
					[m.coarseWeights[p] replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.coarseWeightW), static_cast<NSUInteger>(w.coarseWeightH))
					                      mipmapLevel:0 withBytes:w.coarseWeights[static_cast<size_t>(p)].data()
					                      bytesPerRow:static_cast<NSUInteger>(w.coarseWeightW) * 4];
			m.coarseRevision = w.coarseRevision;
		}

		// ── the frame's uploads, then its table changes ──
		for (const LandscapeRenderUpload& u : f.uploads)
		{
			if (u.slot >= w.slotCapacity || u.heights.size() != static_cast<size_t>(w.heightW) * static_cast<size_t>(w.heightH)) { ++m.stats.rejected; continue; }
			[m.tileHeights replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.heightW), static_cast<NSUInteger>(w.heightH))
			                 mipmapLevel:0 slice:u.slot withBytes:u.heights.data()
			                 bytesPerRow:static_cast<NSUInteger>(w.heightW) * 2 bytesPerImage:static_cast<NSUInteger>(w.heightW) * static_cast<NSUInteger>(w.heightH) * 2];
			for (size_t p = 0; p < u.pages.size() && p < 3; ++p)
			{
				if (u.pages[p].size() != static_cast<size_t>(w.weightW) * static_cast<size_t>(w.weightH) * 4) { ++m.stats.rejected; continue; }
				[m.weights[p] replaceRegion:MTLRegionMake2D(0, 0, static_cast<NSUInteger>(w.weightW), static_cast<NSUInteger>(w.weightH))
				                mipmapLevel:0 slice:u.slot withBytes:u.pages[p].data()
				                bytesPerRow:static_cast<NSUInteger>(w.weightW) * 4 bytesPerImage:static_cast<NSUInteger>(w.weightW) * static_cast<NSUInteger>(w.weightH) * 4];
			}
			++m.stats.uploads;
		}
		for (const LandscapeRenderTableUpdate& t : f.tableUpdates)
		{
			if (t.index >= static_cast<uint32_t>(w.tableWindow) * static_cast<uint32_t>(w.tableWindow)) { ++m.stats.rejected; continue; }
			const uint16_t v = t.slot;
			[m.slotTable replaceRegion:MTLRegionMake2D(t.index % static_cast<uint32_t>(w.tableWindow), t.index / static_cast<uint32_t>(w.tableWindow), 1, 1)
			               mipmapLevel:0 withBytes:&v bytesPerRow:2];
			++m.stats.tableUpdates;
		}
		if (f.patches.empty()) return;

		// ── encode ──
		Globals g{};
		std::memcpy(g.aux0, &shading.aux0[0][0], sizeof(g.aux0));
		std::memcpy(g.aux1, &shading.aux1[0][0], sizeof(g.aux1));
		g.cameraRel[0] = f.cameraRel.x; g.cameraRel[1] = f.cameraRel.y; g.cameraRel[2] = f.cameraRel.z; g.cameraRel[3] = f.slabDistance;
		// The matrix every vertex function multiplies (position - cameraRel) with: the camera's translation goes in here, in
		// double, with the very floats the shader subtracts. Any pass's matrix: cameraRel is only the point the numbers are
		// kept small around (a shadow cascade is given the main camera too).
		{
			const glm::mat4 rel(glm::dmat4(viewProj) * glm::translate(glm::dmat4(1.0), glm::dvec3(g.cameraRel[0], g.cameraRel[1], g.cameraRel[2])));
			std::memcpy(g.viewProj, &rel[0][0], sizeof(g.viewProj));
		}
		g.world[0] = w.worldMaxX; g.world[1] = w.worldMaxZ; g.world[2] = w.tileM; g.world[3] = w.heightScaleM;
		g.heightInfo[0] = w.heightMinM; g.heightInfo[1] = static_cast<float>(w.tilesX); g.heightInfo[2] = static_cast<float>(w.tilesZ); g.heightInfo[3] = static_cast<float>(w.tableWindow);
		g.origin[0] = static_cast<float>(f.origin.x); g.origin[1] = static_cast<float>(f.origin.y); g.origin[2] = static_cast<float>(f.origin.z);
		g.tile[0] = w.hCells; g.tile[1] = w.wTexels; g.tile[2] = w.tileLevels;
		g.tile[3] = m.farAlbedo && !shading.noFarImage ? 1 : 0;   // the material variant's heLsFar (uTile.w): the far image on texture 31 is bound
		for (int l = 0; l < w.heightLevels && l < 8; ++l)
			for (int c = 0; c < 4; ++c) g.heightRect[l][c] = w.heightRect[l][c];
		for (int gi = 0; gi < w.coarseGridCount && gi < 16; ++gi)
			for (int c = 0; c < 4; ++c) g.coarseGrid[gi][c] = w.coarseGrid[gi][c];
		std::memcpy(g.layerColor, w.layerColor, sizeof(g.layerColor));
		g.sunDir[0] = shading.sunDir.x; g.sunDir[1] = shading.sunDir.y; g.sunDir[2] = shading.sunDir.z;
		g.sunColor[0] = shading.sunColor.x; g.sunColor[1] = shading.sunColor.y; g.sunColor[2] = shading.sunColor.z;
		g.ambient[0] = shading.ambient.x; g.ambient[1] = shading.ambient.y; g.ambient[2] = shading.ambient.z;
		// World UVs: a texture tile every `textureMeters` of absolute x/z; the origin's share is a fraction made here in double (see OpenGLLandscape).
		const bool tex = shading.albedoArray != nullptr && !w.albedoArrayPath.empty() && w.textureMeters > 0.0f;
		const double k = tex ? 1.0 / static_cast<double>(w.textureMeters) : 1.0;
		g.texMaps[0] = tex && shading.normalArray && !w.normalArrayPath.empty() ? 1.0f : 0.0f;
		g.texMaps[1] = tex && shading.maskArray && !w.maskArrayPath.empty() ? 1.0f : 0.0f;
		g.texMaps[2] = m.farAlbedo && !shading.noFarImage ? 1.0f : 0.0f;
		g.tex[0] = static_cast<float>(k); g.tex[1] = tex ? 1.0f : 0.0f;
		// uvOrigin, not origin: the absolute floating origin (origin is the render window's, LandscapeRenderFrame.h).
		g.tex[2] = static_cast<float>(f.uvOrigin.x * k - std::floor(f.uvOrigin.x * k)); g.tex[3] = static_cast<float>(f.uvOrigin.z * k - std::floor(f.uvOrigin.z * k));

		id<MTLRenderCommandEncoder> enc = (__bridge id<MTLRenderCommandEncoder>)renderEncoder;
		if (!shading.passKeepsDepthState) [enc setDepthStencilState:m.depth];
		[enc setVertexBytes:&g length:sizeof(g) atIndex:kBuf];
		[enc setFragmentBytes:&g length:sizeof(g) atIndex:kBuf];
		[enc setVertexTexture:m.tileHeights atIndex:kTex + 0];
		[enc setVertexTexture:m.slotTable atIndex:kTex + 1];
		[enc setVertexTexture:m.coarseHeights atIndex:kTex + 2];
		if (shading.passPipeline)
		{
			// Another pass's target (a shadow map layer, the GI pre-pass): the vertex stage's bindings are all it reads. Both sides of
			// the ground, whatever the pass culls for its meshes: a height field has no back.
			[enc setRenderPipelineState:(__bridge id<MTLRenderPipelineState>)shading.passPipeline];
			[enc setCullMode:MTLCullModeNone];
		}
		else if (shading.materialPipeline)
		{
			// A material draws the patches (MaterialShaderLibrary::landscapeVertex / landscapeFragment): the vertex stage reads what
			// kLandscapeMSL's does, where it does; the fragment's weights sit on the slots a material has free, 13 and 25-30
			// (18-24 are the virtual texture's and stay the caller's).
			[enc setRenderPipelineState:(__bridge id<MTLRenderPipelineState>)shading.materialPipeline];
			[enc setFragmentTexture:m.slotTable atIndex:13];
			for (int p = 0; p < 3; ++p)
			{
				[enc setFragmentTexture:m.weights[p] atIndex:25 + static_cast<NSUInteger>(p)];
				[enc setFragmentTexture:m.coarseWeights[p] atIndex:28 + static_cast<NSUInteger>(p)];
			}
			// The far image where the material variant reads it (MaterialShaderLibrary's MSL pin: binding 62 -> texture 31,
			// HE_LS_FAR); uTile.w says whether it is there. Without one any 2D texture, the shader does not read it.
			[enc setFragmentTexture:m.farAlbedo ? m.farAlbedo : m.coarseWeights[0] atIndex:31];
		}
		else
		{
		[enc setRenderPipelineState:m.pipeline];
		[enc setFragmentTexture:m.slotTable atIndex:kTex + 0];
		for (int p = 0; p < 3; ++p)
		{
			[enc setFragmentTexture:m.weights[p] atIndex:kTex + 1 + static_cast<NSUInteger>(p)];
			[enc setFragmentTexture:m.coarseWeights[p] atIndex:kTex + 4 + static_cast<NSUInteger>(p)];
		}
		[enc setFragmentTexture:tex ? (__bridge id<MTLTexture>)shading.albedoArray : m.noArray atIndex:kTex + 7];
		[enc setFragmentTexture:g.texMaps[0] > 0.5f ? (__bridge id<MTLTexture>)shading.normalArray : m.noArray atIndex:kTex + 8];
		[enc setFragmentTexture:g.texMaps[1] > 0.5f ? (__bridge id<MTLTexture>)shading.maskArray : m.noArray atIndex:kTex + 9];
		[enc setFragmentTexture:m.farAlbedo ? m.farAlbedo : m.coarseWeights[0] atIndex:kTex + 10];   // no far image: any 2D texture, the shader does not read it
		}

		const uint32_t total = w.quadrantFirst[3] + w.quadrantCount[3];
		// HE_LANDSCAPE_SKIRTS=0: landscape_gpu_check's control (read each call: the check switches it between two frames).
		const char* skirtEnv = std::getenv("HE_LANDSCAPE_SKIRTS");
		const bool skirts = !(skirtEnv && *skirtEnv == '0');
		for (const LandscapeRenderPatch& p : f.patches)
		{
			PatchData pd{};
			pd.patch[0] = p.level; pd.patch[1] = p.cornerX; pd.patch[2] = p.cornerZ; pd.patch[3] = p.coarse ? 1 : 0;
			pd.patchPos[0] = p.x0; pd.patchPos[1] = p.z0; pd.patchPos[2] = p.size; pd.patchPos[3] = static_cast<float>(p.gridIndex);
			pd.morph[0] = p.morphStart; pd.morph[1] = p.morphEnd;
			[enc setVertexBytes:&pd length:sizeof(pd) atIndex:kPatchBuf];
			if ((p.quadrants & 15) == 15)
			{
				[enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:total indexType:MTLIndexTypeUInt16 indexBuffer:m.indices indexBufferOffset:0];
				++m.stats.drawCalls;
			}
			else
			{
				for (int q = 0; q < 4; ++q)
				{
					if (!(p.quadrants & (1 << q)) || w.quadrantCount[q] == 0) continue;
					[enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:w.quadrantCount[q] indexType:MTLIndexTypeUInt16 indexBuffer:m.indices
					         indexBufferOffset:static_cast<NSUInteger>(w.quadrantFirst[q]) * sizeof(uint16_t)];
					++m.stats.drawCalls;
				}
			}
			// The skirts of a patch that meets a neighbour of another level without the morph (LandscapePatchMesh.h): same
			// quadrants, the index buffer of its own.
			if (p.skirt && m.skirtIndices && skirts)
				for (int q = 0; q < 4; ++q)
				{
					if (!(p.quadrants & (1 << q)) || w.skirtCount[q] == 0) continue;
					[enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:w.skirtCount[q] indexType:MTLIndexTypeUInt16 indexBuffer:m.skirtIndices
					         indexBufferOffset:static_cast<NSUInteger>(w.skirtFirst[q]) * sizeof(uint16_t)];
					++m.stats.drawCalls;
				}
			++m.stats.patches;
		}
	}
}
