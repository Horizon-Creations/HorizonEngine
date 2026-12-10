#pragma once
// The EnvironmentComponent's fields as X-lists: the single source of truth for
// its scripting API (HE::impl::env, the public World::Environment and
// World::Weather, their registry rows and display names) and its scene file
// (SceneSerializer). Adding a field to the component = adding one row here.
//   X(member, Name, "Display", …)  →  getter `member()`, setter `set<Name>()`
// The trailing column says where a field goes in the public API:
//   FLOAT: the submodule (Environment or Weather; World.md "Weather").
//   BOOL:  the public name, read as is<Public>() / set<Public>().
//   INT:   the enum the int stands for (World::Environment, World.md "New enums").
// Colours are vec3 in the component and Color (w = 1) on the public side.
#define HE_ENV_FIELDS_FLOAT(X) \
    X(timeOfDay,           TimeOfDay,           "Time Of Day",            Environment) \
    X(cycleSeconds,        CycleSeconds,        "Day Cycle Seconds",      Environment) \
    X(season,              Season,              "Season",                 Environment) \
    X(sunIntensity,        SunIntensity,        "Sun Intensity",          Environment) \
    X(moonIntensity,       MoonIntensity,       "Moon Intensity",         Environment) \
    X(moonPhase,           MoonPhase,           "Moon Phase",             Environment) \
    X(moonCycleDays,       MoonCycleDays,       "Moon Cycle Days",        Environment) \
    X(cloudCoverage,       CloudCoverage,       "Cloud Coverage",         Environment) \
    X(windDirection,       WindDirection,       "Wind Direction",         Weather) \
    X(windSpeed,           WindSpeed,           "Wind Speed",             Weather) \
    X(cloudHeight,         CloudHeight,         "Cloud Height",           Environment) \
    X(cloudDomeHeight,     CloudDomeHeight,     "Cloud Dome Height",      Environment) \
    X(cloudShadowStrength, CloudShadowStrength, "Cloud Shadow Strength",  Environment) \
    X(cloudEvolution,      CloudEvolution,      "Cloud Evolution",        Environment) \
    X(cloudDensity,        CloudDensity,        "Cloud Density",          Environment) \
    X(cloudFluffiness,     CloudFluffiness,     "Cloud Fluffiness",       Environment) \
    X(contrailAmount,      ContrailAmount,      "Contrail Amount",        Environment) \
    X(cirrusAmount,        CirrusAmount,        "Cirrus Amount",          Environment) \
    X(cirrusSeed,          CirrusSeed,          "Cirrus Seed",            Environment) \
    X(godRays,             GodRays,             "God Rays",               Environment) \
    X(shootingStars,       ShootingStars,       "Shooting Stars",         Environment) \
    X(lensFlare,           LensFlare,           "Lens Flare",             Environment) \
    X(fogDensity,          FogDensity,          "Fog Density",            Environment) \
    X(fogHeightFalloff,    FogHeightFalloff,    "Fog Height Falloff",     Environment) \
    X(fogVolumeDistance,   FogVolumeDistance,   "Fog Volume Distance",    Environment) \
    X(fogAnisotropy,       FogAnisotropy,       "Fog Anisotropy",         Environment) \
    X(fogNoiseAmount,      FogNoiseAmount,      "Fog Noise Amount",       Environment) \
    X(fogNoiseScale,       FogNoiseScale,       "Fog Noise Scale",        Environment) \
    X(fogBankDensity,      FogBankDensity,      "Fog Bank Density",       Environment) \
    X(fogBankBaseY,        FogBankBaseY,        "Fog Bank Base Y",        Environment) \
    X(fogBankThickness,    FogBankThickness,    "Fog Bank Thickness",     Environment) \
    X(fogLocalLightScatter, FogLocalLightScatter, "Fog Local Light Scatter", Environment) \
    X(rainAmount,          RainAmount,          "Rain Amount",            Weather) \
    X(snowAmount,          SnowAmount,          "Snow Amount",            Weather) \
    X(wetness,             Wetness,             "Wetness",                Weather) \
    X(flash,               Flash,               "Lightning Flash",        Weather) \
    X(auroraIntensity,     AuroraIntensity,     "Aurora Intensity",       Environment) \
    X(milkyWayIntensity,   MilkyWayIntensity,   "Milky Way Intensity",    Environment) \
    X(nebulaIntensity,     NebulaIntensity,     "Nebula Intensity",       Environment) \
    X(nebulaSeed,          NebulaSeed,          "Nebula Seed",            Environment) \
    X(nebulaCoverage,      NebulaCoverage,      "Nebula Coverage",        Environment) \
    X(auroraHeight,        AuroraHeight,        "Aurora Height",          Environment) \
    X(auroraFragmentation, AuroraFragmentation, "Aurora Fragmentation",   Environment) \
    X(starBrightness,      StarBrightness,      "Star Brightness",        Environment) \
    X(starSize,            StarSize,            "Star Size",              Environment) \
    X(starSizeVariation,   StarSizeVariation,   "Star Size Variation",    Environment) \
    X(starGlow,            StarGlow,            "Star Glow",              Environment) \
    X(starTwinkle,         StarTwinkle,         "Star Twinkle",           Environment) \
    X(starDensity,         StarDensity,         "Star Density",           Environment)
#define HE_ENV_FIELDS_BOOL(X) \
    X(dayNightCycle,       DayNightCycle,       "Day Night Cycle",        DayNightCycleEnabled) \
    X(autoAdvance,         AutoAdvance,         "Auto Advance Time",      AutoAdvanceEnabled) \
    X(moonPhaseAuto,       MoonPhaseAuto,       "Moon Phase Auto",        MoonPhaseAutomatic) \
    X(cloudShadows,        CloudShadows,        "Cloud Shadows",          CloudShadowsEnabled) \
    X(cloudInterShadows,   CloudInterShadows,   "Cloud Inter Shadows",    CloudInterShadowsEnabled) \
    X(lowResClouds,        LowResClouds,        "Low Res Clouds",         LowResCloudsEnabled)
#define HE_ENV_FIELDS_INT(X) \
    X(cloudMode,           CloudMode,           "Cloud Mode",             CloudMode) \
    X(cloudQuality,        CloudQuality,        "Cloud Quality",          EnvironmentQuality) \
    X(cloudStyle,          CloudStyle,          "Cloud Style",            CloudStyle) \
    X(cloudType,           CloudType,           "Cloud Type",             CloudType) \
    X(nebulaQuality,       NebulaQuality,       "Nebula Quality",         NebulaQuality) \
    X(fogMode,             FogMode,             "Fog Mode",               FogMode) \
    X(fogQuality,          FogQuality,          "Fog Quality",            EnvironmentQuality)
#define HE_ENV_FIELDS_COLOR(X) \
    X(sunColor,            SunColor,            "Sun Color") \
    X(moonColor,           MoonColor,           "Moon Color") \
    X(cloudTint,           CloudTint,           "Cloud Tint") \
    X(fogAlbedo,           FogAlbedo,           "Fog Albedo") \
    X(nebulaColor,         NebulaColor,         "Nebula Color 1") \
    X(nebulaColor2,        NebulaColor2,        "Nebula Color 2") \
    X(nebulaColor3,        NebulaColor3,        "Nebula Color 3") \
    X(auroraColor,         AuroraColor,         "Aurora Color") \
    X(auroraColorTop,      AuroraColorTop,      "Aurora Color Top") \
    X(starColor,           StarColor,           "Star Color")
