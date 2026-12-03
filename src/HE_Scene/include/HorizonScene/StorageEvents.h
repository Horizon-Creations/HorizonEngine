#pragma once
#include "HorizonScene/EngineApi.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/ScriptContext.h"
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Scripting/ScriptEngine.h>
#include <cstdint>
#include <string>
#include <unordered_map>

// Engine::Storage's frame work, one entry point for the packaged game and the
// editor's play mode (a sibling of TimerSystem, built the same way and for the
// same reason): the preferences' interval write, and the file watches.
//
// A watched path that changed fires onFileChanged(path) at:
//   1. the HorizonCode Game Instance,
//   2. the level script,
//   3. every Lua/Python script instance of the session (onFileChanged(self, path);
//      every instance hears every change, like a timer).
// The path is spelled the way Storage.FileSystem.watch was called.
//
// The scan happens HERE and not on a thread: the sandbox root, the granted paths
// and the permission bits are process-wide statics that no lock guards, so a
// watcher thread resolving a path would race every file dialog. It costs a stat
// per watch per second.
struct StorageEvents
{
    // entity id → the Lua/Python script instance on it.
    using InstanceMap = std::unordered_map<uint32_t, ScriptEngine::InstanceId>;

    // Real seconds, like a timer. Returns how many file events fired, so an
    // event-driven host knows whether the frame that draws the reaction has to
    // be asked for.
    static int dispatch(double dtSeconds, HorizonCode::Runtime* runtime, HorizonWorld* world,
                        ScriptContext* scripts, const InstanceMap* instances)
    {
        HE::impl::prefs::poll(dtSeconds);
        HE::impl::fs::pollWatches(dtSeconds);
        int fired = 0;
        std::string changed;
        while (HE::impl::fs::takeChange(changed))
        {
            ++fired;
            if (runtime)
            {
                if (const HorizonCode::InstanceId gi = runtime->gameInstance())
                    runtime->fireOnFileChanged(gi, 0, changed);
                if (world)
                    if (const HorizonCode::InstanceId level = world->levelScriptInstance())
                        runtime->fireOnFileChanged(level, 0, changed);
            }
            if (scripts && instances)
                for (const auto& [entityId, inst] : *instances)
                {
                    (void)entityId;
                    scripts->callRpc(inst, "onFileChanged", { HorizonCode::Value::ofString(changed) });
                }
        }
        return fired;
    }
};
