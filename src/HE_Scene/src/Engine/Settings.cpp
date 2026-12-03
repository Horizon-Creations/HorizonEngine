// Engine::Settings (Thema 360, Settings.md): the public face of the player's
// settings store, HE::impl::settings (PlayerSettings.cpp), which keeps the values,
// applies them through the application's hooks and saves them. Everything here
// forwards; the only logic is the enum and type translation.
#include <Engine/Settings/Settings.h>
#include "HorizonScene/EngineApi.h"
#include <Diagnostics/Logger.h>
#include <Project/QualitySettings.h>
#include <algorithm>

namespace Engine::Settings {

namespace store = HE::impl::settings;

bool save()  { return store::save(); }
void reset() { store::resetToDefaults(); }

// ── Graphics ──────────────────────────────────────────────────────────────────
namespace Graphics {

static_assert(static_cast<int>(QualityLevel::Custom) == static_cast<int>(HE::QualityLevel::Custom));
static_assert(static_cast<int>(QualitySetting::Materials) == static_cast<int>(HE::QualitySetting::Materials));
static_assert(static_cast<int>(QualitySetting::VFX) == static_cast<int>(HE::QualitySetting::VFX));
static_assert(static_cast<int>(QualitySetting::VFX) + 1 == HE::kQualitySettingCount);

QualityLevel level(QualitySetting area)
{
    return static_cast<QualityLevel>(store::qualityLevel(static_cast<int>(area)));
}

bool setLevel(QualitySetting area, QualityLevel level)
{
    return store::setQualityLevel(static_cast<int>(area), static_cast<int>(level));
}

bool  setValue(QualityField field, float v) { return store::setQualityValue(enumName(field), v); }
float value(QualityField field)             { return store::qualityValue(enumName(field)); }

void  setRenderScale(float scale) { setValue(QualityField::renderScale, scale); }
float renderScale()               { return value(QualityField::renderScale); }

bool isAutoQuality()             { return store::autoQuality(); }
bool setAutoQuality(bool on)     { return store::setAutoQuality(on); }
QualityLevel autoQualityLevel()  { return static_cast<QualityLevel>(store::autoQualityLevel()); }

QualityLevel recommendedLevel()
{
    HE::QualityPreset p = HE::QualityPreset::Low;
    HE::qualityPresetFromName(HE::impl::hardware::recommendedPreset(), p);
    return static_cast<QualityLevel>(p);
}
std::string recommendedLevelReason() { return HE::impl::hardware::recommendedPresetReason(); }

} // namespace Graphics

// ── Audio ─────────────────────────────────────────────────────────────────────
namespace Audio {

void setVolume(const AudioBus& bus, float volume)
{
    const std::vector<std::string> all = store::buses();
    if (std::find(all.begin(), all.end(), bus.name()) == all.end())
    {
        HE_LOG_WARN(Script, "Settings.Audio.setVolume: \"%s\" is not one of the project's audio buses — ignored",
                    bus.name().c_str());
        return;
    }
    store::setVolume(bus.name(), volume);
}

float volume(const AudioBus& bus) { return store::volume(bus.name()); }

std::vector<AudioBus> buses()
{
    std::vector<AudioBus> out;
    for (std::string& b : store::buses()) out.emplace_back(std::move(b), AudioBus::Unchecked{});
    return out;
}

} // namespace Audio

// ── Display ───────────────────────────────────────────────────────────────────
namespace Display {

namespace {
// HE::WindowMode is Windowed, Fullscreen, Borderless; the public order differs.
HE::WindowMode toHE(WindowMode m)
{
    switch (m)
    {
        case WindowMode::Fullscreen: return HE::WindowMode::Fullscreen;
        case WindowMode::Borderless: return HE::WindowMode::Borderless;
        case WindowMode::Windowed:   break;
    }
    return HE::WindowMode::Windowed;
}
DisplayResolution fromStore(const store::DisplayMode& m) { return { m.width, m.height, m.refreshRate }; }
} // namespace

void setWindowMode(WindowMode mode) { store::setWindowMode(toHE(mode)); }

WindowMode windowMode()
{
    switch (store::windowMode())
    {
        case HE::WindowMode::Fullscreen: return WindowMode::Fullscreen;
        case HE::WindowMode::Borderless: return WindowMode::Borderless;
        case HE::WindowMode::Windowed:   break;
    }
    return WindowMode::Windowed;
}

void setResolution(const DisplayResolution& r)
{
    store::setResolution({ r.width, r.height, r.refreshRate });
}

DisplayResolution resolution() { return fromStore(store::resolution()); }

std::vector<DisplayResolution> availableResolutions()
{
    std::vector<DisplayResolution> out;
    for (const store::DisplayMode& m : store::availableResolutions()) out.push_back(fromStore(m));
    return out;
}

void setVSync(bool enabled) { HE::impl::app::setVSync(enabled); }
bool isVSyncEnabled()       { return HE::impl::app::vsync(); }

} // namespace Display

// ── Controls ──────────────────────────────────────────────────────────────────
namespace Controls {

void  setStickDeadzone(float deadzone)    { HE::impl::input::setStickDeadzone(deadzone); }
float stickDeadzone()                     { return HE::impl::input::stickDeadzone(); }
void  setStickLookSensitivity(float s)    { HE::impl::camera::setStickSensitivityScale(s); }
float stickLookSensitivity()              { return HE::impl::camera::stickSensitivityScale(); }
void  setStickLookInvertY(bool invert)    { HE::impl::camera::setStickInvertY(invert); }
bool  isStickLookInvertY()                { return HE::impl::camera::stickInvertY(); }
void  setMouseLookSensitivity(float s)    { store::setMouseSensitivityScale(s); }
float mouseLookSensitivity()              { return store::mouseSensitivityScale(); }
void  setMouseLookInvertY(bool invert)    { store::setMouseInvertY(invert); }
bool  isMouseLookInvertY()                { return store::mouseInvertY(); }

} // namespace Controls

} // namespace Engine::Settings
