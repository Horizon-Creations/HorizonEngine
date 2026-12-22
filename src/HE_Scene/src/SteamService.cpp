#include "HorizonScene/SteamService.h"

#include <Diagnostics/Log.h>

#include <fstream>
#include <system_error>

#if defined(HE_HAVE_STEAMWORKS)
#include <steam/steam_api.h>
#include <steam/steam_api_flat.h>
#include "SharedLibrary.h"
#endif

namespace HE {

#if defined(HE_HAVE_STEAMWORKS)
namespace {
#if defined(_WIN32)
constexpr const char* kSteamLibName = "steam_api64.dll";
#elif defined(__APPLE__)
constexpr const char* kSteamLibName = "libsteam_api.dylib";
#else
constexpr const char* kSteamLibName = "libsteam_api.so";
#endif
} // namespace
#endif

bool SteamService::writeDevAppIdFile(const std::filesystem::path& dir)
{
    const std::filesystem::path file = dir / "steam_appid.txt";
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) return true;   // a developer's own AppID
    std::ofstream out(file);
    out << "480";
    out.close();
    return !out.fail();
}

#if defined(HE_HAVE_STEAMWORKS)

bool SteamService::compiledIn() { return true; }

bool SteamService::init(const std::filesystem::path& devAppIdDir)
{
    if (available()) return true;

    // Loaded at run time, never linked: a missing library must leave the engine
    // running. Never unloaded either, the overlay hooks stay in the process.
    const std::string dir  = sharedlib::moduleDirectory();
    const std::string path = dir.empty() ? std::string(kSteamLibName) : dir + "/" + kSteamLibName;
    const sharedlib::LibHandle lib = sharedlib::openLibrary(path);
    if (!lib)
    {
        HE_LOG_WARN(Core, "Steam: unavailable (could not load %s)", path.c_str());
        return false;
    }
    // SteamAPI_InitFlat is SteamAPI_Init as the library exports it (SDK 1.59+).
    // The plain name is taken to be inline in steam_api.h, so not loadable by
    // name; not checked against a real SDK.
    const auto initFlat = reinterpret_cast<decltype(&::SteamAPI_InitFlat)>(sharedlib::findSymbol(lib, "SteamAPI_InitFlat"));
    const auto run      = reinterpret_cast<decltype(&::SteamAPI_RunCallbacks)>(sharedlib::findSymbol(lib, "SteamAPI_RunCallbacks"));
    const auto stop     = reinterpret_cast<decltype(&::SteamAPI_Shutdown)>(sharedlib::findSymbol(lib, "SteamAPI_Shutdown"));
    if (!initFlat || !run || !stop)
    {
        HE_LOG_WARN(Core, "Steam: unavailable (%s lacks the SDK 1.59 entry points)", path.c_str());
        return false;
    }

    // The SDK looks for it in the working directory, which is the executable's
    // folder for a build started from there.
    if (!devAppIdDir.empty() && !writeDevAppIdFile(devAppIdDir))
        HE_LOG_WARN(Core, "Steam: could not write steam_appid.txt into %s", devAppIdDir.string().c_str());

    SteamErrMsg error = {};
    if (initFlat(&error) != k_ESteamAPIInitResult_OK)
    {
        HE_LOG_WARN(Core, "Steam: unavailable (%s)", error);
        return false;
    }
    m_runCallbacks = run;
    m_shutdown     = stop;
    HE_LOG_INFO(Core, "%s", "Steam: initialised");
    return true;
}

#else

bool SteamService::compiledIn() { return false; }

bool SteamService::init(const std::filesystem::path&)
{
    HE_LOG_INFO(Core, "%s", "Steam: unavailable (built without the Steamworks SDK)");
    return false;
}

#endif

void SteamService::shutdown()
{
    if (m_shutdown) m_shutdown();
    m_shutdown     = nullptr;
    m_runCallbacks = nullptr;
}

} // namespace HE
