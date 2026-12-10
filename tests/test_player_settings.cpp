// The player's settings (Thema 85, Schritt 5): the store behind a settings
// menu — deadzone, stick look, VSync, fullscreen, volume — its hooks into the
// application, and its persistence through prefs.
#include "doctest.h"
#include "TestFsUtil.h"
#include <HorizonScene/EngineApi.h>
#include <Engine/Settings/Settings.h>
#include <Types/TypeRegistry.h>
#include <HorizonScene/AudioEngine.h>
#include <Renderer/IRenderer.h>
#include <nlohmann/json.hpp>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace HE::impl;
using HorizonCode::Value;

namespace {

// What an application would do with the hooks, written down instead of done.
struct Recorder
{
    float dz = -1.0f;
    int   vsyncCalls = 0, displayCalls = 0;
    bool  vsync = true;
    HE::WindowMode mode = HE::WindowMode::Windowed;
    std::optional<settings::DisplayMode> exclusive;
    std::vector<std::string> volumes;   // "bus gain" / "bus project"

    settings::Host host()
    {
        settings::Host h;
        h.stickDeadzone = 0.15f;
        h.vsync         = true;
        h.windowMode    = HE::WindowMode::Windowed;
        h.applyStickDeadzone = [this](float v) { dz = v; };
        h.applyVSync         = [this](bool on) { ++vsyncCalls; vsync = on; };
        h.applyDisplay = [this](HE::WindowMode m, const std::optional<settings::DisplayMode>& r)
        { ++displayCalls; mode = m; exclusive = r; };
        h.displayModes     = [] { return std::vector<settings::DisplayMode>{ { 2560, 1440, 144.0f }, { 1920, 1080, 60.0f } }; };
        h.windowResolution = [] { return settings::DisplayMode{ 1280, 720, 60.0f }; };
        h.applyVolume = [this](const std::string& bus, std::optional<float> v)
        {
            volumes.push_back(bus + (v ? " " + std::to_string(*v) : std::string(" project")));
        };
        h.buses = [] { return std::vector<std::string>{ "Music", "SFX" }; };
        return h;
    }
};

// Start from nothing and leave nothing: the store is process-wide, and the
// camera rig reads it every frame in every other test.
struct Clean
{
    Clean()  { settings::uninstall(); settings::resetToDefaults(); }
    ~Clean() { settings::uninstall(); settings::resetToDefaults(); }
};

std::vector<Value> call(const char* id, const std::vector<Value>& args = {})
{
    const ApiFn* fn = find(id);
    REQUIRE_MESSAGE(fn != nullptr, id);
    Ctx ctx;
    return fn->invoke(ctx, args);
}

} // namespace

TEST_CASE("Player settings: nothing chosen answers the application's values")
{
    Clean clean;
    // No host at all (edit mode, a test): the engine's own defaults.
    CHECK(input::stickDeadzone() == doctest::Approx(0.15f));
    CHECK(camera::stickSensitivityScale() == doctest::Approx(1.0f));
    CHECK_FALSE(camera::stickInvertY());
    CHECK(app::vsync());
    CHECK(settings::windowMode() == HE::WindowMode::Windowed);
    CHECK(settings::volume("Music") == doctest::Approx(1.0f));
    CHECK(settings::resolution() == settings::DisplayMode{});
    CHECK(settings::availableResolutions().empty());
    CHECK(settings::mouseSensitivityScale() == doctest::Approx(1.0f));
    CHECK_FALSE(settings::mouseInvertY());

    // A host: its base values, and install applies them once.
    Recorder rec;
    settings::Host h = rec.host();
    h.stickDeadzone = 0.2f;
    h.vsync         = false;
    h.windowMode    = HE::WindowMode::Fullscreen;
    settings::install(std::move(h));
    CHECK(rec.dz == doctest::Approx(0.2f));
    CHECK(rec.vsyncCalls == 1);
    CHECK_FALSE(rec.vsync);
    CHECK(rec.displayCalls == 1);
    CHECK(rec.mode == HE::WindowMode::Fullscreen);
    CHECK_FALSE(rec.exclusive.has_value());   // desktop fullscreen until a mode is chosen
    CHECK(rec.volumes.empty());   // no bus the player set, nothing to hand back
    CHECK(input::stickDeadzone() == doctest::Approx(0.2f));
    CHECK_FALSE(app::vsync());
    CHECK(settings::windowMode() == HE::WindowMode::Fullscreen);
    // The player's layer is a factor on the bus: 1 until set, whatever the bus is at.
    CHECK(settings::volume("Music") == doctest::Approx(1.0f));
    CHECK(settings::buses() == std::vector<std::string>{ settings::kMaster, "Music", "SFX" });
}

TEST_CASE("Player settings: the rows apply at once, clamp, and refuse NaN")
{
    Clean clean;
    Recorder rec;
    settings::install(rec.host());

    call("Settings.Controls.setStickDeadzone", { Value::ofFloat(0.3f) });
    CHECK(rec.dz == doctest::Approx(0.3f));
    CHECK(call("Settings.Controls.stickDeadzone")[0].f == doctest::Approx(0.3f));
    call("Settings.Controls.setStickDeadzone", { Value::ofFloat(4.0f) });
    CHECK(rec.dz == doctest::Approx(0.9f));
    call("Settings.Controls.setStickDeadzone", { Value::ofFloat(-1.0f) });
    CHECK(rec.dz == doctest::Approx(0.0f));
    input::setStickDeadzone(std::nanf(""));
    CHECK(input::stickDeadzone() == doctest::Approx(0.0f));   // unchanged

    call("Settings.Controls.setStickLookSensitivity", { Value::ofFloat(0.0f) });
    CHECK(call("Settings.Controls.stickLookSensitivity")[0].f == doctest::Approx(0.05f));
    call("Settings.Controls.setStickLookSensitivity", { Value::ofFloat(100.0f) });
    CHECK(camera::stickSensitivityScale() == doctest::Approx(10.0f));
    call("Settings.Controls.setStickLookInvertY", { Value::ofBool(true) });
    CHECK(call("Settings.Controls.isStickLookInvertY")[0].b);
    call("Settings.Controls.setMouseLookSensitivity", { Value::ofFloat(20.0f) });
    CHECK(call("Settings.Controls.mouseLookSensitivity")[0].f == doctest::Approx(10.0f));
    call("Settings.Controls.setMouseLookInvertY", { Value::ofBool(true) });
    CHECK(call("Settings.Controls.isMouseLookInvertY")[0].b);

    call("Settings.Display.setVSync", { Value::ofBool(false) });
    CHECK_FALSE(rec.vsync);
    CHECK_FALSE(call("Settings.Display.isVSyncEnabled")[0].b);

    call("Settings.Audio.setVolume", { Value::ofString("Music"), Value::ofFloat(0.5f) });
    call("Settings.Audio.setVolume", { Value::ofString("Master"), Value::ofFloat(3.0f) });   // clamped
    call("Settings.Audio.setVolume", { Value::ofString("Nope"), Value::ofFloat(0.5f) });     // not a bus: warned
    call("Settings.Audio.setVolume", { Value::ofString("Music"), Value::ofFloat(std::nanf("")) });
    REQUIRE(rec.volumes.size() == 2);
    CHECK(rec.volumes[0] == "Music " + std::to_string(0.5f));
    CHECK(rec.volumes[1] == std::string(settings::kMaster) + " " + std::to_string(2.0f));
    CHECK(call("Settings.Audio.volume", { Value::ofString("Music") })[0].f == doctest::Approx(0.5f));
    CHECK(call("Settings.Audio.volume", { Value::ofString("Master") })[0].f == doctest::Approx(2.0f));
    const auto buses = call("Settings.Audio.buses")[0];
    REQUIRE(buses.items.size() == 3);
    CHECK(buses.items[0].s == "Master");
    CHECK(buses.items[2].s == "SFX");
    // Only the bus that changed is touched — a bus a script turned down stays.
    rec.volumes.clear();
    settings::setVolume("Music", 0.25f);
    REQUIRE(rec.volumes.size() == 1);
    CHECK(rec.volumes[0] == "Music " + std::to_string(0.25f));
}

TEST_CASE("Player settings: window mode and the exclusive-fullscreen resolution")
{
    Clean clean;
    Recorder rec;
    settings::install(rec.host());
    using WM = ::Engine::Settings::Display::WindowMode;
    auto mode = [](WM m) { return Value::ofInt(static_cast<int>(m)); };
    auto res = [](int w, int h, float hz)
    {
        Value v = HE::TypeRegistry::instance().makeDefaultValue(HE::kDisplayResolutionStruct);
        REQUIRE(v.items.size() == 3);
        v.items[0] = Value::ofInt(w); v.items[1] = Value::ofInt(h); v.items[2] = Value::ofFloat(hz);
        return v;
    };

    // The public enum's order is not HE::WindowMode's: Borderless is 1 there.
    call("Settings.Display.setWindowMode", { mode(WM::Borderless) });
    CHECK(rec.mode == HE::WindowMode::Borderless);
    CHECK(call("Settings.Display.windowMode")[0].i == static_cast<int>(WM::Borderless));

    // Outside Fullscreen a resolution is ignored, and resolution() is the window's.
    call("Settings.Display.setResolution", { res(1920, 1080, 60.0f) });
    CHECK_FALSE(settings::values().resolution.has_value());
    const auto win = call("Settings.Display.resolution")[0];
    CHECK(win.items[0].i == 1280);

    call("Settings.Display.setWindowMode", { mode(WM::Fullscreen) });
    CHECK(rec.mode == HE::WindowMode::Fullscreen);
    CHECK_FALSE(rec.exclusive.has_value());
    const auto all = call("Settings.Display.availableResolutions")[0];
    REQUIRE(all.items.size() == 2);
    CHECK(all.items[0].typeName == HE::kDisplayResolutionStruct);
    call("Settings.Display.setResolution", { all.items[1] });   // what the list handed out goes back in
    REQUIRE(rec.exclusive.has_value());
    CHECK(rec.exclusive->width == 1920);
    CHECK(call("Settings.Display.resolution")[0].items[1].i == 1080);
    // A mode the display does not have is refused.
    call("Settings.Display.setResolution", { res(1234, 567, 60.0f) });
    CHECK(rec.exclusive->width == 1920);

    // Back to a window: the mode stays stored, but is not handed over.
    call("Settings.Display.setWindowMode", { mode(WM::Windowed) });
    CHECK(rec.mode == HE::WindowMode::Windowed);
    CHECK_FALSE(rec.exclusive.has_value());
    CHECK(settings::values().resolution.has_value());

    // Saved by name, read back — and an older file's "fullscreen": true still counts.
    settings::Values back;
    REQUIRE(settings::fromJson(settings::toJson(settings::values()), back));
    CHECK(back.windowMode == HE::WindowMode::Windowed);
    CHECK(back.resolution == settings::DisplayMode{ 1920, 1080, 60.0f });
    REQUIRE(settings::fromJson(R"({"fullscreen":true})", back));
    CHECK(back.windowMode == HE::WindowMode::Fullscreen);
    // A damaged mode is dropped, not fatal (load runs at game start).
    REQUIRE(settings::fromJson(R"({"resolution":{"width":"x","height":1080,"refreshRate":60}})", back));
    CHECK_FALSE(back.resolution.has_value());

    // The application side: the player's gain is a second factor on a bus, and
    // the faders a mixer panel or a script's fade read stay theirs.
    AudioEngine audio;
    REQUIRE(audio.init(true));
    REQUIRE(audio.createBus("Music", 0.8f));
    audio.setBusPlayerGain("Music", 0.5f);
    audio.setMasterPlayerGain(0.25f);
    CHECK(audio.getBusVolume("Music") == doctest::Approx(0.8f));
    CHECK(audio.getMasterVolume() == doctest::Approx(1.0f));
    audio.setBusMuted("Music", true);
    audio.setBusMuted("Music", false);
    audio.resetPlayerGains();
    CHECK(audio.getBusVolume("Music") == doctest::Approx(0.8f));
    audio.shutdown();
}

TEST_CASE("Player settings: reset goes back to the project's values and hands the buses back")
{
    Clean clean;
    Recorder rec;
    settings::install(rec.host());
    input::setStickDeadzone(0.4f);
    app::setVSync(false);
    settings::setWindowMode(HE::WindowMode::Fullscreen);
    camera::setStickSensitivityScale(3.0f);
    settings::setMouseSensitivityScale(2.0f);
    settings::setVolume("Music", 0.1f);
    rec.volumes.clear();

    call("Settings.reset");
    CHECK(rec.dz == doctest::Approx(0.15f));
    CHECK(rec.vsync);
    CHECK(rec.mode == HE::WindowMode::Windowed);
    CHECK(camera::stickSensitivityScale() == doctest::Approx(1.0f));
    CHECK(settings::mouseSensitivityScale() == doctest::Approx(1.0f));
    REQUIRE(rec.volumes.size() == 1);
    CHECK(rec.volumes[0] == "Music project");
    CHECK(settings::volume("Music") == doctest::Approx(1.0f));   // as authored again
    CHECK_FALSE(settings::values().stickDeadzone.has_value());
}

TEST_CASE("Player settings: JSON keeps only what was chosen and survives damage")
{
    Clean clean;
    settings::Values v;
    v.stickDeadzone = 0.2f;
    v.stickInvertY  = true;
    v.volumes["SFX"] = 0.7f;
    const std::string json = settings::toJson(v);
    const nlohmann::json j = nlohmann::json::parse(json);
    CHECK(j.size() == 3);   // deadzone, invert, volumes — nothing unchosen
    CHECK_FALSE(j.contains("vsync"));

    settings::Values back;
    REQUIRE(settings::fromJson(json, back));
    CHECK(back.stickDeadzone.value_or(-1.0f) == doctest::Approx(0.2f));
    CHECK(back.stickInvertY.value_or(false));
    CHECK_FALSE(back.vsync.has_value());
    CHECK(back.volumes.at("SFX") == doctest::Approx(0.7f));

    // A hand-edited file: wrong types skipped, out of range clamped, the rest kept.
    REQUIRE(settings::fromJson(
        R"({"stickDeadzone":"high","stickSensitivityScale":50,"vsync":false,)"
        R"("fullscreen":1,"windowMode":"Huge","volumes":{"Music":-3,"":0.5,"Voice":"loud"}})", back));
    CHECK_FALSE(back.stickDeadzone.has_value());
    CHECK(back.stickSensitivityScale.value_or(0.0f) == doctest::Approx(10.0f));
    CHECK_FALSE(back.vsync.value_or(true));
    CHECK_FALSE(back.windowMode.has_value());
    REQUIRE(back.volumes.size() == 1);
    CHECK(back.volumes.at("Music") == doctest::Approx(0.0f));

    CHECK(settings::fromJson("", back));
    CHECK_FALSE(settings::fromJson("[1,2]", back));
    CHECK_FALSE(settings::fromJson("{not json", back));
}

TEST_CASE("Player settings: save writes one prefs key, load brings it back, empty removes it")
{
    Clean clean;
    const auto sandbox = std::filesystem::temp_directory_path() / "he_test_player_settings_prefs";
    he_test::removeAllQuiet(sandbox);

    // Nowhere to write: false, and nothing pretends it worked.
    fs::setSandboxRoot("");
    input::setStickDeadzone(0.3f);
    CHECK_FALSE(call("Settings.save")[0].b);

    fs::setSandboxRoot(sandbox.string());
    Ctx ctx;
    prefs::remove(ctx, settings::kPrefsKey);
    app::setVSync(false);
    settings::setVolume("Music", 0.4f);
    REQUIRE(call("Settings.save")[0].b);
    REQUIRE(prefs::has(ctx, settings::kPrefsKey));
    // On disk, not only in memory: the next start reads the file.
    const std::string onDisk = fs::readText("Prefs.json");
    CHECK(onDisk.find("\"settings\"") != std::string::npos);

    // A new session: the store forgets, the host installs, load restores and
    // applies through it — the order both applications use.
    settings::resetToDefaults();
    Recorder rec;
    settings::install(rec.host());
    CHECK(rec.vsync);                              // nothing loaded yet
    REQUIRE(settings::load());
    CHECK(input::stickDeadzone() == doctest::Approx(0.3f));
    CHECK(rec.dz == doctest::Approx(0.3f));
    CHECK_FALSE(rec.vsync);
    CHECK(settings::volume("Music") == doctest::Approx(0.4f));
    REQUIRE(!rec.volumes.empty());
    CHECK(rec.volumes.back() == "Music " + std::to_string(0.4f));

    // Unsaved changes do not survive a reload…
    input::setStickDeadzone(0.6f);
    settings::load();
    CHECK(input::stickDeadzone() == doctest::Approx(0.3f));

    // …and saving nothing takes the key away rather than storing "{}".
    settings::resetToDefaults();
    REQUIRE(settings::save());
    CHECK_FALSE(prefs::has(ctx, settings::kPrefsKey));

    // A damaged value: load says so and starts from the project's.
    prefs::setString(ctx, settings::kPrefsKey, "not an object");
    CHECK_FALSE(settings::load());
    CHECK_FALSE(settings::values().vsync.has_value());

    prefs::remove(ctx, settings::kPrefsKey);
    fs::setSandboxRoot("");
    he_test::removeAllQuiet(sandbox);
}

TEST_CASE("Player settings: uninstall drops the hooks but keeps the values")
{
    Clean clean;
    Recorder rec;
    settings::install(rec.host());
    CHECK(settings::installed());
    settings::uninstall();
    CHECK_FALSE(settings::installed());

    input::setStickDeadzone(0.5f);                // no hook, no crash
    CHECK(rec.dz == doctest::Approx(0.15f));      // still install's value
    CHECK(input::stickDeadzone() == doctest::Approx(0.5f));
    // The camera half keeps working without any host.
    camera::setStickSensitivityScale(2.0f);
    CHECK(settings::values().stickSensitivityScale.value_or(0.0f) == doctest::Approx(2.0f));
}

// ── Graphics quality as a player setting ─────────────────────────────────────
// The preset and the single values live in the same store as the volumes: a menu
// sets them, Save keeps them, reset hands the project's graphics back. What the
// application is told is the EFFECTIVE graphics: base, then preset, then values.

namespace {
struct GraphicsRecorder
{
    int calls = 0;
    HE::ProjectGraphics       graphics;
    HE::ProjectShadowSettings shadows;
    settings::Host host()
    {
        settings::Host h;
        h.baseGraphics.antiAliasing = 3;     // the project's own, so "base" is visible
        h.baseShadows.resolution    = 4096;
        h.applyQuality = [this](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
        { ++calls; graphics = g; shadows = s; };
        return h;
    }
};
}

TEST_CASE("Player quality: a player who chose nothing leaves the application's graphics alone")
{
    Clean clean;
    GraphicsRecorder rec;
    settings::install(rec.host());
    CHECK(rec.calls == 0);                        // install did not push the base back
    CHECK(settings::qualityPreset() == "Custom"); // the project's values match no preset
    CHECK(settings::qualityValue("antiAliasing") == doctest::Approx(3.0f));   // read from the base
    CHECK(settings::qualityValue("shadowResolution") == doctest::Approx(4096.0f));
}

TEST_CASE("Player quality: a preset applies, a single value over it makes it Custom, a preset replaces the values")
{
    Clean clean;
    GraphicsRecorder rec;
    settings::install(rec.host());

    CHECK(settings::setQualityPreset("high"));    // case-insensitive
    CHECK(rec.calls == 1);
    CHECK(rec.graphics.enabled);
    CHECK(rec.graphics.textureQuality == 2);
    CHECK(rec.shadows.resolution == 2048);
    CHECK(settings::qualityPreset() == "High");
    CHECK(rec.graphics.preset == HE::QualityPreset::High);

    CHECK(settings::setQualityValue("textureQuality", 0.0f));
    CHECK(rec.graphics.textureQuality == 0);
    CHECK(rec.graphics.ssrEnabled);                // the rest is still High's
    CHECK(settings::qualityPreset() == "Custom");
    CHECK(settings::qualityValue("textureQuality") == doctest::Approx(0.0f));

    CHECK(settings::setQualityPreset("Low"));      // drops the single value
    CHECK(settings::values().quality.empty());
    CHECK(rec.graphics.textureQuality == 0);       // Low's own, not the leftover
    CHECK(rec.shadows.resolution == 1024);

    // Custom keeps what is there.
    const int before = rec.calls;
    CHECK(settings::setQualityPreset("Custom"));
    CHECK(rec.calls == before);
    CHECK(settings::qualityPreset() == "Low");
}

TEST_CASE("Player quality: single values are clamped and rounded, unknown names are refused")
{
    Clean clean;
    GraphicsRecorder rec;
    settings::install(rec.host());

    CHECK(settings::setQualityValue("textureQuality", 7.0f));
    CHECK(settings::qualityValue("textureQuality") == doctest::Approx(2.0f));   // clamped to High
    CHECK(settings::setQualityValue("giEnabled", 0.7f));
    CHECK(rec.graphics.giEnabled);                                             // bool: >= 0.5
    CHECK(settings::setQualityValue("shadowResolution", 3000.0f));
    CHECK(rec.shadows.resolution == 2048);                                      // nearer power of two
    CHECK(settings::setQualityValue("renderScale", 9.0f));
    CHECK(rec.graphics.renderScale == doctest::Approx(2.0f));

    const int calls = rec.calls;
    CHECK_FALSE(settings::setQualityValue("bloomWobble", 1.0f));
    CHECK_FALSE(settings::setQualityValue("textureQuality", std::nanf("")));
    CHECK_FALSE(settings::setQualityPreset("Insane"));
    CHECK(rec.calls == calls);
    CHECK(settings::qualityValue("bloomWobble") == doctest::Approx(0.0f));
}

TEST_CASE("Player quality: reset hands the project's graphics back, and the lists name every field")
{
    Clean clean;
    GraphicsRecorder rec;
    settings::install(rec.host());
    settings::setQualityPreset("Ultra");
    REQUIRE(rec.graphics.antiAliasing == 3);       // Ultra's TAA happens to equal this base; shadows tell
    CHECK(rec.shadows.resolution == 4096);
    settings::setQualityPreset("Low");
    CHECK(rec.shadows.resolution == 1024);

    settings::resetToDefaults();
    CHECK(rec.graphics.antiAliasing == 3);
    CHECK(rec.shadows.resolution == 4096);         // the project's again
    CHECK_FALSE(rec.graphics.enabled);
    CHECK(settings::qualityPreset() == "Custom");

    const auto names = settings::qualityPresetNames();
    REQUIRE(names.size() == 5);
    CHECK(names.front() == "Low");
    CHECK(names.back() == "Custom");
    const auto fields = settings::qualityFields();
    CHECK(fields.size() == static_cast<size_t>(HE::qualityFieldCount()));
    for (const std::string& f : fields)
    {
        INFO("field ", f);
        float v = 0.0f;
        CHECK(HE::getQualityField(rec.graphics, rec.shadows, f, v));
    }
}

TEST_CASE("Player quality: JSON round-trips the choice and drops what the engine does not know")
{
    Clean clean;
    settings::Values v;
    v.qualityPreset = "ultra";
    v.quality["textureQuality"] = 1.4f;            // rounds to 1
    v.quality["noSuchField"]    = 3.0f;
    settings::set(v);
    CHECK(settings::values().qualityPreset.value_or("") == "Ultra");   // canonical spelling
    CHECK(settings::values().quality.size() == 1);
    CHECK(settings::values().quality.at("textureQuality") == doctest::Approx(1.0f));

    settings::Values back;
    REQUIRE(settings::fromJson(settings::toJson(settings::values()), back));
    CHECK(back.qualityPreset.value_or("") == "Ultra");
    CHECK(back.quality.size() == 1);

    // A damaged file keeps the rest: wrong types are skipped, "Custom" is not stored.
    settings::Values odd;
    REQUIRE(settings::fromJson(
        R"({"qualityPreset":"Custom","quality":{"giEnabled":"yes","bloomEnabled":0},"vsync":false})", odd));
    CHECK_FALSE(odd.qualityPreset.has_value());
    CHECK(odd.quality.size() == 1);
    CHECK(odd.quality.count("bloomEnabled") == 1);
    CHECK(odd.vsync.value_or(true) == false);

    // Something chosen means the store is not empty, so save() will write it.
    CHECK(settings::toJson(settings::values()).find("qualityPreset") != std::string::npos);
}

TEST_CASE("Player quality: the registry rows reach the store")
{
    Clean clean;
    GraphicsRecorder rec;
    settings::install(rec.host());

    namespace G = ::Engine::Settings::Graphics;
    auto e = [](auto v) { return Value::ofInt(static_cast<int>(v)); };
    const auto ok = call("Settings.Graphics.setLevel", { e(G::QualitySetting::Overall), e(G::QualityLevel::Medium) });
    REQUIRE(ok.size() == 1);
    CHECK(ok[0].b);
    CHECK(call("Settings.Graphics.level", { e(G::QualitySetting::Overall) })[0].i == static_cast<int>(G::QualityLevel::Medium));
    CHECK(call("Settings.Graphics.setValue", { e(G::QualityField::giEnabled), Value::ofFloat(1.0f) })[0].b);
    CHECK(call("Settings.Graphics.value", { e(G::QualityField::giEnabled) })[0].f == doctest::Approx(1.0f));
    CHECK(call("Settings.Graphics.level", { e(G::QualitySetting::Overall) })[0].i == static_cast<int>(G::QualityLevel::Custom));
    call("Settings.Graphics.setRenderScale", { Value::ofFloat(0.5f) });
    CHECK(call("Settings.Graphics.renderScale")[0].f == doctest::Approx(0.5f));
    CHECK(rec.graphics.renderScale == doctest::Approx(0.5f));
    // Backlog C item 25: VFX is an area with a field; its level reaches the
    // application's graphics like every other area's.
    CHECK(call("Settings.Graphics.setLevel", { e(G::QualitySetting::VFX), e(G::QualityLevel::Low) })[0].b);
    CHECK(call("Settings.Graphics.level", { e(G::QualitySetting::VFX) })[0].i == static_cast<int>(G::QualityLevel::Low));
    CHECK(rec.graphics.particleDensity == doctest::Approx(0.25f));
    CHECK(call("Settings.Graphics.value", { e(G::QualityField::particleDensity) })[0].f == doctest::Approx(0.25f));
    CHECK(call("Settings.Graphics.setLevel", { e(G::QualitySetting::VFX), e(G::QualityLevel::High) })[0].b);
    CHECK(rec.graphics.particleDensity == doctest::Approx(1.0f));
    CHECK(call("Settings.Graphics.recommendedLevel")[0].i != static_cast<int>(G::QualityLevel::Custom));

    // QualityField is the engine's field list, entry for entry.
    const auto& d = enumDesc(G::QualityField{});
    REQUIRE(d.entries.size() == static_cast<size_t>(HE::qualityFieldCount()));
    for (int i = 0; i < HE::qualityFieldCount(); ++i)
        CHECK(d.entries[static_cast<size_t>(i)] == HE::qualityFieldName(i));
}

TEST_CASE("Player settings: upscaler and frame generation answer what the machine can run")
{
    Clean clean;
    settings::GraphicsSupport g;   // nothing supported
    settings::Host h;
    h.upscaler    = "Off";
    h.renderScale = 1.0f;
    h.graphicsSupport = [&g] { return g; };
    settings::install(h);

    // Nothing there: Off only, no modes, no frame generation, setters refuse.
    CHECK(settings::upscalers() == std::vector<std::string>{ "Off" });
    CHECK(settings::upscalerModes().empty());
    CHECK(settings::frameGenerationModes().empty());
    CHECK_FALSE(settings::isFrameGenerationAvailable());
    settings::setUpscaler("FSR");
    CHECK_FALSE(settings::values().upscaler.has_value());
    settings::setFrameGeneration(2);
    CHECK_FALSE(settings::values().frameGeneration.has_value());
    CHECK(settings::aaMethodFor(3) == 3);              // nothing chosen: the project's
    CHECK(std::string(settings::upscalerNameOf(static_cast<int>(HE::AAMethod::FSR))) == "FSR");
    CHECK(std::string(settings::upscalerNameOf(static_cast<int>(HE::AAMethod::TAA))) == "Off");

    // FSR without render scale (D3D12 before upscaling): NativeAA only.
    g.fsr = true;
    const auto names = settings::upscalers();
    REQUIRE(names.size() == 2);
    CHECK(names[1] == "FSR");
    CHECK(settings::upscalerModes() == std::vector<std::string>{ "NativeAA" });
    settings::setUpscaler("FSR");
    CHECK(settings::upscaler() == "FSR");
    CHECK(settings::aaMethodFor(3) == static_cast<int>(HE::AAMethod::FSR));
    settings::setUpscalerMode("Performance");   // refused
    CHECK_FALSE(settings::values().upscalerMode.has_value());

    // With render scale every mode; the mode sets the scale only with an upscaler.
    g.renderScale = true;
    CHECK(settings::upscalerModes().size() == 5);
    settings::setUpscalerMode("Performance");
    CHECK(settings::upscalerMode() == "Performance");
    CHECK(settings::renderScaleFor(1.0f) == doctest::Approx(0.5f));
    // The whole mode table: ffx_upscale.h's per-axis ratios (1, 1.5, 1.7, 2, 3) as render scales.
    const std::pair<const char*, float> kModeScale[] = { { "NativeAA", 1.0f }, { "Quality", 1.0f / 1.5f },
        { "Balanced", 1.0f / 1.7f }, { "Performance", 0.5f }, { "UltraPerformance", 1.0f / 3.0f } };
    for (const auto& [mode, scale] : kModeScale)
    {
        settings::setUpscalerMode(mode);
        CHECK_MESSAGE(settings::renderScaleFor(1.0f) == doctest::Approx(scale), std::string(mode));
    }
    settings::setUpscalerMode("Performance");
    settings::setUpscaler("Off");
    // No temporal upscaler, but render scale: FSR 1 upscales, so the mode still holds.
    CHECK(settings::renderScaleFor(0.8f) == doctest::Approx(0.5f));
    g.renderScale = false;                          // a backend without render scale: the project's
    CHECK(settings::renderScaleFor(0.8f) == doctest::Approx(0.8f));
    g.renderScale = true;
    // A backend with render scale and no temporal upscaler at all (OpenGL, D3D11): every mode, FSR 1 does it.
    g.fsr = false;
    CHECK(settings::upscalers() == std::vector<std::string>{ "Off" });
    CHECK(settings::upscalerModes().size() == 5);
    g.fsr = true;
    CHECK(settings::aaMethodFor(static_cast<int>(HE::AAMethod::FSR)) == static_cast<int>(HE::AAMethod::TAA));
    CHECK(settings::aaMethodFor(1) == 1);

    // Frame generation up to 2x: only with FSR as the upscaler; 3x refused, 1 is off.
    g.maxFrameGeneration = 2;
    CHECK(settings::frameGenerationModes().empty());      // upscaler is Off
    settings::setFrameGeneration(2);
    CHECK_FALSE(settings::values().frameGeneration.has_value());
    settings::setUpscaler("FSR");
    const auto fg = settings::frameGenerationModes();
    REQUIRE(fg.size() == 1);
    CHECK(fg[0] == 2);
    settings::setFrameGeneration(3);
    CHECK(settings::frameGeneration() == 1);
    settings::setFrameGeneration(2);
    CHECK(settings::frameGeneration() == 2);
    settings::setFrameGeneration(1);
    CHECK(settings::frameGeneration() == 1);

    // DLSS brings its own frame generation (NVIDIA DLSS-G) with its own maximum: 3x on a GPU with multi frame generation,
    // while FSR's stays 2x.
    g.dlss = true;
    g.maxFrameGenerationDLSS = 3;
    settings::setUpscaler("DLSS");
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2, 3 });
    settings::setFrameGeneration(3);
    CHECK(settings::frameGeneration() == 3);
    settings::setUpscaler("FSR");
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2 });
    CHECK(settings::frameGeneration() == 1);   // 3x is DLSS-G's: FSR reads it back as off
    // Multi frame generation's top (RTX 50 with DLSS 4.5: numFramesToGenerateMax 5) is offered in full; more is refused.
    g.maxFrameGenerationDLSS = 6;
    settings::setUpscaler("DLSS");
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2, 3, 4, 5, 6 });
    settings::setFrameGeneration(6);
    CHECK(settings::frameGeneration() == 6);
    settings::setFrameGeneration(7);
    CHECK(settings::frameGeneration() == 6);
    g.maxFrameGenerationDLSS = 4;   // a 4x GPU: the 6x choice reads back as off, 4x is kept
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2, 3, 4 });
    CHECK(settings::frameGeneration() == 1);
    settings::setFrameGeneration(4);
    CHECK(settings::frameGeneration() == 4);
    settings::setFrameGeneration(1);
    // Dynamic multi frame generation: only with DLSS on a GPU that reports it; the choice reads back off elsewhere.
    CHECK_FALSE(settings::isFrameGenerationDynamicAvailable());
    settings::setFrameGenerationDynamic(true);
    CHECK_FALSE(settings::values().frameGenerationDynamic.has_value());
    g.dynamicFrameGenerationDLSS = true;
    CHECK(settings::isFrameGenerationDynamicAvailable());
    settings::setFrameGenerationDynamic(true);
    CHECK(settings::frameGenerationDynamic());
    settings::setUpscaler("FSR");
    CHECK_FALSE(settings::frameGenerationDynamic());
    settings::setUpscaler("DLSS");
    CHECK(settings::frameGenerationDynamic());
    settings::setFrameGenerationDynamic(false);
    g.dynamicFrameGenerationDLSS = false;
    g.maxFrameGenerationDLSS = 1;
    settings::setUpscaler("DLSS");
    CHECK(settings::frameGenerationModes().empty());
    settings::setFrameGeneration(1);

    // Metal's MetalFX interpolation reads the same maximum as FSR's (a backend has one of the two), with MetalFX chosen.
    g.metalFX = true;
    settings::setUpscaler("MetalFX");
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2 });
    settings::setFrameGeneration(2);
    CHECK(settings::frameGeneration() == 2);
    g.maxFrameGeneration = 1;   // a machine without macOS 26: the choice reads back as off
    CHECK(settings::frameGenerationModes().empty());
    CHECK(settings::frameGeneration() == 1);
    settings::setFrameGeneration(1);

    // NVIDIA Reflex: no modes without it (reads back Off); on by default once the GPU has it; an unknown mode refused.
    CHECK(settings::lowLatencyModes().empty());
    CHECK(settings::lowLatency() == "Off");
    CHECK(settings::lowLatencyModeFor() == 0);
    g.reflex = true;
    CHECK(settings::isLowLatencyAvailable());
    CHECK(settings::lowLatency() == "On");
    CHECK(settings::lowLatencyModeFor() == 1);
    settings::setLowLatency("Turbo");
    CHECK_FALSE(settings::values().lowLatency.has_value());
    settings::setLowLatency("OnBoost");
    CHECK(settings::lowLatency() == "OnBoost");
    CHECK(settings::lowLatencyModeFor() == 2);
    g.reflex = false;
    CHECK(settings::lowLatencyModeFor() == 0);   // the saved choice stays, this machine cannot run it
    // AMD Anti-Lag 2: on / off only; Reflex's saved "OnBoost" reads as its nearest, "On".
    g.antiLag = true;
    CHECK(settings::lowLatencyModes() == std::vector<std::string>{ "Off", "On" });
    CHECK(settings::isLowLatencyAvailable());
    CHECK(settings::lowLatency() == "On");
    CHECK(settings::lowLatencyModeFor() == 1);
    settings::setLowLatency("OnBoost");   // not Anti-Lag's: refused, the saved one stays
    settings::setLowLatency("Off");
    CHECK(settings::lowLatencyModeFor() == 0);
    settings::setLowLatency("On");
    g.antiLag = false;
    // Intel XeLL on its own: on / off like Anti-Lag 2, and its own tech for Rendering.XeSS.LowLatency.
    CHECK(settings::lowLatencyTech().empty());
    g.xell = true;
    CHECK(settings::lowLatencyTech() == "XeLL");
    CHECK(settings::lowLatencyModes() == std::vector<std::string>{ "Off", "On" });
    CHECK(settings::lowLatencyModeFor() == 1);
    settings::setLowLatency("OnBoost");   // Reflex's: refused
    CHECK(settings::lowLatency() == "On");
    settings::setLowLatency("Off");
    CHECK(settings::lowLatencyModeFor() == 0);
    settings::setLowLatency("On");
    g.reflex = true;                      // a GPU has one; Reflex would win
    CHECK(settings::lowLatencyTech() == "Reflex");
    g.reflex = false;
    g.xell = false;

    // A saved choice this machine cannot run reads back as the fallback.
    settings::setUpscaler("FSR");
    settings::setFrameGeneration(2);
    g = settings::GraphicsSupport{};
    CHECK(settings::upscaler() == "Off");
    CHECK(settings::frameGeneration() == 1);
    CHECK(settings::upscalerMode() == "NativeAA");
}

// The project's frame generation (config "FrameGeneration", Preferences) is what runs until the player chooses;
// where the machine cannot run it, it reads back off like a saved choice does.
TEST_CASE("Player settings: frame generation starts at the project's")
{
    Clean clean;
    settings::GraphicsSupport g;
    g.fsr = true; g.renderScale = true; g.maxFrameGeneration = 2;
    settings::Host h;
    h.upscaler = "FSR";
    h.frameGeneration = 2;
    h.graphicsSupport = [&g] { return g; };
    settings::install(h);

    CHECK_FALSE(settings::values().frameGeneration.has_value());
    CHECK(settings::frameGeneration() == 2);
    settings::setFrameGeneration(1);                // the player's off beats the project's on
    CHECK(settings::frameGeneration() == 1);
    settings::resetToDefaults();
    CHECK(settings::frameGeneration() == 2);
    g.maxFrameGeneration = 1;                       // this machine cannot
    CHECK(settings::frameGeneration() == 1);

    // Intel XeSS brings its own frame generation (XeSS-FG), with its own maximum.
    g.xess = true;
    g.maxFrameGenerationXeSS = 2;
    settings::setUpscaler("XeSS");
    CHECK(settings::frameGenerationModes() == std::vector<int>{ 2 });
    CHECK(settings::frameGeneration() == 2);        // the project's 2x, now runnable again
    g.maxFrameGenerationXeSS = 1;
    CHECK(settings::frameGenerationModes().empty());
}

TEST_CASE("Player settings: upscaler choices survive JSON, and alone keep the prefs key")
{
    Clean clean;
    settings::Values v;
    v.upscaler        = "FSR";
    v.upscalerMode    = "Balanced";
    v.frameGeneration = 2;
    v.frameGenerationDynamic = true;
    settings::Values back;
    REQUIRE(settings::fromJson(settings::toJson(v), back));
    CHECK(back.upscaler.value_or("") == "FSR");
    CHECK(back.upscalerMode.value_or("") == "Balanced");
    CHECK(back.frameGeneration.value_or(0) == 2);
    CHECK(back.frameGenerationDynamic.value_or(false));

    // Unknown names are dropped, multipliers clamped.
    REQUIRE(settings::fromJson(R"({"upscaler":"Magic","upscalerMode":"Fast","frameGeneration":9})", back));
    CHECK_FALSE(back.upscaler.has_value());
    CHECK_FALSE(back.upscalerMode.has_value());
    CHECK(back.frameGeneration.value_or(0) == 6);

    // Only an upscaler chosen is not "nothing chosen": save keeps the key.
    const auto sandbox = std::filesystem::temp_directory_path() / "he_test_player_settings_upscaler";
    he_test::removeAllQuiet(sandbox);
    fs::setSandboxRoot(sandbox.string());
    Ctx ctx;
    settings::Values only;
    only.upscaler = "FSR";
    settings::set(only);
    REQUIRE(settings::save());
    CHECK(prefs::has(ctx, settings::kPrefsKey));
    settings::resetToDefaults();
    REQUIRE(settings::load());
    CHECK(settings::values().upscaler.value_or("") == "FSR");
    prefs::remove(ctx, settings::kPrefsKey);
    fs::setSandboxRoot("");
    he_test::removeAllQuiet(sandbox);
}
