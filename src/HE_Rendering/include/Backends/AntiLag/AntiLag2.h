#pragma once

#include <cstdint>

namespace HE
{
// AMD Anti-Lag 2 (Hive topic 356, step 14): the driver delays the frame's start so input is read as late as possible.
// D3D12 / D3D11 through AMD's header-only SDK (vendor/amd-antilag2: it asks the AMD driver for its interface), Vulkan
// through the device extension VK_AMD_anti_lag. On any GPU or driver without it every init answers false and every
// call below does nothing. One per renderer (one device); handles are opaque so renderer headers stay API-free.
class AntiLag2
{
public:
    AntiLag2() = default;
    ~AntiLag2();
    AntiLag2(const AntiLag2&) = delete;
    AntiLag2& operator=(const AntiLag2&) = delete;

    bool initD3D12(void* d3d12Device);   // ID3D12Device*
    bool initD3D11();                    // the D3D11 driver extension needs no device
    // VkDevice made WITH VK_AMD_anti_lag and VkPhysicalDeviceAntiLagFeaturesAMD::antiLag, and its vkAntiLagUpdateAMD.
    bool initVulkan(void* vkDevice, void* pfnAntiLagUpdate);
    void shutdown();   // before the device goes

    bool available() const { return m_api != Api::None; }
    void setEnabled(bool on) { m_enabled = on; }       // the player's low-latency mode (SetLowLatencyMode >= 1)
    bool active() const { return m_enabled && available(); }

    // Just before the frame polls input (IRenderer::LatencyInputPoint, Application's loop): the driver's sleep.
    void inputPoint();
    // Vulkan: right before vkQueuePresentKHR, with the same frame as the last inputPoint.
    void presentPoint();
    // D3D12 with FSR frame generation: after the frame's rendering is submitted, before Present ...
    void markEndOfFrameRendering();
    // ... and every frame on the swapchain FFX's frame generation presents through, so FSR 3.1.1+ marks the
    // interpolated frames itself (AMD's README: IID_IFfxAntiLag2Data private data).
    void tagSwapchainForFsrFg(void* dxgiSwapchain);

private:
    enum class Api { None, D3D11, D3D12, Vulkan };
    Api      m_api = Api::None;
    bool     m_enabled = false;
    bool     m_logged = false, m_failLogged = false;   // the last state logged; an Update failure said once
    void*    m_ctx = nullptr;        // AMD::AntiLag2DX12::Context* / AntiLag2DX11::Context*
    void*    m_vkDevice = nullptr;
    void*    m_vkUpdate = nullptr;   // PFN_vkAntiLagUpdateAMD
    uint64_t m_frame = 0;            // Vulkan's frame index, shared by the input and present stage
};
}
