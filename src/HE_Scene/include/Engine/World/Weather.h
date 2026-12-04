#pragma once
// Engine::World::Weather: wind, rain, snow, wetness and the lightning flash
// (World.md "Weather"), the weather fields of the Sky entity's Environment
// component. A Weather component in the level steers them toward its preset and
// lets go once something else sets them; flash is rewritten every frame of a
// storm. Without a Sky entity a read is 0 and a write does nothing.
#include <Engine/EngineTypes.h>
#include <Engine/World/EnvironmentFields.h>

namespace Engine::World::Weather {

#define HE_WX_PUB_FLOAT_Environment(m, Name)
#define HE_WX_PUB_FLOAT_Weather(m, Name) float m(); void set##Name(float value);
#define HE_WX_PUB_FLOAT(m, Name, disp, Module) HE_WX_PUB_FLOAT_##Module(m, Name)
HE_ENV_FIELDS_FLOAT(HE_WX_PUB_FLOAT)
#undef HE_WX_PUB_FLOAT
#undef HE_WX_PUB_FLOAT_Weather
#undef HE_WX_PUB_FLOAT_Environment

} // namespace Engine::World::Weather
