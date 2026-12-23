#pragma once
// Engine::World::Transform: where an entity is and which way it faces
// (docs/engine-api-inventory/World.md). position/rotation/scale are LOCAL (the
// offset inside the parent; rotation in Euler degrees, X pitch, Y yaw, Z roll);
// worldPosition/worldRotation and the directions are in WORLD space, composed
// through the parents. Setters teleport a body on the entity (keeping its velocity).
#include <Engine/EngineTypes.h>

namespace Engine {

class Entity;

// Inside Engine::World, `Entity` names the submodule World::Entity, so the
// handle is spelled ::Engine::Entity here.
namespace World::Transform {

Vec3 position(::Engine::Entity entity);   // (0,0,0) for an invalid entity
void setPosition(::Engine::Entity entity, Vec3 position);
Vec3 rotation(::Engine::Entity entity);   // the triple last set, as set
void setRotation(::Engine::Entity entity, Vec3 rotation);
Vec3 scale(::Engine::Entity entity);      // (1,1,1) for an invalid entity
void setScale(::Engine::Entity entity, Vec3 scale);
Vec3 worldPosition(::Engine::Entity entity);
void setWorldPosition(::Engine::Entity entity, Vec3 position);
// rotation() composed through the parents, in the same Euler degrees; without a
// parent the two are the same triple. Under an unevenly scaled parent it is the
// closest rotation (such a parent shears what hangs on it).
Vec3 worldRotation(::Engine::Entity entity);
void setWorldRotation(::Engine::Entity entity, Vec3 rotation);
// Turns the entity so that forward() (its -Z, like a camera's and a character's)
// points at `target`, a WORLD position, with the world's up as up and no roll. A
// target straight above or below keeps the heading; one at the entity's own place
// does nothing.
void lookAt(::Engine::Entity entity, Vec3 target);
// Between the two world positions; -1 when either is invalid.
float distance(::Engine::Entity a, ::Engine::Entity b);

// The way the entity faces (its -Z), its right (+X) and its up (+Y), in the
// world. Zero for an entity without a transform.
Vec3 forward(::Engine::Entity entity);
Vec3 right(::Engine::Entity entity);
Vec3 up(::Engine::Entity entity);

} // namespace World::Transform

namespace World {

// The member form of World::Transform: entity.transform().forward().
class EntityTransform
{
public:
    explicit EntityTransform(const ::Engine::Entity& e);
    Vec3 position() const;
    void setPosition(Vec3 position) const;
    Vec3 rotation() const;
    void setRotation(Vec3 rotation) const;
    Vec3 scale() const;
    void setScale(Vec3 scale) const;
    Vec3 worldPosition() const;
    void setWorldPosition(Vec3 position) const;
    Vec3 worldRotation() const;
    void setWorldRotation(Vec3 rotation) const;
    void lookAt(Vec3 target) const;
    float distance(const ::Engine::Entity& other) const;
    Vec3 forward() const;
    Vec3 right() const;
    Vec3 up() const;

private:
    uint32_t m_entity;
};

} // namespace World
} // namespace Engine
