#pragma once
// Engine::Gameplay::Movement: what a character is doing, read from its character
// controller (Gameplay.md "Movement"). Read-only, so a sync graph may call it from
// the animation phase. Without a controller every answer is 0 / false.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }

namespace Engine::Gameplay::Movement {

// Horizontal m/s (length of x, z): falling is not running.
float speed(const ::Engine::Entity& entity);
// m/s, positive rising, negative falling.
float verticalSpeed(const ::Engine::Entity& entity);
// The engine's one ground answer; Locomotion::jump asks the same.
bool isGrounded(const ::Engine::Entity& entity);
// The full character velocity, m/s.
Vec3 velocity(const ::Engine::Entity& entity);
// Planar m/s along the WORLD facing (negative = backwards) and to its right
// (negative = left): what a 2D blend space wants.
float forwardAmount(const ::Engine::Entity& entity);
float rightAmount(const ::Engine::Entity& entity);

} // namespace Engine::Gameplay::Movement

namespace Engine::Gameplay {

// The member form on the entity: entity.movement().isGrounded().
class EntityMovement
{
public:
    explicit EntityMovement(const ::Engine::Entity& e);
    float speed() const;
    float verticalSpeed() const;
    bool isGrounded() const;
    Vec3 velocity() const;
    float forwardAmount() const;
    float rightAmount() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Gameplay
