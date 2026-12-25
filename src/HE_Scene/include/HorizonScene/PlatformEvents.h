#pragma once
#include "HorizonScene/GameInstanceHost.h"
#include "HorizonScene/ScriptContext.h"
#include <Localization/Localization.h>
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Scripting/ScriptEngine.h>
#include <cstdint>
#include <string>
#include <unordered_map>

// Engine::Platform's events (Platform.md), one entry point for the packaged game
// and the editor's play mode, a sibling of StorageEvents. They belong to the
// application, so they reach:
//   1. the HorizonCode Game Instance (and a native GameInstance class through its
//      compiled hooks),
//   2. every Lua/Python script instance of the session: onTrayItem(self, id),
//      onMenuItem(self, id), onWindowClosed(self, window) with an Engine.Window,
//      onWindowFocusChanged(self, focused).
// The Game Instance hears the focus from GameInstanceHost::setWindowFocus (it
// keeps the last state); focusChanged here is the scripts' half.
struct PlatformEvents
{
    // entity id → the Lua/Python script instance on it.
    using InstanceMap = std::unordered_map<uint32_t, ScriptEngine::InstanceId>;

    static void trayItem(const std::string& id, HorizonCode::Runtime* runtime,
                         ScriptContext* scripts, const InstanceMap* instances)
    {
        if (const HorizonCode::InstanceId gi = runtime ? runtime->gameInstance() : 0)
            runtime->fireOnTrayItem(gi, 0, id);
        toScripts(scripts, instances, "onTrayItem", HorizonCode::Value::ofString(id));
    }
    static void menuItem(const std::string& id, HorizonCode::Runtime* runtime,
                         ScriptContext* scripts, const InstanceMap* instances)
    {
        if (const HorizonCode::InstanceId gi = runtime ? runtime->gameInstance() : 0)
            runtime->fireOnMenuItem(gi, 0, id);
        toScripts(scripts, instances, "onMenuItem", HorizonCode::Value::ofString(id));
    }
    // `window` is the second window's id, which is its Window handle.
    static void windowClosed(uint32_t window, HorizonCode::Runtime* runtime,
                             ScriptContext* scripts, const InstanceMap* instances)
    {
        if (const HorizonCode::InstanceId gi = runtime ? runtime->gameInstance() : 0)
            runtime->fireOnWindowClosed(gi, 0, static_cast<int>(window));
        toScripts(scripts, instances, "onWindowClosed", HorizonCode::windowValue(static_cast<int>(window)));
    }
    static void focusChanged(bool focused, ScriptContext* scripts, const InstanceMap* instances)
    {
        toScripts(scripts, instances, "onWindowFocusChanged", HorizonCode::Value::ofBool(focused));
    }
    // Localization's, asked once per frame: the Game Instance's OnLanguageChanged,
    // then onLanguageChanged(self, language) in every script. True when it was told.
    static bool language(GameInstanceHost& game, ScriptContext* scripts, const InstanceMap* instances)
    {
        if (!game.pollLanguage()) return false;
        toScripts(scripts, instances, "onLanguageChanged", HorizonCode::Value::ofString(HE::loc::language()));
        return true;
    }

private:
    static void toScripts(ScriptContext* scripts, const InstanceMap* instances, const char* hook,
                          const HorizonCode::Value& arg)
    {
        if (!scripts || !instances) return;
        for (const auto& [entityId, inst] : *instances)
        {
            (void)entityId;
            scripts->callRpc(inst, hook, { arg });
        }
    }
};
