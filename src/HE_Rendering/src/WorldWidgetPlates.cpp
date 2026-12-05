#include "HorizonRendering/WorldWidgetPlates.h"
#include "Backends/Software/SoftwareRaster.h"   // buildMipChain
#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include "HorizonRendering/RenderExtractor.h"
#include "HorizonRendering/RenderWorld.h"
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/WorldWidgetSystem.h>
#include <HorizonScene/Components/WorldWidgetComponent.h>
#include <Diagnostics/Log.h>
#include <MaterialGraph/MaterialGraph.h>
#include <Renderer/IRenderer.h>
#ifdef HE_BACKEND_SOFTWARE
#include "Backends/Software/SoftwareRenderer.h"
#endif
#include <Renderer/UIRenderObject.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/WidgetManager.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace HE
{
	namespace
	{
		// One per plate that is, or was, on show. A slot whose widget is gone
		// keeps its texture and material and is handed to the next plate: the
		// renderer's copy is replaced in place, so a game that spawns and
		// despawns a thousand name plates owns as many textures as it ever
		// showed at once.
		struct Plate
		{
			const WidgetManager* owner = nullptr;   // nullptr = free
			int      widgetId = 0;
			HE::UUID texture, material;
			HE::UUID materialLit;                   // made when a component first asks for it
			// The picture's mean colour, and the one materialLit was last told: a ray
			// that hits the plate (GI, traced reflections) gets one colour per
			// object and cannot read the texture.
			glm::vec3 average{ 1.0f }, litAverage{ 1.0f };
			std::vector<UIRenderObject> quads;      // what the texture shows
			uint32_t w = 0, h = 0;
			bool     animated = false;              // a material in it reads the clock
			uint64_t lastUse  = 0;
		};
		std::vector<Plate> s_plates;
		uint64_t           s_tick = 0;
		// A world that was destroyed never says so; its slots come back after this many updates.
		constexpr uint64_t kOrphanTicks = 600;
		// Twice the authored canvas, so a plate the camera walks up to stays
		// sharp, but never a texture larger than this on its long side.
		constexpr float kSupersample = 2.0f;
		constexpr float kMaxSide     = 1024.0f;

		IRenderer* cpuRasterizer(ContentManager& content)
		{
#ifdef HE_BACKEND_SOFTWARE
			// Its own instance, never the one that draws the window: this one
			// only ever rasterizes into memory.
			static std::unique_ptr<SoftwareRenderer> s_cpu;
			if (!s_cpu) { s_cpu = std::make_unique<SoftwareRenderer>(); s_cpu->Initialize(nullptr); }
			s_cpu->SetContentManager(&content);
			return s_cpu.get();
#else
			// An application runtime that carries one GPU backend and nothing else
			// (HE_RUNTIME_FLAVOR app-advanced) has no CPU rasterizer to borrow.
			(void)content;
			static bool s_said = false;
			if (!s_said) { s_said = true; HE_LOG_WARN(Render, "World widgets need the software UI rasterizer, which this runtime does not carry: none are drawn"); }
			return nullptr;
#endif
		}

		// UV -> Texture Sample (the plate's own texture) -> BaseColor, its
		// A -> Opacity; unlit, so a name plate reads the same at noon and at
		// night, and translucent, so the widget's own transparency is the
		// plate's shape. The editor's icon billboards are built the same way
		// (ContentManager's default assets). One shader for every plate: the
		// backends cache a material's pipeline by its source.
		//
		// `lit` is the other plate (WorldWidgetComponent::lit): the same picture as
		// the base colour of a lit surface, cut out by its alpha instead of
		// blended, because only an opaque or masked surface is in the G-buffer
		// that the lights, the shadows and the reflections work from.
		MaterialAsset plateMaterial(const HE::UUID& texture, size_t index, bool lit,
		                            const glm::vec3& average = glm::vec3(1.0f))
		{
			struct Shader { std::string json, frag, gbuf; uint8_t blend = 0, domain = 0; };
			static Shader s_shaders[2];
			Shader& sh = s_shaders[lit ? 1 : 0];
			std::string& s_json = sh.json; std::string& s_frag = sh.frag; std::string& s_gbuf = sh.gbuf;
			uint8_t& s_blend = sh.blend; uint8_t& s_domain = sh.domain;
			if (s_frag.empty())
			{
				HE::MaterialGraph g;
				const int out = g.addNode(HE::MatNodeType::Output);
				g.findNode(out)->p[0] = lit ? 1.0f : 0.0f;
				g.findNode(out)->p[1] = static_cast<float>(lit ? HE::MatBlendMode::Masked : HE::MatBlendMode::Translucent);
				const int uv  = g.addNode(HE::MatNodeType::UV);
				const int smp = g.addNode(HE::MatNodeType::TextureSample);
				// A PROJECT texture (heTexP0), not the material's own slot: bound by UUID
				// below, which is the only kind the backends upload again after
				// InvalidateTexture. The path here only makes the node ask for the slot.
				g.findNode(smp)->s = "mem://WorldWidgetPlate";
				g.connect(uv,  0, smp, 0);   // an unconnected UV pin is the constant (0, 0)
				g.connect(smp, 0, out, HE::kMatOutputBaseColorPin);
				g.connect(smp, 1, out, HE::kMatOutputOpacityPin);
				const HE::MatShaderGen gen = HE::generateFragment(g);
				s_json = HE::materialGraphToJson(g);
				s_frag = gen.glsl; s_gbuf = gen.glslGBuffer;
				s_blend = gen.blendMode; s_domain = gen.domain;
			}
			MaterialAsset mat;
			mat.name                 = (lit ? "WorldWidgetPlateLit" : "WorldWidgetPlate") + std::to_string(index);
			mat.path                 = "mem://" + mat.name + "_material";
			mat.graphTexturePaths    = { "mem://WorldWidgetPlate" + std::to_string(index) + "_tex" };
			mat.graphTextureIds      = { texture };
			mat.doubleSided          = true;   // a sign that keeps its entity's rotation is seen from behind too
			mat.nodeGraphJson        = s_json;
			mat.customShaderFragGlsl = s_frag;
			mat.customShaderGBufGlsl = s_gbuf;
			mat.blendMode            = s_blend;
			mat.domain               = s_domain;
			mat.approxBaseColor[0] = average.r; mat.approxBaseColor[1] = average.g; mat.approxBaseColor[2] = average.b;
			return mat;
		}

		// The mean of what the plate shows, linear, weighted by coverage: the
		// colour of the board as a whole (plateTexture's level 0, straight alpha).
		glm::vec3 averageColour(const TextureAsset& tex)
		{
			static float s_linear[256];
			if (s_linear[255] == 0.0f)
				for (int i = 0; i < 256; ++i) s_linear[i] = std::pow(i / 255.0f, 2.2f);
			double sum[3] = { 0.0, 0.0, 0.0 }, weight = 0.0;
			const size_t count = static_cast<size_t>(tex.width) * tex.height;
			for (size_t i = 0; i < count; ++i)
			{
				const uint8_t* px = tex.data.data() + i * 4;
				const double a = px[3];
				for (int c = 0; c < 3; ++c) sum[c] += s_linear[px[c]] * a;
				weight += a;
			}
			return weight > 0.0 ? glm::vec3(sum[0] / weight, sum[1] / weight, sum[2] / weight) : glm::vec3(1.0f);
		}

		// The rasterizer's picture as the texture a material samples: it blends
		// onto a clear ground, which leaves colour multiplied by coverage, and it
		// writes rows top-down; the Texture Sample node wants straight alpha and
		// v = 0 at the bottom. With its mip chain, so a far plate does not shimmer.
		TextureAsset plateTexture(std::vector<uint8_t>&& topDown, uint32_t w, uint32_t h)
		{
			std::vector<uint8_t> px(topDown.size());
			const size_t row = static_cast<size_t>(w) * 4;
			for (uint32_t y = 0; y < h; ++y)
			{
				const uint8_t* src = topDown.data() + static_cast<size_t>(h - 1 - y) * row;
				uint8_t*       dst = px.data() + static_cast<size_t>(y) * row;
				for (uint32_t x = 0; x < w; ++x, src += 4, dst += 4)
				{
					const uint32_t a = src[3];
					for (int c = 0; c < 3; ++c)
						dst[c] = a ? static_cast<uint8_t>(std::min<uint32_t>(255u, (src[c] * 255u + a / 2) / a)) : 0;
					dst[3] = src[3];
				}
			}
			std::vector<std::vector<std::uint8_t>> mips;
#ifdef HE_BACKEND_SOFTWARE   // without it nothing is ever rasterized, and the symbol is not linked
			HE::sw::buildMipChain(px.data(), static_cast<int>(w), static_cast<int>(h), mips);
#endif

			TextureAsset tex;
			tex.width = w; tex.height = h; tex.channels = 4;
			tex.srgb      = true;   // UI colours are display colours
			tex.mipLevels = static_cast<uint32_t>(1 + mips.size());
			tex.data      = std::move(px);
			for (const auto& level : mips) tex.data.insert(tex.data.end(), level.begin(), level.end());
			return tex;
		}

		Plate& plateFor(const WidgetManager* owner, int widgetId)
		{
			Plate* free = nullptr;
			for (Plate& p : s_plates)
			{
				if (p.owner == owner && p.widgetId == widgetId) return p;
				if (!p.owner && !free) free = &p;
			}
			if (!free) free = &s_plates.emplace_back();
			free->owner = owner; free->widgetId = widgetId;
			free->quads.clear(); free->w = free->h = 0;   // whatever it shows is somebody else's
			return *free;
		}
	}

	void updateWorldWidgetPlates(HorizonWorld& world, ContentManager& content, IRenderer* renderer)
	{
		++s_tick;
		WidgetManager& wm = world.widgets();
		// Only what syncWorldWidgets made: a stale id in a component (the
		// manager was emptied when play stopped) must not draw somebody else's widget.
		const std::vector<int> ours = wm.worldWidgets();
		std::vector<UIRenderObject> quads;
		for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
		{
			c.plateMaterial = {};
			if (c.widgetId == 0 || std::find(ours.begin(), ours.end(), c.widgetId) == ours.end()) continue;
			const HE::UIWidgetTree* tree = wm.tree(c.widgetId);
			if (!tree) continue;
			const float cw = std::max(1.0f, tree->canvasWidth), ch = std::max(1.0f, tree->canvasHeight);
			const float k  = std::min(kSupersample, kMaxSide / std::max(cw, ch));
			const uint32_t w = static_cast<uint32_t>(std::max(1.0f, std::round(cw * k)));
			const uint32_t h = static_cast<uint32_t>(std::max(1.0f, std::round(ch * k)));

			quads.clear();
			wm.extract(WidgetManager::worldWindowOf(c.widgetId), static_cast<float>(w), static_cast<float>(h), quads);
			if (quads.empty()) continue;   // hidden by its own script: no plate

			Plate& p = plateFor(&wm, c.widgetId);
			p.lastUse = s_tick;
			// Another ContentManager (a project switch, a test of its own) knows nothing of this slot.
			if (!(p.texture == HE::UUID{}) && (!content.getTexture(p.texture) || !content.getMaterial(p.material)))
			{ p.texture = p.material = p.materialLit = HE::UUID{}; p.quads.clear(); }
			if (p.animated || p.w != w || p.h != h || p.quads != quads)
			{
				IRenderer* cpu = cpuRasterizer(content);
				std::vector<uint8_t> px;
				bool animated = false;
				if (!cpu || !cpu->RasterizeUI(quads, w, h, glm::vec4(0.0f), px, &animated)) continue;
				TextureAsset tex = plateTexture(std::move(px), w, h);
				p.average = averageColour(tex);
				if (p.texture == HE::UUID{})
				{
					const size_t index = static_cast<size_t>(&p - s_plates.data());
					tex.name = "WorldWidgetPlate" + std::to_string(index);
					tex.path = "mem://" + tex.name + "_tex";
					p.texture  = content.registerTexture(std::move(tex));
					p.material = content.registerMaterial(plateMaterial(p.texture, index, false));
				}
				else
				{
					content.replaceTexture(p.texture, std::move(tex));
					if (renderer) renderer->InvalidateTexture(p.texture);
				}
				p.quads = quads; p.w = w; p.h = h; p.animated = animated;
			}
			if (c.lit)
			{
				const size_t index = static_cast<size_t>(&p - s_plates.data());
				const bool   have  = !(p.materialLit == HE::UUID{}) && content.getMaterial(p.materialLit);
				// Made on first use; told again when the picture changed colour
				// enough to see (a health bar ran empty).
				if (!have || glm::length(p.average - p.litAverage) > 0.02f)
				{
					MaterialAsset mat = plateMaterial(p.texture, index, true, p.average);
					if (have) content.replaceMaterial(p.materialLit, std::move(mat));
					else      p.materialLit = content.registerMaterial(std::move(mat));
					p.litAverage = p.average;
				}
			}
			c.plateMaterial = c.lit ? p.materialLit : p.material;
			c.plateSize     = { cw / std::max(1.0f, c.pixelsPerMetre), ch / std::max(1.0f, c.pixelsPerMetre) };
		}
		for (Plate& p : s_plates)
			if (p.owner && (p.owner == &wm ? p.lastUse != s_tick : p.lastUse + kOrphanTicks < s_tick))
				p.owner = nullptr;
	}

	bool processWorldWidgetPointer(HorizonWorld& world, const PhysicsWorld* physics,
	                               const EditorCameraOverride* editorCam,
	                               float vpWidth, float vpHeight, float mouseX, float mouseY,
	                               bool primaryDown, bool valid, bool secondaryDown, bool worldOnly)
	{
		// No plate, no camera to work out: the common frame costs what it did.
		if (world.widgets().worldWidgets().empty() || vpWidth <= 0.0f || vpHeight <= 0.0f)
			return world.widgets().processPointer(0u, vpWidth, vpHeight, mouseX, mouseY, primaryDown,
			                                      valid && !worldOnly, secondaryDown);
		// The extractor's own camera code, so the ray cannot drift from the picture.
		static RenderExtractor s_camera;
		static RenderWorld     s_view;
		s_camera.extractCameraOnly(world, s_view, vpWidth / vpHeight, editorCam);
		return processPointerWithWorldWidgets(world, physics, s_view.camera.view, s_view.camera.projection,
		                                      vpWidth, vpHeight, mouseX, mouseY, primaryDown, valid, secondaryDown,
		                                      worldOnly);
	}
}
