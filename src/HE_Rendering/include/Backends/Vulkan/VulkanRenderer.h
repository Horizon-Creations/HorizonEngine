#pragma once
#include <HorizonRendering/GeometryPool.h>
#include <HorizonRendering/ShadowCache.h>
#include <HorizonRendering/TemporalAA.h>
#include <cstdint>
#include <cstdlib>
#include <Renderer/IRenderer.h>
#include <MaterialGraph/MaterialParamLimits.h> // kMatParamFloats / kMatParamBytes
#include "VulkanShaderManager.h"
#include "VulkanFsr.h"
#include "Backends/Streamline/StreamlineDlss.h"
#include "Backends/Xess/XessSr.h"
#include "Backends/AntiLag/AntiLag2.h"
#include "VulkanUploadAlloc.h"
#include <HorizonRendering/RenderConstants.h>
#include <HorizonRendering/InstanceArena.h>
#include <HorizonRendering/RvtTableMirror.h>
#include <HorizonRendering/GpuScene.h>
#include <HorizonRendering/ClusterArena.h>
#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/RenderWorld.h>
#include <HorizonRendering/GiHeightfield.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/FrameCull.h>
#include <HorizonRendering/FoliageGpuCull.h>   // the foliage cull's CPU half (planFoliageCull / expectFoliageCounts)
#include <HorizonRendering/FrustumCuller.h>
#include <HorizonRendering/SkinBounds.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/RenderGraph.h>
#include <Renderer/GpuPassTimeline.h>   // per-pass GPU timing: GpuPassScope
#include <HorizonRendering/CommandBuffer.h>
#include <HorizonRendering/GiBvh.h>
#include <HorizonRendering/GiBlasStore.h>
#include <HorizonRendering/GIProbeGrid.h>
#include <Math/AABB.h>
#include <Types/UUID.h>
#include <material/MaterialShaderLibrary.h> // A4: shared cross-backend material shader layer
#include <vulkan/vulkan.h>
#include <deque>
#include <functional>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>

struct SDL_Window;
namespace HE { class VulkanLandscape; struct WorldPreviewFrame; }
struct TextureAsset; // ContentManager/Assets.h (full def included in the .cpp)

class VulkanRenderer : public IRenderer
{
public:
	VulkanRenderer();
	~VulkanRenderer();
	void Initialize(HE::Window* window) override;
	void Shutdown()                      override;
	void Render()                        override;
	Capabilities GetCapabilities() const override;

	// Multi-window support
	void AttachWindow(HE::Window* window) override;
	void DetachWindow(HE::Window* window) override;
	void RenderWindow(HE::Window* window) override;

	void*    GetInstance()       const;
	void*    GetPhysicalDevice() const;
	void*    GetDevice()         const;
	void*    GetQueue()          const;
	uint64_t GetRenderPass()     const;
	// The renderer's VkPipelineCache (REN-808), for ImGui_ImplVulkan_InitInfo::PipelineCache;
	// 0 with HE_VK_PIPELINE_CACHE=0.
	uint64_t GetPipelineCache()  const;
	uint32_t GetQueueFamily()    const;
	uint32_t GetImageCount()     const;

	void SetVSync(bool enabled) override;

	void SetDebugLines(const std::vector<DebugLine>& lines) override;
	void SetMoonTexture(const void* rgba8Pixels, int width, int height) override;
	void SetSSAOSettings(const SSAOSettings& s) override;
	void SetQualitySettings(const QualitySettings& s) override;
	void SetBloomSettings(const BloomSettings& s) override;
	void SetMotionBlurSettings(const MotionBlurSettings& s) override;
	void SetAntiAliasingSettings(const AntiAliasingSettings& s) override;
	void SetGISettings(const GISettings& s) override;
	void SetGIReflectionSettings(const GIReflectionSettings& s) override;
	void SetSSRSettings(const SSRSettings& s) override;
	// Cascaded shadow maps (project ShadowSettings) + the per-cascade debug
	// tint — the same contract GL, Metal, D3D11 and D3D12 honour.
	void SetShadowSettings(const ShadowSettings& s) override;
	// Vulkan has no CPU OcclusionCuller: the switch drives the GPU Hi-Z test of the bucketed static meshes (step 7d).
	void SetOcclusionCullingSettings(const OcclusionCullingSettings& s) override { m_occlusionGpu = s.enabled; }
	void SetShadowDebug(bool on) override;

	// Editor material/mesh hot-reload: drop the cached override-material texture / mesh GPU
	// state so the next frame re-resolves it from the ContentManager (mirrors GL/Metal).
	void InvalidateMaterial(const HE::UUID& materialId) override;
	void InvalidateMesh(const HE::UUID& meshId) override;
	// Build node-graph material pipelines ahead of their first draw (queued, drained at
	// the top of the next DrawScene: render thread, material resources up, and the pass
	// this frame renders into — HDR offscreen or swapchain — known) — mirrors GL/Metal.
	void WarmupMaterials(const std::vector<HE::UUID>& materialIds) override;
	void WarmupMeshes(const std::vector<HE::UUID>& meshIds) override;
	bool SupportsTessellation() const override { return m_tessSupported; }
	// The 3D clouds need the full cross-compiled sky AND the clouds-over-geometry pass (its pipeline and the two
	// render passes around it); without them the sky dome is all this backend draws. A frame that goes straight to
	// the swapchain (no HDR target) draws the dome too, see DrawScene.
	bool Supports3DClouds() const override
	{
		return m_skyFullModel && m_skyGeoPipelineHDR != VK_NULL_HANDLE
		    && m_cloudGeoRP != VK_NULL_HANDLE && m_cloudResumeRP != VK_NULL_HANDLE;
	}
	std::string GIReflectionsInactiveReason() const override { return m_giReflWhyNot; }
	// Editor texture hot-reload: drop a graph project texture (heTexP slot) so the
	// next material draw re-uploads it.
	void InvalidateTexture(const HE::UUID& textureId) override;

	FrameGpuStats GetFrameGpuStats() const override;

	// ImGui editor textures (content-browser icons + logo). Uploads the RGBA8
	// pixels to a sampled VkImage (+ view + linear sampler), then hands the view +
	// sampler to the editor-installed registrar (m_imguiTexRegistrar) which calls
	// ImGui_ImplVulkan_AddTexture. Returns the VkDescriptorSet-backed ImTextureID,
	// or nullptr if no registrar is installed.
	void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height) override;
	void  DestroyImGuiTexture(void* handle) override;

	// Offscreen viewport (editor scene view)
	void  SetViewportSize(uint32_t width, uint32_t height) override;
	// GetViewportTexture() is inherited from IRenderer; returns m_viewportImGuiHandle
	// which is a VkDescriptorSet registered by the editor via SetViewportImGuiHandle.
	bool  CaptureViewport(std::vector<uint8_t>& rgba,
	                      uint32_t& width, uint32_t& height) override;
	// One still of the world from somebody else's camera (MCP scene_screenshot).
	// Contract in IRenderer.h; the shape is D3D11's/D3D12's — DrawViewportFrame()
	// below is the part of Render() this borrows, the swapchain half stays behind.
	bool  RenderSceneImage(const EditorCameraOverride& camera, uint32_t width, uint32_t height,
	                       std::vector<uint8_t>& rgba) override;
	bool  RenderUIImage(const std::vector<UIRenderObject>& uiObjects, uint32_t width, uint32_t height,
	                    const glm::vec4& clear, std::vector<uint8_t>& rgba) override;
	// Runtime Virtual Texture (Thema 333, docs/rvt-design-2026-11-04.md): the page pool, one page table per consumer
	// material, the per-landscape material swap. A page is RenderSceneImage's raw frame copied into a pool slice.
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
	// (DrawScene's drawGroundMaterial splits the frame's patches with HE::splitRvtTilePatches).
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
	void  BeginRvtPages(uint32_t pagePx) override;
	void  EndRvtPages() override;
	// An arbitrary world into a per-slot offscreen target (Class Editor, Mesh
	// viewer, secondary Scene viewports) — the GL/Metal contract in IRenderer.h,
	// recorded into a one-shot command buffer and waited for. Returns the
	// VkDescriptorSet the editor's registrar built for the slot (null without one).
	void* RenderWorldPreview(ContentManager& cm, HorizonWorld& world,
	                         uint32_t width, uint32_t height,
	                         const EditorCameraOverride& camera,
	                         const glm::vec3& origin = glm::vec3(0.0f),
	                         const WorldPreviewEnv& env = {},
	                         glm::mat4* outViewProj = nullptr,
	                         uint32_t slot = 0) override;
	// Returns VkImageView for the viewport color image (for ImGui_ImplVulkan_AddTexture).
	void* GetViewportVkImageView() const;
	void* GetViewportVkSampler()   const;
	// The packaged game: Render() runs the viewport frame at the swapchain's
	// size and draws its result into the swapchain image (docs/spielpfad-
	// postfx-parity-analyse-2026-10-03.md, Weg a).
	void  SetSwapchainPostProcessing(bool enabled) override;
	void  SetFrameGeneration(int multiplier) override;   // acted on in Render(): the game's swapchain frames, with FSR / DLSS
	void  SetLowLatencyMode(int mode) override;          // NVIDIA Reflex through Streamline (supportsReflex)
	bool  HasViewportResourceChanged() const;
	void  ClearViewportResourceChanged();
	// The Vulkan stand-in for a D3D12 fence value. Every frame handed to the
	// queue with a frame fence — main window and secondary windows alike, both
	// draw the ImGui overlay — gets the next serial; GetCompletedFrameSerial()
	// is the highest serial whose fence has signalled, so every frame at or
	// below it has finished on the GPU. The editor parks the viewport's old
	// ImGui descriptor set behind GetSubmittedFrameSerial() and frees it once
	// the completed serial reaches that value (Thema 124).
	uint64_t GetSubmittedFrameSerial() const { return m_submitSerial; }
	uint64_t GetCompletedFrameSerial();

	// View mode (IRenderer::SetViewMode) as the two questions the passes ask.
	// Wireframe is drawn unlit — shaded edges say nothing a flat edge does not,
	// and the flat one reads far better against the sky. Mirrors GL/Metal/D3D11/D3D12.
	bool  UnlitViewActive() const
	{
		return m_viewMode == HE::ViewMode::Unlit || m_viewMode == HE::ViewMode::Wireframe || m_viewMode == HE::ViewMode::RvtDebug;
	}
	bool  WireframeViewActive() const { return m_viewMode == HE::ViewMode::Wireframe; }

private:
	void createInstance();
	void createSurface();
	void pickPhysicalDevice();
	void createDevice();
	void createSwapchain(uint32_t w, uint32_t h);
	void createRenderPass();
	void createFramebuffers();
	void createCommandBuffers();
	void createSyncObjects();
	void createImageSyncObjects();   // per-swapchain-image present semaphores + in-flight fences
	void destroySwapchain();
	// Rebuild the swapchain + depth + framebuffers + command buffers for the
	// window's current size. Called on resize (vkAcquire/Present reports
	// OUT_OF_DATE/SUBOPTIMAL) and on VSync changes.
	// dlssgLoad 1 / 0: DLSS Frame Generation loaded / unloaded between the old swapchain and the new; -1 (a resize,
	// vsync): the new one without it, the next frame that wants it makes the swapchain again with it.
	void recreateSwapchain(int dlssgLoad = -1);

	// ── Scene draw path ─────────────────────────────────────────────────────
	void           createDepthResources();
	void           destroyDepthResources();
	void           createScenePipeline();
	void           destroyScenePipeline();
	// A4: node-graph material pipelines (built from MaterialShaderLibrary SPIR-V, or from
	// the pak's precompiled variant when `precompiled` is set — the only source in a
	// flavour built without the cross-compiler, see ShaderCompilerStub.cpp).
	void           createMaterialResources();
	void           destroyMaterialResources();
	VkPipeline     GetOrBuildMaterialPipeline(uint64_t hash, const std::string& frag,
	                                           const std::string& vertBody,
	                                           const MaterialShaderVariant* precompiled,
	                                           bool hdr, bool transparent, bool gbuffer = false,
	                                           bool instanced = false, bool bindless = false, bool shadow = false,
	                                           bool foliage = false);
	void           DrawScene(VkCommandBuffer cmd, uint32_t width, uint32_t height, bool hdr = false);
	VkShaderModule loadShaderModule(const char* spvFileName);
	uint32_t       findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags props) const;
	uint32_t       mappableVramType(uint32_t typeBits) const;   // the GPU's own memory the CPU can map whole; ~0u without

	// ── Cascaded shadow maps ────────────────────────────────────────────────
	// One depth image with kCsmCascades array layers (one per cascade): a
	// 2D_ARRAY view (m_shadowView) the scene pass samples through binding 1
	// (graph materials: heCsm, binding 12), plus one 2D per-layer view and its
	// own framebuffer per cascade for the depth pass — a Vulkan framebuffer
	// renders into a single layer view, the render pass itself is layer-
	// agnostic and stays shared with EncodeDecalDepth. Mirrors GL's
	// GL_TEXTURE_2D_ARRAY / Metal's texture2d_array / the D3D11+D3D12 arrays.
	// The cascade count MUST match scene.frag's cascadeVP[3] and stay ≤
	// ShadowData::kMaxCascades; the extractor fits the project's count (1..3).
	static constexpr int kCsmCascades = 3;
	void createShadowResources();       // pass + sampler (once) + the images
	void destroyShadowResources();
	void createShadowImages();          // the size-dependent part: image, views, framebuffers
	void destroyShadowImages();
	void writeShadowDescriptors();      // scene set binding 1 → the array view, every frame slot
	// The frame's one walk of the world (Thema 162, step 4): the project's shadow settings
	// and the content manager go into the extractor, then RenderExtractor::extract fills
	// m_renderWorld at `aspect`. The two places that record a frame (Render() without a
	// viewport, DrawViewportFrame) call it once before the cascades, so the walk belongs to
	// the frame and not to the shadow pass; EncodeShadowMap calls it again as its guarantee
	// that m_renderWorld holds the walk at ITS aspect, which then is a key compare inside the
	// extractor (RenderExtractor::beginFrame), not a walk. One function for both on purpose:
	// the second call only stays a key compare while it pushes exactly what the first pushed.
	// tests/test_culling.cpp pins that the pass goes through it.
	void extractFrame(float aspect);
	// Every object's world bound replaced by the real bound of its resolved mesh
	// (RenderObject::refineWorldBounds), once per walk of the extractor: the walk lives in
	// m_renderWorld for the whole frame, so the two places that record a frame do the loop right
	// after the walk, and every pass calls this again as its guarantee that the bounds are real
	// and finds it done. A new walk or a different object array starts over (Thema 162, step 4).
	void refineObjectBounds();
	HE::ReprojectionOrigin m_reprojOrigin;   // after every walk (rebaseReprojection): SSR, GI, fog, motion blur follow a shift
	void rebaseReprojection()
	{
		m_reprojOrigin.rebase(m_renderWorld.worldOrigin, { &m_ssrPrevViewProj, &m_mbPrevViewProj, &m_fogPrevViewProj, &m_giPrevViewProj },
		                      { &m_fogPrevCam });
	}
	// The GPU scene tables (HorizonRendering/GpuScene.h, gpu-driven step 4) follow the walk: only the dirty byte ranges go
	// up, through the staging ring into device-local storage buffers. Nothing reads them yet (step 7).
	void uploadGpuScene();
	void releaseGpuScene();
	HE::GpuSceneMirror m_gpuScene;
	FrameCull m_frameCull;   // the walk's refined bounds, the culls over them and the camera cull of the frame
	uint64_t  m_frameStamp = 0;   // bumped once per Render()
	// Camera cull + draw order of m_renderWorld into m_visible / m_sortedIndices, shared by the
	// passes of one frame that ask with the same walk and camera.
	void cullCameraObjects();
	// Own render pass, before the scene. `aspect` is the camera aspect the
	// cascades are fit against — the single map never cared, a cascade fit to
	// a square frustum drops the screen edges of a wide viewport.
	void EncodeShadowMap(VkCommandBuffer cmd, float aspect);
	// Everything a frame records when the scene goes into the editor's offscreen
	// viewport: the cascades fit to the viewport aspect, the decal depth pre-pass,
	// GI/SSAO/SSR, the scene into HDR (or straight into the viewport image without
	// PostFX), bloom, tonemap, AA resolve and the UI canvas. Recorded into an
	// already-open command buffer; records NOTHING of the swapchain (no acquire,
	// no backbuffer pass, no ImGui overlay, no timestamps, no present) — those
	// stay in Render(), which is the only caller that has a swapchain image.
	// RenderSceneImage() records it into a one-shot buffer instead. Assumes the
	// viewport resources exist and m_viewportW/H are the size to draw at.
	void DrawViewportFrame(VkCommandBuffer cmd);
	VkImage        m_shadowImage    = VK_NULL_HANDLE;
	VkDeviceMemory m_shadowMemory   = VK_NULL_HANDLE;
	VkImageView    m_shadowView     = VK_NULL_HANDLE;              // 2D_ARRAY, all cascades (sampled)
	VkImageView    m_shadowLayerView[kCsmCascades] = {};           // 2D, one layer (depth target)
	VkFramebuffer  m_shadowFB[kCsmCascades]        = {};           // one per cascade layer
	VkSampler      m_shadowSampler  = VK_NULL_HANDLE;
	VkRenderPass   m_shadowPass     = VK_NULL_HANDLE;
	VkPipeline     m_shadowPipeline = VK_NULL_HANDLE;
	// Instanced twin (scene_shadow_instanced.vert): one draw per run of
	// same-mesh casters, clip * model per caster from the instance buffer.
	VkPipeline     m_shadowInstancedPipeline = VK_NULL_HANDLE;
	// The same depth-only pipelines for a CAMERA depth (EncodeDecalDepth): reversed-Z, GREATER.
	VkPipeline     m_camDepthPipeline          = VK_NULL_HANDLE;
	VkPipeline     m_camDepthInstancedPipeline = VK_NULL_HANDLE;
	uint32_t       m_shadowSize     = HE::kShadowMapResolution;
	// Project ShadowSettings (IRenderer::SetShadowSettings): distance /
	// cascade count / split lambda go to the extractor, the bias pair to the
	// scene shader, a resolution change re-creates the images at the top of
	// the next Render() (after vkDeviceWaitIdle, like the viewport resize) —
	// never from the setter, which may land between passes.
	ShadowSettings m_shadowSettings;
	bool           m_shadowSizeDirty = false;
	bool           m_debugShadowCascades = false;
	// Per-cascade caster cull/sort scratch (NOT m_visible/m_sortedIndices —
	// those hold the camera cull DrawScene consumes).
	std::vector<ShadowViewCpu>   m_shadowViews;
	// The cascade constants DrawScene uploads into the Frame UBO; filled by
	// EncodeShadowMap from the SAME extract the cascades were rendered with
	// (DrawScene re-extracts, and a mid-frame world edit would otherwise let
	// the sampled matrices drift from the rendered slices).
	glm::mat4 m_cascadeClip[kCsmCascades] = { glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f) };
	glm::vec4 m_cascadeSplits = glm::vec4(1e9f, 1e9f, 1e9f, 0.0f);
	glm::vec3 m_cascadeCamFwd = glm::vec3(0.0f, 0.0f, -1.0f);
	bool      m_shadowRenderedThisFrame = false;
	bool      m_shadowLayoutValid = false; // all layers left UNDEFINED at least once (see EncodeShadowMap)
	// Kept sun cascades (gpu-driven step 15, HE_SHADOW_CACHE=0: every cascade drawn every frame; mirrors Metal): the
	// static casters' own array (m_shadowStatic*), a scratch layer for moving a kept map (a copy may not overlap itself),
	// m_shadowLoadPass (the shadow pass that keeps what is there, for a rect drawn again), what changed (m_shadowCache).
	VkRenderPass   m_shadowLoadPass = VK_NULL_HANDLE;
	VkImage        m_shadowStaticImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_shadowStaticMemory = VK_NULL_HANDLE;
	VkImageView    m_shadowStaticLayerView[kCsmCascades] = {};
	VkFramebuffer  m_shadowStaticFB[kCsmCascades]        = {};
	VkImage        m_shadowScratchImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_shadowScratchMemory = VK_NULL_HANDLE;
	bool           m_shadowStaticValid = false;   // the static array was drawn whole once (else UNDEFINED)
	HE::ShadowPageCache m_shadowCache;
	uint64_t  m_shadowCacheEpoch = 0;     // changes that redraw them all (mesh, material, texture, the images)
	uint64_t  m_shadowCacheTiles = 0;     // the landscape's uploads/table changes/generations last frame
	glm::vec3 m_shadowCacheCam{ 0.0f };
	std::vector<std::pair<HE::AABB, bool>> m_shadowMovers;   // (box, static too) last frame's boxes drawn anew every frame
	std::unordered_map<HE::UUID, bool> m_shadowWpo;          // whether a material's shadow moves its vertices
	void updateShadowCache(VkCommandBuffer cmd, bool ground);
	// A rect of one depth layer into another (both sampled-layout layers, back to that layout); dstUndefined: the target
	// layer was never drawn (its content is discarded).
	void copyShadowRect(VkCommandBuffer cmd, VkImage src, uint32_t srcLayer, VkImage dst, uint32_t dstLayer,
	                    int sx, int sy, int dx, int dy, int w, int h, bool dstUndefined = false);

	// ── Local (point/spot) shadow atlas ─────────────────────────────────────
	// Same depth-array pattern as the cascades, independent of the directional
	// light: ShadowData::kMaxLocalShadowLayers layers (spot = 1, point = 6
	// cube faces), a per-layer view + framebuffer for the depth pass (through
	// the shared m_shadowPass / m_shadowPipeline / m_shadowSampler) and one
	// 2D_ARRAY view the scene pass samples through binding 9 (graph materials:
	// heLocalShadow, binding 13). Fixed 1024² per view like Metal/GL/D3D —
	// not part of the project ShadowSettings, built once with the cascades.
	static constexpr int      kLocalShadowLayers = 16; // == ShadowData::kMaxLocalShadowLayers
	static constexpr uint32_t kLocalShadowSize   = 1024;
	void createLocalShadowImages();
	void destroyLocalShadowImages();
	VkImage        m_localShadowImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_localShadowMemory = VK_NULL_HANDLE;
	VkImageView    m_localShadowView   = VK_NULL_HANDLE;           // 2D_ARRAY, all layers (sampled)
	VkImageView    m_localShadowLayerView[kLocalShadowLayers] = {}; // 2D, one layer (depth target)
	VkFramebuffer  m_localShadowFB[kLocalShadowLayers]        = {}; // one per layer
	// Per-layer light clip transforms DrawScene uploads into the Frame UBO —
	// filled by EncodeShadowMap from the same extract the layers were rendered
	// with (same reason as m_cascadeClip). Count = layers rendered this frame.
	glm::mat4 m_localShadowClip[kLocalShadowLayers] = {};
	int       m_localShadowLayerCount = 0;   // 0 = the atlas was not rendered this frame
	bool      m_localShadowLayoutValid = false; // all layers left UNDEFINED at least once

	// ── Screen-space decals (docs/decals-cross-backend-plan.md §2.1 "Weg 2") ─
	// Vulkan has no G-buffer, so decals are NOT composited into a base-colour
	// attachment like on Metal/GL — they are blended into the lit forward colour
	// target at the end of the opaque pass. That needs the scene depth as a
	// SAMPLED texture, and the depth attachment of the active render pass cannot
	// be sampled while it is bound; hence a depth PRE-pass into an image of our
	// own, rendered with the camera's view-proj right before the scene pass.
	// The pre-pass reuses m_shadowPass (depth-only, m_depthFormat, final layout
	// SHADER_READ_ONLY — exactly what is needed) and therefore m_shadowPipeline:
	// a framebuffer's size is independent of its render pass, so only the image
	// and the framebuffer are ours. Keep those three facts about m_shadowPass in
	// sync if the shadow map ever changes format.
	struct DecalDepth
	{
		VkImage        image = VK_NULL_HANDLE;
		VkDeviceMemory mem   = VK_NULL_HANDLE;
		VkImageView    view  = VK_NULL_HANDLE;
		VkFramebuffer  fb    = VK_NULL_HANDLE; // built lazily: m_shadowPass exists only after init
		uint32_t       w = 0, h = 0;
	};
	DecalDepth m_decalDepth;      // swapchain-sized (game path)
	DecalDepth m_decalDepthVp;    // editor-viewport-sized
	// Which of the two the pre-pass filled this frame — chosen in Render() where
	// `useViewport` is known, read by DrawScene where it is not.
	const DecalDepth* m_decalDepthActive = nullptr;
	bool createDecalDepth(DecalDepth& d, uint32_t w, uint32_t h);
	void destroyDecalDepth(DecalDepth& d);
	// Scene depth from the camera into `d`, opaque static meshes only (see the
	// limitation note in the plan). No-op without decals in the frame.
	void EncodeDecalDepth(VkCommandBuffer cmd, DecalDepth& d);
	// One unit-cube projector per decal, drawn INSIDE the currently open render
	// pass. Caller restores its own pipeline/sets. `depthView` is what the decal
	// reconstructs from: the DecalDepth pre-pass image in a forward frame, GB3
	// in a deferred one (both SHADER_READ_ONLY). intoGBuffer (Thema 150 S5):
	// the unshaded decalFragmentSampled into GB0 inside m_gbDecalRP, lit by the
	// resolve afterwards — GL's deferred decal.
	void EncodeDecals(VkCommandBuffer cmd, VkImageView depthView,
	                  uint32_t width, uint32_t height, bool hdr, bool intoGBuffer = false);
	bool EnsureDecalPipelines();
	void destroyDecalPipelines();
	// Decal base texture by UUID (DecalData::textureId is a TEXTURE, not a
	// material — the albedo cache is keyed by material id and cannot serve it).
	// Returns nullptr while the asset is still loading or unsupported.
	const VkImageView* resolveDecalTexture(const HE::UUID& textureId);

	VkDescriptorSetLayout m_decalSetLayout    = VK_NULL_HANDLE;
	VkPipelineLayout      m_decalPipeLayout   = VK_NULL_HANDLE;
	VkPipeline            m_decalPipeline     = VK_NULL_HANDLE; // m_renderPass (LDR + viewport)
	VkPipeline            m_decalPipelineHDR  = VK_NULL_HANDLE; // m_postFxSceneRP (RGBA16F)
	VkPipeline            m_decalPipelineGB   = VK_NULL_HANDLE; // m_gbDecalRP (GB0 SRGB), optional
	VkSampler             m_decalDepthSampler = VK_NULL_HANDLE; // NEAREST: no interpolation across silhouettes
	VkDescriptorPool      m_decalPool[2]      = {};             // per frame in flight, reset whole
	struct DecalFrameBuf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* mapped = nullptr; };
	DecalFrameBuf         m_decalUBO[2];
	bool                  m_decalTried        = false;          // pipeline build attempted (and failed)
	static constexpr uint32_t k_maxDecals       = 256;
	static constexpr uint32_t k_decalSlotStride = 512; // DecalUniforms > 256 B; stride ≥ minUniformBufferOffsetAlignment

	VkInstance               m_instance       = VK_NULL_HANDLE;
	uint32_t                 m_instanceApiVersion = 0; // actual requested VkApplicationInfo::apiVersion
	VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE; // validation → Logger (debug only)
	// Debug names for images a validation message may point at: the layer prints
	// the name in the brackets after the handle ("VkImage 0x…[SSAO blur]"), which
	// survives the logger's 512-byte line cut. Null without VK_EXT_debug_utils.
	PFN_vkSetDebugUtilsObjectNameEXT m_setObjectName = nullptr;
	void nameImage(VkImage img, const char* name) const;
	VkPhysicalDevice         m_physDevice     = VK_NULL_HANDLE;
	mutable int              m_memBudgetExt   = -1;   // VK_EXT_memory_budget offered: -1 not asked yet (GetFrameGpuStats)
	VkPhysicalDeviceMemoryProperties m_memoryProperties{}; // cached once in createDevice(); static for the device's lifetime
	VkDevice                 m_device         = VK_NULL_HANDLE;
	VkQueue                  m_graphicsQueue  = VK_NULL_HANDLE;
	uint32_t                 m_graphicsFamily = 0;
	VkSurfaceKHR             m_surface        = VK_NULL_HANDLE;
	VkSwapchainKHR           m_swapchain      = VK_NULL_HANDLE;
	VkFormat                 m_swapFormat{};
	VkExtent2D               m_swapExtent{};
	std::vector<VkImage>     m_swapImages;
	std::vector<VkImageView> m_swapViews;
	VkRenderPass             m_renderPass     = VK_NULL_HANDLE;
	std::vector<VkFramebuffer> m_framebuffers;
	VkCommandPool            m_cmdPool        = VK_NULL_HANDLE;
	std::vector<VkCommandBuffer> m_cmdBufs;

	VkSemaphore m_imageReady[2]{};              // per frame-in-flight (acquire signal)
	std::vector<VkSemaphore> m_renderDone;      // per SWAPCHAIN IMAGE (present wait) —
	                                            // a per-frame present semaphore is reused
	                                            // while the swapchain may still hold it.
	VkFence     m_frameFence[2]{};              // per frame-in-flight (submit fence)
	std::vector<VkFence>     m_imagesInFlight;  // per image: the fence currently using it
	uint32_t    m_currentFrame = 0;
	uint64_t    m_frameSerial[2]{};             // serial of the submit m_frameFence[i] guards
	uint64_t    m_submitSerial    = 0;          // last serial handed out (main + extra windows)
	uint64_t    m_completedSerial = 0;          // cached; only ever grows

	// ── Depth buffer (shared, transient) ────────────────────────────────────
	VkImage        m_depthImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_depthMemory = VK_NULL_HANDLE;
	VkImageView    m_depthView   = VK_NULL_HANDLE;
	VkFormat       m_depthFormat = VK_FORMAT_D32_SFLOAT;

	// ── Scene pipeline ──────────────────────────────────────────────────────
	// Per-object data (MVP + model) goes through push constants; per-frame data
	// (camera + lights) through a host-visible UBO bound via a descriptor set,
	// one per frame in flight.
	VkDescriptorSetLayout m_sceneSetLayout             = VK_NULL_HANDLE;
	VkPipelineLayout      m_scenePipelineLayout        = VK_NULL_HANDLE;
	VkPipeline            m_scenePipeline              = VK_NULL_HANDLE;
	VkPipeline            m_sceneTransparentPipeline   = VK_NULL_HANDLE;
	VkPipeline            m_scenePipelineHDR           = VK_NULL_HANDLE;
	VkPipeline            m_sceneTransparentPipelineHDR= VK_NULL_HANDLE;
	VkPipeline            m_sceneInstancedPipeline     = VK_NULL_HANDLE; // A3: real GPU instancing
	VkPipeline            m_sceneInstancedPipelineHDR  = VK_NULL_HANDLE; // A3
	// A3: per-frame instance-transform vertex buffer (host-visible, mapped; binding 1,
	// VK_VERTEX_INPUT_RATE_INSTANCE for the instanced scene pipeline). Ring per frame.
	struct InstanceBuf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* mapped = nullptr; };
	InstanceBuf           m_instanceBuf[2];
	static constexpr uint32_t k_maxInstances = 65536; // instance-buffer capacity (A3)
	static constexpr uint32_t k_instStride   = 128;   // bytes per instance = 2 × mat4 (mvp, model)
	// Slots of m_instanceBuf[m_currentFrame] and its overflow chunks, handed out by
	// m_instArena. A member, not a DrawScene local: the shadow pass, runGi and runSSAO
	// record their instanced depth draws into the SAME command buffer before the
	// geometry pass, and the GPU reads every slot only at submit — so each pass takes
	// slots of its own. Reset at the top of Render() and DrawViewportFrame()
	// (beginInstanceFrame).
	// Instance arena (Thema 182, plan 2f; sizing step 8). Every instanced run of a frame
	// takes its own slots (each shadow cascade, the SSAO/GI pre-passes, the scene), so
	// foliage asks for several times its visible count; past k_maxInstances every run
	// fell back to one draw per object (complete, but 56k draws at 100k plants). A full
	// chunk now opens a further one; every slot's main buffer grows to what the largest
	// frame asked. The sizing is HE::InstanceArena (shared with D3D12, tested in
	// he_tests); its budget (512 MiB a frame, HE_INST_ARENA_MIB) bounds a frame. Overflow
	// chunks and replaced main buffers age out in m_instRetired (swept at the top of
	// Render(), like m_retiredViewports).
	struct RetiredInstBuf { InstanceBuf b; int frames; };
	std::vector<RetiredInstBuf> m_instRetired;
	uint32_t              m_instMainCap[2] = {};  // m_instanceBuf[slot] size, in instances
	InstanceBuf           m_instCur{};            // the chunk being filled (main or overflow)
	HE::InstanceArena     m_instArena{ HE::InstanceArena::budgetFromEnv(k_instStride) };
	uint32_t              m_instWant     = 0;     // main size the slots grow to (largest frame asked)
	bool                  m_instArenaWarned = false;
	bool createInstanceBuf(uint32_t instances, InstanceBuf& out);
	void destroyInstanceBuf(InstanceBuf& b);
	void beginInstanceFrame();
	bool allocInstances(uint32_t count, VkBuffer& buf, VkDeviceSize& offset, uint8_t*& cpu);
	// Same-mesh runs of the camera-view depth pre-passes (SSAO position, GI
	// G-buffer); the shadow layers keep m_shadowViews.
	RenderSorter::DepthBatchList m_preBatches;
	// One instanced draw for a depth-only run (shadow caster run, SSAO or GI
	// pre-pass run): `count` {A, B} matrix pairs from fill(k, pair) go into the
	// next free slots of the frame's instance buffer, bound at binding 1, and
	// `restorePipe` is bound again afterwards. Vertex/index buffers are the
	// caller's. false = nothing drawn (no twin pipeline, buffer full, a run of
	// one, HE_DEPTH_INSTANCING=0): the caller loops. Defined in the .cpp, the
	// only translation unit that calls it.
	template <class Fill>
	bool drawDepthInstanced(VkCommandBuffer cmd, VkPipeline instPipe, VkPipeline restorePipe,
	                        uint32_t indexCount, const InstanceRun& run, Fill&& fill);
	VkDescriptorPool      m_descPool            = VK_NULL_HANDLE;
	struct FrameUBO
	{
		VkBuffer        buf    = VK_NULL_HANDLE;
		VkDeviceMemory  mem    = VK_NULL_HANDLE;
		void*           mapped = nullptr;
		VkDescriptorSet set    = VK_NULL_HANDLE;
	};
	FrameUBO m_frameUBO[2];

	// ── Clustered lighting (plan P7 on the forward path) ─────────────────────
	// Three host-visible SSBOs per frame in flight (lights / grid / indices),
	// written once per frame from HE::BuildClusterLights and bound at set 0
	// bindings 10/11/12 of the scene set (the skinned pipeline shares that
	// layout) and at bindings 24/25/26 of every graph-material set (Thema 117,
	// fragmentClustered). Sized once from the LightPacking caps. m_forwardClustered is
	// the HE_FORWARD_CLUSTER=0 A/B guard (8-light window carries everything).
	struct ClusterBuffer
	{
		VkBuffer       buf    = VK_NULL_HANDLE;
		VkDeviceMemory mem    = VK_NULL_HANDLE;
		void*          mapped = nullptr;
	};
	ClusterBuffer m_clusterLights[2];
	ClusterBuffer m_clusterGrid[2];
	ClusterBuffer m_clusterIdx[2];
	bool m_clusterReady      = false;
	bool m_forwardClustered  = true;
	bool m_clusterCapWarned  = false;

	// ── A4: node-graph material pipelines ────────────────────────────────────
	// Graph materials (Material-Node editor) render through per-material VkPipelines
	// built at draw time from MaterialShaderLibrary SPIR-V. Compiled in regardless of
	// HE_HAVE_SHADERC: without the cross-compiler the SPIR-V comes from the pak's
	// precompiled variants, and a material that has neither falls back to built-in PBR.
	// Canonical descriptor set 0 layout (matches the generated SPIR-V exactly):
	//   b0 UBO(FS) HeLighting | b1 UBO(VS) U | b2 tex(FS) heTex0 | b3 UBO(FS) HeParams
	//   b4..7 tex(FS) heTexP0..3 | b8/b9 UBO(VS) HeLighting/HeParams (WPO custom vertex).
	//   Full table (GI/CSM/SSR/atlas samplers, b24..26 cluster SSBOs): VulkanMaterialLayout.h.
	HE::MaterialShaderLibrary m_matShaderLib;
	std::unordered_map<uint64_t, VkPipeline> m_materialPipelines; // key = hash ^ hdr-bit
	VkDescriptorSetLayout m_matSetLayout      = VK_NULL_HANDLE;
	VkPipelineLayout      m_matPipelineLayout = VK_NULL_HANDLE;
	// A material on a UI quad (runUIPass): the material's set with the two rows the UI domain numbers differently. Its
	// fragment reads HeUI at binding 8 (per quad, a dynamic offset like U) and heBackdrop at 9, where a mesh's custom
	// vertex reads HeLighting/HeParams. Keyed by fragment hash and the pass the quad is drawn in.
	VkDescriptorSetLayout m_uiMatSetLayout      = VK_NULL_HANDLE;
	VkPipelineLayout      m_uiMatPipelineLayout = VK_NULL_HANDLE;
	std::unordered_map<uint64_t, VkPipeline> m_uiMaterialPipelines;
	VkPipeline GetOrBuildUIMaterialPipeline(const HE::UUID& materialId, VkRenderPass rp, bool* usesBackdrop = nullptr);
	// heBackdrop: what the UI pass has drawn so far, with a mip chain (the blur radius picks a level). Copied out of
	// the viewport image between two halves of the pass (snapshot in runUIPass).
	VkImage        m_uiBackdropImg     = VK_NULL_HANDLE;
	VkDeviceMemory m_uiBackdropMem     = VK_NULL_HANDLE;
	VkImageView    m_uiBackdropView    = VK_NULL_HANDLE;
	VkSampler      m_uiBackdropSampler = VK_NULL_HANDLE;
	uint32_t       m_uiBackdropW = 0, m_uiBackdropH = 0, m_uiBackdropMips = 0;
	void destroyUIBackdrop();
	// The tile landscape drawn with a material: the material's set plus the landscape's rows 50-60, and a pipeline layout with
	// the per-patch push constant (createMaterialResources). Null: the device's fragment stage cannot hold them.
	VkDescriptorSetLayout m_lsMatSetLayout      = VK_NULL_HANDLE;
	VkPipelineLayout      m_lsMatPipelineLayout = VK_NULL_HANDLE;
	VkPipeline GetOrBuildLandscapeMaterialPipeline(uint64_t hash, const std::string& frag, bool hdr, bool gbuffer = false);
	HE::UUID   m_landscapeMaterialLoadTried{};   // the texture group's material this renderer tried to load from its path
	VkDescriptorPool      m_matPool[2]        = {};  // per frame; reset whole each frame
	struct MatFrameBuf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* mapped = nullptr; };
	MatFrameBuf m_matLightBuf[2];   // HeLighting (64 B, filled once per frame)
	MatFrameBuf m_matObjBuf[2];     // U ring      (k_matMaxDraws × 256 B, one slot per draw)
	MatFrameBuf m_matParBuf[2];     // HeParams ring (k_matMaxDraws × 256 B, one slot per draw)
	// The UI pass's own HeLighting (time, sun, ambient) and the frame the material pool was last reset for: DrawScene
	// does both for a scene with objects and returns before either in an empty one, which is every world-less app.
	MatFrameBuf m_uiMatLightBuf[2];
	uint64_t    m_matResetSerial[2] = {};
	bool        m_matStartedByShadow[2] = {};   // this recording's shadow pass reset the pool and ring (step 6e): DrawScene leaves them
	uint32_t    m_matDrawCursor[2]  = {};    // per-frame ring/descriptor-set cursor
	// Per frame: hash of a graph-material draw's descriptor writes -> the set already written for it
	// (shared across draws; cleared with the pool). The ring slot is a dynamic offset, not part of the key.
	std::unordered_map<uint64_t, VkDescriptorSet> m_matSetCache[2];
	bool        m_matReady          = false; // true once createMaterialResources() succeeded
	// heLandscapeWeights (binding 14) is in m_matSetLayout — false only on a device whose
	// per-stage sampler limit is the spec minimum (VulkanMaterialLayout.h, Thema 143).
	bool        m_matLandscapeWeights = false;
	bool        m_matLandscapeWarned  = false; // one-time notice for the fallback above
	// heFogVolume (binding 34, Thema 225 step 5) is in m_matSetLayout. False only on a device
	// whose per-stage image limit cannot hold the 18th fragment image (fogVolumeFit); the
	// materials then compile without HE_FOG_VOLUME (m_matShaderLib.setSpirvFogVolume(false))
	// and the volumetric fog stays off (supportsVolumetricFog false).
	bool        m_matFogVolume        = true;
	// Runtime Virtual Texture (Thema 333): bindings 40..43 are in m_matSetLayout (VulkanMaterialLayout.h, rvtFit).
	bool        m_matRvt = false;
	// Cold pages (step 9): bindings 44..46 are ALSO in m_matSetLayout only when rvtColdFit fits (a sampler2DArray costs
	// one combined-image-sampler descriptor in Vulkan regardless of how the shader reads it, unlike D3D11/D3D12).
	bool        m_matRvtCold = false;
	struct RvtImage { VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; };
	RvtImage    m_rvtPool[3];                 // RGBA8 arrays, one slice per pool slot; SHADER_READ_ONLY between copies
	uint32_t    m_rvtSlots = 0, m_rvtPagePx = 0;   // m_rvtSlots: the manager's ceiling
	uint32_t    m_rvtAlloc = 0;                    // slices the arrays hold now: they start small and grow with the pages in use
	bool        rvtGrowPool(uint32_t slot);
	VkSampler   m_rvtSampler = VK_NULL_HANDLE; // nearest/clamp: the lookup is texelFetch, the descriptor is combined
	// A GI-reflection hit drawn from the RVT samples the pool bilinearly (gi_refl.comp's giRvtAlbedo, unlike the
	// rasterizer's texelFetch-only heRvtSample): linear/clamp. Created lazily in createGiReflPipelines (not here —
	// the GI-reflection descriptor set always declares these bindings, with or without an active RVT pool, unlike
	// the material set's RVT bindings which only exist when HE_RVT is compiled in). m_rvtDummyTable: a 1x1
	// R32_UINT page table (value irrelevant — rvtB.w gates every read of it) bound at a landscape slot that is not
	// drawn from the RVT this frame (a valid view of the shader's declared dimension/format; Vulkan has no null-
	// descriptor equivalent of D3D12's CreateShaderResourceView(nullptr, ...)).
	VkSampler   m_rvtLinearSampler = VK_NULL_HANDLE;
	RvtImage    m_rvtDummyTable;
	// HE_RVT_PACK (Thema 333 step 10, counterpart of Metal 6k / D3D11/D3D12's step 10): layers 1/2 hold two channels
	// (VK_FORMAT_R8G8_UNORM) instead of four. A page can't get there with vkCmdCopyImage (the format changes), so a
	// tiny fullscreen draw reads the just-drawn page (a transient sampled view of the viewport image) and writes the
	// two kept channels into a transient single-layer view/framebuffer of the destination array's hot slice. Packed
	// draws always wait synchronously (not through the m_rvtPendingCmds pipeline) — the transient view/framebuffer/
	// descriptor set this needs must outlive the GPU work, and reusing them across overlapping frames in flight is
	// not worth the bookkeeping for an admin-rate pass.
	bool                  m_rvtPack = false;
	bool                  m_rvtPackTried = false;
	VkRenderPass          m_rvtPackRP = VK_NULL_HANDLE;
	VkPipelineLayout      m_rvtPackPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_rvtPackPipeline = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_rvtPackSetLayout = VK_NULL_HANDLE;
	VkDescriptorPool      m_rvtPackDescPool = VK_NULL_HANDLE;
	// The previous call's transient destination view/framebuffer (rvtPackPage): destroying them is only safe once the
	// command buffer that used them has finished on the GPU, which is guaranteed by the time rvtPackPage runs AGAIN
	// (every packed page waits synchronously before the next one — see rvtPackPage's definition) or DestroyRvtPool
	// runs (which waits for the device first).
	VkImageView           m_rvtPackLastView = VK_NULL_HANDLE;
	VkFramebuffer         m_rvtPackLastFb   = VK_NULL_HANDLE;
	void rvtPackReleaseTransient();
	bool ensureRvtPackPipeline();
	void rvtPackPage(VkCommandBuffer cmd, VkImage srcImage, int layer, VkImage dstImage, uint32_t hotSlice, uint32_t px);
	struct RvtTable : HE::RvtTableMirror   // src: the manager's own form (ReadbackRvtPageTable's answer)
	{
		RvtImage img;
		bool     uploaded = false;   // the image holds a table (SHADER_READ_ONLY layout); a fresh one is UNDEFINED
	};
	std::unordered_map<HE::UUID, RvtTable> m_rvtTables;   // per consumer material
	HE::RvtSlotPages                       m_rvtSlotPages;
	std::vector<uint32_t>                  m_rvtTableScratch;   // the entries of one upload, as the shader reads them
	std::vector<VkBufferImageCopy>         m_rvtTableCopies;
	// ── Cold pages (Thema 333 step 9, counterpart of Metal 6j / D3D11/D3D12's identical scheme): a page not repainted
	// for HE_RVT_COLD_AFTER real frames is read back from its hot slice, BC7-encoded on a worker thread and kept in a
	// second, slot-indexed image set; its hot slice returns to the free list. Readback is synchronous (rvtOneShot
	// already waits for the device for any RVT admin op here) and rate-limited to one slot per real frame.
	RvtImage    m_rvtCold[3];           // BC7_SRGB (albedo) / BC7_UNORM (normal, surface), slice = slot
	uint32_t    m_rvtColdAlloc = 0;
	std::vector<int32_t>  m_rvtSlotHot;
	std::vector<uint8_t>  m_rvtSlotCold;
	std::vector<uint8_t>  m_rvtSlotBusy;     // a readback or encode of this slot is in flight
	std::vector<uint32_t> m_rvtSlotVer;
	std::vector<uint64_t> m_rvtSlotPainted;
	std::vector<uint32_t> m_rvtHotFree;
	uint64_t    m_rvtRealFrames = 0;
	bool        m_rvtColdOn     = false;
	struct RvtColdWork;                 // the encoder thread and its result queue (defined near VulkanRenderer::CreateRvtPool)
	RvtColdWork* m_rvtWork = nullptr;
	bool        rvtGrowCold(uint32_t slot);
	uint32_t    rvtHotFor(uint32_t slot);
	void        rvtFlushTable(RvtTable& t);   // what the table notes as lacking goes into the next upload batch
	void        UpdateRvtCold();
	bool rvtOneShot(const std::function<void(VkCommandBuffer)>& record);
	bool rvtMakeImage(VkFormat format, uint32_t w, uint32_t h, uint32_t layers, uint32_t mips, VkImageUsageFlags usage,
	                  VkImageCreateFlags flags, RvtImage& out);
	bool rvtMakeView(RvtImage& img, VkFormat format, VkImageViewType type, uint32_t layers, uint32_t mips);
	void rvtDestroyImage(RvtImage& img);
	bool rvtMakeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buf, VkDeviceMemory& mem);
	// A still's set (RenderSceneImage): the live viewport set aside and a fresh one built at the request's size, then given
	// back. Normally per call; a bracket (BeginRvtPages) keeps ONE page-size set across the pages of a tick.
	struct StillSet
	{
		bool active = false;     // the still's set is in place and the live one is in the members below
		bool kept   = false;     // ... and held ACROSS calls by a bracket
		uint32_t w = 0, h = 0;
		VkImage        liveImage = VK_NULL_HANDLE;      VkDeviceMemory liveMemory = VK_NULL_HANDLE;    VkImageView liveView = VK_NULL_HANDLE;
		VkImage        liveDepthImage = VK_NULL_HANDLE; VkDeviceMemory liveDepthMemory = VK_NULL_HANDLE; VkImageView liveDepthView = VK_NULL_HANDLE;
		VkRenderPass   liveRenderPass = VK_NULL_HANDLE; VkFramebuffer liveFramebuffer = VK_NULL_HANDLE; VkSampler liveSampler = VK_NULL_HANDLE;
		uint32_t liveW = 0, liveH = 0, liveReqW = 0, liveReqH = 0, liveSceneW = 0, liveSceneH = 0;
		VkImageLayout liveLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		bool liveResChanged = false;
		bool liveFsr1Tail = false;   // m_fsr1Tail: the live tail was built for FSR 1 (stillLeave rebuilds it)
		EditorCameraOverride liveCam;
		uint32_t liveDraws = 0, liveTris = 0, liveVisible = 0, liveTotal = 0;
		bool liveRaw = false, liveSrgb = false, liveBloom = false, liveSsao = false, liveSsr = false, liveGi = false, liveGiRefl = false;
		HE::AAMethod   liveAa   = HE::AAMethod::Off;
		HE::RenderPath livePath = HE::RenderPath::Forward;
	};
	StillSet m_still;
	uint32_t m_rvtBracketPx = 0;   // BeginRvtPages: the page size whose set is kept across calls (0 = no bracket open)
	// Inside a bracket the page layers are submitted WITHOUT waiting, each on its own frame slot (the per-frame rings, the
	// descriptor pools and the lighting buffers are all indexed by m_currentFrame, which is what lets the real frames overlap):
	// the k-th unwaited layer runs on slot (m_rvtBaseFrame + k) % 2, the device is waited for once the slots are used up or
	// the bracket closes, and the command buffers are freed then. One queue runs the lists in the order they were made, so
	// the shared target set needs nothing.
	uint32_t m_rvtPending = 0, m_rvtBaseFrame = 0;
	std::vector<VkCommandBuffer> m_rvtPendingCmds;
	void rvtDrainPending();
	void stillEnter(uint32_t w, uint32_t h);
	void stillLeave();
	// Displacement pin (Thema 207), GL's scheme: the device feature tessellationShader
	// (enabled in createDevice; HE_TESSELLATION=0 leaves it off). foldDisplacement folds
	// the material's displacement body into the shader hash right after resolveShaders
	// and files it under the folded hash, where GetOrBuildMaterialPipeline picks it up
	// and builds a four-stage PATCH_LIST pipeline. Off, or failed → the unconnected
	// pin's key and pipeline (the fallback).
	bool        m_tessSupported = false;
	std::unordered_map<uint64_t, std::string> m_tessDispByKey;
	void        foldDisplacement(const HE::UUID& materialId, uint64_t& hash);
	static constexpr uint32_t k_matMaxDraws   = 1024;
	static constexpr uint32_t k_matSlotStride = HE::kMatParamBytes; // stride/slot for U + HeParams (HeParams fills it)

	// ── Deferred render path (Thema 150, docs/deferred-renderer-plan.md §10) ──
	// The D3D11/D3D12 structure on Vulkan's render-pass model. A deferred frame
	// (the HDR viewport frame, m_deferredFrame) runs three scene passes:
	//   1. m_postFxSceneRP as always — the sky, drawn first (no depth test);
	//      nothing else lands there, the opaques are routed away (below).
	//   2. m_gbufferRP — the opaque geometry into four colour targets (§3 GB0
	//      R8G8B8A8_SRGB base + metallic, GB1/GB2 RGBA16F, and GB3 R32F with
	//      gl_FragCoord.z: plan §10.5 way B, the depth attachment itself is
	//      never sampled) plus the viewport depth. The colours end in
	//      SHADER_READ_ONLY (the render pass's finalLayout does the transition).
	//   3. m_hdrLoadRP — m_postFxSceneRP with LOAD on colour (the sky) and depth
	//      (the G-buffer's): the fullscreen resolve
	//      (MaterialShaderLibrary::deferredResolve[Clustered](SpirV), the same
	//      heLitP graph materials shade with), then the forward tail — graph
	//      materials without a G-buffer variant, decals, transparency, skinned,
	//      debug lines. Load ops do not take part in render-pass compatibility,
	//      so every HDR pipeline is valid in it unchanged.
	// Built-in materials go through gbuffer.frag (m_gbufPipeline), graph
	// materials through their G-buffer tail (GetOrBuildMaterialPipeline with
	// gbuffer = true). The resolve has its own set layout
	// (HE::vkmat::kResolveBindings) and a persistent set per frame slot, written
	// after the slot's fence like the scene set's binding 8.
	static constexpr uint32_t k_gbTargets = 4;
	VkRenderPass          m_gbufferRP            = VK_NULL_HANDLE;
	VkRenderPass          m_hdrLoadRP            = VK_NULL_HANDLE;
	VkImage               m_gbImage[k_gbTargets] = {};
	VkDeviceMemory        m_gbMem[k_gbTargets]   = {};
	VkImageView           m_gbView[k_gbTargets]  = {};
	VkFramebuffer         m_gbFB                 = VK_NULL_HANDLE; // + m_viewportDepthView
	// Deferred decals (Thema 150 S5): GB0 alone, LOAD, SHADER_READ_ONLY in and
	// out, between m_gbufferRP and m_hdrLoadRP; the decal samples GB3.
	VkRenderPass          m_gbDecalRP            = VK_NULL_HANDLE;
	VkFramebuffer         m_gbDecalFB            = VK_NULL_HANDLE; // m_gbView[0]
	uint32_t              m_gbW = 0, m_gbH = 0;
	bool                  m_gbFailed             = false;          // one log line for a failed allocation
	VkSampler             m_gbSampler            = VK_NULL_HANDLE; // point-clamp: no interpolation across silhouettes
	VkPipeline            m_gbufPipeline          = VK_NULL_HANDLE; // scene.vert + gbuffer.frag
	VkPipeline            m_gbufInstancedPipeline = VK_NULL_HANDLE; // scene_instanced.vert + gbuffer.frag (optional)
	VkDescriptorSetLayout m_resolveSetLayout     = VK_NULL_HANDLE;
	VkPipelineLayout      m_resolvePipeLayout    = VK_NULL_HANDLE;
	VkPipeline            m_resolvePipe          = VK_NULL_HANDLE; // 8-light window
	VkPipeline            m_resolveClusteredPipe = VK_NULL_HANDLE; // optional (cluster SSBOs)
	VkDescriptorPool      m_resolvePool          = VK_NULL_HANDLE;
	VkDescriptorSet       m_resolveSet[2]        = {};             // per frame slot
	// The resolve's OWN HeLighting (specular AA off, directional-only window
	// when clustered) and HeResolve. NOT m_matLightBuf: host-mapped memory is
	// read at execution, so trimming the material block for the resolve would
	// hand the forward replay and the transparent tail the trimmed window.
	MatFrameBuf           m_resolveLightBuf[2];
	MatFrameBuf           m_resolveUboBuf[2];
	// Built once at Initialize (createDeferredPipelines): the editor reads
	// supportsDeferredRendering at startup and applies a saved "Deferred" only
	// when it is already true.
	bool                  m_deferredReady        = false;
	bool                  m_deferredFrame        = false; // this viewport frame renders deferred
	bool createDeferredPipelines();
	void destroyDeferredPipelines();
	bool ensureGBufferTargets(uint32_t w, uint32_t h);
	void destroyGBufferTargets();

	// ── Volumetric fog (docs/volumetric-fog-plan.md, Thema 225 step 5) ───────────────────
	// The Vulkan twin of MetalRenderer::EncodeFogVolume / EncodeFogApplyAndReopen: Inject and
	// Integrate are COMPUTE passes recorded in DrawViewportFrame before the scene render pass
	// opens (FogVolumeShaderSource.h's kernels, GLSL 450 straight to SPIR-V, no pins); Apply is a
	// full-screen pass onto m_hdrView between the opaque scene + sky and the transparent tail
	// (DrawScene splits the HDR render pass there and reopens it as m_hdrLoadRP); translucent
	// graph materials read the integrated volume at set 0 binding 34 (heApplyFogT).
	// The three froxel volumes live in GENERAL for good (storage write and sampled read are both
	// legal there), so no layout churn on the ping-pong history; the passes are ordered by
	// memory barriers. Mode 0 never touches any of it except the 1x1x1 dummy bound at 34.
	struct FogImage3D
	{
		VkImage        img  = VK_NULL_HANDLE;
		VkDeviceMemory mem  = VK_NULL_HANDLE;
		VkImageView    view = VK_NULL_HANDLE;
	};
	bool createFogDummy();       // createMaterialResources: the 1x1x1 volume bound at material binding 34
	bool createFogPipelines();   // Initialize: layouts, pipelines, noise; true == supportsVolumetricFog
	void destroyFogResources();
	bool ensureFogTargets(const glm::ivec3& grid);
	void destroyFogTargets();
	bool createFogImage3D(uint32_t w, uint32_t h, uint32_t d, VkFormat fmt, VkImageUsageFlags usage, FogImage3D& out);
	void destroyFogImage3D(FogImage3D& im);
	void encodeFogVolume(VkCommandBuffer cmd);                            // Inject + Integrate (compute), sets m_fogFrameActive
	// Apply: the caller (DrawScene) has ENDED the HDR render pass; this runs the depth flip, the
	// colour-only Apply pass (m_underwaterFogRP onto m_hdrView) and reopens m_hdrLoadRP on m_hdrFB.
	void encodeFogApplyAndReopen(VkCommandBuffer cmd, uint32_t w, uint32_t h);
	bool                  m_fogPipelinesTried = false;
	bool                  m_fogReady          = false;   // GetCapabilities().supportsVolumetricFog
	bool                  m_fogFrameActive    = false;   // Inject/Integrate ran THIS frame; reset at the top of DrawViewportFrame
	HE::FogVolumeData     m_fogFrame;                    // the data that frame used (grid, D, c)
	glm::mat4             m_fogViewProjMat{ 1.0f };      // Vulkan clip (kVulkanClipFix), unjittered: heApplyFogT's fogViewProj
	VkDescriptorSetLayout m_fogInjectDSL    = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_fogIntegrateDSL = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_fogApplyDSL     = VK_NULL_HANDLE;
	VkPipelineLayout      m_fogInjectPL     = VK_NULL_HANDLE;
	VkPipelineLayout      m_fogIntegratePL  = VK_NULL_HANDLE;
	VkPipelineLayout      m_fogApplyPL      = VK_NULL_HANDLE;
	VkPipeline            m_fogInjectPipe    = VK_NULL_HANDLE;
	VkPipeline            m_fogIntegratePipe = VK_NULL_HANDLE;
	VkPipeline            m_fogApplyPipe     = VK_NULL_HANDLE;
	VkDescriptorPool      m_fogPool          = VK_NULL_HANDLE;
	VkDescriptorSet       m_fogInjectSet[2]    = {};   // per frame slot, rewritten each frame
	VkDescriptorSet       m_fogIntegrateSet[2] = {};
	VkDescriptorSet       m_fogApplySet[2]     = {};
	MatFrameBuf           m_fogVolBuf[2];              // HeFogVol (FogVolumeConstants, 288 B)
	MatFrameBuf           m_fogLightBuf[2];            // the Inject kernel's own HeLighting
	VkSampler             m_fogLinearSampler = VK_NULL_HANDLE; // linear, clamp: history, integrated volume
	VkSampler             m_fogNoiseSampler  = VK_NULL_HANDLE; // linear, repeat: the 64^3 noise
	FogImage3D            m_fogNoise;                  // R16G16_UNORM 64^3, HE::BuildSkyNoise3D(64)
	FogImage3D            m_fogDummy;                  // 1x1x1 RGBA16F, bound at 34 when the volume is off
	FogImage3D            m_fogInjectTex[2];           // RGBA16F, ping-pong (rgb = S, a = sigma_t)
	FogImage3D            m_fogIntegratedTex;          // RGBA16F (L, T) at each slice's far edge
	glm::ivec3            m_fogGridAlloc{ 0 };
	int                   m_fogHist          = 0;      // which inject volume holds last frame's result
	bool                  m_fogHistValid     = false;
	glm::mat4             m_fogPrevViewProj{ 1.0f };   // unjittered Vulkan clip, last frame
	glm::vec3             m_fogPrevCam{ 0.0f };
	float                 m_fogPrevFocal     = 0.0f;
	double                m_fogLastTime      = 0.0;
	glm::vec3             m_fogNoiseOffset{ 0.0f };
	float                 m_fogNoiseTime     = 0.0f;
	uint32_t              m_fogFrameIndex    = 0;

	// Per-draw material data of the built-in scene shader (32 bytes: baseColor(rgb)+metallic(a)
	// + roughness + opacity + hasTexture + noShadow), scene set binding 2. That binding is a
	// UNIFORM_BUFFER_DYNAMIC into a per-frame host-mapped ring: every built-in draw writes its
	// block into the next slot while the frame is recorded and binds set 0 with that slot's
	// dynamic offset. The GPU reads the ring only after submit, so nothing transfers inside a
	// render pass (Thema 144 — this used to be vkCmdUpdateBuffer + a barrier per draw, both
	// invalid in a render pass). Consequence: EVERY bind of m_frameUBO[].set passes one
	// dynamic offset (m_sceneMatOffset). Cursor reset with the instance arena (Render() and
	// DrawViewportFrame); a slot is never reused within a frame.
	struct SceneMatData { float r, g, b, met; float rough, opacity, hasTex, noShadow; }; // scene.frag MatUBO
	static_assert(sizeof(SceneMatData) == 32, "scene.frag's MatUBO is two vec4");
	MatFrameBuf  m_sceneMatBuf[2];
	VkDeviceSize m_sceneMatStride  = 256;   // 32 B rounded up to minUniformBufferOffsetAlignment
	uint32_t     m_sceneMatCursor  = 0;     // next free slot in m_sceneMatBuf[m_currentFrame]
	uint32_t     m_sceneMatOffset  = 0;     // dynamic offset of the slot set 0 is bound with
	bool         m_sceneMatWarned  = false; // one-time notice when the ring runs full
	uint8_t      m_sceneMatLast[32] = {};   // CPU copy of the block at m_sceneMatOffset
	static constexpr uint32_t k_sceneMatSlots = 16384; // built-in draws per frame
	// Writes one draw's block into the ring and returns its dynamic offset. A block equal to
	// the previous draw's reuses that slot (runs of one material take one slot). A full ring
	// returns the last slot's offset unchanged (that draw shows its predecessor's material)
	// and warns once — slots already recorded are never overwritten.
	uint32_t pushSceneMaterial(const void* data, size_t bytes);

	// ── Per-mesh base-color texture (descriptor set = 2) ─────────────────────
	// Each textured mesh owns a device-local RGBA8 image + view + a single combined-
	// image-sampler descriptor set, bound per draw. Untextured meshes share
	// m_whiteAlbedoSet (a 1x1 white default; MatUBO.roughPad.z = 0 selects flat colour).
	// m_emptySetLayout fills the scene pipeline's set-1 slot (skinned uses set 1 for bones),
	// so the shared scene.frag can reference uAlbedo at set 2 in both pipelines.
	static constexpr uint32_t k_maxMeshTextures = 1024; // per-mesh albedo descriptor-set cap
	VkDescriptorSetLayout m_albedoSetLayout = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_emptySetLayout  = VK_NULL_HANDLE;
	VkSampler             m_albedoSampler   = VK_NULL_HANDLE; // linear + repeat
	// The same sampler with a texture-quality mip floor (IRenderer::TextureMinLodForQuality):
	// the mesh / skinned / decal base colour and the graph-material texture slots use it.
	// m_albedoSampler stays unclamped for everything else that falls back to it (GI, sky,
	// AO, post), which must not soften. Rebuilt by applyTextureQuality().
	VkSampler             m_worldSampler    = VK_NULL_HANDLE;
	float                 m_textureMinLod   = 0.0f;
	VkSampler worldSampler() const { return m_worldSampler ? m_worldSampler : m_albedoSampler; }
	void applyTextureQuality();
	VkDescriptorPool      m_albedoPool      = VK_NULL_HANDLE; // per-mesh albedo sets
	VkImage         m_whiteAlbedoImage = VK_NULL_HANDLE;
	VkDeviceMemory  m_whiteAlbedoMem   = VK_NULL_HANDLE;
	VkImageView     m_whiteAlbedoView  = VK_NULL_HANDLE;
	VkDescriptorSet m_whiteAlbedoSet   = VK_NULL_HANDLE;
	// 1-layer 2D-ARRAY view over the same white image — the material preamble's
	// heCsm sampler is arrayed (sampler2DArray), so its default descriptor must
	// be an array view (a plain 2D view fails validation against that SPIR-V).
	VkImageView     m_whiteArrayView   = VK_NULL_HANDLE;
	// 1x1 six-layer white CUBE for the preamble's heSkyEnv (samplerCube, set 0
	// binding 15) while the real sky cube below does not exist yet (heLight.fog.z
	// is 0 then, so it is never sampled) — the layout must declare every binding
	// the SPIR-V uses statically, and the view type must match.
	VkImage         m_whiteCubeImage   = VK_NULL_HANDLE;
	VkDeviceMemory  m_whiteCubeMem     = VK_NULL_HANDLE;
	VkImageView     m_whiteCubeView    = VK_NULL_HANDLE;
	// Image-based-ambient sky cube for graph materials (heSkyEnv, binding 15):
	// the SAME HE::BuildSkyEnvFaceRow bake GL and Metal sample, re-baked on the
	// CPU when the sun moves and copied in from a per-frame staging buffer at
	// the top of the frame (updateSkyEnvCube). RGBA16F, not GL's RGBA32F:
	// linear filtering of R32G32B32A32_SFLOAT is optional in Vulkan, of
	// R16G16B16A16_SFLOAT mandatory. m_skyEnvValid gates heLight.fog.z.
	static constexpr int k_skyEnvFace = 128; // GL/Metal face size
	VkImage         m_skyEnvImage      = VK_NULL_HANDLE;
	VkDeviceMemory  m_skyEnvMem        = VK_NULL_HANDLE;
	VkImageView     m_skyEnvView       = VK_NULL_HANDLE;
	MatFrameBuf     m_skyEnvStaging[2];        // k_maxFramesInFlight, host-visible
	bool            m_skyEnvValid      = false; // the image holds a bake (fog.z may be raised)
	glm::vec3       m_skyEnvSunDir     = glm::vec3(0.0f);
	void createSkyEnvCube();
	void destroySkyEnvCube();
	void updateSkyEnvCube(VkCommandBuffer cmd);

	// ── MaterialComponent override + hot-reload (A2) ─────────────────────────
	// Override-material textures cached by material UUID (parallel to the baked per-mesh
	// texture): a draw's dc.materialAssetId, when its material asset is loaded, fully replaces
	// the mesh's baked texture — even to flat when the override has no texture (set == null →
	// m_whiteAlbedoSet), mirroring GL. Editor edits push UUIDs to the pending lists, drained by
	// processPendingInvalidations() at Render() top under a vkDeviceWaitIdle (invalidation is
	// editor-only; the idle keeps the free trivially safe). m_albedoPool has the FREE bit so
	// invalidated sets are recycled — no leak. slot placeholder in MaterialTexVk unused on Vk.
	struct MaterialTexVk {
		VkImage         image = VK_NULL_HANDLE;
		VkDeviceMemory  mem   = VK_NULL_HANDLE;
		VkImageView     view  = VK_NULL_HANDLE;
		VkDescriptorSet set   = VK_NULL_HANDLE; // null → override material has no texture (draw flat)
	};
	std::unordered_map<HE::UUID, MaterialTexVk> m_materialTexCache;
	// Decal base textures, keyed by TEXTURE uuid (DecalComponent::textureId).
	// Same payload, but resolved through resolveTextureRef instead of a material,
	// and `.set` stays null — the decal pass writes its own per-draw descriptor.
	std::unordered_map<HE::UUID, MaterialTexVk> m_decalTexCache;
	// Node-graph project textures (MaterialAsset::graphTextureIds/Paths → heTexP0..3,
	// the Texture Sample nodes), keyed exactly like GL's ResolveGraphTexture: "hi:lo"
	// for a packed UUID, the path for a loose editor asset. Same payload as the decal
	// cache (`.set` stays null — the material draw writes its own per-draw descriptor);
	// a miss is cached (view null → white default, no per-frame retry). InvalidateTexture
	// drops the UUID key; a path-keyed loose asset is not hot-reloaded (same as GL).
	std::unordered_map<std::string, MaterialTexVk> m_graphTexCache;
	uint64_t m_graphTexMissEpoch = 0; // contentEpoch its null-view misses were taken at (HE::forgetGraphTextureMisses)
	std::vector<HE::UUID> m_pendingMatInval;
	std::vector<HE::UUID> m_pendingMeshInval;
	std::vector<HE::UUID> m_pendingTexInval;
	// WarmupMaterials queue, drained by drainMaterialWarmup() at DrawScene top with the
	// frame's `hdr` — the pass a pipeline is built against must be the one it draws in.
	std::vector<HE::UUID> m_pendingMatWarmup;
	std::vector<HE::UUID> m_pendingMeshWarmup;   // WarmupMeshes: uploaded by the next drainMaterialWarmup
	void drainMaterialWarmup(bool hdr);
	// One-time notice when a frame asks for more graph-material draws than the U/HeParams
	// rings hold (k_matMaxDraws): a DrawCall arriving at a full ring falls through to the
	// built-in path, the tail of an instanced one is skipped — neither is silent any more.
	bool m_matRingWarned = false;
	static std::string graphTexKey(const HE::UUID& id, const std::string& path)
	{
		return id != HE::UUID{} ? (std::to_string(id.hi) + ":" + std::to_string(id.lo)) : path;
	}
	// A graph material's project texture for one heTexP slot (null → bind the white
	// default). resolveTextureRef LOADS a loose asset synchronously, which can move every
	// ContentManager pointer the caller holds — callers snapshot the slot list first and
	// re-fetch the material afterwards.
	// `array` = a sampler2DArray slot (HE::matGlslTextureArrayMask): a 2D_ARRAY view,
	// cached under its own "#arr" key; null → bind m_whiteArrayView.
	VkImageView resolveGraphTexture(const HE::UUID& id, const std::string& path, bool array = false);
	// Resolve an override material's texture (dc.materialAssetId), cached by UUID. Returns true
	// iff the material asset is loaded (out->set may be null = no texture → flat); false while
	// still loading (retry next frame, baked texture stays). Mirrors GL's ResolveMaterialTexture.
	bool resolveMaterialOverride(const HE::UUID& materialId, const MaterialTexVk*& out);
	void processPendingInvalidations();
	void destroyMaterialTex(MaterialTexVk& mt);

	// ── Asset upload path (REN-802/803) ─────────────────────────────────────
	// Uploads record into ONE open upload command buffer and return at once; the
	// copies are read from a persistent mapped staging ring (HE::vkup::StagingRing).
	// submitGraphics() submits that buffer, with a fence of its own, in front of
	// every graphics-queue submit, so whatever the next submit draws with is
	// already copied (same queue: submission order + the batch's closing barrier).
	// The batch's staging bytes come back once its fence has signalled. Before,
	// every mesh and texture upload made its own staging buffer, submitted it and
	// sat in vkQueueWaitIdle — N full GPU stalls in the frame that first draws a
	// scene of N assets.
	//
	// Static mesh buffers are DEVICE_LOCAL and bound at an offset into 64 MB blocks
	// (HE::vkup::RangeAllocator per block) instead of one host-visible
	// vkAllocateMemory per buffer. Images keep a dedicated allocation each.
	//
	// HE_VK_UPLOAD_SYNC=1 brings back the old wait after every upload (same
	// binary, for A/B and as a way out); HE_VK_UPLOAD_STATS=1 logs every batch.
	// The totals are logged at shutdown either way.
	struct PoolAlloc
	{
		VkDeviceMemory mem    = VK_NULL_HANDLE; // the block's memory (or a dedicated one)
		VkDeviceSize   offset = 0;
		VkDeviceSize   size   = 0;
		int32_t        block  = -1;             // index into m_memBlocks, -1 = dedicated
	};
	struct MemBlock
	{
		VkDeviceMemory             mem  = VK_NULL_HANDLE; // null = slot free for reuse
		uint32_t                   type = 0;
		HE::vkup::RangeAllocator   ranges;
	};
	struct UploadBatch
	{
		VkCommandBuffer cb     = VK_NULL_HANDLE;
		VkFence         fence  = VK_NULL_HANDLE;
		uint64_t        ticket = 0;           // the staging ring's retire ticket
		uint32_t        uploads = 0;
		VkDeviceSize    bytes   = 0;
		// Uploads the ring had no room for stage through a buffer of their own,
		// freed with the batch.
		std::vector<std::pair<VkBuffer, VkDeviceMemory>> ownStaging;
	};
	struct UploadStats
	{
		uint64_t meshes = 0, textures = 0, bytes = 0, batches = 0, ownStaging = 0;
		uint64_t syncWaits = 0;
		double   cpuMs = 0.0, waitMs = 0.0;
	};
	static constexpr VkDeviceSize k_stagingRingBytes = 32ull << 20;
	static constexpr VkDeviceSize k_memBlockBytes    = 64ull << 20;
	bool            allocPooled(const VkMemoryRequirements& req, VkMemoryPropertyFlags props, PoolAlloc& out);
	void            freePooled(PoolAlloc& a);
	// A DEVICE_LOCAL buffer from the pool, filled through the upload batch.
	bool            createDeviceLocalBuffer(VkDeviceSize size, VkBufferUsageFlags usage, const void* data,
	                                        VkBuffer& buf, PoolAlloc& alloc);
	void            destroyPooledBuffer(VkBuffer& buf, PoolAlloc& alloc);
	bool            ensureUploadContext();
	VkCommandBuffer uploadCmd();               // the open upload command buffer (opens one)
	// Copies `size` bytes into staging memory the open batch owns; src/srcOffset
	// is what a vkCmdCopyBuffer(ToImage) of that batch reads.
	bool            stageUpload(const void* data, VkDeviceSize size, VkBuffer& src, VkDeviceSize& srcOffset);
	void            flushUploads();            // submit the open batch (no wait)
	void            retireUploads();           // recycle batches whose fence signalled
	void            noteUpload(bool mesh, VkDeviceSize bytes, uint64_t startNs);
	void            destroyUploadResources();
	// Every vkQueueSubmit / vkDeviceWaitIdle of this file goes through these two,
	// so no submit can run ahead of an upload it depends on, and nothing freed
	// after a wait-idle is still referenced by an unsubmitted copy.
	VkResult        submitGraphics(const VkSubmitInfo& si, VkFence fence);
	void            deviceWaitIdle();
	// ── Pipeline cache (REN-808) ────────────────────────────────────────────
	// One VkPipelineCache for every vkCreate*Pipelines of this file (and ImGui's,
	// GetPipelineCache()), read from <pref path>/vkpipelinecache/<vendor>_<device>.bin
	// after createDevice() and written back at shutdown when it changed
	// (VulkanPipelineCacheFile.h: header + driver blob, checked against the device).
	// Before, the driver compiled every built-in pipeline at every start and every
	// graph-material pipeline at its first draw, unless it kept a disk cache of its
	// own. HE_VK_PIPELINE_CACHE=0 creates no cache (the old path, same binary, for
	// A/B); HE_VK_PIPELINE_CACHE_DIR=<dir> moves the file. Every create goes through
	// the two wrappers below, which time it: "[startup] Vulkan Initialize" and the
	// shutdown line carry the totals.
	VkResult        createGraphicsPipelines(uint32_t n, const VkGraphicsPipelineCreateInfo* ci,
	                                        const VkAllocationCallbacks* alloc, VkPipeline* out);
	VkResult        createComputePipelines(uint32_t n, const VkComputePipelineCreateInfo* ci,
	                                       const VkAllocationCallbacks* alloc, VkPipeline* out);
	void            createPipelineCache();
	void            savePipelineCache();          // and destroy it
	VkPipelineCache m_pipelineCache        = VK_NULL_HANDLE;
	std::string     m_pipelineCachePath;
	const char*     m_pipelineCacheState   = "off"; // what createPipelineCache found
	size_t          m_pipelineCacheInBytes = 0;
	uint64_t        m_pipelineCacheInHash  = 0;
	uint32_t        m_pipelinesCreated     = 0;
	double          m_pipelineMs           = 0.0;   // CPU time in vkCreate*Pipelines

	std::vector<MemBlock>   m_memBlocks;
	VkCommandPool           m_uploadPool     = VK_NULL_HANDLE;
	VkBuffer                m_stageBuf       = VK_NULL_HANDLE;
	VkDeviceMemory          m_stageMem       = VK_NULL_HANDLE;
	uint8_t*                m_stageMapped    = nullptr;
	HE::vkup::StagingRing   m_stageRing;
	UploadBatch             m_upOpen;
	bool                    m_upRecording    = false;
	std::deque<UploadBatch> m_upInFlight;
	std::vector<UploadBatch> m_upSpare;        // signalled batches: cb + fence for reuse
	uint64_t                m_upTicket       = 0;
	bool                    m_upContextTried = false;
	bool                    m_upSync         = false; // HE_VK_UPLOAD_SYNC
	bool                    m_upLogBatches   = false; // HE_VK_UPLOAD_STATS
	UploadStats             m_upStats;

	struct GpuMesh
	{
		// A static mesh lives in the geometry pool (gpu-driven step 5): `geo` is its range in m_geoV / m_geoI, and
		// vbuf/ibuf stay null. Only the motion trails bring buffers of their own (borrowed, null valloc). Draw through
		// bindMesh(), which picks the right pair.
		HE::GeometryPool::Range geo;
		VkBuffer       vbuf       = VK_NULL_HANDLE;
		PoolAlloc      valloc;                     // null mem → borrowed handles (ribbons)
		VkBuffer       ibuf       = VK_NULL_HANDLE;
		PoolAlloc      ialloc;
		uint32_t       indexCount = 0;
		HE::AABB       localBounds;
		// Base-color texture (null → untextured, draws with m_whiteAlbedoSet + flat colour).
		VkImage         albedoImage = VK_NULL_HANDLE;
		VkDeviceMemory  albedoMem   = VK_NULL_HANDLE;
		VkImageView     albedoView  = VK_NULL_HANDLE;
		VkDescriptorSet albedoSet   = VK_NULL_HANDLE; // set=2, owned by m_albedoPool
	};
	GpuMesh                               m_cube;
	bool drawable(const GpuMesh& m) const { return m.indexCount && (m.geo.valid() || (m.vbuf && m.ibuf)); }
	void bindMesh(VkCommandBuffer cmd, const GpuMesh& m) const
	{
		const bool pooled = m.geo.valid();
		const VkBuffer     vb = pooled ? m_geoV.buf : m.vbuf;
		const VkDeviceSize vo = m.geo.vbOffset;
		vkCmdBindVertexBuffers(cmd, 0, 1, &vb, &vo);
		vkCmdBindIndexBuffer(cmd, pooled ? m_geoI.buf : m.ibuf, m.geo.ibOffset, VK_INDEX_TYPE_UINT32);
	}
	std::unordered_map<HE::UUID, GpuMesh> m_meshCache;
	// A mesh the terrain/sculpt tools replaced: its buffers are freed once no frame in
	// flight can still read them, instead of a vkDeviceWaitIdle per invalidation drain
	// (the D3D12 retire-list pattern). `frames` counts down once per Render().
	struct RetiredMesh { GpuMesh mesh; int frames; };
	std::vector<RetiredMesh> m_retiredMeshes;
	void destroyGpuMesh(GpuMesh& m);
	bool createMeshBuffers(GpuMesh& mesh, const std::vector<float>& interleaved,
	                       const std::vector<uint32_t>& indices);
	// Upload tightly-packed RGBA8 pixels to a device-local sampled image + view: the
	// transition → copy → transition is recorded into the upload batch, no wait.
	bool uploadRGBA8Image(const uint8_t* rgba, uint32_t w, uint32_t h,
	                      VkImage& image, VkDeviceMemory& mem, VkImageView& view);
	// Upload a cooked TextureAsset — RGBA8 or a block format (BC7/BC3) — with its full
	// pre-baked mip chain to a device-local sampled image + view. Returns false when the
	// format isn't RGBA8/BC and this device can't sample it (caller then draws untextured).
	// Block formats need no runtime mip generation; the cook baked every level.
	// asArray (Thema 158): a VK_IMAGE_VIEW_TYPE_2D_ARRAY view for a sampler2DArray
	// slot — every slice of a texture-array asset (RGBA8 only), or a plain 2D asset
	// as one slice.
	// honourSrgb = false uploads an sRGB-flagged texture UNORM anyway (bytes sampled
	// as they are) — the UI pass wants that, see resolveUIImageSet.
	bool uploadTextureImage(const TextureAsset* tex,
	                        VkImage& image, VkDeviceMemory& mem, VkImageView& view,
	                        bool asArray = false, bool honourSrgb = true);
	// Resolve a mesh/skeletal asset's baked base-color texture (material → textureIds[0]) and
	// upload it to a device-local image + a set=2 descriptor set (shared by static + skinned).
	// Fills the out-params and returns true on success; leaves them null and returns false on
	// any miss, so the caller draws untextured. Mirrors D3D11/D3D12.
	bool resolveAndUploadAlbedo(const HE::UUID& materialId, const std::string& materialPath,
	                            VkImage& image, VkDeviceMemory& mem, VkImageView& view,
	                            VkDescriptorSet& set);
	const GpuMesh* resolveMesh(const HE::UUID& assetId);
	void createCube();

	RenderExtractor m_extractor;
	RenderWorld     m_renderWorld;
	FrustumCuller   m_culler;
	RenderSorter    m_sorter;
	RenderGraph     m_renderGraph;
	CommandBuffer   m_cmds;
	std::vector<uint8_t>  m_visible;
	std::vector<uint32_t> m_sortedIndices;

	// ── Viewport offscreen render target ────────────────────────────────────
	// Color image sampled by ImGui; depth image for the viewport render pass.
	void createViewportResources(uint32_t w, uint32_t h);
	void destroyViewportResources();
	// Scene binding 3 (AO) back to the 1×1 white fallback, for when the
	// viewport set — and with it the SSAO blur target — is gone.
	void pointSceneAoAtWhite();
	// SetSwapchainPostProcessing: the game asks for the post chain on the
	// swapchain path. m_gameViewport = the viewport set is the game's
	// (swapchain sized), not an editor request — dropped when the game stops
	// asking, or the leftover set would send Render() down the editor branch.
	bool           m_swapchainPostFx = false;
	bool           m_gameViewport    = false;
	VkImage        m_viewportImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_viewportMemory  = VK_NULL_HANDLE;
	VkImageView    m_viewportView    = VK_NULL_HANDLE;
	// Old viewport color image/view/memory retired on resize: ImGui's descriptor is one
	// frame behind (editor updates it next frame), so the old image must outlive the
	// current frame's ImGui draw — else it samples a destroyed image (null view → TDR).
	struct RetiredViewport { VkImage img; VkImageView view; VkDeviceMemory mem; int frames; };
	std::vector<RetiredViewport> m_retiredViewports;
	VkImage        m_viewportDepthImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_viewportDepthMemory = VK_NULL_HANDLE;
	VkImageView    m_viewportDepthView   = VK_NULL_HANDLE;
	VkRenderPass   m_viewportRenderPass  = VK_NULL_HANDLE;
	VkFramebuffer  m_viewportFramebuffer = VK_NULL_HANDLE;
	VkSampler      m_viewportSampler     = VK_NULL_HANDLE;
	uint32_t       m_viewportW        = 0;
	uint32_t       m_viewportH        = 0;
	uint32_t       m_viewportReqW     = 0;
	uint32_t       m_viewportReqH     = 0;
	bool           m_viewportResChanged = false;
	VkImageLayout  m_viewportLayout   = VK_IMAGE_LAYOUT_UNDEFINED;

	// ── PostFX pipeline ─────────────────────────────────────────────────────
	void createPostFXResources(uint32_t w, uint32_t h);
	void destroyPostFXResources();
	void createPostFXPipelines();
	void destroyPostFXPipelines();
	void runPostFXBarrier(VkCommandBuffer cmd, VkImage img,
	                      VkImageLayout from, VkImageLayout to,
	                      VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage);

	VkRenderPass m_postFxSceneRP  = VK_NULL_HANDLE;
	VkRenderPass m_postFxBlitF16  = VK_NULL_HANDLE;
	VkRenderPass m_postFxBlitF8   = VK_NULL_HANDLE;
	VkRenderPass m_postFxFinalRP  = VK_NULL_HANDLE;

	VkImage        m_hdrImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_hdrMemory  = VK_NULL_HANDLE;
	VkImageView    m_hdrView    = VK_NULL_HANDLE;
	VkFramebuffer  m_hdrFB      = VK_NULL_HANDLE;
	VkImageLayout  m_hdrLayout  = VK_IMAGE_LAYOUT_UNDEFINED;

	VkImage        m_bloomImage[2]  = {};
	VkDeviceMemory m_bloomMemory[2] = {};
	VkImageView    m_bloomView[2]   = {};
	VkFramebuffer  m_bloomFB[2]     = {};
	VkImageLayout  m_bloomLayout[2] = { VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_UNDEFINED };

	VkImage        m_ldrImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_ldrMemory  = VK_NULL_HANDLE;
	VkImageView    m_ldrView    = VK_NULL_HANDLE;
	VkFramebuffer  m_ldrFB      = VK_NULL_HANDLE;
	VkImageLayout  m_ldrLayout  = VK_IMAGE_LAYOUT_UNDEFINED;

	VkImage        m_dummyImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_dummyMemory  = VK_NULL_HANDLE;
	VkImageView    m_dummyView    = VK_NULL_HANDLE;

	VkFramebuffer  m_fxaaFB    = VK_NULL_HANDLE;

	VkDescriptorSetLayout m_postFxDSLayout   = VK_NULL_HANDLE;
	VkDescriptorPool      m_postFxDSPool     = VK_NULL_HANDLE;
	VkDescriptorSet       m_postFxDS[5]      = {};

	VkSampler             m_postFxSampler    = VK_NULL_HANDLE;
	VkPipelineLayout      m_postFxPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_bloomBrightPipe  = VK_NULL_HANDLE;
	VkPipeline            m_bloomBlurPipe    = VK_NULL_HANDLE;
	VkPipeline            m_tonemapPipe      = VK_NULL_HANDLE;
	VkPipeline            m_fxaaPipe         = VK_NULL_HANDLE;
	VkPipeline            m_smaaPipe         = VK_NULL_HANDLE; // AA = SMAA
	VkPipeline            m_aaBlitPipe       = VK_NULL_HANDLE; // AA = Off passthrough
	// The game's present: the same passthrough against m_renderPass (swapchain
	// format, depth test off), sampling m_viewportImage through m_presentDS.
	VkPipeline            m_presentPipe      = VK_NULL_HANDLE;
	VkDescriptorSet       m_presentDS        = VK_NULL_HANDLE;

	// ── Underwater fog (Thema 185 Schritt 2) ────────────────────────────────
	// Alpha-blended straight onto m_hdrView, no ping-pong target (see
	// HlslSources.h's kUnderwaterFogHLSL comment — same math, GLSL twin in
	// postfx_underwaterfog.frag). Its own render pass/framebuffer because it
	// needs loadOp=LOAD on the color attachment (every other postFx pass fully
	// overwrites its target); its own descriptor set layout + pipeline layout
	// because it reads ONE texture (the depth, sampled directly — no ping-pong
	// copy, just a layout flip around the draw) instead of postFxDSLayout's two.
	VkRenderPass          m_underwaterFogRP        = VK_NULL_HANDLE;
	VkFramebuffer         m_underwaterFogFB        = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_underwaterFogDSLayout  = VK_NULL_HANDLE;
	VkPipelineLayout      m_underwaterFogPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_underwaterFogPipe      = VK_NULL_HANDLE;
	VkDescriptorSet       m_underwaterFogDS        = VK_NULL_HANDLE;
	bool                  m_underwaterFogReady     = false;

	// ── Camera motion blur (IRenderer::MotionBlurSettings; motionblur_velocity/_blur.frag) ──
	// Velocity (RG16F, px) from the depth (the fog's set layout, its own set) and the two cameras, the smear into m_mbImage
	// (the postFx set layout: hdr, velocity), copied back over m_hdrImage so the bloom and the tonemap read the blurred image.
	// m_mbPrevViewProj moves with every REAL frame (Render()), on or off; a still or an RVT page neither runs it nor moves it.
	VkRenderPass          m_mbVelRP = VK_NULL_HANDLE, m_mbRP = VK_NULL_HANDLE;
	VkPipelineLayout      m_mbVelPipeLayout = VK_NULL_HANDLE, m_mbPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_mbVelPipe = VK_NULL_HANDLE, m_mbPipe = VK_NULL_HANDLE;
	VkDescriptorSet       m_mbVelDS = VK_NULL_HANDLE, m_mbDS = VK_NULL_HANDLE;   // from m_postFxDSPool
	VkImage               m_mbVelImage = VK_NULL_HANDLE, m_mbImage = VK_NULL_HANDLE;
	VkDeviceMemory        m_mbVelMemory = VK_NULL_HANDLE, m_mbMemory = VK_NULL_HANDLE;
	VkImageView           m_mbVelView = VK_NULL_HANDLE, m_mbView = VK_NULL_HANDLE;
	VkFramebuffer         m_mbVelFB = VK_NULL_HANDLE, m_mbFB = VK_NULL_HANDLE;
	bool                  m_mbReady = false, m_mbEnabled = false, m_mbHasPrev = false, m_mbRealFrame = false;
	float                 m_mbIntensity = 0.5f, m_mbMaxBlur = 24.0f;
	glm::mat4             m_mbPrevViewProj{ 1.0f };   // the previous real frame's CameraRasterViewProj (motion blur, DLSS)

	// ── Underwater caustics (Thema 185 Schritt 3) ───────────────────────────
	// The refracted-light net (postfx_underwatercaustics.frag, GLSL twin of
	// kUnderwaterCausticsHLSL). A second fullscreen draw INSIDE the fog's render
	// pass, right before the fog draw: same attachment, same blend state (the
	// shader outputs alpha 0, so ONE / ONE_MINUS_SRC_ALPHA adds its light), same
	// depth set and layout flip — so it reuses m_underwaterFogRP/FB/DS and exists
	// only where those do. Its own pipeline layout because the push-constant
	// range differs: 128 bytes (the minimum every device guarantees) vs the
	// fog's 112, and the two ranges cannot be shared.
	VkPipelineLayout      m_underwaterCausticsPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_underwaterCausticsPipe       = VK_NULL_HANDLE;
	bool                  m_underwaterCausticsReady      = false;

	// Anti-aliasing method in force, already resolved against this backend's
	// capabilities (docs/anti-aliasing-plan.md). The final post pass writes
	// m_viewportImage, so it always runs — only the pipeline changes.
	HE::AAMethod m_aaMethod   = HE::AAMethod::FXAA;
	// Post-resolve sharpen of the temporal mode (AntiAliasingSettings::sharpness).
	float  m_aaSharpness     = 0.35f;

	// ── Temporal AA (docs/anti-aliasing-plan.md A2/A3) ──────────────────────
	// GL's RenderVelocity/RenderTaa (and the D3D11/D3D12 ports), rebuilt for
	// Vulkan's render passes: the scene pass now STOREs its depth, a velocity
	// pass loads it (LESS_OR_EQUAL, no write) and writes RG16F motion, a resolve
	// on the tonemapped LDR image writes a ping-pong RGBA8 history, and the
	// sharpen takes the AA-resolve slot. Targets only while TAA is the mode in
	// force (syncTaaTargets at the top of Render, and with every postFx rebuild).
	void createTaaPipelines(VkShaderModule fullscreenVS);
	void destroyTaaPipelines();
	void createTaaTargets(uint32_t w, uint32_t h);
	void destroyTaaTargets();
	void syncTaaTargets();
	void encodeTaaVelocity(VkCommandBuffer cmd);
	// The rasterisation matrix: `clipViewProj` (already Vulkan clip) with this
	// frame's jitter, or unchanged when the frame is not a TAA frame.
	glm::mat4 taaJittered(const glm::mat4& clipViewProj) const;
	// The camera's raster matrices: reversed-Z (near 1, far 0) in Vulkan clip space
	// (HE::vulkanReversedZProjection). Every camera pass draws with these and tests
	// GREATER; the shadow maps keep kVulkanClipFix's standard 0..1 and LESS.
	glm::mat4 CameraRasterProj() const;
	glm::mat4 CameraRasterViewProj() const;
	bool taaReady() const
	{
		return m_postFxReady && m_taaVelocityRP && m_taaVelocityPipe && m_taaResolvePipe
		    && m_taaSharpenPipe && m_taaDSPool;
	}
	bool taaWanted() const
	{
		return (m_aaMethod == HE::AAMethod::TAA || m_aaMethod == HE::AAMethod::FSR || m_aaMethod == HE::AAMethod::DLSS
		        || m_aaMethod == HE::AAMethod::XeSS) && taaReady();
	}

	// ── AMD FSR (AAMethod::FSR; VulkanFsr.h), the D3D12 backend's design ────
	// Dispatched on the HDR image right after the underwater fog, before motion blur, bloom and the tonemap. Native AA
	// (scene size = viewport size): its output is copied back over m_hdrImage, real frames only (m_mbRealFrame).
	// Upscaling (renderScale < 1): the scene targets — depth, HDR, TAA's and velocity, SSAO, decal depth, every
	// DrawScene pass — are m_sceneW x m_sceneH, m_fsrOutImage is the viewport size and the tail (motion blur, bloom,
	// tonemap; m_postFxDS[0]/[3], m_mbDS) reads it instead of m_hdrImage, so FSR runs in every such frame.
	HE::VulkanFsr  m_fsr;
	// AMD Anti-Lag 2 through VK_AMD_anti_lag (createDevice enables it where the device has it); SetLowLatencyMode >= 1.
	HE::AntiLag2   m_antiLag;
	VkImage        m_fsrOutImage  = VK_NULL_HANDLE;   // RGBA16F, STORAGE | SAMPLED | TRANSFER, viewport size
	VkDeviceMemory m_fsrOutMemory = VK_NULL_HANDLE;
	VkImageView    m_fsrOutView   = VK_NULL_HANDLE;
	VkImageLayout  m_fsrOutLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	glm::vec2      m_fsrJitter{ 0.0f };     // this frame's, as FSR gave it (m_taaJitter holds the engine's sign)
	bool           m_fsrReset = true;       // the next dispatch discards the history
	uint64_t       m_fsrLastNs = 0;
	float          m_renderScale = 1.0f;    // AntiAliasingSettings::renderScale, as asked
	uint32_t       m_sceneW = 0, m_sceneH = 0;   // the scene targets' size (createViewportResources)
	bool fsrFrame() const { return m_aaMethod == HE::AAMethod::FSR && m_fsr.available(); }
	// NVIDIA DLSS through Streamline (StreamlineDlss.h): FSR's place in the chain, its targets, jitter and mip bias.
	// Streamline sees every present: the plain swapchain calls go through its proxies (bindStreamlineSwapchainHooks).
	bool dlssFrame() const { return m_aaMethod == HE::AAMethod::DLSS && HE::StreamlineDlss::instance().available(); }
	// Intel XeSS (XessSr.h): the same slot and inputs; createInstance / createDevice gave it what it asks of Vulkan.
	bool xessFrame() const { return m_aaMethod == HE::AAMethod::XeSS && HE::XessSr::instance().available(); }
	bool m_xessInstanceOk = false;   // the instance carries XeSS's extensions (createInstance)
	bool upscalerFrame() const { return fsrFrame() || dlssFrame() || xessFrame(); }
	uint32_t             m_dlssFrameIndex = 0;
	PFN_vkDeviceWaitIdle m_slDeviceWaitIdle = nullptr;   // Streamline's proxy (sl_hooks.h), nullptr without it
	void bindStreamlineSwapchainHooks();
	// The scene size a viewport axis of v wants now: smaller through a temporal upscaler or FSR 1, on the post chain,
	// outside a still.
	uint32_t sceneSizeFor(uint32_t v) const
	{
		const bool up = (upscalerFrame() || fsr1Ready()) && m_postFxReady && !m_still.active && m_renderScale < 1.0f;
		return up ? IRenderer::UpscaleRenderSize(v, m_renderScale) : v;
	}
	bool sceneScaled() const { return m_sceneW != m_viewportW || m_sceneH != m_viewportH; }
	// AMD's mip bias on texture reads while FSR renders this pass at the scene size (the scene shader's albedo,
	// Frame.giParams.w; graph materials' HE_TEX_BIAS, Lighting.giParams.w); 0 otherwise. HE_FSR_MIPBIAS=0: the control.
	// FSR 1 frames take log2(render / display) without AMD's temporal -1 (the contract of 30.11., like XeSS).
	float frameMipBias(uint32_t width, bool hdr) const
	{
		static const bool s_off = [] { const char* e = std::getenv("HE_FSR_MIPBIAS"); return e && *e == '0'; }();
		const bool fsr1 = m_fsr1Tail && sceneScaled();
		return (!s_off && hdr && (fsr1 || (upscalerFrame() && (m_taaFrame || sceneScaled()))) && width == m_sceneW && m_viewportW)
		     ? IRenderer::UpscaleMipBias(m_sceneW, m_viewportW) + ((xessFrame() || fsr1) ? 1.0f : 0.0f) : 0.0f;   // XeSS: Intel's, no -1
	}
	// ── AMD FSR 1 (topic 356; contract in docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md) ──
	// renderScale < 1 without a temporal upscaler in force (Off / FXAA / SMAA / TAA, or FSR 3.1 / DLSS / XeSS that fell
	// back): the scene AND the whole tail — motion blur, bloom, tonemap, the AA pass — run at m_sceneW x m_sceneH
	// (m_tailW/H); the AA pass writes m_fsr1In instead of the viewport image, EASU scales it into m_fsr1Easu (viewport
	// size), RCAS sharpens that into m_viewportImage, then the UI. Decided with the viewport resources (m_fsr1Tail), so a
	// switch between a temporal upscaler and FSR 1 at the same scale rebuilds them (fsr1For, Render()).
	VkPipelineLayout m_fsr1PipeLayout = VK_NULL_HANDLE;   // the chain's set + 64 bytes (EASU's 4 uint4, RCAS's first)
	VkPipeline       m_fsr1EasuPipe = VK_NULL_HANDLE, m_fsr1RcasPipe = VK_NULL_HANDLE;
	VkDescriptorSet  m_fsr1EasuDS = VK_NULL_HANDLE, m_fsr1RcasDS = VK_NULL_HANDLE;   // from m_postFxDSPool
	VkImage          m_fsr1In = VK_NULL_HANDLE, m_fsr1Easu = VK_NULL_HANDLE;          // RGBA8: tail size / viewport size
	VkDeviceMemory   m_fsr1InMem = VK_NULL_HANDLE, m_fsr1EasuMem = VK_NULL_HANDLE;
	VkImageView      m_fsr1InView = VK_NULL_HANDLE, m_fsr1EasuView = VK_NULL_HANDLE;
	VkFramebuffer    m_fsr1EasuFB = VK_NULL_HANDLE, m_fsr1OutFB = VK_NULL_HANDLE;    // EASU's target; RCAS's = the viewport image
	bool             m_fsr1Tail = false;                  // the viewport resources were built for FSR 1
	uint32_t         m_tailW = 0, m_tailH = 0;            // the tail's size: the scene's with FSR 1, else the viewport's
	bool fsr1Ready() const { return m_fsr1EasuPipe && m_fsr1RcasPipe && m_fsr1EasuDS && m_fsr1RcasDS; }
	bool fsr1For(uint32_t w, uint32_t h) const { return !upscalerFrame() && (sceneSizeFor(w) != w || sceneSizeFor(h) != h); }
	// The image the tail after FSR reads: m_fsrOutImage while upscaling, else m_hdrImage.
	// Frame generation (SetFrameGeneration; D3D12's design): the packaged game's swapchain frames only, with FSR. The
	// first FG frame makes the window's swapchain FSR's proxy (m_fgProxyWanted, through recreateSwapchain; a resize
	// makes the proxy again), kept for the run; FG then switches per frame. m_fgHudless = the frame before its UI.
	HE::VulkanFsr::Queues m_fgQueues;            // the proxy's own queues (createDevice); present empty = no FG here
	int            m_fgWanted = 1;
	bool           m_fgProxyWanted = false;      // createSwapchain makes the proxy
	bool           m_fgTried = false;            // the proxy was asked for (once per run)
	bool           m_fgFrame = false;            // this Render(): FG prepared (game frame, FSR, hudless ready)
	bool           m_fgWasOn = false;            // last frame configured FG on: switching off is one configure
	bool           m_fgJitteredFrame = false;    // DrawViewportFrame's m_taaFrame (it clears that on the way out)
	uint64_t       m_fgFrameId = 0, m_fgLastNs = 0, m_fgPresents = 0, m_fgStatsBase = 0, m_fgPresentBase = 0;
	VkImage        m_fgHudless = VK_NULL_HANDLE;   // RGBA8 (the viewport image's format), swapchain size
	VkDeviceMemory m_fgHudlessMem = VK_NULL_HANDLE;
	uint32_t       m_fgHudlessW = 0, m_fgHudlessH = 0;
	VkImageLayout  m_fgHudlessLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkImageView    m_fgHudlessView = VK_NULL_HANDLE;   // DLSS-G's tag names a view
	void destroyFgHudless();
	// DLSS Frame Generation (Streamline, DLSS as the upscaler; D3D12's design): loaded while the game wants it, the
	// swapchain made again on each switch (recreateSwapchain(1/0)); tags depth / velocity / hudless per frame token.
	bool           m_dlssgFrame = false, m_dlssgWasOn = false;   // this Render() / last frame
	uint32_t       m_slFrameIndex = 0;                          // Streamline's frame token index
	uint64_t       m_dlssgRendered = 0, m_dlssgShown = 0;       // HE_DLSS_FG_STATS
	uint32_t       m_dlssgPerFrame[4] = {};
	// DLSS-G's UI buffer: the UI canvas drawn a second time on transparent black (the UI pipeline's "over" blend leaves
	// RGB premultiplied, alpha the coverage: NVIDIA's Final = UI.rgb + (1 - UI.a) * hudless). RGBA8, swapchain size;
	// m_fgUiRP is m_uiViewportRP with a clear (compatible: the UI viewport pipeline draws into it).
	VkImage        m_fgUi = VK_NULL_HANDLE;
	VkDeviceMemory m_fgUiMem = VK_NULL_HANDLE;
	VkImageView    m_fgUiView = VK_NULL_HANDLE;
	VkFramebuffer  m_fgUiFB = VK_NULL_HANDLE;
	VkRenderPass   m_fgUiRP = VK_NULL_HANDLE;
	uint32_t       m_fgUiW = 0, m_fgUiH = 0;
	bool           m_fgUiValid = false;                          // drawn this frame (DrawViewportFrame)
	void ensureFgUi(uint32_t w, uint32_t h);
	void destroyFgUi();
	// FSR 1 frames have no temporal upscaler output: their tail reads m_hdrImage at the scene size.
	VkImage        tailHdrImage()  const { return sceneScaled() && !m_fsr1Tail ? m_fsrOutImage : m_hdrImage; }
	VkImageLayout& tailHdrLayout()       { return sceneScaled() && !m_fsr1Tail ? m_fsrOutLayout : m_hdrLayout; }
	void createFsrOut(uint32_t w, uint32_t h);
	void destroyFsrOut();
	// FSR's reactive mask (particles and the rest of the blended tail have no velocity): the HDR image copied right
	// before the tail (the scene pass ends there and reopens as m_hdrLoadRP), the mask generated right after the scene
	// pass (DrawViewportFrame), handed to the upscale dispatch. Scene size; made lazily, dropped with the post targets.
	VkImage        m_fsrOpaqueImage = VK_NULL_HANDLE, m_fsrReactiveImage = VK_NULL_HANDLE;
	VkDeviceMemory m_fsrOpaqueMemory = VK_NULL_HANDLE, m_fsrReactiveMemory = VK_NULL_HANDLE;
	VkImageView    m_fsrOpaqueView = VK_NULL_HANDLE, m_fsrReactiveView = VK_NULL_HANDLE;
	VkImageLayout  m_fsrReactiveLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	// fsr_reactive.comp: made once on the first FSR frame with a blended tail, its set per frame in flight rewritten
	// each use (the targets follow the scene size).
	VkDescriptorSetLayout m_fsrRxDSL = VK_NULL_HANDLE;
	VkPipelineLayout      m_fsrRxPL = VK_NULL_HANDLE;
	VkPipeline            m_fsrRxPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_fsrRxPool = VK_NULL_HANDLE;
	VkDescriptorSet       m_fsrRxSet[2] = {};   // k_maxFramesInFlight
	bool ensureFsrReactivePipe();
	bool           m_fsrOpaqueTaken = false, m_fsrReactiveValid = false;
	bool ensureFsrReactiveTargets();
	void destroyFsrReactiveTargets();
	void encodeFsrOpaqueSnapshotAndReopen(VkCommandBuffer cmd, uint32_t w, uint32_t h);
	// HE_FSR_REACTIVE_STATS=1 (HE_FSR_REACTIVE_PGM=<file>): the mask read back and its marked pixels logged at the next
	// frame's start, as D3D12 does. Witness runs only (a device wait).
	VkBuffer       m_fsrRxReadback = VK_NULL_HANDLE;
	VkDeviceMemory m_fsrRxReadbackMem = VK_NULL_HANDLE;
	bool           m_fsrRxPending = false;
	void logFsrReactiveStats();
	void encodeFsrReactive(VkCommandBuffer cmd);   // after the scene pass; m_hdrImage COLOR_ATTACHMENT in and out
	static bool fsrReactiveWanted() { static const bool s_off = [] { const char* e = std::getenv("HE_FSR_REACTIVE"); return e && e[0] == '0'; }(); return !s_off; }
	// The FSR dispatch of DrawViewportFrame (after the fog, before motion blur); false = it did not run.
	bool encodeFsr(VkCommandBuffer cmd);

	VkRenderPass          m_taaVelocityRP        = VK_NULL_HANDLE; // RG16F clear + scene depth LOAD
	VkPipeline            m_taaVelocityPipe      = VK_NULL_HANDLE; // m_scenePipelineLayout (128 B push)
	VkDescriptorSetLayout m_taaResolveDSL        = VK_NULL_HANDLE; // current, history, velocity
	VkPipelineLayout      m_taaResolvePipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_taaResolvePipe       = VK_NULL_HANDLE;
	VkPipeline            m_taaSharpenPipe       = VK_NULL_HANDLE; // m_postFxPipeLayout
	VkDescriptorPool      m_taaDSPool            = VK_NULL_HANDLE;
	VkDescriptorSet       m_taaResolveDS[2]      = {};  // [cur] = {ldr, history[1-cur], velocity}
	VkDescriptorSet       m_taaSharpenDS[2]      = {};  // [cur] = {history[cur], dummy}
	VkImage        m_taaVelocityImage  = VK_NULL_HANDLE;
	VkDeviceMemory m_taaVelocityMemory = VK_NULL_HANDLE;
	VkImageView    m_taaVelocityView   = VK_NULL_HANDLE;
	VkFramebuffer  m_taaVelocityFB     = VK_NULL_HANDLE;
	VkImage        m_taaHistoryImage[2]  = {};
	VkDeviceMemory m_taaHistoryMemory[2] = {};
	VkImageView    m_taaHistoryView[2]   = {};
	VkFramebuffer  m_taaHistoryFB[2]     = {};
	uint32_t  m_taaW = 0, m_taaH = 0;
	int       m_taaHistoryCur   = 0;
	bool      m_taaHistoryValid = false;
	uint32_t  m_taaFrameIndex   = 0;
	glm::vec2 m_taaJitter{ 0.0f };
	// True only for a frame whose post chain resolves the jitter
	// (DrawViewportFrame's HDR branch) — every other path renders unjittered.
	bool      m_taaFrame = false;
	// DrawScene reached the sort this frame (m_sortedIndices is this frame's
	// list, not a stale one from an early-returning empty scene).
	bool      m_taaSceneSorted = false;
	glm::mat4 m_taaViewProjClean{ 1.0f };  // this frame's, set by DrawScene
	glm::mat4 m_taaViewProjJit{ 1.0f };
	glm::mat4 m_taaPrevViewProj{ 1.0f };   // last TAA frame's clean one
	glm::dvec3 m_taaPrevOrigin{ 0.0 };     // the floating origin it was built for (HE::taaPrevViewProjAt)
	bool       m_taaPrevOriginKnown = false;
	std::unordered_map<uint32_t, glm::mat4> m_taaPrevTransforms, m_taaCurTransforms;
	// Static velocity (Hive 356 step 6, D3D12's twin): before the objects' pass a fullscreen pass gives every pixel the
	// depth holds the camera's own motion, measured from that depth; the object loop then leaves out the foliage
	// clusters and whatever stands still — an alpha-cut plant card no longer paints its motion over the ground behind
	// its leaves. Own render pass (the depth is SAMPLED there, an attachment in the objects' pass), which then opens as
	// m_taaVelocityLoadRP (colour LOADed; render-pass compatible, so every velocity pipeline draws in it).
	// HE_TAA_STATICVEL=0: the old draws (A/B). Optional: without the shader the plants draw as before.
	VkRenderPass     m_taaStaticVelRP         = VK_NULL_HANDLE;   // RG16F cleared to zero, no depth attachment
	VkRenderPass     m_taaVelocityLoadRP      = VK_NULL_HANDLE;   // m_taaVelocityRP with the colour LOADed
	VkPipelineLayout m_taaStaticVelPipeLayout = VK_NULL_HANDLE;   // the fog's depth set + 128 B (two mat4)
	VkPipeline       m_taaStaticVelPipe       = VK_NULL_HANDLE;
	VkFramebuffer    m_taaStaticVelFB         = VK_NULL_HANDLE;   // the velocity image alone
	// HE_TAA_VELOCITY_STATS=1: the velocity read back and its moving pixels logged at the next frame's start (a device
	// wait, witness runs only); HE_TAA_VELOCITY_RAW=<file> also writes the signed motion in pixels (float x/y, rows top-down).
	VkBuffer       m_taaVelReadback = VK_NULL_HANDLE;
	VkDeviceMemory m_taaVelReadbackMem = VK_NULL_HANDLE;
	uint32_t       m_taaVelReadW = 0, m_taaVelReadH = 0;
	bool           m_taaVelPending = false;
	void logTaaVelocityStats();

	bool   m_postFxReady     = false;
	float  m_exposure        = 1.0f;
	bool   m_bloomEnabled    = true;
	// EditorCameraOverride::rawOutput for the frame RenderSceneImage draws: the tonemap writes the HDR colour
	// clamped (sRGB-encoded with rawSrgb) instead of exposure + ACES + gamma.
	bool   m_rawCapture      = false;
	bool   m_rawSrgb         = false;
	float  m_bloomStrength   = 0.25f;
	float  m_bloomThreshold  = 1.0f;
	float  m_bloomKnee       = 0.1f;

	// ── Per-secondary-window resources ──────────────────────────────────────
	struct WindowData
	{
		VkSurfaceKHR             surface     = VK_NULL_HANDLE;
		VkSwapchainKHR           swapchain   = VK_NULL_HANDLE;
		VkFormat                 swapFormat{};
		VkExtent2D               swapExtent{};
		std::vector<VkImage>     swapImages;
		std::vector<VkImageView> swapViews;
		VkRenderPass             renderPass  = VK_NULL_HANDLE;
		std::vector<VkFramebuffer> framebuffers;
		VkCommandPool            cmdPool     = VK_NULL_HANDLE;
		std::vector<VkCommandBuffer> cmdBufs;
		VkSemaphore imageReady[2]{};
		VkSemaphore renderDone[2]{};
		VkFence     frameFence[2]{};
		uint64_t    frameSerial[2]{};   // see m_frameSerial
		uint32_t    currentFrame = 0;
	};

	// Extra windows keyed by their native SDL_Window pointer
	std::unordered_map<SDL_Window*, WindowData> m_extraWindows;

	// Helpers for secondary windows
	void createWindowData(SDL_Window* sdlWin, uint32_t w, uint32_t h, WindowData& wd);
	void destroyWindowData(WindowData& wd);
	void renderWindowData(WindowData& wd);

	SDL_Window* m_sdlWindow = nullptr;
	bool        m_vsync = true;

	VulkanShaderManager m_shaderManager;

	// ── Sky rendering ────────────────────────────────────────────────────────
	void createSkyPipeline();
	void destroySkyPipeline();
	void drawSky(VkCommandBuffer cmd, uint32_t width, uint32_t height, bool hdr);
	// The sky from any camera: `clipViewProj` already carries kVulkanClipFix,
	// `cameraPos` anchors the 3D clouds and the aurora, `time` drives their
	// drift. drawSky passes the scene's; the world preview passes its own
	// camera with the clock stopped.
	struct SkyUBO;
	void drawSkyFrom(VkCommandBuffer cmd, bool hdr, const glm::mat4& clipViewProj,
	                 const glm::vec3& sunDir, const glm::vec3& cameraPos, float time,
	                 const EnvironmentSettings& env,
	                 // The sky-reflection cube's faces draw through their own UBO/descriptor set (the main sky's is
	                 // rewritten by the CPU at record time, so six faces could not share it), their own pipeline
	                 // (single colour attachment) and their own GPU timer row.
	                 SkyUBO* ubo = nullptr, VkPipeline pipeOverride = VK_NULL_HANDLE, const char* timerName = "Sky");

	// Per-frame sky UBO (mirrors FrameUBO pattern).
	struct SkyUBO
	{
		VkBuffer        buf    = VK_NULL_HANDLE;
		VkDeviceMemory  mem    = VK_NULL_HANDLE;
		void*           mapped = nullptr;
		VkDescriptorSet set    = VK_NULL_HANDLE;
	};
	SkyUBO                m_skyUBO[2];
	// GI-reflection sky cube (the Vulkan twin of OpenGL's RenderSkyReflCube / Metal's EncodeSkyReflCube, topic 173):
	// the REAL sky - clouds, weather - drawn around the camera into six 256x256 faces, a rotating slice of them per frame
	// (see kSkyReflFacesPerFrame below). A reflection ray that hits nothing reads it, so a water surface mirrors the
	// clouds; without it a miss returned nothing and the material fell back to the cloudless analytic heSkyEnv cube.
	// HE_GIREFL_SKY=0 turns it off.
	static constexpr int kSkyReflCubeSize = 256;
	SkyUBO                m_skyReflUBO[2][6];
	VkRenderPass          m_skyReflRP        = VK_NULL_HANDLE;
	VkPipeline            m_skyReflPipe      = VK_NULL_HANDLE;
	VkImage               m_skyReflImage     = VK_NULL_HANDLE;
	VkDeviceMemory        m_skyReflMem       = VK_NULL_HANDLE;
	VkImageView           m_skyReflCubeView  = VK_NULL_HANDLE;
	VkImageView           m_skyReflFaceView[6] = {};
	VkFramebuffer         m_skyReflFB[6]     = {};
	VkSampler             m_skyReflSampler   = VK_NULL_HANDLE;
	bool                  m_skyReflValid     = false;   // this frame's cube holds the sky (the kernels read it only then)
	// The clouds drift slowly and the cube is camera-centred, so only kSkyReflFacesPerFrame of its six faces are redrawn
	// each frame; the others keep their last picture. The first frame draws all six. Sized like Metal's fix (16335996d,
	// docs/gi-rvt-metal-2026-11-20.md): 256x256 x 1 face/frame instead of 512x512 x 2 - the bake was the single biggest
	// GPU cost in a GI-reflection frame (baseline: docs/gi-rvt-windows-baseline-2026-11-30.md).
	static constexpr uint32_t kSkyReflFacesPerFrame = 1;
	bool                  m_skyReflBaked     = false;
	uint32_t              m_skyReflPhase     = 0;
	bool                  ensureSkyReflCube();
	void                  renderSkyReflCube(VkCommandBuffer cmd);
	void                  destroySkyReflCube();
	VkDescriptorSetLayout m_skyDSLayout        = VK_NULL_HANDLE;
	VkDescriptorPool      m_skyDSPool          = VK_NULL_HANDLE;
	VkPipelineLayout      m_skyPipelineLayout  = VK_NULL_HANDLE;
	VkPipeline            m_skyPipeline        = VK_NULL_HANDLE;
	VkPipeline            m_skyPipelineHDR     = VK_NULL_HANDLE;
	// True when the sky pipelines run the GL sky compiled to SPIR-V at startup
	// (HorizonRendering/SkyShaderSource.h; the UBO then holds a whole
	// HE::SkyFrameParams); false on the reduced sky.frag.spv fallback (SkyUBOData).
	bool                  m_skyFullModel       = false;

	// ── Clouds over the opaque geometry ─────────────────────────────────────
	// The sky is drawn FIRST here, so the 3D clouds (cloudMode 1) would only ever be a backdrop: terrain
	// is drawn over them and the deck cannot be seen from above. After the opaque geometry a second
	// fullscreen draw (the GL sky compiled as its HE_SKY_GEO_PASS variant, BuildSkyFragmentGLSL450(true))
	// marches the slab up to each opaque surface and blends (L, T) over the lit colour:
	// rgb = L + dst * T, no depth test. It reads the HDR scene's REAL depth attachment (m_viewportDepthView,
	// everything opaque: static, skinned, the deferred resolve and its forward replay) as binding 3 of the
	// sky set layout (the plain sky never uses that binding). A depth attachment cannot be sampled inside
	// its own pass, so DrawScene closes the scene pass after the opaque work, runs the composite in
	// m_cloudGeoRP (depth attached read-only AND sampled, DEPTH_STENCIL_READ_ONLY_OPTIMAL) and reopens the
	// scene in m_cloudResumeRP (LOAD on both) for the transparent draws; a frame without 3D clouds
	// records none of it. HDR frames only: the swapchain frame's depth is not sampleable, its clouds stay
	// a backdrop.
	bool                  cloudsOverGeometryWanted(bool hdr) const;
	void                  encodeCloudsOverGeometry(VkCommandBuffer cmd, uint32_t width, uint32_t height);
	VkPipeline            m_skyGeoPipelineHDR  = VK_NULL_HANDLE;   // m_postFxSceneRP, runs in m_cloudGeoRP
	VkRenderPass          m_cloudGeoRP         = VK_NULL_HANDLE;   // colour LOAD, depth LOAD read-only; compatible with m_postFxSceneRP
	VkRenderPass          m_cloudResumeRP      = VK_NULL_HANDLE;   // the scene pass again: LOAD on colour and depth
	VkSampler             m_skyGeoDepthSampler = VK_NULL_HANDLE;   // NEAREST: filtering depth invents surfaces
	// Per frame slot: sky UBO (shared with the sky draw, same SkyFrameParams) + moon + noise + the depth,
	// whose view is rewritten each frame before the draw (this slot's fence was waited on in Render()).
	VkDescriptorSet       m_skyGeoSet[2]       = {};

	// Moon texture (uploaded once via SetMoonTexture).
	VkImage        m_moonImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_moonMemory  = VK_NULL_HANDLE;
	VkImageView    m_moonView    = VK_NULL_HANDLE;
	VkSampler      m_moonSampler = VK_NULL_HANDLE;

	// Sky 3D noise volume (RG16: R=value hash, G=Worley) baked once in
	// createSkyPipeline; sampled by sky.frag (binding 2) for the volumetric clouds.
	VkImage        m_skyNoiseImage   = VK_NULL_HANDLE;
	VkDeviceMemory m_skyNoiseMemory  = VK_NULL_HANDLE;
	VkImageView    m_skyNoiseView    = VK_NULL_HANDLE;
	VkSampler      m_skyNoiseSampler = VK_NULL_HANDLE;

	// ImGui editor textures (logo + content-browser icons). Each owns its own
	// image/view/memory/sampler; held here so they outlive ImGui's use of the
	// VkDescriptorSet the editor creates over them. Destroyed in Shutdown().
	struct ImGuiTexture {
		VkImage        image   = VK_NULL_HANDLE;
		VkImageView    view    = VK_NULL_HANDLE;
		VkDeviceMemory memory  = VK_NULL_HANDLE;
		VkSampler      sampler = VK_NULL_HANDLE;
	};
	std::vector<ImGuiTexture> m_imguiTextures;

	// Wall-clock time (seconds) updated each frame by Render().
	float m_wallTime = 0.0f;

	// ── Debug line rendering ─────────────────────────────────────────────────
	void createDebugLinePipeline();
	// ParticleGraph sprites (RenderWorld::particleBatches, gpu-driven step 10): one instanced draw per emitter in the
	// blended tail, the twin of GL's DrawParticleGraphBatches. Set 0 = an albedo set (m_whiteAlbedoSet: no texture).
	void createParticlePipeline();
	void destroyParticlePipeline();
	void drawParticleBatches(VkCommandBuffer cmd, const glm::mat4& viewProj, bool hdr);
	void destroyDebugLinePipeline();
	void drawDebugLines(VkCommandBuffer cmd, const glm::mat4& viewProj, bool hdr = false);
	// Any line list through the debug-line pipeline (depth test, no depth
	// write) — drawDebugLines passes the editor's, the world preview its grid.
	void drawLineList(VkCommandBuffer cmd, const glm::mat4& viewProj,
	                  const std::vector<DebugLine>& lines, bool hdr);

	// Per-frame debug UBO + vertex buffer.
	struct DebugUBO
	{
		VkBuffer        buf    = VK_NULL_HANDLE;
		VkDeviceMemory  mem    = VK_NULL_HANDLE;
		void*           mapped = nullptr;
		VkDescriptorSet set    = VK_NULL_HANDLE;
	};
	// ── World preview (RenderWorldPreview) ──────────────────────────────────
	// One target set per slot, as on the other backends: several secondary
	// Scene viewports draw in the same frame and ImGui samples each later.
	// The scene half renders through m_postFxSceneRP (RGBA16F + depth, so the
	// HDR sky and debug-line pipelines fit it), the tonemap through
	// m_postFxFinalRP with m_tonemapPipe into an RGBA8 image that ends in
	// SHADER_READ_ONLY for ImGui. The ImGui descriptor set is registered once
	// per slot and REWRITTEN on a resize (vkUpdateDescriptorSets) — the
	// registrar has no free path, and a dragged splitter would drain its pool.
	// Every call waits for the device before and after: the shared sky/debug
	// buffers, the rings and the descriptor sets below are then free to touch.
	struct WorldPreviewTargetVk
	{
		std::shared_ptr<HE::WorldPreviewFrame> frame;   // kept per slot: its snapshot keeps the walk's objects between previews
		VkImage         hdrImage = VK_NULL_HANDLE, ldrImage = VK_NULL_HANDLE, depthImage = VK_NULL_HANDLE;
		VkDeviceMemory  hdrMem   = VK_NULL_HANDLE, ldrMem   = VK_NULL_HANDLE, depthMem   = VK_NULL_HANDLE;
		VkImageView     hdrView  = VK_NULL_HANDLE, ldrView  = VK_NULL_HANDLE, depthView  = VK_NULL_HANDLE;
		VkFramebuffer   sceneFB  = VK_NULL_HANDLE; // m_postFxSceneRP: hdr + depth
		VkFramebuffer   ldrFB    = VK_NULL_HANDLE; // m_postFxFinalRP: ldr
		VkDescriptorSet tonemapSet  = VK_NULL_HANDLE; // m_postFxDSLayout: hdr + dummy bloom
		void*           imguiHandle = nullptr;        // registrar's set, kept across resizes
		uint32_t        w = 0, h = 0;
	};
	WorldPreviewTargetVk  m_worldPreview[kWorldPreviewSlots];
	VkDescriptorSetLayout m_previewSetLayout  = VK_NULL_HANDLE; // b0 object (dyn), b1 light, b2 bones (dyn)
	VkPipelineLayout      m_previewPipeLayout = VK_NULL_HANDLE; // set 0 above, set 1 = m_albedoSetLayout
	VkPipeline            m_previewMeshPipe    = VK_NULL_HANDLE;
	VkPipeline            m_previewSkinnedPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_previewPool       = VK_NULL_HANDLE;
	VkDescriptorSet       m_previewSet        = VK_NULL_HANDLE;
	VkSampler             m_previewSampler    = VK_NULL_HANDLE; // what ImGui samples the LDR with
	struct PreviewRing { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE;
	                     void* mapped = nullptr; VkDeviceSize size = 0; };
	PreviewRing           m_previewObjRing;   // PerObject blocks, 256 B apart
	PreviewRing           m_previewLightBuf;  // the light, 64 B
	PreviewRing           m_previewBoneRing;  // one 128-matrix block per skinned draw
	bool                  m_previewReady  = false;
	bool                  m_previewFailed = false; // built once, not retried per call
	bool ensureWorldPreviewPipeline();
	bool ensureWorldPreviewTarget(WorldPreviewTargetVk& wp, uint32_t w, uint32_t h);
	void destroyWorldPreviewTarget(WorldPreviewTargetVk& wp);
	bool ensurePreviewRing(PreviewRing& ring, VkDeviceSize size, VkBufferUsageFlags usage);
	void destroyWorldPreview();

	DebugUBO              m_debugUBO[2];
	VkBuffer              m_debugVB[2]        = {};
	VkDeviceMemory        m_debugVBMem[2]     = {};
	void*                 m_debugVBMapped[2]  = {};
	VkDescriptorSetLayout m_debugDSLayout       = VK_NULL_HANDLE;
	VkDescriptorPool      m_debugDSPool         = VK_NULL_HANDLE;
	VkPipelineLayout      m_debugPipelineLayout  = VK_NULL_HANDLE;
	VkPipeline            m_debugPipeline        = VK_NULL_HANDLE;
	VkPipeline            m_debugPipelineHDR     = VK_NULL_HANDLE;
	std::vector<DebugLine> m_debugLines;

	// ── Motion trails (RenderWorld::ribbonBatches) ───────────────────────────
	// A ribbon needs no pipeline and no shader of its own: it arrives as CPU
	// geometry in the ordinary cooked layout (pos3 + norm3 + uv2), so it is
	// uploaded into a per-frame staging mesh and then handed to drawDCVk as a
	// perfectly normal blended DrawCall — same PBR path, same graph-material
	// pipelines, same sort (docs/rope-trail-plan.md §6.2). One pool slot per
	// band per frame in flight; the frame fence waited at Render() entry is what
	// makes re-uploading (and growing) this slot's buffers safe.
	struct RibbonMeshVk
	{
		VkBuffer       vbuf    = VK_NULL_HANDLE;
		VkDeviceMemory vmem    = VK_NULL_HANDLE;
		void*          vmapped = nullptr;
		VkDeviceSize   vcap    = 0;
		VkBuffer       ibuf    = VK_NULL_HANDLE;
		VkDeviceMemory imem    = VK_NULL_HANDLE;
		void*          imapped = nullptr;
		VkDeviceSize   icap    = 0;
	};
	std::vector<RibbonMeshVk> m_ribbonMeshes[2];   // [frame in flight][band]
	// Fill `out` with the pool slot's buffers after uploading `verts`/`indices`
	// into it. False = the buffers could not be created; the caller skips the band.
	bool uploadRibbon(uint32_t frame, size_t index, const std::vector<float>& verts,
	                  const std::vector<uint32_t>& indices, GpuMesh& out);
	void destroyRibbonMeshes();

	// ── SSAO (screen-space ambient occlusion) ───────────────────────────────
	// Three render passes: (1) view-space position prepass, (2) SSAO compute,
	// (3) box blur.  All run before the scene HDR pass each frame.
	void createSSAOPipeline();
	void createSSAOTargets(uint32_t w, uint32_t h);
	void destroySSAOTargets();
	// `reflMrt` draws pass 1 through the SHARED reflection pre-pass shader into
	// three attachments instead of one (forward SSR, plan B2) — attachment 0 is
	// the same view-space position either way, so passes 2/3 do not notice.
	// `aoWanted = false` runs pass 1 ALONE: SSR needs the pre-pass on frames
	// where SSAO is off or the GI probes replaced it, and m_ssaoRanThisFrame
	// then stays false so scene.frag keeps its white AO fallback.
	void runSSAO(VkCommandBuffer cmd, uint32_t w, uint32_t h,
	             bool reflMrt = false, bool aoWanted = true);

	// Render-target bundle: color image + optional depth + framebuffer.
	struct SSAORenderTarget {
		VkImage        image  = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView    view   = VK_NULL_HANDLE;
		VkFramebuffer  fb     = VK_NULL_HANDLE;
	};
	SSAORenderTarget m_ssaoPosRT;    // RGBA16F: view-space position (color)
	SSAORenderTarget m_ssaoPosDepth; // D16_UNORM: depth for position prepass
	SSAORenderTarget m_ssaoRT;       // R8_UNORM: raw occlusion
	SSAORenderTarget m_ssaoBlurRT;   // R8_UNORM: blurred occlusion (bound to scene set)

	VkRenderPass m_ssaoPosRenderPass  = VK_NULL_HANDLE; // color(RGBA16F) + depth(D16)
	VkRenderPass m_ssaoRenderPass     = VK_NULL_HANDLE; // fullscreen AO pass  (R8)
	VkRenderPass m_ssaoBlurRenderPass = VK_NULL_HANDLE; // fullscreen blur pass (R8)

	// Position prepass: push-constant layout (reuses scene m_scenePipelineLayout).
	VkPipeline   m_ssaoPosGfxPipeline  = VK_NULL_HANDLE;
	VkPipeline   m_ssaoPosInstancedPipeline = VK_NULL_HANDLE; // ssao_pos_instanced.vert

	// SSAO fullscreen pass descriptors (set=0: UBO + posRT + noise).
	VkDescriptorSetLayout m_ssaoDescLayout     = VK_NULL_HANDLE;
	VkPipelineLayout      m_ssaoPipeLayout     = VK_NULL_HANDLE;
	VkPipeline            m_ssaoGfxPipeline    = VK_NULL_HANDLE;

	// Blur fullscreen pass descriptors (set=0: AO input sampler).
	VkDescriptorSetLayout m_ssaoBlurDescLayout = VK_NULL_HANDLE;
	VkPipelineLayout      m_ssaoBlurPipeLayout = VK_NULL_HANDLE;
	VkPipeline            m_ssaoBlurGfxPipeline= VK_NULL_HANDLE;

	// Shared descriptor pool for SSAO + blur sets.
	VkDescriptorPool  m_ssaoDescPool    = VK_NULL_HANDLE;
	VkDescriptorSet   m_ssaoDescSet     = VK_NULL_HANDLE;
	VkDescriptorSet   m_ssaoBlurDescSet = VK_NULL_HANDLE;

	// SSAO UBO: SSAOCB (608 bytes: mat4 + vec4 + vec4 + vec4[32]).
	VkBuffer       m_ssaoUBO    = VK_NULL_HANDLE;
	VkDeviceMemory m_ssaoUBOMem = VK_NULL_HANDLE;
	void*          m_ssaoUBOPtr = nullptr;

	// 4x4 rotation noise texture (RGBA32F, NEAREST, REPEAT).
	VkImage        m_ssaoNoiseTex     = VK_NULL_HANDLE;
	VkDeviceMemory m_ssaoNoiseMem     = VK_NULL_HANDLE;
	VkImageView    m_ssaoNoiseView    = VK_NULL_HANDLE;
	VkSampler      m_ssaoNoiseSampler = VK_NULL_HANDLE; // NEAREST + REPEAT

	// 1x1 white R8_UNORM fallback bound at scene binding=3 when SSAO is off.
	VkImage        m_ssaoWhiteTex  = VK_NULL_HANDLE;
	VkDeviceMemory m_ssaoWhiteMem  = VK_NULL_HANDLE;
	VkImageView    m_ssaoWhiteView = VK_NULL_HANDLE;
	// Linear clamp sampler shared for all SSAO fullscreen passes.
	VkSampler      m_ssaoSampler   = VK_NULL_HANDLE;

	bool     m_ssaoReady        = false; // true once createSSAOPipeline() succeeded
	bool     m_ssaoEnabled      = true;
	bool     m_ssaoRanThisFrame = false; // set true by runSSAO(); cleared at top of Render()
	float    m_ssaoRadius   = 0.5f;
	float    m_ssaoBias     = 0.025f;
	float    m_ssaoIntensity= 1.5f;
	int      m_ssaoMethod   = 0;
	uint32_t m_ssaoW = 0, m_ssaoH = 0;

	// ── Screen-space reflections, FORWARD path ───────────────────────────────
	// docs/ssr-cross-backend-plan.md checkpoint B. The same shape OpenGL got in
	// checkpoint A and Metal has had all along (EncodeForwardSSR): the SHARED
	// trace shader runs at half resolution over a reflection MRT pre-pass and
	// LAST frame's HDR copy (Option A — one frame of content lag), the shared
	// blur chain smooths it, and the scene shaders sample the one result. No
	// composite and no glossy wide/mix stage: this backend has no G-buffer, and
	// Metal's forward path has neither either.
	//
	// Vulkan's own constraints, none of which GL had:
	//  * The pre-pass shares SSAO's position attachment and depth, so it lives
	//    and dies with createSSAOTargets/destroySSAOTargets — a framebuffer
	//    holds views, and SSAO's views are recreated on every resize.
	//  * Every trace/blur target must be transitioned once at creation: the
	//    trace SAMPLES the previous history pair even on the first frame (the
	//    blend weight is zero, the read is not), and sampling an image still in
	//    UNDEFINED is invalid however the value is used afterwards.
	//  * SSR exists ONLY in the post chain's HDR path, because that is the only
	//    place m_hdrImage exists (§2.2 of the plan): the editor viewport, and the
	//    packaged game when it runs the chain (SetSwapchainPostProcessing, C6).
	//    The direct swapchain fallback draws straight into the backbuffer and
	//    has no radiance source.
	bool        EnsureSSRPipelines();
	void        destroySSRPipelines();
	void        createSSRTargets(uint32_t w, uint32_t h);
	void        destroySSRTargets();
	// The two extra pre-pass attachments + the framebuffer that ties them to
	// SSAO's position and depth images. Built on the first SSR frame at the
	// current m_ssaoW/H and released by destroySSAOTargets, because it holds
	// views SSAO owns.
	bool        ensureReflPrepassTargets();
	void        destroyReflPrepassTargets();
	// True when the settings, the pipelines and the pre-pass inputs all line up
	// this frame — the single gate Render() gives to runSSAO and RenderForwardSSR.
	bool        ssrWantedThisFrame() const;
	// Trace + blur chain over the reflection pre-pass. Runs OUTSIDE any render
	// pass; returns the view the scene shaders sample (null when it could not
	// run — the first frame has no colour history yet).
	VkImageView RenderForwardSSR(VkCommandBuffer cmd, uint32_t w, uint32_t h);
	// Copy of the finished HDR frame for NEXT frame's trace. Called after the
	// scene render pass ends, while m_hdrImage is still COLOR_ATTACHMENT_OPTIMAL.
	void        CaptureSSRColorHistory(VkCommandBuffer cmd, uint32_t w, uint32_t h);
	// One-time submit that parks a freshly created image in SHADER_READ_ONLY.
	void        primeShaderReadLayout(VkImage img);

	// Reflection MRT pre-pass: two extra attachments on SSAO's position pass.
	SSAORenderTarget m_reflAttrRT;   // RGBA16F: rg = oct world normal *0.5+0.5, b = roughness (0)
	SSAORenderTarget m_reflNdcRT;    // R32F: NDC depth, the G-buffer's own convention
	VkFramebuffer    m_reflPrepassFB = VK_NULL_HANDLE; // {ssaoPos, attr, ndc, ssaoPosDepth}
	VkRenderPass     m_reflPrepassRP = VK_NULL_HANDLE; // 3 color + D16
	VkPipeline       m_reflPrepassPipeline   = VK_NULL_HANDLE;
	// Its instanced twin (Thema 182, 2f): a foliage cluster in ONE draw, the model per instance
	// from the instance arena at binding 1 (reflPrepassVertexInstanced, {viewProj, view} in U).
	// Optional: without it clusters go plant by plant through the slot ring below.
	VkPipeline       m_reflPrepassInstPipeline = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_reflPrepassSetLayout  = VK_NULL_HANDLE; // binding 1: U (dynamic)
	VkPipelineLayout      m_reflPrepassPipeLayout = VK_NULL_HANDLE;
	VkDescriptorPool      m_reflPrepassPool       = VK_NULL_HANDLE;
	VkDescriptorSet       m_reflPrepassSet[2]     = {};  // one per frame in flight
	struct SSRFrameBuf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* mapped = nullptr; };
	SSRFrameBuf           m_reflPrepassUBO[2];           // ring of ReflPrepassUniforms slots
	static constexpr uint32_t k_ssrMaxPrepassDraws = 4096;
	static constexpr uint32_t k_ssrPrepassStride   = 256; // 192 B block, ≥ minUniformBufferOffsetAlignment

	// Trace + blur.
	VkRenderPass     m_ssrTraceRP = VK_NULL_HANDLE;  // 2 × RGBA16F (radiance + receiver pos)
	VkRenderPass     m_ssrBlurRP  = VK_NULL_HANDLE;  // 1 × RGBA16F
	VkPipeline       m_ssrTracePipeline = VK_NULL_HANDLE;
	VkPipeline       m_ssrBlurPipeline  = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_ssrTraceSetLayout = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_ssrBlurSetLayout  = VK_NULL_HANDLE;
	VkPipelineLayout      m_ssrTracePipeLayout = VK_NULL_HANDLE;
	VkPipelineLayout      m_ssrBlurPipeLayout  = VK_NULL_HANDLE;
	VkDescriptorPool      m_ssrPool[2] = {};   // per frame in flight, reset whole
	SSRFrameBuf           m_ssrUBO[2];         // slot 0 = trace, 1..4 = the blur passes
	static constexpr uint32_t k_ssrUboSlots  = 5;
	static constexpr uint32_t k_ssrUboStride = 512; // SSRTraceUniforms is 288 B (72 floats)
	VkSampler m_ssrLinearSampler = VK_NULL_HANDLE;  // colour history, blur inputs, scene read
	VkSampler m_ssrPointSampler  = VK_NULL_HANDLE;  // oct normals, NDC depth, receiver positions
	// Half-res chain. The history pair is one framebuffer (MRT) per parity.
	SSAORenderTarget m_ssrHistRad[2];  // radiance + confidence (attachment 0)
	SSAORenderTarget m_ssrHistPos[2];  // receiver world position, w = 1 (attachment 1)
	VkFramebuffer    m_ssrHistFB[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
	SSAORenderTarget m_ssrPingRT;
	SSAORenderTarget m_ssrReflRT;
	uint32_t  m_ssrW = 0, m_ssrH = 0;
	int       m_ssrHistIdx   = 0;
	bool      m_ssrHistValid = false;
	glm::mat4 m_ssrPrevViewProj{ 1.0f };
	float     m_ssrFrameSeed = 0.0f;
	// Full-res copy of the PREVIOUS frame's HDR colour — the forward trace's
	// radiance source (Metal's m_ssrColorHist, GL's m_ssrColorHistTex).
	SSAORenderTarget m_ssrColorHist;
	uint32_t m_ssrColorHistW = 0, m_ssrColorHistH = 0;
	bool     m_ssrColorHistValid = false;
	// 1×1 transparent black bound wherever a reflection texture is expected but
	// no pass ran. m_dummyImage cannot serve: it is transitioned but never
	// written, so its contents are undefined.
	SSAORenderTarget m_ssrBlackRT;
	bool  m_ssrPipelinesTried = false;
	bool  m_ssrReady          = false;
	bool  m_ssrRanThisFrame   = false; // cleared at the top of Render()
	VkImageView m_ssrResultView = VK_NULL_HANDLE; // this frame's trace output, or null
	bool  m_ssrEnabled      = false;
	float m_ssrIntensity    = 1.0f;
	float m_ssrMaxRoughness = 0.6f;
	float m_ssrMaxDistance  = 30.0f;
	float m_ssrThickness    = 0.5f;
	int   m_ssrQuality      = 1;   // 0 = 16 steps, 1 = 32, 2 = 64 + temporal

	// ── Global Illumination (software ray tracing, Checkpoint VK-A) ──────────
	// The CPU-built HE::GiBvh (same module + unit tests as the GL 4.3 port and
	// Metal's SW fallback) in SSBOs + a flat per-frame instance buffer (TLAS
	// analogue). The gi_shadow.comp/gi_probe.comp kernels that traverse these
	// land in VK-B/C — VK-A uploads only (inert, GI-off rendering unchanged),
	// which is why GetCapabilities still reports supportsGlobalIllumination
	// = false: flipping it on is the LAST step, once the full pipeline exists.
	// Compute is core Vulkan, so no extension/feature gate is needed.
	using GIBlasRange = HE::GiBlasRange;
	struct GIInstanceGpu // must match gi_shadow.comp/gi_probe.comp/gi_refl.comp's GiInst (std430, 96 bytes)
	{
		glm::mat4 invTransform{1.0f};
		glm::vec4 baseColor{1.0f};
		// emissiveRG / emissiveB hold the hit's emissive as packed halves (r,g
		// and b,0) for gi_refl.comp's giHitEmissive — the former pad words, so
		// the struct stays 96 bytes and the shadow/probe kernels (which only
		// read nodeOffset/triOffset) keep reading it unchanged. Only meaningful
		// in m_giReflInstanceBuf (updateGiAccel's reflection-only copy, with the
		// graph material folded in via HE::giInstanceSurface) — m_giInstanceBuf,
		// the one gi_shadow.comp/gi_probe.comp read, keeps obj.baseColor
		// regardless of whether reflections are on (Thema 191 step 11: a shared
		// buffer here made the diffuse-GI bounce colour change whenever
		// reflections got toggled).
		int32_t   nodeOffset = 0, triOffset = 0, emissiveRG = 0, emissiveB = 0;
	};
	static_assert(sizeof(GIInstanceGpu) == 96, "gi_*.comp's GiInst is 96 bytes (invTransform + baseColor + offsets)");
	struct GiBuffer // host-visible, persistently mapped
	{
		VkBuffer       buf    = VK_NULL_HANDLE;
		VkDeviceMemory mem    = VK_NULL_HANDLE;
		void*          mapped = nullptr;
		VkDeviceSize   size   = 0;
	};
	HE::GiBvh    BuildGIBvh(const HE::UUID& meshId);
	HE::GiBvhRefitCache m_giBvhCache;   // a re-stitched / sculpted mesh refits its tree instead of rebuilding it
	void         updateGiAccel();  // lazy BLAS append + per-frame instance upload
	void         destroyGiAccel();

	// VK-B/C: the full GI pass chain — G-buffer prepass → shadow-ray compute →
	// temporal → blur, plus the DDGI probe-update compute. Runs BEFORE the main
	// scene render pass (compute/render passes can't nest), does its own
	// extraction like runSSAO. First compute pipelines in this backend.
	void createGiPipelines();                 // lazy, one attempt; failure → GI off for the session
	void createGiTargets(uint32_t w, uint32_t h);
	void destroyGiTargets();
	void ensureGiProbeGrid();
	void ensureGiProbeAtlas();
	void destroyGiProbeAtlas();
	void runGi(VkCommandBuffer cmd, uint32_t w, uint32_t h);

	// GI reflections (Thema 191 step 6): one specular ray per prepass pixel
	// against the same SW BVH, shaded from the sun + local lights + the DDGI
	// probe field, blurred and roughness-mixed. The GL/D3D model: the gate is
	// Lighting::giRefl (heGIReflFwd, binding 32), consumed only by graph
	// materials (forward + the deferred resolve) — the built-in scene.frag
	// shader has no giRefl cascade on ANY backend yet (documented gap, not a
	// Vulkan-only one). Own descriptor pool/layouts/pipelines, outside
	// createGiPipelines' ok-chain: a failure here costs only the reflections.
	void createGiReflPipelines();              // lazy, one attempt; failure → reflections off for the session
	void ensureGiReflTargets();                // keyed on the prepass size (m_giW/m_giH)
	void destroyGiReflTargets();
	// Runs the trace + blur + mix chain. `diffuseActive` = the diffuse GI's
	// probe atlases hold valid data this frame (gates the indirect term and
	// matches D3D12's `probesValid` parameter). Returns true iff m_giReflTex
	// holds this frame's result.
	bool runGiReflections(VkCommandBuffer cmd, bool diffuseActive, bool useHw, int outputHeight);   // useHw: this frame's TLAS is up; outputHeight: the real screen height (not m_giReflH), a landscape hit's RVT footprint
	void createGiReflHwPipeline();             // gi_refl_hw.comp (ray query); failure leaves reflections on the SW kernel

	static constexpr int   kGIProbeOctSize     = 8;

	bool m_giPipelinesTried = false;
	bool m_giReady          = false; // pipelines built OK
	bool m_giRanThisFrame   = false; // set by runGi(); cleared at top of Render()
	// Pipelines + layouts.
	VkDescriptorSetLayout m_giShadowDSL = VK_NULL_HANDLE; // 3 SSBOs + 2 samplers + storage image + UBO
	VkDescriptorSetLayout m_giProbeDSL  = VK_NULL_HANDLE; // 3 SSBOs + 2 storage images + UBO
	VkDescriptorSetLayout m_giFsDSL     = VK_NULL_HANDLE; // 3 samplers + UBO (temporal; a-trous: src/gPos/gNorm, UBO ignored)
	VkPipelineLayout m_giShadowPL   = VK_NULL_HANDLE;
	VkPipelineLayout m_giProbePL    = VK_NULL_HANDLE;
	VkPipelineLayout m_giFsPL       = VK_NULL_HANDLE;
	VkPipelineLayout m_giAtrousPL   = VK_NULL_HANDLE; // m_giFsDSL + 16-byte fragment push constant (HE::GIShadowAtrousStep)
	VkPipelineLayout m_giGBufPL     = VK_NULL_HANDLE;
	VkPipeline m_giShadowPipe   = VK_NULL_HANDLE; // compute
	VkPipeline m_giProbePipe    = VK_NULL_HANDLE; // compute
	VkPipeline m_giGBufPipe     = VK_NULL_HANDLE;
	VkPipeline m_giGBufInstancedPipe = VK_NULL_HANDLE; // gi_gbuf_instanced.vert
	VkPipeline m_giTemporalPipe = VK_NULL_HANDLE;
	VkPipeline m_giAtrousPipe   = VK_NULL_HANDLE; // gi_atrous.frag, both iterations
	VkRenderPass m_giGBufRP     = VK_NULL_HANDLE; // 2x RGBA16F + depth → SHADER_READ_ONLY
	VkRenderPass m_giTemporalRP = VK_NULL_HANDLE; // RGBA16F → SHADER_READ_ONLY
	VkRenderPass m_giAtrousRP   = VK_NULL_HANDLE; // R16F → SHADER_READ_ONLY (scratch + result)
	// Half-res targets.
	struct GiImage
	{
		VkImage        img  = VK_NULL_HANDLE;
		VkDeviceMemory mem  = VK_NULL_HANDLE;
		VkImageView    view = VK_NULL_HANDLE;
	};
	GiImage m_giGBufPos, m_giGBufNorm, m_giGBufDepth;
	GiImage m_giRaw;                 // R16F storage image, lives in GENERAL
	GiImage m_giLocalMask;           // RGBA16F per-pixel local-light visibility (1 channel per light, first 4), GENERAL
	GiImage m_giHist[2];             // RGBA16F ping-pong temporal history
	GiImage m_giResult;              // R16F filtered mask (sampled by scene.frag)
	GiImage m_giFilterTmp;           // R16F between the two a-trous iterations
	VkFramebuffer m_giGBufFB = VK_NULL_HANDLE, m_giHistFB[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE },
	              m_giResultFB = VK_NULL_HANDLE, m_giFilterTmpFB = VK_NULL_HANDLE;
	uint32_t  m_giW = 0, m_giH = 0;
	int       m_giHistIdx   = 0;
	bool      m_giHistValid = false;
	glm::mat4 m_giPrevViewProj{1.0f};
	float     m_giFrameSeed = 0.0f;
	// Probe grid + atlases (GENERAL layout: imageLoad/Store + sampled).
	glm::vec3  m_giGridOrigin{0.0f};
	glm::ivec3 m_giGridCounts{0};
	float m_giProbeSpacing = HE::kGIProbeMinSpacing; // metres; grows with the scene (GIProbeGrid.h)
	int  m_giProbeCount = 0, m_giProbesPerRow = 0, m_giProbeCursor = 0;
	bool m_giProbeGridBuilt = false;
	HE::GIProbeGridTracker m_giGridTrack; // when to re-check the fit (GIProbeGrid.h)
	GiImage m_giIrrAtlas, m_giVisAtlas;
	// Per-in-flight-frame descriptor sets + params UBOs (sets are rewritten each
	// frame BEFORE recording — safe because that slot's fence was waited on).
	VkDescriptorPool m_giDescPool = VK_NULL_HANDLE;
	VkDescriptorSet  m_giShadowSet[3]   = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
	VkDescriptorSet  m_giProbeSet[3]    = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
	VkDescriptorSet  m_giTemporalSet[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
	VkDescriptorSet  m_giAtrousSet[3][2] = {}; // per frame, per a-trous iteration (source differs)
	GiBuffer m_giShadowUBO[3];
	GiBuffer m_giProbeUBO[3];
	GiBuffer m_giTemporalUBO[3];
	VkPipelineLayout m_particlePL      = VK_NULL_HANDLE;
	VkPipeline       m_particlePipe    = VK_NULL_HANDLE;   // m_renderPass
	VkPipeline       m_particlePipeHDR = VK_NULL_HANDLE;   // m_postFxSceneRP
	GiBuffer         m_particleInst[3];                    // per frame in flight: pos3 size t01, every batch back to back
	VkSampler m_giPointSampler = VK_NULL_HANDLE; // NEAREST clamp (G-buffer/raw/history reads)
	// (Re)creates a host-visible STORAGE_BUFFER of at least `size` bytes and
	// memcpys `data` into it. Grows by recreation (to `reserve` bytes when that
	// is larger: headroom for an array that keeps growing); never shrinks.
	// `from` > 0 copies only [from, size) — the rest is on the GPU already.
	// `fresh`: frames in flight may still read `b`, so it is never overwritten or freed here. A rewrite (from == 0)
	// or a growth puts a NEW buffer in its place and the old one waits in m_retiredGiBufs until those frames are
	// done, instead of the caller idling the whole device first.
	bool         uploadGiBuffer(GiBuffer& b, const void* data, VkDeviceSize size,
	                            VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
	                            VkDeviceSize from = 0, VkDeviceSize reserve = 0, bool fresh = false);
	struct RetiredGiBuf { GiBuffer buf; int frames = 0; };
	std::vector<RetiredGiBuf> m_retiredGiBufs;
	// The GPU scene tables' buffers (uploadGpuScene); a grown table's old buffer waits in m_retiredGpuScene.
	struct GpuSceneBuf { VkBuffer buf = VK_NULL_HANDLE; PoolAlloc alloc; VkDeviceSize cap = 0; };
	GpuSceneBuf m_gpuSceneBufs[HE::GpuSceneMirror::TableCount];
	// Bindless material textures (gpu-driven step 6c, HE_BINDLESS_MATERIALS=1): set 1 of the material pipeline layout holds
	// the two samplers, the material table and every texture the GPU scene names (MaterialShaderLibrary::bindlessSource,
	// Vulkan form). One set per frame in flight, written before the frame's draws only where a slot changed; a grown
	// array gets a new pool, the old one waits for the frames in flight.
	bool                  m_bindlessMaterials = false;
	bool                  m_portability       = false;   // MoltenVK (VK_KHR_portability_subset)
	uint32_t              m_bindlessMax       = 0;   // the layout's array size (variable count up to this)
	VkDescriptorSetLayout m_bindlessSetLayout = VK_NULL_HANDLE;
	VkDescriptorPool      m_bindlessPool      = VK_NULL_HANDLE;
	uint32_t              m_bindlessCap       = 0;   // the sets' allocated array size
	VkDescriptorSet       m_bindlessSets[2]{};       // per frame in flight (k_maxFramesInFlight)
	std::vector<VkImageView> m_bindlessViews[2];     // what each set holds; cleared when the texture cache drops views
	VkBuffer              m_bindlessTableOf[2]{};
	VkSampler             m_bindlessSamplerOf[2]{};
	std::vector<std::pair<VkDescriptorPool, int>> m_bindlessRetired;
	std::unordered_map<uint64_t, std::string> m_bindlessSrc;   // material hash -> its bindless fragment ("" = none)
	uint64_t              m_bindlessDraws = 0;
	void updateBindlessSet();
	bool bindlessDrawIds(const HE::UUID& material, const HE::UUID& mesh, uint32_t ids[2]) const;
	// The geometry pool (gpu-driven step 5): every static mesh's vertices and indices in two device-local buffers.
	// A pool that grew gets bigger buffers, the old bytes copied over on the GPU; the old ones retire like the tables.
	HE::GeometryPool m_geoPool;
	GpuSceneBuf      m_geoV, m_geoI;
	bool             growGeoBuffer(GpuSceneBuf& b, VkDeviceSize cap, VkBufferUsageFlags usage);
	struct RetiredGpuSceneBuf { GpuSceneBuf b; int frames = 0; };
	std::vector<RetiredGpuSceneBuf> m_retiredGpuScene;
	uint64_t m_gpuSceneWalk = ~0ull;   // the walk the GPU scene tables were last updated for (uploadGpuScene)
	// GPU-driven culling (gpu-driven step 7e, HE_GPU_CULL=1; the CPU path stays the reference): inst_cull.comp culls the
	// static mesh entities (objects[0, meshObjectCount), the GPU scene table) per view and bucket, and the pass draws one
	// vkCmdDrawIndexedIndirect per (view, bucket) (MoltenVK has no indirect count). Buckets are built on the CPU and kept
	// until an object, a mesh's residency, a material or the masked switch changes.
	// One cull's buffers: each pass that culls in the same recording has its own ring (the draws of an earlier pass
	// still read theirs when the queue runs), each per frame in flight.
	struct CullRing
	{
		GiBuffer        args[2], planes[2], clips[2], out[2];   // out: 128 bytes per (view, instance)
		VkDescriptorSet set[2]   = {};
		uint64_t        serial   = ~0ull;   // the recording (m_submitSerial) that used this ring's buffers
		uint64_t        verifyFrame = 0;
		std::vector<uint32_t> expect[2];    // HE_GPU_CULL_VERIFY: the CPU's count per view when the slot was recorded
		uint32_t        expectB[2] = {};
		uint64_t        expectFrame[2] = {};
		uint32_t        expectMode[2] = {};  // a Hi-Z cull (mode 1/2) may count fewer than the CPU frustum, never more
	};
	// camera: 0 scene/G-buffer, 1 GI pre-pass, 2 SSAO pre-pass, 3 decal depth, 4 Hi-Z occluders (step 7d)
	static constexpr int kCullRings = 5;
	struct GpuCullBuckets
	{
		uint64_t drawVersion = ~0ull;   // GpuSceneMirror::drawVersion the buckets were built for
		std::vector<uint32_t> bucketOf, bucketMesh, bucketCount, bucketRep, cpuPrefix;
		uint32_t buckets = 0, resident = 0;
		bool     masked  = false;
		uint64_t keptWalk = ~0ull;            // the walk the buckets were last checked for
		uint64_t serial   = 0;                // counts the rebuilds (the cluster tables follow it)
		bool     clusterBits = false;         // bucketBuf marks cluster buckets (step 12): the rings hold their fixed slots
		GiBuffer bucketBuf;                   // bucketOf on the GPU (a rebuild retires the old one for the frames in flight)
		GiBuffer vis;                         // step 7d: per prefix object, visible after the last Hi-Z test
		VkBuffer visFor = VK_NULL_HANDLE;     // the bucketBuf vis was reset for (a rebuilt list starts without history)
		CullRing ring[kCullRings];
		// Camera buckets: the scene/G-buffer draws of each bucket, GeometryPass on its representative (a section mesh gives
		// one per section), DrawCall::gpuArgs set: < buckets ring 0's arguments, else secArgs. A section draw has arguments
		// of its own (secBuf), its count copied over from its bucket's once the cull wrote it.
		CommandBuffer draws;
		struct SecArgs { uint32_t bucket, indexCount, firstIndex; int32_t baseVertex; };
		std::vector<SecArgs> secArgs;
		GiBuffer secBuf[2];
		// Shadow buckets: a Masked caster's bucket (mesh, materials, params; bucketRep its object) draws through its
		// material's mask pipeline over the same {mvp, model} list; a masked section mesh reads secArgs from bucketSecFirst.
		std::vector<uint8_t>  bucketMasked;
		std::vector<uint32_t> bucketSecFirst;
	};
	GpuCullBuckets        m_shadowGpu, m_cameraGpu;
	// Step 7e camera: the bucketed static meshes are drawn from the GPU cull by every camera pass this frame; the CPU
	// camera cull leaves them out. A pass that cannot take its route hands them back (cameraPrefixToCpu).
	bool                  m_cameraPrefixOnGpu = false;
	glm::mat4             m_cameraGpuSceneClip{ 1.0f };   // what ring 0 was culled with (the scene's jittered view-projection)
	VkDescriptorSetLayout m_instCullDSL  = VK_NULL_HANDLE;
	VkPipelineLayout      m_instCullPL   = VK_NULL_HANDLE;
	VkPipeline            m_instCullPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_instCullPool = VK_NULL_HANDLE;
	bool                  m_drawIndirectFirstInstance = false;   // the device feature, enabled when present
	bool ensureInstanceCull();
	void destroyInstanceCull();
	// Cluster LOD (gpu-driven step 12, HE_GPU_CULL=1 HE_CLUSTER_LOD=1), Metal's SelectClusters: the buckets whose mesh has
	// a CLOD draw from the shared arena. cluster_select.comp copies each instance's selected triangles per section into an
	// index pool and writes its draw; a slot draws its row (one draw per instance of the bucket) with the pass's own
	// instanced pipeline, the instance attribute the ring's fixed slot of the instance (inst_cull.comp), so the cull's
	// frustum and Hi-Z verdicts still hold. One selection for every camera pass, one for every shadow view.
	struct ClusterSelVk
	{
		// The selection's own lists (cluster_select.comp), GPU only: the stages' dispatches, the entries, per row its triangles and
		// run. capN/G/C: the rooms of the node, group and cluster lists, grown to what a frame asked for.
		GiBuffer args[2], lists[2], rows[2];
		uint32_t capN = 0, capG = 0, capC = 0;
		uint64_t shortfalls = 0;              // selections that ran out of room: a kept shadow map drawn from one is drawn again
		HE::ClusterTables T;
		uint64_t tablesFor = ~0ull;           // the bucket rebuild (GpuCullBuckets::serial) the tables are for
		uint32_t views = 0;
		std::vector<uint32_t> rowCount, slotRow;   // per slot: draws (its bucket's instances), first draw within a view
		std::vector<int32_t>  workOf;              // per prefix object: its work item, -1 without clusters
		uint32_t rowTotal = 0, poolCap = 0;        // draws per view; indices the pool holds
		uint32_t lastTris = 0;                     // triangles the last read-back selection drew (the stats card)
		GiBuffer workBuf, rowBuf;                  // the work list with ordinals; per slot {row, source run}
		GiBuffer ordBuf, rowStartBuf;              // per prefix object its ordinal, per slot slotRow (the visibility buffer, step 13)
		GiBuffer counters[2], cmds[2], viewBuf[2], pool[2];
		VkDescriptorSet set[2] = {};
		uint64_t serial = ~0ull;              // the recording the draws were selected in
		uint64_t arenaGen = 0;                // ... and from which arena
		uint32_t lastViews[2] = {};           // what each frame slot was selected for (0: not yet)
		uint64_t poolGen[2] = {};             // the arena indices each pool's head holds (ClusterVk::arenaGen)
		uint64_t poolGeo[2] = {};             // ... and the arena's geoVersion it has taken in (step 16: page ranges in place)
		GiBuffer dbg[2];                      // step 18, the camera site while a cluster view is on: each pool triangle's cluster
		// Step 16, the camera site: page feedback (used bits, wanted bits) behind the counters.
		uint64_t fbGen[2] = {};               // the arena generation it was written for (0: none)
		uint32_t fbWords[2] = {};
	};
	struct ClusterVk
	{
		HE::ClusterArena arena;
		GiBuffer vb, cb, nb;                  // the arena's vertices, records and nodes (its indices head each pool)
		uint64_t arenaGen = 0;
		uint64_t vbGeo = 0;                   // the arena's geoVersion vb holds (step 16)
		ClusterSelVk cam, shadow;
	} m_clu;
	std::unordered_set<HE::UUID> m_cluChanged;   // meshes whose streamed pages changed: their shadows are drawn again
	void streamClusters(ClusterSelVk& S);
	// gpu-driven step 14: skinned meshes with a DAG draw its cut wherever they draw. The arena holds each asset's DAG once with
	// its indices into the asset's own vertices (HE::ClusterArena::ensureSkinned), so a cut is the classic draw (posed copy
	// or vertex skinning, the same vertex buffers) with the selection's index pool instead of the mesh's index buffer. One
	// bucket per skinned object; its GPU-scene-shaped instance (transform, pose box) per frame in `inst`.
	struct SkinClusterVk
	{
		HE::ClusterArena arena;
		GiBuffer cb, nb;                      // the arena's records and nodes (its indices head each pool)
		uint64_t arenaGen = 0;
		ClusterSelVk cam, shadow;
		GiBuffer inst[3];                     // per frame in flight
		std::vector<const HE::ClusterArena::Mesh*> mesh;   // per skinned object this frame; null = drawn whole
		std::unordered_map<uint32_t, uint32_t> objOf;       // entity -> skinned object (the camera pass's draw calls)
	} m_skinClu;
	void prepareSkinClusters(VkCommandBuffer cmd);
	bool selectSkinClusters(VkCommandBuffer cmd, ClusterSelVk& S, const std::vector<glm::mat4>& vps, bool shadow);
	// Skinned object `obj`'s cut (a section's slot, every slot for sectionIndex < 0) for `view`, with the bound pipeline and
	// vertex buffers; false when it has none (draw it whole).
	bool drawSkinCut(VkCommandBuffer cmd, const ClusterSelVk& S, uint32_t obj, int sectionIndex, uint32_t view);
	int                   m_cluSceneH = 0;   // the scene's height: the selection's pixels
	std::vector<float>    m_cluShadowTexels; // per shadow GPU view: a sun cascade's texels per unit (0: the camera's cut)
	VkDescriptorSetLayout m_cluDSL  = VK_NULL_HANDLE;
	VkPipelineLayout      m_cluPL   = VK_NULL_HANDLE;
	VkPipeline            m_cluPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_cluPool = VK_NULL_HANDLE;
	bool                  m_cluFailed = false;
	bool                  m_multiDrawIndirect = false;   // the device feature, enabled when present
	bool clusterLodWanted() const;
	bool ensureClusterSelect();
	void destroyClusterSelect();
	bool selectClusters(VkCommandBuffer cmd, ClusterSelVk& S, GpuCullBuckets& gc, const std::vector<glm::mat4>& cullVps, bool shadow);
	bool buildClusterTables(ClusterSelVk& S, const std::vector<uint32_t>& bucketOf, uint32_t buckets,
	                        const std::function<const HE::ClusterArena::Mesh*(uint32_t)>& meshOf, uint32_t V, bool vis);
	bool dispatchClusterSelect(VkCommandBuffer cmd, ClusterSelVk& S, const std::vector<glm::mat4>& cullVps, bool shadow,
	                           const HE::ClusterArena& A, const GiBuffer& cb, const GiBuffer& nb, uint64_t arenaGen, VkBuffer instances, uint32_t nPrefix);
	// Draws bucket b's clusters (a section's slot, or every slot for sectionIndex < 0) for `view`; false when it has none.
	// lastCut: the cut of the recording before this one (the occluders; encodeCameraHiZ asks lastCutUsable first).
	bool drawClusterSlots(VkCommandBuffer cmd, const ClusterSelVk& S, uint32_t b, int sectionIndex, uint32_t view, VkBuffer instances,
	                      bool lastCut = false);
	// One camera-bucket object's cut with the bound non-instanced pipeline (the velocity pass); false without clusters.
	bool drawClusterInstance(VkCommandBuffer cmd, uint32_t object);
	// ViewMode::Clusters / ClusterLod (step 18): the camera's cluster draws again over the scene, flat colours (cluster_debug.*).
	bool clusterDebugView() const
	{ return m_viewMode == HE::ViewMode::Clusters || m_viewMode == HE::ViewMode::ClusterLod; }
	void drawClusterDebug(VkCommandBuffer cmd, const glm::mat4& viewProj, bool hdr);
	VkDescriptorSetLayout m_cluDbgDSL = VK_NULL_HANDLE;
	VkPipelineLayout      m_cluDbgPL  = VK_NULL_HANDLE;
	VkDescriptorPool      m_cluDbgPool = VK_NULL_HANDLE;
	VkDescriptorSet       m_cluDbgSet[2] = {};
	VkPipeline            m_cluDbgPipe = VK_NULL_HANDLE, m_cluDbgPipeHDR = VK_NULL_HANDLE;
	bool                  m_cluDbgFailed = false;
	// gpu-driven step 13 (HE_VISBUFFER=1): the camera's cluster slots rasterised once into an ID target (RG32Uint {draw command
	// + 1, primitive} and the depth), then each slot's G-buffer written by a fullscreen resolve that rebuilds the varyings from
	// the ID (built-in materials: vis_resolve.frag; graph materials: MaterialShaderLibrary::visibilitySource, vulkan form).
	struct VisVk
	{
		VkImage image = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
		VkFramebuffer fb = VK_NULL_HANDLE; uint32_t w = 0, h = 0;
		VkRenderPass rp = VK_NULL_HANDLE, gbLoadRP = VK_NULL_HANDLE;   // the ID pass; m_gbufferRP with the depth loaded
		VkDescriptorSetLayout dsl = VK_NULL_HANDLE; VkDescriptorPool pool = VK_NULL_HANDLE; VkDescriptorSet set[2] = {};
		VkPipelineLayout idPL = VK_NULL_HANDLE, builtinPL = VK_NULL_HANDLE, matPL = VK_NULL_HANDLE, classifyPL = VK_NULL_HANDLE;
		VkPipeline idPipe = VK_NULL_HANDLE, builtinPipe = VK_NULL_HANDLE, classifyPipe = VK_NULL_HANDLE;
		GiBuffer targs[2], tiles[2]; uint32_t tileCap = 0;   // per slot its tiles' draw and list (vis_classify.comp)
		std::unordered_map<uint64_t, VkPipeline> matPipes;   // per G-buffer hash, null = no variant
		GiBuffer ubo[2]; uint32_t uboUsed = 0, uboStride = 256;
		std::vector<uint8_t> on;                             // per camera slot: in the ID (drawn by a resolve)
		uint32_t onCount = 0, drawn = 0;
		bool failed = false, logged = false;
	} m_vis;
	bool visWanted() const;
	bool ensureVis(uint32_t w, uint32_t h);
	void destroyVisTargets();
	void destroyVis();
	VkPipeline visMaterialPipeline(uint64_t gbHash, const std::string& gbFrag);
	// Binds the frame's vis set (with a fresh HeVisR entry) at `set` of `layout`; false when the ring is full.
	bool bindVisSet(VkCommandBuffer cmd, VkPipelineLayout layout, uint32_t set, const glm::vec4& color, uint32_t first, uint32_t count,
	                uint32_t slot = 0);
	// Culls gc's buckets for views v (planes of cullViewProj[v]) and writes per visible instance {clips[2v] * model,
	// clips[2v+1] * model} into gc.ring[ring].out[frame] (view v's slice at v * instances). Records the dispatch and the
	// barrier to the indirect draws; returns false when it cannot run (the caller draws on the CPU path).
	// mode (inst_cull.comp): 0 frustum, 1 the Hi-Z occluders, 2 frustum and the pyramid (m_hiz).
	bool encodeInstanceCull(VkCommandBuffer cmd, GpuCullBuckets& gc, const std::vector<glm::mat4>& cullViewProj,
	                        const std::vector<glm::mat4>& clips, const char* what, int ring = 0, uint32_t mode = 0);
	// Step 7d: two-phase Hi-Z for the scene ring (Metal's EncodeCameraHiZ): last frame's visible big boxes drawn
	// depth-only into m_hiz.depth (ring 4), the pyramid built from it; ring 0 may cull with mode 2 then, and the cluster
	// selection tests its nodes, groups and clusters. Cluster meshes stand in it with last frame's cut in this frame's place.
	struct HiZ
	{
		uint64_t      serial = ~0ull;         // the recording the pyramid was built in
		GiImage       depth, pyr;
		VkImageView   mips[16] = {};
		VkDescriptorSet sets[16] = {};        // level l: source (depth / level l-1), destination level l
		VkFramebuffer fb = VK_NULL_HANDLE;
		uint32_t      w = 0, h = 0, levels = 0;
		bool          general = false;        // the pyramid has left UNDEFINED
	};
	HiZ                   m_hiz;
	bool                  m_occlusionGpu = false;
	VkDescriptorSetLayout m_hizDSL  = VK_NULL_HANDLE;
	VkPipelineLayout      m_hizPL   = VK_NULL_HANDLE;
	VkPipeline            m_hizPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_hizPool = VK_NULL_HANDLE;
	bool encodeCameraHiZ(VkCommandBuffer cmd, const glm::mat4& raster);
	void destroyHiZ(bool pipeline);
	// ── GPU foliage (gpu-driven step 8, Metal's FoliageGpu) ──────────────────────────────────────────────────────────
	// The layers the walk handed over (RenderWorld::foliageGpu) drawn from their stores' poses: foliage_cull.comp picks
	// each plant's level and thinning per job and appends its pose to (view, slot) lists, every pass draws one indirect
	// draw per slot (= layer and level) with a *_foliage twin (the pose at attribute 3, the layer's parent pushed).
	struct FoliageGpu
	{
		struct Store
		{
			std::shared_ptr<const FoliageStore> store;
			GiBuffer pose, levels;                            // levels: one byte per plant (four to a uint), the level it was drawn at
			VkDescriptorSet set = VK_NULL_HANDLE;             // set 1 of the cull
			uint64_t usedFrame = 0;
		};
		// cslot0 != ~0: drawn as its mesh's DAG clusters (arena clusters cluFirst.., cluster draw slots cslot0..), Metal's.
		struct Slot { HE::UUID mesh, material; uint32_t layer = 0, indexCount = 0, firstIndex = 0; int32_t baseVertex = 0;
		              uint32_t cluFirst = 0, cluCount = 0, cslot0 = ~0u; };
		struct Layer
		{
			glm::mat4 parent{ 1.0f };
			glm::vec4 cam, lod, from0, from1;   // the cull's FolLayer
			float pscale = 1.0f;                // the parent's largest axis scale (CluSlot's; the plant test's own is in FoliageGpu::cull)
			uint32_t slot0 = 0, jobFirst = 0, jobCount = 0, store = 0;
			bool contributesAO = true;
		};
		// One cull site (0 camera, 1 shadow): its tables, counts and list per frame in flight.
		struct Site
		{
			GiBuffer jobs[2], layers[2], mask[2], args[2], list[2], planes[2];
			VkDescriptorSet set[2] = {};
			// The clustered slots: per (view, cluster slot) arguments and poses, the kernel's views and slot table.
			GiBuffer cargs[2], clist[2], cviews[2], cslots[2];
			VkDescriptorSet cset[2] = {};
			bool clustered = false;             // this frame's cull drew its clustered slots' clusters
			uint64_t serial = ~0ull;            // the recording that used it
			uint32_t views = 0;                 // > 0: culled this frame, draws may read it
			std::vector<uint32_t> expect[2];    // HE_GPU_CULL_VERIFY: per (view, slot) the CPU's choice when recorded
			uint32_t expectSlots[2] = {}, held[2] = {};
			uint64_t frames = 0, expectFrame[2] = {};
		};
		std::vector<Store> stores;
		std::vector<Slot>  slots;
		std::vector<Layer> layers;
		std::vector<HE::FoliageCullLayer> cull;   // per layer: what planFoliageCull, expectFoliageCounts and FolLayer's sph/pscale are made from
		std::vector<FoliageGpuJob> jobs;
		// The planner's per-call scratch, kept.
		std::vector<Frustum> fr;
		std::vector<uint32_t> mask;
		std::vector<uint64_t> cap;
		CommandBuffer gbDraws;   // the G-buffer's draws, DrawCall::gpuArgs = kFoliageGpuArgs + slot, transform = the parent
		Site site[2];
		// Opaque level meshes with a DAG (HE_FOLIAGE_DAG=0: none): indices (index buffer) and records on the GPU.
		HE::ClusterArena arena;
		GiBuffer cvb, cib, ccb;
		uint32_t cslots = 0;                    // this frame's cluster draw slots per view
		bool active = false;
		uint64_t frame = 0;
	};
	static constexpr int32_t kFoliageGpuArgs = 1 << 30;
	FoliageGpu            m_fol;
	VkDescriptorSetLayout m_folDSL[2] = {};
	VkPipelineLayout      m_folPL     = VK_NULL_HANDLE;
	VkPipeline            m_folCullPipe = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_folCluDSL = VK_NULL_HANDLE;   // foliage_cluster.comp (optional: without it no plant draws clusters)
	VkPipelineLayout      m_folCluPL  = VK_NULL_HANDLE;
	VkPipeline            m_folCluPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_folPool   = VK_NULL_HANDLE;
	// The built-in twins (scene_shadow / ssao_pos / gi_gbuf / taa_velocity compiled with -DHE_FOLIAGE), each the plain
	// pipeline's states, and the reflection pre-pass's (MaterialShaderLibrary::reflPrepassVertexFoliage).
	VkPipeline m_folShadowPipeline = VK_NULL_HANDLE, m_folSsaoPipeline = VK_NULL_HANDLE, m_folGiPipeline = VK_NULL_HANDLE,
	           m_folVelocityPipeline = VK_NULL_HANDLE, m_folReflPipeline = VK_NULL_HANDLE;
	// GPU skinning (step 9, skin.comp): every skinned mesh posed once a frame into a per-frame buffer in the static
	// 32-byte layout; the depth passes draw it through their static pipelines (drawPosedSkins). The scene and velocity
	// passes keep skinned.vert / taa_velocity_skinned.vert.
	struct GpuSkeletalMesh;
	struct SkinGpuVk
	{
		struct Item { uint32_t obj; const GpuSkeletalMesh* mesh; VkDeviceSize outOff; HE::AABB bounds; };
		std::vector<Item>     items;
		VkDescriptorSetLayout dsl  = VK_NULL_HANDLE;
		VkPipelineLayout      pl   = VK_NULL_HANDLE;
		VkPipeline            pipe = VK_NULL_HANDLE;
		VkDescriptorPool      pool[3] = {};   // per frame in flight, reset each frame
		GiBuffer              pal[3], out[3];
		bool                  failed = false;
	};
	SkinGpuVk m_vskin;
	// The skinned casters' own cascades while the GI mask owns the sun (gi_skin_shadow.comp mixes them into it): the rays
	// trace no posed mesh. Made on first use, at the cascades' size.
	struct SkinCsmVk
	{
		VkImage        img = VK_NULL_HANDLE;
		VkDeviceMemory mem = VK_NULL_HANDLE;
		VkImageView    arr = VK_NULL_HANDLE, layer[kCsmCascades] = {};
		VkFramebuffer  fb[kCsmCascades] = {};
		uint32_t       size = 0;
		bool           drawn = false;   // this frame's cascades hold the skinned casters
		VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
		VkPipelineLayout      pl  = VK_NULL_HANDLE;
		VkPipeline            pipe = VK_NULL_HANDLE;
		VkDescriptorPool      pool = VK_NULL_HANDLE;
		VkDescriptorSet       set[3] = {};
		GiBuffer              params[3];
		bool                  failed = false;
	};
	SkinCsmVk m_skinCsm;
	bool ensureSkinCsm();
	void destroySkinCsm();
	void compositeSkinCsm(VkCommandBuffer cmd, uint32_t w, uint32_t h, const glm::vec3& towardLight);
	bool ensureSkinGpu();
	void destroySkinGpu();
	void prepareSkinGpu(VkCommandBuffer cmd);
	// Each posed mesh with `pipe` bound: `push(object, item)` sets its constants (false: skip it), then one indexed draw.
	// `clu`: the site whose cut an object draws (step 14) in `view`, else whole.
	template <class Push> void drawPosedSkins(VkCommandBuffer cmd, VkPipeline pipe, Push&& push, const ClusterSelVk* clu = nullptr,
	                                          uint32_t view = 0);
	bool ensureFoliageCull();
	void destroyFoliageGpu();
	bool foliageGpuPossible();
	bool foliageLayerReady(const FoliageGpuLayer& rec);
	void prepareFoliageGpu(VkCommandBuffer cmd);
	bool encodeFoliageCull(VkCommandBuffer cmd, int site, const std::vector<glm::mat4>& cullViewProj, bool shadow);
	// The camera cull's foliage into an open camera pass: per slot `bind(parent)` (its constants; false: skip), one indirect draw.
	template <class Bind> void drawFoliageCamera(VkCommandBuffer cmd, bool aoOnly, Bind&& bind);
	// Slot s of view v of foliage cull site `site`: its whole-mesh indirect draw, or its clusters' (binds the geometry).
	void drawFoliageSlot(VkCommandBuffer cmd, int site, uint32_t v, uint32_t s);
	bool updateCameraGpuBuckets();
	void cameraPrefixToCpu();
	// The camera ring's indirect draws of every bucket with `pipe` (instance data at binding 1); false: nothing culled.
	bool drawCameraBuckets(VkCommandBuffer cmd, int ring, VkPipeline pipe, bool fullOpacityOnly = false, bool lastCut = false);
	// A ring's cull for the camera with clips {c0, c1} (one view); false: the pass hands the prefix back.
	bool cullCameraRing(VkCommandBuffer cmd, int ring, const glm::mat4& c0, const glm::mat4& c1, const char* what);
	void         destroyGiBuffer(GiBuffer& b);
	HE::GiBlasStore m_giBlas;   // per-mesh BLASes, concatenated (GiBlasStore.h)
	GiBuffer m_giNodeBuf;
	GiBuffer m_giTriBuf;
	// Instance data changes every frame while earlier frames may still be in
	// flight — one buffer per in-flight frame, same ring convention as the
	// bones UBO ring.
	GiBuffer m_giInstanceBuf[3]; // k_maxFramesInFlight (static_assert at use site)
	int      m_giInstanceCount = 0;
	// The landscape's height field for the software shadow kernel (gi_shadow.comp, binding 9). HE_GI_HEIGHTFIELD=0 = off.
	bool ensureGiHeightfield(const GiHeightfield& hf);
	bool uploadHeightPyramid(const HE::GiHeightPyramid& pyr, VkImage& image, VkDeviceMemory& memory, VkImageView& view);
	void retireGiHeightfield();
	VkImage        m_giHfImage = VK_NULL_HANDLE;
	VkDeviceMemory m_giHfMem   = VK_NULL_HANDLE;
	VkImageView    m_giHfView  = VK_NULL_HANDLE;
	uint64_t       m_giHfVersion = 0, m_giHfKey = ~0ull;
	int            m_giHfTopLevel = 0;
	float          m_giHfMaxH = 0.0f;
	bool           m_giHfActive = false;
	bool           m_giShadowSep = false;   // the software shadow kernel walks m_giShadowInstanceBuf (thinned / without chunks)
	GiBuffer       m_giShadowInstanceBuf[3];
	int            m_giShadowInstanceCount = 0;
	struct RetiredHf { VkImage img; VkImageView view; VkDeviceMemory mem; int frames; };
	std::vector<RetiredHf> m_retiredHf;   // replaced height-field images, freed once no frame in flight reads them
	// gi_refl.comp's own copy of the ring above: folded graph-material colour
	// (HE::giInstanceSurface) instead of obj.baseColor, only built/uploaded
	// while m_giReflEnabled. Kept separate from m_giInstanceBuf so enabling
	// reflections never changes what gi_probe.comp bounces (Thema 191 step 11).
	GiBuffer m_giReflInstanceBuf[3];
	// Painted / auto landscapes for gi_refl.comp (HE::GiLandscape, GiLandscape.h): one table entry each, capped at
	// HE::kGiMaxLandscapes, with a weightmap view per entry (the white fallback for an auto entry or one not
	// resident). Only kept current while m_giReflEnabled. Mirrors the kernel's GiLand — 224 bytes, std430. rvtA/
	// rvtB: the volume of a page table (RvtLookup.h) the hit would read; zero, nothing fills them today.
	struct GILandGpu
	{
		glm::mat4 worldToLocal{1.0f};
		glm::vec4 cfg{0.0f};       // xy = 1/size, z = uvTiling, w = layer count (< 0 = auto)
		glm::vec4 layer[4]{};
		glm::vec4 autoWet{0.0f}, autoSlope{0.0f}, autoSnow{0.0f};
		glm::vec4 rvtA{0.0f}, rvtB{0.0f};
	};
	static_assert(sizeof(GILandGpu) == 224, "gi_refl.comp's GiLand is 224 bytes");
	GiBuffer    m_giLandBuf[3];
	VkImageView m_giLandWeightView[4] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };

	// ── Hardware ray tracing (VK_KHR_ray_query in compute) ──────────────────
	// When the device offers VK_KHR_acceleration_structure + VK_KHR_ray_query
	// (+ deferred_host_operations, buffer-device-address), the two GI kernels
	// run as *_hw.comp variants that traverse a real VK acceleration structure
	// instead of the CPU-built BVH SSBOs (same pattern as Metal's m_giHwRt:
	// ray query in compute, NO ray-tracing pipeline). The SW path stays fully
	// functional — every HW step degrades to SW on failure, and
	// HE_GI_FORCE_SW=1 skips HW entirely. The SW SSBOs keep being uploaded
	// either way: the HW kernels still bind them (interface parity; giInsts
	// supplies baseColor, indexed by the ray query's InstanceId — the host
	// keeps TLAS instance order identical to giInsts order).
	bool m_giHwRt         = false; // device features enabled + entry points loaded
	bool m_giHwPipesReady = false; // HW kernel pipelines + descriptor sets built
	// KHR entry points (vkGetDeviceProcAddr; null until createDevice loads them).
	PFN_vkCreateAccelerationStructureKHR           m_pfnCreateAS          = nullptr;
	PFN_vkDestroyAccelerationStructureKHR          m_pfnDestroyAS         = nullptr;
	PFN_vkGetAccelerationStructureBuildSizesKHR    m_pfnGetASBuildSizes   = nullptr;
	PFN_vkCmdBuildAccelerationStructuresKHR        m_pfnCmdBuildAS        = nullptr;
	PFN_vkGetAccelerationStructureDeviceAddressKHR m_pfnGetASAddress      = nullptr;
	PFN_vkGetBufferDeviceAddressKHR                m_pfnGetBufferAddress  = nullptr;
	VkDeviceSize m_giAsScratchAlign = 256; // minAccelerationStructureScratchOffsetAlignment

	struct GiHwBuffer // device-address buffer (AS storage / scratch / build input)
	{
		VkBuffer        buf  = VK_NULL_HANDLE;
		VkDeviceMemory  mem  = VK_NULL_HANDLE;
		VkDeviceSize    size = 0;                 // capacity: >= what was asked for (size classes, see createGiHwBuffer)
		VkDeviceAddress addr = 0;
		VkBufferUsageFlags    usage = 0;          // what the buffer was created with, the pool's key
		VkMemoryPropertyFlags props = 0;
	};
	struct GiHwBlas
	{
		VkAccelerationStructureKHR as = VK_NULL_HANDLE;
		GiHwBuffer      buffer;      // AS backing storage
		VkDeviceAddress address = 0; // for VkAccelerationStructureInstanceKHR
		bool            valid   = false;
	};
	struct GiHwTlas // one per in-flight frame (slot's fence waited before reuse)
	{
		VkAccelerationStructureKHR as = VK_NULL_HANDLE;
		GiHwBuffer buffer;  // AS backing storage
		GiHwBuffer scratch; // build scratch (kept — rebuilt every frame)
	};
	bool     createGiHwBuffer(GiHwBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage,
	                          VkMemoryPropertyFlags props);
	void     destroyGiHwBuffer(GiHwBuffer& b);                // returns a healthy buffer to the pool (m_giHwBufPool)
	void     releaseGiHwBufPool();                            // really frees the pool; the device must be idle
	// Freed BLAS/scratch/input buffers wait here for the next BLAS instead of going back to the driver: a re-stitched
	// landscape creates and frees a handful every few frames and a vkAllocateMemory took 0.3-12 ms (perf capture
	// 2026-10-28). Bounded by kGiHwBufPoolMax bytes; the oldest entries are really freed first.
	std::vector<GiHwBuffer> m_giHwBufPool;
	VkDeviceSize            m_giHwBufPoolBytes = 0;
	void     destroyGiHwBlas(GiHwBlas& b);
	// Creates the BLAS of one mesh from the SW BVH's triangles (`range` = its slice of m_giBlas, leaf order, non-indexed:
	// a hit's primitive index IS the triangle's number inside the slice, which gi_refl_hw.comp relies on) and queues its
	// build (flushGiHwBlasBuilds records it).
	GiHwBlas buildGiHwBlas(const HE::UUID& meshId, const GIBlasRange& range);
	// A BLAS whose build is queued: the AS exists (so its address is known) but is only filled when the frame's
	// command buffer reaches flushGiHwBlasBuilds, ahead of the TLAS build that reads it. Building on a one-time
	// command buffer with a vkQueueWaitIdle per BLAS stalled the CPU on the GPU for every re-stitched terrain chunk.
	struct GiHwBlasPending
	{
		VkAccelerationStructureKHR as = VK_NULL_HANDLE;
		GiHwBuffer      geo, scratch;     // build input and scratch: kept until the build has finished on the GPU
		VkDeviceAddress vertexAddr = 0, indexAddr = 0, scratchAddr = 0;   // indexAddr 0 = non-indexed triangles
		VkDeviceSize    vertexStride = 0;
		uint32_t        maxVertex = 0, primCount = 0;
	};
	struct GiHwBlasTemp { GiHwBuffer geo, scratch; int frames = 0; };   // recorded builds' buffers, freed after the frames in flight
	struct RetiredHwBlas { GiHwBlas blas; int frames = 0; };            // replaced BLAS a frame in flight may still trace
	std::vector<GiHwBlasPending> m_giHwBlasPending;
	std::vector<GiHwBlasTemp>    m_giHwBlasTemp;
	std::vector<RetiredHwBlas>   m_retiredHwBlas;
	void     flushGiHwBlasBuilds(VkCommandBuffer cmd);
	void     createGiHwPipelines();                   // called by createGiPipelines
	bool     buildGiTlas(VkCommandBuffer cmd);        // records this frame's TLAS build
	std::unordered_map<HE::UUID, GiHwBlas> m_giHwBlasCache;
	GiHwTlas m_giTlas[3];        // k_maxFramesInFlight ring
	GiBuffer m_giTlasInstBuf[3]; // host-visible VkAccelerationStructureInstanceKHR array
	std::vector<VkAccelerationStructureInstanceKHR> m_giHwInstancesCpu;
	bool m_giHwInstOk = false;   // this frame's instance array complete + uploaded
	VkDescriptorSetLayout m_giShadowHwDSL = VK_NULL_HANDLE; // SW bindings 0-6 + AS at 7
	VkDescriptorSetLayout m_giProbeHwDSL  = VK_NULL_HANDLE; // SW bindings 0-5 + AS at 7
	VkPipelineLayout m_giShadowHwPL   = VK_NULL_HANDLE;
	VkPipelineLayout m_giProbeHwPL    = VK_NULL_HANDLE;
	VkPipeline       m_giShadowHwPipe = VK_NULL_HANDLE;
	VkPipeline       m_giProbeHwPipe  = VK_NULL_HANDLE;
	VkDescriptorPool m_giHwDescPool   = VK_NULL_HANDLE;
	VkDescriptorSet  m_giShadowHwSet[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
	VkDescriptorSet  m_giProbeHwSet[3]  = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };

	bool     m_giEnabled            = false;
	float    m_giIndirectIntensity  = 1.0f;
	float    m_giLightRadius        = 0.5f;
	int      m_giRaysPerProbe        = 128;
	int      m_giProbeBudgetPerFrame = 256;
	int      m_giShadowRays          = 2;     // sun rays per pixel (GISettings::shadowRays)
	float    m_giShadowHistoryWeight       = 0.9f;  // shadow-mask temporal history weight
	bool     m_giShadowFilter        = true;  // edge-aware a-trous on the mask

	// ── GI reflections (SetGIReflectionSettings) ─────────────────────────────
	// The GL model: one specular ray per prepass pixel against the software
	// BVH, shaded from the sun + local lights + the probe field, blurred, and
	// handed to graph materials through heGIReflFwd (binding 32). Runs with or
	// without the diffuse GI; without it the G-buffer prepass is the only GI
	// pass that executes (updateGiAccel/runGi gate on m_giEnabled ||
	// m_giReflEnabled).
	bool  m_giReflEnabled        = false;
	float m_giReflIntensity      = 1.0f;
	float m_giReflMaxRoughness   = 0.6f;
	float m_giReflMaxDistance    = 200.0f;
	int   m_giReflQuality        = 1;
	bool  m_giReflBlurEnabled    = true;
	bool  m_giReflPipesTried     = false; // one compile attempt per session
	std::string m_giReflWhyNot;           // set when that attempt failed (GIReflectionsInactiveReason)
	bool  m_giReflReady          = false; // m_giReflTex holds this frame's result
	float m_giReflFrameSeed      = 0.0f;
	VkDescriptorSetLayout m_giReflDSL   = VK_NULL_HANDLE; // compute: 3 SSBOs + 4 samplers + storage image + UBO
	VkDescriptorSetLayout m_giReflFsDSL = VK_NULL_HANDLE; // blur/mix: 3 samplers (unused bindings hold valid views)
	VkPipelineLayout m_giReflPL   = VK_NULL_HANDLE; // compute
	VkPipelineLayout m_giReflFsPL = VK_NULL_HANDLE; // blur + mix, vec4 fragment push constant
	VkPipeline m_giReflPipe     = VK_NULL_HANDLE; // compute (gi_refl.comp)
	VkPipeline m_giReflBlurPipe = VK_NULL_HANDLE; // gi_refl_blur.frag
	VkPipeline m_giReflMixPipe  = VK_NULL_HANDLE; // gi_refl_mix.frag
	VkRenderPass m_giReflFsRP = VK_NULL_HANDLE; // RGBA16F → SHADER_READ_ONLY, backs ping/blur/final
	// raw = the trace (storage image, GENERAL); ping/blur = the separable
	// chain's two targets; final = the roughness-mixed result the materials
	// sample. All RGBA16F at the prepass' size (m_giW/m_giH — the GL/D3D gap:
	// the trace runs at the shared GI prepass resolution, resDivUsed = 2).
	GiImage m_giReflRaw, m_giReflPing, m_giReflBlur, m_giReflFinal;
	// Raw ping-pongs every frame between GENERAL (the compute write) and
	// SHADER_READ_ONLY_OPTIMAL (the blur/mix draws' read) — tracked so
	// runGiReflections can transition FROM wherever it actually is, not just
	// assume GENERAL (a missing transition here showed up on the RTX 4070 as
	// vkQueueSubmit() "expects ... GENERAL -- instead ... SHADER_READ_ONLY").
	VkImageLayout m_giReflRawLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	VkFramebuffer m_giReflPingFB = VK_NULL_HANDLE, m_giReflBlurFB = VK_NULL_HANDLE, m_giReflFinalFB = VK_NULL_HANDLE;
	int m_giReflW = 0, m_giReflH = 0;
	VkDescriptorPool m_giReflDescPool = VK_NULL_HANDLE; // own pool (advisor: don't grow the shared GI one)
	VkDescriptorSet  m_giReflSet[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE }; // compute, per in-flight frame
	// The hardware variant: the SW layout + the TLAS at binding 11, its own pool (the SW one has no AS budget).
	VkDescriptorSetLayout m_giReflHwDSL  = VK_NULL_HANDLE;
	VkPipelineLayout      m_giReflHwPL   = VK_NULL_HANDLE;
	VkPipeline            m_giReflHwPipe = VK_NULL_HANDLE;
	VkDescriptorPool      m_giReflHwPool = VK_NULL_HANDLE;
	VkDescriptorSet       m_giReflHwSet[3] = { VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE };
	GiBuffer m_giReflUBO[3]; // GiReflUBOData, per in-flight frame
	// Fullscreen "tables" for the blur/mix chain — FIXED, one set per texture
	// role, rewritten only when ensureGiReflTargets rebuilds the images (not
	// per frame or per a-trous level: only the push-constant stride/floor
	// changes between draws, same shape as D3D12's four SRV tables).
	VkDescriptorSet m_giReflTabRaw = VK_NULL_HANDLE;  // binding0 = raw   (H-pass source, level 0)
	VkDescriptorSet m_giReflTabPing = VK_NULL_HANDLE; // binding0 = ping  (V-pass source, every level)
	VkDescriptorSet m_giReflTabBlur = VK_NULL_HANDLE; // binding0 = blur  (H-pass source, level >= 1)
	VkDescriptorSet m_giReflTabMix = VK_NULL_HANDLE;  // binding0 = raw (sharp), 1 = blur (blurred), 2 = gNorm

	// ── GPU skeletal-mesh skinning ───────────────────────────────────────────
	// Each skeletal mesh uploaded to the GPU gets three vertex buffers:
	//   slot 0 — interleaved pos+norm+uv (32 bytes/vertex, matches scene.vert binding)
	//   slot 1 — bone IDs  (uvec4, 16 bytes/vertex)
	//   slot 2 — bone weights (vec4, 16 bytes/vertex)
	// plus one index buffer. Textures are unused in this initial implementation
	// (scene.frag drives material from the per-draw UBO, not a texture).
	struct GpuSkeletalMesh {
		VkBuffer       vb          = VK_NULL_HANDLE;  // slot 0: interleaved pos+norm+uv
		PoolAlloc      vbAlloc;                       // device-local, see the upload path
		VkBuffer       boneIdVb    = VK_NULL_HANDLE;  // slot 1: uvec4 bone IDs
		PoolAlloc      boneIdAlloc;
		VkBuffer       boneWgtVb   = VK_NULL_HANDLE;  // slot 2: vec4 bone weights
		PoolAlloc      boneWgtAlloc;
		VkBuffer       ib          = VK_NULL_HANDLE;
		PoolAlloc      ibAlloc;
		VkImageView    texView     = VK_NULL_HANDLE;  // base-color texture (set=2)
		VkImage        texImage    = VK_NULL_HANDLE;
		VkDeviceMemory texMem      = VK_NULL_HANDLE;
		VkDescriptorSet albedoSet  = VK_NULL_HANDLE;  // set=2, owned by m_albedoPool
		bool           hasTex      = false;
		int            indexCount  = 0;
		uint32_t       vertexCount = 0;
		HE::AABB       bindBounds;                    // local, bind pose (HE::posedSkinBounds)
	};

	// Two pipelines to match the two render passes (swapchain vs. HDR RGBA16F).
	VkPipeline            m_skinnedPipeline      = VK_NULL_HANDLE; // renderPass = m_renderPass
	VkPipeline            m_skinnedPipelineHDR   = VK_NULL_HANDLE; // renderPass = m_postFxSceneRP
	VkPipelineLayout      m_skinnedPipeLayout    = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_skinnedBonesDSL      = VK_NULL_HANDLE; // set=1: bones UBO
	VkDescriptorPool      m_skinnedDescPool      = VK_NULL_HANDLE;

	// Per-frame bones UBO ring (k_maxFramesInFlight slots).
	// Holds 128 mat4s = 8192 bytes per slot. NOTE: a single-slot design means only
	// one skinned mesh pose renders correctly per frame; later work can move to a
	// dynamic-offset UBO to support multiple skinned meshes per frame.
	VkBuffer              m_boneUBO[2]           = {};
	VkDeviceMemory        m_boneUBOMem[2]        = {};
	void*                 m_boneUBOPtr[2]        = {};
	VkDescriptorSet       m_boneDescSet[2]       = {}; // one set per frame, bound at set=1

	std::unordered_map<HE::UUID, GpuSkeletalMesh> m_skeletalMeshCache;

	void                    createSkinnedPipeline();
	const GpuSkeletalMesh*  resolveSkeletalMesh(const HE::UUID& id);
	void                    destroySkeletalMeshCache();

	// Skinned meshes' velocity (encodeTaaVelocity): taa_velocity_skinned.vert with this frame's palette (the skinned
	// pass's bones-ring slot, set 0) and last frame's (m_prevBoneUBO, set 1), per entity (m_taaPrevSkins). The skinned
	// pass records what it drew (m_skinVelDraws). HE_TAA_SKINVEL=0 leaves them at zero (the witness's control).
	VkPipelineLayout m_skinVelPipeLayout = VK_NULL_HANDLE;
	VkPipeline       m_skinVelPipe       = VK_NULL_HANDLE;   // renderPass = m_taaVelocityRP
	VkBuffer         m_prevBoneUBO[2]    = {};
	VkDeviceMemory   m_prevBoneUBOMem[2] = {};
	void*            m_prevBoneUBOPtr[2] = {};
	VkDescriptorSet  m_prevBoneDescSet[2] = {};
	struct SkinVelDraw { const SkinnedDrawCall* dc; const GpuSkeletalMesh* mesh; uint32_t bonesOffset; };
	std::vector<SkinVelDraw> m_skinVelDraws;
	struct PrevSkin { glm::mat4 transform{ 1.0f }; std::vector<glm::mat4> bones; };
	std::unordered_map<uint32_t, PrevSkin> m_taaPrevSkins, m_taaCurSkins;

	// ── 2D UI canvas rendering ──────────────────────────────────────────────────
	// Draws solid-color quads (UIRenderObject) over the final image.
	// In the game path (no editor viewport) the draw is inline inside the
	// swapchain render pass.  In the editor viewport path a separate render pass
	// with LOAD_OP_LOAD is opened on m_viewportImage after FXAA completes.
	void createUIPipeline();
	// `rp` and `basePipe`: the pass the caller began and the UI pipeline it bound, which a quad with a material
	// leaves and the next plain quad returns to. `restartFB`: the framebuffer of a pass that loads (m_uiViewportRP on
	// the viewport image), which lets the pass be interrupted for a backdrop snapshot; null: no snapshot here.
	void runUIPass(VkCommandBuffer cmd, int width, int height, VkRenderPass rp, VkPipeline basePipe,
	               VkFramebuffer restartFB = VK_NULL_HANDLE);

	// Pipeline that targets the swapchain render pass (m_renderPass, BGRA8/etc.).
	VkPipeline       m_uiPipeline          = VK_NULL_HANDLE;
	// Pipeline that targets the viewport RGBA8 image (m_uiViewportRP).
	VkPipeline       m_uiViewportPipeline  = VK_NULL_HANDLE;
	VkPipelineLayout m_uiPipeLayout        = VK_NULL_HANDLE;
	// Load-preserving render pass for compositing UI onto the viewport image.
	VkRenderPass     m_uiViewportRP        = VK_NULL_HANDLE;
	// Single-frame framebuffer wrapping m_viewportView for the UI viewport pass.
	VkFramebuffer    m_uiViewportFB        = VK_NULL_HANDLE;

	// ── UI font atlases (glyph quads, obj.type == 2) ────────────────────────
	// One R8 VkImage per UIFontCache atlas key (0 = the shared default font),
	// uploaded lazily from the CPU-baked bitmap the first time a glyph quad
	// references the key. Each atlas gets a descriptor set (set=0 binding=0,
	// immutable m_uiFontSampler) that runUIPass binds per glyph run; solid
	// quads keep whatever atlas is bound (the shader ignores it in mode 0).
	struct UIFontAtlas
	{
		VkImage         image  = VK_NULL_HANDLE;
		VkDeviceMemory  memory = VK_NULL_HANDLE;
		VkImageView     view   = VK_NULL_HANDLE;
		VkDescriptorSet set    = VK_NULL_HANDLE;
	};
	VkDescriptorSet uiFontAtlasSet(uint32_t key);   // creates/caches on demand
	void            destroyUIFontAtlases();
	VkDescriptorSetLayout m_uiAtlasDSLayout = VK_NULL_HANDLE;
	VkDescriptorPool      m_uiAtlasDescPool = VK_NULL_HANDLE;
	VkSampler             m_uiFontSampler   = VK_NULL_HANDLE;
	std::unordered_map<uint32_t, UIFontAtlas> m_uiFontAtlases;

	// ── UI quad images (obj.type == 0 with a textureAssetId: Image widget,
	// textured Panel/Border/Button) ────────────────────────────────────────────
	// The counterpart of GL's ResolveUITexture: own cache, keyed like
	// m_graphTexCache ("hi:lo"), uploaded UNORM even when the asset is flagged
	// sRGB (UI colours are sRGB numbers end to end, Thema 107). Each image gets a
	// set in m_uiAtlasDSLayout's shape (same immutable sampler), so ui.frag samples
	// it through uFontAtlas in mode 2 and the pipeline layout stays one set. A miss
	// is cached (set null → the quad draws its tint, as on GL). Own pool with the
	// FREE bit: InvalidateTexture drops entries in processPendingInvalidations.
	VkDescriptorSet resolveUIImageSet(const HE::UUID& id);
	void            destroyUIImage(UIFontAtlas& img);
	void            destroyUIImages();
	VkDescriptorPool m_uiImageDescPool = VK_NULL_HANDLE;
	std::unordered_map<std::string, UIFontAtlas> m_uiImageCache;
	bool m_uiImagePoolWarned = false;

	// ── GPU frame timing (VkQueryPool timestamps) ───────────────────────────
	// GpuPassTimeline::kMaxTimestamps marks per ring slot: the frame's begin and end and one
	// at every GpuPassScope boundary between them. The ring is deeper than
	// k_maxFramesInFlight so the slot reused each frame finished at least one
	// fence-wait ago — its readback (availability-checked, no RESULT_WAIT)
	// never stalls. GetFrameGpuStats therefore reports 1–N frames late,
	// matching the OpenGL backend's async timer ring.
	void gpuTimerInit();                       // after device creation
	void gpuTimerBegin(VkCommandBuffer cmd);   // reap oldest slot + start stamp
	void gpuTimerEnd(VkCommandBuffer cmd);     // end stamp + advance the ring
	static constexpr uint32_t kGpuTimerRing = HE::kGpuTimerRing;
	VkQueryPool m_tsQueryPool = VK_NULL_HANDLE;
	bool        m_tsSupported = false;
	float       m_tsPeriodNs  = 0.0f;               // ns per timestamp tick
	uint64_t    m_tsValidMask = 0;                  // queue timestampValidBits mask
	bool        m_tsPending[kGpuTimerRing] = {};    // slot has unread results
	uint64_t    m_tsFrameIdx  = 0;
	GpuPassTimeline m_tsTimeline[kGpuTimerRing];    // the marks of the frame recorded in that slot
	VkCommandBuffer m_tsCmd = VK_NULL_HANDLE;       // the frame's command buffer while it is timed
	bool            m_tsPassOn = false;             // per-pass marks this frame: a capture or the overlay is on
	// GpuPassScope's two calls (GpuPassScopeT): a mark in the frame's command buffer, a no-op
	// anywhere else (a still, a preview) and when timestamps are unsupported.
	bool gpuPassBegin(const char* name);
	void gpuPassEnd();
	void gpuMark(uint32_t i);
	friend class GpuPassScopeT<VulkanRenderer>;
	using GpuPassScope = GpuPassScopeT<VulkanRenderer>;
	FrameGpuStats m_lastGpuStats;                   // newest reaped GPU time
	// CPU-side per-frame counters (reset in Render, merged by GetFrameGpuStats).
	uint32_t m_statDraws = 0, m_statTris = 0, m_statVisible = 0, m_statTotal = 0;

	// ── World-scale landscape (Thema 326, step 2 part B) ─────────────────────
	// DrawScene asks the application's provider (IRenderer::SetLandscapeProvider) once per scene frame, right after the sky and before its early
	// returns, and has the frame's uploads recorded into the upload batch at once (the runtime counts them as done); the patches are drawn in the
	// scene pass (forward: after the opaque draws; deferred: after the lighting resolve; and on the early returns).
	std::unique_ptr<HE::VulkanLandscape> m_landscape;
	bool                     m_landscapeFailed = false;    // init failed once: not tried again
	bool                     m_landscapeFrameLive = false; // m_landscapeFrame belongs to the scene frame in progress
	HE::LandscapeRenderFrame m_landscapeFrame;
	glm::mat4                m_landscapeViewProj{ 1.0f };  // the matrix the scene rasterises with (kVulkanClipFix, TAA jitter), for the draw
	void landscapeBegin(uint32_t width, uint32_t height);                                       // ask the provider, init on first use, run the uploads
	// The ground in the frame's other passes. landscapePassFrame asks the provider for `clip` (Vulkan clip space) and runs the uploads:
	// outside a render pass. landscapeDepth draws that frame's patches depth-only into the pass open on `cmd`.
	bool landscapeEnsure();                                                                     // the VulkanLandscape exists and is ready
	bool landscapePassFrame(const glm::mat4& clip, HE::LandscapeRenderFrame& frame);
	void landscapeDepth(VkCommandBuffer cmd, VkRenderPass pass, uint32_t width, uint32_t height, const HE::LandscapeRenderFrame& frame,
	                    const glm::mat4& clip, const VkRect2D* area = nullptr);   // area: viewport and scissor (else the whole target)
	std::vector<HE::LandscapeRenderFrame> m_landscapeShadowFrames;                              // one a shadow view of this frame
	void landscapeDraw(VkCommandBuffer cmd, uint32_t width, uint32_t height, bool hdr);         // inside the scene pass
};
