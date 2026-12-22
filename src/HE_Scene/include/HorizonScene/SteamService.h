#pragma once
#include <Types/Defines.h>
#include <filesystem>

// The Steamworks runtime's lifecycle (Hive #359). One per process, main thread
// only. Built without the SDK (HE_HAVE_STEAMWORKS off) or without a running
// Steam client, init() returns false and every other call does nothing, so
// callers need no #ifdef and this header is the same either way.
namespace HE {

class HE_API SteamService
{
public:
    SteamService() = default;
    ~SteamService() { shutdown(); }

    SteamService(const SteamService&)            = delete;
    SteamService& operator=(const SteamService&) = delete;

    // Whether this binary contains the Steam path at all.
    static bool compiledIn();

    // Loads steam_api from beside the engine library and initialises it. False =
    // unavailable (logged once here), and the engine carries on. Call it before
    // the graphics device exists: the Steam overlay hooks the device's creation.
    // `devAppIdDir` is for development builds only: see writeDevAppIdFile.
    bool init(const std::filesystem::path& devAppIdDir = {});

    // Delivers Steam's pending callbacks; once per frame.
    void runCallbacks() { if (m_runCallbacks) m_runCallbacks(); }

    // Safe after a failed or missing init, and twice.
    void shutdown();

    bool available() const { return m_runCallbacks != nullptr; }

    // Writes `dir`/steam_appid.txt with Valve's test AppID 480 (Spacewar), which
    // lets a build that Steam did not start initialise. An existing file is left
    // alone. Never for a shipped game: it would run as Spacewar.
    static bool writeDevAppIdFile(const std::filesystem::path& dir);

private:
    void (*m_runCallbacks)() = nullptr;   // set together, only after a successful init
    void (*m_shutdown)()     = nullptr;
};

} // namespace HE
