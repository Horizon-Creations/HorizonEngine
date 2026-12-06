#pragma once
// Engine::Gameplay::PlayerCharacter: the body a Player possesses (Gameplay.md).
#include <Engine/World/EntityObject.h>

namespace Engine::Gameplay {

class PlayerCharacter : public World::EntityObject
{
public:
    static constexpr const char* kEngineBase = "PlayerCharacter";
};

} // namespace Engine::Gameplay
