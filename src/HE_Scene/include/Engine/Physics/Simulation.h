#pragma once
// Engine::Physics::Simulation: the physics world itself (Physics.md "Simulation").
#include <Engine/EngineTypes.h>

namespace Engine::Physics::Simulation {

// m/s², (0, -9.81, 0) by default. Rigid bodies only: a character controller
// falls by its own component's gravity.
void setGravity(Vec3 gravity);
Vec3 gravity();

} // namespace Engine::Physics::Simulation
