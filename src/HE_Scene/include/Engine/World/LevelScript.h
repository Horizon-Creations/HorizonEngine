#pragma once
// Engine::World::LevelScript: the logic of one level (World.md). Its class asset
// names the level; the engine runs it while that level is loaded.
#include <Engine/Scripting/Object.h>

namespace Engine::World {

class LevelScript : public Scripting::Object
{
public:
    static constexpr const char* kEngineBase = "LevelScript";
    virtual void onLevelLoaded() {}
    virtual void onLevelUnloaded() {}
};

} // namespace Engine::World
