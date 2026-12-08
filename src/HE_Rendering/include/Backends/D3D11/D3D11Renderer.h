#pragma once
#include <cstdint>
#include <Renderer/IRenderer.h>

struct D3D11RendererImpl;

class D3D11Renderer : public IRenderer
{
public:
    D3D11Renderer();
    ~D3D11Renderer();
    void Initialize(HE::Window* window) override;
    void Shutdown()                      override;
    void Render()                        override;
    Capabilities GetCapabilities() const override;

    void* CreateImGuiTexture(const void* rgba8Pixels, int width, int height) override;
    void  DestroyImGuiTexture(void* handle) override;

    // Native handle accessors
    // Cast to ID3D11Device* / ID3D11DeviceContext* at the call site.
    void* GetDevice()  const;
    void* GetContext() const;
    void  SetVSync(bool enabled) override;

    // Offscreen viewport (editor scene view)
    void  SetViewportSize(uint32_t width, uint32_t height) override;
    void* GetViewportTexture() override; // returns ID3D11ShaderResourceView*
    bool  CaptureViewport(std::vector<uint8_t>& rgba,
                          uint32_t& width, uint32_t& height) override;
    // One still from another camera (MCP scene_screenshot), the Metal/GL
    // contract: the live viewport pair is set aside, one viewport frame is drawn
    // into a fresh pair at the requested size and read back, nothing is presented.
    bool  RenderSceneImage(const EditorCameraOverride& camera, uint32_t width, uint32_t height,
                           std::vector<uint8_t>& rgba) override;
    // The frame's own UI pass into a width x height RGBA8 target, read back (MCP widget_screenshot); IRenderer.h.
    bool  RenderUIImage(const std::vector<UIRenderObject>& uiObjects, uint32_t width, uint32_t height,
                        const glm::vec4& clear, std::vector<uint8_t>& rgba) override;
    // Runtime Virtual Texture page pool (Thema 333); RenderSceneImage fills a slice when the camera says so.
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
    // One page through the lean page pass (RenderSceneImage routes camera.rvtSlot >= 0 here).
    bool  RenderRvtPage(const EditorCameraOverride& camera, uint32_t px);
    // Once per real frame (Render()): ages pages, harvests finished BC7 encodes/readbacks of pages gone cold, starts new
    // readbacks for pages that have stood still, re-uploads page tables whose entries changed temperature (Thema 333 step 9).
    void  UpdateRvtCold();
    // An arbitrary world into a per-slot offscreen target (Class Editor, Mesh
    // viewer, secondary Scene viewports) — the GL/Metal contract in IRenderer.h.
    // Returns the target's ID3D11ShaderResourceView*.
    void* RenderWorldPreview(ContentManager& cm, HorizonWorld& world,
                             uint32_t width, uint32_t height,
                             const EditorCameraOverride& camera,
                             const glm::vec3& origin = glm::vec3(0.0f),
                             const WorldPreviewEnv& env = {},
                             glm::mat4* outViewProj = nullptr,
                             uint32_t slot = 0) override;
    // The packaged game: Render() runs the viewport frame at the back buffer's
    // size and copies its result into the back buffer (docs/spielpfad-postfx-
    // parity-analyse-2026-10-03.md, Weg a).
    void  SetSwapchainPostProcessing(bool enabled) override;

    // [blind] added D3D11 sky+IBL+debuglines parity
    void SetDebugLines(const std::vector<DebugLine>& lines) override;
    void SetMoonTexture(const void* rgba8Pixels, int width, int height) override;
    void SetQualitySettings(const QualitySettings& s) override;
    void SetSSAOSettings(const SSAOSettings& settings) override;
    void SetBloomSettings(const BloomSettings& settings) override;
    void SetMotionBlurSettings(const MotionBlurSettings& settings) override;
    void SetAntiAliasingSettings(const AntiAliasingSettings& settings) override;
    void SetLowLatencyMode(int mode) override;   // AMD Anti-Lag 2 on / off (D3D11 has no Reflex)
    // Software ray-traced DDGI (CPU BVH + CS 5.0) — mirrors the GL 4.3/Vulkan port.
    void SetGISettings(const GISettings& settings) override;
    // Forward screen-space reflections (docs/ssr-cross-backend-plan.md checkpoint C).
    // Post-chain only: the trace reads the previous frame's HDR colour, which the
    // editor viewport and the packaged game (SetSwapchainPostProcessing) have and
    // the direct swapchain fallback does not.
    void SetSSRSettings(const SSRSettings& settings) override;
    // GI reflections (Thema 191 step 2): ray-traced specular off the same
    // software BVH diffuse GI uses, mirrors D3D12/GL. Reaches the image
    // through graph materials only (heGIReflFwd, t32) — the built-in PBR
    // shader has no stage for it yet.
    void SetGIReflectionSettings(const GIReflectionSettings& settings) override;
    // Cascaded shadow maps (project ShadowSettings) + the per-cascade debug
    // tint — the same contract GL and Metal honour.
    void SetShadowSettings(const ShadowSettings& settings) override;
    void SetShadowDebug(bool on) override;

    // Editor material/mesh hot-reload: drop the cached override-material texture / mesh
    // GPU state so the next frame re-resolves it from the ContentManager (mirrors GL/Metal).
    void InvalidateMaterial(const HE::UUID& materialId) override;
    void InvalidateMesh(const HE::UUID& meshId) override;
    // Build node-graph material shaders ahead of their first draw (queued, drained at
    // the top of the next DrawScene so the build lands on the render thread with the
    // material resources up) — mirrors GL/Metal; cache hits are free.
    void WarmupMaterials(const std::vector<HE::UUID>& materialIds) override;
    bool SupportsTessellation() const override;
    // The 3D clouds need the full cross-compiled sky and its clouds-over-geometry pixel shader; the reduced
    // fallback sky has neither, so there the sky dome is all that is drawn.
    bool Supports3DClouds() const override;
    // Editor texture hot-reload: drop a graph project texture (heTexP slot) so the
    // next material draw re-uploads it.
    void InvalidateTexture(const HE::UUID& textureId) override;

    // Whole-frame D3D11 timestamp timing (double-buffered ring, never stalls)
    // + this frame's CPU draw/triangle/visibility counters.
    FrameGpuStats GetFrameGpuStats() const override;

    // View mode (IRenderer::SetViewMode) as the two questions the passes ask.
    // Wireframe is drawn unlit — shaded edges say nothing a flat edge does not,
    // and the flat one reads far better against the sky. Mirrors GL/Metal.
    bool  UnlitViewActive() const
    {
        return m_viewMode == HE::ViewMode::Unlit || m_viewMode == HE::ViewMode::Wireframe || m_viewMode == HE::ViewMode::RvtDebug;
    }
    bool  WireframeViewActive() const { return m_viewMode == HE::ViewMode::Wireframe; }

private:
    // Extract → cull → sort → RenderGraph → replay into the currently bound targets.
    void DrawScene(int width, int height);
    // The offscreen viewport frame: scene into HDR (or straight into the viewport
    // target), bloom, tonemap, AA resolve, UI canvas — everything up to the
    // viewport texture ImGui samples, nothing of the swapchain. Shared by Render()
    // and RenderSceneImage(); the caller has already made sure the viewport pair
    // exists.
    void DrawViewportFrame();

    D3D11RendererImpl* m_impl = nullptr;
};
