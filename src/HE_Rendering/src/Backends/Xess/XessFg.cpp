#include "Backends/Xess/XessFg.h"
// Intel XeSS Frame Generation + XeLL (XeLL also alone on Intel GPUs) through libxess_fg.dll / libxell.dll, loaded at run
// time (XessFg.h). The SDK's headers give the types; every call goes through a pointer from GetProcAddress.
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>

#ifdef HE_HAVE_XESS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <xess_fg/xefg_swapchain.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#include <xell/xell.h>
#include <xell/xell_d3d12.h>
#endif

namespace HE
{
XessFg& XessFg::instance()
{
    static XessFg s;
    return s;
}

#ifdef HE_HAVE_XESS
namespace
{
struct Fns
{
    decltype(&xefgSwapChainD3D12CreateContext)       createContext = nullptr;
    decltype(&xefgSwapChainGetProperties)            getProperties = nullptr;
    decltype(&xefgSwapChainSetLatencyReduction)      setLatencyReduction = nullptr;
    decltype(&xefgSwapChainSetLoggingCallback)       setLoggingCallback = nullptr;
    decltype(&xefgSwapChainD3D12InitFromSwapChainDesc) initFromDesc = nullptr;
    decltype(&xefgSwapChainD3D12GetSwapChainPtr)     getSwapChainPtr = nullptr;
    decltype(&xefgSwapChainD3D12TagFrameResource)    tagResource = nullptr;
    decltype(&xefgSwapChainTagFrameConstants)        tagConstants = nullptr;
    decltype(&xefgSwapChainSetEnabled)               setEnabled = nullptr;
    decltype(&xefgSwapChainSetPresentId)             setPresentId = nullptr;
    decltype(&xefgSwapChainGetLastPresentStatus)     lastPresentStatus = nullptr;
    decltype(&xefgSwapChainSetNumInterpolatedFrames) setNumInterpolated = nullptr;
    decltype(&xefgSwapChainSetUiCompositionState)    setUiComposition = nullptr;
    decltype(&xefgSwapChainDestroy)                  destroy = nullptr;
    decltype(&xellD3D12CreateContext)                xellCreate = nullptr;
    decltype(&xellDestroyContext)                    xellDestroy = nullptr;
    decltype(&xellSetSleepMode)                      xellSetSleepMode = nullptr;
    decltype(&xellSleep)                             xellSleep = nullptr;
    decltype(&xellAddMarkerData)                     xellMarker = nullptr;
};
Fns& fns(void* p) { return *static_cast<Fns*>(p); }

void onLog(const char* message, xefg_swapchain_logging_level_t level, void*)
{
    if (level >= XEFG_SWAPCHAIN_LOGGING_LEVEL_ERROR)        HE_LOG_ERROR(RHI, "XeSS-FG: %s", message);
    else if (level == XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING) HE_LOG_WARN(RHI, "XeSS-FG: %s", message);
    else                                                    HE_LOG_INFO(RHI, "XeSS-FG: %s", message);
}

HMODULE loadBeside(const wchar_t* name)
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&XessFg::instance), &self);
    wchar_t mod[MAX_PATH] = {};
    GetModuleFileNameW(self, mod, MAX_PATH);
    std::wstring dir(mod);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    const std::wstring path = dir + L"\\" + name;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}

// The engine's column-vector matrix in the row-major, row-vector layout XeSS-FG takes (DirectXMath's): the same 16
// floats, read the other way round.
void rowMajor(const glm::mat4& m, float out[16]) { std::memcpy(out, &m[0][0], sizeof(float) * 16); }
} // namespace
#endif

bool XessFg::init(ID3D12Device* device, bool intelGpu)
{
#ifdef HE_HAVE_XESS
    if (m_tried) return m_fg != nullptr;
    m_tried = true;
    if (!device) return false;
    // XeLL first: XeSS-FG needs it, and on an Intel GPU it also runs alone (the low-latency switch).
    HMODULE xell = loadBeside(L"libxell.dll");
    if (!xell)
    {
        HE_LOG_INFO(RHI, "%s", "XeLL / XeSS-FG: unavailable (libxell.dll not beside the engine)");
        return false;
    }
    auto* f = new Fns{};
    auto get = [](HMODULE h, auto& slot, const char* name) { slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(h, name)); };
    get(xell, f->xellCreate, "xellD3D12CreateContext"); get(xell, f->xellDestroy, "xellDestroyContext");
    get(xell, f->xellSetSleepMode, "xellSetSleepMode"); get(xell, f->xellSleep, "xellSleep"); get(xell, f->xellMarker, "xellAddMarkerData");
    xell_context_handle_t xc = nullptr;
    const bool xellFns = f->xellCreate && f->xellDestroy && f->xellSetSleepMode && f->xellSleep && f->xellMarker;
    const xell_result_t xr = xellFns ? f->xellCreate(device, &xc) : XELL_RESULT_ERROR_UNKNOWN;
    if (xr != XELL_RESULT_SUCCESS || !xc)
    {
        HE_LOG_INFO(RHI, "XeLL / XeSS-FG: unavailable on this GPU (entry points %d, XeLL %d)", xellFns ? 1 : 0, int(xr));
        delete f;
        FreeLibrary(xell);
        return false;
    }
    m_xellModule = xell; m_fns = f; m_xell = xc; m_intel = intelGpu;

    HMODULE fg = nullptr;
    if (const char* e = std::getenv("HE_XESS_FG"); e && *e == '0')
        HE_LOG_INFO(RHI, "%s", "XeSS-FG: HE_XESS_FG=0, frame generation off");
    else if (!(fg = loadBeside(L"libxess_fg.dll")))
        HE_LOG_INFO(RHI, "%s", "XeSS-FG: unavailable (libxess_fg.dll not beside the engine)");
    xefg_swapchain_handle_t fc = nullptr;
    xefg_swapchain_result_t fr = XEFG_SWAPCHAIN_RESULT_ERROR_UNKNOWN;
    bool all = false;
    if (fg)
    {
        get(fg, f->createContext, "xefgSwapChainD3D12CreateContext"); get(fg, f->getProperties, "xefgSwapChainGetProperties");
        get(fg, f->setLatencyReduction, "xefgSwapChainSetLatencyReduction"); get(fg, f->setLoggingCallback, "xefgSwapChainSetLoggingCallback");
        get(fg, f->initFromDesc, "xefgSwapChainD3D12InitFromSwapChainDesc"); get(fg, f->getSwapChainPtr, "xefgSwapChainD3D12GetSwapChainPtr");
        get(fg, f->tagResource, "xefgSwapChainD3D12TagFrameResource"); get(fg, f->tagConstants, "xefgSwapChainTagFrameConstants");
        get(fg, f->setEnabled, "xefgSwapChainSetEnabled"); get(fg, f->setPresentId, "xefgSwapChainSetPresentId");
        get(fg, f->lastPresentStatus, "xefgSwapChainGetLastPresentStatus");
        get(fg, f->setNumInterpolated, "xefgSwapChainSetNumInterpolatedFrames");
        get(fg, f->setUiComposition, "xefgSwapChainSetUiCompositionState"); get(fg, f->destroy, "xefgSwapChainDestroy");
        all = f->createContext && f->getProperties && f->setLatencyReduction && f->initFromDesc && f->getSwapChainPtr
           && f->tagResource && f->tagConstants && f->setEnabled && f->setPresentId && f->destroy;
        fr = all ? f->createContext(device, &fc) : XEFG_SWAPCHAIN_RESULT_ERROR_UNKNOWN;
        if (!all || fr < XEFG_SWAPCHAIN_RESULT_SUCCESS || !fc || f->setLatencyReduction(fc, xc) < XEFG_SWAPCHAIN_RESULT_SUCCESS)
        {
            HE_LOG_INFO(RHI, "XeSS-FG: unavailable on this GPU (entry points %d, XeSS-FG %d)", all ? 1 : 0, int(fr));
            if (fc && f->destroy) f->destroy(fc);
            fc = nullptr;
            FreeLibrary(fg);
            fg = nullptr;
        }
    }
    if (!fc)
    {
        // No frame generation: XeLL alone is Intel's only (non-Intel GPUs get it with XeSS-FG only).
        if (intelGpu)
        {
            HE_LOG_INFO(RHI, "%s", "XeLL available (low latency, without XeSS-FG)");
            return false;
        }
        f->xellDestroy(xc);
        delete f;
        FreeLibrary(xell);
        m_xellModule = m_fns = m_xell = nullptr;
        return false;
    }
    if (f->setLoggingCallback) f->setLoggingCallback(fc, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &onLog, nullptr);
    xefg_swapchain_properties_t props{};
    m_max = 2;
    if (f->getProperties(fc, &props) >= XEFG_SWAPCHAIN_RESULT_SUCCESS && props.maxSupportedInterpolations > 0)
        m_max = 1 + int(std::min<uint32_t>(props.maxSupportedInterpolations, 3u));
    m_fgModule = fg; m_fg = fc;
    HE_LOG_INFO(RHI, "XeSS-FG + XeLL available (up to %dx%s)", m_max, intelGpu ? ", XeLL also alone" : "");
    return true;
#else
    (void)device; (void)intelGpu;
    return false;
#endif
}

bool XessFg::replaceSwapchain(IDXGISwapChain3** swapchain, ID3D12CommandQueue* queue)
{
#ifdef HE_HAVE_XESS
    using Microsoft::WRL::ComPtr;
    if (m_replaced) return true;
    if (!m_fg || !swapchain || !*swapchain || !queue) return false;
    IDXGISwapChain3* sc = *swapchain;
    HWND hwnd = nullptr;
    DXGI_SWAP_CHAIN_DESC1 d1{};
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs{};
    // A native factory of its own (as FSR's): with Streamline loaded the swapchain and its parent are its proxies.
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(sc->GetHwnd(&hwnd)) || FAILED(sc->GetDesc1(&d1)) || FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        return false;
    const bool fullscreen = SUCCEEDED(sc->GetFullscreenDesc(&fs)) && !fs.Windowed;
    sc->Release();   // one swapchain per window: the old one goes before the proxy is made for it
    *swapchain = nullptr;
    Fns& f = fns(m_fns);
    xefg_swapchain_d3d12_init_params_t ip{};
    ip.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_INVERTED_DEPTH;   // D3D12's camera depth is reversed-Z (Thema 384 Schritt 3), its projection tagged with it
    ip.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
    ip.uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO;   // from what is tagged: hudless + the UI texture
    const auto fc = static_cast<xefg_swapchain_handle_t>(m_fg);
    const xefg_swapchain_result_t r = f.initFromDesc(fc, hwnd, &d1, fullscreen ? &fs : nullptr, queue, factory.Get(), &ip);
    IDXGISwapChain3* proxy = nullptr;
    if (r >= XEFG_SWAPCHAIN_RESULT_SUCCESS && f.getSwapChainPtr(fc, IID_PPV_ARGS(&proxy)) >= XEFG_SWAPCHAIN_RESULT_SUCCESS && proxy)
    {
        *swapchain = proxy;   // the reference it handed out is the renderer's now
        m_replaced = true;
        HE_LOG_INFO(RHI, "XeSS-FG: proxy swapchain in place (%ux%u)", d1.Width, d1.Height);
        return true;
    }
    // Back to a plain swapchain for the same window: the game must keep presenting.
    ComPtr<IDXGISwapChain1> s1;
    if (SUCCEEDED(factory->CreateSwapChainForHwnd(queue, hwnd, &d1, fullscreen ? &fs : nullptr, nullptr, &s1)))
        s1->QueryInterface(IID_PPV_ARGS(swapchain));
    HE_LOG_WARN(RHI, "XeSS-FG: proxy swapchain failed (%d) — frame generation off", int(r));
    return false;
#else
    (void)swapchain; (void)queue;
    return false;
#endif
}

void XessFg::startFrame(uint32_t frameId)
{
#ifdef HE_HAVE_XESS
    const auto xc = static_cast<xell_context_handle_t>(m_xell);
    if (m_lowLatency) fns(m_fns).xellSleep(xc, frameId);
    fns(m_fns).xellMarker(xc, frameId, XELL_SIMULATION_START);
#else
    (void)frameId;
#endif
}

void XessFg::inputPoint(uint32_t frameId)
{
    // A frame started here and not rendered yet (an event-driven loop that skipped its Render) keeps its start: one sleep
    // and one simulation start per rendered frame (Streamline's rule, StreamlineDlss::inputPoint).
    if (m_inputFrame || !latencyOn()) return;
    startFrame(frameId);
    m_inputFrame = true;
}

void XessFg::beginFrame(uint32_t frameId)
{
    if (m_inputFrame) { m_inputFrame = false; return; }   // sleep and simulation start came before the input
    if (latencyOn()) startFrame(frameId);
}

void XessFg::setLowLatency(bool on)
{
#ifdef HE_HAVE_XESS
    // Frame generation on keeps XeLL on (Intel: XeLL must run beside XeSS-FG); otherwise the switch, Intel GPUs only.
    if (!lowLatencyAvailable() || m_enabled || on == m_lowLatency) return;
    xell_sleep_params_t sp{};
    sp.bLowLatencyMode = on ? 1 : 0;
    if (fns(m_fns).xellSetSleepMode(static_cast<xell_context_handle_t>(m_xell), &sp) != XELL_RESULT_SUCCESS) return;
    m_lowLatency = on;
    HE_LOG_INFO(RHI, "XeLL: low latency %s", on ? "on" : "off");
#else
    (void)on;
#endif
}

void XessFg::marker(uint32_t frameId, Marker m)
{
#ifdef HE_HAVE_XESS
    if (!latencyOn()) return;
    static const xell_latency_marker_type_t map[] = { XELL_SIMULATION_START, XELL_SIMULATION_END, XELL_RENDERSUBMIT_START,
                                                      XELL_RENDERSUBMIT_END, XELL_PRESENT_START, XELL_PRESENT_END };
    fns(m_fns).xellMarker(static_cast<xell_context_handle_t>(m_xell), frameId, map[int(m)]);
#else
    (void)frameId; (void)m;
#endif
}

bool XessFg::tag(const Frame& fr)
{
#ifdef HE_HAVE_XESS
    if (!m_replaced || !fr.depth.resource || !fr.motion.resource) return false;
    Fns& f = fns(m_fns);
    const auto fc = static_cast<xefg_swapchain_handle_t>(m_fg);
    bool ok = true;
    auto res = [&](xefg_swapchain_resource_type_t type, const Image& i)
    {
        if (!i.resource) return;
        xefg_swapchain_d3d12_resource_data_t d{};
        d.type = type;
        d.validity = XEFG_SWAPCHAIN_RV_UNTIL_NEXT_PRESENT;   // the renderer leaves them alone until the next frame
        d.resourceBase = { 0, 0 };
        d.resourceSize = { i.width, i.height };
        d.pResource = i.resource;
        d.incomingState = static_cast<D3D12_RESOURCE_STATES>(i.state);
        ok &= f.tagResource(fc, fr.cmd, fr.frameId, &d) >= XEFG_SWAPCHAIN_RESULT_SUCCESS;
    };
    res(XEFG_SWAPCHAIN_RES_DEPTH, fr.depth);
    res(XEFG_SWAPCHAIN_RES_MOTION_VECTOR, fr.motion);
    res(XEFG_SWAPCHAIN_RES_HUDLESS_COLOR, fr.hudless);
    res(XEFG_SWAPCHAIN_RES_UI, fr.ui);
    xefg_swapchain_frame_constant_data_t c{};
    rowMajor(fr.view, c.viewMatrix);
    rowMajor(fr.proj, c.projectionMatrix);
    c.jitterOffsetX = fr.jitter.x; c.jitterOffsetY = fr.jitter.y;
    c.motionVectorScaleX = fr.mvecScale.x; c.motionVectorScaleY = fr.mvecScale.y;
    c.resetHistory = fr.reset ? 1u : 0u;
    c.frameRenderTime = fr.frameMs;
    ok &= f.tagConstants(fc, fr.frameId, &c) >= XEFG_SWAPCHAIN_RESULT_SUCCESS;
    return ok;
#else
    (void)fr;
    return false;
#endif
}

bool XessFg::setEnabled(bool on, int multiplier)
{
#ifdef HE_HAVE_XESS
    if (!m_replaced) return !on;
    Fns& f = fns(m_fns);
    const auto fc = static_cast<xefg_swapchain_handle_t>(m_fg);
    // XeLL low latency must be on before frame generation goes on (Intel); it stays on afterwards.
    if (on && !m_lowLatency)
    {
        xell_sleep_params_t sp{};
        sp.bLowLatencyMode = 1;
        m_lowLatency = f.xellSetSleepMode(static_cast<xell_context_handle_t>(m_xell), &sp) == XELL_RESULT_SUCCESS;
        if (!m_lowLatency) return false;
    }
    const int gen = std::clamp(multiplier, 2, m_max) - 1;
    if (on && gen != m_multiplier && f.setNumInterpolated)
    {
        f.setNumInterpolated(fc, uint32_t(gen));
        m_multiplier = gen;
    }
    if (on == m_enabled) return true;
    if (on && f.setUiComposition)
    {
        // The UI composited over the interpolated hudless frame (the exact UI texture is tagged); HE_XESS_FG_UIINTERP=1
        // leaves the UI to the model's interpolation instead (Intel's default), for an A/B.
        static const bool s_interp = [] { const char* e = std::getenv("HE_XESS_FG_UIINTERP"); return e && *e == '1'; }();
        f.setUiComposition(fc, s_interp ? XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_DISABLED : XEFG_SWAPCHAIN_UI_COMPOSITION_STATE_ENABLED);
    }
    if (f.setEnabled(fc, on ? 1u : 0u) < XEFG_SWAPCHAIN_RESULT_SUCCESS) return false;
    m_enabled = on;
    HE_LOG_INFO(RHI, "XeSS-FG: frame generation %s", on ? "on" : "off");
    return true;
#else
    (void)on; (void)multiplier;
    return false;
#endif
}

void XessFg::setPresentId(uint32_t frameId)
{
#ifdef HE_HAVE_XESS
    if (m_replaced) fns(m_fns).setPresentId(static_cast<xefg_swapchain_handle_t>(m_fg), frameId);
#else
    (void)frameId;
#endif
}

bool XessFg::lastPresent(PresentStatus& s)
{
#ifdef HE_HAVE_XESS
    if (!m_replaced || !fns(m_fns).lastPresentStatus) return false;
    xefg_swapchain_present_status_t st{};
    if (fns(m_fns).lastPresentStatus(static_cast<xefg_swapchain_handle_t>(m_fg), &st) < XEFG_SWAPCHAIN_RESULT_SUCCESS) return false;
    s.framesPresented = st.framesPresented;
    s.result = int(st.frameGenResult);
    s.enabled = st.isFrameGenEnabled != 0;
    return true;
#else
    (void)s;
    return false;
#endif
}

void XessFg::shutdown()
{
#ifdef HE_HAVE_XESS
    if (m_fns)
    {
        Fns& f = fns(m_fns);
        if (m_fg) f.destroy(static_cast<xefg_swapchain_handle_t>(m_fg));          // releases the native swapchain
        if (m_xell) f.xellDestroy(static_cast<xell_context_handle_t>(m_xell));    // after XeSS-FG (Intel)
        delete &f;
        m_fns = nullptr;
    }
    // The DLLs stay loaded: the process ends with them (a proxy reference released late would otherwise call into nothing).
#endif
    m_fg = m_xell = nullptr;
    m_replaced = m_enabled = m_lowLatency = m_inputFrame = false;
}
} // namespace HE
