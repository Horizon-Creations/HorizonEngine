#include "HorizonScene/EngineApi.h"
#include <Project/QualityGovernor.h>
#include <Diagnostics/Logger.h>
#include <Localization/Localization.h>
#include <Renderer/IRenderer.h>   // HE::AAMethod
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>

// The player's settings (Thema 85, Schritt 5). The store, its persistence and
// the rows that change it, in one file rather than spread through EngineApi.cpp
// beside the groups the rows are filed under: the rows share one state, one
// clamp table and one "apply" path, and reading them together is the point.
namespace HE::impl {

namespace settings {
namespace {

struct State
{
    Values values;
    Host   host;
    bool   installed = false;
    // Automatic quality: the controller and whether it is running. Never saved.
    HE::QualityGovernor governor;
    bool                governorOn = false;
};
State& state() { static State s; return s; }

// The ranges, in one place: the setters clamp to them and so does the loader,
// so a hand-edited Prefs.json cannot put a value in that the menu never could.
constexpr float kDeadzoneMax = 0.9f;
constexpr float kScaleMin    = 0.05f;
constexpr float kScaleMax    = 10.0f;
constexpr float kVolumeMax   = 2.0f;
constexpr int   kFrameGenMax = 6;   // DLSS multi frame generation's ceiling (Streamline: numFramesToGenerateMax 5)

float clampDeadzone(float v) { return std::clamp(v, 0.0f, kDeadzoneMax); }
float clampScale(float v)    { return std::clamp(v, kScaleMin, kScaleMax); }
float clampVolume(float v)   { return std::clamp(v, 0.0f, kVolumeMax); }

// NaN is refused rather than clamped: std::clamp passes it straight through,
// and a NaN deadzone turns every stick into a stick that never moves.
bool usable(float v, const char* row)
{
    if (std::isfinite(v)) return true;
    HE_LOG_WARN(Script, "%s: not a number — ignored", row);
    return false;
}

float effectiveDeadzone()
{
    const State& s = state();
    return s.values.stickDeadzone.value_or(s.host.stickDeadzone);
}
bool effectiveVSync()
{
    const State& s = state();
    return s.values.vsync.value_or(s.host.vsync);
}
HE::WindowMode effectiveWindowMode()
{
    const State& s = state();
    return s.values.windowMode.value_or(s.host.windowMode);
}

void applyDeadzone()
{
    if (const Host& h = state().host; h.applyStickDeadzone) h.applyStickDeadzone(effectiveDeadzone());
}
void applyVSync()
{
    if (const Host& h = state().host; h.applyVSync) h.applyVSync(effectiveVSync());
}
void applyDisplay()
{
    const State& s = state();
    if (!s.host.applyDisplay) return;
    const HE::WindowMode mode = effectiveWindowMode();
    s.host.applyDisplay(mode, mode == HE::WindowMode::Fullscreen ? s.values.resolution : std::nullopt);
}
void applyVolume(const std::string& bus)
{
    const State& s = state();
    if (!s.host.applyVolume) return;
    const auto it = s.values.volumes.find(bus);
    s.host.applyVolume(bus, it != s.values.volumes.end() ? std::optional<float>(it->second)
                                                         : std::nullopt);
}
// Every bus the player set before OR sets now: one that is gone from the new
// set has to be handed back to the project, not left at the old choice.
void applyVolumes(const std::map<std::string, float>& before)
{
    for (const auto& [bus, v] : before) applyVolume(bus);
    for (const auto& [bus, v] : state().values.volumes)
        if (!before.count(bus)) applyVolume(bus);
}
bool hasQuality(const Values& v) { return v.qualityPreset.has_value() || !v.quality.empty(); }

// Is automatic quality in effect: this application can run it, and the player's switch
// (else the project's) is on.
bool autoActive(const State& s)
{
    return s.host.autoQualityAvailable && s.values.autoQuality.value_or(s.host.baseAuto.enabled);
}

// (Re)start the controller from the project's overall preset (High when the project's
// values match none), or stop it. Called whenever the switch or the host may have
// changed; a restart forgets which levels failed, which is right: it is a new session
// of automation.
void restartGovernor()
{
    State& s = state();
    s.governorOn = autoActive(s);
    if (!s.governorOn) return;
    HE::QualityGovernorConfig cfg;
    cfg.targetFps = s.host.baseAuto.targetFps;
    cfg.minLevel  = s.host.baseAuto.minLevel;
    cfg.maxLevel  = s.host.baseAuto.maxLevel;
    const HE::QualityPreset base = HE::detectQualityPreset(s.host.baseGraphics, s.host.baseShadows);
    s.governor.configure(cfg, base == HE::QualityPreset::Custom ? 2 : static_cast<int>(base));
}

// What the player's graphics choice comes to: the project's values (the host's
// base), the preset over them, the single values over that. `enabled` is on
// whenever the player chose anything, because the project's graphics block is
// only followed while it is; `preset` says what the numbers read as now.
struct EffectiveQuality
{
    HE::ProjectGraphics       graphics;
    HE::ProjectShadowSettings shadows;
};
EffectiveQuality effectiveQuality()
{
    const State& s = state();
    EffectiveQuality e{ s.host.baseGraphics, s.host.baseShadows };
    // The governor's level, under everything the player chose.
    if (s.governorOn && autoActive(s))
        HE::applyQualityPreset(static_cast<HE::QualityPreset>(s.governor.level()), e.graphics, e.shadows);
    if (s.values.qualityPreset)
        if (HE::QualityPreset p; HE::qualityPresetFromName(*s.values.qualityPreset, p))
            HE::applyQualityPreset(p, e.graphics, e.shadows);
    for (const auto& [name, v] : s.values.quality)
        HE::setQualityField(e.graphics, e.shadows, name, v);
    if (hasQuality(s.values) || (s.governorOn && autoActive(s))) e.graphics.enabled = true;
    e.graphics.preset = HE::detectQualityPreset(e.graphics, e.shadows);
    return e;
}
void applyQuality()
{
    const State& s = state();
    if (!s.host.applyQuality) return;
    const EffectiveQuality e = effectiveQuality();
    s.host.applyQuality(e.graphics, e.shadows);
}

// The camera values have no hook: the rig controller reads values() itself,
// every frame, so there is nothing to push.
// Graphics are pushed only when the player has a choice now or had one a moment
// ago (so a reset hands the project's values back); a player who never touched
// them leaves the application's own graphics exactly as they were.
// The player's language, else the project's, else the system's; HE::loc takes what its tables have of it.
void applyLanguage()
{
    const State& s = state();
    HE::loc::chooseLanguage(s.values.language      ? std::vector<std::string>{ *s.values.language }
                          : !s.host.language.empty() ? std::vector<std::string>{ s.host.language }
                          : HE::loc::systemLanguages());
}
void applyAll(const std::map<std::string, float>& volumesBefore, bool hadQuality)
{
    applyLanguage();
    applyDeadzone();
    applyVSync();
    applyDisplay();
    applyVolumes(volumesBefore);
    if (hadQuality || hasQuality(state().values) || autoActive(state())) applyQuality();
}
// Replace the held values and apply the difference.
void replace(Values v)
{
    const std::map<std::string, float> before = std::move(state().values.volumes);
    const bool hadQuality = hasQuality(state().values);
    state().values = std::move(v);
    restartGovernor();
    applyAll(before, hadQuality);
}

// A quality value in the form the store keeps it: the field's own clamp and
// rounding, so a hand-edited 1.4 for a three-level field cannot reach the row.
bool normalisedQuality(const std::string& field, float value, float& out)
{
    HE::ProjectGraphics g;
    HE::ProjectShadowSettings sh;
    return HE::setQualityField(g, sh, field, value) && HE::getQualityField(g, sh, field, out);
}

Values sanitized(Values v)
{
    if (v.stickDeadzone)         v.stickDeadzone         = clampDeadzone(*v.stickDeadzone);
    if (v.stickSensitivityScale) v.stickSensitivityScale = clampScale(*v.stickSensitivityScale);
    if (v.mouseSensitivityScale) v.mouseSensitivityScale = clampScale(*v.mouseSensitivityScale);
    if (v.windowMode && static_cast<int>(*v.windowMode) > static_cast<int>(HE::WindowMode::Borderless))
        v.windowMode.reset();
    if (v.resolution && (v.resolution->width <= 0 || v.resolution->height <= 0)) v.resolution.reset();
    for (auto& [bus, vol] : v.volumes) vol = clampVolume(vol);
    // Graphics: a preset name the engine knows (never "Custom"), canonical spelling;
    // single values only for fields that exist, in range.
    if (v.qualityPreset)
    {
        HE::QualityPreset p;
        if (HE::qualityPresetFromName(*v.qualityPreset, p) && p != HE::QualityPreset::Custom)
            v.qualityPreset = HE::qualityPresetName(p);
        else
            v.qualityPreset.reset();
    }
    for (auto it = v.quality.begin(); it != v.quality.end();)
    {
        float n = 0.0f;
        if (normalisedQuality(it->first, it->second, n)) { it->second = n; ++it; }
        else it = v.quality.erase(it);
    }
    if (v.frameGeneration) v.frameGeneration = std::clamp(*v.frameGeneration, 1, kFrameGenMax);
    return v;
}

bool isEmpty(const Values& v)
{
    return !v.stickDeadzone && !v.stickSensitivityScale && !v.stickInvertY
        && !v.mouseSensitivityScale && !v.mouseInvertY
        && !v.vsync && !v.windowMode && !v.resolution && v.volumes.empty() && !hasQuality(v) && !v.autoQuality
        && !v.upscaler && !v.upscalerMode && !v.frameGeneration && !v.frameGenerationDynamic && !v.lowLatency && !v.language;
}

template <std::size_t N>
bool listed(const char* const (&names)[N], const std::string& name)
{
    return std::find(std::begin(names), std::end(names), name) != std::end(names);
}
GraphicsSupport support()
{
    const Host& h = state().host;
    return h.graphicsSupport ? h.graphicsSupport() : GraphicsSupport{};
}
// The AAMethod of a kUpscalers name; Off has none.
int methodOf(const std::string& name)
{
    using M = HE::AAMethod;
    if (name == "MetalFX") return static_cast<int>(M::MetalFX);
    if (name == "FSR")     return static_cast<int>(M::FSR);
    if (name == "DLSS")    return static_cast<int>(M::DLSS);
    if (name == "XeSS")    return static_cast<int>(M::XeSS);
    return -1;
}
// 1 / the per-axis ratio ffx_upscale.h gives each FFX_UPSCALE_QUALITY_MODE.
float scaleOf(const std::string& mode)
{
    if (mode == "Quality")          return 1.0f / 1.5f;
    if (mode == "Balanced")         return 1.0f / 1.7f;
    if (mode == "Performance")      return 0.5f;
    if (mode == "UltraPerformance") return 1.0f / 3.0f;
    return 1.0f;
}
std::string effectiveUpscalerName()
{
    const State& s = state();
    return s.values.upscaler.value_or(s.host.upscaler);
}
// The saved spelling: names, not HE::WindowMode's numbers (its order is not the public enum's).
const char* windowModeName(HE::WindowMode m)
{
    switch (m)
    {
        case HE::WindowMode::Fullscreen: return "Fullscreen";
        case HE::WindowMode::Borderless: return "Borderless";
        case HE::WindowMode::Windowed:   break;
    }
    return "Windowed";
}
std::optional<HE::WindowMode> windowModeFromName(const std::string& n)
{
    for (HE::WindowMode m : { HE::WindowMode::Windowed, HE::WindowMode::Borderless, HE::WindowMode::Fullscreen })
        if (n == windowModeName(m)) return m;
    return std::nullopt;
}
} // namespace

void install(Host host)
{
    State& s = state();
    s.host      = std::move(host);
    s.installed = true;
    restartGovernor();
    applyAll({}, false);   // buses the player never set are the project's already
}

void uninstall()
{
    State& s = state();
    s.host      = Host{};
    s.installed = false;
    HE::loc::chooseLanguage({});   // the editor outside Play shows the source language
}

bool installed() { return state().installed; }

const Values& values() { return state().values; }

void set(const Values& v) { replace(sanitized(v)); }

std::string toJson(const Values& v)
{
    nlohmann::json j = nlohmann::json::object();
    if (v.stickDeadzone)         j["stickDeadzone"]         = *v.stickDeadzone;
    if (v.stickSensitivityScale) j["stickSensitivityScale"] = *v.stickSensitivityScale;
    if (v.stickInvertY)          j["stickInvertY"]          = *v.stickInvertY;
    if (v.mouseSensitivityScale) j["mouseSensitivityScale"] = *v.mouseSensitivityScale;
    if (v.mouseInvertY)          j["mouseInvertY"]          = *v.mouseInvertY;
    if (v.vsync)                 j["vsync"]                 = *v.vsync;
    if (v.windowMode)            j["windowMode"]            = windowModeName(*v.windowMode);
    if (v.resolution)
        j["resolution"] = { { "width", v.resolution->width }, { "height", v.resolution->height },
                            { "refreshRate", v.resolution->refreshRate } };
    if (!v.volumes.empty())
    {
        nlohmann::json vol = nlohmann::json::object();
        for (const auto& [bus, gain] : v.volumes) vol[bus] = gain;
        j["volumes"] = std::move(vol);
    }
    if (v.autoQuality) j["autoQuality"] = *v.autoQuality;
    if (v.qualityPreset) j["qualityPreset"] = *v.qualityPreset;
    if (!v.quality.empty())
    {
        nlohmann::json q = nlohmann::json::object();
        for (const auto& [field, value] : v.quality) q[field] = value;
        j["quality"] = std::move(q);
    }
    if (v.upscaler)              j["upscaler"]              = *v.upscaler;
    if (v.upscalerMode)          j["upscalerMode"]          = *v.upscalerMode;
    if (v.frameGeneration)       j["frameGeneration"]       = *v.frameGeneration;
    if (v.frameGenerationDynamic) j["frameGenerationDynamic"] = *v.frameGenerationDynamic;
    if (v.lowLatency)          j["lowLatency"]            = *v.lowLatency;
    if (v.language)            j["language"]              = *v.language;
    return j.dump();
}

bool fromJson(const std::string& json, Values& out)
{
    out = Values{};
    if (json.empty()) return true;
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object()) return false;

    // A key of the wrong type is skipped, not fatal: one damaged value must not
    // cost the player every other setting they made.
    auto num = [&](const char* key, std::optional<float>& dst)
    {
        if (auto it = j.find(key); it != j.end() && it->is_number())
            if (const float f = it->get<float>(); std::isfinite(f)) dst = f;
    };
    auto flag = [&](const char* key, std::optional<bool>& dst)
    {
        if (auto it = j.find(key); it != j.end() && it->is_boolean()) dst = it->get<bool>();
    };
    num("stickDeadzone", out.stickDeadzone);
    num("stickSensitivityScale", out.stickSensitivityScale);
    flag("stickInvertY", out.stickInvertY);
    num("mouseSensitivityScale", out.mouseSensitivityScale);
    flag("mouseInvertY", out.mouseInvertY);
    flag("vsync", out.vsync);
    if (auto it = j.find("windowMode"); it != j.end() && it->is_string())
        out.windowMode = windowModeFromName(it->get<std::string>());
    else if (auto f = j.find("fullscreen"); f != j.end() && f->is_boolean())   // saved before window modes
        out.windowMode = f->get<bool>() ? HE::WindowMode::Fullscreen : HE::WindowMode::Windowed;
    if (auto it = j.find("resolution"); it != j.end() && it->is_object())
    {
        // value() would throw on a wrong type; a damaged mode is dropped, not fatal.
        const auto w = it->find("width"), h = it->find("height"), r = it->find("refreshRate");
        if (w != it->end() && w->is_number_integer() && h != it->end() && h->is_number_integer()
            && r != it->end() && r->is_number())
            out.resolution = DisplayMode{ w->get<int>(), h->get<int>(), r->get<float>() };
    }
    flag("autoQuality", out.autoQuality);
    if (auto it = j.find("volumes"); it != j.end() && it->is_object())
        for (const auto& [bus, gain] : it->items())
            if (!bus.empty() && gain.is_number())
                if (const float f = gain.get<float>(); std::isfinite(f)) out.volumes[bus] = f;
    // The graphics choice: sanitized() below drops a name or field the engine
    // does not know, so a file from a newer build loses only what it cannot read.
    if (auto it = j.find("qualityPreset"); it != j.end() && it->is_string())
        out.qualityPreset = it->get<std::string>();
    if (auto it = j.find("quality"); it != j.end() && it->is_object())
        for (const auto& [field, value] : it->items())
            if (value.is_number())
                if (const float f = value.get<float>(); std::isfinite(f)) out.quality[field] = f;
    // A name this build does not know is dropped; one this MACHINE cannot run
    // is kept (the player may come back to the GPU it was chosen on) and the
    // getters answer the fallback meanwhile.
    auto name = [&](const char* key, const auto& names, std::optional<std::string>& dst)
    {
        if (auto it = j.find(key); it != j.end() && it->is_string())
            if (const std::string s = it->get<std::string>(); listed(names, s)) dst = s;
    };
    name("upscaler", kUpscalers, out.upscaler);
    name("upscalerMode", kUpscalerModes, out.upscalerMode);
    if (auto it = j.find("frameGeneration"); it != j.end() && it->is_number_integer())
        out.frameGeneration = it->get<int>();
    flag("frameGenerationDynamic", out.frameGenerationDynamic);
    name("lowLatency", kLowLatencyModes, out.lowLatency);
    // Kept also when no table has it any more: an update may bring it back.
    if (auto it = j.find("language"); it != j.end() && it->is_string() && !it->get<std::string>().empty())
        out.language = it->get<std::string>();
    out = sanitized(std::move(out));
    return true;
}

bool load()
{
    Ctx ctx;
    Values v;
    const bool ok = fromJson(prefs::getString(ctx, kPrefsKey, ""), v);
    if (!ok)
        HE_LOG_WARN(Script, "settings: the saved \"%s\" preference is not a JSON object — "
                    "starting from the project's settings", kPrefsKey);
    set(v);
    return ok;
}

bool save()
{
    // Nowhere to write (edit mode, a test without a sandbox): say so rather
    // than answering true for a file that was never written.
    if (fs::sandboxRoot().empty()) return false;
    Ctx ctx;
    if (isEmpty(values()))
        prefs::remove(ctx, kPrefsKey);
    else
        prefs::setString(ctx, kPrefsKey, toJson(values()));
    // An explicit save is the one moment Prefs writes at once (owner answer 80).
    return prefs::save(ctx);
}

void resetToDefaults() { replace(Values{}); }

void setVolume(const std::string& bus, float volume)
{
    if (!usable(volume, "Settings.Audio.setVolume")) return;
    const std::string name = bus.empty() ? std::string(kMaster) : bus;
    state().values.volumes[name] = clampVolume(volume);
    applyVolume(name);
}

float volume(const std::string& bus)
{
    const std::string name = bus.empty() ? std::string(kMaster) : bus;
    const State& s = state();
    const auto it = s.values.volumes.find(name);
    return it != s.values.volumes.end() ? it->second : 1.0f;
}

std::vector<std::string> buses()
{
    std::vector<std::string> out{ kMaster };
    if (const Host& h = state().host; h.buses)
        for (std::string& b : h.buses())
            if (b != kMaster) out.push_back(std::move(b));
    return out;
}

void setWindowMode(HE::WindowMode mode)
{
    state().values.windowMode = mode;
    applyDisplay();
}

HE::WindowMode windowMode() { return effectiveWindowMode(); }

std::vector<DisplayMode> availableResolutions()
{
    const Host& h = state().host;
    return h.displayModes ? h.displayModes() : std::vector<DisplayMode>{};
}

bool setResolution(const DisplayMode& mode)
{
    if (effectiveWindowMode() != HE::WindowMode::Fullscreen)
    {
        HE_LOG_DEBUG(Script, "Settings.Display.setResolution: only exclusive Fullscreen has a resolution — ignored");
        return false;
    }
    const std::vector<DisplayMode> all = availableResolutions();
    if (std::find(all.begin(), all.end(), mode) == all.end())
    {
        HE_LOG_WARN(Script, "Settings.Display.setResolution: %dx%d @ %.2f Hz is not a mode of this display — ignored "
                    "(availableResolutions lists them)", mode.width, mode.height, mode.refreshRate);
        return false;
    }
    state().values.resolution = mode;
    applyDisplay();
    return true;
}

DisplayMode resolution()
{
    const State& s = state();
    if (effectiveWindowMode() == HE::WindowMode::Fullscreen && s.values.resolution) return *s.values.resolution;
    return s.host.windowResolution ? s.host.windowResolution() : DisplayMode{};
}

void setMouseSensitivityScale(float scale)
{
    if (!usable(scale, "Settings.Controls.setMouseLookSensitivity")) return;
    state().values.mouseSensitivityScale = clampScale(scale);
}
float mouseSensitivityScale() { return values().mouseSensitivityScale.value_or(1.0f); }
void  setMouseInvertY(bool invert) { state().values.mouseInvertY = invert; }
bool  mouseInvertY() { return values().mouseInvertY.value_or(false); }

bool setQualityPreset(const std::string& name)
{
    HE::QualityPreset p;
    if (!HE::qualityPresetFromName(name, p))
    {
        HE_LOG_WARN(Script, "Settings.Graphics.setLevel: \"%s\" is not a preset (Low, Medium, High, Ultra)",
                    name.c_str());
        return false;
    }
    // Custom is what single values read as; choosing it keeps the values as they are.
    if (p == HE::QualityPreset::Custom) return true;
    State& s = state();
    s.values.qualityPreset = HE::qualityPresetName(p);
    s.values.quality.clear();   // a preset chosen after single values replaces them
    s.values.autoQuality = false;   // a fixed preset and automation exclude each other
    restartGovernor();              // → stopped
    applyQuality();
    return true;
}

std::string qualityPreset()
{
    return HE::qualityPresetName(effectiveQuality().graphics.preset);
}

std::vector<std::string> qualityPresetNames()
{
    std::vector<std::string> names;
    for (int i = 0; i < HE::kQualityPresetCount; ++i)
        names.push_back(HE::qualityPresetName(static_cast<HE::QualityPreset>(i)));
    return names;
}

bool setQualityValue(const std::string& field, float value)
{
    if (!usable(value, "Settings.Graphics.setValue")) return false;
    float n = 0.0f;
    if (!normalisedQuality(field, value, n))
    {
        HE_LOG_WARN(Script, "Settings.Graphics.setValue: \"%s\" is not a quality field",
                    field.c_str());
        return false;
    }
    state().values.quality[field] = n;
    applyQuality();
    return true;
}

float qualityValue(const std::string& field)
{
    const EffectiveQuality e = effectiveQuality();
    float v = 0.0f;
    if (!HE::getQualityField(e.graphics, e.shadows, field, v))
        HE_LOG_WARN(Script, "Settings.Graphics.value: \"%s\" is not a quality field",
                    field.c_str());
    return v;
}

std::vector<std::string> qualityFields()
{
    std::vector<std::string> names;
    for (int i = 0; i < HE::qualityFieldCount(); ++i) names.push_back(HE::qualityFieldName(i));
    return names;
}

int qualityLevel(int setting)
{
    if (setting < 0 || setting >= HE::kQualitySettingCount)
    {
        HE_LOG_WARN(Script, "Settings.Graphics.level: %d is not a QualitySetting (0..%d)",
                    setting, HE::kQualitySettingCount - 1);
        return static_cast<int>(HE::QualityLevel::Custom);
    }
    const EffectiveQuality e = effectiveQuality();
    return static_cast<int>(HE::qualityLevelOf(static_cast<HE::QualitySetting>(setting), e.graphics, e.shadows));
}

bool setQualityLevel(int setting, int level)
{
    if (setting < 0 || setting >= HE::kQualitySettingCount)
    {
        HE_LOG_WARN(Script, "Settings.Graphics.setLevel: %d is not a QualitySetting (0..%d)",
                    setting, HE::kQualitySettingCount - 1);
        return false;
    }
    if (level < 0 || level >= HE::kQualityPresetCount)
    {
        HE_LOG_WARN(Script, "Settings.Graphics.setLevel: %d is not a QualityLevel (0 Low … 4 Custom)", level);
        return false;
    }
    const auto area = static_cast<HE::QualitySetting>(setting);
    if (level == static_cast<int>(HE::QualityLevel::Custom)) return true;   // keep what is there
    if (area == HE::QualitySetting::Overall)
        return setQualityPreset(HE::qualityPresetName(static_cast<HE::QualityPreset>(level)));

    // Start from what is in effect, move this one area to the level's row, and keep
    // exactly that area's fields as the player's single values (over any preset).
    EffectiveQuality e = effectiveQuality();
    HE::setQualityLevelOf(area, static_cast<HE::QualityLevel>(level), e.graphics, e.shadows);
    State& s = state();
    for (const std::string& field : HE::qualityAreaFields(area))
    {
        float v = 0.0f;
        if (HE::getQualityField(e.graphics, e.shadows, field, v)) s.values.quality[field] = v;
    }
    applyQuality();
    return true;
}

bool autoQuality() { return autoActive(state()) && state().governorOn; }

bool setAutoQuality(bool on)
{
    State& s = state();
    if (!s.host.autoQualityAvailable)
    {
        HE_LOG_WARN(Script, "Settings.Graphics.setAutoQuality: automatic quality runs in the exported game only — "
                    "ignored here");
        return false;
    }
    s.values.autoQuality = on;
    // Automation owns the OVERALL level; a preset the player had chosen would sit on top of
    // it and the controller would move nothing. Their single values stay.
    if (on) s.values.qualityPreset.reset();
    restartGovernor();
    applyQuality();
    return true;
}

int autoQualityLevel()
{
    const State& s = state();
    return (s.governorOn && autoActive(s)) ? s.governor.level() : static_cast<int>(HE::QualityLevel::Custom);
}

void tickAutoQuality(float realFrameSeconds)
{
    State& s = state();
    if (!s.governorOn || !autoActive(s)) return;
    const int before = s.governor.level();
    if (s.governor.update(realFrameSeconds))
    {
        HE_LOG_INFO(Script, "Automatic quality: level %d -> %d (smoothed frame time %.1f ms, target %.0f fps)",
                    before, s.governor.level(), s.governor.smoothedFrameTime() * 1000.0f,
                    s.governor.config().targetFps);
        applyQuality();
    }
}

bool setLanguage(const std::string& language)
{
    if (language.empty()) { state().values.language.reset(); applyLanguage(); return true; }   // as if never chosen
    const std::string match = HE::loc::bestMatch(language, HE::loc::languages());
    if (match.empty())
    {
        HE_LOG_WARN(Script, "Localization.setLanguage: no string table has the language \"%s\" — ignored "
                    "(Localization.languages lists them)", language.c_str());
        return false;
    }
    state().values.language = match;
    applyLanguage();
    return true;
}

std::vector<std::string> upscalers()
{
    const GraphicsSupport g = support();
    std::vector<std::string> out{ "Off" };
    if (g.fsr)     out.push_back("FSR");
    if (g.dlss)    out.push_back("DLSS");
    if (g.xess)    out.push_back("XeSS");
    if (g.metalFX) out.push_back("MetalFX");
    return out;
}

bool isUpscalerAvailable(const std::string& name)
{
    const std::vector<std::string> all = upscalers();
    return std::find(all.begin(), all.end(), name) != all.end();
}

void setUpscaler(const std::string& name)
{
    if (!isUpscalerAvailable(name))
    {
        HE_LOG_WARN(Script, "Rendering.setActiveUpscaler: \"%s\" is not available here — ignored "
                    "(settings.upscalers lists what is)", name.c_str());
        return;
    }
    state().values.upscaler = name;
}

std::string upscaler()
{
    const std::string n = effectiveUpscalerName();
    return isUpscalerAvailable(n) ? n : std::string("Off");
}

std::vector<std::string> upscalerModes()
{
    // A backend with render scale upscales with FSR 1 when no temporal upscaler runs, so every mode is real there.
    if (support().renderScale) return { std::begin(kUpscalerModes), std::end(kUpscalerModes) };
    if (upscalers().size() <= 1) return {};          // no upscaler, no modes
    return { "NativeAA" };
}

void setUpscalerMode(const std::string& mode)
{
    const std::vector<std::string> modes = upscalerModes();
    if (std::find(modes.begin(), modes.end(), mode) == modes.end())
    {
        HE_LOG_WARN(Script, "Rendering.<Tech>.Upscaling.setMode: \"%s\" is not available here — ignored "
                    "(Rendering.<Tech>.Upscaling.availableModes lists what is)", mode.c_str());
        return;
    }
    state().values.upscalerMode = mode;
}

std::string upscalerMode()
{
    const State& s = state();
    std::string m = s.values.upscalerMode.value_or("");
    if (m.empty())   // never chosen: the mode nearest the project's render scale
    {
        float best = 1e9f;
        for (const char* c : kUpscalerModes)
            if (const float d = std::fabs(scaleOf(c) - s.host.renderScale); d < best) { best = d; m = c; }
    }
    const std::vector<std::string> modes = upscalerModes();
    return std::find(modes.begin(), modes.end(), m) != modes.end() ? m : std::string("NativeAA");
}

// The most frames per rendered one available NOW: frame generation belongs to the upscaler — FSR's with FSR, Metal's
// MetalFX interpolation with MetalFX (each backend has only one of the two), NVIDIA DLSS-G with DLSS (up to 4x or 6x on
// GPUs with multi frame generation).
static int frameGenerationMax()
{
    const std::string u = upscaler();
    if (u == "FSR" || u == "MetalFX") return std::clamp(support().maxFrameGeneration, 1, kFrameGenMax);
    if (u == "DLSS") return std::clamp(support().maxFrameGenerationDLSS, 1, kFrameGenMax);
    if (u == "XeSS") return std::clamp(support().maxFrameGenerationXeSS, 1, kFrameGenMax);
    return 1;
}

std::vector<int> frameGenerationModes()
{
    std::vector<int> out;
    for (int n = 2; n <= frameGenerationMax(); ++n) out.push_back(n);
    return out;
}

bool isFrameGenerationAvailable() { return frameGenerationMax() > 1; }

void setFrameGeneration(int multiplier)
{
    if (multiplier > 1 && multiplier > frameGenerationMax())
    {
        HE_LOG_WARN(Script, "Rendering.<Tech>.FrameGen.setMode: %dx is not available here — ignored "
                    "(Rendering.<Tech>.FrameGen.availableModes lists what is; it needs FSR, DLSS, XeSS or MetalFX as the upscaler)", multiplier);
        return;
    }
    state().values.frameGeneration = std::max(multiplier, 1);
}

int frameGeneration()
{
    const State& s = state();
    const int n = s.values.frameGeneration.value_or(s.host.frameGeneration);   // never chosen: the project's
    return n <= frameGenerationMax() ? n : 1;
}

// NVIDIA dynamic multi frame generation: DLSS-G picks the multiplier per frame for the display's rate, the chosen
// frameGeneration being the most it may use. Only with DLSS as the upscaler on a GPU that reports it.
bool isFrameGenerationDynamicAvailable() { return upscaler() == "DLSS" && support().dynamicFrameGenerationDLSS; }

void setFrameGenerationDynamic(bool on)
{
    if (on && !isFrameGenerationDynamicAvailable())
    {
        HE_LOG_WARN(Script, "%s", "Rendering.DLSS.FrameGen.setDynamic: dynamic frame generation is not available here — "
                    "ignored (it needs DLSS as the upscaler on a GPU with NVIDIA dynamic multi frame generation)");
        return;
    }
    state().values.frameGenerationDynamic = on;
}

bool frameGenerationDynamic()
{
    const State& s = state();
    return isFrameGenerationDynamicAvailable() && s.values.frameGenerationDynamic.value_or(s.host.frameGenerationDynamic);
}

// NVIDIA Reflex low latency (with frame generation it runs anyway: DLSS-G requires it, the renderer keeps it at least On),
// or AMD Anti-Lag 2 / Intel XeLL (on / off only: no boost). A GPU has one of the three.
std::string lowLatencyTech()
{
    const GraphicsSupport g = support();
    return g.reflex ? "Reflex" : g.antiLag ? "AntiLag2" : g.xell ? "XeLL" : "";
}

std::vector<std::string> lowLatencyModes()
{
    const std::string t = lowLatencyTech();
    if (t == "Reflex") return { std::begin(kLowLatencyModes), std::end(kLowLatencyModes) };
    if (!t.empty()) return { "Off", "On" };
    return {};
}

bool isLowLatencyAvailable() { return !lowLatencyTech().empty(); }

void setLowLatency(const std::string& mode)
{
    const std::vector<std::string> modes = lowLatencyModes();
    if (std::find(modes.begin(), modes.end(), mode) == modes.end())
    {
        HE_LOG_WARN(Script, "Rendering.<Tech>.LowLatency.setMode: \"%s\" is not available here — ignored "
                    "(settings.lowLatencyModes lists what is: NVIDIA Reflex, AMD Anti-Lag 2 or Intel XeLL)", mode.c_str());
        return;
    }
    state().values.lowLatency = mode;
}

std::string lowLatency()
{
    if (!isLowLatencyAvailable()) return "Off";
    // NVIDIA's guideline: Reflex on by default where it runs; Anti-Lag 2 and XeLL the same. A saved "OnBoost" (Reflex's)
    // on a GPU with Anti-Lag 2 or XeLL reads as "On", the nearest it has.
    const std::string m = state().values.lowLatency.value_or("On");
    return (m == "OnBoost" && !support().reflex) ? "On" : m;
}

int lowLatencyModeFor()
{
    const std::string m = lowLatency();
    return m == "OnBoost" ? 2 : m == "On" ? 1 : 0;
}

int aaMethodFor(int configuredMethod)
{
    const std::optional<std::string>& chosen = state().values.upscaler;
    if (!chosen) return configuredMethod;
    if (*chosen != "Off") return methodOf(*chosen);   // the renderer's fallback chain covers a missing one
    // Off over a project that ships an upscaler: TAA, its non-upscaling sibling.
    return configuredMethod >= static_cast<int>(HE::AAMethod::MetalFX) ? static_cast<int>(HE::AAMethod::TAA)
                                                                       : configuredMethod;
}

const char* upscalerNameOf(int aaMethod)
{
    for (const char* n : kUpscalers)
        if (methodOf(n) == aaMethod) return n;
    return "Off";
}

float renderScaleFor(float configuredScale)
{
    // With render scale the mode holds without a temporal upscaler too: "Off" then means FSR 1 does the upscale.
    const std::optional<std::string>& mode = state().values.upscalerMode;
    if (!mode || (effectiveUpscalerName() == "Off" && !support().renderScale)) return configuredScale;
    return scaleOf(*mode);
}
} // namespace settings

// ── The rows filed under their own groups ────────────────────────────────────
namespace input {
void setStickDeadzone(float deadzone)
{
    if (!settings::usable(deadzone, "Settings.Controls.setStickDeadzone")) return;
    settings::state().values.stickDeadzone = settings::clampDeadzone(deadzone);
    settings::applyDeadzone();
}
float stickDeadzone() { return settings::effectiveDeadzone(); }
} // namespace input

namespace camera {
void setStickSensitivityScale(float scale)
{
    if (!settings::usable(scale, "Settings.Controls.setStickLookSensitivity")) return;
    settings::state().values.stickSensitivityScale = settings::clampScale(scale);
}
float stickSensitivityScale() { return settings::values().stickSensitivityScale.value_or(1.0f); }
void  setStickInvertY(bool invert) { settings::state().values.stickInvertY = invert; }
bool  stickInvertY() { return settings::values().stickInvertY.value_or(false); }
} // namespace camera

namespace app {
void setVSync(bool enabled)
{
    settings::state().values.vsync = enabled;
    settings::applyVSync();
}
bool vsync() { return settings::effectiveVSync(); }
} // namespace app

} // namespace HE::impl
