#pragma once
// Engine::Gameplay::Movement: what a character is doing, read from its character
// controller (Gameplay.md "Movement"). Read-only, so a sync graph may call it from
// the animation phase. Without a controller every answer is 0 / false.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }
namespace Engine::Physics::Query { struct RaycastHit; }   // Engine/Physics/Query.h

namespace Engine::Gameplay::Movement {

// Horizontal m/s (length of x, z): falling is not running.
float speed(const ::Engine::Entity& entity);
// m/s, positive rising, negative falling.
float verticalSpeed(const ::Engine::Entity& entity);
// The engine's one ground answer; Locomotion::jump asks the same.
bool isGrounded(const ::Engine::Entity& entity);
// The full character velocity, m/s, relative to the ground it stands on: zero
// when standing on a moving ship. In the world it is velocity + groundVelocity.
Vec3 velocity(const ::Engine::Entity& entity);
// What it stands on: the entity, the point under the feet, the normal, the layer
// and the surface (distance and depth 0). Known from the last physics step, so no
// query. Also on a slope too steep to stand on, where isGrounded is false; a miss
// in the air and without a physics world.
Physics::Query::RaycastHit ground(const ::Engine::Entity& entity);
// m/s the ground carries it with: the velocity of the platform under the feet,
// and after a jump off it the horizontal part, kept until it lands. Zero on
// ground that is moved by teleporting it, which has no velocity, and on a dynamic
// body lighter than the character, which does not carry it.
Vec3 groundVelocity(const ::Engine::Entity& entity);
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
    Physics::Query::RaycastHit ground() const;
    Vec3 groundVelocity() const;
    float forwardAmount() const;
    float rightAmount() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Gameplay
