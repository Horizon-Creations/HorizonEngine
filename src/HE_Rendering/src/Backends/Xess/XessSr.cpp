#include "Backends/Xess/XessSr.h"
// Intel XeSS Super Resolution through libxess.dll, loaded at run time (XessSr.h). The SDK's headers give the types; every
// call goes through a pointer from GetProcAddress, so the build never links libxess.lib.
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <type_traits>

#ifdef HE_HAVE_XESS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <vulkan/vulkan.h>
#include <xess/xess.h>
#include <xess/xess_d3d12.h>
#include <xess/xess_vk.h>
#endif

namespace HE
{
XessSr& XessSr::instance()
{
    static XessSr s;
    return s;
}

#ifdef HE_HAVE_XESS
namespace
{
struct Fns
{
    decltype(&xessGetVersion)               getVersion = nullptr;
    decltype(&xessDestroyContext)           destroyContext = nullptr;
    decltype(&xessSetVelocityScale)         setVelocityScale = nullptr;
    decltype(&xessSetJitterScale)           setJitterScale = nullptr;
    decltype(&xessSetLoggingCallback)       setLoggingCallback = nullptr;
    decltype(&xessD3D12CreateContext)       d3d12CreateContext = nullptr;
    decltype(&xessD3D12Init)                d3d12Init = nullptr;
    decltype(&xessD3D12Execute)             d3d12Execute = nullptr;
    decltype(&xessVKGetRequiredInstanceExtensions) vkInstanceExtensions = nullptr;
    decltype(&xessVKGetRequiredDeviceExtensions)   vkDeviceExtensions = nullptr;
    decltype(&xessVKGetRequiredDeviceFeatures)     vkDeviceFeatures = nullptr;
    decltype(&xessVKCreateContext)          vkCreateContext = nullptr;
    decltype(&xessVKInit)                   vkInit = nullptr;
    decltype(&xessVKExecute)                vkExecute = nullptr;
};
Fns& fns(void* p) { return *static_cast<Fns*>(p); }

const char* resultName(xess_result_t r)
{
    switch (r)
    {
        case XESS_RESULT_SUCCESS:                   return "success";
        case XESS_RESULT_WARNING_OLD_DRIVER:        return "old driver";
        case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE:  return "unsupported device";
        case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER:  return "unsupported driver";
        case XESS_RESULT_ERROR_UNINITIALIZED:       return "uninitialized";
        case XESS_RESULT_ERROR_INVALID_ARGUMENT:    return "invalid argument";
        case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY:return "device out of memory";
        case XESS_RESULT_ERROR_DEVICE:              return "device error";
        case XESS_RESULT_ERROR_NOT_IMPLEMENTED:     return "not implemented";
        case XESS_RESULT_ERROR_INVALID_CONTEXT:     return "invalid context";
        case XESS_RESULT_ERROR_UNSUPPORTED:         return "unsupported";
        case XESS_RESULT_ERROR_CANT_LOAD_LIBRARY:   return "cannot load library";
        case XESS_RESULT_ERROR_WRONG_CALL_ORDER:    return "wrong call order";
        default:                                    return "error";
    }
}

void onLog(const char* message, xess_logging_level_t level)
{
    if (level >= XESS_LOGGING_LEVEL_ERROR)        HE_LOG_ERROR(RHI, "XeSS: %s", message);
    else if (level == XESS_LOGGING_LEVEL_WARNING) HE_LOG_WARN(RHI, "XeSS: %s", message);
    else                                          HE_LOG_INFO(RHI, "XeSS: %s", message);
}

bool ok(xess_result_t r) { return r >= XESS_RESULT_SUCCESS; }   // warnings (old driver) still run

// The engine's render scale -> XeSS's named quality (its own per-axis ratios: 1, 1.5, 1.7, 2, 3).
xess_quality_settings_t qualityFor(float scale)
{
    if (scale >= 0.95f) return XESS_QUALITY_SETTING_AA;
    if (scale >= 0.62f) return XESS_QUALITY_SETTING_QUALITY;
    if (scale >= 0.54f) return XESS_QUALITY_SETTING_BALANCED;
    if (scale >= 0.41f) return XESS_QUALITY_SETTING_PERFORMANCE;
    return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
}
} // namespace
#endif

bool XessSr::load()
{
#ifdef HE_HAVE_XESS
    if (m_tried) return m_fns != nullptr;
    m_tried = true;
    if (const char* e = std::getenv("HE_XESS"); e && *e == '0')
    {
        HE_LOG_INFO(RHI, "%s", "XeSS: HE_XESS=0, XeSS off");
        return false;
    }
    // Beside the module this code is in (editor: beside the exe; game: beside HorizonEngine.dll), as FSR's loader.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&XessSr::instance), &self);
    wchar_t mod[MAX_PATH] = {};
    GetModuleFileNameW(self, mod, MAX_PATH);
    std::wstring dir(mod);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    const std::wstring path = dir + L"\\libxess.dll";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        HE_LOG_INFO(RHI, "%s", "XeSS: unavailable (libxess.dll not beside the engine)");
        return false;
    }
    // Its dependencies (none outside the system today) are looked for beside it, not in the process's search path.
    HMODULE h = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!h)
    {
        HE_LOG_WARN(RHI, "XeSS: libxess.dll did not load (%lu) — XeSS off", GetLastError());
        return false;
    }
    auto* f = new Fns{};
    auto get = [&](auto& slot, const char* name) { slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(h, name)); };
    get(f->getVersion, "xessGetVersion"); get(f->destroyContext, "xessDestroyContext");
    get(f->setVelocityScale, "xessSetVelocityScale"); get(f->setJitterScale, "xessSetJitterScale");
    get(f->setLoggingCallback, "xessSetLoggingCallback");
    get(f->d3d12CreateContext, "xessD3D12CreateContext"); get(f->d3d12Init, "xessD3D12Init"); get(f->d3d12Execute, "xessD3D12Execute");
    get(f->vkInstanceExtensions, "xessVKGetRequiredInstanceExtensions");
    get(f->vkDeviceExtensions, "xessVKGetRequiredDeviceExtensions");
    get(f->vkDeviceFeatures, "xessVKGetRequiredDeviceFeatures");
    get(f->vkCreateContext, "xessVKCreateContext"); get(f->vkInit, "xessVKInit"); get(f->vkExecute, "xessVKExecute");
    if (!f->getVersion || !f->destroyContext || !f->setVelocityScale || !f->setJitterScale)
    {
        HE_LOG_WARN(RHI, "%s", "XeSS: libxess.dll lacks the XeSS entry points — XeSS off");
        delete f;
        FreeLibrary(h);
        return false;
    }
    m_module = h;
    m_fns = f;
    return true;
#else
    return false;
#endif
}

void XessSr::logVersion()
{
#ifdef HE_HAVE_XESS
    xess_version_t v{};
    if (fns(m_fns).getVersion(&v) == XESS_RESULT_SUCCESS)
        m_version = std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
    if (fns(m_fns).setLoggingCallback)
        fns(m_fns).setLoggingCallback(static_cast<xess_context_handle_t>(m_ctx), XESS_LOGGING_LEVEL_WARNING, &onLog);
    HE_LOG_INFO(RHI, "XeSS %s available (%s)", m_version.c_str(), m_api == Api::Vulkan ? "Vulkan" : "D3D12");
#endif
}

bool XessSr::initD3D12(void* device)
{
#ifdef HE_HAVE_XESS
    if (m_ctx || !device || !load() || !fns(m_fns).d3d12CreateContext) return m_ctx != nullptr;
    m_api = Api::D3D12;
    xess_context_handle_t ctx = nullptr;
    const xess_result_t r = fns(m_fns).d3d12CreateContext(static_cast<ID3D12Device*>(device), &ctx);
    if (!ok(r) || !ctx)
    {
        HE_LOG_INFO(RHI, "XeSS: unavailable on this GPU (%s)", resultName(r));
        return false;
    }
    m_ctx = ctx;
    logVersion();
    return true;
#else
    (void)device;
    return false;
#endif
}

bool XessSr::vkInstanceExtensions(std::vector<const char*>& out, uint32_t& minApiVersion)
{
#ifdef HE_HAVE_XESS
    if (!load() || !fns(m_fns).vkInstanceExtensions) return false;
    uint32_t n = 0;
    const char* const* names = nullptr;
    if (!ok(fns(m_fns).vkInstanceExtensions(&n, &names, &minApiVersion))) return false;
    out.assign(names, names + n);
    return true;
#else
    (void)out; (void)minApiVersion;
    return false;
#endif
}

bool XessSr::vkDeviceExtensions(void* instance, void* physicalDevice, std::vector<const char*>& out)
{
#ifdef HE_HAVE_XESS
    if (!load() || !fns(m_fns).vkDeviceExtensions) return false;
    uint32_t n = 0;
    const char* const* names = nullptr;
    if (!ok(fns(m_fns).vkDeviceExtensions(static_cast<VkInstance>(instance), static_cast<VkPhysicalDevice>(physicalDevice),
                                          &n, &names)))
        return false;
    out.assign(names, names + n);
    return true;
#else
    (void)instance; (void)physicalDevice; (void)out;
    return false;
#endif
}

bool XessSr::vkPatchDeviceFeatures(void* instance, void* physicalDevice, void** featureChain)
{
#ifdef HE_HAVE_XESS
    if (!load() || !fns(m_fns).vkDeviceFeatures) return false;
    return ok(fns(m_fns).vkDeviceFeatures(static_cast<VkInstance>(instance), static_cast<VkPhysicalDevice>(physicalDevice),
                                          featureChain));
#else
    (void)instance; (void)physicalDevice; (void)featureChain;
    return false;
#endif
}

bool XessSr::initVulkan(void* instance, void* physicalDevice, void* device)
{
#ifdef HE_HAVE_XESS
    if (m_ctx || !device || !load() || !fns(m_fns).vkCreateContext) return m_ctx != nullptr;
    m_api = Api::Vulkan;
    xess_context_handle_t ctx = nullptr;
    const xess_result_t r = fns(m_fns).vkCreateContext(static_cast<VkInstance>(instance),
                                                       static_cast<VkPhysicalDevice>(physicalDevice),
                                                       static_cast<VkDevice>(device), &ctx);
    if (!ok(r) || !ctx)
    {
        HE_LOG_INFO(RHI, "XeSS: unavailable on this GPU (%s)", resultName(r));
        return false;
    }
    m_ctx = ctx;
    logVersion();
    return true;
#else
    (void)instance; (void)physicalDevice; (void)device;
    return false;
#endif
}

void XessSr::shutdown()
{
#ifdef HE_HAVE_XESS
    if (m_ctx) fns(m_fns).destroyContext(static_cast<xess_context_handle_t>(m_ctx));
#endif
    m_ctx = nullptr;
    m_initW = m_initH = 0;
    m_quality = 0;
}

bool XessSr::sizedFor(uint32_t displayW, uint32_t displayH, float scale) const
{
#ifdef HE_HAVE_XESS
    return m_ctx && m_initW == displayW && m_initH == displayH && m_quality == int(qualityFor(scale));
#else
    (void)displayW; (void)displayH; (void)scale;
    return false;
#endif
}

bool XessSr::ensure(uint32_t displayW, uint32_t displayH, float scale)
{
#ifdef HE_HAVE_XESS
    if (!m_ctx || !displayW || !displayH) return false;
    if (sizedFor(displayW, displayH, scale)) return true;
    const xess_quality_settings_t q = qualityFor(scale);
    // Linear HDR before the tonemap with no exposure of its own (a fixed 1): XeSS works it out, as DLSS does. Velocity is
    // the engine's own uv delta at the render size (low-res, not jittered), turned into pixels by the velocity scale.
    // Vulkan's camera depth is reversed-Z (near 1, far 0); D3D12's is not yet.
    const uint32_t flags = XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE | (m_api == Api::Vulkan ? XESS_INIT_FLAG_INVERTED_DEPTH : 0u);
    xess_result_t r = XESS_RESULT_ERROR_UNKNOWN;
    if (m_api == Api::D3D12)
    {
        xess_d3d12_init_params_t p{};
        p.outputResolution = { displayW, displayH };
        p.qualitySetting = q;
        p.initFlags = flags;
        r = fns(m_fns).d3d12Init(static_cast<xess_context_handle_t>(m_ctx), &p);
    }
    else
    {
        xess_vk_init_params_t p{};
        p.outputResolution = { displayW, displayH };
        p.qualitySetting = q;
        p.initFlags = flags;
        r = fns(m_fns).vkInit(static_cast<xess_context_handle_t>(m_ctx), &p);
    }
    if (!ok(r))
    {
        HE_LOG_WARN(RHI, "XeSS: init %ux%u failed (%s)", displayW, displayH, resultName(r));
        m_initW = m_initH = 0;
        return false;
    }
    m_initW = displayW; m_initH = displayH; m_quality = int(q);
    static const char* names[] = { "Ultra Performance", "Performance", "Balanced", "Quality", "Ultra Quality",
                                   "Ultra Quality Plus", "Native AA" };
    const int qi = int(q) - int(XESS_QUALITY_SETTING_ULTRA_PERFORMANCE);
    HE_LOG_INFO(RHI, "XeSS %s %s (output %ux%u)", m_version.c_str(), (qi >= 0 && qi < 7) ? names[qi] : "?", displayW, displayH);
    return true;
#else
    (void)displayW; (void)displayH; (void)scale;
    return false;
#endif
}

glm::vec2 XessSr::jitter(uint32_t index, uint32_t renderW, uint32_t displayW)
{
    const float ratio = renderW ? float(displayW) / float(renderW) : 1.0f;
    const uint32_t phases = std::max(8u, uint32_t(std::ceil(8.0f * ratio * ratio)));
    const uint32_t i = index % phases + 1;   // Halton from 1: index 0 would be the pixel centre's corner
    auto halton = [](uint32_t n, uint32_t base)
    {
        float f = 1.0f, r = 0.0f;
        for (; n > 0; n /= base) { f /= float(base); r += f * float(n % base); }
        return r;
    };
    return { halton(i, 2) - 0.5f, halton(i, 3) - 0.5f };
}

bool XessSr::evaluate(const Eval& e)
{
#ifdef HE_HAVE_XESS
    if (!m_ctx || !m_initW || !e.cmd || !e.color.native || !e.depth.native || !e.motion.native || !e.output.native)
        return false;
    Fns& f = fns(m_fns);
    const auto ctx = static_cast<xess_context_handle_t>(m_ctx);
    f.setVelocityScale(ctx, e.mvecScale.x, e.mvecScale.y);
    xess_result_t r = XESS_RESULT_ERROR_UNKNOWN;
    if (m_api == Api::D3D12)
    {
        xess_d3d12_execute_params_t p{};
        p.pColorTexture = static_cast<ID3D12Resource*>(e.color.native);
        p.pVelocityTexture = static_cast<ID3D12Resource*>(e.motion.native);
        p.pDepthTexture = static_cast<ID3D12Resource*>(e.depth.native);
        p.pOutputTexture = static_cast<ID3D12Resource*>(e.output.native);
        p.jitterOffsetX = e.jitter.x; p.jitterOffsetY = e.jitter.y;
        p.exposureScale = 1.0f;
        p.resetHistory = e.reset ? 1u : 0u;
        p.inputWidth = e.renderW; p.inputHeight = e.renderH;
        r = f.d3d12Execute(ctx, static_cast<ID3D12GraphicsCommandList*>(e.cmd), &p);
    }
    else
    {
        auto view = [](const Image& i)
        {
            xess_vk_image_view_info v{};
            v.imageView = static_cast<VkImageView>(i.view);
            v.image = static_cast<VkImage>(i.native);
            v.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            v.format = static_cast<VkFormat>(i.format);
            v.width = i.width; v.height = i.height;
            return v;
        };
        xess_vk_execute_params_t p{};
        p.colorTexture = view(e.color);
        p.velocityTexture = view(e.motion);
        p.depthTexture = view(e.depth);
        p.depthTexture.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        p.outputTexture = view(e.output);
        p.jitterOffsetX = e.jitter.x; p.jitterOffsetY = e.jitter.y;
        p.exposureScale = 1.0f;
        p.resetHistory = e.reset ? 1u : 0u;
        p.inputWidth = e.renderW; p.inputHeight = e.renderH;
        r = f.vkExecute(ctx, static_cast<VkCommandBuffer>(e.cmd), &p);
    }
    if (!ok(r))
    {
        static int s_warned = 0;
        if (s_warned++ < 3) HE_LOG_WARN(RHI, "XeSS: execute failed (%s)", resultName(r));
        return false;
    }
    return true;
#else
    (void)e;
    return false;
#endif
}
} // namespace HE
