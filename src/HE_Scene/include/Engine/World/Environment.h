#pragma once
// Engine::World::Environment: the sky of the level (World.md "Environment") —
// time of day, sun and moon, clouds, fog, stars, nebula, aurora. Every field of
// the Sky entity's Environment component, read with `<field>()` and written with
// `set<Field>()`; generated from <Engine/World/EnvironmentFields.h>. Without a
// Sky entity a read is 0 / false / black and a write does nothing.
#include <Engine/EngineTypes.h>
#include <Engine/World/EnvironmentFields.h>

namespace Engine::World::Environment {

// 0 = clouds painted on the sky dome (cheap, never come closer), 1 = 3D volumes.
HE_ENGINE_ENUM(CloudMode, "World.Environment", Dome, Volumetric)
// The sky's own three steps (cloud raymarch, fog froxels), not Settings' QualityLevel.
HE_ENGINE_ENUM(EnvironmentQuality, "World.Environment", Low, Medium, High)
HE_ENGINE_ENUM(CloudStyle, "World.Environment", Classic, Realistic)
// The kind of Realistic cloud (CloudStyle::Realistic only).
HE_ENGINE_ENUM(CloudType, "World.Environment",
               MixedCumulus, FlatCumulus, CumulusCongestus, Stratocumulus, Cumulonimbus)
HE_ENGINE_ENUM(NebulaQuality, "World.Environment", Performance, High, Max)
HE_ENGINE_ENUM(FogMode, "World.Environment", Analytic, Volumetric)

// The Weather fields (wind, rain, snow, wetness, flash) are World::Weather's.
#define HE_ENV_PUB_FLOAT_Weather(m, Name)
#define HE_ENV_PUB_FLOAT_Environment(m, Name) float m(); void set##Name(float value);
#define HE_ENV_PUB_FLOAT(m, Name, disp, Module) HE_ENV_PUB_FLOAT_##Module(m, Name)
#define HE_ENV_PUB_BOOL(m, Name, disp, Pub) bool is##Pub(); void set##Pub(bool value);
#define HE_ENV_PUB_INT(m, Name, disp, Enum) Enum m(); void set##Name(Enum value);
#define HE_ENV_PUB_COLOR(m, Name, disp) Color m(); void set##Name(Color color);
HE_ENV_FIELDS_FLOAT(HE_ENV_PUB_FLOAT)
HE_ENV_FIELDS_BOOL(HE_ENV_PUB_BOOL)
HE_ENV_FIELDS_INT(HE_ENV_PUB_INT)
HE_ENV_FIELDS_COLOR(HE_ENV_PUB_COLOR)
#undef HE_ENV_PUB_FLOAT
#undef HE_ENV_PUB_FLOAT_Environment
#undef HE_ENV_PUB_FLOAT_Weather
#undef HE_ENV_PUB_BOOL
#undef HE_ENV_PUB_INT
#undef HE_ENV_PUB_COLOR

// The season is one value that runs in a circle: 0 spring, 1 summer, 2 autumn,
// 3 winter, 4 spring again; 2.5 is half way from autumn to winter. season() and
// setSeason() above read and set it at once, this moves it there over `seconds`,
// the short way round the year. The sky and every material that reads the season follow.
void fadeSeason(float season, float seconds);

} // namespace Engine::World::Environment
