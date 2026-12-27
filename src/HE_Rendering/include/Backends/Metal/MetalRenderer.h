#pragma once
#include "HorizonRendering/ClusterArena.h"
#include <vector>
#include <cstdint>
#include <memory>
#include <unordered_set>
#include <Renderer/IRenderer.h>
#include <Renderer/GpuPassAccumulator.h>
#include "MetalShaderManager.h"
#include "MetalLandscape.h"   // the world-scale landscape (Thema 326)
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/TemporalAA.h>
#include <HorizonRendering/GeometryPool.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/FoliageGpuCull.h>   // the foliage cull's CPU half (planFoliageCull / expectFoliageCounts)
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/ShadowCache.h>
#include <HorizonRendering/SkinBounds.h>
#include <HorizonRendering/OcclusionCuller.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderGraph.h>
#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/FrameUploadRing.h>
#include <HorizonRendering/GpuScene.h>
#include <HorizonRendering/FogVolume.h>
#include <HorizonRendering/RenderConstants.h> // HE::kShadowMapResolution
#include <HorizonRendering/RvtTableMirror.h>
#include <HorizonRendering/GiBvh.h>
#include <HorizonRendering/GIProbeGrid.h>
#include <Math/AABB.h>
#include <Types/UUID.h>
#include <material/MaterialShaderLibrary.h> // shared cross-backend material shader layer
#include <unordered_map>
#include <atomic>
#include <limits>
#include <memory>
#include <mutex>

// Shared state for Metal GPU timing. Held by shared_ptr so an in-flight
// command-buffer completion handler (which captures a copy) keeps it alive even
// if the renderer is destroyed before the GPU drains — no use-after-free, no
// forced GPU stall on shutdown. `last` is the most recently completed frame's
// GPU stats (whole-frame + per-pass); `gpuTicksToMs` is the CPU/GPU timestamp
// correlation factor, refreshed each captured frame on the main thread.
struct MetalGpuTimerShared
{
	std::mutex                 mutex;
	IRenderer::FrameGpuStats   last;             // newest published frame (any mode)
	std::atomic<double>        gpuTicksToMs{ 0.0 };
	// Detailed-capture (one command buffer per pass) bookkeeping. Its completion
	// handlers call accum.report(); a completed frame is mirrored into `last`.
	GpuPassAccumulator         accum;
};

// One GPU pass timed at its encoder's stage boundaries: timestamp sample at
// `base` (start of vertex) and base+1 (end of fragment), so end-start is the
// pass's GPU duration. Built per captured frame, copied into the completion
// handler. `name` is a static string literal.
struct GpuTimedPair  { const char* name; uint32_t base; };
// One draw-boundary timestamp sampled between draws inside a single render
// encoder (an intra-"Scene" element split). Duration of element i is
// sample[i] - sample[i-1]; the first point is the anchor with no interval.
struct GpuTimedPoint { const char* name; uint32_t slot; };

struct SDL_Window;
struct MaterialShaderVariant; // ContentManager/Assets.h — baked per-backend material shader
struct ParticleShaderVariant; // ContentManager/Assets.h — baked per-backend particle shader
namespace HE { struct ClusterLightBuild; } // HorizonRendering/LightPacking.h
// Per-frame hand-off between the deferred G-buffer pass and the lighting pass
// (defined in MetalRenderer.mm — it carries draw structs built on .mm-local
// types). Lives on EncodeFrame's stack, never across frames.
struct MetalDeferredFrame;
// One collected alpha-blended draw, replayed by EncodeScene's transparency pass
// (also defined in MetalRenderer.mm, same reason). Named here only so the ribbon
// collector below can hand its draws into that same list.
struct TPDraw;

// Passed as the overlay-callback context so ImGui (or any other overlay) can
// encode into the active render pass. All pointers are Objective-C objects
// (__bridge-casted) and only valid for the duration of the callback.
struct MetalOverlayContext
{
	void* commandBuffer;         // id<MTLCommandBuffer>
	void* renderEncoder;         // id<MTLRenderCommandEncoder>
	void* renderPassDescriptor;  // MTLRenderPassDescriptor*
};

// Implementation lives in MetalRenderer.mm (Objective-C++). This header stays
// plain C++ so RendererFactory and the editor can include it from .cpp files.
class MetalRenderer : public IRenderer
{
public:
	MetalRenderer();
	~MetalRenderer() override;

	void Initialize(HE::Window* window) override;
	void Shutdown()                      override;
	void Render()                        override;
	void WaitForFrame()                  override;
	Capabilities GetCapabilities() const override;
	FrameGpuStats GetFrameGpuStats() const override;

	void SetVSync(bool enabled) override;

	void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height) override;
	void  DestroyImGuiTexture(void* handle) override;
	void  SetMoonTexture(const void* rgba8Pixels, int width, int height) override;

	void  SetViewportSize(uint32_t width, uint32_t height) override;
	void* GetViewportTexture() override;
	bool  CaptureViewport(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) override;
	bool  RenderSceneImage(const EditorCameraOverride& camera, uint32_t width, uint32_t height,
	                       std::vector<uint8_t>& rgba) override;
	// Runtime Virtual Texture (Thema 333, docs/rvt-design-2026-11-04.md). The contract is IRenderer.h's, D3D11's the reference.
	// The pool is three BGRA8 texture2d_array (the format of the viewport target a page is drawn into, so the page goes in with
	// a plain blit; BaseColor is read through an sRGB view), the tables one R32Uint mipmapped texture per consumer material.
	bool  CreateRvtPool(uint32_t slots, uint32_t pagePx) override;
	bool  GrowRvtPoolSlots(uint32_t slots) override;
	uint32_t RvtPageRendersInFlight() const override { return m_rvtPagesInFlight->load(); }
	void  DestroyRvtPool() override;
	bool  ReadbackRvtSlot(int layer, uint32_t slot, std::vector<uint8_t>& rgba) override;
	bool  SetRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<std::vector<uint32_t>>& mips) override;
	bool  UpdateRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<const std::vector<uint32_t>*>& mips,
	                         const std::vector<RvtTableRoot>& roots) override;
	bool  ReadbackRvtPageTable(const HE::UUID& consumerMaterial, std::vector<std::vector<uint32_t>>& mips) override;
	void  ReleaseRvtConsumer(const HE::UUID& consumerMaterial) override;
	void  SetRvtTileGround(const HE::UUID& consumerMaterial, const glm::dvec2& minXZ, const glm::dvec2& maxXZ, float nativeNearM) override
	{ m_tileRvtConsumer = consumerMaterial; m_tileRvtMin = minXZ; m_tileRvtMax = maxXZ; m_tileRvtNearM = nativeNearM; }
	void  SetRvtTileGroundFar(const HE::UUID& consumerMaterial, const glm::dvec2& minXZ, const glm::dvec2& maxXZ) override
	{ m_tileRvtFarConsumer = consumerMaterial; m_tileRvtFarMin = minXZ; m_tileRvtFarMax = maxXZ; }
	void  SetSceneVisible(bool visible) override { m_sceneHidden = !visible; }
	bool  m_sceneHidden = false;   // SetSceneVisible: the offscreen viewport is not shown this frame, its scene passes are skipped
	bool  ReadRvtFeedback(std::vector<uint32_t>& keys) override;
	void  InvalidateMaterial(const HE::UUID& materialId) override;
	void  WarmupMaterials(const std::vector<HE::UUID>& materialIds) override;
	void  WarmupMeshes(const std::vector<HE::UUID>& meshIds) override;
	ShaderBuildStatus PumpShaderBuilds() override;
	void* RenderMaterialPreview(ContentManager& cm, const HE::UUID& materialId,
	                            uint32_t size, float yaw, float pitch, float dist,
	                            int shape = 0, const HE::UUID& meshId = HE::UUID{},
	                            float timeSeconds = -1.0f) override;
	void* RenderSkeletalPreview(ContentManager& cm, const HE::UUID& meshId,
	                            const std::vector<glm::mat4>& boneMatrices,
	                            uint32_t width, uint32_t height,
	                            float yaw, float pitch, float dist,
	                            bool showSkeleton = true,
	                            glm::mat4* outViewProj = nullptr) override;
	void* RenderWorldPreview(ContentManager& cm, HorizonWorld& world,
	                         uint32_t width, uint32_t height,
	                         const EditorCameraOverride& camera,
	                         const glm::vec3& origin = glm::vec3(0.0f),
	                         const WorldPreviewEnv& env = {},
	                         glm::mat4* outViewProj = nullptr,
	                         uint32_t slot = 0) override;
	void* RenderParticlePreview(ContentManager& cm, const HE::UUID& meshId, const HE::UUID& materialId,
	                            const std::vector<ParticlePreviewInstance>& particles,
	                            uint32_t size, float yaw, float pitch, float dist) override;
	bool  RenderAssetThumbnail(ContentManager& cm, ThumbnailKind kind, const HE::UUID& assetId,
	                           uint32_t size, std::vector<uint8_t>& outRgba8) override;
	bool  RenderParticleThumbnail(ContentManager& cm, const HE::UUID& materialId,
	                              const std::vector<ParticlePreviewInstance>& particles,
	                              uint32_t size, std::vector<uint8_t>& outRgba8) override;
	bool  RenderWidgetThumbnail(const std::vector<UIRenderObject>& uiObjects,
	                            uint32_t size, std::vector<uint8_t>& outRgba8) override;
	void* RenderUIPreview(const std::vector<UIRenderObject>& uiObjects,
	                      uint32_t width, uint32_t height,
	                      const glm::vec4& clear, uint32_t slot) override;
	bool  RenderUIImage(const std::vector<UIRenderObject>& uiObjects,
	                    uint32_t width, uint32_t height,
	                    const glm::vec4& clear, std::vector<uint8_t>& rgba) override;
	void  InvalidateMesh    (const HE::UUID& meshId)     override;
	void  InvalidateTexture (const HE::UUID& textureId)  override;
	void  SetBloomSettings(const BloomSettings& settings) override;
	void  SetDepthOfFieldSettings(const DepthOfFieldSettings& settings) override;
	void  SetMotionBlurSettings(const MotionBlurSettings& settings) override;
	void  SetSSAOSettings(const SSAOSettings& settings) override;
	void  SetShadowSettings(const ShadowSettings& settings) override;
	void  SetAntiAliasingSettings(const AntiAliasingSettings& settings) override;
	void  SetQualitySettings(const QualitySettings& settings) override;
	void  SetFrameGeneration(int multiplier) override { m_frameGenWanted = multiplier; }
	void  SetGISettings(const GISettings& settings) override;
	void  SetSSRSettings(const SSRSettings& settings) override;
	void  SetOcclusionCullingSettings(const OcclusionCullingSettings& settings) override;
	void  SetGIReflectionSettings(const GIReflectionSettings& settings) override;
	void  SetShadowDebug(bool on) override { m_debugShadowCascades = on; }
	void  SetGpuParticleParams(const GpuParticleParams& p) override;
	void  SetDebugLines(const std::vector<DebugLine>& lines) override;

	// View mode (IRenderer::SetViewMode) as the two questions the passes ask.
	// Wireframe is drawn unlit — shaded edges say nothing a flat edge does not,
	// and the flat one reads far better against the sky.
	bool  UnlitViewActive() const
	{
		// The RVT debug view is drawn unlit too: its page colours must reach the screen as they are.
		return m_viewMode == HE::ViewMode::Unlit || m_viewMode == HE::ViewMode::Wireframe
		    || m_viewMode == HE::ViewMode::RvtDebug;
	}
	bool  RvtDebugViewActive() const { return m_viewMode == HE::ViewMode::RvtDebug; }
	bool  WireframeViewActive() const { return m_viewMode == HE::ViewMode::Wireframe; }

	// Multi-window support
	void AttachWindow(HE::Window* window) override;
	void DetachWindow(HE::Window* window) override;
	void RenderWindow(HE::Window* window) override;

	// ── Accessors for the editor's ImGui Metal backend ─────────────────────
	void* GetDevice() const;              // id<MTLDevice>
	void* GetCommandQueue() const;        // id<MTLCommandQueue>
	// Render pass descriptor matching the swapchain format. Needed by
	// ImGui_ImplMetal_NewFrame() before the frame's real pass exists.
	void* GetFramePassDescriptor() const; // MTLRenderPassDescriptor*

private:
	struct WindowTarget
	{
		void* metalView    = nullptr; // SDL_MetalView
		void* metalLayer   = nullptr; // CAMetalLayer* (borrowed from the view)
		void* depthTexture = nullptr; // id<MTLTexture> (retained, resized with drawable)
	};

	// GPU-side mesh, uploaded on first sight from ContentManager data.
	// All void* are retained Objective-C objects.
	struct GpuMesh
	{
		// Where the mesh sits in the geometry pool (m_geoVB / m_geoIB, gpu-driven step 5): interleaved pos3+normal3+uv2
		// at geo.vbOffset, uint32 indices at geo.ibOffset. Bind with those offsets; the indices are the mesh's own.
		HE::GeometryPool::Range geo;
		int   indexCount = 0;
		// id<MTLTexture>, the base color of the mesh's own material, for the editor's previews only (no scene pass
		// samples it): made on the first preview (MeshPreviewTexture), never on upload, so a streamed mesh loads no
		// material or texture on the main thread. textureTried: asked once (null = none).
		void* texture      = nullptr;
		bool  textureTried = false;
		HE::AABB localBounds;       // object-space bounds for culling
		// Bottom-level acceleration structure for ray-traced GI, built lazily the
		// first time this mesh is seen while GI is active (BuildBLAS). Never
		// rebuilt except via InvalidateMesh (sculpt/edit re-upload). id<MTLAccelerationStructure>.
		void* blas = nullptr;
	};

	// GPU-side skeletal mesh: separate bone-ID and bone-weight buffers on top of
	// the regular interleaved vertex buffer (pos+normal+uv, same stride as GpuMesh).
	struct GpuSkeletalMesh
	{
		void* vertexBuf  = nullptr; // id<MTLBuffer>, interleaved pos3+normal3+uv2
		void* boneIdBuf  = nullptr; // id<MTLBuffer>, uint4 per vertex (joint indices)
		void* boneWgtBuf = nullptr; // id<MTLBuffer>, float4 per vertex (blend weights)
		void* indexBuf   = nullptr; // id<MTLBuffer>, uint32 triangle indices
		int   indexCount = 0;
		int   vertexCount = 0;
		void* texture    = nullptr; // id<MTLTexture>, base color (nullptr = none)
		HE::AABB localBounds;
	};
	// Skinned meshes posed once a frame (gpu-driven step 9): skinVertices writes each one's vertices in the VertexIn
	// layout into out[slot], which the depth-only passes draw through their static pipelines (shadow views, the SSAO
	// pre-pass) and the velocity pass reads together with last frame's copy. The scene pass keeps skinnedVertex and
	// reads the same bone upload. PrepareSkinGpu, right after the frame's walk.
	struct SkinGpu
	{
		struct Item { size_t obj = 0; const GpuSkeletalMesh* mesh = nullptr; size_t outOff = 0;
		              void* bones = nullptr; size_t bonesOff = 0; HE::AABB bounds; };   // bounds: the pose's world box
		struct Prev { void* buf = nullptr; size_t off = 0; int verts = 0; glm::mat4 transform{ 1.0f }; };
		std::vector<Item> items;                          // this frame's, obj = index into skinnedObjects
		std::unordered_map<uint32_t, Prev> prev, cur;     // by entity: last frame's posed copy (velocity)
		void*    out[3] = {}; size_t cap[3] = {};         // id<MTLBuffer> (private), one per frame in flight
		// By entity, retained: its GI BLAS, refit every frame it is traced (EncodeGIAccelBuild); `frame` = blasFrame it last was.
		struct Blas { void* blas = nullptr; void* scratch = nullptr; const void* ib = nullptr; size_t tris = 0; uint64_t frame = 0; };
		std::unordered_map<uint32_t, Blas> blas;
		uint64_t blasFrame = 0;
		uint64_t frame = 0;
		void release();
	};
	SkinGpu m_skin;
	void* m_skinPso             = nullptr;   // id<MTLComputePipelineState>, skinVertices
	void* m_skinVelocityPipeline = nullptr;  // velocityVertexSkinned
	void PrepareSkinGpu(void* cmdBuf);
	void* SkinOut() const { return m_skin.out[m_skin.frame % 3]; }

	void CreateTarget(SDL_Window* sdlWin, WindowTarget& out);
	void DestroyTarget(WindowTarget& target);
	void EnsureDepthTexture(WindowTarget& target, int width, int height);
	void CreateScenePipeline();
	void EncodeFrame(SDL_Window* sdlWin, WindowTarget& target, bool isPrimary);
	// A secondary window's whole render path (A5, docs/he-apps-plan.md §13.3):
	// that window's widget tree into its drawable, one render pass, no scene.
	void EncodeWindowUI(SDL_Window* sdlWin, WindowTarget& target, uint32_t windowId);
	// Encodes the scene draw calls into the given encoder (any render pass
	// whose attachments match the scene pipeline formats). When `deferred` is
	// non-null the opaque geometry was already rasterized into the G-buffer by
	// EncodeGBuffer this frame: instead of the opaque loop, a fullscreen
	// lighting resolve is drawn (plus the forward-routed opaque replay), and the
	// transparency list is taken from the hand-off. Everything else (skinned,
	// sky, transparency, particles) is the SAME code as forward.
	// fogCmdBuf / fogScenePass: only when the volumetric fog is on this frame. EncodeScene then
	// ends the encoder after the sky, runs the full-screen Apply pass on fogCmdBuf and opens
	// a second encoder from fogScenePass (colour + depth Load) for the translucent tail; the
	// encoder that is live on return is left in m_fogSceneEncoder (retained — the caller takes it).
	// uiWidth/uiHeight: the OUTPUT size the in-game UI is laid out for (the UI pass draws after any upscale), not the
	// scene's render size.
	void EncodeScene(void* renderEncoder, int width, int height, int uiWidth, int uiHeight,
	                 MetalDeferredFrame* deferred = nullptr,
	                 void* fogCmdBuf = nullptr, void* fogScenePass = nullptr);
	bool EncodeWaterReflPrepass(void* cmdBuf, int width, int height, const std::vector<TPDraw>& draws);

	// ── Deferred render path (G-buffer + lighting resolve) ───────────────────
	// docs/deferred-renderer-plan.md. Active when SetRenderPath(Deferred) and the
	// pipelines could be built (needs HE_HAVE_SHADERC for the resolve shader).
	void* m_gbColor0 = nullptr; // id<MTLTexture> RGBA8Unorm_sRGB — BaseColor + Metallic
	void* m_gbColor1 = nullptr; // id<MTLTexture> RGBA16Float — oct Normal + Roughness + Specular
	void* m_gbColor2 = nullptr; // id<MTLTexture> RGBA16Float — Emissive (HDR) + Material-AO
	void* m_gbDepth  = nullptr; // id<MTLTexture> Depth32Float — two-pass mode only: sampled by
	                            // the resolve, blitted into m_hdrDepth for the lighting pass
	// NDC depth as a COLOUR target (R32Float, attachment 3): written by every
	// G-buffer fragment so the tile resolve can framebuffer-fetch it — Metal
	// cannot fetch the depth buffer itself. In two-pass mode it is attached
	// (pipeline/pass formats must match) but unused.
	void* m_gbDepthLin = nullptr;
	int   m_gbW = 0, m_gbH = 0;
	void* m_gbufferPipeline        = nullptr; // id<MTLRenderPipelineState> — built-in PBR G-buffer
	// GPU-instanced twin of m_gbufferPipeline: same descriptor (tile attachment 4
	// included), vertexMainInstanced instead of vertexMain. Optional — a null here
	// only sends instanced batches back through the per-instance loop.
	void* m_gbufferInstancedPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_deferredResolvePipeline = nullptr; // id<MTLRenderPipelineState> — fullscreen heLitP resolve
	// Tile-memory single pass (plan P6, Apple Silicon): the G-buffer attachments
	// are MTLStorageModeMemoryless and the resolve runs INSIDE the G-buffer pass
	// via framebuffer fetch, writing the HDR colour to attachment 4 — the
	// G-buffer never leaves tile storage (bandwidth ≈ 0). Decided once at
	// Initialize (Apple-GPU family; HE_DEFERRED_TILE=0/1 overrides). SSAO keeps
	// its classic geometry pre-pass in this mode: the resolve consumes AO inside
	// pass 1, so there is no stored depth to reconstruct it from (P5 stays for
	// the two-pass fallback).
	bool  m_deferredTileMode            = false;
	void* m_deferredResolveTilePipeline = nullptr; // id<MTLRenderPipelineState>
	// Fullscreen tile resolve, encoded into the OPEN G-buffer pass encoder.
	void  EncodeDeferredResolveTile(void* renderEncoder, int width, int height);
	bool  m_deferredPipelinesTried  = false;   // build attempted once; failure logs + falls back forward

	// ── Screen-space reflections (docs/ssr-plan.md §4.5, deferred-tile v1) ───
	// After the tile resolve (which SKIPS its specular-IBL term via
	// heLight.ssr.w) two extra passes run: a half-res world-space trace against
	// the stored G-buffer depth sampling the CURRENT frame's resolved HDR (no
	// lag, no history), and an additive fullscreen composite that mixes the SSR
	// hit against the sky cubemap with heLitP's exact weather/AO/fog factors.
	// SSR forces the tile G-buffer to STORED (non-memoryless) attachments —
	// screen-space reflections need the data after the pass; that trade is
	// inherent to the technique.
	bool  m_ssrEnabled      = false;
	float m_ssrIntensity    = 1.0f;
	float m_ssrMaxRoughness = 0.6f;
	float m_ssrMaxDistance  = 30.0f;
	float m_ssrThickness    = 0.5f;
	int   m_ssrQuality      = 1;      // 0 = 16 steps, 1 = 32, 2 = 64
	bool  m_ssrFrameActive  = false;  // this frame runs SSR (tile deferred + enabled + pipelines)
	void* m_ssrTracePipeline     = nullptr; // id<MTLRenderPipelineState>
	void* m_ssrCompositePipeline = nullptr; // id<MTLRenderPipelineState> (ONE/ONE additive)
	void* m_ssrBlurPipeline      = nullptr; // id<MTLRenderPipelineState> separable 5-tap (plan P4)
	bool  m_ssrPipelinesTried    = false;
	void* m_ssrReflTex = nullptr; // id<MTLTexture> RGBA16F half-res: rgb radiance, a confidence
	void* m_ssrPingTex = nullptr; // id<MTLTexture> same format, ping target of the separable blur
	void* m_ssrRoughTex = nullptr; // id<MTLTexture> wide second blur (High tier glossy lerp)
	// ── FORWARD reflections (ssr-plan Option A / P3-Forward) ─────────────────
	// The SSAO prepass runs as MRT (view-pos + oct-normal/rough + NDC depth)
	// when the forward path wants reflections; the SSR trace then reads the
	// prepass pair exactly like the deferred G-buffer, sampling LAST frame's
	// HDR copy (1 frame of content lag, camera-motion reprojected). Results
	// are consumed by heLitP/fragmentMain via the heSSR/heGIRefl samplers
	// (Metal slots 9/10) instead of a dedicated composite pass.
	void* m_reflPosPipeline = nullptr; // id<MTLRenderPipelineState> MRT prepass
	// Instanced twin (library reflPrepassVertexInstanced: model array at buffer
	// 5, camera pair at buffer 1). Optional — null sends every run through the loop.
	void* m_reflPosInstancedPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_reflNormTex  = nullptr;    // id<MTLTexture> RGBA16F: oct normal, rough 0
	void* m_reflDepthTex = nullptr;    // id<MTLTexture> R32F: NDC depth (gbufferMain convention)
	void* m_ssrColorHist = nullptr;    // id<MTLTexture> full-res RGBA16F, last frame's HDR
	int   m_ssrColorHistW = 0, m_ssrColorHistH = 0;
	bool  m_ssrColorHistValid = false;
	void* m_fwdReflSsrTex = nullptr;   // this frame's forward SSR result (null → dummy + gate 0)
	void* m_fwdReflGiTex  = nullptr;   // this frame's forward GI-refl result
	bool  m_fwdReflPrepassWanted = false; // EncodeSSAO renders the MRT prepass
	bool  m_fwdReflPrepassOnly   = false; // …and skips occlusion+blur (SSAO off/replaced)
	void  EncodeForwardSSR(void* cmdBuf, int width, int height);

	// Temporal accumulation (quality High): the trace renders MRT into
	// histRad/histPos[cur] (blended radiance + receiver world pos), sampling
	// [prev] — the blur chain then reads histRad[cur]. Same scheme as the
	// GI-reflection kernel, only as a fragment pass instead of compute.
	void* m_ssrHistRad[2] = { nullptr, nullptr }; // id<MTLTexture> RGBA16F
	void* m_ssrHistPos[2] = { nullptr, nullptr }; // id<MTLTexture> RGBA16F (world pos + valid)
	int   m_ssrHistIdx    = 0;
	bool  m_ssrHistValid  = false;    // fresh targets → first frame skips the blend
	float m_ssrFrameSeed  = 0.0f;
	glm::mat4 m_ssrPrevViewProj{1.0f};
	int   m_ssrReflW = 0, m_ssrReflH = 0;
	bool  m_gbStored = false;     // current G-buffer allocation: stored vs memoryless
	bool  EnsureSSRPipelines();
	void  EnsureSSRTarget(int width, int height);
	void  DestroySSRTarget();
	// Trace + composite, own passes on cmdBuf (after the tile G-buffer pass).
	// Despite the name this is the shared ENV-SPECULAR composite: it also mixes
	// the ray-traced GI reflection result (m_giReflTex) under the SSR hit, and
	// runs whenever EITHER source is active this frame (the inactive one binds
	// a dummy with its mix weight forced to 0).
	void  EncodeSSRPasses(void* cmdBuf, int width, int height);
	// Deferred tile mode with SSAO: the pass resolves without it, SSAO runs from the pass's stored depth afterwards and
	// this takes the occluded share of the indirect term back off the HDR (kAOCompositeFS). Saves SSAO's own geometry
	// pre-pass, which re-rasterized the whole scene.
	void* m_aoCompositePipeline  = nullptr; // id<MTLRenderPipelineState> (reverse-subtract)
	bool  m_aoCompositeTried     = false;
	bool  m_aoAfterTile          = false;   // this frame: SSAO after the tile pass
	bool  EnsureAOCompositePipeline();
	void  EncodeAOComposite(void* cmdBuf, int width, int height);

	// ── Ray-traced GI reflections (docs/gi-reflections-plan.md, P0-P5) ───────
	// One reflection ray per half-res pixel from the stored G-buffer against
	// the GI acceleration structure (TLAS on HW RT, the CPU-built GiBvh buffers
	// on the SW path — EncodeGIAccelBuild runs earlier in the frame for both);
	// hits are shaded flat-albedo × (sun visibility + DDGI field irradiance),
	// so reflections agree with the diffuse GI about lighting. Output RGBA16F:
	// rgb = radiance, a = confidence (roughness/distance fade; 0 = miss → the
	// composite keeps the sky cubemap). Quality tiers mirror SSR's: 0 = raw
	// mirror trace; 1 = + confidence-weighted separable blur; 2 = + roughness-
	// jittered cone rays with camera-reprojected temporal accumulation (history
	// carries the receiver world pos for disocclusion reject — reflected-object
	// parallax is NOT reprojected, mild ghosting under motion accepted) and a
	// wide second blur for the composite's glossy roughness lerp. Hit normals:
	// HW path fetches true interpolated vertex normals through a tier-2
	// argument buffer of mesh pointers (macOS 13+, m_giMeshPtrBuf); SW path
	// uses the hit triangle's geometric normal; both fall back to -rayDir.
	// Deferred tile mode only (stored G-buffer + composite onto resolved HDR).
	bool  m_giReflEnabled      = false;
	float m_giReflIntensity    = 1.0f;
	float m_giReflMaxRoughness = 0.6f;
	float m_giReflMaxDistance  = 200.0f;
	// How much blur even a mirror gets, purely to hide the trace resolution
	// (0 at full res). Set with the target size in EncodeGIReflections and read
	// by both composites — see kSSRRoughMixFS.
	float m_giReflBlurFloor    = 0.0f;
	bool  m_giReflBlurEnabled  = true;  // IRenderer::GIReflectionSettings::blur
	// Tier rays / resolution / blur floor and the lobe reach (kGIReflLobeScreenPx)
	// come from HorizonRendering/GIReflectionTier.h, shared with every backend.
	// Forward-path glossy mix (quality High): bakes the narrow/wide roughness
	// lerp the DEFERRED composite does per pixel into the half-res texture the
	// forward scene shader samples — it only gets one. Optional; null just means
	// the forward path keeps the narrow blur.
	void* m_ssrRoughMixPipeline = nullptr; // id<MTLRenderPipelineState> (retained)
	void* m_giReflGlossyTex     = nullptr; // borrowed: this frame's lerped result, or null
	int   m_giReflBounces      = 1;   // 1-4 mirror bounces (extra.w in the kernels)
	int   m_giReflQuality      = 1;      // 0 raw / 1 blur / 2 glossy+temporal
	bool  m_giReflFrameActive  = false;  // this frame traces GI reflections (tile deferred + accel built)
	void* m_giReflPipeline     = nullptr; // id<MTLComputePipelineState> (HW or SW kernel, per m_giHwRt)
	bool  m_giReflPipelineTried = false;
	void* m_giReflTex     = nullptr; // id<MTLTexture> RGBA16F half-res display: rgb radiance, a confidence
	void* m_giReflPingTex = nullptr; // id<MTLTexture> blur ping target
	void* m_giReflRoughTex = nullptr; // id<MTLTexture> wide second blur (quality 2 glossy lerp)
	// Temporal history ping-pong (quality 2): radiance+confidence, and the
	// receiver world position the value was written for (disocclusion reject —
	// same scheme as m_giShadowHistory).
	void* m_giReflHistRad[2] = { nullptr, nullptr };
	void* m_giReflHistPos[2] = { nullptr, nullptr };
	int   m_giReflHistIdx    = 0;
	bool  m_giReflHistValid  = false;
	glm::mat4 m_giReflPrevViewProj = glm::mat4(1.0f);
	float m_giReflFrameSeed  = 0.0f;
	bool  m_reflWaterPass    = false;  // the GI / SSR traces run over EncodeWaterReflPrepass' pair (deferred frame, translucent tail)
	int   m_giReflW = 0, m_giReflH = 0;
	// P4 (HW only): per-unique-BLAS vertex/index buffer GPU addresses (tier-2
	// argument buffer, macOS 13+) + per-TLAS-instance BLAS index, rebuilt with
	// the TLAS each frame; m_giMeshResources lists the raw MTLBuffers for the
	// mandatory useResource: declarations (argument-buffer indirection is not
	// residency-tracked). Null when unavailable → kernel falls back to -rayDir.
	void* m_giMeshPtrBuf      = nullptr; // id<MTLBuffer> (retained)
	void* m_giInstanceMeshBuf = nullptr; // id<MTLBuffer> (retained), uint per instance
	std::vector<void*> m_giMeshResources; // __bridge id<MTLBuffer>, not retained
	bool  EnsureGIReflPipeline();
	void  EnsureGIReflTarget(int width, int height);
	void  DestroyGIReflTarget();
	// Compute trace (+ temporal) into m_giReflTex + history, then the blur
	// chain, own encoders on cmdBuf (after the tile G-buffer pass, before the
	// composite inside EncodeSSRPasses).
	void  EncodeGIReflections(void* cmdBuf, int width, int height);

	// ── Deferred decals (P7 follow-up, tile mode v1) ─────────────────────────
	// Unit-cube projectors (DecalComponent) rasterized INSIDE the G-buffer pass
	// right after the geometry: the fragment framebuffer-fetches the NDC depth
	// (attachment 3), clips against the box and alpha-blends into GB0.rgb.
	// Apple-GPU only (fetch) — the two-pass fallback and GL ignore decals in v1.
	void* m_decalPipeline      = nullptr; // id<MTLRenderPipelineState>
	bool  m_decalPipelineTried = false;
	bool  EnsureDecalPipeline();
	void  EncodeDecals(void* renderEncoder, int width, int height);

	// ── Clustered lighting (plan P7) ─────────────────────────────────────────
	// In the deferred resolve ALL point/spot lights come from per-cluster light
	// lists (CPU-built each frame, scattered by projected bounds) instead of the
	// 8-light window — the light limit falls. The heLight window then carries
	// directional lights only. Default on for deferred; HE_DEFERRED_CLUSTER=0
	// forces the 8-light resolve (A/B guard). GL keeps the 8-light resolve
	// (no SSBOs in GL 4.1). Grid, caps and scatter are the shared
	// HE::BuildClusterLights (LightPacking.h) — the same lists the D3D/Vulkan
	// forward shaders read.
	bool  m_deferredClustered = true;
	// Forward twin (Thema 117): graph materials (heLitP) in the scene pass are
	// built from MaterialShaderLibrary::fragmentClustered and shade point/spot
	// lights from the same lists, bound once per EncodeScene on fragment
	// buffers 4/5/6. HE_FORWARD_CLUSTER=0 keeps the plain fragment() and the
	// 8-light window (A/B guard). Read ONCE at init: the material pipeline
	// cache is keyed by the fragment hash alone, so the variant must not flip
	// at runtime.
	bool  m_forwardClustered = true;
	// This frame's cluster lists from m_renderWorld (camera + lights must be
	// extracted already), with the atlas/GI-mask lanes gated on what is bound.
	HE::ClusterLightBuild BuildFrameClusterLights() const;
	// Upload a build's three lists into the frame's transient ring and bind them
	// on fragment buffers 4/5/6 (kMetalCluster*BufferIndex).
	void  BindClusterBuffers(void* renderEncoder, const HE::ClusterLightBuild& build);
	// Deferred resolve: bind `build`, fill ru's cluster fields and rewrite
	// matLight's window to DIRECTIONAL lights only.
	void  EncodeClusterData(void* renderEncoder, const HE::ClusterLightBuild& build,
	                        HE::MaterialShaderLibrary::Lighting& matLight,
	                        HE::MaterialShaderLibrary::ResolveUniforms& ru);
	bool  m_deferredFrameActive     = false;   // this frame renders deferred (set before SSAO — P5 reads it)
	void  EnsureGBufferTargets(int width, int height);
	void  DestroyGBufferTargets();
	bool  EnsureDeferredPipelines();  // true when both PSOs exist
	// Rasterize the opaque scene into the G-buffer (extract/cull/sort of its own,
	// deterministic — same set EncodeScene sees). Fills `out` with the draws that
	// must run forward in the lighting pass (translucent + custom materials
	// without a G-buffer variant).
	void  EncodeGBuffer(void* renderEncoder, int width, int height, MetalDeferredFrame& out);
	// GPU-driven camera (gpu-driven step 7b, HE_GPU_CULL=1): culls the G-buffer's built-in opaque static mesh entities on
	// the GPU. Encoded on the command buffer before the G-buffer pass opens; EncodeGBuffer draws the buckets.
	void  EncodeCameraGpuCull(void* cmdBuf, int width, int height);
	// The camera's buckets for this walk (built, kept, or already asked this walk); false = no GPU path this frame.
	bool  UpdateCameraGpuBuckets();
	// A camera pass without its GPU route this frame: the CPU cull takes the bucketed static meshes back.
	void  CameraPrefixToCpu();
	// The heLitP lighting-ABI fill for custom-material draws AND the deferred
	// resolve — one implementation, so the two can never drift (extracted from
	// EncodeScene when the tile resolve needed it outside that function).
	void  FillMaterialLighting(HE::MaterialShaderLibrary::Lighting& matLight,
	                           int width, int height, bool giActive, bool ssaoActive,
	                           bool shadows, float skyClock);
	// Procedural skybox: fills the HDR target's background before the scene.
	void* m_skyPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_moonTexture = nullptr; // id<MTLTexture>, night-sky moon (or null)
	// Everything else the sky shader needs comes from `env` via the shared
	// HE::BuildSkyFrameParams; the per-frame camera/clock values are passed in.
	// `env`/`camPos` are parameters rather than GetEnvironment()/m_renderWorld so
	// the world PREVIEW can draw the very same sky under its own time of day —
	// there is one sky in this engine, and a cheaper stand-in for the preview was
	// tried and looked like one. `lowResClouds` false forces the inline raymarch
	// (the preview runs no quarter-res pre-pass, so there is no buffer to composite).
	// `useSkyLut` lets the pass read the Sky-View LUT when it holds this sun.
	// `cubeBake` draws through m_skyReflPipeline instead (no depth attachment, no
	// depth state) — the GI-reflection sky cube below.
	void  EncodeSky(void* renderEncoder, const glm::mat4& invViewProj, const glm::vec3& sunDir,
	                float time, const IRenderer::EnvironmentSettings& env,
	                const glm::vec3& camPos, bool lowResClouds, bool useSkyLut,
	                bool cubeBake = false);
	// GI-reflection sky (topic 173): the REAL sky pass — clouds, weather, stars,
	// time of day — drawn into a small cube around the camera each frame the
	// reflections trace, so a ray that misses the scene returns the sky the
	// viewer actually sees. m_skyEnvCube cannot: it is the CPU atmosphere bake
	// (no clouds) the lit shaders' IBL ambient reads. Bound in the reflection
	// kernels in place of m_skyEnvCube while m_skyReflValid; HE_GIREFL_SKY=0
	// keeps the old cubemap fallback (A/B).
	void* m_skyReflPipeline = nullptr; // id<MTLRenderPipelineState> skyFragment, RGBA16F, no depth
	void* m_skyReflCube     = nullptr; // id<MTLTexture> cube RGBA16F, kSkyReflCubeSize²
	bool  m_skyReflValid    = false;   // the cube holds THIS frame's sky
	// One of the six faces per frame after the first full bake (the whole cube every 6 frames); an undrawn face keeps its
	// picture. Was two, at 512² (see the cost note at kSkyReflCubeSize, MetalRenderer.mm).
	static constexpr int kSkyReflFacesPerFrame = 1;
	bool  m_skyReflBaked    = false;
	int   m_skyReflPhase    = 0;
	bool  m_skyReflThisFrame = false;   // baked in this EncodeFrame already: the water pass's second trace reuses it
	void  EncodeSkyReflCube(void* cmdBuf);
	// The cube graph materials bind as heSkyEnv (slot 14). Transparent surfaces (water) never reach the
	// GI-reflection trace, so their specular lookup is the only place the real sky (aurora, stars,
	// clouds) can show in them; m_skyEnvCube is the CPU bake without any of it.
	void* MaterialSkyCube() const
	{
		return (m_giReflEnabled && m_skyReflValid && m_skyReflCube) ? m_skyReflCube : m_skyEnvCube;
	}
	// Sky-View LUT (perf audit A4): atmoScatter for the current sun baked into
	// two 256×128 RGBA16F targets (skyViewLutFragment in kSkyMSL: Rayleigh +
	// multiple-scatter fill, and the phase-free Mie term), so the sky pass reads
	// it instead of integrating per pixel. Baked at frame level before the scene
	// encoder, only when the sun moved; m_skyLutSunDir is the sun it holds.
	void*     m_skyLutPipeline = nullptr; // id<MTLRenderPipelineState> (skyVertex + skyViewLutFragment)
	void*     m_skyLutRayleigh = nullptr; // id<MTLTexture> RGBA16F, color(0)
	void*     m_skyLutMie      = nullptr; // id<MTLTexture> RGBA16F, color(1)
	glm::vec3 m_skyLutSunDir   = glm::vec3(0.0f);
	bool      m_skyLutValid    = false;
	void  EncodeSkyViewLut(void* cmdBuf, const glm::vec3& sunDir);
	void  DestroySkyViewLut();
	// (Re)creates the offscreen viewport textures at the requested size.
	void EnsureViewportTarget();
	void DestroyViewportTarget();
	// Returns the GPU mesh for the asset, uploading it on first use.
	// nullptr when the UUID is invalid or the asset is not loaded.
	const GpuMesh*         ResolveMesh        (const HE::UUID& assetId);
	const GpuSkeletalMesh* ResolveSkeletalMesh(const HE::UUID& assetId);

	// Skinned geometry pass: draws all skeletal mesh objects from the current
	// render world using the linear blend-skinning vertex shader.
	void EncodeSkinnedObjects(void* renderEncoder, const glm::mat4& viewProj,
	                          bool shadows, const void* sceneUniformsPtr);

	// Resolves the base-color texture of an explicit MaterialComponent override,
	// uploading it on first sight and caching by material UUID. Returns true if
	// the material was found (outTex may still be nullptr = no texture); false
	// when the UUID is null or the material is not loaded yet. outTex is an
	// (unretained, autoreleased) id<MTLTexture> owned by the cache.
	bool ResolveMaterialTexture(const HE::UUID& materialId, void*& outTex);
	// Node-graph project texture (Texture Sample nodes), cached by UUID/path key.
	// `array` = a sampler2DArray slot (Thema 158): texture2d_array, white array when missing.
	void* ResolveGraphTexture(const HE::UUID& texId, const std::string& path, bool array = false);
	// A UI quad's image: same asset, uploaded without the sRGB decode, because
	// the UI pass writes sRGB numbers straight to a Unorm target (Thema 107).
	void* ResolveUITexture(const HE::UUID& texId, const std::string& path);

	// Resolves a material override's PBR scalars (baseColor/metallic/roughness/
	// opacity). Returns true if the material is loaded; leaves outputs untouched.
	bool ResolveMaterialParams(const HE::UUID& materialId,
	                           glm::vec3& outBaseColor, float& outMetallic, float& outRoughness,
	                           float& outOpacity);

	SDL_Window* m_primarySdlWindow = nullptr;
	WindowTarget m_primaryTarget;
	std::unordered_map<SDL_Window*, WindowTarget> m_secondaryTargets;

	void* m_device       = nullptr; // id<MTLDevice>        (retained)
	void* m_commandQueue = nullptr; // id<MTLCommandQueue>  (retained)
	void* m_imguiPassDescriptor = nullptr; // MTLRenderPassDescriptor* (retained)
	bool  m_vsync = true;

	// Whole-frame GPU time (ms) fallback, used when per-pass counter sampling is
	// unavailable. Written from the command-buffer completion handler (background
	// thread), read by GetFrameGpuStats(). -1 = not measured. Vsync-immune.
	std::shared_ptr<std::atomic<double>> m_gpuFrameMs =
		std::make_shared<std::atomic<double>>(-1.0);
	// The last primary frame's GPUEndTime (s): the next frame's whole-frame span starts no earlier.
	std::shared_ptr<std::atomic<double>> m_gpuPrevFrameEnd = std::make_shared<std::atomic<double>>(0.0);

	// ── Per-pass GPU timing (MTLCounterSampleBuffer, stage-boundary) ────────
	// Lazily probed once; null if the device/driver can't sample counters, in
	// which case GetFrameGpuStats falls back to whole-frame timing above. Only
	// active while a profiler capture is recording (zero overhead otherwise).
	void  EnsureGpuTimer();                       // probe support, build shared state
	bool  m_gpuTimerChecked      = false;
	void* m_timestampCounterSet  = nullptr;       // id<MTLCounterSet> (CFBridgingRetain'd) or null
	std::shared_ptr<MetalGpuTimerShared> m_gpuTimer;   // always created; holds whole-frame + detailed accum
	bool  m_counterSamplingOk = false;            // stage-boundary MTLCounterSampleBuffer available
	bool  m_drawBoundary = false;                 // MTLCounterSamplingPointAtDrawBoundary supported
	uint64_t m_detailFrameIdx = 0;                // monotonic frame index for detailed-capture accum
	uint64_t m_prevCpuTs = 0;                     // CPU/GPU timestamp correlation (main thread)
	uint64_t m_prevGpuTs = 0;

	// ── Profiler render counters (current frame, main thread) ───────────────
	// Filled while encoding the scene; returned (merged with the 1-2-frame-late
	// GPU times) by GetFrameGpuStats. Reset at the top of each primary EncodeFrame.
	struct FrameCounters { uint32_t draws = 0, tris = 0, visible = 0, total = 0, occlusionCulled = 0; };
	FrameCounters m_counters;

	// ── Per-frame GPU timing context ────────────────────────────────────────
	// Valid only inside one EncodeFrame; the major encoders read it to attach
	// stage-boundary timers (pairs) or place draw-boundary samples (points). The
	// completion handler captures copies, so it is rebuilt each captured frame.
	// `sampleBuf` is borrowed — EncodeFrame owns the strong ref until commit.
	struct GpuFrameTiming
	{
		void*    sampleBuf = nullptr; // id<MTLCounterSampleBuffer> (borrowed)
		uint32_t next      = 0;       // next free sample slot (high-water mark)
		bool     stage     = false;   // per-encoder timing active this frame
		bool     draw      = false;   // intra-encoder sampling active this frame
		std::vector<GpuTimedPair>  pairs;
		std::vector<GpuTimedPoint> points;
		void reset() { sampleBuf = nullptr; next = 0; stage = draw = false; pairs.clear(); points.clear(); }
	};
	GpuFrameTiming m_ft;
	uint32_t ftPair(const char* name);   // reserve a start/end sample pair, returns base slot
	uint32_t ftPoint(const char* name);  // reserve one draw-boundary sample, returns slot
	// Stage-boundary attach helpers (no-op unless stage timing is active):
	void     ftAttachPass(void* passDesc, const char* name); // single-encoder pass (start+end)
	uint32_t ftBeginMulti(const char* name);                 // multi-encoder pass: reserve base
	void     ftAttachStart(void* passDesc, uint32_t base);   // first encoder of a multi-encoder pass
	void     ftAttachEnd  (void* passDesc, uint32_t base);   // last encoder of a multi-encoder pass
	// Draw-boundary sample inside one render encoder (intra-Scene element split):
	void     SamplePoint(void* encoder, const char* name);

	// ── Scene rendering ─────────────────────────────────────────────────────
	RenderExtractor m_extractor;
	RenderWorld     m_renderWorld;
	FrustumCuller   m_culler;
	RenderSorter    m_sorter;
	RenderGraph     m_renderGraph;   // pass pipeline (GeometryPass today)
	CommandBuffer   m_cmds;          // draw calls produced this frame
	std::vector<uint8_t>  m_visible;       // per-frame culling results
	std::vector<uint32_t> m_sortedIndices; // per-frame draw order

	// The camera cull every camera-facing pass runs — frustum, then (when on)
	// occlusion, then the sort — in one place, because the Metal frame runs it
	// up to four times (GI G-buffer, SSAO pre-pass, scene, deferred G-buffer),
	// each after its own extraction. The occlusion refine is the expensive part
	// (a CPU rasterization), so its result is kept for the frame and reused
	// while the frame stamp, object count and view-projection match; a reuse is
	// ANDed onto the fresh frustum result, never copied over it. The shadow
	// pass culls into its own list against the light and stays out of this.
	void  CullCameraObjects();
	void  CullCameraObjectsFresh();   // the cull itself, without the frame's cache (m_cameraCull)
	OcclusionCuller       m_occlusionCuller;
	std::vector<uint8_t>  m_occlusionCacheVisible;
	uint64_t              m_occlusionCacheStamp = ~0ull;
	size_t                m_occlusionCacheCount = 0;
	glm::mat4             m_occlusionCacheViewProj = glm::mat4(1.0f);
	uint32_t              m_occlusionCacheCulled = 0;
	uint64_t              m_frameStamp = 0;      // bumped once per primary EncodeFrame
	// The whole answer (visible flags and draw order) of the last cull, for the next pass of the
	// same frame that asks with the same walk, the same refined bounds and the same camera: the
	// SSAO pre-pass and the scene pass cull and sort the same 50k objects with the same view
	// (4.8 ms a frame for the two, docs/perf-audit/frame-parallelism-audit-2026-10-26.md, lever 4).
	// Bounds change only in RefineObjectBounds, once per walk, which every pass runs before this;
	// a pass at another aspect (SSAO at half size, RENDERSCALE) has another projection and misses.
	struct CameraCullCache
	{
		uint64_t              stamp   = ~0ull;
		uint64_t              walk    = ~0ull;
		const RenderObject*   objects = nullptr;
		size_t                count   = 0;
		glm::mat4             viewProj{ 1.0f };
		glm::vec3             camPos{ 0.0f };
		bool                  occlusion = false;
		bool                  prefixOnGpu = false;   // the bucketed static meshes left out (step 7c)
		uint32_t              occlusionCulled = 0;
		std::vector<uint8_t>  visible;
		std::vector<uint32_t> sorted;
	} m_cameraCull;

	// Unlit pipeline. All id<MTL…>, retained.
	void* m_scenePipeline        = nullptr; // id<MTLRenderPipelineState>
	// GPU-instanced twin of m_scenePipeline (vertexMainInstanced + fragmentMain,
	// same HDR target). Built alongside it; null only if that build failed, in
	// which case instanced batches fall back to the per-instance loop.
	void* m_sceneInstancedPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_sceneBlendPipeline   = nullptr; // id<MTLRenderPipelineState> (alpha-blended transparency)
	void* m_skinnedPipeline      = nullptr; // id<MTLRenderPipelineState> (LBS skinning vertex shader)
	void* m_sceneDepthState = nullptr; // id<MTLDepthStencilState> (test+write, GreaterEqual: reversed-Z camera depth)
	void* m_shadowDepthState = nullptr; // id<MTLDepthStencilState> LessEqual+write: shadow maps keep standard 0..1 depth
	void* m_noDepthState    = nullptr; // id<MTLDepthStencilState> (overlay)
	void* m_skyDepthState   = nullptr; // id<MTLDepthStencilState> (sky: GreaterEqual vs reversed-Z far, no write)
	void* m_dummyTexture    = nullptr; // id<MTLTexture>, 1×1 white — bound when shadow/AO/moon texture is absent
	void* m_whiteArrayTexture = nullptr; // id<MTLTexture>, 1×1×1 white texture2d_array (empty array slot)
	// Runtime Virtual Texture (Thema 333): the page pool (BGRA8 arrays; [0] is read through the sRGB view below), the page
	// tables per consumer material, the per-landscape material swap, and the inert defaults bound while a draw has no table.
	void*    m_rvtPool[3]        = { nullptr, nullptr, nullptr };   // id<MTLTexture> 2D array, BGRA8Unorm, PixelFormatView
	void*    m_rvtPoolAlbedoSrgb = nullptr;                         // id<MTLTexture> view of m_rvtPool[0] as BGRA8Unorm_sRGB
	// Page copies committed and not completed (shared: a completion handler may run after the renderer is gone).
	std::shared_ptr<std::atomic<uint32_t>> m_rvtPagesInFlight = std::make_shared<std::atomic<uint32_t>>(0);
	void CountRvtPageInFlight(void* commandBuffer);   // id<MTLCommandBuffer> of a page's copy, before its commit
	uint32_t m_rvtSlots = 0, m_rvtPagePx = 0;   // the manager's slot count (the most pages that can be resident) and the page size
	uint32_t m_rvtAllocSlots = 0;               // HOT slices the three BGRA arrays hold: they start small and grow with the pages in use
	bool     m_rvtPack = false;              // layers 1 and 2 are RG8 (normal x and z, surface R and G): a compute copy writes the page, 8 bytes per texel instead of 12
	void*    m_rvtPackPso = nullptr;         // id<MTLComputePipelineState> of that copy, built on first use
	// A page's picture goes from the scene pass straight into its pool slice (EncodeFrame, after the scene): what
	// RenderSceneImage asks for (dst null: not this frame) and whether the frame did it.
	void*    m_rvtStorePso = nullptr;        // id<MTLComputePipelineState>, built on first use
	void*    m_rvtStoreDst = nullptr;        // the pool array (not retained), for this capture only
	uint32_t m_rvtStoreSlice = 0, m_rvtStoreMode = 0;   // mode 0 colour (all channels), 1 normal (x, z), 2 surface (R, G)
	bool     m_rvtStoreDone = false;
	uint32_t RvtLayerChannels(int layer) const override;
	bool     GrowRvtPool(uint32_t needHot);
	// A page's slot (what the manager hands out) is NOT its slice any more (step 6j): a page that has not been painted for a
	// while is block-compressed (ASTC 4x4) into the COLD arrays, slice = slot, and its hot slice goes back to a small free list;
	// the table the shader reads is the manager's table with every entry rewritten to say which array and which slice.
	// tex: id<MTLTexture> R32Uint with mips, ONE texture, owned, updated in place: an upload is a blit in its own command buffer
	// on the renderer's one queue, so it runs after every frame committed before it and before the frame that follows (a ring
	// of four textures written in turn held each change four times, in work and in memory). src: the manager's table as given.
	// What tex lacks is `pending` (or everything, `whole`); `changed` says something was noted since the last upload, and the
	// next real frame uploads then (UpdateRvtCold step 4), once however often the table was touched.
	// staging: shared buffers the entries are copied from, used in turn; one is reused once the GPU has done its last copy
	// (stagingDone), else replaced (UploadRvtTable).
	static constexpr int kRvtTableStaging = 4;
	// (side, mips, src, pending/whole/changed and noteRoot/noteWhole: HE::RvtTableMirror, shared with OpenGL and Vulkan.)
	struct RvtTable : HE::RvtTableMirror
	{
		void* tex = nullptr;
		void* staging[kRvtTableStaging] = {}; std::shared_ptr<std::atomic<bool>> stagingDone[kRvtTableStaging]; int stagingNext = 0;
		std::vector<uint32_t> shadow;   // HE_RVT_TABLE_VERIFY=1 only: what the texture holds
	};
	void RetireRvtTable(RvtTable& t);   // its textures and buffers, released once no frame in flight can use them
	std::unordered_map<HE::UUID, RvtTable> m_rvtTables;
	HE::RvtSlotPages                       m_rvtSlotPages;   // a slot that goes hot or cold notes its page's subtree in its table
	bool     m_rvtColdOn = false;                  // ASTC cold pool in use (Apple GPU, encoder present, HE_RVT_COLD != 0)
	void*    m_rvtCold[3] = { nullptr, nullptr, nullptr };   // id<MTLTexture> ASTC_4x4 arrays (albedo sRGB), Shared storage, slice = slot
	uint32_t m_rvtColdAlloc = 0;
	std::vector<int32_t>  m_rvtSlotHot;            // per slot: its hot slice, or -1
	std::vector<uint8_t>  m_rvtSlotCold;           // per slot: the cold arrays hold its page
	std::vector<uint8_t>  m_rvtSlotBusy;           // per slot: a readback or an encode of it is in flight
	std::vector<uint32_t> m_rvtSlotVer;            // per slot: bumped by every paint (an encode of an older picture is dropped)
	std::vector<uint64_t> m_rvtSlotPainted;        // per slot: m_rvtRealFrames at its last paint
	std::vector<uint32_t> m_rvtHotFree;            // hot slices not in use
	uint64_t m_rvtRealFrames = 0;
	double   m_rvtNextShrinkAt = 0.0, m_rvtNextColdLogAt = 0.0;
	struct RvtColdWork;                            // the encoder thread and the readbacks in flight (MetalRenderer.mm)
	RvtColdWork* m_rvtWork = nullptr;
	uint32_t RvtHotFor(uint32_t slot);             // the hot slice of a slot, taking one when it has none
	bool     GrowRvtCold(uint32_t needSlices);
	void     UploadRvtTable(RvtTable& t);
	void     UpdateRvtCold(bool realFrame);        // once per frame: refresh tables, harvest cold pages, apply encodes, shrink the hot arrays
	void     StopRvtColdWork();
	// The lookup's feedback (HE_RVT_FEEDBACK, RvtLookup.h): a ring of Shared buffers of kRvtFeedbackSlots uints, one bound per
	// frame at fragment buffer kRvtFeedbackBufferIndex; the frame's completion handler harvests it (the keys go to a shared list
	// ReadRvtFeedback drains) and clears it for reuse. A frame that finds no free buffer binds the sink (written, never read).
	static constexpr int kRvtFeedbackBufferIndex = 7;
	struct RvtFeedbackShared;
	std::shared_ptr<RvtFeedbackShared> m_rvtFb;
	void*    m_rvtFbCurrent = nullptr;         // id<MTLBuffer> bound this frame (a ring buffer or the sink)
	int      m_rvtFbCurrentIdx = -1;           // its ring index, -1 = the sink
	uint32_t m_rvtFbPhase = 0;                 // frame & 63: which pixel of each 8x8 cell reports (heLight.viewMode.z)
	void*    RvtFeedbackBindTarget();          // what a material encoder binds at kRvtFeedbackBufferIndex (made on first use)
	void     BeginRvtFeedbackFrame();          // picks this frame's buffer (start of the frame)
	void     EndRvtFeedbackFrame(void* cmdBuf); // hands it to the frame's completion
	void*    m_rvtDummyTable     = nullptr;                         // id<MTLTexture> 1x1 R32Uint (0xFFFFFFFF = no page)
	// Binds the consumer's table and the pool at fragment textures 18..21 (the pins of MaterialShaderLibrary) for a draw whose
	// material owns a table; the defaults otherwise. Called at the opaque material draw sites.
	void     BindRvtForDraw(void* renderEncoder, const HE::UUID& material);
	// After a walk (ExtractFrame and the passes that extract on their own): a page render's view material on every object.
	void     ApplyRvtPageMaterial();
	void* m_linearSampler   = nullptr; // id<MTLSamplerState>
	// Graph-material project textures (heTexP0..3, MSL texture/sampler 1..4):
	// linear + mips like m_linearSampler, but REPEAT. Every other backend tiles
	// these (GL default wrap, D3D WRAP, Vulkan REPEAT); with the clamping sampler
	// a material uv past 0..1 smeared the edge texel on Metal only (Thema 158 S5).
	void* m_materialSampler = nullptr; // id<MTLSamplerState>
	// The same clamp+linear sampler as m_linearSampler, for the base colour of the
	// world's own draws (mesh, skinned mesh, decal, blended). Texture quality narrows
	// THIS one and m_materialSampler; m_linearSampler is shared with the shadow map,
	// the sky environment, AO, UI and post, which must never soften.
	void* m_worldSampler = nullptr;    // id<MTLSamplerState>
	// The finest mip level m_materialSampler and m_worldSampler let through (texture
	// quality, see IRenderer::TextureMinLodForQuality). 0 = all levels, as built.
	float m_textureMinLod = 0.0f;
	// Rebuilds both samplers when the pushed texture quality changes their clamp.
	void  ApplyTextureQuality();
	void* m_noiseTexture    = nullptr; // id<MTLTexture>, 3D R16 value noise (sky)
	void* m_noiseSampler    = nullptr; // id<MTLSamplerState>, linear + repeat
	void* m_skyEnvCube      = nullptr; // id<MTLTexture>, baked skyColor IBL cubemap
	glm::vec3 m_skyEnvSunDir = glm::vec3(0.0f); // sun dir the cubemap was baked for
	bool  m_skyEnvValid     = false;
	void  UpdateSkyEnvCube(const glm::vec3& sunDir); // rebuild the IBL cubemap on sun move

	// ── Shadow map (cascaded; directional light) ────────────────────────────
	void* m_shadowDepthTex = nullptr;  // id<MTLTexture>, Depth32Float 2D ARRAY (one layer/cascade)
	void* m_shadowPipeline = nullptr;  // id<MTLRenderPipelineState>, depth-only
	// Instanced twin (vertexShadowInstanced: one lightVP*model per instance at
	// buffer 5). Optional — null sends every same-mesh run through the loop.
	void* m_shadowInstancedPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_shadowInstancedPipeline2 = nullptr;   // the same reading {mvp, model} per instance (a cull with masked buckets)
	// GPU-driven casters (gpu-driven step 7, HE_GPU_CULL=1): the cull kernel over the GPU scene table, which writes the
	// instanced pipeline's mvp lists per mesh bucket and their indirect arguments. Null = the CPU cull for everything.
	void* m_instanceCullPso     = nullptr; // id<MTLComputePipelineState>, shadowCullKernel
	// One depth layer of the shadow pass (a cascade or a local light's view), prepared
	// before any layer is encoded (EncodeShadowMap): its own cull, sort and runs, so the
	// layers prepare side by side, then per run the mesh and the ring slice its products
	// went into (mvp null = the per-caster loop, mesh null = skipped).
	struct ShadowView
	{
		void*      target = nullptr;
		int        layer = 0, size = 0;
		glm::mat4  viewProj{ 1.0f }, lightClip{ 1.0f };
		uint32_t   skip = 0;
		std::vector<uint8_t>         visible;
		std::vector<uint32_t>        sorted;
		RenderSorter                 sorter;
		RenderSorter::DepthBatchList batches;
		struct Draw { const GpuMesh* mesh = nullptr; glm::mat4* mvp = nullptr; void* instBuf = nullptr; size_t instOff = 0; };
		std::vector<Draw>            draws;
		int                          gpuView = -1;   // >= 0: a cascade whose static meshes the GPU culls (step 7)
		// The texels drawn (viewProj is narrowed to them); keep: a kept cascade's rect (step 15), drawn over the rest.
		int                          vx = 0, vy = 0, vw = 0, vh = 0;
		bool                         keep = false;
		// A kept cascade is drawn in two passes: 1 = its static casters into m_shadowStaticTex, 2 = that rect copied into the
		// cascade, then its moving casters (foliage, skinned) over it. 0 = everything (a local layer, the cache off).
		int                          pass = 0;
	};
	std::vector<ShadowView> m_shadowViews;
	// Cached sun cascades (gpu-driven step 15, HE_SHADOW_CACHE=0: every cascade drawn every frame): what of them changed,
	// a scratch layer for moving a kept map, the pipeline that clears a rect of one. m_shadowCacheEpoch: changes that
	// redraw them all (mesh, material, settings); m_shadowWpo: whether a material's shadow moves its vertices.
	HE::ShadowPageCache m_shadowCache;
	void*    m_shadowScratch = nullptr;   // id<MTLTexture>, one cascade layer
	void*    m_shadowStaticTex = nullptr; // id<MTLTexture> array, the cascades' static casters alone (step 15)
	void*    m_shadowClearPipeline = nullptr, *m_shadowClearState = nullptr;
	uint64_t m_shadowCacheEpoch = 0;
	glm::vec3 m_shadowCacheCam{ 0.0f };
	uint64_t m_shadowCacheTiles = 0;   // the landscape's uploads/table changes/generations last frame
	std::vector<std::pair<HE::AABB, bool>> m_shadowMovers;   // (box, static too) last frame's boxes drawn anew every frame (skinned, swaying)
	std::unordered_map<HE::UUID, bool> m_shadowWpo;
	void UpdateShadowCache(void* cmdBufPtr);
	// The GPU cull's per-frame bucket list (step 7): bucket of each static mesh instance (~0 = not the GPU's), one bucket per
	// mesh, and the instances the CPU still culls and draws (Masked casters, meshes not resident).
	struct GpuCullBuckets
	{
		uint64_t drawVersion = ~0ull;   // GpuSceneMirror::drawVersion the buckets were built for
		std::vector<uint32_t> bucketOf, bucketOfMesh, bucketMesh, bucketCount, cpuPrefix;
		uint32_t buckets = 0, resident = 0;   // resident: mesh table residency the buckets were built for
		bool     masked  = false;             // built with Masked casters apart
		void*    gpuBucketOf = nullptr;       // id<MTLBuffer> (retained), bucketOf on the GPU
		static constexpr uint32_t kRings = 5;  // passes that may cull one bucket set per frame (camera: G-buffer, velocity,
		                                       // GI pre-pass, Hi-Z phase 1, SSAO pre-pass), three lists each (frames in flight)
		void*    outBuf[kRings * 3] = {};     // id<MTLBuffer> (retained, private), the kernel's lists
		size_t   outCap[kRings * 3] = {};
		uint32_t outSlot[kRings]    = {};
		void*    visBuf = nullptr;            // camera, step 7d: id<MTLBuffer> (retained, private) a uint per instance,
		uint32_t visCount = 0;                // visible after last frame's Hi-Z test (0 = not drawn as an occluder)
		void*    curOut    = nullptr;         // borrowed: the list EncodeInstanceCull wrote this frame
		uint64_t verifyFrame[kRings] = {};
		uint64_t keptWalk    = ~0ull;         // camera: the walk the buckets were last checked for
		uint64_t serial      = 0;             // camera: counts the rebuilds (what the cluster tables were made for)
		std::vector<uint32_t> bucketRep;      // camera buckets: an object of the bucket (its material, tint, mesh)
		// Camera buckets: the G-buffer's draws of each bucket, GeometryPass on its representative (a section mesh gives
		// one per section), DrawCall::gpuArgs set. A section draw reads arguments of its own (secArgs).
		CommandBuffer draws;
		struct SecArgs { uint32_t bucket, indexCount, firstIndex; int32_t baseVertex; };
		std::vector<SecArgs> secArgs;
		// Shadow buckets: a Masked caster's bucket (mesh, materials, params; bucketRep its object) draws through its
		// material's mask pipeline, which reads {mvp, model}: with one the cull writes two matrices per instance.
		std::vector<uint8_t>  bucketMasked;
		std::vector<uint32_t> bucketSecFirst;   // a masked section mesh: its first secArgs entry (one per section)
		void     release();                   // drops the buffers, back to an empty state
	};
	GpuCullBuckets m_shadowGpu;
	GpuCullBuckets m_cameraGpu;                 // buckets per (mesh, material, tint, receives shadow)
	void*          m_cameraGpuArgs  = nullptr;  // retained id<MTLBuffer>: this frame's indirect arguments, null = CPU path
	void*          m_cameraGpuOut   = nullptr;  // borrowed: the G-buffer's {mvp, model} list (m_cameraGpu.outBuf)
	void*          m_cameraGpuSecArgs = nullptr; // retained id<MTLBuffer>: the section draws' arguments, null = none
	glm::mat4      m_cameraGpuViewProj{ 1.0f }; // the raster matrix the list was written with
	uint64_t       m_cameraGpuWalk  = ~0ull;
	std::vector<uint32_t> m_gbSorted;           // the G-buffer's CPU list with the GPU buckets' objects taken out
	bool           m_cameraPrefixOnGpu = false; // this frame: the CPU camera cull leaves the bucketed static meshes out
	std::shared_ptr<std::atomic<uint32_t>> m_cameraGpuVisible = std::make_shared<std::atomic<uint32_t>>(0u);
	// Something for the camera passes to draw: the CPU list, or the GPU's buckets this frame.
	bool CameraHasGeometry() const { return !m_sortedIndices.empty() || m_cameraPrefixOnGpu || m_fol.active; }
	// GPU foliage (gpu-driven step 8): the layers the extractor hands over as FoliageGpuLayer records (they make no
	// clusters), culled by foliageCullKernel into lists of plant poses that every pass which drew the clusters draws
	// indirect through its foliage twin (G-buffer, shadow views with Masked cut-outs, GI and SSAO pre-passes, velocity).
	// PrepareFoliageGpu, right after the frame's walk, decides which layers are drawable, builds their pipelines and culls
	// the camera; EncodeShadowMap culls its views itself.
	struct FoliageGpu
	{
		// buf: the poses; levels: one byte per plant, the level the kernel chose last (0xFF none), its hysteresis memory.
		struct Store { std::shared_ptr<const FoliageStore> store;
		               void* buf = nullptr; void* levels = nullptr; uint64_t usedFrame = 0; };
		// A (layer, level): one indirect draw per view. cslot0 != ~0: drawn as its mesh's DAG clusters instead (arena clusters
		// cluFirst.., one draw per (view, cluster), cluster draw slots cslot0..).
		struct Slot  { HE::UUID mesh, material; uint32_t layer = 0, indexCount = 0, firstIndex = 0; int32_t baseVertex = 0;
		               uint32_t cluFirst = 0, cluCount = 0, cslot0 = ~0u; };
		struct Layer { void* pose = nullptr; void* levels = nullptr; glm::mat4 parent{ 1.0f }; uint32_t slot0 = 0, jobFirst = 0, jobCount = 0;
		               bool contributesAO = true; glm::vec4 cam{ 0.0f }, lod{ 0.0f }, from0{ 0.0f }, from1{ 0.0f };
		               float pscale = 1.0f; };   // the parent's largest axis scale (CluSlot's; the plant test's own is in FoliageGpu::cull)
		// One cull's result: five uints per (view, slot) (retained id<MTLBuffer>), the poses (borrowed, listBuf); the
		// clustered slots' per (view, cluster slot) arguments (retained) and poses (borrowed, clistBuf).
		struct Cull  { void* args = nullptr; void* list = nullptr; uint32_t views = 0; void* cargs = nullptr; void* clist = nullptr; };
		std::vector<Store> stores;                  // a layer's poses on the GPU, uploaded once (held: its address stays its)
		std::vector<Slot>  slots;                   // this frame's
		std::vector<Layer> layers;
		std::vector<HE::FoliageCullLayer> cull;     // per layer: what planFoliageCull, expectFoliageCounts and HeFolLayer's sph/pscale are made from
		std::vector<FoliageGpuJob> jobs;
		std::vector<Frustum> fr;                    // the planner's per-call scratch, kept
		std::vector<uint32_t> mask;
		std::vector<uint64_t> cap;
		void*    jobBuf = nullptr; size_t jobOff = 0;  // this frame's job table (upload ring)
		bool     active = false;                       // drawn layers this frame
		uint64_t frame  = 0;
		Cull     camera, shadow;
		void*    listBuf[6] = {}; size_t listCap[6] = {}; uint32_t listSlot[2] = {};   // per site, three frames in flight
		void*    clistBuf[6] = {}; size_t clistCap[6] = {};
		// Opaque level meshes with a cluster DAG (HE_FOLIAGE_DAG=0: none): their DAGs whole, vertices, indices and
		// records on the GPU (retained). cslots: this frame's cluster draw slots per view.
		HE::ClusterArena arena;
		void*    cvb = nullptr; void* cib = nullptr; void* ccb = nullptr;
		uint32_t cslots = 0;
		CommandBuffer gbDraws;                      // the G-buffer's draws, DrawCall::gpuArgs = kFoliageGpuArgs + slot
		void release();
	};
	static constexpr int32_t kFoliageGpuArgs = 1 << 30;
	FoliageGpu m_fol;
	// Cluster LOD (gpu-driven step 12, HE_GPU_CULL=1 HE_CLUSTER_LOD=1): a camera bucket whose mesh carries a cluster
	// DAG (StaticMeshAsset::clusters) and draws with a built-in material is drawn by the G-buffer as the clusters
	// clusterSelectKernel picks per instance (projected error under HE_CLUSTER_ERROR_PX, default 1 px, and in the
	// frustum) instead of its whole mesh. The passes without a cluster twin draw the bucket's mesh as before.
	// The DAGs are decoded into one arena (VertexIn vertices, absolute indices, an 80-byte record per cluster).
	struct ClusterGpu
	{
		HE::ClusterArena arena;                      // decoded on the CPU (HorizonRendering/ClusterArena.h)
		void* vb = nullptr; void* ib = nullptr; void* cb = nullptr;   // id<MTLBuffer> (retained), the arena on the GPU
		// One selection site (the camera's, the shadow views'), over its own GpuCullBuckets: draw slot = (cluster bucket,
		// section), per view; slotBase per bucket (~0 = none). The arena above is shared.
		struct Sel
		{
			std::vector<uint32_t> slotBase, slotCount;
			uint32_t slots = 0;                          // per view
			uint32_t views = 0;
			uint64_t tablesFor = ~0ull;                  // GpuCullBuckets::serial the tables below were made for
			std::vector<uint32_t> argsTemplate;          // the arguments before the kernel runs
			size_t   listTotal = 0;                      // list entries over all slots of one view
			uint32_t workCount = 0;                      // instances of cluster buckets (per view: the kernel's threadgroups)
			void*    workBuf = nullptr; void* capsBuf = nullptr;   // retained id<MTLBuffer>
			void*    startBuf = nullptr;                 // retained id<MTLBuffer>: slotStart (one view), the visibility classify's
			std::vector<uint32_t> slotStart, slotCap;    // per slot (one view)
			std::vector<HE::UUID> slotMat;               // camera: the material each slot draws with (the visibility resolve's)
			void*    args = nullptr;                     // retained id<MTLBuffer>: four uints per (view, slot), then the totals
			void*    list = nullptr;                     // borrowed: listBuf[listSlot]
			void*    listBuf[3] = {}; size_t listCap[3] = {}; uint32_t listSlot = 0;
			uint64_t walk = ~0ull;                       // the walk this frame's `args` were made for
			uint32_t useVis = 0;                         // camera: its cull tested Hi-Z this frame, drawing passes skip what it hid
			std::shared_ptr<std::atomic<uint32_t>> triangles = std::make_shared<std::atomic<uint32_t>>(0u);
			// List entries the tables share out (HE::clusterListEntries() at first); a frame whose selection overflowed a
			// slot sets `overflow` and the next one doubles the budget and rebuilds the tables, up to kMaxListEntries.
			static constexpr size_t kMaxListEntries = size_t(1) << 23;   // 64 MB of list per view
			size_t budget = 0;
			std::shared_ptr<std::atomic<uint32_t>> overflow = std::make_shared<std::atomic<uint32_t>>(0u);
			bool grow()   // true: the tables must be rebuilt with a larger budget
			{
				if (budget == 0) budget = HE::clusterListEntries();
				if (!overflow->exchange(0u) || budget >= kMaxListEntries) return false;
				budget = std::min(budget * 2, kMaxListEntries);
				return true;
			}
			bool ready(uint64_t walkSerial) const { return args && walk == walkSerial; }
			bool drawsBucket(uint32_t b) const { return b < slotBase.size() && slotBase[b] != ~0u; }
			void release();
		};
		Sel cam, shadow;
		// Step 16: the camera select's page feedback (used bits, then wanted bits), a ring read back once a frame finished.
		struct Feedback
		{
			void* buf = nullptr; size_t bytes = 0;      // retained id<MTLBuffer>
			uint64_t gen = 0, seq = 0; uint32_t words = 0;
			std::shared_ptr<std::atomic<int>> state = std::make_shared<std::atomic<int>>(0);   // 0 free, 1 in flight, 2 done
		};
		Feedback fb[4];
		uint64_t fbSeq = 0, geoApplied = 0;
		void release();
	};
	ClusterGpu m_clu;
	std::unordered_set<HE::UUID> m_cluChanged;   // meshes whose streamed pages changed: their shadows are drawn again
	void StreamClusters();
	// gpu-driven step 14: skinned meshes with a DAG draw its cut in every pass step 9 draws them in. The arena holds each
	// asset's DAG once (indices into the asset's own vertices, HE::ClusterArena::ensureSkinned); every character draws its
	// cut from its posed copy of the whole mesh (m_skin.out, PrepareSkinGpu) and is instance `object` of
	// the two sites below (instance = index into skinnedObjects, its HeGpuInstance written per frame into `inst`).
	struct SkinClusterGpu
	{
		HE::ClusterArena arena;
		void* ib = nullptr; void* cb = nullptr;              // retained
		ClusterGpu::Sel cam, shadow;
		void* inst = nullptr; size_t instOff = 0;            // this frame's (transient ring)
		struct Obj { const HE::ClusterArena::Mesh* mesh = nullptr; size_t outOff = 0; void* prev = nullptr; size_t prevOff = 0; };
		std::vector<Obj> objs;                               // per skinned object this frame; mesh null = drawn classic
		uint64_t frame = ~0ull;                              // the walk `objs` and `inst` are for
		void release();
	};
	SkinClusterGpu m_skinClu;
	// The posed run of skinned object `i` if the site drew its clusters this frame (`slotFirst`, `slotCount` its slots).
	bool SkinClusterSlots(const ClusterGpu::Sel& S, size_t i, uint32_t& slotFirst, uint32_t& slotCount) const;
	// One site's selection over the skinned objects (all views of `vps`, the camera's metric).
	void SelectSkinClusters(void* cmdBuf, ClusterGpu::Sel& S, const std::vector<glm::mat4>& vps, bool shadow);
	void ApplyClusterTables(ClusterGpu::Sel& S, const HE::ClusterTables& T, uint32_t V);
	// The shared tail of a selection: args, list ring, views, the kernel over `inst` (GPU scene layout) and records `cb`.
	void DispatchClusterSelect(void* cmdBuf, ClusterGpu::Sel& S, const std::vector<glm::mat4>& cullVps, bool shadow,
	                           void* inst, size_t instOff, void* cb);
	void* m_skinClusterPipeline = nullptr;   // vertexMainCluster + fragmentMain, the skinned pipeline's state
	void* m_cluSelectPso       = nullptr;   // id<MTLComputePipelineState>, clusterSelectKernel
	void* m_gbufferClusterPipeline = nullptr;   // vertexMainCluster + gbufferMain
	void* m_velocityClusterPipeline = nullptr;  // velocityVertexCluster
	void* m_clusterDebugPipeline    = nullptr;  // clusterDebugVertex: the Clusters / Cluster LOD view modes
	void* m_depthClusterPipeline    = nullptr;  // vertexDepthCluster, the Hi-Z occluders
	void* m_ssaoPosClusterPipeline  = nullptr;  // ssaoPosVertexCluster, the AO pre-pass
	void* m_giGBufClusterPipeline   = nullptr;  // giGBufVertexCluster, the GI shadows' pre-pass
	std::vector<float> m_cluShadowTexels;     // per shadow GPU view: a sun cascade's texels per unit (0: the camera's cut)
	int   m_cluSceneW = 0, m_cluSceneH = 0;    // the frame's scene size: the selection's pixels, whichever pass asks first
	// Decodes the mesh's DAG into the arena once; null when it has none (or none that matches its geometry).
	// The camera's selection, once a walk (the first camera pass that draws clusters asks): the camera's frustum.
	void EncodeClusterSelect(void* cmdBuf);
	// One dispatch for every view of `S` over the buckets of `gc`: each view's frustum, the camera's error metric (so a
	// shadow caster is the surface the camera sees). shadow: a Masked bucket stays whole (its cut-out); camera: a bucket
	// with a graph material does.
	void SelectClusters(void* cmdBuf, ClusterGpu::Sel& S, const GpuCullBuckets& gc, const std::vector<glm::mat4>& cullVps,
	                    bool shadow);
	// The slots of a camera bucket draw (one section's, or all for a whole-mesh draw); false when the bucket is not
	// drawn as clusters this frame.
	bool ClusterSlotsOf(const DrawCall& dc, uint32_t& first, uint32_t& count) const;

	// Visibility buffer (gpu-driven step 13, stage A; HE_VISBUFFER=1 with HE_CLUSTER_LOD=1): the camera's built-in cluster
	// slots rasterise once into an R32Uint ID and the scene depth before the G-buffer pass; that pass resolves them per
	// slot over the 16 x 16 tiles the slot covers (visClassify), then draws everything else against the loaded depth.
	struct VisGpu
	{
		void* tex = nullptr; int w = 0, h = 0;      // id<MTLTexture> R32Uint
		void* targs[3] = {}; size_t targsCap[3] = {}; uint32_t ring = 0;   // per slot drawPrimitives args (shared)
		void* tiles = nullptr; size_t tilesCap = 0; // per slot its tiles (private)
		uint32_t tileCap = 0;                       // tiles per slot (the screen's)
		void* targsNow = nullptr;                   // borrowed: this frame's
		bool active = false;                        // this frame's G-buffer resolves the ID
		std::vector<uint8_t> on;                    // per slot: in the ID this frame (built-in, or its resolve pipeline is built)
		std::vector<uint8_t> drawn;                 // per slot: resolved this frame (phase 1 of EncodeGBuffer)
		void* soft = nullptr; size_t softCap = 0;   // stage B: 64-bit {depth, ID} per pixel (private)
		void* groups = nullptr; size_t groupsCap = 0;   // stage B: per slot visSoftRaster's threadgroup counts (private)
		void release();
	};
	VisGpu m_vis;
	void* m_visPso = nullptr;               // vertexVisCluster + fragmentVis (R32Uint + depth)
	void* m_visClassifyPso = nullptr;       // visClassify
	void* m_visResolvePipeline = nullptr;   // vertexVisTile + gbufferVisResolve (the G-buffer pass's attachments)
	void* m_visResolveDepthState = nullptr; // always, no write
	void* m_visSoftPso  = nullptr;          // visSoftRaster (stage B, Apple9)
	void* m_visSoftArgsPso = nullptr;       // visSoftArgs (stage B)
	void* m_visMergePso = nullptr;          // visMergeVertex + visMerge (stage B into the ID pass's targets)
	// The ID pass and the tile lists; true when this frame's G-buffer resolves them (depthTex then holds their depth).
	bool EncodeVisibility(void* cmdBuf, int width, int height, void* depthTex);
	// The resolve draws of slots first..first+count that are in the ID: `pipeline` (gbufferVisResolve with `uniforms` and the
	// base `texture`, or a material's visibilitySource variant with its own binds already made), over each slot's tiles.
	void DrawVisResolve(void* encoder, void* pipeline, const void* uniforms, size_t uniformBytes, void* texture, uint32_t first,
	                    uint32_t count, int width, int height, const glm::mat4& viewProj, const glm::vec4& color);
	void* m_folCullPso          = nullptr;   // id<MTLComputePipelineState>, foliageCullKernel
	void* m_folCluPso           = nullptr;   // id<MTLComputePipelineState>, foliageClusterKernel
	void* m_folShadowPipeline   = nullptr;   // vertexShadowFoliage
	void* m_folSsaoPipeline     = nullptr;   // ssaoPosVertexFoliage
	void* m_folVelocityPipeline = nullptr;   // velocityVertexFoliage
	void* m_folGiPipeline       = nullptr;   // giGBufVertexFoliage
	bool FoliageGpuPossible();
	void PrepareFoliageGpu(void* cmdBuf);
	bool FoliageLayerReady(const FoliageGpuLayer& rec, bool blocking);
	// The camera cull's foliage into a camera pass's open encoder through `pipeline` (a foliage twin: the poses at vertex
	// buffer 5); bind(parent) sets a layer's per-draw uniforms. aoOnly: the layers that contribute to AO. (MetalRenderer.mm)
	template <class Bind> void DrawFoliageCamera(void* enc, void* pipeline, bool aoOnly, Bind&& bind);
	// Slot s of view v of a foliage cull: its whole-mesh indirect draw, or its clusters' (pose list bound at buffer 5).
	void DrawFoliageSlot(void* enc, const FoliageGpu::Cull& cull, size_t v, size_t s);
	// Culls the frame's foliage jobs for every view (planes of cullViewProj[v], at most 32; a shadow cull takes only the
	// jobs that cast) into `out`. site: 0 camera, 1 shadow (its own list buffers).
	bool EncodeFoliageCull(void* cmdBuf, FoliageGpu::Cull& out, uint32_t site, const std::vector<glm::mat4>& cullViewProj,
	                       bool shadow, const char* timerName);
	// Culls gc's buckets for every view (planes of cullViewProj[v]) and writes per visible instance `stride` matrices,
	// clips[v] * model (and model). Returns the indirect arguments (retained id<MTLBuffer>, five uints per (view,
	// bucket)); gc.curOut is the list (view v's slice at v * instances * stride). Null when it cannot run.
	void* EncodeInstanceCull(void* cmdBuf, GpuCullBuckets& gc, const std::vector<glm::mat4>& cullViewProj,
	                         const std::vector<glm::mat4>& clips, uint32_t stride, const char* timerName, const char* what,
	                         uint32_t ring = 0, uint32_t mode = 0);
	// Step 7d: the camera's two-phase occlusion (last frame's visible drawn depth-only into m_hizDepth, the pyramid, then
	// everything in the frustum against it). False = not this frame (the caller culls frustum-only).
	bool  EncodeCameraHiZ(void* cmdBuf, int width, int height, const glm::mat4& raster);
	void* m_hizCopyPso   = nullptr;   // id<MTLComputePipelineState>, hizCopyKernel
	void* m_hizReducePso = nullptr;   // id<MTLComputePipelineState>, hizReduceKernel
	void* m_hizDepth     = nullptr;   // id<MTLTexture> Depth32Float, the phase-1 occluders
	void* m_hizTex       = nullptr;   // id<MTLTexture> R32Float with mips, the pyramid
	void* m_hizDummy     = nullptr;   // id<MTLTexture> 1x1 R32Float, bound when no pyramid exists
	std::vector<void*> m_hizViews;    // id<MTLTexture>, one view per mip of m_hizTex (the reduce writes one level)
	uint32_t m_hizW = 0, m_hizH = 0, m_hizLevels = 1;
	void  ReleaseHiZ();
	uint64_t      m_gpuSceneWalk = ~0ull;   // the walk the GPU scene tables were last updated for (UploadGpuScene)
	int   m_shadowSize     = HE::kShadowMapResolution;
	// The project's directional-shadow settings (SetShadowSettings). Distance /
	// count / lambda go to m_extractor as they arrive; a resolution change
	// retires the cascade array and allocates a new one at the top of the next
	// primary frame (never between passes of one); the bias pair rides in
	// SceneUniforms::shadowBias / Lighting::shadowBias.
	ShadowSettings m_shadowSettings;
	bool           m_shadowSizeDirty = false;
	// Local (point/spot) shadow atlas: 2D depth ARRAY, one layer per spot view /
	// point cube face (16 layers total, see ShadowData::kMaxLocalShadowLayers).
	void* m_localShadowTex  = nullptr; // id<MTLTexture>, Depth32Float 2D ARRAY
	int   m_localShadowSize = 1024;
	bool  m_debugShadowCascades = false; // tint fragments by cascade index (debug)
	void  EnsureShadowResources();
	// The frame's one walk of the world (Thema 162, step 4): this frame's sun, the content
	// manager, then RenderExtractor::extract into m_renderWorld at `aspect`. EncodeFrame calls it
	// once before the shadow pass, so the walk belongs to the frame and not to whichever pass
	// happens to run first; EncodeShadowMap calls it again as its guarantee that m_renderWorld
	// holds the walk at ITS aspect, which then is a key compare inside the extractor, not a walk
	// (RenderExtractor::beginFrame). One function for both on purpose: the second call only stays
	// a key compare while it pushes exactly what the first one pushed, and two hand-written copies
	// are two chances to drift apart. tests/test_culling.cpp pins that the pass goes through it.
	void  ExtractFrame(float aspect);
	// Every object's world bound replaced by the real bound of its resolved mesh
	// (RenderObject::refineWorldBounds; ResolveMesh also uploads a mesh seen for the first time),
	// once per walk of the extractor: the walk lives in m_renderWorld for the whole frame, so
	// EncodeFrame does the loop right after the walk, and every pass calls this again as its
	// guarantee that the bounds are real and finds it done. A new walk or a different object
	// array starts over (Thema 162, step 4).
	void  RefineObjectBounds();
	HE::ReprojectionOrigin m_reprojOrigin;   // after every walk: SSR, GI, fog, motion blur follow a floating-origin shift
	uint64_t            m_refinedWalk    = ~uint64_t(0); // RenderExtractor::fullExtractCount() it last ran for
	const RenderObject* m_refinedObjects = nullptr;      // the object array and size it ran over
	size_t              m_refinedCount   = 0;
	// The union of every object's refined bound, gathered in the same loop: EncodeCloudShadow
	// needs it for its ground height and used to walk all objects again for it (1.9 ms at 50k).
	HE::AABB            m_refinedSceneBox{};
	// Every object's refined bound, in object order, from the same loop: what the frustum
	// culls read (FrustumCuller's compact overload) instead of the ~280-byte RenderObjects.
	std::vector<HE::AABB> m_refinedBounds;
	// The frustum cull of every pass (cascades, local layers, the camera): over m_refinedBounds
	// when they belong to the walk in m_renderWorld, otherwise over the objects themselves.
	void CullObjects(const glm::mat4& viewProj, std::vector<uint8_t>& outVisible, size_t first = 0);
	// The scene box of the walk m_renderWorld holds: the one RefineObjectBounds gathered when it
	// ran for this walk, otherwise a loop of its own (a frame whose passes never refined).
	HE::AABB FrameSceneBox() const;
	void  EncodeShadowMap(void* cmdBuf, float aspect); // CSM depth maps; aspect MUST match the scene extract

	// ── HDR scene color + tonemap (PostProcessPass) ─────────────────────────
	// The scene is rendered into an RGBA16Float target; EncodeTonemap then maps
	// it down to the LDR output (viewport texture or drawable). Sized to the
	// current scene output, recreated on resize.
	void* m_tonemapPipeline = nullptr; // id<MTLRenderPipelineState>

	// Per-material pipeline cache (M1): a MaterialAsset with a customShaderFragGlsl gets
	// its fragment cross-compiled (he::shaderc) and spliced onto the standard drop-in
	// vertex (verts@0, Uniforms@1), then cached here keyed by a hash of the source. The
	// opaque loop selects a material's pipeline per-draw; materials without a custom
	// shader use the built-in PBR m_scenePipeline. Value may be null (build failed →
	// cached so we don't retry every frame).
	std::unordered_map<uint64_t, void*> m_materialPipelineCache; // hash → id<MTLRenderPipelineState>
	// Builds in flight (key = the final, salted cache key). A key is in the cache OR here,
	// never both for long: a null in the cache means "failed", this set means "not yet".
	std::unordered_set<uint64_t>        m_materialPipelinePending;
	// What Metal's compiler threads hand back. The completion handlers never touch the
	// renderer, only this box, which they hold by shared_ptr so one that fires after
	// Shutdown writes into a closed box instead of a freed `this`.
	struct MatPipelineDone
	{
		uint64_t    key = 0;
		void*       pso = nullptr;        // CFBridgingRetain'ed, null = failed
		void*       desc = nullptr;       // retained descriptor, only when a binary archive is in use
		std::string error, warn, info;    // logged on the main thread by the drain
	};
	struct MatPipelineMailbox
	{
		std::mutex                   mtx;
		std::vector<MatPipelineDone> done;
		bool                         closed = false;
	};
	std::shared_ptr<MatPipelineMailbox> m_matMailbox;
	int  m_matBuildScheduled = 0;   // since m_materialPipelinePending was last empty
	int  m_matBuildFinished  = 0;
	// Moves finished async builds into m_materialPipelineCache. Main thread, top of every
	// frame and before anything that reads or clears the cache.
	void DrainMaterialPipelines();
	// Starts the Metal-side build of already cross-compiled MSL. Main thread. With `cross`, the MSL is made first on
	// the serial cross-compile queue (vertMSL/fragMSL unused): a material seen for the first time costs the frame nothing.
	using MaterialCrossCompile = std::function<bool(HE::MaterialShaderLibrary& lib, std::string& vertMSL,
	                                                std::string& fragMSL, std::string& log, std::string& warn)>;
	void StartMaterialPipelineBuild(uint64_t key, const std::string& vertMSL, const std::string& fragMSL,
	                                const std::string& fragFallbackMSL, bool precompiled, bool bakedClustered,
	                                bool blend, bool gbuffer, MaterialCrossCompile cross = {}, bool depthOnly = false);
	std::shared_ptr<HE::MaterialShaderLibrary> m_bgShaderLib;   // the cross-compile queue's own library
	void* m_matCrossQueue = nullptr;                            // dispatch_queue_t (retained), serial
	HE::MaterialShaderLibrary           m_matShaderLib;          // shared GLSL→MSL cross-compile + cache
	// On-disk pipeline cache (MTLBinaryArchive): persists compiled material pipeline
	// functions across launches so the Metal compiler doesn't re-run every start.
	// Lazily loaded from disk; best-effort (any failure falls back to normal build).
	void*       m_matBinaryArchive = nullptr;  // id<MTLBinaryArchive> (retained), null = unavailable
	bool        m_matArchiveTried  = false;    // ensured once
	std::string m_matArchivePath;              // serialize target on disk
	// Returns the material binary archive (loading/creating it on first use), or nil.
	void* EnsureMaterialArchive();
	// Material-preview target (RenderMaterialPreview): a small RGBA16F color texture
	// (matches the material PSO's HDR format) + depth, plus a lazily-built unit sphere,
	// independent of the main viewport.
	void* m_previewColorTex = nullptr; // id<MTLTexture> (retained) — shown by ImGui::Image
	void* m_previewDepthTex = nullptr; // id<MTLTexture> (retained)
	int   m_previewSize     = 0;
	void* m_previewVB = nullptr, *m_previewIB = nullptr; // id<MTLBuffer> (retained)
	int   m_previewIdxCount = 0;
	int   m_previewShape    = -1; // which primitive the VB/IB currently hold (-1 = none)

	// Skeletal-mesh-preview target (RenderSkeletalPreview) — own dedicated RGBA16F
	// color + depth texture (same format as the material preview, so the bone-line
	// overlay can reuse m_debugLinePipeline/m_sceneDepthState verbatim). Deliberately
	// a MINIMAL self-contained skinning pipeline (fixed sun+ambient, no shadow/SSAO/
	// fog/sky-env) rather than the scene-integrated skinnedVertex+fragmentMain pair.
	void* m_skelPreviewColorTex = nullptr; // id<MTLTexture> (retained)
	void* m_skelPreviewDepthTex = nullptr; // id<MTLTexture> (retained)
	int   m_skelPreviewW        = 0;
	int   m_skelPreviewH        = 0;
	void* m_skelPreviewPipeline = nullptr; // id<MTLRenderPipelineState> (retained)
	// Build that pipeline once — the skeletal preview and the world preview both
	// need it, and a second copy of the shader is how the two would drift apart.
	bool EnsureSkelPreviewPipeline();

	// World-preview target (RenderWorldPreview) — same RGBA16F color + depth as
	// its siblings, so the debug-line pipeline can draw the ground/grid into it
	// verbatim. ONE target PER SLOT: slot 0 serves the asset tabs (only one of
	// those is ever active), the others the editor's secondary Scene viewports,
	// which are all live in the same frame and would otherwise overwrite one
	// another before ImGui shows any of them. Unlike the per-asset previews
	// this one clears to an opaque gray and draws a ground plane + grid, so it
	// reads as a scene view rather than a cut-out asset.
	// Two colour targets, mirroring the scene: the pass renders HDR, the tonemap
	// resolves into the LDR one ImGui shows. Handing ImGui raw HDR is what made
	// the first sky-lit preview a white mesh under a blown-out sky.
	// ApplyRvtPageMaterial's overwrite of the walk's objects, undone after the page (RenderSceneImage).
	std::vector<std::pair<HE::UUID, std::vector<RenderSection>>> m_rvtSaved;
	bool m_rvtSavedValid = false;
	uint64_t m_rvtSavedWalk = 0;
	std::shared_ptr<HE::MeshExtractMemo> m_rvtSavedMemo;
	struct WorldPreviewTarget
	{
		RenderWorld snapshot;     // kept per slot: the walk's objects stay from one preview to the next (gpu-driven step 4)
		void* hdrTex   = nullptr; // id<MTLTexture> (retained), kSceneColorFormat
		void* colorTex = nullptr; // id<MTLTexture> (retained), kSwapchainFormat
		void* depthTex = nullptr; // id<MTLTexture> (retained)
		int   w        = 0;
		int   h        = 0;
	};
	WorldPreviewTarget m_worldPreview[kWorldPreviewSlots];

	// Particle-preview target (RenderParticlePreview) — own dedicated RGBA16F
	// color + depth texture; camera-facing billboards via vertex_id (no vertex
	// buffer needed for the corners, matching the debug-line/skinned-preview
	// "raw buffer indexed by id" convention already used in this file).
	void* m_particlePreviewColorTex = nullptr; // id<MTLTexture> (retained)
	void* m_particlePreviewDepthTex = nullptr; // id<MTLTexture> (retained)
	int   m_particlePreviewSize     = 0;
	void* m_particlePreviewPipeline = nullptr; // id<MTLRenderPipelineState> (retained)

	// ── Content-Browser thumbnails (RenderAssetThumbnail) ────────────────────
	// Own target, deliberately NOT any of the preview targets above: a thumbnail
	// is rendered while the Material Editor may be showing its live preview, and
	// sharing m_previewColorTex would replace that preview's contents with
	// whatever asset the grid happened to ask for. Read back to RGBA8 and cached
	// by the editor, so this holds one thumbnail at a time.
	void* m_thumbColorTex = nullptr; // id<MTLTexture> (retained), RGBA16F like the previews
	void* m_thumbDepthTex = nullptr; // id<MTLTexture> (retained)
	int   m_thumbSize     = 0;
	// A SECOND target for widget tiles, in the SWAPCHAIN format: every pipeline
	// the UI pass uses is built against kSwapchainFormat and Metal requires the
	// pipeline's colour format to match the pass's attachment, so UI drawn into
	// the RGBA16F target above renders nothing at all.
	void* m_thumbUIColorTex = nullptr; // id<MTLTexture> (retained), BGRA8
	void* m_thumbUIDepthTex = nullptr; // id<MTLTexture> (retained)
	int   m_thumbUISize     = 0;
	// RenderUIPreview's targets, one per slot (IRenderer::kUIPreviewSlots): the
	// swapchain format for the same reason as the thumbnail target above, plus
	// the depth attachment the UI pipelines declare.
	struct UIPreviewTarget { void* color = nullptr; void* depth = nullptr; int w = 0, h = 0; };
	UIPreviewTarget m_uiPreview[IRenderer::kUIPreviewSlots];
	// Unskinned mesh pipeline shared by the mesh thumbnails and by materials that
	// have no node graph (built-in PBR): the counterpart of m_skelPreviewPipeline
	// with the bone buffers removed and a metallic/roughness-driven highlight.
	void* m_meshPreviewPipeline = nullptr; // id<MTLRenderPipelineState> (retained)
	// Build that pipeline once; shared with the world preview for the same reason.
	bool EnsureMeshPreviewPipeline();
	// Lazily (re)create the thumbnail target at S×S; false if it could not be made.
	bool EnsureThumbnailTarget(int S);
	// Blit the thumbnail target to staging on `commandBuffer`, commit, wait and
	// decode the RGBA16F into top-down RGBA8.
	bool CommitAndReadThumbnail(void* commandBuffer, int S, std::vector<uint8_t>& out);
	// Encode one material-graph preview primitive into an OPEN encoder (the caller
	// owns the render pass + its clear). False when the material has no node-graph
	// pipeline — the thumbnail path then falls back to m_meshPreviewPipeline.
	// `meshId` (optional) draws that static mesh instead of the primitive, framed
	// on its own bounds; an unresolvable mesh falls back to `shape`.
	// `timeSeconds` < 0 = a frozen still (Time 0, no wind — thumbnails); >= 0 = the
	// engine clock the Time input reads, plus the scene's wind (see IRenderer).
	bool EncodeMaterialPreview(void* renderEncoder, const HE::UUID& materialId,
	                           float yaw, float pitch, float dist, int shape,
	                           const HE::UUID& meshId = HE::UUID{},
	                           float timeSeconds = -1.0f);
	// Bind every fragment texture/sampler slot the material lighting preamble pins
	// outside the material-texture window: 5..15 (kMetalPreambleSamplerSlots) plus
	// the cloud-shadow texture 16. `frameState` = this frame's GI/SSAO/reflection/
	// cloud-shadow results (scene passes); false = inert, correctly TYPED defaults
	// for an encoder with no frame behind it (material preview, thumbnail).
	void BindMaterialPreambleSlots(void* renderEncoder, bool frameState);
	// Build the billboard pipeline once; false on failure.
	bool EnsureParticlePreviewPipeline();
	// Encode the particle cloud into an OPEN encoder — shared by the interactive
	// preview and the thumbnail so the two can never drift.
	void EncodeParticleBillboards(void* renderEncoder, const HE::UUID& materialId,
	                              const std::vector<ParticlePreviewInstance>& particles,
	                              const glm::mat4& viewProj, const glm::vec3& camRight,
	                              const glm::vec3& camUp);
	// Same contract for the mesh pipeline; `center`/`extent` frame the orbit camera.
	void EncodeMeshPreview(void* renderEncoder, void* vertexBuf, void* indexBuf, int indexCount,
	                       void* texture, const glm::vec3& center, float extent,
	                       const glm::vec3& baseColor, float metallic, float roughness,
	                       float yaw, float pitch, float dist,
	                       size_t vbOffset = 0, size_t ibOffset = 0);   // a pooled GpuMesh's offsets

	// GPU-instanced ParticleGraph particle rendering (the real scene draw path, see
	// RenderWorld::particleBatches) — one compiled pipeline per unique color/alpha-
	// over-life config, hash-keyed cache mirroring m_materialPipelineCache. Each
	// batch's instance MTLBuffer is allocated fresh per draw (newBufferWithBytes,
	// same convention as RenderParticlePreview) rather than reusing one persistent
	// buffer across frames — Metal gives no implicit CPU/GPU sync on a shared-mode
	// buffer, so overwriting one in flight would race the previous frame's draw; a
	// few emitters' worth of small per-frame allocations is a non-issue. No
	// HE_HAVE_SHADERC dependency: the source is hand-templated (HorizonRendering::
	// ParticleShaderTemplates), never cross-compiled. Drawn in the transparency
	// pass, alpha-blended.
	std::unordered_map<uint64_t, void*> m_particlePipelineCache; // hash → id<MTLRenderPipelineState>
	// precompiled != null → build directly from a baked MSL source (CHUNK_PPSD),
	// no template splice. Returns null on compile/link failure (also cached).
	void* GetOrBuildParticlePipeline(uint64_t key, const HE::ParticleEmitterConfig& config,
	                                 const ParticleShaderVariant* precompiled = nullptr);
	void  DrawParticleGraphBatches(void* renderEncoder, const glm::mat4& viewProj, const glm::mat4& view);

	void* m_hdrColor        = nullptr; // id<MTLTexture>, RGBA16Float (retained)
	void* m_hdrDepth        = nullptr; // id<MTLTexture>, Depth32Float (retained)
	int   m_hdrW            = 0;
	int   m_hdrH            = 0;
	void  EnsureHDRTarget(int width, int height);
	void  DestroyHDRTarget();
	// Fullscreen tonemap of an HDR target → LDR. `sourceHdr` null = the scene's
	// m_hdrColor; the world preview passes its own and turns bloom/flare off.
	void  EncodeTonemap(void* renderEncoder, void* sourceHdr = nullptr, bool withBloom = true);
	// Build (or fetch cached) a pipeline for a material's custom fragment GLSL, spliced
	// onto the standard drop-in vertex. Returns null on compile/link failure (also cached).
	// precompiled != null → build directly from baked MSL (no runtime cross-compile).
	// vertBody = WPO vertex body ("" → standard vertex); blend = alpha-blended variant
	// for the transparency pass (cached separately — same key space, blend bit mixed in).
	// gbuffer = MRT G-buffer variant for the deferred path: fragGlsl is then the
	// material's customShaderGBufGlsl and the PSO targets the three G-buffer
	// formats (never blended). Own key space via a salt, like blend.
	// instanced (Thema 182, 2e) = the same fragment over the instanced vertex
	// ({mvp, model} per instance at vertex buffer 5) for one draw per batch; own
	// salt. Null for a precompiled variant (no baked instanced vertex): the
	// caller then loops with the plain PSO.
	// pending != null → the two newLibraryWithSource and the PSO build run on Metal's own
	// compiler threads (the cross-compile stays on the caller). The call then returns
	// null with *pending = true while the build runs, and the finished pipeline is in the
	// cache from the next DrainMaterialPipelines on; a caller that sees *pending skips
	// the draw instead of falling back to the default material. pending == null (or
	// HE_MATERIAL_PIPELINE_ASYNC=0) is the blocking build, for callers with no frame to
	// spare it from (the material preview).
	void* GetOrBuildMaterialPipeline(uint64_t key, const std::string& fragGlsl,
	                                 const std::string& vertBody = {},
	                                 const MaterialShaderVariant* precompiled = nullptr,
	                                 bool blend = false, bool gbuffer = false,
	                                 bool instanced = false, bool* pending = nullptr,
	                                 bool bindless = false, bool shadow = false, bool foliage = false,
	                                 bool cluster = false, bool vis = false);
	void  FillGBufferMaterialLight(HE::MaterialShaderLibrary::Lighting& matLight, int width, int height);
	// Resolve a material's custom shader: true + (key,frag) if it has customShaderFragGlsl.
	bool  ResolveMaterialShader(const HE::UUID& materialId, uint64_t& key, std::string& frag,
	                            std::string& vertBody);
	// Same for the deferred G-buffer variant (customShaderGBufGlsl); false → the
	// material has none and its draws are routed through the forward extra pass.
	bool  ResolveMaterialShaderGB(const HE::UUID& materialId, uint64_t& key, std::string& frag,
	                              std::string& vertBody);

	// ── Anti-aliasing resolve (docs/anti-aliasing-plan.md) ───────────────────
	// Tonemap writes to m_ldrColor; this pass reads it and writes the final image
	// to the output (viewport or drawable). The METHOD picks the pipeline — FXAA
	// on the gamma-space luma, or a passthrough when the user chose Off. The pass
	// is never skipped: it is what fills the output.
	// The RAW requested method, not the resolved one: resolving depends on
	// GetCapabilities(), and supportsTemporalAA depends on the render path,
	// which the editor pushes AFTER the AA settings. Storing the request and
	// resolving at use time removes that one-frame ordering trap entirely.
	int m_aaMethodRequested = static_cast<int>(HE::AAMethod::FXAA);
	HE::AAMethod ActiveAAMethod() const
	{
		if (m_rawCapture) return HE::AAMethod::Off;   // RenderSceneImage with rawOutput: nothing smoothed
		return IRenderer::ResolveAAMethod(m_aaMethodRequested, GetCapabilities());
	}
	float m_aaSharpness     = 0.35f;  // temporal modes (A3+)
	float m_renderScale     = 1.0f;   // A4 — scene render size / output size
	bool  m_specularAA      = true;   // A6 — roughness regularization in shading
	float m_specularAAStrength = 1.0f;
	void* m_fxaaPipeline   = nullptr; // id<MTLRenderPipelineState>
	// ── Temporal AA (docs/anti-aliasing-plan.md A2/A3) ───────────────────────
	// Both render paths. The velocity pass is material-agnostic (positions only)
	// and depth-tests against whatever depth the opaque geometry left behind:
	// the G-buffer's on the deferred path (encoded right after that pass), the
	// HDR scene pass's on the forward path (encoded right after THAT pass, which
	// therefore has to STORE its depth while a temporal mode is on).
	//
	// The jitter lives ONLY in the rasterisation matrices (JitteredViewProj).
	// Velocity, TAA reprojection and the GI/SSR history all use the CLEAN ones:
	// a jittered velocity would carry the subpixel offset as if the world had
	// moved, and jittered GI accumulation would never settle.
	void* m_velocityTex    = nullptr; // id<MTLTexture> RG16F — this frame's screen-space motion
	void* m_taaHistory     = nullptr; // id<MTLTexture> — last frame's RESOLVED LDR image
	void* m_taaResolved    = nullptr; // id<MTLTexture> — this frame's TAA output (history next frame)
	int   m_taaW = 0, m_taaH = 0;
	bool  m_taaHistoryValid = false;  // false after resize / camera jump → first frame takes current only
	uint32_t  m_taaFrameIndex = 0;    // drives the Halton sequence
	glm::vec2 m_taaJitter{0.0f};      // this frame's offset, NDC units
	float     m_texMipBias = 0.0f;    // texture mip bias while MetalFX upscales (scene albedo + HE_TEX_BIAS), 0 otherwise
	int       m_texMipBiasW = 0;      // the scene width it was set for: any other pass (stills, previews, fog grid) reads 0
	float     TexMipBias(int width) const { return width == m_texMipBiasW ? m_texMipBias : 0.0f; }
	glm::mat4 m_taaPrevViewProj{1.0f};// LAST frame's UNJITTERED view-proj (velocity + reprojection)
	glm::dvec3 m_taaPrevOrigin{0.0};  // the floating origin it was built for (HE::taaPrevViewProjAt)
	bool      m_taaPrevOriginKnown = false;
	// Per-entity world transform of the LAST frame. Kept HERE and not in the
	// extractor because the extractor runs more than once per frame — advancing
	// the history there would compare a frame against itself.
	std::unordered_map<uint32_t, glm::mat4> m_taaPrevTransforms;
	std::unordered_map<uint32_t, glm::mat4> m_taaCurTransforms;
	void* m_velocityPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_velocityInstPipeline = nullptr; // id<MTLRenderPipelineState>, velocityVertexInstanced (GPU-culled buckets)
	void* m_taaPipeline      = nullptr; // id<MTLRenderPipelineState> — resolve+history blend
	void* m_taaSharpenPipeline = nullptr; // id<MTLRenderPipelineState> — TAA output → final target
	void  EnsureTaaTargets(int width, int height);
	void  DestroyTaaTargets();
	// True when TAA should run this frame (mode picked AND the pipelines that
	// feed it exist). One place, so pass setup and shader binding cannot
	// disagree about whether there is a velocity buffer.
	bool  TaaActive() const;
	// True when this frame needs jitter + velocity at all — our TAA or MetalFX.
	bool  TemporalActive() const;
	// The rasterisation matrix: `viewProj` shifted by this frame's subpixel
	// jitter. Identity-equivalent when TAA is off.
	glm::mat4 JitteredViewProj(const glm::mat4& viewProj, int width, int height) const;
	// The camera's view-projection every camera pass rasterises with and every scene-depth reader inverts: reversed-Z (near 1,
	// far 0, HE::reversedZProjection). Culling keeps camera.projection (GL); x/y are the same in both, so a reprojection that
	// only uses clip x/y may take either.
	glm::mat4 CameraRasterViewProj() const;
	glm::mat4 CameraRasterProj() const;
	void  EncodeVelocity(void* cmdBuf, int width, int height);
	void  EncodeClusterDebug(void* cmdBuf, int width, int height);   // ViewMode::Clusters / ClusterLod over the scene
	void  EncodeTaa(void* cmdBuf, int width, int height);

	// ── MetalFX temporal scaling (A5) ────────────────────────────────────────
	// The same inputs our own TAA needs (colour, depth, motion, jitter), handed
	// to the OS scaler instead — which is why it sits behind the SAME gate
	// (TemporalActive). Unlike our TAA it runs on the HDR image BEFORE the tonemap: that is
	// what Apple's model expects, and it means the tonemap then runs at output
	// resolution. Falls back to our TAA when the device or OS lacks it.
	bool  m_mfxSupported = false;  // queried once, at Initialize
	void* m_mfxScaler    = nullptr; // id<MTLFXTemporalScaler>, or the id<MTLFXSpatialScaler> (m_mfxSpatial)
	void* m_mfxOutput    = nullptr; // id<MTLTexture>, HDR at OUTPUT size
	// The tonemap pass that reads the upscaled image is output-sized, but m_hdrDepth is scene-sized and a render pass
	// is clipped to its smallest attachment: it draws into the corner only. Its (DontCare) depth is this one.
	void* m_mfxDepth     = nullptr; // id<MTLTexture>, output size, memoryless where the GPU can
	int   m_mfxInW = 0, m_mfxInH = 0, m_mfxOutW = 0, m_mfxOutH = 0;
	bool  m_mfxReset = true;        // true = discard history (resize, mode switch)
	// The spatial scaler stands in where the temporal one cannot be made (it stops at 3x per axis; render scale goes down
	// to 1/4): FSR 1's rung of the chain. It needs no jitter and no history, so the frame is rendered unjittered.
	bool  m_mfxSpatial = false;
	bool  MetalFxActive() const;
	void  EnsureMetalFX(int inW, int inH, int outW, int outH);
	void  DestroyMetalFX();
	// Runs the scaler on `sourceHdr` (the scene HDR, or the DoF result when that
	// ran); returns the upscaled HDR texture, or null when it could not run (the
	// caller then tonemaps the un-upscaled image as before).
	void* EncodeMetalFX(void* cmdBuf, void* sourceHdr, int inW, int inH, int outW, int outH);

	// ── MetalFX frame interpolation (macOS 26, the game window) ──────────────
	// The temporal scaler's upscaled HDR of this frame and of the one before give a frame in between; it is shown first
	// and the real one half a refresh later, so two drawables go out per rendered frame. Only the scene is interpolated:
	// the in-game UI is drawn onto both images afterwards, at its own place. Needs the display's sync (the second present
	// waits for the next refresh; without it both would land in one) and the temporal scaler.
	bool  m_mfxFrameGen   = false;  // queried once: macOS 26 + a device that interpolates
	int   m_frameGenWanted = 1;     // SetFrameGeneration: frames shown per rendered one, 1 = off
	void* m_mfxInterp     = nullptr; // id<MTLFXFrameInterpolator>, made for the current scaler
	void* m_mfxPrev       = nullptr; // id<MTLTexture>, the previous frame's upscaled HDR (swapped with m_mfxOutput)
	void* m_mfxGen        = nullptr; // id<MTLTexture>, the interpolated HDR
	void* m_fgLdr         = nullptr; // id<MTLTexture>, the interpolated frame tonemapped (what the first present shows)
	bool  m_mfxFgReset    = true;   // no previous frame yet: the interpolator starts without history
	double m_fgLastTime   = 0.0;    // CACurrentMediaTime of the last interpolated frame, for deltaTime
	uint64_t m_fgRendered = 0, m_fgGenerated = 0;      // real frames drawn / generated frames shown since FG went on
	std::shared_ptr<std::atomic<uint64_t>> m_fgPresented = std::make_shared<std::atomic<uint64_t>>(0);   // drawables the display took
	bool  FrameGenWanted() const;
	void  DestroyMetalFxInterp();
	// Interpolates between this frame's upscaled HDR (m_mfxOutput, just written by the scaler) and the previous one
	// (m_mfxPrev); returns the HDR of the frame in between, or null (the frame then shows only the real image). The two
	// swap afterwards, so the next frame's scaler writes into the older one.
	void* EncodeMetalFxInterpolate(void* cmdBuf, int inW, int inH, int outW, int outH);

	void* m_smaaPipeline   = nullptr; // id<MTLRenderPipelineState> — AA = SMAA
	void* m_aaBlitPipeline = nullptr; // id<MTLRenderPipelineState> — AA = Off
	void* m_ldrColor     = nullptr; // id<MTLTexture> (retained), tonemap out / FXAA in
	int   m_ldrW         = 0;
	int   m_ldrH         = 0;
	void  EnsureLdrTarget(int width, int height);
	void  DestroyLdrTarget();
	void  EncodeFxaa(void* renderEncoder, int width, int height, void* ldrOverride = nullptr); // FXAA of m_ldrColor (or ldrOverride)
	// FSR 1 (EASU + RCAS) for render scale < 1 without MetalFX (topic 356, the 30.11. contract): the AA slot writes the
	// render-size m_fsr1In, EASU scales it into the display-size m_fsr1Easu, RCAS takes the AA slot's place before the UI.
	// AMD's GLSL, translated to MSL at first use (he::shaderc); without the translator the old bilinear stretch stays.
	void* m_fsr1EasuPipeline = nullptr; // id<MTLRenderPipelineState>, no depth (its own pass)
	void* m_fsr1RcasPipeline = nullptr; // id<MTLRenderPipelineState>, the AA slot's attachments (colour + depth)
	void* m_fsr1Sampler      = nullptr; // id<MTLSamplerState>, linear clamp (EASU gathers, RCAS fetches)
	bool  m_fsr1Tried        = false;   // one translate/compile attempt per run
	void* m_fsr1In   = nullptr;         // id<MTLTexture>, render size, the anti-aliased LDR
	void* m_fsr1Easu = nullptr;         // id<MTLTexture>, display size, EASU's output
	int   m_fsr1InW = 0, m_fsr1InH = 0, m_fsr1OutW = 0, m_fsr1OutH = 0;
	bool  EnsureFsr1Pipelines();
	void  EnsureFsr1Targets(int renderW, int renderH, int displayW, int displayH);
	void  DestroyFsr1Targets();
	void  EncodeFsr1(void* cmdBuf, int renderW, int renderH, int displayW, int displayH); // AA slot → m_fsr1In → EASU
	void  EncodeFsr1Rcas(void* renderEncoder);                                          // RCAS of m_fsr1Easu

	// ── In-Game UI (2D canvas elements, drawn after FXAA) ───────────────────
	void* m_uiPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_uiFontTexture = nullptr; // id<MTLTexture>, R8 UI font atlas (UISystem::sharedFont)
	// Imported Font asset atlases, uploaded lazily on first sight (key → id<MTLTexture>).
	std::unordered_map<uint32_t, void*> m_uiFontAtlases;
	void* UIFontAtlasTexture(uint32_t key); // key 0 → the shared atlas
	// Material-on-UI-quad pipelines: same material fragments as the mesh path,
	// paired with the screen-space uiVertex and the LDR/blend target of the UI
	// pass — so they need their own cache (key = material shader hash).
	std::unordered_map<uint64_t, void*> m_uiMaterialPipelines;
	// usesBackdrop (optional out): this material samples heBackdrop, so the UI
	// pass owes it a fresh snapshot of what it has drawn so far.
	void* GetOrBuildUIMaterialPipeline(const HE::UUID& materialId, bool* usesBackdrop = nullptr);
	// Returns the encoder to carry on with: a Backdrop material forces the pass
	// to be cut in two (end → blit the target into m_uiBackdrop → reopen with
	// LoadActionLoad), and everything after the UI — the ImGui overlay — must
	// then use the SECOND encoder. cmdBuf/passDesc null = no snapshot possible
	// (the material-preview path), the backdrop stays the dummy texture.
	void* EncodeUIPass(void* renderEncoder, int width, int height,
	                   void* cmdBuf = nullptr, void* passDesc = nullptr);
	// The snapshot itself: the UI target as it was BEFORE the frosted element,
	// mip-mapped, so a wide blur is one level of the chain instead of a hundred
	// taps. Same pixel format and size as the target it was copied from.
	void* m_uiBackdrop = nullptr; // id<MTLTexture>
	int   m_uiBackdropW = 0, m_uiBackdropH = 0;
	// Copies `srcTexture` into m_uiBackdrop (reallocating on a size/format change)
	// and regenerates its mips. Returns false when there is nothing to copy from.
	bool  SnapshotUIBackdrop(void* cmdBuf, void* srcTexture);

	// ── Bloom (bright-pass + separable Gaussian blur on the HDR target) ──────
	// Mirrors the GL backend: highlights above a soft-knee threshold are blurred
	// into a half-res target and added back during tonemap.
	void* m_bloomBrightPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_blurPipeline        = nullptr; // id<MTLRenderPipelineState>
	void* m_bloomColor[2]       = { nullptr, nullptr }; // id<MTLTexture> RGBA16F half-res
	void* m_bloomResult         = nullptr; // this frame's blurred bloom (or null = off)
	int   m_bloomW              = 0;
	int   m_bloomH              = 0;
	bool  m_bloomEnabled        = true;
	float m_bloomThreshold      = 1.0f;
	float m_bloomKnee           = 0.5f;
	float m_bloomStrength       = 0.6f;
	float m_lensFlareParams[4]  = { 0.0f, 0.0f, 1.0f, 0.0f }; // xy sunNDC, z aspect, w strength (tonemap flare)
	glm::mat4 m_prepassViewProj = glm::mat4(1.0f); // camera the low-res cloud pre-pass used → sky pass reprojects it
	void  EnsureBloomTargets(int width, int height);
	void  DestroyBloomTargets();
	// Bright-pass + blur `sourceHdr` (the scene HDR, or the DoF result when that
	// ran) into m_bloomColor[0]; returns its texture ptr.
	void* EncodeBloom(void* cmdBuf, void* sourceHdr, int fullW, int fullH);

	// ── Depth of field (CoC from depth → separable CoC-weighted blur → composite)
	// Mirrors the GL backend (kDofMSL = the three GLSL programs, 1:1). Runs on
	// the HDR image before bloom/tonemap; m_dofResult is what they then read
	// (null = off, they read m_hdrColor as before). Half-res CoC (RG16F), two
	// half-res RGBA16F blur targets, one full-res RGBA16F composite. None of the
	// pipelines carries a depth attachment: the composite SAMPLES m_hdrDepth.
	void* m_dofCocPipeline       = nullptr; // id<MTLRenderPipelineState>
	void* m_dofBlurPipeline      = nullptr; // id<MTLRenderPipelineState>
	void* m_dofCompositePipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_dofCocTex            = nullptr; // id<MTLTexture> RG16F half-res
	void* m_dofBlurTex[2]        = { nullptr, nullptr }; // id<MTLTexture> RGBA16F half-res
	void* m_dofColor             = nullptr; // id<MTLTexture> RGBA16F full-res composite
	void* m_dofResult            = nullptr; // this frame's composite (or null = off)
	int   m_dofW                 = 0;       // full-res size the targets were made for
	int   m_dofH                 = 0;
	bool  m_dofEnabled           = false;
	float m_dofFocusDistance     = 10.0f;
	float m_dofFocusRange        = 4.0f;
	float m_dofAperture          = 2.8f;
	void  EnsureDepthOfFieldTargets(int fullW, int fullH);
	void  DestroyDepthOfFieldTargets();
	// Runs the four DoF passes into m_dofColor; returns it, or null when the
	// pass could not run (the caller then keeps m_hdrColor).
	void* EncodeDepthOfField(void* cmdBuf, int fullW, int fullH);

	// ── Motion blur (camera reprojection → directional smear) ───────────────
	// Mirrors the GL backend (kMotionBlurMSL = the two GLSL programs, 1:1).
	// Runs after DoF on whatever it left, before bloom/MetalFX/tonemap. Full-res
	// RG16F velocity (pixels) from the scene depth + the previous frame's
	// view-projection, full-res RGBA16F smear. Camera motion only.
	// m_mbPrevViewProj is refreshed at the end of EVERY frame, on or off.
	void*     m_mbVelocityPipeline = nullptr; // id<MTLRenderPipelineState>
	void*     m_mbBlurPipeline     = nullptr; // id<MTLRenderPipelineState>
	void*     m_mbVelocityTex      = nullptr; // id<MTLTexture> RG16F full-res
	void*     m_mbColor            = nullptr; // id<MTLTexture> RGBA16F full-res smear
	int       m_mbW                = 0;
	int       m_mbH                = 0;
	bool      m_mbEnabled          = false;
	float     m_mbIntensity        = 0.5f;
	float     m_mbMaxBlur          = 24.0f;
	glm::mat4 m_mbPrevViewProj     = glm::mat4(1.0f);
	bool      m_mbHasPrev          = false;
	void  EnsureMotionBlurTargets(int fullW, int fullH);
	void  DestroyMotionBlurTargets();
	// Runs velocity + smear on `sourceHdr` into m_mbColor; returns it, or null
	// when the pass could not run (the caller then keeps `sourceHdr`).
	void* EncodeMotionBlur(void* cmdBuf, void* sourceHdr, int fullW, int fullH);

	// Underwater caustics + fog (Thema 185 Schritte 2 und 3): one full-res pass ahead of
	// motion blur/bloom, after DoF (see kUnderwaterCausticsMSL; the fog is folded into it).
	// Built on first use, never runs unless the camera is under water with
	// RenderWorld::underwaterCamera.causticsIntensity > 0 or .density > 0.
	void*     m_ucPipeline         = nullptr; // id<MTLRenderPipelineState>
	void*     m_ucColor            = nullptr; // id<MTLTexture> RGBA16F full-res
	int       m_ucW                = 0;
	int       m_ucH                = 0;
	bool      m_ucTried            = false;   // the pipeline failed once: do not retry every frame
	// Reads `sourceHdr` + the scene depth, writes m_ucColor; returns it, or null when the
	// pass could not run (the caller then keeps `sourceHdr`).
	void* EncodeUnderwaterCaustics(void* cmdBuf, void* sourceHdr, int fullW, int fullH);

	// ── Low-res clouds (quarter-res cloud pre-pass; EnvironmentSettings.lowResClouds) ──
	// Raymarch the clouds into m_cloudColor (rgb = L, a = T) at quarter resolution; the
	// sky pass then bilinear-upsamples + composites. Uses the PREVIOUS frame's view/sun
	// (clouds are soft; a 1-frame lag in this perf mode is imperceptible) so the pre-pass
	// can run before the scene encoder without re-running the extractor.
	void* m_cloudPipeline = nullptr;  // id<MTLRenderPipelineState> (skyVertex + cloudFragment)
	void* m_cloudGeoPipeline = nullptr; // id<MTLRenderPipelineState> (skyVertex + cloudGeoFragment, blended over the HDR colour)
	void* m_cloudColor    = nullptr;  // id<MTLTexture> RGBA16F, quarter-res (L, T)
	int   m_cloudW        = 0;
	int   m_cloudH        = 0;
	void  EnsureCloudTarget(int width, int height);
	void  DestroyCloudTarget();
	void  EncodeCloudPrepass(void* cmdBuf, const glm::mat4& invViewProj, const glm::vec3& sunDir,
	                         float time, int width, int height);

	// ── Cloud shadows (EnvironmentSettings.cloudShadows) ────────────────────
	// One 512² R8 pass per frame renders the cloud slab's sun transmittance
	// over a world-space XZ region around the camera (cloudShadowFragment in
	// kSkyMSL — the same density field the sky raymarches). The lit shaders +
	// heLitP project fragments along the light onto the slab mid-plane and
	// darken the directional term (SceneUniforms/Lighting cloudShadowA/B,
	// texture 16). m_cloudShadowParams* carry the region/strength the encode
	// computed this frame for every fill site; strength 0 = pass skipped.
	void*     m_cloudShadowPipeline = nullptr; // id<MTLRenderPipelineState> (skyVertex + cloudShadowFragment)
	void*     m_cloudShadowTex      = nullptr; // id<MTLTexture> R8, kCloudShadowMapSize²
	glm::vec4 m_cloudShadowParamsA  = glm::vec4(0.0f); // xy origin, z 1/size, w mid-plane Y
	glm::vec4 m_cloudShadowParamsB  = glm::vec4(0.0f); // x strength (0 = off this frame)
	// Ground level of the shadow receivers, used only to CENTRE the shadow
	// map where the shadows land (the deck itself is at an absolute world
	// altitude, so nothing here can move the shadows). Hysteresised against
	// scene-bounds jitter; NaN = re-seed on next use.
	float     m_cloudShadowGroundY  = std::numeric_limits<float>::quiet_NaN();
	void  EnsureCloudShadowTarget();
	void  DestroyCloudShadowTarget();
	void  EncodeCloudShadow(void* cmdBuf);

	// ── Volumetric fog (Thema 225, docs/volumetric-fog-plan.md) ──────────────
	// fogMode 1: Inject (density + light + shadows + history) and Integrate (front-to-back
	// scan) as two compute dispatches before the scene encoder, Apply as a full-screen pass
	// between the sky and the translucent draws (the scene encoder is split there), and
	// heApplyFogT on translucent graph materials reading the integrated volume at fragment
	// texture 17. All of it only while m_fogFrameActive; with fogMode 0 nothing below runs
	// and every shader sees fogVol = 0 (the analytic fog, pixel for pixel as before).
	// Kernels: MaterialShaderLibrary::fogInject/fogIntegrate/fogApply (one GLSL source).
	bool       EnsureFogPipelines();
	void       EnsureFogTargets(const glm::ivec3& grid);
	void       DestroyFogTargets();
	void       EncodeFogVolume(void* cmdBuf, float aspect);          // Inject + Integrate
	// Also composites the 3D clouds over the opaque geometry, after the Apply, when `cloudSkyParams`
	// (the sky draw's HE::SkyFrameParams) is given; the split happens when either pass runs.
	void*      EncodeFogApplyAndReopen(void* sceneEncoder, void* cmdBuf, void* scenePass, int width, int height,
	                                   const void* cloudSkyParams = nullptr, bool fogApply = true);
	// Whether this frame's scene pass splits for the clouds-over-geometry composite (cloudMode 1).
	bool       CloudsOverGeometryWanted() const;
	void       FillFogLighting(HE::MaterialShaderLibrary::Lighting& lit) const;
	void*      m_fogInjectPipe    = nullptr; // id<MTLComputePipelineState>
	void*      m_fogIntegratePipe = nullptr; // id<MTLComputePipelineState>
	void*      m_fogApplyPipe     = nullptr; // id<MTLRenderPipelineState>
	bool       m_fogTried         = false;   // the pipelines are built once; a failure keeps the analytic fog
	void*      m_fogInject[2]     = { nullptr, nullptr }; // id<MTLTexture> 3D RGBA16F, ping-pong (S, sigma_t)
	void*      m_fogIntegrated    = nullptr; // id<MTLTexture> 3D RGBA16F (L, T at each slice's far edge)
	void*      m_fogNoise         = nullptr; // id<MTLTexture> 3D RG16Unorm 64^3: HE::BuildSkyNoise3D(64), the same generator as the sky's 256^3 volume, small enough to stay in cache
	void*      m_fogDummy3D       = nullptr; // id<MTLTexture> 1x1x1 3D: what texture 17 holds when the volume is off
	glm::ivec3 m_fogGrid          = glm::ivec3(0);
	int        m_fogHist          = 0;       // index of the inject volume holding LAST frame's result
	bool       m_fogHistValid     = false;
	uint32_t   m_fogFrameIndex    = 0;
	glm::vec3  m_fogNoiseOffset   = glm::vec3(0.0f); // wind-accumulated (plan §6.2)
	float      m_fogNoiseTime     = 0.0f;
	glm::mat4  m_fogPrevViewProj  = glm::mat4(1.0f);
	glm::vec3  m_fogPrevCam       = glm::vec3(0.0f);
	float      m_fogPrevFocal     = 0.0f;    // projection[1][1], a FOV change resets the history
	double     m_fogLastTime      = 0.0;     // steady clock seconds of the last inject
	bool       m_fogFrameActive   = false;   // this frame runs the volume (set in EncodeFrame, read by every fill)
	HE::FogVolumeConstants m_fogApplyConstants; // this frame's constants, for the Apply pass
	HE::FogVolumeData m_fogFrame;            // this frame's data (copy of the walk's, for the fills)
	glm::mat4  m_fogViewProjFlip  = glm::mat4(1.0f); // y-flipped unjittered viewProj for heApplyFogT
	uint32_t   m_fogSceneTimerBase = 0xFFFFFFFFu; // ftBeginMulti("Scene") pair spanning the split scene encoders
	void*      m_fogSceneEncoder  = nullptr; // CFBridgingRetain'd: the encoder EncodeScene left open after the split

	// ── SSAO (screen-space ambient occlusion) ───────────────────────────────
	// Mirrors the GL backend: a view-space position pre-pass feeds a hemisphere-
	// kernel occlusion estimate, blurred and then sampled by the scene shader to
	// darken the image-based ambient in crevices. Encoded before the HDR scene
	// pass (it owns its own render encoders); skipped entirely when disabled.
	void* m_ssaoPosPipeline  = nullptr; // id<MTLRenderPipelineState> (writes view pos)
	// Instanced twin (ssaoPosVertexInstanced: {mvp, modelView} per instance at
	// buffer 5). Optional — null sends every same-mesh run through the loop.
	void* m_ssaoPosInstancedPipeline = nullptr; // id<MTLRenderPipelineState>
	RenderSorter::DepthBatchList m_prepassBatches; // same-mesh runs of the SSAO / GI pre-passes
	void* m_ssaoDepthPosPipeline = nullptr; // deferred P5: view pos from G-buffer depth (fullscreen)
	void* m_ssaoPipeline     = nullptr; // fullscreen occlusion estimate
	void* m_ssaoBlurPipeline = nullptr; // fullscreen box blur
	void* m_ssaoPosTex       = nullptr; // id<MTLTexture> RGBA16F view position
	void* m_ssaoPosDepth     = nullptr; // id<MTLTexture> Depth32Float (nearest surface)
	void* m_ssaoTex          = nullptr; // id<MTLTexture> R8 raw occlusion
	void* m_ssaoBlurTex      = nullptr; // id<MTLTexture> R8 blurred (scene-shader read)
	void* m_ssaoNoiseTex     = nullptr; // id<MTLTexture> RGBA32F 4×4 rotation noise
	void* m_ssaoPointSampler = nullptr; // nearest + clamp (position lookups)
	void* m_ssaoNoiseSampler = nullptr; // nearest + repeat (tiled noise)
	void* m_ssaoResult       = nullptr; // this frame's AO texture, or null when off
	int   m_ssaoW = 0;
	int   m_ssaoH = 0;
	bool  m_ssaoEnabled   = true;
	float m_ssaoRadius    = 0.5f;
	float m_ssaoIntensity = 1.0f;
	int   m_ssaoMethod    = 0;   // 0 = SSAO, 1 = HBAO, 2 = GTAO
	void  EnsureSSAOTargets(int width, int height);
	void  DestroySSAOTargets();
	// Pre-pass + occlusion + blur for the current scene into m_ssaoBlurTex; sets
	// m_ssaoResult (or null). Runs its own extract/cull/sort (deterministic, so it
	// matches EncodeScene's draw set) and its own render encoders on cmdBuf.
	// depthTex: the depth to rebuild positions from instead of m_gbDepth (the tile pass's, m_aoAfterTile).
	void  EncodeSSAO(void* cmdBuf, int width, int height, void* depthTex = nullptr);

	// ── Global Illumination (ray-traced DDGI) ───────────────────────────────
	// Metal-only, and only on devices + OS versions that support GPU ray tracing
	// (checked once at Initialize(), see EnsureRaytracingSupport). When enabled on
	// a supported device this COMPLETELY REPLACES CSM shadows and AO/ambient with
	// one ray-traced pipeline: a bottom-level acceleration structure (BLAS) per
	// unique mesh + a top-level acceleration structure (TLAS) rebuilt every frame
	// from the same non-skinned, castsShadow-flagged object set EncodeShadowMap
	// already uses (unculled by camera frustum — rays go in arbitrary directions).
	// This checkpoint only builds the structures; the ray-traced shadow pass and
	// DDGI probe pass that consume them land in later checkpoints.
	bool  m_giRaytracingChecked = false; // EnsureRaytracingSupport() run-once guard
	bool  m_giSupported         = false; // GI available at all (always true once probed — SW path covers no-HW-RT)
	bool  m_giHwRt              = false; // hardware inline ray tracing (macOS 12 + supportsRaytracing, minus HE_GI_FORCE_SW)
	bool  m_giEnabled           = false; // latest SetGISettings().enabled
	float m_giIndirectIntensity = 1.0f;
	float m_giLightRadius       = 0.5f;  // degrees — sun angular radius (shadow penumbra softness)
	int   m_giRaysPerProbe        = 128;
	int   m_giProbeBudgetPerFrame = 256;
	int   m_giShadowRays          = 2;     // sun rays per pixel (GISettings::shadowRays)
	float m_giShadowHistoryWeight = 0.9f;  // shadow-mask temporal history weight
	bool  m_giShadowFilter        = true;  // edge-aware a-trous on the mask
	// TLAS + its instance-descriptor buffer are reallocated FRESH every GI-active
	// frame (never mutated/resized in place): the previous frame's build may still
	// be executing on the GPU when this frame starts encoding a new one, and
	// MTLResourceStorageModeShared buffers have no automatic CPU/GPU sync, so
	// overwriting one in place would race an in-flight build. Simpler and safer
	// than tracking capacity/growth; instance buffers are tiny (tens of KB).
	void* m_giTlas           = nullptr; // id<MTLAccelerationStructure> (retained), this frame's build
	void* m_giInstanceBuffer = nullptr; // id<MTLBuffer> (retained), this frame's build
	// Per-instance flat baseColor (float4), SAME index order as the TLAS instance
	// array — get_committed_instance_id() in a ray hit returns that array index
	// (confirmed: MTLAccelerationStructureInstanceDescriptorTypeDefault has no
	// separate user-ID field, so the id IS the array position), letting the DDGI
	// probe-update kernel (Checkpoint C) look up which object it hit and tint the
	// one-bounce estimate by that object's own colour instead of a flat grey.
	// Layout: TWO float4 per instance — [instId*2] = albedo, [instId*2+1] =
	// emissive (giInstanceShading: graph materials via matGraphApproxSurface,
	// Param-driven pins resolved live). The probe bounce reads the albedo, the
	// reflection kernel both.
	void* m_giInstanceColorBuffer = nullptr; // id<MTLBuffer> (retained), this frame's build

	// ── Software ray tracing (no-HW-RT fallback, or HE_GI_FORCE_SW) ──────────
	// The CPU-built HE::GiBvh (same module + unit tests as the GL 4.3 port) in
	// plain MTLBuffers, traversed by base compute kernels (kGISWMSL) that
	// mirror GiBvh.cpp::giBvhIntersect 1:1. Node/tri buffers are concatenated
	// BLASes (append-only, re-uploaded when a new mesh joins); the instance
	// buffer (invTransform + baseColor + BLAS offsets) is rebuilt every frame
	// like the HW TLAS. Everything downstream (G-buffer, temporal, blur,
	// shading, probe atlases) is IDENTICAL to the HW path — only the ray
	// dispatch kernel differs.
	struct GISwBlasRange
	{
		int32_t nodeOffset = 0, triOffset = 0;
		bool    valid      = false;
	};
	struct GISwInstanceCPU // must match kGISWMSL's GiInst (112 bytes)
	{
		glm::mat4 invTransform{1.0f};
		glm::vec4 baseColor{1.0f};
		glm::vec4 emissive{0.0f}; // rgb — reflected emissive surfaces keep their glow
		// landIndex → m_giLandBuf: a terrain chunk's hit is coloured from the
		// PAINT at the hit point, not from this flat baseColor (GiLandscape.h).
		int32_t   nodeOffset = 0, triOffset = 0, landIndex = -1, pad1 = 0;
	};
	// GPU mirror of HE::GiLandscape — must match kGIReflMSL/kGISWMSL's GILand.
	struct GILandGpu
	{
		glm::mat4 worldToLocal{1.0f};
		glm::vec4 cfg{0.0f};       // xy = 1/(sizeX,sizeZ), z = uvTiling, w = layer count (< 0 = auto)
		glm::vec4 layer[4]{};      // per-layer folded colour (rgb); auto: Grass, Dirt, Rock, Snow
		glm::vec4 autoWet{0.0f};   // auto only — HE::GiLandscape::autoWet / autoSlope / autoSnow
		glm::vec4 autoSlope{0.0f};
		glm::vec4 autoSnow{0.0f};
		// The volume of a page table the hit would read (RvtLookup.h; rvtB.w = mip count, 0 = not from pages). Zero,
		// nothing fills them today.
		glm::vec4 rvtA{0.0f};
		glm::vec4 rvtB{0.0f};
	};
	static_assert(sizeof(GILandGpu) == 64 + 10 * 16, "must match the MSL GILand layout");
	void* m_giLandBuf         = nullptr; // id<MTLBuffer> (retained), rebuilt per frame
	void* m_giInstanceLandBuf = nullptr; // id<MTLBuffer> (retained), HW per-instance index
	// Packs RenderWorld::landscapes into m_giLandBuf and returns how many made it
	// (capped at HE::kGiMaxLandscapes); `outWeightTex` receives each one's
	// weightmap texture in the same order, for the kernel's texture array.
	int BuildGILandscapeTable(std::vector<void*>& outWeightTex);
	std::unordered_map<HE::UUID, GISwBlasRange> m_giSwBlasCache;
	std::vector<HE::GiBvhNode>     m_giSwNodesCpu;
	std::vector<HE::GiBvhTriangle> m_giSwTrisCpu;
	bool  m_giSwBlasDirty     = false;
	void* m_giSwNodeBuf       = nullptr; // id<MTLBuffer> (retained)
	void* m_giSwTriBuf        = nullptr; // id<MTLBuffer> (retained)
	void* m_giSwInstanceBuf   = nullptr; // id<MTLBuffer> (retained), rebuilt per frame
	int   m_giSwInstanceCount = 0;
	void* m_giShadowRaySwPipeline  = nullptr; // id<MTLComputePipelineState>
	void* m_giProbeUpdateSwPipeline = nullptr; // id<MTLComputePipelineState>
	GISwBlasRange BuildGISwBlas(const HE::UUID& meshId);
	void          EncodeGISwAccelBuild(); // CPU BVH build + buffer upload (no cmd encoding needed)
	// Objects a build just replaced (old TLAS/instance/scratch buffers). GPU work
	// from this frame's build (or a still in-flight prior frame) may still
	// reference them, so they are released a few frames later — same lifetime
	// problem and fix as m_retiredTextures/RetireTexture, generalised to any
	// retained Objective-C object (not texture-specific despite that helper's name).
	struct RetiredGIObject { void* object; int framesLeft; };
	std::vector<RetiredGIObject> m_retiredGIObjects;
	void  RetireGIObject(void* obj);      // hand a retained object over (nullptr-safe no-op)
	void  AgeRetiredGIObjects();          // called once per frame
	void  DrainRetiredGIObjects();        // immediate release (shutdown only)
	void  EnsureRaytracingSupport();          // probes + caches m_giSupported, called once from Initialize()
	void* BuildBLAS(const GpuMesh& mesh);     // one-shot; returns a retained id<MTLAccelerationStructure> or null
	// Lazily builds a BLAS for any not-yet-seen caster mesh, then rebuilds the TLAS
	// from the current frame's caster set. No-op (early return) unless GI is
	// enabled and supported. Shares cmdBuf with EncodeShadowMap/SimulateGpuParticles.
	// aspect MUST be the scene pass's aspect: this call's extract() seeds the
	// m_renderWorld.camera that EncodeGIShadowRays rasterizes its G-buffer with.
	void  EncodeGIAccelBuild(void* cmdBuf, float aspect);
	// Unique BLAS instances the TLAS built this frame actually references (set by
	// EncodeGIAccelBuild, consumed by EncodeGIShadowRays/EncodeGIProbeUpdate) — every
	// compute encoder that traces against m_giTlas must useResource: each of these,
	// since Metal doesn't auto-track residency through an acceleration structure.
	std::vector<void*> m_giUniqueBlas;

	// ── Global Illumination: ray-traced shadow pass (Checkpoint B) ──────────────
	// Replaces CSM's shadowFactor() sampling when GI is active: a half-res
	// world-space G-buffer (position+normal) pre-pass, one ray-traced occlusion
	// sample per pixel (jittered within a cone around the sun for a soft
	// penumbra), temporally accumulated against a ping-pong history (reprojected
	// via the true previous frame's view-proj — NOT the same-frame m_prepassViewProj
	// pattern), then an edge-aware a-trous filter. Result sampled by fragmentMain exactly
	// like aoTex (screen-space UV, free bilinear upsample from half-res).
	void* m_giGBufPipeline        = nullptr; // id<MTLRenderPipelineState> (MRT: world pos + normal)
	void* m_giGBufInstancedPipeline = nullptr; // instanced twin (giGBufVertexInstanced); optional
	void* m_giShadowRayPipeline   = nullptr; // id<MTLComputePipelineState>
	void* m_giShadowTemporalPipeline = nullptr; // id<MTLRenderPipelineState>
	void* m_giShadowAtrousPipeline = nullptr; // id<MTLRenderPipelineState> edge-aware a-trous (Thema 134)
	void* m_giGBufPosTex  = nullptr; // id<MTLTexture> RGBA16F world pos, a=1 valid geometry
	void* m_giGBufNormTex = nullptr; // id<MTLTexture> RGBA16F world normal
	void* m_giGBufDepth   = nullptr; // id<MTLTexture> depth for the prepass only
	void* m_giShadowRawTex = nullptr; // id<MTLTexture> R16F raw 1-ray/pixel result (compute-written)
	// RGBA16F per-pixel visibility of the first 4 LOCAL (point/spot) lights —
	// one hard, unjittered occlusion ray per light per pixel (deterministic →
	// no temporal pass, instant response). Sampled by fragmentMain at
	// texture(8); channel = the shader's non-directional light counter.
	void* m_giLocalMaskTex = nullptr; // id<MTLTexture> (compute-written)
	void* m_giShadowHistory[2] = { nullptr, nullptr }; // id<MTLTexture> R16F ping-pong temporal history
	int   m_giShadowHistoryIdx   = 0;
	bool  m_giShadowHistoryValid = false; // false right after (re)alloc — first frame skips history blend
	void* m_giShadowResult = nullptr; // id<MTLTexture> R16F final blurred result, sampled by fragmentMain
	void* m_giShadowFilterTmp = nullptr; // id<MTLTexture> R16F between the two a-trous iterations
	int   m_giShadowW = 0, m_giShadowH = 0;
	// TRUE previous-frame view-proj (unlike m_prepassViewProj, which is written and
	// read within the SAME frame for the low-res cloud pre-pass) — written at the
	// END of EncodeGIShadowRays from the value used THIS frame, so next frame's
	// reprojection reads last frame's camera, not this frame's.
	glm::mat4 m_giPrevViewProj    = glm::mat4(1.0f);
	float     m_giShadowFrameSeed = 0.0f; // increments every GI-active frame, drives cone jitter
	void  EnsureGIShadowPipelines();              // builds the 4 pipelines above once, only if m_giSupported
	void  EnsureGIShadowTargets(int width, int height);
	void  DestroyGIShadowTargets();
	// No-op (early return) unless GI is enabled/supported/has a built TLAS. Shares
	// m_renderWorld/m_sortedIndices with EncodeGIAccelBuild (called immediately
	// before this in the frame, same extract).
	void  EncodeGIShadowRays(void* cmdBuf, int width, int height);

	// ── Global Illumination: DDGI probes (Checkpoint C) ──────────────────────────
	// Replaces AO + flat/IBL ambient when GI is active: a fixed probe grid over the
	// scene AABB (built once, not every frame — probes encode static indirect
	// light), each probe an 8x8-texel octahedral map. v1 simplifications
	// (documented, not the fully hardened DDGI paper): irradiance AND visibility
	// share ONE octahedral resolution/ray set (not separately super-sampled) —
	// each output texel traces its OWN ray in its own octahedral direction (a
	// "gather", one thread per texel) rather than scattering N random rays into M
	// texels, which needs no atomics/resolve pass since every thread in a probe's
	// update owns exactly one texel; bounce colour is the hit object's flat
	// baseColor (m_giInstanceColorBuffer), not a per-texel material/UV sample; no
	// secondary shadow ray at the hit point (hit surfaces are treated as fully
	// sun-lit); no border-texel wrap (accepts minor bilinear seams at probe tile
	// edges). All are straightforward follow-ups once the base algorithm is
	// visually verified, not correctness bugs.
	static constexpr int   kGIProbeOctSize      = 8;    // texels/side of each probe's octahedral tile (no border)
	glm::vec3 m_giGridOrigin  = glm::vec3(0.0f); // world-space position of probe (0,0,0)
	glm::ivec3 m_giGridCounts = glm::ivec3(0);   // probe counts per axis
	float m_giProbeSpacing = HE::kGIProbeMinSpacing; // world units between probes; grows with the scene (GIProbeGrid.h)
	int   m_giProbeCount   = 0;                  // gridCounts.x*y*z
	int   m_giProbesPerRow = 0;                  // atlas tile layout (ceil(sqrt(probeCount)))
	bool  m_giProbeGridBuilt = false;            // built lazily; refit when the scene's geometry leaves it
	HE::GIProbeGridTracker m_giGridTrack; // when to re-check the fit (GIProbeGrid.h)
	int   m_giProbeUpdateCursor = 0;             // round-robin index into [0, probeCount) for frame-sliced updates
	void* m_giProbeUpdatePipeline = nullptr;     // id<MTLComputePipelineState>
	void* m_giIrradianceAtlas = nullptr;         // id<MTLTexture> RGBA16F, read_write (in-place EMA blend)
	void* m_giVisibilityAtlas = nullptr;         // id<MTLTexture> RG16F (mean, mean^2 hit distance), read_write
	void  EnsureGIProbeGrid();                   // fits the grid to the scene AABB; refits on geometry change
	void  EnsureGIProbePipeline();                // builds m_giProbeUpdatePipeline once, only if m_giSupported
	void  EnsureGIProbeAtlas();                   // (re)allocates the 2 atlas textures for the current grid
	void  DestroyGIProbeAtlas();
	// No-op (early return) unless GI is enabled/supported/has a built TLAS. Updates
	// up to probeBudgetPerFrame probes this frame (round-robin), tracing
	// raysPerProbe-ish rays each (== kGIProbeOctSize^2, the gather formulation).
	void  EncodeGIProbeUpdate(void* cmdBuf);

	// Uploaded asset meshes, keyed by asset UUID
	std::unordered_map<HE::UUID, GpuMesh>         m_meshCache;
	// The geometry pool (gpu-driven step 5): every GpuMesh's vertices and indices, in two shared buffers that grow
	// with the pool (a grown buffer is a new one with the old bytes; encoders that hold the old one keep it alive).
	HE::GeometryPool m_geoPool;
	void*            m_geoVB = nullptr;   // id<MTLBuffer> (retained), m_geoPool.vertexCapacity() bytes
	void*            m_geoIB = nullptr;   // id<MTLBuffer> (retained), m_geoPool.indexCapacity() bytes
	// A mesh's bytes into the pool: allocates, grows the buffers if the pool grew, copies. False = no device.
	bool             GeoUpload(GpuMesh& mesh, const void* vertices, size_t vertexBytes, const uint32_t* indices, size_t indexCount);
	// The mesh's range back to the pool once the frames in flight are done with it.
	void             GeoRelease(GpuMesh& mesh);
	std::unordered_map<HE::UUID, GpuSkeletalMesh> m_skeletalMeshCache;
	std::vector<HE::UUID>                 m_pendingMeshInvalidations;
	std::vector<HE::UUID>                 m_pendingTexInvalidations;

	// Base-color textures for MaterialComponent overrides, keyed by material
	// UUID (id<MTLTexture>, retained; nullptr = resolved, no texture).
	// InvalidateMaterial retires the texture and drops the entry.
	std::unordered_map<HE::UUID, void*>    m_materialTexCache;
	std::unordered_map<std::string, void*> m_graphTexCache; // node-graph textures by UUID/path key
	// Runtime Virtual Texture (Thema 333): the big texture arrays of a landscape material are read by the page pass only once its
	// landscape is drawn from the pool, so they sit idle in VRAM (~770 MB for the Mix material). When no normal frame and no
	// page frame has touched an array of >= 64 MB for HE_RVT_ARRAY_IDLE_S seconds (default 20, 0 = never) it is released
	// and reloaded on its next use (the first page after a long pause pays the reload). Keyed like m_graphTexCache.
	struct GraphTexUse { double normal = 0.0, page = 0.0; };
	std::unordered_map<std::string, GraphTexUse> m_graphTexUse;
	double m_graphTexEvictAt = 0.0;
	bool   m_logAfterArrayRelease = false;   // log the device's size once the retired arrays are really gone
	void   EvictIdleGraphArrays();
	uint64_t m_graphTexMissEpoch = 0; // contentEpoch its nullptr misses were taken at (HE::forgetGraphTextureMisses)
	std::unordered_map<std::string, void*> m_uiTexCache;    // UI quad images, same keys, never sRGB

	// ── Offscreen viewport (editor scene view) ──────────────────────────────
	uint32_t m_viewportReqW    = 0;  // requested by the UI, 0 = direct to window
	uint32_t m_viewportReqH    = 0;
	void*    m_viewportColor   = nullptr; // id<MTLTexture> (retained), doubles as ImTextureID
	void*    m_viewportDepth   = nullptr; // id<MTLTexture> (retained)
	void*    m_rvtPageColor    = nullptr; // the pair virtual texture pages are drawn into, one after the other (RenderSceneImage)
	void*    m_rvtPageDepth    = nullptr;
	// Set for the one EncodeFrame RenderSceneImage drives: the scene goes into
	// the offscreen target as always, but the swapchain pass (drawable, ImGui
	// overlay, present) is skipped — a still on request must not flash a black
	// frame on the window it was not asked to touch.
	bool     m_captureOnly     = false;
	// EditorCameraOverride::rawOutput for the frame RenderSceneImage draws: the tonemap writes the HDR colour
	// as it is, and the post effects that would change it are off for that one frame.
	bool     m_rawCapture      = false;
	bool     m_rawSrgb         = false;   // EditorCameraOverride::rawSrgb
	// The primary window's drawable, acquired by WaitForFrame before the frame
	// polled its input and consumed by the swapchain pass of EncodeFrame.
	// id<CAMetalDrawable> (retained) or null. Outlives EncodeFrame's
	// autorelease pool on purpose; a capture-only frame never touches it.
	void*    m_heldDrawable    = nullptr;

	// Textures replaced on viewport resize. The current frame's ImGui draw
	// list (and in-flight GPU work) may still reference the old texture, so
	// it is released a few frames later — never in the frame it was retired.
	struct RetiredTexture { void* texture; int framesLeft; };
	std::vector<RetiredTexture> m_retiredTextures;
	void RetireTexture(void* texture);
	void* MeshPreviewTexture(const HE::UUID& meshId);   // GpuMesh::texture, made on first ask     // hand a retained id<MTLTexture> over
	void AgeRetiredTextures();             // called once per frame
	void DrainRetiredTextures();           // immediate release (shutdown only)

	// ── Debug line overlay ───────────────────────────────────────────────────
	void* m_debugLinePipeline = nullptr; // id<MTLRenderPipelineState>
	std::vector<DebugLine> m_debugLines;
	void  CreateDebugLinePipeline();
	void  EncodeDebugLines(void* renderEncoder, const glm::mat4& viewProj);

	// ── Motion trails (RenderWorld::ribbonBatches) ───────────────────────────
	// No pipeline and no shader of their own: a ribbon carries the ordinary
	// cooked vertex layout in WORLD space, so it is collected into the same
	// blended-draw list the transparency pass already replays and picks up the
	// material's own pipeline where it has one (docs/rope-trail-plan.md §6.2).
	// The staging buffers are retained here because TPDraw holds them as bare
	// pointers; they are released on the NEXT frame's collect, by which time the
	// command buffer that referenced them is long done.
	std::vector<void*> m_ribbonBuffers;   // retained id<MTLBuffer>, vertex/index pairs
	void  CollectRibbonDraws(std::vector<TPDraw>& out, const glm::mat4& viewProj,
	                         const glm::vec3& cameraPos);
	void  ReleaseRibbonBuffers();

	// ── Per-frame upload ring (perf audit B6) ───────────────────────────────
	// Instance matrices, clustered-light lists and debug lines used to get a
	// fresh MTLBuffer each, hundreds per frame. They now take a slice of a
	// long-lived shared chunk: EncodeFrame opens the ring's frame after creating
	// its command buffer, and a completion handler on that (last) command buffer
	// returns the frame's chunks. Held by shared_ptr so the handler outlives the
	// renderer. Chunk i's buffer is m_uploadRingBufs[i] (CFBridgingRetain'd).
	std::shared_ptr<HE::FrameUploadRing> m_uploadRing = std::make_shared<HE::FrameUploadRing>();
	std::vector<void*> m_uploadRingBufs;
	// Space for `len` bytes on the GPU for THIS frame: returns the CPU pointer to
	// fill, the buffer (borrowed id<MTLBuffer>) and the byte offset to bind it
	// at. Outside an open ring frame (previews, thumbnails) it falls back to a
	// fresh buffer, the old behaviour. Null only if Metal refuses the buffer.
	void* UploadTransient(size_t len, void*& outBuf, size_t& outOffset);
	// Same, filled with a copy of `data`; false (nothing bound) only on failure.
	bool  UploadTransientBytes(const void* data, size_t len, void*& outBuf, size_t& outOffset);
	// {viewProj * model, model} per instance, written into the ring (in parallel for a big run).
	bool  UploadMvpModel(const std::vector<glm::mat4>& models, const glm::mat4& viewProj,
	                     void*& outBuf, size_t& outOffset);
	// The same for a GeometryPass batch, read from its spans in place when it has them.
	bool  UploadMvpModel(const DrawCall& dc, const glm::mat4& viewProj, void*& outBuf, size_t& outOffset);
	void  ReleaseUploadRing();

	// ── GPU scene tables (gpu-driven step 4) ──────────────────────────────────
	// The static mesh objects as flat tables in private buffers (GpuSceneMirror): after the
	// frame's walk and bound refine, only the ranges that changed are copied in, through
	// the upload ring and a blit. Nothing reads them yet (GPU culling, step 7).
	HE::GpuSceneMirror m_gpuScene;
	void*  m_gpuSceneBufs[HE::GpuSceneMirror::TableCount] = {};
	size_t m_gpuSceneCap[HE::GpuSceneMirror::TableCount]  = {};
	void  UploadGpuScene(void* cmdBuf);
	void  ReleaseGpuScene();

	// ── Bindless material textures (gpu-driven step 6, HE_BINDLESS_MATERIALS=1) ───────────
	// The argument buffer of the material shaders' bindless variant (MaterialShaderLibrary::bindlessSource): one
	// MTLResourceID per dense texture id of the GPU scene (GpuSceneMirror::textureUuids), slot 0 the white default.
	// Filled after the material table; a slot follows its texture when it is uploaded or replaced.
	bool   m_bindlessMaterials = false;   // the switch AND tier-2 argument buffers
	uint64_t m_bindlessDraws   = 0;       // draws that took the bindless variant (logged at shutdown)
	void*  m_bindlessArgBuf    = nullptr; // id<MTLBuffer>, shared
	size_t m_bindlessArgCap    = 0;       // slots
	std::vector<void*> m_bindlessTex;     // the id<MTLTexture> each slot holds now (unretained; the caches own them)
	std::vector<std::pair<void*, int>> m_bindlessRetired;   // grown-out buffers, released after the frames in flight
	void  UpdateBindlessTextures();
	// Before a bindless draw on `encoder`: the textures made resident, the argument buffer, the table and the two
	// samplers bound. Once per encoder (the caller keeps the flag).
	void  BindBindlessForEncoder(void* encoder);
	// The draw's ids for a bindless pipeline: its material and its mesh's own material (fragment buffer 10).
	// False = the material is not in the table as GPU-path (not resident, translucent or classic): draw classic.
	bool  BindlessDrawIds(const HE::UUID& material, const HE::UUID& mesh, uint32_t ids[2]) const;

	// ── GPU weather particles (compute simulation + vertex-pull billboards) ──
	// A fixed camera-following rain/snow pool lives in one MTLBuffer (interleaved
	// float4(pos,life) + float4(vel,seed) = 32 B/particle). A compute kernel
	// integrates + recycles it in place once per frame; an attribute-less instanced
	// triangle-strip pulls the buffer in the vertex stage and expands camera-facing
	// billboards. Mirrors the OpenGL transform-feedback path (compute instead of TF).
	void* m_particleSimPipeline  = nullptr; // id<MTLComputePipelineState>
	void* m_particleDrawPipeline = nullptr; // id<MTLRenderPipelineState> (blended billboard)
	void* m_particleBuffer       = nullptr; // id<MTLBuffer>, the pool
	int   m_particleCapacity     = 0;
	bool  m_particleSeeded       = false;
	GpuParticleParams m_gpuParticleParams;  // latest params pushed from the scene tick
	void  CreateParticlePipeline();
	void  EnsureParticleBuffer(int count);
	void  SeedParticleBuffer(int count);
	void  SimulateGpuParticles(void* cmdBuf);                            // compute dispatch
	void  DrawGpuParticles(void* renderEncoder, const glm::mat4& viewProj,
	                       const glm::vec3& camPos);                     // billboard draw

	// ── World-scale landscape (Thema 326, step 2 part B) ─────────────────────
	// EncodeScene asks the application's provider (IRenderer::SetLandscapeProvider) once for the frame of the camera the scene pass rasterises
	// with, and EncodeLandscape encodes it into that pass, after the skinned meshes and before the sky. Forward geometry: no shadows, SSAO or GI, not in the G-buffer.
	void EncodeLandscape(void* renderEncoder, const glm::mat4& viewProj, HE::LandscapeRenderFrame& frame);
	// SetRvtTileGround: the consumer and the absolute XZ rectangle its pages cover. TakeRvtTilePatches moves the frame's patches that
	// lie wholly inside into `inside` (drawn with the consumer); false: none, or the consumer cannot be drawn now.
	HE::UUID   m_tileRvtConsumer{};
	glm::dvec2 m_tileRvtMin{ 0.0 }, m_tileRvtMax{ 0.0 };
	float      m_tileRvtNearM = 0.0f;   // patches nearer than this keep the ground's own material (native near view)
	bool TakeRvtTilePatches(HE::LandscapeRenderFrame& frame, bool gbuffer, std::vector<HE::LandscapeRenderPatch>& inside);
	// SetRvtTileGroundFar: the second tier. Of the patches the first left, those wholly inside this rectangle (no near view here).
	HE::UUID   m_tileRvtFarConsumer{};
	glm::dvec2 m_tileRvtFarMin{ 0.0 }, m_tileRvtFarMax{ 0.0 };
	bool TakeRvtTilePatchesFar(HE::LandscapeRenderFrame& frame, bool gbuffer, std::vector<HE::LandscapeRenderPatch>& inside);
	GpuMesh  m_giLandMesh;                       // the tile landscape's GI height clipmap as a mesh with its BLAS (EncodeGIAccelBuild)
	uint64_t m_giLandMeshVersion = 0;            // GiHeightfield::version it was made from
	GpuMesh  m_giLandFarMesh;                    // the ground past the clipmap (RenderWorld::tileLandscapeFar), the clipmap's rectangle cut out
	uint64_t m_giLandFarVersion = 0;             // the far field's version and the clipmap's (the hole) it was made from
	uint64_t m_giLandFarHole = 0;
	HE::UUID m_landscapeMaterialLoadTried{};     // the group material this renderer tried to load from its path
	bool EnsureLandscape();
	static constexpr int kLandscapePassKinds = 5;   // shadow, GI pre-pass, SSAO position, SSAO position + normal + depth, velocity
	void EncodeLandscapePass(void* renderEncoder, const glm::mat4& clip, int kind, const glm::mat4& aux0 = glm::mat4(1.0f), const glm::mat4& aux1 = glm::mat4(1.0f));
	void* m_landscapePassPipeline[kLandscapePassKinds] = {};   // the ground's vertex stage for each of those targets
	bool  m_landscapePassTried[kLandscapePassKinds] = {};
	void* GetOrBuildLandscapeMaterialPipeline(const HE::UUID& materialId, bool gbuffer = false);
	void* BindLandscapeMaterial(void* renderEncoder, const HE::LandscapeRenderFrame& frame, bool gbuffer, const HE::UUID* use = nullptr);
	bool  EncodeLandscapeGBuffer(void* renderEncoder, const glm::mat4& viewProj);
	bool  m_landscapeInGBuffer = false;          // this frame's G-buffer pass drew the ground: the scene pass does not draw it again
	std::unordered_map<uint64_t, void*> m_landscapeMaterialPipelines;   // key = the material's shader key, salted; null = does not build
	MetalLandscape m_landscape;
	bool           m_landscapeFailed = false;   // init failed once: not tried again

	MetalShaderManager m_shaderManager;
};
