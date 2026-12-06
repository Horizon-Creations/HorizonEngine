#include "HorizonScene/EnvironmentPush.h"
#include "HorizonScene/Components/EnvironmentComponent.h"
#include <algorithm>
#include <cmath>

namespace HE {

IRenderer::EnvironmentSettings makeEnvironmentSettings(EnvironmentComponent& env, float dt)
{
    // Auto-advance the day-night cycle (time flows with real time).
    if (env.dayNightCycle && env.autoAdvance && dt > 0.0f)
    {
        const float dayFrac = dt / std::max(env.cycleSeconds, 1.0f);
        env.timeOfDay += dayFrac;
        env.timeOfDay -= std::floor(env.timeOfDay); // wrap to [0,1)
        // Lunar cycle: the moon phase advances one full cycle per moonCycleDays day-night cycles.
        if (env.moonPhaseAuto)
        {
            env.moonPhase += dayFrac / std::max(env.moonCycleDays, 0.1f);
            env.moonPhase -= std::floor(env.moonPhase);
        }
    }

    IRenderer::EnvironmentSettings s{
        .dayNightCycle = env.dayNightCycle, .timeOfDay = env.timeOfDay,
        .sunColor = env.sunColor, .sunIntensity = env.sunIntensity,
        .moonColor = env.moonColor, .moonIntensity = env.moonIntensity,
        .moonPhase = env.moonPhase,
        .cloudCoverage = env.cloudCoverage,
        .fogDensity = env.fogDensity, .fogHeightFalloff = env.fogHeightFalloff,
        .fogMode = env.fogMode, .fogQuality = env.fogQuality,
        .fogVolumeDistance = env.fogVolumeDistance, .fogAlbedo = env.fogAlbedo,
        .fogAnisotropy = env.fogAnisotropy, .fogNoiseAmount = env.fogNoiseAmount,
        .fogNoiseScale = env.fogNoiseScale, .fogBankDensity = env.fogBankDensity,
        .fogBankBaseY = env.fogBankBaseY, .fogBankThickness = env.fogBankThickness,
        .fogLocalLightScatter = env.fogLocalLightScatter,
        .auroraIntensity = env.auroraIntensity,
        .milkyWayIntensity = env.milkyWayIntensity, .nebulaIntensity = env.nebulaIntensity,
        .nebulaColor = env.nebulaColor, .nebulaColor2 = env.nebulaColor2,
        .nebulaColor3 = env.nebulaColor3, .nebulaSeed = env.nebulaSeed,
        .nebulaCoverage = env.nebulaCoverage,
        .nebulaQuality = env.nebulaQuality,
        .auroraColor = env.auroraColor,
        .auroraColorTop = env.auroraColorTop,
        .auroraHeight = env.auroraHeight, .auroraFragmentation = env.auroraFragmentation,
        .windDirection = env.windDirection, .windSpeed = env.windSpeed, .flash = env.flash,
        .wetness = env.wetness, .snowAmount = env.snowAmount, .rainAmount = env.rainAmount,
        .puddleAmount = env.puddleAmount, .snowCover = env.snowCover, .puddleSize = env.puddleSize,
        .season = wrapSeason(env.season),
        .cloudMode = env.cloudMode, .cloudHeight = env.cloudHeight, .cloudDomeHeight = env.cloudDomeHeight,
        .cloudQuality = env.cloudQuality, .lowResClouds = env.lowResClouds,
        .cloudShadows = env.cloudShadows, .cloudShadowStrength = env.cloudShadowStrength,
        .cloudStyle = env.cloudStyle, .cloudType = env.cloudType, .cloudInterShadows = env.cloudInterShadows,
        .cloudEvolution = env.cloudEvolution,
        .cloudDensity = env.cloudDensity, .cloudFluffiness = env.cloudFluffiness,
        .cloudTint = env.cloudTint,
        .contrailAmount = env.contrailAmount,
        .cirrusAmount = env.cirrusAmount, .cirrusSeed = env.cirrusSeed,
        .godRays = env.godRays, .shootingStars = env.shootingStars, .lensFlare = env.lensFlare,
        .starBrightness = env.starBrightness, .starColor = env.starColor,
        .starSize = env.starSize, .starSizeVariation = env.starSizeVariation,
        .starGlow = env.starGlow, .starTwinkle = env.starTwinkle,
        .starDensity = env.starDensity};

    // The season's sky acts on this copy only: the component keeps what was authored, so the
    // weather (which owns cloudCoverage there) and the saved scene never see it. The summer
    // entry is the identity, bit for bit.
    const SeasonSky sky = seasonSkyAt(env, env.season);
    s.sunTilt     = sky.sunTilt;
    s.timeOfDay   = seasonDayTime(s.timeOfDay, sky.daylight);
    s.seasonLight = sky.lightColor;
    s.sunColor   *= sky.lightColor;
    s.skyTint     = sky.skyTint;
    if (sky.cloudOffset != 0.0f) s.cloudCoverage = std::clamp(s.cloudCoverage + sky.cloudOffset, 0.0f, 1.0f);
    return s;
}

float seasonDayTime(float timeOfDay, float daylight)
{
    if (daylight == 0.5f) return timeOfDay;   // exact: summer must not move the clock by a rounding
    const float half = 0.5f * std::clamp(daylight, kSeasonDaylightMin, kSeasonDaylightMax);
    const float u    = std::abs(timeOfDay - 0.5f);   // distance from noon, 0..0.5
    // Noon and midnight stay; sunrise and sunset (0.25 / 0.75 on the sun's clock) sit `half` from noon.
    const float v = u <= half ? u * 0.25f / half : 0.25f + (u - half) * 0.25f / (0.5f - half);
    return timeOfDay < 0.5f ? 0.5f - v : 0.5f + v;
}

SeasonSky seasonSkyAt(const EnvironmentComponent& env, float season)
{
    const float s = wrapSeason(season);
    const int   a = static_cast<int>(s) % kSeasonCount;
    const float t = s - std::floor(s);
    const SeasonSky& A = env.seasonSky[a];
    if (t == 0.0f) return A;   // exact, so the summer entry is the summer picture bit for bit
    const SeasonSky& B = env.seasonSky[(a + 1) % kSeasonCount];
    return { glm::mix(A.sunTilt, B.sunTilt, t), glm::mix(A.daylight, B.daylight, t),
             glm::mix(A.lightColor, B.lightColor, t), glm::mix(A.skyTint, B.skyTint, t),
             glm::mix(A.cloudOffset, B.cloudOffset, t) };
}

void fadeSeason(EnvironmentComponent& env, float target, float seconds)
{
    const float from = wrapSeason(env.season);
    float delta = wrapSeason(target) - from;          // -4..4
    if (delta > 2.0f)  delta -= 4.0f;                 // the short way round;
    if (delta < -2.0f) delta += 4.0f;                 // exactly half a year away goes forward
    env.season         = from;
    env.seasonTarget   = from + delta;
    env.seasonFadeLeft = std::isfinite(seconds) ? std::max(seconds, 0.0f) : 0.0f;
    if (env.seasonFadeLeft <= 0.0f) env.season = wrapSeason(env.seasonTarget);
    env.seasonLast = env.season;
}

void tickSeason(EnvironmentComponent& env, float dt)
{
    if (env.season != env.seasonLast) env.seasonFadeLeft = 0.0f;   // set from outside
    if (env.seasonFadeLeft > 0.0f && dt > 0.0f)
    {
        const float step = std::min(dt, env.seasonFadeLeft);
        env.season += (env.seasonTarget - env.season) * (step / env.seasonFadeLeft);
        env.seasonFadeLeft -= step;
        if (env.seasonFadeLeft <= 0.0f) env.season = env.seasonTarget;
    }
    const float folded = wrapSeason(env.season);
    env.seasonTarget += folded - env.season;   // the fade's end moves with the fold
    env.season = env.seasonLast = folded;
}

} // namespace HE
