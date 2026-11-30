#include "Backends/AntiLag/AntiLag2.h"

#include <Diagnostics/Logger.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>
#include "ffx_antilag2_dx11.h"
#include "ffx_antilag2_dx12.h"
#endif
#ifdef HE_ANTILAG2_VK
#include <vulkan/vulkan.h>
#ifndef VK_AMD_anti_lag   // headers older than the extension: Vulkan answers "unavailable"
#undef HE_ANTILAG2_VK
#endif
#endif

namespace HE
{
#ifdef _WIN32
namespace
{
// AMD's README, "FSR 3 Frame Generation Support": FSR 3.1.1+ reads this from the swapchain's private data and marks
// the interpolated frames for Anti-Lag 2 itself.
// {5083ae5b-8070-4fca-8ee5-3582dd367d13}
const GUID kIID_IFfxAntiLag2Data = { 0x5083ae5b, 0x8070, 0x4fca, { 0x8e, 0xe5, 0x35, 0x82, 0xdd, 0x36, 0x7d, 0x13 } };
struct FfxAntiLag2Data
{
    AMD::AntiLag2DX12::Context* context;
    bool                        enabled;
};
}
#endif

AntiLag2::~AntiLag2() { shutdown(); }

bool AntiLag2::initD3D12(void* d3d12Device)
{
#ifdef _WIN32
    if (m_api != Api::None || !d3d12Device) return available();
    auto* ctx = new AMD::AntiLag2DX12::Context{};
    if (AMD::AntiLag2DX12::Initialize(ctx, static_cast<ID3D12Device*>(d3d12Device)) != S_OK)
    {
        delete ctx;
        HE_LOG_INFO(RHI, "%s", "AMD Anti-Lag 2 unavailable (D3D12: no AMD driver interface)");
        return false;
    }
    m_ctx = ctx;
    m_api = Api::D3D12;
    HE_LOG_INFO(RHI, "%s", "AMD Anti-Lag 2 available (D3D12)");
    return true;
#else
    (void)d3d12Device;
    return false;
#endif
}

bool AntiLag2::initD3D11()
{
#ifdef _WIN32
    if (m_api != Api::None) return available();
    auto* ctx = new AMD::AntiLag2DX11::Context{};
    if (AMD::AntiLag2DX11::Initialize(ctx) != S_OK)
    {
        delete ctx;
        HE_LOG_INFO(RHI, "%s", "AMD Anti-Lag 2 unavailable (D3D11: no AMD driver extension)");
        return false;
    }
    m_ctx = ctx;
    m_api = Api::D3D11;
    HE_LOG_INFO(RHI, "%s", "AMD Anti-Lag 2 available (D3D11)");
    return true;
#else
    return false;
#endif
}

bool AntiLag2::initVulkan(void* vkDevice, void* pfnAntiLagUpdate)
{
#ifdef HE_ANTILAG2_VK
    if (m_api != Api::None || !vkDevice || !pfnAntiLagUpdate) return available();
    m_vkDevice = vkDevice;
    m_vkUpdate = pfnAntiLagUpdate;
    m_api = Api::Vulkan;
    HE_LOG_INFO(RHI, "%s", "AMD Anti-Lag 2 available (Vulkan, VK_AMD_anti_lag)");
    return true;
#else
    (void)vkDevice; (void)pfnAntiLagUpdate;
    return false;
#endif
}

void AntiLag2::shutdown()
{
#ifdef _WIN32
    if (m_api == Api::D3D12)
    {
        auto* ctx = static_cast<AMD::AntiLag2DX12::Context*>(m_ctx);
        AMD::AntiLag2DX12::DeInitialize(ctx);
        delete ctx;
    }
    else if (m_api == Api::D3D11)
    {
        auto* ctx = static_cast<AMD::AntiLag2DX11::Context*>(m_ctx);
        AMD::AntiLag2DX11::DeInitialize(ctx);
        delete ctx;
    }
#endif
#ifdef HE_ANTILAG2_VK
    if (m_api == Api::Vulkan && m_enabled)
    {
        // Leave the driver in its own control, not ours, before the device goes.
        VkAntiLagDataAMD d{ VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD };
        d.mode = VK_ANTI_LAG_MODE_OFF_AMD;
        reinterpret_cast<PFN_vkAntiLagUpdateAMD>(m_vkUpdate)(static_cast<VkDevice>(m_vkDevice), &d);
    }
#endif
    m_ctx = m_vkDevice = m_vkUpdate = nullptr;
    m_api = Api::None;
}

void AntiLag2::inputPoint()
{
    ++m_frame;
    if (m_api != Api::None && m_enabled != m_logged)
    {
        m_logged = m_enabled;
        HE_LOG_INFO(RHI, "AMD Anti-Lag 2 %s", m_enabled ? "on" : "off");
    }
#ifdef _WIN32
    // AMD's Update: the state only when it changed, then the delay (a no-op while disabled). A failure is said once.
    long hr = 0;
    if (m_api == Api::D3D12) hr = AMD::AntiLag2DX12::Update(static_cast<AMD::AntiLag2DX12::Context*>(m_ctx), m_enabled, 0);
    else if (m_api == Api::D3D11) hr = AMD::AntiLag2DX11::Update(static_cast<AMD::AntiLag2DX11::Context*>(m_ctx), m_enabled, 0);
    if (hr != 0 && !m_failLogged)
    {
        m_failLogged = true;
        HE_LOG_WARN(RHI, "AMD Anti-Lag 2: Update failed (0x%08lx)", static_cast<unsigned long>(hr));
    }
#endif
#ifdef HE_ANTILAG2_VK
    if (m_api == Api::Vulkan)
    {
        VkAntiLagPresentationInfoAMD p{ VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD };
        p.stage = VK_ANTI_LAG_STAGE_INPUT_AMD;
        p.frameIndex = m_frame;
        VkAntiLagDataAMD d{ VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD };
        d.mode = m_enabled ? VK_ANTI_LAG_MODE_ON_AMD : VK_ANTI_LAG_MODE_OFF_AMD;
        d.pPresentationInfo = m_enabled ? &p : nullptr;
        reinterpret_cast<PFN_vkAntiLagUpdateAMD>(m_vkUpdate)(static_cast<VkDevice>(m_vkDevice), &d);
    }
#endif
}

void AntiLag2::presentPoint()
{
#ifdef HE_ANTILAG2_VK
    if (m_api == Api::Vulkan && m_enabled)
    {
        VkAntiLagPresentationInfoAMD p{ VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD };
        p.stage = VK_ANTI_LAG_STAGE_PRESENT_AMD;
        p.frameIndex = m_frame;
        VkAntiLagDataAMD d{ VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD };
        d.mode = VK_ANTI_LAG_MODE_ON_AMD;
        d.pPresentationInfo = &p;
        reinterpret_cast<PFN_vkAntiLagUpdateAMD>(m_vkUpdate)(static_cast<VkDevice>(m_vkDevice), &d);
    }
#endif
}

void AntiLag2::markEndOfFrameRendering()
{
#ifdef _WIN32
    if (m_api == Api::D3D12 && m_enabled)
        AMD::AntiLag2DX12::MarkEndOfFrameRendering(static_cast<AMD::AntiLag2DX12::Context*>(m_ctx));
#endif
}

void AntiLag2::tagSwapchainForFsrFg(void* dxgiSwapchain)
{
#ifdef _WIN32
    if (m_api != Api::D3D12 || !dxgiSwapchain) return;
    FfxAntiLag2Data data{ static_cast<AMD::AntiLag2DX12::Context*>(m_ctx), m_enabled };
    static_cast<IDXGISwapChain*>(dxgiSwapchain)->SetPrivateData(kIID_IFfxAntiLag2Data, sizeof(data), &data);
#else
    (void)dxgiSwapchain;
#endif
}
}
