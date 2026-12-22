#include "doctest.h"
#include <HorizonScene/SteamService.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

// The lifecycle's unavailable side. A real init needs the SDK and a running
// Steam client, so init() is only called where the build cannot reach either.

namespace fs = std::filesystem;

namespace {
fs::path freshDir()
{
    const fs::path dir = fs::temp_directory_path() /
        ("he_steam_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    return dir;
}
std::string read(const fs::path& file)
{
    std::ifstream in(file);
    std::string s;
    in >> s;
    return s;
}
} // namespace

TEST_CASE("SteamService: never initialised is unavailable and every call is safe")
{
    HE::SteamService steam;
    CHECK_FALSE(steam.available());
    steam.runCallbacks();
    steam.shutdown();
    steam.shutdown();
    CHECK_FALSE(steam.available());
}

TEST_CASE("SteamService: a failed init leaves it unavailable and writes nothing without the SDK")
{
    if (HE::SteamService::compiledIn()) return;   // could really reach a Steam client
    const fs::path dir = freshDir();
    HE::SteamService steam;
    CHECK_FALSE(steam.init(dir));
    CHECK_FALSE(steam.available());
    CHECK_FALSE(fs::exists(dir / "steam_appid.txt"));
    steam.runCallbacks();
    steam.shutdown();
    fs::remove_all(dir);
}

TEST_CASE("SteamService: the dev steam_appid.txt never replaces a developer's own")
{
    const fs::path dir = freshDir();
    CHECK(HE::SteamService::writeDevAppIdFile(dir));
    CHECK(read(dir / "steam_appid.txt") == "480");

    std::ofstream(dir / "steam_appid.txt") << "1234";
    CHECK(HE::SteamService::writeDevAppIdFile(dir));
    CHECK(read(dir / "steam_appid.txt") == "1234");

    CHECK_FALSE(HE::SteamService::writeDevAppIdFile(dir / "missing"));
    fs::remove_all(dir);
}
