#pragma once
// Engine::World::Transform: where an entity is and which way it faces
// (docs/engine-api-inventory/World.md). Directions are in WORLD space, composed
// through the parents, and unit length.
#include <Engine/EngineTypes.h>

namespace Engine {

class Entity;

// Inside Engine::World, `Entity` names the submodule World::Entity, so the
// handle is spelled ::Engine::Entity here.
namespace World::Transform {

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
    Vec3 forward() const;
    Vec3 right() const;
    Vec3 up() const;

private:
    uint32_t m_entity;
};

} // namespace World
} // namespace Engine
