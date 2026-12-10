#pragma once
// Intel XeSS Frame Generation + Xe Low Latency on D3D12 (docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md, step 19).
// libxess_fg.dll and libxell.dll (cmake/HeXess.cmake) are loaded at run time beside the engine module, like libxess.dll.
// XeSS-FG is a proxy swapchain: the first frame that wants it replaces the game's swapchain (once per run, FSR's pattern),
// and it generates inside Present. It requires XeLL (Intel: no other latency reduction beside it), so while its swapchain
// is in place the renderer leaves NVIDIA Reflex off and XeLL sleeps and marks the frames, with the same frame id as the
// present id. On a non-Intel GPU it generates one frame per rendered one. HE_XESS_FG=0 keeps it off.
// XeLL also runs on its own, without frame generation, as the player's low-latency switch (SetLowLatencyMode >= 1) next to
// NVIDIA Reflex and AMD Anti-Lag 2 — on an Intel GPU only (Intel: standalone XeLL is not supported on other vendors), and
// on D3D12 only (the XeSS SDK has no XeLL for Vulkan or D3D11).
#include <glm/glm.hpp>
#include <cstdint>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct IDXGISwapChain3;

namespace HE
{
class XessFg
{
public:
    static XessFg& instance();

    // After the device: loads both DLLs, makes the XeLL and XeSS-FG contexts and connects them; decides available().
    // `intelGpu`: the adapter is Intel's, so XeLL may also run without frame generation (lowLatencyAvailable()).
    bool init(ID3D12Device* device, bool intelGpu);
    bool available() const { return m_fg != nullptr; }
    // Standalone XeLL: the player's low-latency switch (Intel GPU). While XeSS-FG is on XeLL stays on whatever it says.
    bool lowLatencyAvailable() const { return m_xell != nullptr && m_intel; }
    void setLowLatency(bool on);
    bool lowLatencyActive() const { return m_lowLatency; }   // XeLL sleeps (standalone or for frame generation)
    int  maxMultiplier() const { return m_max; }   // frames shown per rendered one (1 + generated)

    // The window's swapchain replaced by XeSS-FG's proxy (`*swapchain` is released first: one swapchain per window). On
    // failure a plain swapchain for the same window again. True once the proxy is in place.
    bool replaceSwapchain(IDXGISwapChain3** swapchain, ID3D12CommandQueue* queue);
    bool swapchainReplaced() const { return m_replaced; }

    // Per frame while the proxy is in place or standalone XeLL is on. XeLL: sleep at the frame's start, then the markers;
    // the same id for the tags, the constants and setPresentId (before Present). inputPoint (IRenderer::LatencyInputPoint,
    // right before the frame polls input) starts the frame there (sleep + SimulationStart); beginFrame does that only if
    // inputPoint did not.
    enum class Marker { SimulationStart, SimulationEnd, RenderSubmitStart, RenderSubmitEnd, PresentStart, PresentEnd };
    void inputPoint(uint32_t frameId);
    void beginFrame(uint32_t frameId);
    void marker(uint32_t frameId, Marker m);
    struct Image { ID3D12Resource* resource = nullptr; uint32_t state = 0, width = 0, height = 0; };
    struct Frame
    {
        ID3D12GraphicsCommandList* cmd = nullptr;
        uint32_t  frameId = 0;
        Image     depth, motion, hudless, ui;   // hudless / ui optional (back-buffer size, its format)
        glm::mat4 view{ 1.0f }, proj{ 1.0f };   // unjittered, the engine's (column-vector) matrices
        glm::vec2 jitter{ 0.0f };               // input pixels
        glm::vec2 mvecScale{ 1.0f };            // the velocity image -> pixels back to the previous frame
        float     frameMs = 0.0f;
        bool      reset = false;
    };
    bool tag(const Frame& f);
    // On / off (XeLL low latency goes on with it and stays on), and how many generated frames per rendered one.
    bool setEnabled(bool on, int multiplier);
    bool enabled() const { return m_enabled; }
    void setPresentId(uint32_t frameId);
    struct PresentStatus { uint32_t framesPresented = 0; int result = 0; bool enabled = false; };
    bool lastPresent(PresentStatus& s);

    // After the proxy swapchain (and every reference to it) is gone, the GPU idle: XeSS-FG, then XeLL.
    void shutdown();

private:
    XessFg() = default;
    bool latencyOn() const { return m_xell && (m_replaced || m_lowLatency); }   // markers / sleep this frame
    void startFrame(uint32_t frameId);
    void* m_fgModule = nullptr;
    void* m_xellModule = nullptr;
    void* m_fns = nullptr;
    void* m_fg = nullptr;     // xefg_swapchain_handle_t
    void* m_xell = nullptr;   // xell_context_handle_t
    bool  m_tried = false, m_replaced = false, m_enabled = false, m_lowLatency = false;
    bool  m_intel = false, m_inputFrame = false;
    int   m_max = 1, m_multiplier = 0;
};
} // namespace HE
