#pragma once
#include <cstdint>
#include <Renderer/IRenderer.h>

struct D3D12RendererImpl;

class D3D12Renderer : public IRenderer
{
public:
    // Frames in flight: swapchain buffer count AND the depth of the per-frame
    // allocator/fence ring (k_frameCount in the .cpp is defined from this).
    // Render() only waits for the fence of the slot it is about to reuse, so up
    // to this many frames can still be executing on the GPU. Anything that keeps
    // its own per-frame ring on our queue without a fence of its own (ImGui's DX12
    // backend: upload-heap VB/IB picked by FrameIndex % NumFramesInFlight) must be
    // sized from this constant; a smaller ring gets overwritten while the GPU is
    // still reading it (Thema 97: UI flicker on fast mouse moves).
    static constexpr uint32_t kFramesInFlight = 3;

    D3D12Renderer();
    ~D3D12Renderer();
    void Initialize(HE::Window* window) override;
    void Shutdown()                      override;
    void Render()                        override;
    Capabilities GetCapabilities() const override;

    // Native handle accessors — void* so D3D12 headers stay out of this header.
    // Cast to ID3D12Device* / ID3D12CommandQueue* at the call site.
    void* GetDevice()       const;
    void* GetCommandQueue() const;
    void  SetVSync(bool enabled) override;

    // Offscreen viewport (editor scene view)
    void  SetViewportSize(uint32_t width, uint32_t height) override;
    // GetViewportTexture() is inherited from IRenderer and returns m_viewportImGuiHandle.
    bool  CaptureViewport(std::vector<uint8_t>& rgba,
                          uint32_t& width, uint32_t& height) override;
    // One still from another camera (MCP scene_screenshot), the Metal/GL/D3D11
    // contract: the live viewport set is set aside, one viewport frame is recorded
    // into a fresh set at the requested size, executed and read back; nothing is
    // presented and the live set comes back untouched.
    bool  RenderSceneImage(const EditorCameraOverride& camera, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& rgba) override;
    // The game frame's UI pass into an offscreen target, read back (MCP widget_screenshot; contract in IRenderer.h).
    bool  RenderUIImage(const std::vector<UIRenderObject>& uiObjects,
                        uint32_t width, uint32_t height,
                        const glm::vec4& clear, std::vector<uint8_t>& rgba) override;
    // Runtime Virtual Texture (Thema 333, docs/rvt-design-2026-11-04.md): the page pool, one page table per consumer
    // material, the per-landscape material swap. A page is RenderSceneImage's frame (raw output) copied into a pool slice.
    bool  CreateRvtPool(uint32_t slots, uint32_t pagePx) override;
    void  DestroyRvtPool() override;
    bool  ReadbackRvtSlot(int layer, uint32_t slot, std::vector<uint8_t>& rgba) override;
    // HE_RVT_PACK (Thema 333 step 10): the hot pool's normal/surface layers hold two channels, not four. 0xFu once
    // CreateRvtPool never set it (A/B switch HE_RVT_PACK=0, or before the pool exists).
    uint32_t RvtLayerChannels(int layer) const override;
    bool  SetRvtPageTable(const HE::UUID& consumerMaterial, const std::vector<std::vector<uint32_t>>& mips) override;
    bool  ReadbackRvtPageTable(const HE::UUID& consumerMaterial, std::vector<std::vector<uint32_t>>& mips) override;
    void  SetRvtLandscape(uint32_t terrainEntity, const HE::UUID& landscapeMaterial, const HE::UUID& consumerMaterial) override;
    void  SetRvtNearChunks(uint32_t terrainEntity, const std::vector<uint32_t>& chunkEntities) override;
    void  SetRvtNearMaterial(uint32_t terrainEntity, const HE::UUID& wholeMaterial) override;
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
    // Once per real frame (Render()): ages pages, harvests finished BC7 encodes, synchronously reads back and re-encodes
    // pages that have stood still (rate-limited: each one is a full GPU flush on this backend), re-uploads page tables
    // whose entries changed temperature (Thema 333 step 9).
    void  UpdateRvtCold();
    // An arbitrary world into a per-slot offscreen target (Class Editor, Mesh
    // viewer, secondary Scene viewports) — the GL/Metal contract in IRenderer.h,
    // recorded into its own command list and waited for. Returns the ImGui SRV
    // handle the editor's registrar built for the slot (null without one).
    void* RenderWorldPreview(ContentManager& cm, HorizonWorld& world,
                             uint32_t width, uint32_t height,
                             const EditorCameraOverride& camera,
                             const glm::vec3& origin = glm::vec3(0.0f),
                             const WorldPreviewEnv& env = {},
                             glm::mat4* outViewProj = nullptr,
                             uint32_t slot = 0) override;
    // Returns ID3D12Resource* for the viewport color RT (or nullptr if not allocated).
    // The editor allocates an SRV in its ImGui heap and calls SetViewportImGuiHandle.
    void* GetViewportD3DResource() const;
    // The packaged game: Render() runs the viewport frame at the back buffer's
    // size and copies its result into the back buffer (docs/spielpfad-postfx-
    // parity-analyse-2026-10-03.md, Weg a).
    void  SetSwapchainPostProcessing(bool enabled) override;
    // True when SetViewportSize changed the RT size since the last call to
    // ClearViewportResourceChanged(). The editor checks this to re-register the SRV.
    bool  HasViewportResourceChanged() const;
    void  ClearViewportResourceChanged();

    void SetDebugLines(const std::vector<DebugLine>& lines) override;
    void SetMoonTexture(const void* rgba8Pixels, int width, int height) override;
    void SetQualitySettings(const QualitySettings& s) override;
    void SetSSAOSettings(const SSAOSettings& settings) override;
    void SetBloomSettings(const BloomSettings& settings) override;
    void SetMotionBlurSettings(const MotionBlurSettings& settings) override;
    void SetAntiAliasingSettings(const AntiAliasingSettings& settings) override;
    void SetFrameGeneration(int multiplier) override;
    void SetLowLatencyMode(int mode) override;
    // Ray-traced DDGI (software BVH + CS 5.0 compute) — pushed every frame by
    // the editor prefs / packaged game, mirroring the Metal/GL/D3D11 backends.
    void SetGISettings(const GISettings& settings) override;
    // Ray-traced GI reflections (docs/gi-reflections-cross-backend-plan-2026-10-20.md):
    // the GL model on the same software BVH. Graph materials (heLitP) read the
    // result through heGIReflFwd (t32); the built-in scene shader has no stage
    // for it yet.
    void SetGIReflectionSettings(const GIReflectionSettings& settings) override;
    // Forward screen-space reflections (docs/ssr-cross-backend-plan.md checkpoint D).
    // Post-chain only: the trace reads the previous frame's HDR colour, which the
    // editor viewport and the packaged game (SetSwapchainPostProcessing) have and
    // the direct swapchain fallback does not.
    void SetSSRSettings(const SSRSettings& settings) override;
    // Cascaded shadow maps (project ShadowSettings) + the per-cascade debug
    // tint — the same contract GL, Metal and D3D11 honour.
    void SetShadowSettings(const ShadowSettings& settings) override;
    void SetShadowDebug(bool on) override;

    // Editor material/mesh hot-reload: drop the cached override-material texture / mesh
    // GPU state so the next frame re-resolves it from the ContentManager (mirrors GL/Metal).
    void InvalidateMaterial(const HE::UUID& materialId) override;
    void InvalidateMesh(const HE::UUID& meshId) override;
    // Build node-graph material PSOs ahead of their first draw (queued, drained at the
    // top of the next DrawScene: render thread, material resources up, and the frame's
    // HDR/LDR target already decided) — mirrors GL/Metal; cache hits are free.
    void WarmupMaterials(const std::vector<HE::UUID>& materialIds) override;
    bool SupportsTessellation() const override;
    // The 3D clouds need the full cross-compiled sky and the clouds-over-geometry pipeline; without them the
    // sky dome is all that is drawn.
    bool Supports3DClouds() const override;
    // Editor texture hot-reload: drop a graph project texture (heTexP slot) so the
    // next material draw re-uploads it.
    void InvalidateTexture(const HE::UUID& textureId) override;

    // Whole-frame GPU time from a per-frame-in-flight timestamp query pair
    // (read back k_frameCount frames late so it never stalls) + CPU counters.
    FrameGpuStats GetFrameGpuStats() const override;

    // ImGui editor textures (content-browser icons + logo). Uploads the RGBA8
    // pixels to a GPU texture, then hands the resource to the editor-installed
    // registrar (m_imguiTexRegistrar) which builds the ImGui SRV. Returns the
    // ImTextureID-compatible handle, or nullptr if no registrar is installed.
    void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height) override;
    void  DestroyImGuiTexture(void* handle) override;

    // View mode (IRenderer::SetViewMode) as the two questions the passes ask.
    // Wireframe is drawn unlit — shaded edges say nothing a flat edge does not,
    // and the flat one reads far better against the sky. Mirrors GL/Metal/D3D11.
    bool  UnlitViewActive() const
    {
        return m_viewMode == HE::ViewMode::Unlit || m_viewMode == HE::ViewMode::Wireframe || m_viewMode == HE::ViewMode::RvtDebug;
    }
    bool  WireframeViewActive() const { return m_viewMode == HE::ViewMode::Wireframe; }

private:
    // A still's set (RenderSceneImage): the live viewport set aside and a fresh one built, then given back (see the .cpp).
    void  rvtStillEnter(uint32_t w, uint32_t h);
    void  rvtStillLeave();
    // Extract → cull → sort → RenderGraph → replay into the bound command list.
    void DrawScene(void* cmdList, int width, int height);
    // The offscreen viewport frame, recorded into the open m_impl->cmdList: scene
    // into HDR (or straight into the viewport RT), PostFX chain, UI canvas, and
    // the viewport RT left in PIXEL_SHADER_RESOURCE — everything up to the texture
    // ImGui samples, nothing of the swapchain. Shared by Render() and
    // RenderSceneImage(); the caller has already made sure the viewport set exists
    // and the command list is reset.
    void DrawViewportFrame();

    D3D12RendererImpl* m_impl = nullptr;
};
