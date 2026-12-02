#pragma once
#include <HorizonScene/FixedStep.h>
#include <HorizonScene/ScriptContext.h>

namespace HorizonCode { class Runtime; }

// Scripting::Events' FixedTick: every object's onFixedTick at the project's
// fixed step (ProjectGameSettings::fixedTimestep / maxFixedSteps). It replaces
// the fixed-rate update the removed C ABI game logic had, and reaches every
// object instead: HorizonCode graphs and native C++ classes in `runtime` (the
// Game Instance and the level script included), and the Lua/Python scripts in
// `textScripts`. The game and the editor's Play call it once a frame with GAME
// time, so a pause stops it and slow motion slows it, like physics.
namespace HE {

FixedStepResult runFixedTicks(float& accumulator, float gameDt, float timeScale,
                              float fixedTimestep, int maxFixedSteps,
                              HorizonCode::Runtime* runtime, ScriptContext* scripts,
                              const ScriptContext::InstanceMap& textScripts);

} // namespace HE
