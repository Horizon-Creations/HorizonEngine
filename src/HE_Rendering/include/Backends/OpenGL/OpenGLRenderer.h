#pragma once
#include <chrono>
#include <cstdint>
#include <Renderer/IRenderer.h>
#include <MaterialGraph/MaterialParamLimits.h> // kMatParamFloats / kMatParamBytes
#include "OpenGLShaderManager.h"
#include "OpenGLLandscape.h"   // the world-scale landscape (Thema 326)
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/TemporalAA.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/FrameCull.h>
#include <HorizonRendering/ShadowCache.h>
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/SkinBounds.h>
#include <HorizonRendering/OcclusionCuller.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderGraph.h>
#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/GeometryPool.h>   // GpuMesh::geo (step 27)
#include <HorizonRendering/GpuCullBuckets.h> // the buckets the GPU cull draws (step 27)
#include <HorizonRendering/RenderConstants.h>
#include <HorizonRendering/GiBvh.h>
#include <HorizonRendering/GiBlasStore.h>
#include <HorizonRendering/GIProbeGrid.h>
#include <Math/AABB.h>
#include <Types/UUID.h>
#include <material/MaterialShaderLibrary.h> // shared cross-backend material shader layer
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <string>

struct SDL_Window;
struct MaterialShaderVariant; // ContentManager/Assets.h — baked per-backend material shader
struct ParticleShaderVariant; // ContentManager/Assets.h — baked per-backend particle shader
namespace HE { struct ClusterLightBuild; } // HorizonRendering/LightPacking.h

class OpenGLRenderer : public IRenderer
{
public:
	OpenGLRenderer();
	~OpenGLRenderer();
	void Initialize(HE::Window* window) override;
	void Shutdown()                      override;
	void Render()                        override;
	Capabilities GetCapabilities() const override;
	// GPU timing stays unavailable on macOS GL (timestamp queries are unreliable —
	// reported as gpuFrameMs = -1), but the CPU render counters are filled so the
	// profiler/editor show draws/triangles/visible/total on the GL backend too.
	FrameGpuStats GetFrameGpuStats() const override;

	void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height) override;
	void  DestroyImGuiTexture(void* handle) override;
	void  SetMoonTexture(const void* rgba8Pixels, int width, int height) override;

	void  SetViewportSize(uint32_t width, uint32_t height) override;
	void* GetViewportTexture() override;
	bool  CaptureViewport(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) override;
	// Runtime Virtual Texture (Thema 333, docs/rvt-design-2026-11-04.md): the page pool, one page table per consumer
	// material, the per-landscape material swap. A page is RenderSceneImage's raw frame blitted (flipped: GL stores the
	// picture bottom-row-first, the pool top-row-first) into a pool slice.
	bool  CreateRvtPool(uint32_t slots, uint32_t pagePx) override;
	void  DestroyRvtPool() override;
	bool  ReadbackRvtSlot(int layer, uint32_t slot, std::vector<uint8_t>& rgba) override;
	// HE_RVT_PACK (Thema 333 step 10): the hot pool's normal/surface layers hold two channels, not four. 0xFu once
	// CreateRvtPool never set it (A/B switch HE_RVT_PACK=0, or before the pool exists).
	uint32_t RvtLayerChannels(int layer) const override;
	bool  SetRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<std::vector<uint32_t>>& mips) override;
	bool  UpdateRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<const std::vector<uint32_t>*>& mips,
	                         const std::vector<RvtTableRoot>& roots) override;
	bool  ReadbackRvtPageTable(const HE::UUID& consumerMaterial, std::vector<std::vector<uint32_t>>& mips) override;
	// The tile landscape's ground under a virtual texture: the consumer and the absolute XZ rectangle its pages cover
	// (DrawLandscape splits the frame's patches with HE::splitRvtTilePatches).
	void  SetRvtTileGround(const HE::UUID& consumerMaterial, const glm::dvec2& minXZ, const glm::dvec2& maxXZ, float nativeNearM) override
	{ m_tileRvtConsumer = consumerMaterial; m_tileRvtMin = minXZ; m_tileRvtMax = maxXZ; m_tileRvtNearM = nativeNearM; }
	HE::UUID   m_tileRvtConsumer{};
	glm::dvec2 m_tileRvtMin{ 0.0 }, m_tileRvtMax{ 0.0 };
	float      m_tileRvtNearM = 0.0f;
	// The second, coarser tier around it: the patches the first left that lie wholly inside this rectangle.
	void  SetRvtTileGroundFar(const HE::UUID& consumerMaterial, const glm::dvec2& minXZ, const glm::dvec2& maxXZ) override
	{ m_tileRvtFarConsumer = consumerMaterial; m_tileRvtFarMin = minXZ; m_tileRvtFarMax = maxXZ; }
	HE::UUID   m_tileRvtFarConsumer{};
	glm::dvec2 m_tileRvtFarMin{ 0.0 }, m_tileRvtFarMax{ 0.0 };
	void  ReleaseRvtConsumer(const HE::UUID& consumerMaterial) override;
	bool  RenderSceneImage(const EditorCameraOverride& camera, uint32_t width, uint32_t height,
	                       std::vector<uint8_t>& rgba) override;
	void  InvalidateMaterial(const HE::UUID& materialId) override;
	void  WarmupMaterials(const std::vector<HE::UUID>& materialIds) override;
	void  WarmupMeshes(const std::vector<HE::UUID>& meshIds) override;
	void* RenderMaterialPreview(ContentManager& cm, const HE::UUID& materialId,
	                            uint32_t size, float yaw, float pitch, float dist,
	                            int shape = 0, const HE::UUID& meshId = HE::UUID{},
	                            float timeSeconds = -1.0f) override;
	bool  SupportsTessellation() const override { return m_tessSupported; }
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
	bool  RenderUIImage(const std::vector<UIRenderObject>& uiObjects,
	                    uint32_t width, uint32_t height,
	                    const glm::vec4& clear, std::vector<uint8_t>& rgba) override;
	void* RenderUIPreview(const std::vector<UIRenderObject>& uiObjects,
	                      uint32_t width, uint32_t height,
	                      const glm::vec4& clear, uint32_t slot) override;
	void  InvalidateMesh    (const HE::UUID& meshId)     override;
	void  InvalidateTexture (const HE::UUID& textureId)  override;
	void  SetBloomSettings(const BloomSettings& settings) override;
	void  SetDepthOfFieldSettings(const DepthOfFieldSettings& settings) override;
	void  SetMotionBlurSettings(const MotionBlurSettings& settings) override;
	void  SetQualitySettings(const QualitySettings& settings) override;
	void  SetSSAOSettings(const SSAOSettings& settings) override;
	void  SetShadowSettings(const ShadowSettings& settings) override;
	void  SetAntiAliasingSettings(const AntiAliasingSettings& settings) override;
	void  SetGISettings(const GISettings& settings) override;
	void  SetGIReflectionSettings(const GIReflectionSettings& settings) override;
	void  SetSSRSettings(const SSRSettings& settings) override;
	void  SetOcclusionCullingSettings(const OcclusionCullingSettings& settings) override;
	void  SetShadowDebug(bool on) override { m_debugShadowCascades = on; }
	void  SetGpuParticleParams(const GpuParticleParams& p) override;
	void  SetDebugLines(const std::vector<DebugLine>& lines) override;

	// View mode (IRenderer::SetViewMode) as the two questions the passes ask.
	// Wireframe is drawn unlit — shaded edges say nothing a flat edge does not,
	// and the flat one reads far better against the sky. Mirrors Metal.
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

private:
	// Per-frame render counters (main thread), reset + filled by the scene render
	// and returned by GetFrameGpuStats. draws/tris count actual GL draws (instanced
	// batches = 1 draw, tris scaled by instance count); visible/total = culled vs
	// extracted static objects.
	struct FrameCounters { uint32_t draws = 0, tris = 0, visible = 0, total = 0, occlusionCulled = 0; };
	FrameCounters m_counters;

	// ── GPU timing (profiler per-pass trace) ────────────────────────────────
	// Real per-pass + whole-frame GPU time via GL timer queries: GL_TIME_ELAPSED
	// per pass (exact, exclusive, additive on an immediate-mode GPU — no TBDR
	// overlap, so the sum is meaningful) + a GL_TIMESTAMP pair for the whole frame.
	// Results come back 1–N frames late, so a small ring of query-sets is recycled
	// and reaped when a slot comes back around (no stall); a single-frame / detailed
	// capture does glFinish + same-frame reap so its numbers are that exact frame.
	// Active only while the profiler is recording or its live HUD is open (zero cost
	// otherwise). Disabled on Apple GL, where timestamp queries are unreliable
	// (m_gpuTimerSupported = false): there a detailed / single-frame capture times the
	// passes with glFinish around each one instead (m_gpuFb*), and other frames report
	// gpuFrameMs = -1.
	struct GpuTimerPass { const char* name = ""; unsigned int query = 0; };
	struct GpuTimerSlot
	{
		unsigned int              tsStart = 0, tsEnd = 0; // GL_TIMESTAMP pair (whole frame)
		std::vector<unsigned int> pool;                  // reusable GL_TIME_ELAPSED query ids
		std::vector<GpuTimerPass> passes;                // (name, query) issued this use
		size_t   poolUsed   = 0;                         // high-water of pool used this frame
		uint64_t frameIdx   = 0;
		bool     pending    = false;                     // has un-reaped results
	};
	GpuTimerSlot  m_gpuSlots[HE::kGpuTimerRing];
	bool          m_gpuTimerSupported   = false;  // false on Apple GL (unreliable)
	bool          m_gpuTimerInit        = false;  // timestamp queries allocated
	uint64_t      m_gpuFrameIdx         = 0;
	int           m_gpuCurSlot          = -1;     // slot in flight this frame (-1 = none)
	bool          m_gpuTimingActive     = false;  // whole-frame timing this (primary) frame
	bool          m_gpuWasActive        = false;  // timing was active last frame (fresh-activation edge)
	bool          m_gpuPerPass          = false;  // per-pass GL_TIME_ELAPSED this frame
	bool          m_gpuDetailed         = false;  // glFinish + same-frame reap this frame
	int           m_gpuActiveQuery      = -1;     // pool index of the open elapsed query (-1 none)
	FrameGpuStats m_lastGpuStats;                 // newest reaped GPU times (merged w/ counters)
	// glFinish fallback for a context without timer queries (see GpuTimerBeginFrame).
	bool          m_gpuFbActive         = false;  // this frame's passes are timed by draining the GPU
	bool          m_gpuFbInPass         = false;
	const char*   m_gpuFbName           = "";
	std::chrono::steady_clock::time_point m_gpuFbFrameStart, m_gpuFbPassStart;
	std::vector<GpuPassTime> m_gpuFbPasses;

	void GpuTimerBeginFrame();   // primary Render() only: latch flags, recycle+reap a slot, tsStart
	void GpuTimerEndFrame();     // tsEnd, mark pending; detailed → glFinish + same-frame reap
	bool GpuTimerBeginPass(const char* name); // begin a GL_TIME_ELAPSED query; true if one was begun
	void GpuTimerEndPass();
	void GpuTimerReap(GpuTimerSlot& slot);    // read a slot's results into m_lastGpuStats
	void DestroyGpuTimer();
	// RAII pass timer: pairs Begin/EndPass across early-returns so an unbalanced
	// begin (→ GL_INVALID_OPERATION on the next glBeginQuery) is impossible.
	struct GpuPassScope
	{
		OpenGLRenderer* r; bool active;
		GpuPassScope(OpenGLRenderer* r_, const char* name) : r(r_), active(r_->GpuTimerBeginPass(name)) {}
		~GpuPassScope() { if (active) r->GpuTimerEndPass(); }
		GpuPassScope(const GpuPassScope&) = delete;
		GpuPassScope& operator=(const GpuPassScope&) = delete;
	};

	// GPU-side mesh, uploaded on first sight from ContentManager data.
	struct GpuMesh
	{
		unsigned int vao        = 0;
		unsigned int vbo        = 0;   // 0 for a pooled mesh (geo valid): its vertices are in the pool's vertex buffer
		unsigned int ebo        = 0;   // likewise
		int          indexCount = 0;
		unsigned int texture    = 0;   // base color, 0 = none
		HE::AABB     localBounds;      // object-space bounds for culling
		// A static mesh of a GPU-driven context (GL 4.3+, step 27) lives in the geometry pool: its VAO reads the pool's buffers
		// at its range, and GL has no index-buffer offset to bind, so every draw adds this (bytes) to its index pointer.
		HE::GeometryPool::Range geo;
		uint32_t     ibOffset   = 0;
		// The `indices` argument of a draw of the mesh from index `first` on.
		const void*  indices(uint32_t first = 0) const
		{ return reinterpret_cast<const void*>(uintptr_t(ibOffset) + uintptr_t(first) * sizeof(uint32_t)); }
	};

	// GPU-side skeletal mesh: same as GpuMesh but has separate VBOs for bone
	// IDs (uvec4, integer attrib) and bone weights (vec4, float attrib).
	struct GpuSkeletalMesh
	{
		unsigned int vao         = 0;
		unsigned int vbo         = 0;   // interleaved: pos(3)+norm(3)+uv(2) float
		unsigned int boneIdVbo   = 0;   // 4 × uint32 per vertex  → attrib loc 3
		unsigned int boneWgtVbo  = 0;   // 4 × float  per vertex  → attrib loc 4
		unsigned int ebo         = 0;
		int          indexCount  = 0;
		uint32_t     vertexCount = 0;
		unsigned int texture     = 0;
		HE::AABB     localBounds;
	};

	void CreateUnlitPipeline();
	void CreateSkinnedPipeline();
	void CreateInstancedPipeline();
	void UpdateSkyEnvCube(const glm::vec3& sunDir); // rebuild the IBL cubemap on sun move
	// displayW/H > the scene size: FSR 1 (Render(), render scale < 1) — the scene and the post chain run at width x
	// height, EASU + RCAS bring the AA pass's result to displayW x displayH in the bound target, the UI is laid out and
	// drawn there. 0 (every other caller): the scene's own size, no extra pass.
	void DrawScene(int width, int height, int displayW = 0, int displayH = 0);
	HE::ReprojectionOrigin m_reprojOrigin;   // after the walk: SSR, GI, fog, motion blur follow a floating-origin shift
	// ── Reversed-Z (Thema 384 Schritt 3) ────────────────────────────────────────────────────────
	// Only where the context has glClipControl (4.5 / ARB_clip_control) and HE_GL_NO_CLIP_CONTROL is not 1; GL 4.1 (macOS)
	// keeps the standard depth, every path below is then exactly what it was. On: DrawScene's camera passes rasterise with
	// HE::reversedZProjection (near 1, far 0, ZERO_TO_ONE, D32F, GREATER, clear 0), the shadow maps keep standard depth
	// (SetCameraDepth(false) around them), everything outside DrawScene (previews, thumbnails, UI) stays standard.
	bool         m_reversedZ   = false;
	bool         m_cameraDepth = false;   // the context is in the camera convention right now (inside DrawScene, outside its shadow passes)
	// Switches the context's depth convention between the camera passes' (true) and the standard one (false): clip control,
	// the clear value and the default depth function. No-op without m_reversedZ.
	void         SetCameraDepth(bool camera);
	// Depth tests and clears for whichever convention is active: a function shared by the scene and a preview (debug lines,
	// the sky, the landscape) then follows its caller.
	unsigned int DepthLess() const;     // GL_LESS, GL_GREATER in the camera convention
	unsigned int DepthLequal() const;   // GL_LEQUAL, GL_GEQUAL in the camera convention
	float        FarDepth() const { return m_cameraDepth ? 0.0f : 1.0f; }   // what a depth / NDC-depth target clears to
	unsigned int DepthFormat() const;   // GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT32F under m_reversedZ (camera depth attachments)
	// The camera's raster matrices: HE::reversedZProjection(projection) under m_reversedZ, the extractor's GL one otherwise.
	glm::mat4    CameraRasterProj() const;
	glm::mat4    CameraRasterViewProj() const;
	// A hand-written GLSL source of a camera-depth reader with the reversed-Z prelude after its #version: heGlNdcZ(d) (the
	// depth buffer's value -> NDC z), heGlIsFar(d), HE_GL_NEAR_NDC_Z, and HE_REVERSED_Z itself under m_reversedZ.
	std::string  ReversedZSource(const char* src) const;
	// The procedural sky as a fullscreen pass into the currently bound target.
	// Shared by the scene frame and the world preview — there is one sky, and a
	// cheaper stand-in for the preview was tried and looked like one.
	// `allowLowResClouds` is false for previews (the quarter-res pre-pass rebinds
	// its own FBO/viewport, which an offscreen render must not do mid-pass).
	void DrawSkyFullscreen(const glm::mat4& invViewProj, const glm::vec3& sunDir,
	                       const glm::vec3& camPos,
	                       const IRenderer::EnvironmentSettings& env,
	                       bool allowLowResClouds, int pw, int ph);
	// The 3D clouds over the opaque geometry: the slab is marched up to each opaque surface
	// and blended over the lit scene, so clouds are objects in the world (a peak stands in
	// front of the clouds behind it, the clouds in front of it cover it, flying over the deck
	// shows the terrain through them) rather than a backdrop for the sky pixels only.
	// `sceneDepthTex` is the opaque depth of the CURRENTLY BOUND frame buffer (m_hdrDepth).
	// Runs on the sky program's uniforms as DrawSkyFullscreen left them THIS frame, so it must
	// follow that call; anything drawn in between (the transparent draws that lie behind the
	// deck) is covered by it.
	void DrawCloudsOverGeometry(const IRenderer::EnvironmentSettings& env, unsigned int sceneDepthTex);

	// ── Per-frame scene lighting + CSM uniforms (one block, three programs) ──
	// The unlit, instanced and skinned programs are all linked from the shared
	// kUnlitFS text, so they declare byte-identical light/shadow uniforms and
	// only the location integers differ. One location set per program + one
	// writer, instead of three copies of the fill loop inside DrawScene.
	struct SceneLightingLocs
	{
		int lightCount, lightPos, lightDir, lightColor, lightParams, cameraPos;
		int shadowEnabled, shadowDebug, cascadeVP, cascadeSplits, cameraFwd, shadowMap;
		int localShadowMap, localShadowVP;
		int shadowBias;   // vec2 (slope, min) — the project's ShadowSettings bias pair
		int unlit;        // 1 = base colour only (Unlit / Wireframe view mode)
		// Clustered point/spot gate + grid (uClusterParams/uClusterCamFwd). -1 in
		// a program built without HE_CLUSTERED, so the writes are no-ops there.
		int clusterParams, clusterCamFwd;
	};
	// The per-frame shadow inputs the block needs (all DrawScene locals).
	struct SceneShadowFrame
	{
		const float* cascadeVPData;  // kGLCsmCascades contiguous mat4 (GL clip space)
		glm::vec4    cascadeSplits;  // xyz = far distance per cascade, w = count
		glm::vec3    cameraFwd;      // world forward, for planar cascade selection
		const float* localVPData;    // nLocalLayers contiguous mat4
		int          nLocalLayers;
		bool         shadows;
		bool         localShadows;
	};
	// `clusters` = this frame's cluster build (params.x == 0 → window only).
	void BindSceneLighting(const SceneLightingLocs& locs, const SceneShadowFrame& frame,
	                       const HE::ClusterLightBuild& clusters) const;
	// Links one of the three scene programs (vertex `vsSrc` + the shared
	// kUnlitFS). On the clustered path (m_forwardClustered) both stages are
	// GLSL 4.30 with HE_CLUSTERED; a compile/link failure there warns and
	// falls back to the 4.10 window build. The caller checks the link status.
	unsigned int LinkSceneProgram(const char* vsSrc, const char* what);
	// (Re)creates the offscreen viewport FBO at the requested size.
	void EnsureViewportTarget();
	void DestroyViewportTarget();
	// Returns the GPU mesh for the asset, uploading it on first use.
	// nullptr when the UUID is invalid or the asset is not loaded.
	const GpuMesh*         ResolveMesh        (const HE::UUID& assetId);
	const GpuSkeletalMesh* ResolveSkeletalMesh(const HE::UUID& assetId);

	// Resolves the base-color texture of an explicit MaterialComponent override,
	// uploading it on first sight and caching by material UUID. Returns true if
	// the material was found (outTex may still be 0 = material has no texture);
	// false when the UUID is null or the material is not loaded yet.
	bool ResolveMaterialTexture(const HE::UUID& materialId, unsigned int& outTex);
	// `array` = a sampler2DArray slot (Thema 158) → GL_TEXTURE_2D_ARRAY, white
	// array when missing. Bind the result with BindGraphTexture.
	unsigned int ResolveGraphTexture(const HE::UUID& id, const std::string& path, bool array = false);
	void         BindGraphTexture(unsigned int tex);
	// A UI quad's image: same asset, uploaded without the sRGB decode, because
	// the UI pass writes sRGB numbers straight to the target (Thema 107).
	unsigned int ResolveUITexture(const HE::UUID& id, const std::string& path);

	// Resolves a material override's PBR scalars (baseColor/metallic/roughness/
	// opacity). Returns true if the material is loaded; leaves the outputs
	// untouched otherwise (caller keeps its defaults).
	bool ResolveMaterialParams(const HE::UUID& materialId,
	                           glm::vec3& outBaseColor, float& outMetallic, float& outRoughness,
	                           float& outOpacity);

	SDL_Window* m_primarySdlWindow = nullptr;   // needed to restore current context
	void*       m_glContext        = nullptr;   // borrowed — owned by primary HE::Window
	// Secondary windows: SDL_Window* → shared SDL_GLContext (owned here)
	std::unordered_map<SDL_Window*, void*> m_secondaryContexts;
	OpenGLShaderManager m_shaderManager;

	// ── Scene rendering ─────────────────────────────────────────────────────
	RenderExtractor m_extractor;
	RenderWorld     m_renderWorld;
	FrustumCuller   m_culler;
	// Refines m_visible after the camera frustum cull (never the shadow
	// cull — a caster off-screen or behind a wall still shadows what is seen).
	OcclusionCuller m_occlusionCuller;
	RenderSorter    m_sorter;
	RenderGraph     m_renderGraph;   // pass pipeline (GeometryPass today)
	CommandBuffer   m_cmds;          // draw calls produced this frame
	std::vector<uint8_t>  m_visible;       // per-frame culling results
	FrameCull             m_frameCull;     // DrawScene's refined bounds, the culls over them and the scene box
	void RefineObjectBounds();   // the real mesh bound of every object of the walk, once per walk (m_frameCull)
	std::vector<uint32_t> m_sortedIndices; // per-frame draw order

	// Unlit pipeline + built-in cube (fallback for entities whose mesh
	// asset is missing or not loaded)
	unsigned int m_unlitProgram   = 0;

	// Per-material GL programs cross-compiled from MaterialAsset::customShaderFragGlsl via
	// the shared MaterialShaderLibrary (→ GLSL 410, attribute vertex + lighting-UBO fragment).
	// Same VAO/attribs as the unlit program; per-object + lighting fed via UBOs (blocks
	// "U" @ binding 1, "HeLighting" @ binding 0). Selected per-draw in the opaque loop.
	HE::MaterialShaderLibrary                  m_matShaderLib;
	std::unordered_map<uint64_t, unsigned int> m_materialPrograms; // hash → program (0 = failed)
	unsigned int m_matObjUBO   = 0;  // per-object U   (mvp/model/color/flags/pbr), 176 B
	unsigned int m_matLightUBO = 0;  // HeLighting     (sunDir/sunColor/ambient/camPos), 64 B
	unsigned int m_matParamUBO = 0;  // HeParams       (exposed graph parameters), 256 B
	unsigned int m_matUIUBO    = 0;  // HeUI           (the element under the pixel), 48 B
	// Material-preview target (RenderMaterialPreview) — a small dedicated FBO + a
	// lazily-built unit sphere, independent of the main viewport.
	unsigned int m_previewFBO = 0, m_previewColor = 0, m_previewDepth = 0;
	int          m_previewSize = 0;
	unsigned int m_previewVAO = 0, m_previewVBO = 0, m_previewIBO = 0;
	int          m_previewIdxCount = 0;
	int          m_previewShape    = -1; // which primitive the VBO/IBO hold (-1 = none)
	// Per-draw UBO-upload dedup: the lighting UBO is frame-constant (upload once per
	// frame), and HeParams rarely changes (upload only when its 64 floats differ from
	// what the UBO already holds — still correct for per-entity param overrides).
	bool         m_matLightUploadedThisFrame = false;
	float        m_lastMatParams[HE::kMatParamFloats] = { 0 };
	bool         m_haveMatParams = false;

	// Skeletal-mesh-preview target (RenderSkeletalPreview) — own dedicated FBO,
	// independent of both the main viewport and the material-preview target
	// (different vertex layout/program, may be a different size). Deliberately a
	// MINIMAL self-contained skinning shader (fixed sun+ambient, no shadow/SSAO/
	// fog/sky-env) rather than the full scene-integrated m_skinnedProgram — same
	// "isolated preview, own tiny lighting model" idea as the material preview.
	unsigned int m_skelPreviewFBO = 0, m_skelPreviewColor = 0, m_skelPreviewDepth = 0;
	int          m_skelPreviewW = 0;
	int          m_skelPreviewH = 0;
	unsigned int m_skelPreviewProgram = 0;
	int          m_uSkelPvMVP = -1, m_uSkelPvModel = -1, m_uSkelPvBones = -1;
	int          m_uSkelPvColor = -1, m_uSkelPvHasTex = -1;
	// Optional sun for the world preview (w == 0 = the fixed studio light every
	// thumbnail was rendered with — see the shader).
	int          m_uSkelPvSun = -1, m_uSkelPvSunColor = -1, m_uSkelPvAmbient = -1;
	// Simple immediate-mode line pass for the bone overlay, drawn into the same
	// target right after the skinned mesh (own tiny program — DebugDrawBuffer's
	// pipeline targets the backbuffer scene, not an arbitrary offscreen FBO).
	unsigned int m_skelPreviewLineProgram = 0, m_skelPreviewLineVAO = 0, m_skelPreviewLineVBO = 0;
	int          m_uSkelPvLineMVP = -1;
	// Compile the skinning + line programs (and the line VAO/VBO) once. Both the
	// skeletal preview and the world preview need them, and a second copy of the
	// compile block is exactly how the two would drift apart.
	bool EnsureSkelPreviewPrograms();
	// Same for the unskinned kMeshPreview* program.
	bool EnsureMeshPreviewProgram();

	// World-preview target (RenderWorldPreview) — its own FBO again, for the same
	// reason as all the others: the Class Editor's viewport is live at the same
	// time as thumbnails are being rendered. ONE target PER SLOT: slot 0 serves
	// the asset tabs (only one of those is ever active), the others the editor's
	// secondary Scene viewports, which are all live in the same frame and would
	// otherwise overwrite one another before ImGui shows any of them. Unlike
	// the per-asset previews this one clears to an opaque gray and draws a
	// ground plane + grid, so it reads as a scene view.
	// Two targets, mirroring the scene: the pass renders HDR (sky radiance and a
	// sun at intensity 2.2 both run past 1.0), then the tonemap resolves into the
	// 8-bit texture ImGui shows. Writing HDR straight into 8 bits is what made
	// the first sky-lit preview a uniformly white mesh under a blown-out sky.
	struct WorldPreviewTarget
	{
		unsigned int fbo = 0, hdr = 0, depth = 0;
		unsigned int ldrFBO = 0, color = 0;
		int          w = 0;
		int          h = 0;
	};
	WorldPreviewTarget m_worldPreview[kWorldPreviewSlots];

	// Particle-preview target (RenderParticlePreview) — own dedicated FBO; camera-
	// facing billboard quads via gl_VertexID (no per-vertex buffer, matching the
	// fullscreen-tri convention used elsewhere in this file), one dynamic instance
	// buffer of {pos3,size1,color3,alpha1} re-uploaded every call.
	unsigned int m_particlePreviewFBO = 0, m_particlePreviewColor = 0, m_particlePreviewDepth = 0;
	int          m_particlePreviewSize = 0;
	unsigned int m_particlePreviewProgram = 0, m_particlePreviewInstVBO = 0, m_particlePreviewVAO = 0;
	int          m_uPPvViewProj = -1, m_uPPvCamRight = -1, m_uPPvCamUp = -1, m_uPPvHasTex = -1;

	// ── Content-Browser thumbnails (RenderAssetThumbnail) ────────────────────
	// Its own FBO, deliberately NOT any of the preview targets above: a thumbnail
	// is rendered while the Material Editor may be showing its live preview, and
	// sharing m_previewFBO would replace that preview's contents with whatever
	// asset the grid happened to ask for. Read back to RGBA8 and cached by the
	// editor, so this target only ever holds one thumbnail at a time.
	unsigned int m_thumbFBO = 0, m_thumbColor = 0, m_thumbDepth = 0;
	int          m_thumbSize = 0;
	// RenderUIPreview's targets, one per slot (IRenderer::kUIPreviewSlots).
	struct UIPreviewTarget { unsigned int fbo = 0, color = 0, depth = 0; int w = 0, h = 0; };
	UIPreviewTarget m_uiPreview[IRenderer::kUIPreviewSlots];
	// Unlit-ish mesh program shared by the mesh thumbnails and by materials that
	// have no node graph (built-in PBR): pos/normal/uv in, fixed sun + ambient
	// plus a roughness/metallic-driven highlight, so a flat material still reads
	// as a shaded sphere instead of a silhouette.
	unsigned int m_meshPreviewProgram = 0;
	int          m_uMeshPvMVP = -1, m_uMeshPvModel = -1, m_uMeshPvColor = -1;
	int          m_uMeshPvHasTex = -1, m_uMeshPvCamPos = -1, m_uMeshPvPbr = -1;
	int          m_uMeshPvSun = -1, m_uMeshPvSunColor = -1, m_uMeshPvAmbient = -1;
	// Lazily (re)create the thumbnail target at S×S; false if it could not be made.
	bool EnsureThumbnailTarget(int S);
	// Read the bound thumbnail target back as tightly packed, TOP-DOWN RGBA8.
	void ReadThumbnailTarget(int S, std::vector<uint8_t>& outRgba8);
	// Draws one material-graph preview primitive into the CURRENTLY BOUND target
	// (caller owns FBO/viewport/clear). False when the material has no node-graph
	// program — the thumbnail path then falls back to m_meshPreviewProgram.
	// `meshId` (optional) draws that static mesh instead of the primitive, framed
	// on its own bounds; an unresolvable mesh falls back to `shape`.
	// `timeSeconds` < 0 = a frozen still (Time 0, no wind — thumbnails); >= 0 = the
	// engine clock the Time input reads, plus the scene's wind (see IRenderer).
	bool DrawMaterialPreviewGeometry(const HE::UUID& materialId, float yaw, float pitch,
	                                 float dist, int shape,
	                                 const HE::UUID& meshId = HE::UUID{},
	                                 float timeSeconds = -1.0f);
	// Compile the billboard program + instance VAO once; false on failure.
	bool EnsureParticlePreviewProgram();
	// Draw the particle cloud into the CURRENTLY BOUND target — shared by the
	// interactive preview and the thumbnail so the two can never drift.
	void DrawParticlePreviewGeometry(const HE::UUID& materialId,
	                                 const std::vector<ParticlePreviewInstance>& particles,
	                                 float yaw, float pitch, float dist);
	// Same contract for the mesh program: `vao`/`indexCount`/`texture` describe the
	// geometry, `center`/`extent` frame the orbit camera.
	void DrawMeshPreviewGeometry(unsigned int vao, int indexCount, unsigned int texture,
	                             const glm::vec3& center, float extent, const glm::vec3& baseColor,
	                             float metallic, float roughness, float yaw, float pitch, float dist,
	                             const void* indexPtr = nullptr);   // a pooled mesh's index range in the pool's buffer

	// GPU-instanced ParticleGraph particle rendering (the real scene draw path, see
	// RenderWorld::particleBatches) — one compiled program per unique color/alpha-
	// over-life config, hash-keyed cache mirroring m_materialPrograms; a single
	// shared instance VAO/VBO re-uploaded per batch (batches don't overlap within a
	// frame, so one scratch buffer suffices). Drawn in the transparent pass.
	std::unordered_map<uint64_t, unsigned int> m_particlePrograms; // hash → program (0 = failed)
	unsigned int m_particleInstVBO = 0, m_particleVAO = 0;
	unsigned int GetOrBuildParticleProgram(uint64_t key, const HE::ParticleEmitterConfig& config,
	                                       const ParticleShaderVariant* precompiled);

	// `gbuffer` marks the deferred G-buffer variant: it never shades, so it stays
	// on the plain GLSL 4.10 compile even when forward clustering is on.
	// `instanced` (Thema 182, 2e) pairs the same fragment with the instanced vertex
	// (model per instance at attribs 4-7, U.mvp = the batch's viewProj) for one
	// glDrawElementsInstanced per batch; own cache slot. Returns 0 for a
	// precompiled variant (no baked instanced vertex) or a failed build, and the
	// caller then loops over the instances with the plain program.
	unsigned int GetOrBuildMaterialProgram(uint64_t key, const std::string& fragGlsl,
	                                       const std::string& vertBody = {},
	                                       const MaterialShaderVariant* precompiled = nullptr,
	                                       bool gbuffer = false, bool instanced = false);
	// One glDrawElementsInstanced for a graph-material batch with the instanced
	// program already in use and its textures/params bound: the models go to
	// m_instanceVBO, the U block gets mvp = viewProj (model unused).
	void DrawGraphBatchInstanced(const DrawCall& dc, const glm::mat4& viewProj,
	                             const glm::vec3& baseColor, unsigned int tex, float metallic,
	                             float roughness, float opacity, int indexCount, const void* indexOffset);
	// Clustered heLitP (Thema 117, GL 4.3+): the three cluster lists of
	// HE::BuildClusterLights as SSBOs on bindings 4/5/6
	// (MaterialShaderLibrary::kGlCluster*SsboBinding). m_forwardClustered is
	// settled in Initialize (GL 4.3, HE_FORWARD_CLUSTER ≠ 0, SSBOs created) —
	// before WarmupMaterials can build a program — and then forward graph-material
	// programs are GLSL 4.30 from fragmentClustered. macOS (GL 4.1) never gets here.
	bool         m_forwardClustered = false;
	// Runtime Virtual Texture (Thema 333): units 22..25 are the table and the three pool arrays (the material programs'
	// heRvtTable/Albedo/Normal/Surface; unit 21 is heFogVolume's), so a context needs 26 fragment texture units; macOS GL (16) does not have them.
	// By design OpenGL has no RVT cold/hot tier (no rvtSlotCold logic): the BC7 cold tier exists only on D3D11/D3D12/Vulkan,
	// Metal has ASTC. Later RVT work (Thema 335) must not assume parity here.
	bool         m_rvtSupported = false;
	unsigned int m_rvtPool[3] = { 0, 0, 0 };   // GL_TEXTURE_2D_ARRAY: BaseColor SRGB8_ALPHA8, Normal / Surface RGBA8
	uint32_t     m_rvtSlots = 0, m_rvtPagePx = 0;   // m_rvtSlots: the manager's ceiling
	uint32_t     m_rvtAlloc = 0;                    // slices the arrays hold now: they start small and grow with the pages in use
	bool         rvtGrowPool(uint32_t slot);
	// HE_RVT_PACK (Thema 333 step 10, counterpart of Metal 6k / D3D11/D3D12/Vulkan's step 10): layers 1/2 hold two
	// channels (GL_RG8) instead of four. A page can't get there with glBlitFramebuffer (RGBA8 -> RG8 is a different
	// component count, not a legal blit conversion), so a tiny fullscreen draw takes its place — the same transient
	// FBO RenderSceneImage already builds for the (unpacked) blit, just drawn into instead of blitted into.
	bool         m_rvtPack = false;
	bool         m_rvtPackTried = false;
	unsigned int m_rvtPackProgram = 0;
	int          m_uRvtPackTex = -1, m_uRvtPackMode = -1, m_uRvtPackSize = -1;
	bool         ensureRvtPackPipeline();
	struct RvtTable { unsigned int tex = 0; uint32_t side = 0, mips = 0; };
	std::unordered_map<HE::UUID, RvtTable> m_rvtTables;   // per consumer material
	void         BindRvtForDraw(const HE::UUID& material);
	unsigned int m_clusterSSBO[3]   = { 0, 0, 0 }; // lights, grid, index list
	void         CreateClusterSSBOs();
	void         UploadClusterLists(const HE::ClusterLightBuild& build);
	// Create the three UBOs every material program draws through (U / HeLighting /
	// HeParams) unless they already exist. Called by BOTH material-program getters
	// before they can return — including via a memo hit or the on-disk program
	// cache, neither of which compiles anything (see the definition).
	void         EnsureMaterialUBOs();
	bool         resolveMaterialShader(const HE::UUID& materialId, uint64_t& key, std::string& frag,
	                                   std::string& vertBody);
	// Deferred G-buffer variant (customShaderGBufGlsl): false → the material has
	// none and its draws run forward in the lighting pass. The returned key is a
	// hash of the G-buffer SOURCE, so its programs share m_materialPrograms
	// without ever colliding with the forward key space.
	bool         resolveMaterialShaderGB(const HE::UUID& materialId, uint64_t& key, std::string& frag,
	                                     std::string& vertBody);
	// Displacement pin (Thema 207): GL 4.0+ adds tessellation stages to a material
	// whose customShaderDispGlsl is set. Both resolvers fold that body into the key
	// (only here, where it can take effect: on a context without tessellation the
	// key stays the unconnected pin's) and file it under the key, where
	// GetOrBuildMaterialProgram picks it up on a cache miss. Programs that did link
	// with the two stages land in m_tessPrograms and draw GL_PATCHES.
	bool         m_tessSupported = false;
	std::unordered_map<uint64_t, std::string> m_tessDispByKey;
	std::unordered_set<unsigned int>          m_tessPrograms;
	void         foldDisplacement(const HE::UUID& materialId, uint64_t& key);
	unsigned int MaterialPrimitive(unsigned int program) const
	{ return m_tessPrograms.count(program) ? 0x000Eu /*GL_PATCHES*/ : 0x0004u /*GL_TRIANGLES*/; }
	// UI-quad material programs: same fragment hash, but linked against the
	// screen-space uiVertex instead of the mesh vertex → own cache.
	std::unordered_map<uint64_t, unsigned int> m_uiMaterialPrograms; // hash → program (0 = failed)
	// The backdrop snapshot (D5 Schicht 1): the UI target copied out of the
	// framebuffer immediately before a frosted element, with its mip chain — so
	// a wide blur reads one level instead of a hundred taps. Upside down as a
	// texture (GL's origin), which is what heUI.screen.z tells the shader.
	unsigned int m_uiBackdropTex = 0;
	int          m_uiBackdropW = 0, m_uiBackdropH = 0;
	// usesBackdrop (optional out): this material samples heBackdrop, so the UI
	// pass owes it a fresh copy of what it has drawn so far.
	unsigned int GetOrBuildUIMaterialProgram(const HE::UUID& materialId,
	                                         bool* usesBackdrop = nullptr);

	int          m_uMVP           = -1;
	int          m_uModel         = -1;
	int          m_uColor         = -1;
	int          m_uHasTexture    = -1;
	int          m_uTexture       = -1;
	int          m_uMetallic      = -1;
	int          m_uRoughness     = -1;
	int          m_uOpacity       = -1;   // surface alpha (transparency pass)
	int          m_uNoShadow      = -1;   // 1 = object opts out of shadow reception
	int          m_uLightCount    = -1;
	int          m_uLightPos      = -1;
	int          m_uLightDir      = -1;
	int          m_uLightColor    = -1;
	int          m_uLightParams   = -1;
	int          m_uCameraPos     = -1;
	int          m_uSunDir        = -1;   // toward-sun dir for image-based ambient
	int          m_uAmbient       = -1;   // flat ambient fill (floor + overcast)
	int          m_uFogDensity       = -1; // atmospheric fog amount (0 = off)
	int          m_uFogHeightFalloff = -1; // fog height falloff
	int          m_uCascadeVP     = -1;   // mat4[kGLCsmCascades] per-cascade light view-proj
	int          m_uCascadeSplits = -1;   // vec4: xyz = cascade far dist (view), w = count
	int          m_uCameraFwd     = -1;   // world forward (planar view-Z cascade select)
	int          m_uShadowMap     = -1;   // CSM shadow-map array sampler unit
	int          m_uShadowEnabled = -1;
	int          m_uShadowDebug   = -1;   // 1 = tint fragments by cascade index
	int          m_uUnlit         = -1;   // 1 = base colour only (Unlit / Wireframe view mode)
	// Clustered point/spot gate + grid (GL 4.3 build only, else -1).
	int          m_uClusterParams = -1;
	int          m_uClusterCamFwd = -1;
	int          m_uLocalShadowVP  = -1;  // mat4[16] local (point/spot) shadow view-projs
	int          m_uLocalShadowMap = -1;  // local shadow atlas sampler unit
	int          m_uShadowBias     = -1;  // vec2 (slope, min) CSM receiver bias
	int          m_uAO            = -1;   // SSAO occlusion sampler unit
	int          m_uViewport      = -1;   // viewport size (screen-space AO lookup)
	int          m_uSSAOEnabled   = -1;   // 1 = modulate ambient by SSAO
	int          m_uWetness       = -1;   // weather wet-surface response
	int          m_uSnow          = -1;   // weather snow cover
	int          m_uSpecAA        = -1;   // specular-AA strength (0 = off)
	int          m_uInstSpecAA    = -1;   // same, instanced program
	// Built-in albedo mip bias while FSR 1 upscales (uTexBias in the forward, instanced, skinned and G-buffer programs).
	int          m_uTexBias = -1, m_uInstTexBias = -1, m_uSkinnedTexBias = -1, m_uGBTexBias = -1, m_uGBInstTexBias = -1;
	float        m_texBias = 0.0f;   // DrawScene's: log2(render / display) in FSR 1 frames, 0 otherwise
	int          m_uCloudShadowMap = -1;  // cloud-shadow transmittance map sampler unit (19)
	int          m_uCloudShadowA   = -1;  // vec4: region origin XZ, 1/size, mid-plane Y
	int          m_uCloudShadowB   = -1;  // vec4: x = strength (0 = off)
	// Uploaded asset meshes, keyed by asset UUID
	std::unordered_map<HE::UUID, GpuMesh>         m_meshCache;
	std::unordered_map<HE::UUID, GpuSkeletalMesh> m_skeletalMeshCache;

	// ── The GPU-driven path (gpu-driven step 27: compute cull + indirect draws, GL 4.3+) ────────────────────────────
	// State and code are in OpenGLRenderer.cpp (GpuDriven). Null on a context without compute and multi-draw indirect
	// (macOS GL 4.1, Software): that renderer runs exactly the CPU-fed path it always did.
	struct GpuDriven;
	struct GpuCullSite;                                       // one pass kind's buckets, lists and indirect draws
	std::unique_ptr<GpuDriven> m_gd;
	// A static mesh's vertex array: its interleaved buffer from byte `vbOffset`, the index buffer, and the per-instance
	// transform at attribs 4-7 from `instBuf` (the CPU path's scratch VBO, or a GPU cull's list).
	void ConfigureMeshVao(unsigned int vao, unsigned int vbo, unsigned int ebo, uintptr_t vbOffset, unsigned int instBuf);
	// The mesh into the geometry pool (its VAO reads it there); false: nothing changed, the caller gives it buffers of its own.
	bool PoolMesh(GpuMesh& mesh, const std::vector<float>& interleaved, const std::vector<uint32_t>& indices);
	void UploadGpuScene();                                    // once per walk, after the bound refine
	// The GPU views among the shadow views (ShadowViewCpu::first / extra set); `maskedCasters` = HE::flagMaskedCasters' count
	// (those stay on the CPU, they draw with their material's mask).
	int  PlanShadowGpu(size_t nCsmViews, size_t nViews, bool maskedApart, uint32_t maskedCasters);
	// True: the bucketed static meshes are drawn from the GPU cull. `raster` = the (jittered) matrix the scene is drawn with.
	bool PlanCameraGpu(const glm::mat4& viewProjGL, const glm::mat4& raster, int width, int height);
	void DrawCullViews(unsigned int view, const glm::mat4& viewProj);   // one shadow view's buckets: multi-draw indirect
	// One camera bucket (a section of it, or all for section < 0): one indirect draw, the program and its state bound.
	void DrawCullBucket(uint32_t bucket, int section);
	// Cluster LOD (gpu-driven step 46, cluster_select.comp): Vulkan's and D3D11's path, see RunClusters in OpenGLRenderer.cpp.
	struct ClusterSel; struct ClusterArenaGl;
	bool EnsureClusterSelect();
	bool RunClusters(GpuCullSite& site, bool shadow);
	bool MarkClusterBuckets(GpuCullSite& site, bool mark);
	bool SyncClusterArena(ClusterArenaGl& C);
	void ReadClusterStat(ClusterSel& S, const char* what);
	void BindClusterSelect(const ClusterSel& S, const ClusterArenaGl& C, unsigned int instances);
	bool DispatchClusters(ClusterSel& S, ClusterArenaGl& C, unsigned int instances, const std::vector<glm::mat4>& vps, bool shadow, bool hiz);
	void PlanSkinClusters();
	bool DrawSkinCut(const GpuSkeletalMesh& mesh, int object, int sectionIndex);
	void EncodeCameraHiZ(const glm::mat4& viewProjGL, const glm::mat4& raster);   // the camera's depth pyramid (the OcclusionCulling setting)
	bool BucketMaterialReady(const HE::UUID& materialId, bool deferred);   // can the G-buffer / forward pass draw a bucket of it?
	// The GPU cull's objects that moved, into RenderVelocity's target with its program bound (the rest has the static velocity).
	void DrawMovedVelocity(const glm::mat4& viewProjJit, const glm::mat4& viewProjClean, const glm::mat4& prevHere);
	static bool StaticVelocityOn();                           // HE_TAA_STATICVEL=0: every object draws its own velocity (A/B)
	const std::vector<DrawCall>& CameraBucketDraws() const;   // PlanCameraGpu's draws, one per bucket (empty when the CPU draws all)
	bool GpuCullReady() const;
	bool EnsureInstanceCull();
	// `site.b` for this walk: kept, or built by `build` and sent up when an object, a mesh's residency, a drawn material or `key` changed.
	// A template (defined in OpenGLRenderer.cpp, its only user): the per-frame call builds no std::function.
	template <class Build> bool UpdateCullBuckets(GpuCullSite& site, const Build& build, uint64_t key, const char* what);
	bool EncodeInstanceCull(GpuCullSite& site, const std::vector<glm::mat4>& cullVp, const char* what);
	void VerifyInstancesTable();

	// ── Skinned mesh pipeline ────────────────────────────────────────────────
	unsigned int m_skinnedProgram   = 0;
	int          m_uSkinnedMVP      = -1;
	int          m_uSkinnedModel    = -1;
	int          m_uSkinnedBones    = -1;   // mat4[128] uniform array location
	int          m_uSkinnedColor    = -1;
	int          m_uSkinnedHasTex   = -1;
	int          m_uSkinnedTex      = -1;
	int          m_uSkinnedMetallic = -1;
	int          m_uSkinnedRoughness = -1;
	int          m_uSkinnedOpacity  = -1;
	int          m_uSkinnedNoShadow = -1;
	int          m_uSkinnedLightCount = -1;
	int          m_uSkinnedLightPos  = -1;
	int          m_uSkinnedLightDir  = -1;
	int          m_uSkinnedLightColor= -1;
	int          m_uSkinnedLightParams = -1;
	int          m_uSkinnedCameraPos = -1;
	int          m_uSkinnedAmbient   = -1;
	int          m_uSkinnedSunDir    = -1;
	int          m_uSkinnedSkyEnv    = -1;
	int          m_uSkinnedFogDensity      = -1;
	int          m_uSkinnedFogHeightFalloff = -1;
	int          m_uSkinnedShadowEnabled   = -1;
	int          m_uSkinnedCascadeVP       = -1;
	int          m_uSkinnedCascadeSplits   = -1;
	int          m_uSkinnedCameraFwd       = -1;
	int          m_uSkinnedShadowDebug     = -1;
	int          m_uSkinnedUnlit           = -1;
	int          m_uSkinnedClusterParams   = -1;
	int          m_uSkinnedClusterCamFwd   = -1;
	int          m_uSkinnedShadowMap       = -1;
	int          m_uSkinnedLocalShadowVP   = -1;
	int          m_uSkinnedLocalShadowMap  = -1;
	int          m_uSkinnedShadowBias      = -1;
	int          m_uSkinnedAO              = -1;
	int          m_uSkinnedViewport        = -1;
	int          m_uSkinnedSSAOEnabled     = -1;
	int          m_uSkinnedCloudShadowMap  = -1;
	int          m_uSkinnedCloudShadowA    = -1;
	int          m_uSkinnedCloudShadowB    = -1;

	// ── GPU-instanced pipeline (same-mesh batching via glDrawElementsInstanced) ─
	// kInstancedVS reads per-instance model matrices from a VBO at attrib locs 4–7
	// (divisor = 1); kUnlitFS is shared with the unlit pipeline.
	unsigned int m_instancedProgram         = 0;
	unsigned int m_instanceVBO              = 0;   // scratch instance-transform VBO
	int          m_uInstViewProj            = -1;  // vertex: uViewProj
	int          m_uInstColor               = -1;
	int          m_uInstHasTexture          = -1;
	int          m_uInstTexture             = -1;
	int          m_uInstMetallic            = -1;
	int          m_uInstRoughness           = -1;
	int          m_uInstOpacity             = -1;
	int          m_uInstNoShadow            = -1;
	int          m_uInstLightCount          = -1;
	int          m_uInstLightPos            = -1;
	int          m_uInstLightDir            = -1;
	int          m_uInstLightColor          = -1;
	int          m_uInstLightParams         = -1;
	int          m_uInstCameraPos           = -1;
	int          m_uInstSunDir              = -1;
	int          m_uInstSkyEnv              = -1;
	int          m_uInstAmbient             = -1;
	int          m_uInstFogDensity          = -1;
	int          m_uInstFogHeightFalloff    = -1;
	int          m_uInstCascadeVP           = -1;
	int          m_uInstCascadeSplits       = -1;
	int          m_uInstCameraFwd           = -1;
	int          m_uInstShadowDebug         = -1;
	int          m_uInstUnlit               = -1;
	int          m_uInstClusterParams       = -1;
	int          m_uInstClusterCamFwd       = -1;
	int          m_uInstShadowMap           = -1;
	int          m_uInstLocalShadowVP       = -1;
	int          m_uInstLocalShadowMap      = -1;
	int          m_uInstShadowBias          = -1;
	int          m_uInstShadowEnabled       = -1;
	int          m_uInstAO                  = -1;
	int          m_uInstViewport            = -1;
	int          m_uInstSSAOEnabled         = -1;
	int          m_uInstWetness             = -1;
	int          m_uInstSnow                = -1;
	int          m_uInstCloudShadowMap      = -1;
	int          m_uInstCloudShadowA        = -1;
	int          m_uInstCloudShadowB        = -1;

	// ── GPU weather particles (transform-feedback precipitation) ────────────
	// A fixed pool of rain/snow drops lives in two ping-pong VBOs (interleaved
	// pos/vel/life/seed, 8 floats each). m_particleSimProgram integrates + recycles
	// them via transform feedback (rasterizer discard); m_particleDrawProgram pulls
	// the written buffer as per-instance data and expands an attribute-less quad
	// (gl_VertexID) into camera-facing billboards. See SetGpuParticleParams / the
	// SimulateGpuParticles + DrawGpuParticles passes.
	unsigned int m_particleSimProgram  = 0;   // VS-only, transform feedback
	unsigned int m_particleDrawProgram = 0;   // billboard VS + FS
	unsigned int m_particleBuf[2]      = {0, 0};
	unsigned int m_particleSimVAO[2]   = {0, 0};  // buf as per-vertex attribs (sim input)
	unsigned int m_particleDrawVAO[2]  = {0, 0};  // buf as per-instance attribs (draw)
	int          m_particleCur         = 0;   // index of the freshest buffer
	int          m_particleCapacity    = 0;   // allocated pool size
	bool         m_particleInit        = false; // buffers seeded with the starting pool
	GpuParticleParams m_gpuParticles;          // latest params pushed from the scene tick
	// sim uniforms
	int m_uPSimDt = -1, m_uPSimTime = -1, m_uPSimCamPos = -1, m_uPSimWind = -1;
	int m_uPSimCoverage = -1, m_uPSimFall = -1, m_uPSimLife = -1, m_uPSimGround = -1;
	int m_uPSimBoxHalf = -1, m_uPSimBoxTop = -1, m_uPSimSnow = -1;
	// draw uniforms
	int m_uPDrawViewProj = -1, m_uPDrawCamRight = -1, m_uPDrawCamUp = -1;
	int m_uPDrawCamPos = -1, m_uPDrawSnow = -1, m_uPDrawLife = -1;

	void CreateParticlePipeline();
	void EnsureParticleBuffers(int count);
	void SeedParticleBuffer(int count);
	void DestroyParticleResources();
	void SimulateGpuParticles();
	void DrawGpuParticles(const glm::mat4& viewProj, const glm::vec3& camPos);
	// Draws RenderWorld::particleBatches (ParticleGraph particles), one GPU-
	// instanced glDrawArraysInstanced per batch — see GetOrBuildParticleProgram.
	void DrawParticleGraphBatches(const glm::mat4& viewProj, const glm::mat4& view);

	// Base-color textures for MaterialComponent overrides, keyed by material
	// UUID. A present entry of 0 means "resolved, no texture". Drained/cleared
	// by InvalidateMaterial via m_pendingMaterialInvalidations.
	// Texture quality (Thema 324/336): the pushed mip floor, applied to the live textures at the top of DrawScene.
	void  ApplyTextureQuality();
	bool  m_textureMinLodDirty   = false;
	float m_textureMinLodApplied = 0.0f;
	std::unordered_map<HE::UUID, unsigned int> m_materialTexCache;
	std::unordered_map<std::string, unsigned int> m_graphTexCache;
	uint64_t m_graphTexMissEpoch = 0; // contentEpoch its 0 misses were taken at (HE::forgetGraphTextureMisses)
	std::unordered_set<unsigned int> m_glArrayTex;   // graph textures stored as GL_TEXTURE_2D_ARRAY
	unsigned int m_whiteArrayTex = 0;                // 1×1×1 white array (missing array slot)
	std::unordered_map<std::string, unsigned int> m_uiTexCache; // UI quad images, same keys, never sRGB
	std::vector<HE::UUID>                       m_pendingMaterialInvalidations;
	std::vector<HE::UUID>                       m_pendingMeshInvalidations;
	std::vector<HE::UUID>                       m_pendingTexInvalidations;

	// ── Shadow map (cascaded; directional light) ────────────────────────────
	// m_shadowDepthTex is a GL_TEXTURE_2D_ARRAY (one Depth24 layer per cascade);
	// the shadow pass renders each cascade into its layer and the scene shader
	// samples the array with planar view-Z cascade selection. Mirrors the Metal
	// backend's CSM (D3D/Vulkan still use the legacy single map).
	unsigned int m_shadowFBO      = 0;
	unsigned int m_shadowDepthTex = 0;   // GL_TEXTURE_2D_ARRAY, Depth24, one layer/cascade
	int          m_shadowSize     = HE::kShadowMapResolution;
	// The project's directional-shadow settings (SetShadowSettings). The fit
	// values go to m_extractor each frame right before extract(); a resolution
	// change re-specifies m_shadowDepthTex's storage at the start of the next
	// frame (never mid-pass); the bias pair goes to the shaders as uShadowBias /
	// Lighting::shadowBias.
	ShadowSettings m_shadowSettings;
	bool           m_shadowSizeDirty = false;
	// Local (point/spot) shadow atlas: 2D depth ARRAY, one layer per spot view /
	// point cube face (16 layers, see ShadowData::kMaxLocalShadowLayers).
	unsigned int m_localShadowDepthTex = 0; // GL_TEXTURE_2D_ARRAY, Depth24
	int          m_localShadowSize     = 1024;
	unsigned int m_depthProgram   = 0;   // depth-only pass (cascadeVP * model * pos)
	int          m_uDepthMVP      = -1;
	unsigned int m_skinDepthProgram = 0;   // skinned shadow casters (step 9): bones in the vertex stage, GL 4.1 has no compute
	int          m_uSkinDepthMVP    = -1;
	int          m_uSkinDepthBones  = -1;
	// Instanced twin for same-mesh caster runs (kDepthInstancedVS): model from
	// attrib locs 4–7 / m_instanceVBO, light view-proj as the one uniform.
	// 0 when the link failed → every run draws through m_depthProgram.
	unsigned int m_depthInstancedProgram = 0;
	int          m_uDepthInstVP          = -1;
	bool         m_debugShadowCascades = false; // tint fragments by cascade index (debug)
	// One depth layer (a cascade or a local light's view), culled, sorted and batched
	// before any layer is drawn, the layers side by side (DrawScene's shadow branch).
	std::vector<ShadowViewCpu> m_shadowViews;
	void CreateShadowResources();
	// Kept sun cascades (gpu-driven step 15, HE_SHADOW_CACHE=0: every cascade drawn every frame; Metal's and Vulkan's
	// scheme): the static casters' own array, a one-layer scratch for moving a kept map (a blit may not overlap itself),
	// two framebuffers for the depth blits, what changed (m_shadowCache). Created on first use at the cascades' size.
	unsigned int m_shadowStaticTex  = 0;
	unsigned int m_shadowScratchTex = 0;
	unsigned int m_shadowCopyFBO[2] = { 0, 0 };   // read, draw
	int          m_shadowCacheSize  = 0;          // what the two textures above were made for
	HE::ShadowPageCache m_shadowCache;
	uint64_t     m_shadowCacheEpoch = 0;          // changes that redraw them all (mesh, material, texture)
	uint64_t     m_shadowCacheTiles = 0;          // the landscape's uploads/table changes last frame
	glm::vec3    m_shadowCacheCam{ 0.0f };
	std::vector<std::pair<HE::AABB, bool>> m_shadowMovers;   // (box, static too) last frame's boxes drawn anew every frame
	bool         m_nvxMemInfo = false;            // GL_NVX_gpu_memory_info is there: GetFrameGpuStats fills the VRAM numbers from it
	std::unordered_map<HE::UUID, bool> m_shadowWpo;          // whether a material's shadow moves its vertices
	bool UpdateShadowCache();   // false: the cache cannot run (textures), draw every cascade whole
	// A rect of one depth layer into another, in GL window rows (y up); leaves m_shadowFBO bound.
	void CopyShadowRect(unsigned int src, int srcLayer, unsigned int dst, int dstLayer, int sx, int sy, int dx, int dy, int w, int h);

	// ── Procedural skybox (drawn into the HDR target behind the scene) ───────
	unsigned int m_skyProgram     = 0;
	int          m_uSkyInvVP      = -1;
	int          m_uSkySunDir     = -1;
	int          m_uSkyMoonTex    = -1;   // moon texture sampler unit
	int          m_uSkyHasMoon    = -1;   // 1 when a moon texture is bound
	int          m_uSkyMoonPhase  = -1;   // lunar phase 0..1
	int          m_uSkyTime       = -1;   // time of day (cloud scroll phase)
	int          m_uSkyCoverage   = -1;   // cloud amount (0 clear … 1 overcast)
	int          m_uSkyClock      = -1;   // wall-clock seconds (star twinkle)
	int          m_uSkySunColor   = -1;   // sun light colour (cloud tint)
	int          m_uSkyAurora     = -1;   // aurora intensity (0 = off)
	int          m_uSkyMilkyWay    = -1;  // milky-way (dense star band) intensity
	int          m_uSkyNebula      = -1;  // space-nebula intensity
	int          m_uSkyNebulaColor = -1;  // space-nebula colour 1
	int          m_uSkyNebulaColor2 = -1; // space-nebula colour 2
	int          m_uSkyNebulaColor3 = -1; // space-nebula colour 3
	int          m_uSkyNebulaSeed  = -1;  // space-nebula seed
	int          m_uSkyNebulaHiFi  = -1;  // space-nebula fidelity mode
	int          m_uSkyNebulaCover = -1;  // space-nebula sky coverage
	int          m_uSkyAuroraColor = -1;  // aurora base colour
	int          m_uSkyAuroraColorTop = -1; // aurora upper colour
	int          m_uSkyAuroraHeight   = -1; // aurora band elevation
	int          m_uSkyAuroraFragment = -1; // aurora streak fragmentation
	int          m_uSkyWind        = -1;  // cloud drift vector
	int          m_uSkyWindDrift   = -1;  // where the wind has carried the clouds (HE::CloudDriftOffset)
	int          m_uSkyCloudDomeHeight = -1; // how high the sky-dome clouds look (1 = classic)
	int          m_uSkyNoise       = -1;  // 3D value-noise sampler
	int          m_uSkyCloudShadowPass   = -1; // 1 = render the cloud-shadow map (transmittance only)
	int          m_uSkyCloudShadowRegion = -1; // vec4: origin XZ, region size, map size px
	int          m_uSkyFlash       = -1;  // lightning flash brightness
	int          m_uSkyCloudMode   = -1;  // 0 = sky-dome clouds, 1 = 3D volumetric
	int          m_uSkyCloudQuality = -1; // cloud raymarch quality: 0 Low, 1 Med, 2 High
	int          m_uSkyCloudStyle       = -1; // 3D clouds: 0 Classic, 1 Realistic
	int          m_uSkyCloudType        = -1; // Realistic clouds: 0..4 cell size / height profile
	int          m_uSkySeasonTint       = -1; // the season's sky tint minus one
	int          m_uSkyCloudInterShadows = -1; // 1 = towers darken clouds behind them
	int          m_uSkyCloudEvolution   = -1; // shape-evolution speed (0 frozen … 2 time-lapse)
	int          m_uSkyCameraPos   = -1;  // camera world position (3D-cloud parallax)
	int          m_uSkyCloudHeight = -1;  // 3D cloud layer height above the camera
	int          m_uSkyCloudDensity   = -1; // cloud opacity/density multiplier
	int          m_uSkyCloudFluffiness = -1; // cloud erosion / billow strength
	int          m_uSkyCloudTint      = -1; // cloud colour tint
	int          m_uSkyContrails      = -1; // contrail (vapour-trail) amount
	int          m_uSkyCirrus         = -1; // thin high cirrus cloud amount
	int          m_uSkyCirrusSeed     = -1; // cirrus pattern seed
	int          m_uSkyStarBright      = -1; // star field brightness multiplier
	int          m_uSkyStarColor       = -1; // star field colour tint
	int          m_uSkyStarSize        = -1; // star size multiplier
	int          m_uSkyStarSizeVar     = -1; // star size variation
	int          m_uSkyStarDensity     = -1; // star amount/density
	int          m_uSkyStarGlow        = -1; // star glow/halo amount
	int          m_uSkyStarTwinkle     = -1; // star twinkle amount
	unsigned int m_noiseTex        = 0;   // GL_TEXTURE_3D, R16 value noise
	int          m_uSkyEnv         = -1;  // image-based-ambient cubemap sampler
	unsigned int m_skyEnvCube      = 0;   // GL_TEXTURE_CUBE_MAP, baked skyColor
	glm::vec3    m_skyEnvSunDir    = glm::vec3(0.0f); // sun dir the cubemap was baked for
	bool         m_skyEnvValid     = false;
	unsigned int m_moonTex        = 0;    // night-sky moon texture (or 0)
	void CreateSkyPipeline();

	// ── Debug line overlay ───────────────────────────────────────────────────
	unsigned int m_debugLineProgram = 0;
	int          m_uDebugVP         = -1;
	unsigned int m_debugLineVAO     = 0;
	unsigned int m_debugLineVBO     = 0;
	std::vector<DebugLine> m_debugLines;
	void CreateDebugLinePipeline();
	void DrawDebugLines(const glm::mat4& viewProj);

	// ── Motion trails (RenderWorld::ribbonBatches) ───────────────────────────
	// A ribbon is CPU geometry in WORLD space carrying the ordinary cooked
	// vertex layout, so it needs no program of its own: it is uploaded into a
	// small pool of stream buffers and then joins the same sorted, alpha-blended
	// replay every translucent mesh goes through (docs/rope-trail-plan.md §6.2).
	// A pool rather than one shared buffer because a VAO remembers its element
	// buffer, and one draw per batch is the whole budget here.
	struct RibbonMesh { unsigned int vao = 0, vbo = 0, ebo = 0; };
	std::vector<RibbonMesh> m_ribbonMeshes;
	// Upload one band into pool slot `index` (growing the pool) and return its
	// VAO, or 0 if the band is empty or the buffers could not be created.
	unsigned int UploadRibbon(size_t index, const RibbonBatch& batch);
	void DestroyRibbonMeshes();

	// ── HDR scene color + tonemap (PostProcessPass) ─────────────────────────
	// GeometryPass renders into an RGBA16F target; PostProcessPass tonemaps it
	// to the backbuffer/viewport. Sized to the current output, recreated on resize.
	unsigned int m_hdrFBO        = 0;
	unsigned int m_hdrColor      = 0;   // RGBA16F
	unsigned int m_hdrDepth      = 0;   // DEPTH_COMPONENT24 texture (the DoF pass samples it)
	int          m_hdrW          = 0;
	int          m_hdrH          = 0;
	unsigned int m_tonemapProgram = 0;
	int          m_uHDRTex        = -1;
	int          m_uExposure      = -1;
	int          m_uBloomTex      = -1;
	int          m_uBloomStrength = -1;
	int          m_uLensFlare     = -1;
	unsigned int m_fsVAO          = 0;  // empty VAO for the fullscreen triangle
	void CreateTonemapPipeline();
	void EnsureHDRTarget(int width, int height);
	void DestroyHDRTarget();

	// ── Volumetric fog (docs/volumetric-fog-plan.md, Thema 225 step 4) ───────
	// GL 4.1 core has no compute/image-load-store: Inject and Integrate run as
	// one fullscreen-quad draw PER Z SLICE instead of Metal's single dispatch
	// (FogVolumeShaderSource.h's kInjectMainGL/kIntegrateMainGL). Apply is a
	// fragment pass on every backend already. Programs are built once, lazily,
	// at the first frame that asks (mirrors EnsureDeferredPipelines); a link
	// failure leaves the capability off and the analytic fog running, forever.
	bool         m_fogPipelinesTried = false;
	bool         m_fogPipelinesOk    = false; // GetCapabilities().supportsVolumetricFog
	unsigned int m_fogInjectProgram    = 0;
	unsigned int m_fogIntegrateProgram = 0;
	unsigned int m_fogApplyProgram     = 0;
	unsigned int m_fogVolUBO   = 0; // HeFogVol block (288 B, FogVolume.h), GL uniform binding point 9
	unsigned int m_fogLightUBO = 0; // Inject-only HeLighting fill (incl. REAL CSM matrices, like m_resolveLightUBO)
	// Inject's temporal history: 3D RGBA16F, ping-ponged like Metal's m_fogInject[2].
	unsigned int m_fogInjectTex[2] = { 0, 0 };
	unsigned int m_fogInjectFBO    = 0; // one COLOR0, re-targeted per Z layer via glFramebufferTextureLayer
	// Integrate's running (L, T) state across the N per-slice draws: a 2D
	// RGBA32F accumulator, ping-ponged (never read AND written by the same
	// draw — GL 4.1 has no texture barrier). Cleared to the identity (0,0,0,1)
	// once per frame before slice 0.
	unsigned int m_fogAccumTex[2] = { 0, 0 };
	unsigned int m_fogIntegrateFBO = 0; // MRT: attachment 0 = accum[dst] (2D), attachment 1 = m_fogIntegratedTex layer k
	// The final integrated volume: 3D RGBA16F, what heFogVolume (material unit 21)
	// and the Apply pass both read. Owns no history of its own — Integrate
	// rewrites every layer every frame.
	unsigned int m_fogIntegratedTex = 0;
	unsigned int m_fogApplyFBO      = 0; // colour-only (m_hdrColor); depth is a TEXTURE input, never an attachment here
	unsigned int m_fogDummy3D       = 0; // 1x1x1 dummy bound at material unit 21 when the volume is off (never a null sampler)
	glm::ivec3   m_fogGrid      { 0 };
	int          m_fogHist      = 0;     // which of m_fogInjectTex[] holds LAST frame's result
	bool         m_fogHistValid = false;
	uint32_t     m_fogFrameIndex = 0;
	glm::vec3    m_fogNoiseOffset { 0.0f };
	float        m_fogNoiseTime   = 0.0f;
	double       m_fogLastTime    = 0.0;
	glm::vec3    m_fogPrevCam     { 0.0f };
	float        m_fogPrevFocal   = 0.0f;
	glm::mat4    m_fogPrevViewProj  { 1.0f };
	glm::mat4    m_fogViewProjFlip  { 1.0f }; // y-flipped viewProj for heApplyFogT (froxel/Metal-style top-left uv)
	bool         m_fogFrameActive = false;    // this frame actually ran Inject/Integrate — gates Apply + the built-ins' analytic fog
	HE::FogVolumeData m_fogFrame; // snapshot of what Inject/Integrate ran with, for fillMatLight/Apply
	bool EnsureFogVolumePipelines();  // builds the 3 programs once; true == supportsVolumetricFog
	void EnsureFogVolumeTargets(const glm::ivec3& grid);
	void DestroyFogVolumeTargets();
	// Inject + Integrate: analog to MetalRenderer::EncodeFogVolume. Sets
	// m_fogFrameActive and m_fogFrame; no-ops (leaving both false/default) when
	// the scene's fog isn't in volumetric mode or the pipelines never linked.
	// Builds its OWN HeLighting fill internally (mirrors Metal's
	// FillMaterialLighting, a real member function) rather than reusing
	// DrawScene's fillMatLight lambda — that lambda needs matClustered/
	// frameClusters/aoActive, all declared later than where this must run
	// (right after UpdateSkyEnvCube, before the opaque draws), and Inject's
	// kernel never reads any of the clustered/AO/DDGI fields anyway.
	// shadows/localShadows/nCascades/cascadeSplits/camFwd are the same values
	// DrawScene already computed for BindSceneLighting.
	void RenderFogVolume(int pw, int ph, bool shadows, bool localShadows,
	                     int nCascades, const glm::vec4& cascadeSplits, const glm::vec3& camFwd);
	// Apply: full-screen, colour-only blit into m_hdrColor between the sky and
	// the translucent tail. No-op unless m_fogFrameActive.
	void RenderFogApply(int pw, int ph);

	// ── Deferred render path (G-buffer + fullscreen lighting resolve) ────────
	// docs/deferred-renderer-plan.md. MRT FBO: GB0 = SRGB8_ALPHA8 (BaseColor +
	// Metallic, written with GL_FRAMEBUFFER_SRGB enabled), GB1/GB2 = RGBA16F
	// (oct Normal/Roughness/Specular, HDR Emissive/Material-AO), depth as a
	// TEXTURE (sampled by the resolve; blitted into m_hdrDepth for the forward
	// tail). Pipelines are built lazily on the first deferred frame; a build
	// failure logs once and the renderer stays forward.
	unsigned int m_gbFBO      = 0;
	unsigned int m_gbColor0   = 0, m_gbColor1 = 0, m_gbColor2 = 0;
	unsigned int m_gbDepthTex = 0;
	int          m_gbW = 0, m_gbH = 0;
	unsigned int m_gbufferProgram          = 0; // built-in PBR → G-buffer (kUnlitVS + kGBufFS)
	unsigned int m_gbufferInstancedProgram = 0; // instanced variant (kInstancedVS + kGBufFS)
	unsigned int m_deferredResolveProgram  = 0; // fullscreen heLitP resolve (shared preamble)
	unsigned int m_resolveUBO      = 0;         // HeResolve block (binding 3)
	unsigned int m_resolveLightUBO = 0;         // resolve-only HeLighting fill (incl. CSM matrices)
	bool         m_deferredPipelinesTried = false;
	// Built-in G-buffer program uniform locations (same names as the unlit set).
	int m_uGBMVP = -1, m_uGBModel = -1, m_uGBColor = -1, m_uGBMetallic = -1,
	    m_uGBRoughness = -1, m_uGBHasTexture = -1, m_uGBTexture = -1, m_uGBSpecAA = -1;
	int m_uGBInstViewProj = -1, m_uGBInstColor = -1, m_uGBInstMetallic = -1,
	    m_uGBInstRoughness = -1, m_uGBInstHasTexture = -1, m_uGBInstTexture = -1;
	void EnsureGBufferTargets(int width, int height);
	void DestroyGBufferTargets();
	bool EnsureDeferredPipelines(); // true when the G-buffer + resolve programs exist

	// ── Deferred decals (docs/decals-cross-backend-plan.md §3) ───────────────
	// Unit-cube projectors, drawn after the G-buffer loop and before the
	// resolve: the fragment SAMPLES m_gbDepthTex, reconstructs the world
	// position and alpha-blends its colour into GB0.rgb. GB0 hangs on m_gbFBO
	// together with that depth texture, and attachment + sampled input of ONE
	// FBO is a feedback loop — hence m_gbDecalFBO, which carries GB0 alone with
	// no depth attachment. Lifetime is tied to EnsureGBufferTargets.
	unsigned int m_gbDecalFBO   = 0;
	unsigned int m_decalProgram = 0; // decalVertex + decalFragmentSampled(GLSL410)
	unsigned int m_decalUBO     = 0; // HeDecal block (binding point 4)
	bool         m_decalProgramTried = false;
	bool EnsureDecalProgram();

	// ── Anti-aliasing resolve (docs/anti-aliasing-plan.md) ───────────────────
	// The tonemap pass writes its LDR result into m_ldrColor instead of straight
	// to the output; this pass reads that texture and writes the final image to
	// the output. WHICH program runs is the AA method: FXAA on the perceptual
	// (gamma-space) luma, or a straight blit when the user picked Off. The pass
	// itself is never skipped — it is what fills the output target.
	unsigned int m_fxaaProgram   = 0;
	int          m_uFxaaScene    = -1;
	int          m_uFxaaRcpFrame = -1;
	unsigned int m_smaaProgram   = 0;   // AA = SMAA: edge search + analytic coverage
	int          m_uSmaaScene    = -1;
	int          m_uSmaaRcpFrame = -1;
	unsigned int m_blitProgram   = 0;   // AA = Off: passthrough of m_ldrColor
	int          m_uBlitScene    = -1;
	unsigned int m_ldrFBO        = 0;
	unsigned int m_ldrColor      = 0;   // RGBA8 tonemap output, FXAA input
	int          m_ldrW          = 0;
	int          m_ldrH          = 0;
	void EnsureLdrTarget(int width, int height);
	void DestroyLdrTarget();

	// ── AMD FSR 1 (topic 356; contract in docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md) ──
	// AntiAliasingSettings::renderScale < 1 (any AA method — GL has no temporal upscaler): Render() draws the scene at
	// IRenderer::UpscaleRenderSize; the AA pass writes m_fsr1InTex, EASU scales it into m_fsr1EasuTex (display size),
	// RCAS (AA Sharpness) sharpens that into the bound target, then the UI. GLSL 4.10 (the macOS ceiling): AMD's
	// headers are prepended to the two strings with a bit-exact packHalf2x16 shim (kFsr1ShimGLSL). A program that does
	// not link leaves FSR 1 off, and with it the render scale (GetCapabilities).
	unsigned int m_fsr1EasuProgram = 0;
	unsigned int m_fsr1RcasProgram = 0;
	int          m_uFsr1EasuCon[4] = { -1, -1, -1, -1 };   // con0..con3 (HE::Fsr1::easu)
	int          m_uFsr1RcasCon    = -1;                   // con0 (HE::Fsr1::rcas)
	unsigned int m_fsr1InFBO   = 0, m_fsr1InTex   = 0;     // RGBA8, render size: the AA pass's output
	unsigned int m_fsr1EasuFBO = 0, m_fsr1EasuTex = 0;     // RGBA8, display size: EASU's output, RCAS's input
	int          m_fsr1InW = 0, m_fsr1InH = 0, m_fsr1OutW = 0, m_fsr1OutH = 0;
	float        m_renderScale = 1.0f;                     // AntiAliasingSettings::renderScale, as asked
	void CreateFsr1Pipeline();
	void EnsureFsr1Targets(int renderW, int renderH, int displayW, int displayH);
	void DestroyFsr1Targets();
	// The scene size for a display axis: smaller only while FSR 1 can bring it back up.
	int  Fsr1RenderSize(int display) const;

	// ── Temporal AA (docs/anti-aliasing-plan.md A2/A3), the GL port of the
	// Metal implementation. The jitter lives ONLY in the rasterisation matrix
	// (JitteredViewProj); velocity and reprojection use the clean ones.
	// Velocity is a separate positions-only pass over the opaque draw list
	// (RG16F, depth-tested against m_hdrDepth — both render paths leave the
	// opaque depth there), run between the "Opaque" and "Sky+Clouds" passes.
	// The resolve blends the tonemapped LDR image with the reprojected history
	// (neighbourhood-clamped) into one of two ping-pong history targets — GL
	// 4.1 has no glCopyImageSubData, so this frame's result is simply next
	// frame's read target — and the AA-resolve slot then sharpens that instead
	// of filtering m_ldrColor.
	unsigned int m_taaVelocityProgram = 0;
	unsigned int m_taaStaticVelProgram = 0;   // the velocity of what stands still, from the depth (kTaaStaticVelFS)
	int          m_uTaaVelMvpJitter   = -1;
	int          m_uTaaVelMvpNow      = -1;
	int          m_uTaaVelMvpPrev     = -1;
	unsigned int m_taaProgram         = 0;   // resolve + history blend
	int          m_uTaaCurrent        = -1;
	int          m_uTaaHistory        = -1;
	int          m_uTaaVelocity       = -1;
	int          m_uTaaParams         = -1;
	unsigned int m_taaSharpenProgram  = 0;   // TAA output → final target
	int          m_uTaaSharpScene     = -1;
	int          m_uTaaSharpParams    = -1;
	unsigned int m_velocityFBO        = 0;   // colour = m_velocityTex, depth = m_hdrDepth (re-attached per pass)
	unsigned int m_velocityTex        = 0;   // RG16F — this frame's screen-space motion (uv units)
	unsigned int m_taaHistoryFBO[2]   = { 0, 0 };
	unsigned int m_taaHistoryTex[2]   = { 0, 0 }; // RGBA8, linear — [cur] is written this frame, [1-cur] read
	int          m_taaHistoryCur      = 0;
	int          m_taaW = 0, m_taaH = 0;
	bool         m_taaHistoryValid    = false;  // false after resize / (re)enable → first frame takes current only
	uint32_t     m_taaFrameIndex      = 0;      // drives the Halton sequence
	glm::vec2    m_taaJitter{0.0f};             // this frame's offset, pixel units (-0.5 … 0.5)
	glm::mat4    m_taaPrevViewProj{1.0f};       // LAST frame's UNJITTERED view-proj (velocity)
	glm::dvec3   m_taaPrevOrigin{0.0};          // the floating origin it was built for (HE::taaPrevViewProjAt)
	bool         m_taaPrevOriginKnown = false;
	// Per-entity model matrices of the previous frame, so a moving OBJECT under
	// a still camera reports motion too. Keyed by entity id; swapped per frame.
	std::unordered_map<uint32_t, glm::mat4> m_taaPrevTransforms;
	std::unordered_map<uint32_t, glm::mat4> m_taaCurTransforms;
	float        m_aaSharpness        = 0.35f;  // temporal modes (A3+)
	void      CreateTaaPipeline();
	bool      TaaActive() const;
	glm::mat4 JitteredViewProj(const glm::mat4& viewProj, int width, int height) const;
	void      EnsureTaaTargets(int width, int height);
	void      DestroyTaaTargets();
	void      RenderVelocity(int pw, int ph, const glm::mat4& viewProjClean,
	                         const glm::mat4& viewProjJit);
	// Runs the temporal resolve on m_ldrColor; returns this frame's resolved
	// texture (the AA-resolve slot sharpens it), or 0 when TAA is not active.
	unsigned int RenderTaa(int pw, int ph);

	// ── In-Game UI (2D canvas elements, drawn after FXAA) ───────────────────
	unsigned int m_uiProgram     = 0;
	int          m_uUIRect       = -1;
	int          m_uUIViewport   = -1;
	int          m_uUIColor      = -1;
	int          m_uUIUVRect     = -1;  // glyph quads: atlas UV rect
	int          m_uUIRotation   = -1;  // { angle(rad), pivotX, pivotY, _ }
	int          m_uUIMode       = -1;  // 0 = solid color, 1 = font-atlas glyph
	int          m_uUICornerRadius = -1; // px; min(w,h)/2 → circle (rounded rects)
	int          m_uUIBorderWidth = -1;  // px, inside the quad; 0 = no border
	int          m_uUIBorderColor = -1;
	int          m_uUIGradient      = -1; // 0 = solid, 1 = linear fade
	int          m_uUIGradientColor = -1;
	int          m_uUIGradientAngle = -1; // degrees, clockwise from "down"
	int          m_uUIGradientShape = -1; // 0 = linear, 1 = radial from the centre
	int          m_uUIBlur       = -1;    // px; > 0 = this quad is a drop shadow
	int          m_uUIInnerBlur  = -1;    // px; > 0 = shadow cast inwards from the edge
	int          m_uUIInnerColor = -1;
	unsigned int m_uiFontTexture = 0;   // R8 UI font atlas (HE::sharedUIFont), lazy
	// Imported Font asset atlases, uploaded lazily on first sight (key → R8 tex).
	std::unordered_map<uint32_t, unsigned int> m_uiFontAtlases;
	unsigned int UIFontAtlasTexture(uint32_t key); // key 0 → the shared atlas
	void         RenderUIPass(int pw, int ph);

	// ── Bloom (bright-pass + separable Gaussian blur on the HDR target) ──────
	// The bright pass extracts highlights above a soft-knee threshold into a
	// half-res RGBA16F target; two ping-pong buffers blur it; the tonemap pass
	// adds the result back. Always on, mirrors the GL/Metal HDR convention.
	unsigned int m_bloomBrightProgram = 0;
	int          m_uBrightHDR       = -1;
	int          m_uBrightThreshold = -1;
	int          m_uBrightKnee      = -1;
	unsigned int m_blurProgram      = 0;
	int          m_uBlurImage      = -1;
	int          m_uBlurTexel      = -1;
	int          m_uBlurHorizontal = -1;
	unsigned int m_bloomFBO[2]   = { 0, 0 };
	unsigned int m_bloomColor[2] = { 0, 0 };   // RGBA16F, half-res
	int          m_bloomW        = 0;
	int          m_bloomH        = 0;
	// ── Low-res clouds (quarter-res cloud pre-pass; EnvironmentSettings.lowResClouds) ──
	// Reuses m_skyProgram with uCloudPrepass=1 to raymarch clouds into m_cloudTex (rgb=L,
	// a=T) at quarter res; the sky pass upsamples + composites it. Runs with the CURRENT
	// camera (this backend draws the sky after extraction), so there is no 1-frame lag.
	unsigned int m_cloudFBO = 0;
	unsigned int m_cloudTex = 0;               // RGBA16F, quarter-res (L, T)
	int          m_cloudW   = 0;
	int          m_cloudH   = 0;
	int          m_uSkyCloudTex     = -1;
	int          m_uSkyLowResClouds = -1;
	int          m_uSkyCloudPrepass = -1;
	int          m_uSkyCloudGeoPass = -1;    // 1 = clouds-over-geometry draw (see DrawSkyFullscreen)
	int          m_uSkySceneDepth   = -1;    // opaque depth sampler (unit 4), read only by that draw
	int          m_uSkyRainAmount   = -1;
	int          m_uSkyGodRays      = -1;
	int          m_uSkyShootingStars = -1;
	void         EnsureCloudTarget(int width, int height);
	void         DestroyCloudTarget();
	// ── Cloud shadows (EnvironmentSettings.cloudShadows) ────────────────────
	// One 512² R8 pass per frame (m_skyProgram with uCloudShadowPass=1) renders
	// the cloud slab's sun transmittance over a world-space XZ region around
	// the camera; the lit shaders + heLitP sample it on unit 19 and darken the
	// directional light. m_cloudShadowParams* carry the region/strength the
	// pass computed this frame (strength 0 = pass skipped).
	unsigned int m_cloudShadowFBO = 0;
	unsigned int m_cloudShadowTex = 0;         // R8, kCloudShadowMapSize²
	glm::vec4    m_cloudShadowParamsA = glm::vec4(0.0f); // xy origin, z 1/size, w mid-plane Y
	glm::vec4    m_cloudShadowParamsB = glm::vec4(0.0f); // x strength (0 = off this frame)
	// Ground level of the shadow receivers, used only to CENTRE the shadow
	// map (the deck is at an absolute world altitude). Hysteresised against
	// scene-bounds jitter; NaN = re-seed on next use.
	float        m_cloudShadowGroundY = std::numeric_limits<float>::quiet_NaN();
	void         EnsureCloudShadowTarget();
	void         DestroyCloudShadowTarget();
	void         RenderCloudShadowMap();
	// Anti-aliasing method actually in force (already run through
	// IRenderer::ResolveAAMethod, so it is something this backend can do).
	HE::AAMethod m_aaMethod       = HE::AAMethod::FXAA;
	bool         m_specularAA        = true;   // A6 — roughness regularization
	float        m_specularAAStrength = 1.0f;
	bool         m_bloomEnabled   = true;
	// EditorCameraOverride::rawOutput for the frame RenderSceneImage draws: the tonemap writes the HDR colour
	// clamped (sRGB-encoded with rawSrgb) instead of exposure + ACES + gamma.
	bool         m_rawCapture     = false;
	bool         m_rawSrgb        = false;
	float        m_bloomThreshold = 1.0f;
	float        m_bloomKnee      = 0.5f;
	float        m_bloomStrength  = 0.6f;
	void CreateBloomPipeline();
	void EnsureBloomTargets(int width, int height);
	void DestroyBloomTargets();
	// Runs bright-pass + blur of `sourceHdr` (the scene HDR, or the DoF result
	// when that ran) into m_bloomColor[0]; returns its texture id (or 0).
	unsigned int RenderBloom(unsigned int sourceHdr, int fullW, int fullH);

	// ── Depth of field (CoC from depth → separable CoC-weighted blur → composite)
	// Runs on the HDR image before bloom/tonemap. Half-res CoC (RG16F: signed
	// blur radius in half-res texels, linear depth), two half-res RGBA16F blur
	// targets (ping-pong), full-res RGBA16F composite. Off = zero cost: no
	// target is even allocated and the tonemap reads m_hdrColor as before.
	bool         m_dofEnabled       = false;
	float        m_dofFocusDistance = 10.0f;
	float        m_dofFocusRange    = 4.0f;
	float        m_dofAperture      = 2.8f;
	unsigned int m_dofCocProgram       = 0;
	int          m_uDofCocDepth        = -1;
	int          m_uDofCocParams       = -1;   // focus, range, maxRadius, 0
	int          m_uDofCocProj         = -1;   // proj[2][2], proj[3][2]
	unsigned int m_dofBlurProgram      = 0;
	int          m_uDofBlurImage       = -1;
	int          m_uDofBlurCoc         = -1;
	int          m_uDofBlurTexel       = -1;
	int          m_uDofBlurHorizontal  = -1;
	int          m_uDofBlurParams      = -1;
	unsigned int m_dofCompositeProgram = 0;
	int          m_uDofCompSharp       = -1;
	int          m_uDofCompBlurred     = -1;
	int          m_uDofCompDepth       = -1;
	int          m_uDofCompParams      = -1;
	int          m_uDofCompProj        = -1;
	unsigned int m_dofCocFBO     = 0;
	unsigned int m_dofCocTex     = 0;          // RG16F, half-res
	unsigned int m_dofBlurFBO[2] = { 0, 0 };
	unsigned int m_dofBlurTex[2] = { 0, 0 };   // RGBA16F, half-res
	unsigned int m_dofFBO        = 0;
	unsigned int m_dofColor      = 0;          // RGBA16F, full-res composite
	int          m_dofW          = 0;          // full-res size the targets were made for
	int          m_dofH          = 0;
	void CreateDepthOfFieldPipeline();
	void EnsureDepthOfFieldTargets(int fullW, int fullH);
	void DestroyDepthOfFieldTargets();
	// Runs the four DoF passes; returns m_dofColor, or 0 when unavailable (the
	// caller then keeps reading m_hdrColor).
	unsigned int RenderDepthOfField(int fullW, int fullH, const glm::mat4& proj);

	// ── Motion blur (camera reprojection → directional smear) ───────────────
	// Runs on the HDR image after DoF and before bloom/tonemap. Two passes:
	// velocity (RG16F full-res, screen-space delta in UV between this frame and
	// the previous view-projection, rebuilt from the scene depth) and the smear
	// (RGBA16F full-res, taps along the centre velocity weighted by whether the
	// tap's own motion reaches the pixel). Camera motion only — objects moving
	// through a still camera stay sharp. m_mbPrevViewProj is refreshed at the
	// end of EVERY DrawScene, enabled or not, so switching the pass on never
	// smears a frame against a stale matrix. Off = zero cost, no target made.
	bool         m_mbEnabled    = false;
	float        m_mbIntensity  = 0.5f;
	float        m_mbMaxBlur    = 24.0f;
	glm::mat4    m_mbPrevViewProj = glm::mat4(1.0f);
	bool         m_mbHasPrev    = false;
	unsigned int m_mbVelocityProgram = 0;
	int          m_uMbVelDepth       = -1;
	int          m_uMbVelReproject   = -1;   // prevViewProj * inverse(viewProj)
	int          m_uMbVelParams      = -1;   // intensity, maxBlur (uv units), 0, 0
	unsigned int m_mbBlurProgram     = 0;
	int          m_uMbBlurImage      = -1;
	int          m_uMbBlurVelocity   = -1;
	int          m_uMbBlurTexel      = -1;
	unsigned int m_mbVelocityFBO = 0;
	unsigned int m_mbVelocityTex = 0;        // RG16F, full-res
	unsigned int m_mbFBO         = 0;
	unsigned int m_mbColor       = 0;        // RGBA16F, full-res smear result
	int          m_mbW           = 0;
	int          m_mbH           = 0;
	void CreateMotionBlurPipeline();
	void EnsureMotionBlurTargets(int fullW, int fullH);
	void DestroyMotionBlurTargets();
	// Runs the two motion-blur passes on `sourceHdr`; returns m_mbColor, or 0
	// when unavailable (the caller then keeps reading `sourceHdr`).
	unsigned int RenderMotionBlur(unsigned int sourceHdr, int fullW, int fullH,
	                              const glm::mat4& view, const glm::mat4& proj);

	// ── Underwater caustics + fog (Thema 185 Schritte 2 und 3) ──────────────
	// One full-res pass ahead of motion blur/bloom (after DoF): reads the HDR scene and
	// the scene depth, adds the refracted-sun net (shared wave trains, Physics/
	// WaterWaves.h) below the flat surface plane, then the depth fog over it, writes
	// m_ucColor. Built on first use; never runs (zero cost) unless the camera is under
	// water with the body's net intensity or fog density above 0
	// (RenderWorld::underwaterCamera.causticsIntensity / .density).
	unsigned int m_ucProgram    = 0;
	bool         m_ucTried      = false;     // the program failed to link once: do not retry every frame
	int          m_uUcScene     = -1;
	int          m_uUcDepth     = -1;
	int          m_uUcInvVP     = -1;
	int          m_uUcCamSurf   = -1;
	int          m_uUcSun       = -1;
	int          m_uUcSunColor  = -1;
	int          m_uUcParams    = -1;
	int          m_uUcSurfWave  = -1;   // the tessellated surface for the underwater pass (UnderwaterSurfaceShared.h)
	int          m_uUcSurfParams = -1;
	int          m_uUcTint      = -1;
	unsigned int m_ucFBO        = 0;
	unsigned int m_ucColor      = 0;         // RGBA16F, full-res
	int          m_ucW          = 0;
	int          m_ucH          = 0;
	bool EnsureUnderwaterCausticsPipeline();
	void EnsureUnderwaterCausticsTarget(int fullW, int fullH);
	// Returns m_ucColor, or 0 when unavailable (the caller then keeps `sourceHdr`).
	unsigned int RenderUnderwaterCaustics(unsigned int sourceHdr, int fullW, int fullH,
	                                      const glm::mat4& invViewProj, const glm::vec3& towardSun,
	                                      const glm::vec3& sunColor);

	// ── SSAO (screen-space ambient occlusion) ───────────────────────────────
	// A view-space position pre-pass (camera POV) feeds a hemisphere-kernel
	// occlusion estimate, blurred and then sampled by the scene shader to darken
	// the image-based ambient in crevices. Runs before the geometry pass; skipped
	// entirely (zero cost) when disabled. Always full-resolution.
	unsigned int m_ssaoPosProgram = 0;   // pre-pass: writes view-space position
	// Deferred P5: view-pos reconstruction from the G-buffer depth (fullscreen).
	unsigned int m_ssaoDepthPosProgram = 0;
	int          m_uDepthPosDepth   = -1;
	int          m_uDepthPosInvProj = -1;
	int          m_uPosMVP        = -1;   // clip = viewProj * model
	int          m_uPosModelView  = -1;   // view * model (view-space position out)
	// Instanced twin for GeometryPass batches (kSSAOPosInstancedVS): model from
	// attrib locs 4–7 / m_instanceVBO, view + view-proj as the uniforms. 0 when
	// the link failed → every batch loops through m_ssaoPosProgram.
	unsigned int m_ssaoPosInstancedProgram = 0;
	int          m_uPosInstViewProj = -1;
	int          m_uPosInstView     = -1;
	unsigned int m_ssaoProgram    = 0;   // fullscreen occlusion estimate
	int          m_uSsaoViewPos   = -1;
	int          m_uSsaoNoise     = -1;
	int          m_uSsaoProj      = -1;
	int          m_uSsaoNoiseScale = -1;
	int          m_uSsaoRadius    = -1;
	int          m_uSsaoBias      = -1;
	int          m_uSsaoIntensity = -1;
	int          m_uSsaoKernel    = -1;
	int          m_uAOMethod      = -1;  // 0 = SSAO, 1 = HBAO, 2 = GTAO
	unsigned int m_ssaoBlurProgram = 0;  // fullscreen 4×4 box blur
	int          m_uBlurAO        = -1;
	unsigned int m_ssaoPosFBO     = 0;   // view-space position target + depth
	unsigned int m_ssaoPosTex     = 0;   // RGBA16F: xyz view pos, a = valid
	unsigned int m_ssaoPosDepth   = 0;   // depth renderbuffer (nearest surface)
	unsigned int m_ssaoFBO        = 0;   // raw occlusion target
	unsigned int m_ssaoTex        = 0;   // R8
	unsigned int m_ssaoBlurFBO    = 0;   // blurred occlusion target
	unsigned int m_ssaoBlurTex    = 0;   // R8 (sampled by the scene shader)
	unsigned int m_ssaoNoiseTex   = 0;   // 4×4 random rotation vectors
	unsigned int m_whiteTex       = 0;   // 1×1 white (bound as AO when disabled)
	unsigned int m_blackTex       = 0;   // 1×1 transparent black (bound as the reflection result when disabled)
	int          m_ssaoW          = 0;
	int          m_ssaoH          = 0;
	bool         m_ssaoEnabled    = true;
	float        m_ssaoRadius     = 0.5f;
	float        m_ssaoIntensity  = 1.0f;
	int          m_ssaoMethod     = 0;   // 0 = SSAO, 1 = HBAO, 2 = GTAO
	// ── Reflection MRT pre-pass (forward SSR, docs/ssr-cross-backend-plan.md A2)
	// Metal's trick, ported: the SSAO position pre-pass grows two attachments so
	// the forward SSR trace sees exactly the GB1/GBDepth encoding it would get
	// from a G-buffer. Written by the SHARED library shader (reflPrepassVertex/
	// Fragment), not by kSSAOPosVS/FS — attachment 0 is the same view-space
	// position either way, so the occlusion pass below is unaffected.
	unsigned int m_reflAttrTex    = 0;   // RGBA16F: rg = oct world normal *0.5+0.5, b = roughness (0)
	unsigned int m_reflNdcTex     = 0;   // R32F: NDC depth in the G-buffer's convention
	unsigned int m_reflPrepassProgram = 0;
	bool         m_reflPrepassTried   = false;
	unsigned int m_reflPrepassUBO = 0;   // ReflPrepassUniforms (3 × mat4), per draw
	// Instanced twin (library reflPrepassVertexInstanced): model from attribs
	// 4–7, camera pair in its own block. 0 = every batch loops. Shares
	// binding 5 with the per-draw block above; the pre-pass rebinds on switch.
	unsigned int m_reflPrepassInstProgram = 0;
	unsigned int m_reflPrepassInstUBO     = 0; // ReflPrepassInstUniforms (2 × mat4), per batch run
	bool EnsureReflPrepassProgram();
	void CreateSSAOPipeline();           // programs + kernel + noise texture
	void EnsureSSAOTargets(int width, int height, bool withRefl);
	void DestroySSAOTargets();
	// Pre-pass + occlusion + blur using the geometry draw calls; returns the
	// blurred AO texture id (or 0 if unavailable). Restores GL_TEXTURE0 active.
	// fromGBufferDepth (deferred, plan P5): reconstruct the view-space positions
	// from m_gbDepthTex in one fullscreen draw instead of the geometry pre-pass.
	// reflMrt: draw the pre-pass through the shared reflection shader into three
	// attachments (forward SSR). aoWanted = false runs the pre-pass ALONE — the
	// occlusion and blur stages are skipped and the return value is 0.
	unsigned int RenderSSAO(const CommandBuffer& cmds, int pw, int ph,
	                        const glm::mat4& viewProj, const glm::mat4& view,
	                        const glm::mat4& proj, bool fromGBufferDepth = false,
	                        bool reflMrt = false, bool aoWanted = true);

	// ── Global Illumination (GL 4.3+ compute port, Windows/Linux — blind) ──────
	// Software counterpart of the Metal ray-traced DDGI path: CPU-built BVH
	// (HE::GiBvh, unit-tested BLAS per mesh) concatenated into shared SSBOs +
	// a flat per-frame instance array (the TLAS analogue; kernels transform the
	// ray by invTransform and traverse the referenced BLAS range). Gated on a
	// GL 4.3 context (GLAD_GL_VERSION_4_3) — macOS GL is 4.1 and never enters.
	// Checkpoint GL-A: capability + settings + accel upload only, nothing
	// samples these buffers yet (GI-off rendering stays byte-identical).
	using GIBlasRange = HE::GiBlasRange;
	// Matches the std430 GiInst block the kernels declare (kGiTraversalGLSL):
	// mat4 + two shading rows + BLAS offsets, 112 bytes, 16-byte aligned.
	// The shading pair is HE::giInstanceSurface's output — the probe kernel uses
	// only baseColor.rgb, the reflection kernel all four fields.
	struct GIInstanceGpu
	{
		glm::mat4 invTransform{1.0f};   // world → object (rays enter BLAS space)
		glm::vec4 baseColor{1.0f};      // rgb = flat albedo (probe bounce tint), a = metallic
		glm::vec4 emissive{0.0f};       // rgb = emissive (reflections only), a = roughness
		// landIndex → m_giLandSSBO: a terrain chunk's hit is coloured from the
		// PAINT at the hit point, not from this flat baseColor (GiLandscape.h).
		int32_t   nodeOffset = 0, triOffset = 0, landIndex = -1, pad1 = 0;
	};
	// GPU mirror of HE::GiLandscape — must match the kernel's GiLand (std430).
	struct GILandGpu
	{
		glm::mat4 worldToLocal{1.0f};
		glm::vec4 cfg{0.0f};      // xy = 1/(sizeX,sizeZ), z = uvTiling, w = layer count (< 0 = auto)
		glm::vec4 layer[4]{};     // per-layer folded colour (rgb); auto: Grass, Dirt, Rock, Snow
		glm::vec4 autoWet{0.0f};  // auto only — HE::GiLandscape::autoWet / autoSlope / autoSnow
		glm::vec4 autoSlope{0.0f};
		glm::vec4 autoSnow{0.0f};
	};
	static_assert(sizeof(GILandGpu) == 64 + 8 * 16, "must match the GLSL GiLand layout");
	// The blur's lobe reach (kGIReflLobeScreenPx) and the rays per tier come from
	// HorizonRendering/GIReflectionTier.h, shared with every backend.
	bool         m_giReflBlurEnabled = true; // IRenderer::GIReflectionSettings::blur
	unsigned int m_giReflMixProgram = 0; // sharp/blurred roughness lerp (kGiReflMixFS)
	unsigned int m_giLandSSBO = 0;
	int          m_giLandCount = 0;
	std::vector<unsigned int> m_giLandWeightTex; // weightmap per landscape, same order
	HE::GiBvh    BuildGIBvh(const HE::UUID& meshId);  // CPU build from ContentManager data
	HE::GiBvhRefitCache m_giBvhCache;                 // a re-stitched / sculpted mesh refits its tree instead of rebuilding it
	void         UpdateGIAccel();                     // lazy BLAS append + per-frame instance upload
	void         DestroyGIAccel();

	// GL-B/GL-C: shadow-ray + probe passes. Pipelines are built lazily on the
	// first GI-active frame (4.3 compute programs — never compiled on 4.1).
	void         CreateGIPipelines();
	void         EnsureGIShadowTargets(int width, int height);
	void         DestroyGIShadowTargets();
	void         EnsureGIProbeGrid();   // grid fit over the scene AABB, refit on geometry change
	void         EnsureGIProbeAtlas();
	void         DestroyGIProbeAtlas();
	// Half-res world-space G-buffer (position + normal + roughness/metallic).
	// Shared by the shadow-ray and reflection kernels — either can be the only
	// consumer, so it is not folded into RenderGIShadow. Uses THIS frame's
	// extraction (Metal lesson: mask and scene pass must share one camera).
	bool         RenderGIPrepass(const CommandBuffer& cmds, int width, int height,
	                             const glm::mat4& viewProj);
	// Compute shadow rays → temporal → blur on the pre-pass targets. Returns the
	// blurred mask texture (0 if unavailable).
	unsigned int RenderGIShadow(int width, int height, const glm::mat4& viewProj);
	// Specular trace → (temporal) → (blur) on the pre-pass targets. Returns the
	// texture the shading pass samples (rgb radiance, a confidence), 0 = the
	// pass could not run. probesValid = the DDGI atlases hold real data.
	unsigned int RenderGIReflections(int width, int height, const glm::mat4& viewProj,
	                                 bool probesValid);
	// GI-reflection sky (topic 173): the sky pass (DrawSkyFullscreen — clouds,
	// weather, stars) drawn into a small cube around the camera each frame the
	// reflections trace, so a ray that misses the scene returns the sky the
	// viewer sees instead of nothing (the composite's cloudless m_skyEnvCube).
	// Mirrors MetalRenderer::EncodeSkyReflCube; HE_GIREFL_SKY=0 turns it off.
	void         RenderSkyReflCube();
	unsigned int m_skyReflCube  = 0;     // GL_TEXTURE_CUBE_MAP RGBA16F, kSkyReflCubeSize²
	unsigned int m_skyReflFBO   = 0;
	bool         m_skyReflValid = false; // the cube holds THIS frame's sky
	// Only kSkyReflFacesPerFrame of the six faces are redrawn per frame (the clouds drift slowly; all six at
	// 512² cost ~2.5 ms on a 4070 at 1080p), the first frame draws all of them. A face not drawn keeps its picture.
	// One face of 256² per frame, as on Metal (measured there: 512² x 2 faces was most of the reflection pass).
	static constexpr int kSkyReflFacesPerFrame = 1;
	bool         m_skyReflBaked = false; // every face holds a picture
	int          m_skyReflPhase = 0;     // which pair of faces is next
	// The cube graph materials bind as heSkyEnv (unit 14). Transparent surfaces (water)
	// never reach the GI-reflection trace, so their specular lookup is the only place the
	// real sky (aurora, stars, clouds) can show in them; the CPU-baked m_skyEnvCube has none.
	unsigned int MaterialSkyCube() const
	{
		return (m_giReflEnabled && m_skyReflValid && m_skyReflCube) ? m_skyReflCube : m_skyEnvCube;
	}
	void         DispatchGIProbeUpdate();

	static constexpr int   kGIProbeOctSize     = 8;    // octahedral tile size

	bool         m_giPipelinesBuilt   = false;
	unsigned int m_giGBufProgram      = 0;
	// Instanced twin (kGiGBufInstancedVS) for GeometryPass batches; optional.
	unsigned int m_giGBufInstancedProgram = 0;
	int          m_uGiGBufInstViewProj    = -1;
	unsigned int m_giShadowCSProgram  = 0;
	unsigned int m_giTemporalProgram  = 0;
	unsigned int m_giAtrousProgram    = 0; // edge-aware a-trous on the shadow mask (Thema 134)
	unsigned int m_giProbeCSProgram   = 0;
	unsigned int m_giReflCSProgram       = 0; // specular trace (GLSL 430 compute)
	unsigned int m_giReflTemporalProgram = 0; // MRT: radiance+confidence / receiver pos
	unsigned int m_giReflBlurProgram     = 0; // separable, confidence-weighted
	// G-buffer + mask targets (all half-res).
	unsigned int m_giGBufFBO   = 0, m_giGBufPosTex = 0, m_giGBufNormTex = 0, m_giGBufDepth = 0;
	unsigned int m_giGBufMatTex = 0;                      // rgba16f, r = roughness, g = metallic (reflection kernel only)
	unsigned int m_giRawTex    = 0;                       // r16f, compute image store
	unsigned int m_giLocalMaskTex = 0;                    // rgba16f, per-pixel local-light visibility (1 channel per light, first 4)
	unsigned int m_giHistFBO[2] = { 0, 0 }, m_giHistTex[2] = { 0, 0 }; // RGBA16F ping-pong
	unsigned int m_giResultFBO = 0, m_giResultTex = 0;    // r16f, sampled by the scene
	unsigned int m_giFilterTmpFBO = 0, m_giFilterTmpTex = 0; // r16f, between the two a-trous iterations
	// Reflection chain: raw compute output → optional temporal ping-pong →
	// optional separable blur ending in m_giReflTex. All rgba16f half-res
	// (rgb = radiance arriving along the mirror ray, a = confidence).
	unsigned int m_giReflRawTex = 0;
	unsigned int m_giReflFBO = 0, m_giReflTex = 0;
	unsigned int m_giReflBlurFBO = 0, m_giReflBlurTex = 0;
	unsigned int m_giReflHistFBO[2]    = { 0, 0 };
	unsigned int m_giReflHistTex[2]    = { 0, 0 };
	unsigned int m_giReflHistPosTex[2] = { 0, 0 }; // receiver world pos (disocclusion reject)
	int          m_giShadowW = 0, m_giShadowH = 0;
	int          m_giHistIdx = 0;
	bool         m_giHistValid = false;
	glm::mat4    m_giPrevViewProj{1.0f};
	float        m_giFrameSeed = 0.0f;
	int          m_giReflHistIdx = 0;
	bool         m_giReflHistValid = false;
	glm::mat4    m_giReflPrevViewProj{1.0f};
	float        m_giReflFrameSeed = 0.0f;
	// Probe grid + atlases.
	glm::vec3    m_giGridOrigin{0.0f};
	glm::ivec3   m_giGridCounts{0};
	float        m_giProbeSpacing = HE::kGIProbeMinSpacing; // metres; grows with the scene (GIProbeGrid.h)
	int          m_giProbeCount = 0, m_giProbesPerRow = 0, m_giProbeCursor = 0;
	bool         m_giProbeGridBuilt = false;
	HE::GIProbeGridTracker m_giGridTrack; // when to re-check the fit (GIProbeGrid.h)
	unsigned int m_giIrrAtlas = 0, m_giVisAtlas = 0;
	// Per-program GI uniform locations for the three programs sharing kUnlitFS.
	struct GISceneLocs
	{
		int enabled = -1, shadowTex = -1, irrTex = -1, visTex = -1, localTex = -1;
		int gridOrigin = -1, gridCounts = -1, intensity = -1;
		int reflTex = -1, reflParams = -1;   // ray-traced reflections (own toggle)
		int ssrTex  = -1, ssrParams  = -1;   // screen-space reflections (own toggle)
	};
	GISceneLocs  m_giLocsUnlit, m_giLocsSkinned, m_giLocsInstanced;
	GISceneLocs  FetchGISceneLocs(unsigned int program) const;
	void         PushGISceneUniforms(const GISceneLocs& locs, bool active, bool reflActive,
	                                 bool ssrActive);
	HE::GiBlasStore                m_giBlas;          // per-mesh BLASes, concatenated (all meshes)
	std::vector<GIInstanceGpu>     m_giInstancesCpu;  // rebuilt per frame
	unsigned int m_giNodeSSBO        = 0;
	unsigned int m_giTriSSBO         = 0;
	size_t       m_giNodeCap         = 0;             // SSBO capacities in elements
	size_t       m_giTriCap          = 0;
	unsigned int m_giInstanceSSBO    = 0;
	int          m_giInstanceCount   = 0;
	// The landscape's height field for the shadow kernel (kGiHeightfieldGLSL). HE_GI_HEIGHTFIELD=0 = off.
	bool EnsureGiHeightfield(const GiHeightfield& hf);
	unsigned int m_giHfTex = 0;
	unsigned long long m_giHfVersion = 0, m_giHfKey = ~0ull;
	int          m_giHfTopLevel = 0;
	float        m_giHfMaxH = 0.0f;
	bool         m_giHfActive = false;
	bool         m_giShadowSep = false;   // the shadow kernel walks m_giShadowInstanceSSBO (thinned by distance)
	std::vector<GIInstanceGpu> m_giShadowInstancesCpu;
	unsigned int m_giShadowInstanceSSBO = 0;
	int          m_giShadowInstanceCount = 0;
	bool         m_giSupported       = false;         // GL >= 4.3, cached at Initialize
	bool         m_giEnabled         = false;
	float        m_giIndirectIntensity = 1.0f;
	float        m_giLightRadius       = 0.5f;        // degrees, shadow-ray cone
	int          m_giRaysPerProbe        = 128;
	int          m_giProbeBudgetPerFrame = 256;
	int          m_giShadowRays          = 2;     // sun rays per pixel (GISettings::shadowRays)
	float        m_giShadowHistoryWeight       = 0.9f;  // shadow-mask temporal history weight
	bool         m_giShadowFilter        = true;  // edge-aware a-trous on the mask
	// ── Ray-traced GI reflections (docs/gi-reflections-plan.md §10) ──────────
	// Independent of m_giEnabled: the pass needs the acceleration structures and
	// the half-res pre-pass, not the diffuse probe field (which it uses when it
	// is there and falls back to sun + ambient floor when it is not).
	bool         m_giReflEnabled      = false;
	float        m_giReflIntensity    = 1.0f;   // 0…1 mix against the sky cubemap
	float        m_giReflMaxRoughness = 0.6f;   // above this the sky term stands alone
	float        m_giReflMaxDistance  = 200.0f; // world-space ray length
	int          m_giReflQuality      = 1;      // 0 raw / 1 + blur / 2 + cone jitter + temporal

	// ── Screen-space reflections, FORWARD path (docs/ssr-cross-backend-plan.md
	// checkpoint A) ──────────────────────────────────────────────────────────
	// Line-for-line the shape of Metal's EncodeForwardSSR: the shared trace runs
	// at half resolution over the reflection MRT pre-pass and LAST frame's HDR
	// copy (Option A — one frame of content lag), the blur chain smooths it, and
	// the scene shaders sample the one resulting texture. No composite pass and
	// no glossy wide/mix stage: Metal's forward path has neither (the mix
	// pipeline there serves the GI reflections). The GL DEFERRED path keeps its
	// gate at zero — that is plan item A6 and deliberately out of scope.
	unsigned int m_ssrTraceProgram = 0;
	unsigned int m_ssrBlurProgram  = 0;
	bool         m_ssrProgramsTried = false;
	unsigned int m_ssrTraceUBO     = 0;  // SSRTraceUniforms  (binding point 6)
	unsigned int m_ssrBlurUBO      = 0;  // SSRBlurUniforms   (binding point 7)
	// Half-res targets. The history pair is written as an MRT (radiance +
	// receiver world position) so the temporal tier can reject disocclusions;
	// ping/refl are the blur chain's two buffers.
	unsigned int m_ssrHistFBO[2]   = { 0, 0 };
	unsigned int m_ssrHistRadTex[2] = { 0, 0 };
	unsigned int m_ssrHistPosTex[2] = { 0, 0 };
	unsigned int m_ssrPingFBO = 0, m_ssrPingTex = 0;
	unsigned int m_ssrReflFBO = 0, m_ssrReflTex = 0;
	int          m_ssrW = 0, m_ssrH = 0;
	int          m_ssrHistIdx   = 0;
	bool         m_ssrHistValid = false;
	glm::mat4    m_ssrPrevViewProj{1.0f};
	float        m_ssrFrameSeed = 0.0f;
	// Full-res copy of the PREVIOUS frame's HDR colour — the forward trace's
	// radiance source (Metal's m_ssrColorHist). Invalid on the first frame and
	// after every resize; the trace skips those frames entirely.
	unsigned int m_ssrColorHistFBO = 0, m_ssrColorHistTex = 0;
	int          m_ssrColorHistW = 0, m_ssrColorHistH = 0;
	bool         m_ssrColorHistValid = false;
	bool         m_ssrEnabled      = false;
	float        m_ssrIntensity    = 1.0f;
	float        m_ssrMaxRoughness = 0.6f;
	float        m_ssrMaxDistance  = 30.0f;
	float        m_ssrThickness    = 0.5f;
	int          m_ssrQuality      = 1;     // 0 = 16 steps, 1 = 32, 2 = 64 + temporal
	bool EnsureSSRPrograms();
	void EnsureSSRTargets(int width, int height);
	void DestroySSRTargets();
	// Trace + blur chain over the reflection pre-pass; returns the texture the
	// scene shaders sample (0 when the pass could not run this frame).
	unsigned int RenderForwardSSR(int pw, int ph, const glm::mat4& viewProj);
	// End-of-geometry-pass copy of m_hdrColor for NEXT frame's trace.
	void CaptureSSRColorHistory(int width, int height);

	// ── Offscreen viewport (editor scene view) ──────────────────────────────
	uint32_t     m_viewportReqW  = 0;   // requested by the UI, 0 = direct to window
	uint32_t     m_viewportReqH  = 0;
	int          m_viewportW     = 0;   // current FBO size
	int          m_viewportH     = 0;
	unsigned int m_viewportFBO   = 0;
	unsigned int m_viewportColor = 0;   // GL_TEXTURE_2D, doubles as ImTextureID
	unsigned int m_viewportDepth = 0;   // renderbuffer

	// Color textures replaced on viewport resize. The current frame's ImGui
	// draw list still references the old GL texture id, so deletion is
	// deferred a few frames — never done in the frame it was retired.
	struct RetiredTexture { unsigned int texture; int framesLeft; };
	std::vector<RetiredTexture> m_retiredTextures;
	void AgeRetiredTextures();

	// ── World-scale landscape (Thema 326, step 2 part B) ────────────────────
	// DrawLandscape asks the application's provider (IRenderer::SetLandscapeProvider) for the frame of the camera it is about to render
	// with and draws it into the bound HDR target, in the opaque pass before the sky; with `gbuffer` into the G-buffer that is bound
	// (the material's G-buffer tail; nothing when it has none). Returns whether the ground was drawn by its material.
	bool DrawLandscape(const glm::mat4& viewProj, unsigned int csmLightUbo = 0, bool gbuffer = false);   // csmLightUbo: a lighting block with the sun's cascades, or 0
	void DrawLandscapeDepth(const glm::mat4& viewProj);   // into the bound depth-only target (a shadow layer)
	void DrawLandscapeViewPos(const glm::mat4& viewProj, const glm::mat4& view);   // into the SSAO position pre-pass that is bound
	OpenGLLandscape m_landscape;
	bool            m_landscapeFailed = false;   // init failed once: not tried again
	bool            m_landscapeInGBuffer = false; // this frame's G-buffer pass drew the ground: no forward draw after the resolve
	unsigned int    m_landscapePosProgram = 0;    // DrawLandscapeViewPos: the landscape's vertex stage with a view-position fragment
	bool            m_landscapePosTried = false;
	void            DrawLandscapeGiGBuf(const glm::mat4& viewProj);   // into the GI pre-pass's targets that are bound
	unsigned int    m_landscapeGiProgram = 0;     // DrawLandscapeGiGBuf: the same vertex stage with the GI pre-pass's fragment
	bool            m_landscapeGiTried = false;
	void            DrawLandscapeVelocity(const glm::mat4& viewProjJit, const glm::mat4& viewProjNow, const glm::mat4& viewProjPrev);   // into the TAA velocity target that is bound
	unsigned int    m_landscapeVelProgram = 0;    // DrawLandscapeVelocity: the same vertex stage with the velocity fragment
	bool            m_landscapeVelTried = false;
	unsigned int    GetOrBuildLandscapeMaterialProgram(const HE::UUID& materialId, bool gbuffer = false);
	int             m_maxFragmentSamplers = 0;   // GL_MAX_TEXTURE_IMAGE_UNITS, read at Initialize
	HE::UUID        m_landscapeMaterialLoadTried{};   // the texture group's material this renderer tried to load from its path
};
