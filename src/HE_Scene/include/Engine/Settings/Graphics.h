#pragma once
// Engine::Settings::Graphics: the player's graphics quality (Settings.md) — a
// level per area, single values, the render scale, automatic quality and the
// hardware's recommendation.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine::Settings::Graphics {

// The values of HE::QualityLevel; Custom is what an area reads as once a single
// value moved off every level, and a no-op for the setters.
HE_ENGINE_ENUM(QualityLevel, "Settings.Graphics", Low, Medium, High, Ultra, Custom)
// The areas of HE::QualitySetting in its order, plus VFX (particles, weather
// particles, trails), which has no fields yet.
HE_ENGINE_ENUM(QualitySetting, "Settings.Graphics", Overall, Shadows, AntiAliasing, RenderResolution,
               AmbientOcclusion, Reflections, GlobalIllumination, RayTracedReflections, Textures,
               Materials, VFX)
// One entry per HE::qualityFieldName(i), same order and spelling (a test holds them equal).
HE_ENGINE_ENUM(QualityField, "Settings.Graphics", antiAliasing, renderScale, ssaoEnabled, ssrEnabled,
               ssrQuality, giEnabled, giShadowQuality, giReflectionsEnabled, giReflQuality, giReflBounces,
               textureQuality, materialQuality, bloomEnabled, dofEnabled, motionBlurEnabled,
               shadowDistance, shadowCascades, shadowResolution)

// What the area reads as now (Overall: the preset).
QualityLevel level(QualitySetting area);
// Writes the area from the level's row (Overall: every area, turns automatic
// quality off). False for VFX, which has no fields yet.
bool setLevel(QualitySetting area, QualityLevel level);
// One value, clamped into the field's range (bools 0/1). Applies at once and
// leaves the level and automatic quality alone. False for a non-finite value.
bool  setValue(QualityField field, float value);
float value(QualityField field);
// The render scale: 1 = the output resolution (Display::resolution), the
// scene is drawn at output × scale. Clamped like the field (0.25..2).
void  setRenderScale(float scale);
float renderScale();
// Automatic quality (the exported game only; false + a warning in the editor).
bool isAutoQuality();
bool setAutoQuality(bool enabled);
// The level the governor runs at now; Custom when automatic quality is off.
QualityLevel autoQualityLevel();
// What this machine can probably carry, from its hardware; never Custom.
QualityLevel recommendedLevel();
std::string  recommendedLevelReason();

} // namespace Engine::Settings::Graphics
