#pragma once
// Engine::Gameplay::Player: a local player (Gameplay.md "Classes"). It owns the
// input slot and possession; its input events arrive whether or not it drives a
// character, and a possessed character hears them too.
#include <Engine/Scripting/Object.h>
#include <Engine/World/Entity.h>

namespace Engine::Gameplay {

class Player : public Scripting::Object
{
public:
    // The engine's class name is still PlayerController (the Gameplay step renames it).
    static constexpr const char* kEngineBase = "PlayerController";

    // Take over the character on `character` (its PlayerCharacter class); the
    // previous one is released.
    void possess(::Engine::Entity character);
    void unpossess();
    // The entity of the character this player drives; invalid when none.
    ::Engine::Entity possessed() const;
};

} // namespace Engine::Gameplay
