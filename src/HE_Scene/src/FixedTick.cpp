#include "HorizonScene/FixedTick.h"
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Diagnostics/Log.h>

namespace HE {

FixedStepResult runFixedTicks(float& accumulator, float gameDt, float timeScale,
                              float fixedTimestep, int maxFixedSteps,
                              HorizonCode::Runtime* runtime, ScriptContext* scripts,
                              const ScriptContext::InstanceMap& textScripts)
{
    static const std::string kHook = "onFixedTick";
    const FixedStepResult r = advanceFixedSteps(accumulator, gameDt, fixedTimestep, timeScale,
        [&](float step)
        {
            if (runtime) runtime->fireFixedTickAll(step);
            if (scripts)
            {
                const std::vector<HorizonCode::Value> args{ HorizonCode::Value::ofFloat(step) };
                // A script without onFixedTick answers false here: not an error.
                for (const auto& [entity, inst] : textScripts) scripts->callRpc(inst, kHook, args);
            }
        },
        maxFixedSteps);
    // Falling behind is worth knowing even once the cap bounds what it costs.
    if (r.dropped)
        HE_LOG_THROTTLE(Core, Warning, 2.0,
                        "Fixed tick is falling behind: %d step(s) ran (the cap) and the rest of "
                        "the frame's time was dropped to keep real time", r.steps);
    return r;
}

} // namespace HE
