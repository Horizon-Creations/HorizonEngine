#pragma once
// Engine::Gameplay::Navigation: sending an agent across the baked NavMesh
// (Gameplay.md "Navigation"). Every function needs a Nav Agent component; without
// one it logs a throttled warning and answers neutrally.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine { class Entity; }

namespace Engine::Gameplay::Navigation {

// Plan a route to a WORLD point (the NavMesh is world space) and start walking.
// False when there is no baked NavMesh, the point is off it or unreachable; a
// refused call also stops a running walk.
bool moveTo(const ::Engine::Entity& entity, Vec3 destination);
// Halt and drop the route.
void stop(const ::Engine::Entity& entity);
// False again on arrival.
bool isMoving(const ::Engine::Entity& entity);
// Whether a followable route exists (isMoving is the order, this the way).
bool hasPath(const ::Engine::Entity& entity);
// Metres along the route; -1 (not 0) without one.
float remainingDistance(const ::Engine::Entity& entity);
// The agent's own m/s; negative clamps to 0.
void setSpeed(const ::Engine::Entity& entity, float speed);

} // namespace Engine::Gameplay::Navigation

namespace Engine::Gameplay {

// The member form on the entity: entity.navigation().moveTo(p).
class EntityNavigation
{
public:
    explicit EntityNavigation(const ::Engine::Entity& e);
    bool moveTo(Vec3 destination) const;
    void stop() const;
    bool isMoving() const;
    bool hasPath() const;
    float remainingDistance() const;
    void setSpeed(float speed) const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Gameplay
