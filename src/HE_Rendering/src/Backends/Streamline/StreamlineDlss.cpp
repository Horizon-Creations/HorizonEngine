#include "Backends/Streamline/StreamlineDlss.h"

#include <Diagnostics/Logger.h>

#ifdef HE_HAVE_STREAMLINE
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>   // vkCreateWin32Surface
#include <sl.h>
#include <sl_consts.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <sl_reflex.h>
#include <sl_pcl.h>
#include <sl_helpers_vk.h>
#include <sl_security.h>
#endif

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace HE
{
StreamlineDlss& StreamlineDlss::instance()
{
    static StreamlineDlss s;
    return s;
}

// ── The start (DlssStart.h) ─────────────────────────────────────────────────────────────────────────────────────────────
struct StreamlineDlss::Late
{
    dlssstart::Job        job;
    StreamlineDlss        next;     // what the thread works on: nobody else touches it until takeOver()
    dlssstart::Key        key;
    dlssstart::Memo       memo;     // the remembered answer (known) or an empty one: what a late start goes by
    bool                  known = false;
    std::filesystem::path file;
    dlssstart::Trial      trial;    // the main thread's
    bool                  failed = false;   // the thread's until it is through: NVIDIA's code refused what it took when asked first
};
StreamlineDlss::Late& StreamlineDlss::late()
{
    static Late* l = new Late;   // never destroyed: a process that ends without shutdown() may still have the thread
    return *l;
}

StreamlineDlss::StopOnFailure::~StopOnFailure()
{
    if (!on) return;
    late().job.stop();
    late().trial.leave();   // the game does not start: if it is the remembered device it fails on, the next but one asks again
}

bool StreamlineDlss::starting() const { return late().job.running(); }
void StreamlineDlss::cancelStart() { late().job.cancel(); }

bool StreamlineDlss::supported() const { return starting() ? late().memo.supported : m_available; }
bool StreamlineDlss::supportsReflex() const { return starting() ? late().memo.reflex : m_reflex; }
int  StreamlineDlss::maxFrameGen() const { return starting() ? late().memo.frameGenMax : m_available && m_fgAvailable ? m_fgMax : 1; }
bool StreamlineDlss::supportsFrameGenDynamic() const
{
    return maxFrameGen() > 1 && (starting() ? late().memo.frameGenDynamic : m_fgDynamic);
}

bool StreamlineDlss::takeOver()
{
    Late& l = late();
    if (!l.job.take()) return false;
    const int  wanted    = m_reflexWanted;   // what the game asked for meanwhile
    const bool suspended = m_latencySuspended;
    *this = l.next;
    m_reflexWanted     = wanted;
    m_latencySuspended = suspended;
    if (l.failed) l.trial.failed();
    else if (!m_available) l.trial.works();   // no DLSS here, and that is an answer too; else beginFrame counts to it
    return true;
}

void StreamlineDlss::fillMemo(dlssstart::Memo& m) const
{
    m.supported       = m_available;
    m.reflex          = m_reflex;
    m.frameGenMax     = m_available && m_fgAvailable ? m_fgMax : 1;
    m.frameGenDynamic = m.frameGenMax > 1 && m_fgDynamic;
}

#ifdef HE_HAVE_STREAMLINE
namespace
{
// Streamline's entry points, resolved from the loaded interposer (it is never linked, so a missing DLL costs nothing).
struct Fns
{
    PFun_slInit*                   init = nullptr;
    PFun_slShutdown*               shutdown = nullptr;
    PFun_slIsFeatureSupported*     isFeatureSupported = nullptr;
    PFun_slSetTagForFrame*         setTagForFrame = nullptr;
    PFun_slSetConstants*           setConstants = nullptr;
    PFun_slEvaluateFeature*        evaluateFeature = nullptr;
    PFun_slGetNewFrameToken*       getNewFrameToken = nullptr;
    PFun_slSetD3DDevice*           setD3DDevice = nullptr;
    PFun_slUpgradeInterface*       upgradeInterface = nullptr;
    PFun_slGetNativeInterface*     getNativeInterface = nullptr;
    PFun_slGetFeatureFunction*     getFeatureFunction = nullptr;
    PFun_slGetFeatureRequirements* getFeatureRequirements = nullptr;
    PFun_slGetFeatureVersion*      getFeatureVersion = nullptr;
    PFun_slSetVulkanInfo*          setVulkanInfo = nullptr;
    PFN_vkGetDeviceProcAddr        vkGetDeviceProcAddr = nullptr;
    PFun_slSetFeatureLoaded*       setFeatureLoaded = nullptr;
    PFun_slDLSSGetOptimalSettings* dlssGetOptimalSettings = nullptr;   // feature functions, once the device is set
    PFun_slDLSSSetOptions*         dlssSetOptions = nullptr;
    PFun_slDLSSGGetState*          dlssgGetState = nullptr;
    PFun_slDLSSGSetOptions*        dlssgSetOptions = nullptr;
    PFun_slReflexSleep*            reflexSleep = nullptr;
    PFun_slReflexSetOptions*       reflexSetOptions = nullptr;
    PFun_slPCLSetMarker*           pclSetMarker = nullptr;
};
template <class T> T* featureFn(Fns& f, sl::Feature feature, const char* name)
{
    void* fn = nullptr;
    return f.getFeatureFunction(feature, name, fn) == sl::Result::eOk ? reinterpret_cast<T*>(fn) : nullptr;
}
Fns& fns(void* p) { return *static_cast<Fns*>(p); }

bool debugOn() { static const bool on = [] { const char* e = std::getenv("HE_DLSS_DEBUG"); return e && *e == '1'; }(); return on; }

void onLog(sl::LogType type, const char* msg)
{
    std::string m(msg ? msg : "");
    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
    // Said by every evaluate while memory is short, each time with a new time stamp: once is enough.
    if (m.find("Exceeded VRAM budget") != std::string::npos)
    {
        static std::atomic<bool> s_said{ false };
        if (s_said.exchange(true)) return;
    }
    if (type == sl::LogType::eError)      HE_LOG_ERROR(RHI, "Streamline: %s", m.c_str());
    else if (type == sl::LogType::eWarn)  HE_LOG_WARN(RHI, "Streamline: %s", m.c_str());
    else if (debugOn())                   HE_LOG_INFO(RHI, "Streamline: %s", m.c_str());
}

// The DLSS mode for a render scale: DLAA at 1, else the preset ratio nearest to it (NVIDIA's table).
sl::DLSSMode modeFor(float scale)
{
    if (scale >= 0.99f) return sl::DLSSMode::eDLAA;
    struct { float r; sl::DLSSMode m; } t[] = { { 0.667f, sl::DLSSMode::eMaxQuality }, { 0.58f, sl::DLSSMode::eBalanced },
                                                { 0.5f, sl::DLSSMode::eMaxPerformance }, { 0.333f, sl::DLSSMode::eUltraPerformance } };
    sl::DLSSMode best = t[0].m;
    float d = 1e9f;
    for (const auto& x : t) if (std::fabs(scale - x.r) < d) { d = std::fabs(scale - x.r); best = x.m; }
    return best;
}

sl::float4x4 rowsOf(const glm::mat4& m)
{
    // glm is column-major with column vectors; its memory read as rows is the transposed matrix, which is what
    // Streamline's row-major, row-vector float4x4 is (the convention of NVIDIA's samples).
    sl::float4x4 r;
    std::memcpy(&r, &m, sizeof(r));
    return r;
}

const char* resultName(sl::Result r)
{
    switch (r)
    {
    case sl::Result::eOk: return "ok";
    case sl::Result::eErrorDriverOutOfDate: return "driver out of date";
    case sl::Result::eErrorOSOutOfDate: return "OS out of date";
    case sl::Result::eErrorNoSupportedAdapterFound: return "no supported adapter (not an NVIDIA RTX GPU)";
    case sl::Result::eErrorAdapterNotSupported: return "adapter not supported";
    case sl::Result::eErrorFeatureMissing: return "feature missing";
    case sl::Result::eErrorFeatureNotSupported: return "feature not supported";
    default: return "error";
    }
}
} // namespace
#endif

#ifdef HE_HAVE_STREAMLINE
namespace
{
// Beside the module this code is in (editor: beside the exe; game: beside HorizonEngine.dll), as FSR's loader.
std::wstring moduleDir()
{
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&StreamlineDlss::instance), &self);
    wchar_t mod[MAX_PATH] = {};
    GetModuleFileNameW(self, mod, MAX_PATH);
    const std::wstring dir(mod);
    return dir.substr(0, dir.find_last_of(L"\\/"));
}
// Why Streamline is not to be loaded at all; nullptr when it may be.
const char* leftOut()
{
    if (const char* e = std::getenv("HE_DLSS"); e && *e == '0') return "HE_DLSS=0, DLSS off";
    if (GetFileAttributesW((moduleDir() + L"\\sl.interposer.dll").c_str()) == INVALID_FILE_ATTRIBUTES)
        return "DLSS unavailable (sl.interposer.dll not beside the engine)";
    return nullptr;
}
bool frameGenAsked(StreamlineDlss::Api api)
{
    // D3D11: DLSS only (Streamline's DLSS-G is D3D12 / Vulkan; Reflex there is left out with it).
    const char* e = std::getenv("HE_DLSS_FG");
    return api != StreamlineDlss::Api::D3D11 && !(e && *e == '0');
}
const char* apiName(StreamlineDlss::Api api)
{
    return api == StreamlineDlss::Api::Vulkan ? "Vulkan" : api == StreamlineDlss::Api::D3D11 ? "D3D11" : "D3D12";
}
// Beside the pipeline and shader caches. HE_DLSS_START_DIR moves it (tests, like HE_VK_PIPELINE_CACHE_DIR).
std::filesystem::path memoDir()
{
    if (const char* d = std::getenv("HE_DLSS_START_DIR"); d && *d) return d;
    if (char* pref = SDL_GetPrefPath("HorizonCreations", "HorizonEngine"))
    {
        std::filesystem::path p = std::filesystem::path(reinterpret_cast<const char8_t*>(pref)) / "dlssstart";
        SDL_free(pref);
        return p;
    }
    return std::filesystem::temp_directory_path() / "HorizonEngine" / "dlssstart";
}
// This program, for dlssstart::Memo::frameGenApps.
uint64_t appId()
{
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return Hpak::hash64(reinterpret_cast<const uint8_t*>(exe), n * sizeof(wchar_t));
}
bool contains(const std::vector<std::string>& have, const std::vector<std::string>& want)
{
    return std::all_of(want.begin(), want.end(), [&](const std::string& w) { return std::find(have.begin(), have.end(), w) != have.end(); });
}
// A device made for `have` carries what `want` asks for.
bool covers(const dlssstart::Needs& have, const dlssstart::Needs& want)
{
    return contains(have.instance, want.instance) && contains(have.device, want.device) && contains(have.features12, want.features12)
        && contains(have.features13, want.features13) && have.graphicsQueues == want.graphicsQueues && have.computeQueues == want.computeQueues;
}
} // namespace
#endif

void StreamlineDlss::prepareVkInstance()
{
#ifdef HE_HAVE_STREAMLINE
    // sl.dlss_g sets this in slInit, "required by the Vulkan driver" (its log). The driver may read it only once, as it is
    // loaded, which is with the instance: set here, it finds what it always found, whichever comes first.
    if (!leftOut() && frameGenAsked(Api::Vulkan)) SetEnvironmentVariableW(L"GL_DDISPLAY_COMPATIBILITY", L"1");
#endif
}

dlssstart::Plan StreamlineDlss::plan(Api api, uint32_t vendor, uint32_t device, const std::string& driver)
{
    using dlssstart::Plan;
#ifdef HE_HAVE_STREAMLINE
    if (m_tried) return Plan::Off;
    if (const char* out = leftOut())
    {
        HE_LOG_INFO(RHI, "Streamline: %s", out);
        return Plan::Off;
    }
    m_api = api;
    m_fgRequested = frameGenAsked(api);
    Late& l = late();
    l.key = { api == Api::Vulkan ? "vulkan" : "d3d12", vendor, device, driver,
              std::to_string(SL_VERSION_MAJOR) + "." + std::to_string(SL_VERSION_MINOR) + "." + std::to_string(SL_VERSION_PATCH), m_fgRequested };
    l.file = dlssstart::fileFor(memoDir(), l.key);
    l.known = dlssstart::load(l.file, l.key, l.memo);
    const char* why = nullptr;
    const bool picture = dlssstart::pictureRun([](const char* n) -> const char* { return std::getenv(n); });
    Plan p = dlssstart::choose(l.known ? &l.memo : nullptr, appId(), picture, std::getenv("HE_DLSS_START"), why);
    if (p == Plan::Late && !l.trial.begin(l.file, l.key))   // before the device: it is made from the remembered lists
    {
        p = Plan::Ask;
        why = "a late start could not be noted down, folder dlssstart";
    }
    if (p == Plan::Late) HE_LOG_INFO(RHI, "%s", "[startup] Streamline: starts on a thread of its own, the frames go on meanwhile");
    else                 HE_LOG_INFO(RHI, "[startup] Streamline: started first, everything waits (%s)", why);
    return p;
#else
    (void)api; (void)vendor; (void)device; (void)driver;
    return Plan::Off;
#endif
}

void StreamlineDlss::startLate(std::function<bool(StreamlineDlss&)> setDevice)
{
#ifndef HE_HAVE_STREAMLINE
    (void)setDevice;   // plan() never says Late here
#else
    Late& l = late();
    m_tried = true;
    l.next = StreamlineDlss{};
    l.failed = false;
    // By value: the main thread answers the menus from l.memo meanwhile.
    l.job.run([&n = l.next, &failed = l.failed, api = m_api, frameGen = m_fgRequested, memo = l.memo, file = l.file, setDevice = std::move(setDevice)]
              (const std::atomic<bool>& cancelled) mutable
    {
        const auto t0 = std::chrono::steady_clock::now();
        const auto ms = [&] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
        bool ok = n.init(api);
        failed = !ok;
        const double initMs = ms();
        if (ok && !cancelled)
        {
            if (!frameGen) n.dropFrameGen();
            // The device was made from the remembered lists. NVIDIA asks for something else now: keep that for the next
            // start, and do without what this device lacks.
            dlssstart::Needs dlss, all;
            if (api == Api::Vulkan && n.askNeeds(dlss, false) && n.askNeeds(all, true))
            {
                if (!covers(memo.all, all) && n.frameGenRequested())
                {
                    HE_LOG_WARN(RHI, "%s", "Streamline: frame generation needs a different device than remembered — off until the next start");
                    n.dropFrameGen();
                }
                if (!contains(memo.dlss.device, dlss.device) || !contains(memo.dlss.features12, dlss.features12))
                {
                    HE_LOG_WARN(RHI, "%s", "Streamline: DLSS needs a different device than remembered — off until the next start");
                    ok = false;
                }
                memo.dlss = std::move(dlss);
                memo.all = std::move(all);
            }
            if (ok)
            {
                ok = setDevice(n) || !memo.supported;
                failed = !ok;   // it did run here when asked first
                n.fillMemo(memo);
            }
        }
        if (!n.m_available) n.shutdownNow();
        failed = failed && !cancelled;   // cancelled: the game is closing or the device is lost
        if (!failed && !cancelled)       // what the next start goes by; the count is the main thread's (trial)
            dlssstart::update(file, memo.key, [&](dlssstart::Memo& m) {
                m.dlss = memo.dlss; m.all = memo.all; m.supported = memo.supported; m.reflex = memo.reflex;
                m.frameGenMax = memo.frameGenMax; m.frameGenDynamic = memo.frameGenDynamic;
            });
        HE_LOG_INFO(RHI, "[startup] Streamline: late start %s after %.1f ms (slInit %.1f)", cancelled ? "cancelled" : ok ? "through" : "failed",
                    ms(), initMs);
    });
#endif
}

void StreamlineDlss::remember()
{
    Late& l = late();
    dlssstart::Memo m;
    m.key = l.key;
    fillMemo(m);
    if (!m_initialized || (m_api == Api::Vulkan && (!askNeeds(m.dlss, false) || !askNeeds(m.all, true)))) return;
    if (dlssstart::Memo was; dlssstart::load(l.file, l.key, was))
    {
        m.unfinished = was.unfinished;   // a late start that fails here stays off until the driver changes
        m.frameGenApps = was.frameGenApps;
        if (m == was) return;
    }
    if (!dlssstart::save(l.file, m)) HE_LOG_WARN(RHI, "%s", "Streamline: its answer could not be kept (folder dlssstart), the next start waits again");
}

bool StreamlineDlss::init(Api api)
{
    if (m_tried) return m_initialized && m_api == api;
    m_tried = true;
    m_api = api;
#ifdef HE_HAVE_STREAMLINE
    if (const char* out = leftOut())
    {
        HE_LOG_INFO(RHI, "Streamline: %s", out);
        return false;
    }
    const std::wstring dir = moduleDir();
    const std::wstring path = dir + L"\\sl.interposer.dll";
    // NVIDIA's own check (sl_security.h): a DLL that is not NVIDIA-signed is never loaded.
    if (!sl::security::verifyEmbeddedSignature(path.c_str()))
    {
        HE_LOG_WARN(RHI, "%s", "Streamline: sl.interposer.dll is not signed by NVIDIA — DLSS off");
        return false;
    }
    HMODULE h = LoadLibraryW(path.c_str());
    if (!h)
    {
        HE_LOG_WARN(RHI, "Streamline: sl.interposer.dll did not load (%lu) — DLSS off", GetLastError());
        return false;
    }
    auto* f = new Fns{};
    auto get = [&](auto& slot, const char* name) { slot = reinterpret_cast<std::remove_reference_t<decltype(slot)>>(GetProcAddress(h, name)); };
    get(f->init, "slInit"); get(f->shutdown, "slShutdown"); get(f->isFeatureSupported, "slIsFeatureSupported");
    get(f->setTagForFrame, "slSetTagForFrame"); get(f->setConstants, "slSetConstants"); get(f->evaluateFeature, "slEvaluateFeature");
    get(f->getNewFrameToken, "slGetNewFrameToken"); get(f->setD3DDevice, "slSetD3DDevice"); get(f->upgradeInterface, "slUpgradeInterface");
    get(f->getNativeInterface, "slGetNativeInterface");
    get(f->getFeatureFunction, "slGetFeatureFunction"); get(f->getFeatureRequirements, "slGetFeatureRequirements");
    get(f->getFeatureVersion, "slGetFeatureVersion"); get(f->setVulkanInfo, "slSetVulkanInfo");
    get(f->setFeatureLoaded, "slSetFeatureLoaded");
    get(f->vkGetDeviceProcAddr, "vkGetDeviceProcAddr");
    if (!f->init || !f->shutdown || !f->isFeatureSupported || !f->setTagForFrame || !f->setConstants || !f->evaluateFeature
        || !f->getNewFrameToken || !f->setD3DDevice || !f->upgradeInterface || !f->getFeatureFunction)
    {
        HE_LOG_WARN(RHI, "%s", "Streamline: sl.interposer.dll lacks the Streamline entry points — DLSS off");
        delete f;
        FreeLibrary(h);
        return false;
    }
    static std::wstring s_dir;   // the plugin path must outlive slInit
    s_dir = dir;
    static const wchar_t* s_paths[1];
    s_paths[0] = s_dir.c_str();
    // DLSS Frame Generation and the Reflex + PC Latency markers it requires come with DLSS (HE_DLSS_FG=0: DLSS only).
    static const sl::Feature s_features[] = { sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };
    const uint32_t numFeatures = frameGenAsked(api) ? 4u : 1u;
    m_fgRequested = m_fgLoadedAtInit = numFeatures == 4;
    sl::Preferences pref{};
    pref.showConsole = false;
    pref.logLevel = debugOn() ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    pref.pathsToPlugins = s_paths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = nullptr;
    pref.logMessageCallback = &onLog;
    // Manual hooking: no global redirection of D3D/DXGI/Vulkan (FSR's frame generation swapchain and the debug layer see
    // the native objects). No over-the-air updates: the pinned, signed DLLs beside the engine are what runs.
    // Frame-based tagging: slSetTagForFrame, the tags belong to the frame token they are given with.
    // A DXGI factory proxy of its own instead of a patched v-table on the native factory class (which every factory in the
    // process shares: the adapter query, FSR's frame generation swapchain).
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eUseManualHooking
               | sl::PreferenceFlags::eUseFrameBasedResourceTagging | sl::PreferenceFlags::eUseDXGIFactoryProxy;
    pref.featuresToLoad = s_features;
    pref.numFeaturesToLoad = numFeatures;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "HorizonEngine";
    pref.projectId = "5f0d6c3a-4e2b-4c8e-9a51-7b3d2e8f1c64";
    pref.renderAPI = api == Api::Vulkan ? sl::RenderAPI::eVulkan : api == Api::D3D11 ? sl::RenderAPI::eD3D11 : sl::RenderAPI::eD3D12;
    const sl::Result r = f->init(pref, sl::kSDKVersion);
    if (r != sl::Result::eOk)
    {
        HE_LOG_WARN(RHI, "Streamline: slInit failed (%d, %s) — DLSS off", int(r), resultName(r));
        delete f;
        FreeLibrary(h);
        return false;
    }
    m_module = h;
    m_fns = f;
    m_initialized = true;
    HE_LOG_INFO(RHI, "Streamline %d.%d.%d initialised (%s, manual hooking)", SL_VERSION_MAJOR, SL_VERSION_MINOR, SL_VERSION_PATCH,
                apiName(api));
    return true;
#else
    return false;
#endif
}

void StreamlineDlss::shutdown()
{
    Late& l = late();
    const bool underWay = l.job.stop();
    if (underWay) *this = l.next;   // what it started is shut down here like any other
#ifdef HE_HAVE_STREAMLINE
    else if (m_available && !m_fgUsed)   // a session without it (one with it: setFrameGenLoaded)
        dlssstart::update(l.file, l.key, [](dlssstart::Memo& m) { dlssstart::setFrameGenApp(m, appId(), false); });
#endif
    shutdownNow();
    if (underWay && l.failed) l.trial.failed();
    else if (m_evalFailed)    l.trial.leave();
    else                      l.trial.withdraw();
}

void StreamlineDlss::shutdownNow()
{
#ifdef HE_HAVE_STREAMLINE
    if (m_initialized)
    {
        fns(m_fns).shutdown();
        delete static_cast<Fns*>(m_fns);
        m_fns = nullptr;
        // The interposer stays loaded: the renderer releases the swapchain and queue proxies it made AFTER slShutdown (as
        // Streamline asks), and their code lives in it. The process ends with it.
    }
#endif
    m_initialized = m_available = false;
}

#ifdef HE_HAVE_STREAMLINE
namespace
{
void logSupport(sl::Result r, std::string& version, void* fnsPtr, bool& available)
{
    available = r == sl::Result::eOk;
    if (!available)
    {
        HE_LOG_INFO(RHI, "Streamline: DLSS unavailable on this GPU (%s)", resultName(r));
        return;
    }
    // The feature's own functions exist once the device is known (slSetD3DDevice / slSetVulkanInfo).
    Fns& f = fns(fnsPtr);
    void* fn = nullptr;
    if (f.getFeatureFunction(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", fn) == sl::Result::eOk)
        f.dlssGetOptimalSettings = reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(fn);
    fn = nullptr;
    if (f.getFeatureFunction(sl::kFeatureDLSS, "slDLSSSetOptions", fn) == sl::Result::eOk)
        f.dlssSetOptions = reinterpret_cast<PFun_slDLSSSetOptions*>(fn);
    if (!f.dlssSetOptions)
    {
        available = false;
        HE_LOG_WARN(RHI, "%s", "Streamline: DLSS loaded without its option functions — DLSS off");
        return;
    }
    sl::FeatureVersion v{};
    if (fns(fnsPtr).getFeatureVersion && fns(fnsPtr).getFeatureVersion(sl::kFeatureDLSS, v) == sl::Result::eOk)
        version = std::to_string(v.versionNGX.major) + "." + std::to_string(v.versionNGX.minor) + "." + std::to_string(v.versionNGX.build);
    else
        version = "?";
    HE_LOG_INFO(RHI, "Streamline: DLSS %s available", version.c_str());
}
} // namespace
#endif

bool StreamlineDlss::setD3DDevice(void* nativeDevice, const void* luid, uint32_t luidBytes)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !nativeDevice) return false;
    const sl::Result r = fns(m_fns).setD3DDevice(nativeDevice);
    if (r != sl::Result::eOk)
    {
        HE_LOG_WARN(RHI, "Streamline: slSetD3DDevice failed (%d) — DLSS off", int(r));
        m_available = false;
        return false;
    }
    sl::AdapterInfo ai{};
    ai.deviceLUID = static_cast<uint8_t*>(const_cast<void*>(luid));
    ai.deviceLUIDSizeInBytes = luidBytes;
    logSupport(fns(m_fns).isFeatureSupported(sl::kFeatureDLSS, ai), m_version, m_fns, m_available);
    if (m_available)
        queryReflexAndFrameGen(&ai);
    return m_available;
#else
    (void)nativeDevice; (void)luid; (void)luidBytes;
    return false;
#endif
}

void StreamlineDlss::queryReflexAndFrameGen(const void* adapterInfo)
{
#ifdef HE_HAVE_STREAMLINE
    Fns& f = fns(m_fns);
    if (!m_fgRequested)
    {
        // Loaded at slInit but not usable here (HE_DLSS_FG=0 loads none; a Vulkan device without their needs): unloaded
        // before any swapchain is made, so none gets DLSS-G attached.
        if (f.setFeatureLoaded && m_fgLoadedAtInit)
            for (sl::Feature ft : { sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL })
                f.setFeatureLoaded(ft, false);
        return;
    }
    const sl::AdapterInfo& ai = *static_cast<const sl::AdapterInfo*>(adapterInfo);
    // Reflex and PC Latency first (DLSS-G requires them), then DLSS-G itself; each answers for this adapter.
    if (f.isFeatureSupported(sl::kFeatureReflex, ai) == sl::Result::eOk)
    {
        f.reflexSleep = featureFn<PFun_slReflexSleep>(f, sl::kFeatureReflex, "slReflexSleep");
        f.reflexSetOptions = featureFn<PFun_slReflexSetOptions>(f, sl::kFeatureReflex, "slReflexSetOptions");
        f.pclSetMarker = featureFn<PFun_slPCLSetMarker>(f, sl::kFeaturePCL, "slPCLSetMarker");
        // Reflex's options must be set once (off here); the player's mode / DLSS-G's minimum come with applyReflex.
        sl::ReflexOptions ro{};
        ro.mode = sl::ReflexMode::eOff;
        m_reflex = f.reflexSleep && f.reflexSetOptions && f.pclSetMarker && f.reflexSetOptions(ro) == sl::Result::eOk;
    }
    const sl::Result fg = f.isFeatureSupported(sl::kFeatureDLSS_G, ai);
    if (m_reflex && fg == sl::Result::eOk)
        queryFrameGen();
    else
    {
        HE_LOG_INFO(RHI, "Streamline: DLSS Frame Generation unavailable (%s)", m_reflex ? resultName(fg) : "no Reflex");
        if (f.setFeatureLoaded) f.setFeatureLoaded(sl::kFeatureDLSS_G, false);   // no swapchain gets it attached
    }
#else
    (void)adapterInfo;
#endif
}

void StreamlineDlss::queryFrameGen()
{
#ifdef HE_HAVE_STREAMLINE
    Fns& f = fns(m_fns);
    f.dlssgGetState = featureFn<PFun_slDLSSGGetState>(f, sl::kFeatureDLSS_G, "slDLSSGGetState");
    f.dlssgSetOptions = featureFn<PFun_slDLSSGSetOptions>(f, sl::kFeatureDLSS_G, "slDLSSGSetOptions");
    if (!f.setFeatureLoaded) return;
    sl::DLSSGState st{};
    const bool ok = f.dlssgGetState && f.dlssgSetOptions && f.dlssgGetState(sl::ViewportHandle(0u), st, nullptr) == sl::Result::eOk;
    m_fgMax = 1 + int(std::max<uint32_t>(st.numFramesToGenerateMax, 1u));
    m_fgDynamic = ok && st.bIsDynamicMFGSupported == sl::Boolean::eTrue;
    // Unloaded until the game wants it: the swapchains made meanwhile (the editor's, the game's without FG) are plain.
    if (f.setFeatureLoaded(sl::kFeatureDLSS_G, false) != sl::Result::eOk || !ok) return;
    m_fgLoaded = false;
    m_fgAvailable = true;
    HE_LOG_INFO(RHI, "Streamline: DLSS Frame Generation available (up to %dx%s)", m_fgMax, m_fgDynamic ? ", dynamic" : "");
#endif
}

void StreamlineDlss::inputPoint()
{
#ifdef HE_HAVE_STREAMLINE
    // A frame started here and not rendered yet (an event-driven loop that skipped its Render) keeps its token: one
    // sleep and one simulation start per rendered frame.
    if (m_inputFrame || !m_initialized || m_latencySuspended) return;
    if (startFrame(++m_frameIndex)) m_inputFrame = true;
#endif
}

bool StreamlineDlss::startFrame(uint32_t frameIndex)
{
#ifdef HE_HAVE_STREAMLINE
    m_token = nullptr;
    Fns& f = fns(m_fns);
    sl::FrameToken* token = nullptr;
    if (f.getNewFrameToken(token, &frameIndex) != sl::Result::eOk || !token) return false;
    m_token = token;
    if (m_reflex) f.reflexSleep(*token);   // Reflex's frame start (called whether low latency is on or off)
    marker(Marker::SimulationStart);
    return true;
#else
    (void)frameIndex;
    return false;
#endif
}

void StreamlineDlss::beginFrame(uint32_t frameIndex)
{
#ifdef HE_HAVE_STREAMLINE
    if (m_initialized && !m_evalFailed) late().trial.frame();
    if (m_inputFrame && !m_latencySuspended)
    {
        m_inputFrame = false;   // the token, sleep and simulation start came before the input (inputPoint)
        return;
    }
    m_inputFrame = false;
    m_token = nullptr;
    if (!m_initialized || m_latencySuspended) return;
    m_frameIndex = std::max(m_frameIndex + 1, frameIndex);   // one rising index whichever path starts the frame
    startFrame(m_frameIndex);
#else
    (void)frameIndex;
#endif
}

void StreamlineDlss::marker(Marker m)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !m_reflex || !m_token) return;
    static const sl::PCLMarker map[] = { sl::PCLMarker::eSimulationStart, sl::PCLMarker::eSimulationEnd,
                                         sl::PCLMarker::eRenderSubmitStart, sl::PCLMarker::eRenderSubmitEnd,
                                         sl::PCLMarker::ePresentStart, sl::PCLMarker::ePresentEnd };
    fns(m_fns).pclSetMarker(map[int(m)], *static_cast<sl::FrameToken*>(m_token));
#else
    (void)m;
#endif
}

bool StreamlineDlss::setFrameGenLoaded(bool loaded)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_fgAvailable || loaded == m_fgLoaded) return m_fgAvailable;
    Fns& f = fns(m_fns);
    if (!loaded) frameGenSetMode(1);
    if (f.setFeatureLoaded(sl::kFeatureDLSS_G, loaded) != sl::Result::eOk)
    {
        HE_LOG_WARN(RHI, "Streamline: DLSS Frame Generation could not be %s", loaded ? "loaded" : "unloaded");
        return false;
    }
    m_fgLoaded = loaded;
    if (loaded && !m_fgUsed)
    {
        m_fgUsed = true;   // noted at once, not at the end: a session that ends badly with it is the one that matters
        dlssstart::update(late().file, late().key, [](dlssstart::Memo& m) { dlssstart::setFrameGenApp(m, appId(), true); });
    }
    m_fgMode = 1;
    m_fgModeDynamic = false;
    m_fgUiTagged = m_fgUiOpt = false;
    applyReflex();   // at least on while frame generation runs (NVIDIA's requirement)
    HE_LOG_INFO(RHI, "Streamline: DLSS Frame Generation %s", loaded ? "loaded (swapchain made again)" : "unloaded");
    return true;
#else
    (void)loaded;
    return false;
#endif
}

void StreamlineDlss::setReflexMode(int mode)
{
    m_reflexWanted = std::clamp(mode, 0, 2);
    applyReflex();
}

void StreamlineDlss::suspendLatency(bool suspended)
{
    if (suspended == m_latencySuspended) return;
    m_latencySuspended = suspended;
    applyReflex();
}

void StreamlineDlss::applyReflex()
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !m_reflex) return;
    const int mode = m_latencySuspended ? 0 : m_fgLoaded ? std::max(m_reflexWanted, 1) : m_reflexWanted;
    if (mode == m_reflexApplied) return;
    sl::ReflexOptions ro{};
    ro.mode = mode == 2 ? sl::ReflexMode::eLowLatencyWithBoost : mode == 1 ? sl::ReflexMode::eLowLatency : sl::ReflexMode::eOff;
    if (fns(m_fns).reflexSetOptions(ro) != sl::Result::eOk) return;
    m_reflexApplied = mode;
    static const char* names[] = { "off", "on", "on + boost" };
    HE_LOG_INFO(RHI, "Streamline: Reflex low latency %s", names[mode]);
#endif
}

bool StreamlineDlss::frameGenTag(const FrameGenTags& t)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_fgLoaded || !m_token || !t.depth.native || !t.motion.native || !t.hudless.native) return false;
    auto res = [&](const Image& i) {
        sl::Resource r(sl::ResourceType::eTex2d, i.native, nullptr, i.view, i.state);
        r.width = i.width; r.height = i.height; r.nativeFormat = i.format; r.mipLevels = 1; r.arrayLayers = 1; r.usage = i.usage;
        return r;
    };
    sl::Resource depth = res(t.depth), mvec = res(t.motion), hudless = res(t.hudless), ui = res(t.ui);
    const sl::Extent renderExt{ 0, 0, t.renderW, t.renderH }, displayExt{ 0, 0, t.displayW, t.displayH };
    // Valid until Present: the renderer leaves them alone until the next frame starts (NVIDIA's first choice).
    const sl::ResourceTag tags[] = {
        sl::ResourceTag(&depth,   sl::kBufferTypeDepth,          sl::ResourceLifecycle::eValidUntilPresent, &renderExt),
        sl::ResourceTag(&mvec,    sl::kBufferTypeMotionVectors,  sl::ResourceLifecycle::eValidUntilPresent, &renderExt),
        sl::ResourceTag(&hudless, sl::kBufferTypeHUDLessColor,   sl::ResourceLifecycle::eValidUntilPresent, &displayExt),
        sl::ResourceTag(&ui,      sl::kBufferTypeUIColorAndAlpha, sl::ResourceLifecycle::eValidUntilPresent, &displayExt),
    };
    m_fgUiTagged = t.ui.native != nullptr;   // frameGenSetMode turns UI recomposition on with it
    return fns(m_fns).setTagForFrame(*static_cast<sl::FrameToken*>(m_token), sl::ViewportHandle(0u), tags,
                                     m_fgUiTagged ? 4u : 3u, t.cmd) == sl::Result::eOk;
#else
    (void)t;
    return false;
#endif
}

bool StreamlineDlss::frameGenSetMode(int multiplier, bool dynamic)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_fgLoaded) return multiplier <= 1;
    multiplier = std::clamp(multiplier, 1, m_fgMax);
    dynamic = dynamic && m_fgDynamic && multiplier > 1;
    if (multiplier == m_fgMode && dynamic == m_fgModeDynamic && m_fgUiTagged == m_fgUiOpt) return true;
    sl::DLSSGOptions o{};
    // Dynamic: DLSS-G chooses the multiplier each frame to meet the display's rate (dynamicTargetFrameRate 0 = the
    // refresh it detects); numFramesToGenerate is then the most it may generate.
    o.mode = multiplier <= 1 ? sl::DLSSGMode::eOff : dynamic ? sl::DLSSGMode::eDynamic : sl::DLSSGMode::eOn;
    o.numFramesToGenerate = uint32_t(std::max(1, multiplier - 1));
    o.dynamicTargetFrameRate = 0.0f;
    o.flags = sl::DLSSGFlags::eRetainResourcesWhenOff;
    // With the UI buffer beside the hudless one: the UI interpolated apart and composited after, and a fullscreen menu
    // switches generation off by itself (both need that buffer).
    if (m_fgUiTagged)
    {
        o.flags = o.flags | sl::DLSSGFlags::eEnableFullscreenMenuDetection;
        o.enableUserInterfaceRecomposition = sl::Boolean::eTrue;
    }
    if (fns(m_fns).dlssgSetOptions(sl::ViewportHandle(0u), o) != sl::Result::eOk) return false;
    m_fgMode = multiplier;
    m_fgModeDynamic = dynamic;
    m_fgUiOpt = m_fgUiTagged;
    HE_LOG_INFO(RHI, "Streamline: DLSS Frame Generation %s%s%s", multiplier > 1 ? (std::to_string(multiplier) + "x").c_str() : "off",
                dynamic ? " (dynamic, at most)" : "", m_fgUiTagged ? " (UI recomposition)" : "");
    return true;
#else
    (void)multiplier; (void)dynamic;
    return false;
#endif
}

bool StreamlineDlss::frameGenState(FrameGenState& s)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_fgLoaded) return false;
    sl::DLSSGState st{};
    if (fns(m_fns).dlssgGetState(sl::ViewportHandle(0u), st, nullptr) != sl::Result::eOk) return false;
    s.status = uint32_t(st.status); s.presented = st.numFramesActuallyPresented; s.maxGenerate = st.numFramesToGenerateMax;
    return true;
#else
    (void)s;
    return false;
#endif
}

bool StreamlineDlss::upgradeInterface(void** iface)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !iface || !*iface) return false;
    void* before = *iface;
    if (fns(m_fns).upgradeInterface(iface) == sl::Result::eOk && *iface) return true;
    *iface = before;
    return false;
#else
    (void)iface;
    return false;
#endif
}

void* StreamlineDlss::nativeInterface(void* proxy)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !proxy || !fns(m_fns).getNativeInterface) return nullptr;
    void* native = nullptr;
    if (fns(m_fns).getNativeInterface(proxy, &native) != sl::Result::eOk || !native || native == proxy) return nullptr;
    return native;
#else
    (void)proxy;
    return nullptr;
#endif
}

bool StreamlineDlss::vkRequirements(VkRequirements& out, bool frameGen)
{
#ifdef HE_HAVE_STREAMLINE
    frameGen = frameGen && m_fgRequested;
    static dlssstart::Needs s_needs[2];   // DLSS alone, all
    static std::vector<const char*> s_ptr[2][4];
    dlssstart::Needs& n = s_needs[frameGen];
    if (m_initialized) { if (!askNeeds(n, frameGen)) return false; }
    else if (late().known) n = frameGen ? late().memo.all : late().memo.dlss;   // Plan::Late: the remembered lists
    else return false;
    auto ptrs = [&](int k, const std::vector<std::string>& v) {
        std::vector<const char*>& p = s_ptr[frameGen][k];
        p.clear();
        for (const std::string& s : v) p.push_back(s.c_str());
        return p.data();
    };
    out.instanceExtensions = ptrs(0, n.instance); out.numInstanceExtensions = uint32_t(n.instance.size());
    out.deviceExtensions = ptrs(1, n.device);     out.numDeviceExtensions = uint32_t(n.device.size());
    out.features12 = ptrs(2, n.features12);       out.numFeatures12 = uint32_t(n.features12.size());
    out.features13 = ptrs(3, n.features13);       out.numFeatures13 = uint32_t(n.features13.size());
    out.graphicsQueues = n.graphicsQueues; out.computeQueues = n.computeQueues;
    if (frameGen)
    {
        auto join = [](const std::vector<std::string>& v) { std::string s; for (const std::string& e : v) s += " " + e; return s.empty() ? std::string(" -") : s; };
        HE_LOG_INFO(RHI, "Streamline (Vulkan, DLSS + DLSS-G + Reflex + PCL) instance:%s", join(n.instance).c_str());
        HE_LOG_INFO(RHI, "Streamline (Vulkan, DLSS + DLSS-G + Reflex + PCL) device:%s", join(n.device).c_str());
        HE_LOG_INFO(RHI, "Streamline (Vulkan, DLSS + DLSS-G + Reflex + PCL) 1.2:%s; 1.3:%s; +%u graphics +%u compute queues",
                    join(n.features12).c_str(), join(n.features13).c_str(), out.graphicsQueues, out.computeQueues);
    }
    return true;
#else
    (void)out; (void)frameGen;
    return false;
#endif
}

bool StreamlineDlss::askNeeds(dlssstart::Needs& out, bool frameGen)
{
    out = {};
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !fns(m_fns).getFeatureRequirements) return false;
    // The lists are the union over the features asked about, the queues their sum.
    auto add = [](std::vector<std::string>& v, const char* const* list, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i)
            if (std::find(v.begin(), v.end(), list[i]) == v.end()) v.push_back(list[i]);
    };
    static const sl::Feature feats[] = { sl::kFeatureDLSS, sl::kFeatureDLSS_G, sl::kFeatureReflex, sl::kFeaturePCL };
    const uint32_t count = frameGen && m_fgLoadedAtInit ? 4u : 1u;
    for (uint32_t k = 0; k < count; ++k)
    {
        sl::FeatureRequirements req{};
        if (fns(m_fns).getFeatureRequirements(feats[k], req) != sl::Result::eOk) return false;
        add(out.instance, req.vkInstanceExtensions, req.vkNumInstanceExtensions);
        add(out.device, req.vkDeviceExtensions, req.vkNumDeviceExtensions);
        add(out.features12, req.vkFeatures12, req.vkNumFeatures12);
        add(out.features13, req.vkFeatures13, req.vkNumFeatures13);
        out.graphicsQueues += req.vkNumGraphicsQueuesRequired;
        out.computeQueues += req.vkNumComputeQueuesRequired;
    }
    return true;
#else
    (void)frameGen;
    return false;
#endif
}

bool StreamlineDlss::setVulkanInfo(void* instance, void* physicalDevice, void* device, uint32_t graphicsFamily,
                                   uint32_t graphicsIndex, uint32_t computeFamily, uint32_t computeIndex)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !fns(m_fns).setVulkanInfo) return false;
    sl::VulkanInfo vi{};
    vi.instance = static_cast<VkInstance>(instance);
    vi.physicalDevice = static_cast<VkPhysicalDevice>(physicalDevice);
    vi.device = static_cast<VkDevice>(device);
    vi.graphicsQueueFamily = graphicsFamily; vi.graphicsQueueIndex = graphicsIndex;
    vi.computeQueueFamily = computeFamily;   vi.computeQueueIndex = computeIndex;
    const sl::Result r = fns(m_fns).setVulkanInfo(vi);
    if (r != sl::Result::eOk)
    {
        HE_LOG_WARN(RHI, "Streamline: slSetVulkanInfo failed (%d) — DLSS off", int(r));
        m_available = false;
        return false;
    }
    sl::AdapterInfo ai{};
    ai.vkPhysicalDevice = physicalDevice;
    logSupport(fns(m_fns).isFeatureSupported(sl::kFeatureDLSS, ai), m_version, m_fns, m_available);
    if (m_available)
        queryReflexAndFrameGen(&ai);
    return m_available;
#else
    (void)instance; (void)physicalDevice; (void)device; (void)graphicsFamily; (void)graphicsIndex; (void)computeFamily; (void)computeIndex;
    return false;
#endif
}

void* StreamlineDlss::vkDeviceProc(void* device, const char* name)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !fns(m_fns).vkGetDeviceProcAddr) return nullptr;
    return reinterpret_cast<void*>(fns(m_fns).vkGetDeviceProcAddr(static_cast<VkDevice>(device), name));
#else
    (void)device; (void)name;
    return nullptr;
#endif
}

bool StreamlineDlss::vkCreateWin32Surface(void* instance, void* hwnd, void** surface)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_initialized || !m_fgRequested || !m_module || !instance || !hwnd) return false;
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(static_cast<HMODULE>(m_module), "vkGetInstanceProcAddr"));
    auto create = gipa ? reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(gipa(static_cast<VkInstance>(instance), "vkCreateWin32SurfaceKHR"))
                       : nullptr;
    if (!create) return false;
    VkWin32SurfaceCreateInfoKHR ci{ VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = static_cast<HWND>(hwnd);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    if (create(static_cast<VkInstance>(instance), &ci, nullptr, &s) != VK_SUCCESS) return false;
    *surface = reinterpret_cast<void*>(s);
    return true;
#else
    (void)instance; (void)hwnd; (void)surface;
    return false;
#endif
}

bool StreamlineDlss::renderRange(float scale, uint32_t displayW, uint32_t displayH, RenderRange& out)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_available || !fns(m_fns).dlssGetOptimalSettings) return false;
    sl::DLSSOptions o{};
    o.mode = modeFor(scale);
    o.outputWidth = displayW; o.outputHeight = displayH;
    sl::DLSSOptimalSettings s{};
    if (fns(m_fns).dlssGetOptimalSettings(o, s) != sl::Result::eOk) return false;
    out = { s.optimalRenderWidth, s.optimalRenderHeight, s.renderWidthMin, s.renderHeightMin, s.renderWidthMax, s.renderHeightMax };
    return true;
#else
    (void)scale; (void)displayW; (void)displayH; (void)out;
    return false;
#endif
}

bool StreamlineDlss::evaluate(const Eval& e)
{
#ifdef HE_HAVE_STREAMLINE
    if (!m_available || !e.cmd || !e.color.native || !e.depth.native || !e.motion.native || !e.output.native) return false;
    Fns& f = fns(m_fns);
    // Said once: a start that reports success and a frame that is then not drawn with DLSS must not look alike in the log.
    auto failed = [this](const char* step, sl::Result r) {
        if (!m_evalFailed) HE_LOG_WARN(RHI, "Streamline: DLSS %s failed (%d)", step, int(r));
        m_evalFailed = true;
        return false;
    };
    // The frame's token (beginFrame), so the constants pair with DLSS-G's tags and the present; else one of its own.
    sl::FrameToken* token = static_cast<sl::FrameToken*>(m_token);
    if (!token)
        if (const sl::Result r = f.getNewFrameToken(token, &e.frameIndex); r != sl::Result::eOk || !token) return failed("frame token", r);
    const sl::ViewportHandle vp(0u);

    sl::Constants c{};
    c.cameraViewToClip = rowsOf(e.viewToClip);
    c.clipToCameraView = rowsOf(glm::inverse(e.viewToClip));
    c.clipToLensClip = rowsOf(glm::mat4(1.0f));
    c.clipToPrevClip = rowsOf(e.clipToPrevClip);
    c.prevClipToClip = rowsOf(glm::inverse(e.clipToPrevClip));
    c.jitterOffset = { e.jitter.x, e.jitter.y };
    c.mvecScale = { e.mvecScale.x, e.mvecScale.y };
    c.cameraPinholeOffset = { 0.0f, 0.0f };
    c.cameraPos = { e.camPos.x, e.camPos.y, e.camPos.z };
    c.cameraUp = { e.camUp.x, e.camUp.y, e.camUp.z };
    c.cameraRight = { e.camRight.x, e.camRight.y, e.camRight.z };
    c.cameraFwd = { e.camFwd.x, e.camFwd.y, e.camFwd.z };
    c.cameraNear = e.nearZ; c.cameraFar = e.farZ; c.cameraFOV = e.fovY; c.cameraAspectRatio = e.aspect;
    c.depthInverted = sl::Boolean::eFalse;
    c.cameraMotionIncluded = sl::Boolean::eTrue;
    c.motionVectors3D = sl::Boolean::eFalse;
    c.reset = e.reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;
    c.orthographicProjection = sl::Boolean::eFalse;
    c.motionVectorsDilated = sl::Boolean::eFalse;
    c.motionVectorsJittered = sl::Boolean::eFalse;
    if (const sl::Result r = f.setConstants(c, *token, vp); r != sl::Result::eOk) return failed("constants", r);

    // Options on a change only: the mode follows the engine's scale, the output the display size.
    const sl::DLSSMode mode = modeFor(e.scale);
    if (uint32_t(mode) != m_mode || e.displayW != m_optW || e.displayH != m_optH)
    {
        sl::DLSSOptions o{};
        o.mode = mode;
        o.outputWidth = e.displayW; o.outputHeight = e.displayH;
        o.colorBuffersHDR = sl::Boolean::eTrue;          // linear HDR, before the tonemap
        o.useAutoExposure = sl::Boolean::eTrue;          // no exposure texture (the engine's exposure is a fixed 1)
        if (const sl::Result r = f.dlssSetOptions(vp, o); r != sl::Result::eOk) return failed("options", r);   // there: logSupport
        m_mode = uint32_t(mode); m_optW = e.displayW; m_optH = e.displayH;
        static const char* names[] = { "off", "Performance", "Balanced", "Quality", "Ultra Performance", "Ultra Quality", "DLAA" };
        HE_LOG_INFO(RHI, "Streamline: DLSS %s %s (%ux%u -> %ux%u)", m_version.c_str(), names[uint32_t(mode) < 7 ? uint32_t(mode) : 0],
                    e.renderW, e.renderH, e.displayW, e.displayH);
    }

    auto res = [&](const Image& i) {
        sl::Resource r(sl::ResourceType::eTex2d, i.native, nullptr, i.view, i.state);
        r.width = i.width; r.height = i.height; r.nativeFormat = i.format; r.mipLevels = 1; r.arrayLayers = 1; r.usage = i.usage;
        return r;
    };
    sl::Resource colorIn = res(e.color), colorOut = res(e.output), depth = res(e.depth), mvec = res(e.motion);
    const sl::Extent renderExt{ 0, 0, e.renderW, e.renderH }, displayExt{ 0, 0, e.displayW, e.displayH };
    const sl::ResourceTag tags[] = {
        sl::ResourceTag(&colorIn,  sl::kBufferTypeScalingInputColor,  sl::ResourceLifecycle::eValidUntilPresent, &renderExt),
        sl::ResourceTag(&colorOut, sl::kBufferTypeScalingOutputColor, sl::ResourceLifecycle::eValidUntilPresent, &displayExt),
        sl::ResourceTag(&depth,    sl::kBufferTypeDepth,              sl::ResourceLifecycle::eValidUntilPresent, &renderExt),
        sl::ResourceTag(&mvec,     sl::kBufferTypeMotionVectors,      sl::ResourceLifecycle::eValidUntilPresent, &renderExt),
    };
    if (const sl::Result r = f.setTagForFrame(*token, vp, tags, 4, e.cmd); r != sl::Result::eOk) return failed("tags", r);
    const sl::BaseStructure* inputs[] = { &vp };
    // eWarnOutOfVRAM stands in for eOk: DLSS did draw, the memory budget is used up (another game beside this one is enough).
    // Taken for a failure the frame went out with DLSS's jitter and without its image, for as long as memory was short.
    if (const sl::Result r = f.evaluateFeature(sl::kFeatureDLSS, *token, inputs, 1, e.cmd); r != sl::Result::eOk && r != sl::Result::eWarnOutOfVRAM)
        return failed("evaluate", r);
    static bool s_drawn = false;
    if (!s_drawn) { s_drawn = true; HE_LOG_INFO(RHI, "%s", "[startup] Streamline: the first frame drawn with DLSS"); }
    return true;
#else
    (void)e;
    return false;
#endif
}
} // namespace HE
