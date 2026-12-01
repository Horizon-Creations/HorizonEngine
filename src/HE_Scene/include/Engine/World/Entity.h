#pragma once
// Engine::Entity: a thing in the world, as game code holds it (Thema 360,
// docs/engine-api-inventory/World.md). A handle: copying it copies the id, and a
// destroyed entity's handle stays invalid (entt versions its ids).
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine {

namespace World { class EntityTransform; }
namespace Rendering { class EntityMaterial; }
class ParticleEmitter;

class Entity
{
public:
    constexpr Entity() = default;
    // The raw id the scripts and pins carry. 0 is "no entity" (the world root
    // is entity 0 and never a gameplay entity, EngineApi.cpp explains).
    constexpr Entity(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    // Whether the entity still exists in the caller's world.
    bool isValid() const;

    // Its transform, read and written in place: entity.transform().forward().
    World::EntityTransform transform() const;
    // Its material's parameters: entity.material().setParam("Tint", c).
    Rendering::EntityMaterial material() const;
    // Its particle emitter: entity.particleEmitter().burst(20).
    ParticleEmitter particleEmitter() const;

private:
    uint32_t m_id = 0;
};

} // namespace Engine

#include <Engine/World/Transform.h>
#include <Engine/Rendering/Material.h>
#include <Engine/Rendering/Effects.h>

namespace Engine {
inline World::EntityTransform Entity::transform() const { return World::EntityTransform(*this); }
inline Rendering::EntityMaterial Entity::material() const { return Rendering::EntityMaterial(*this); }
inline ParticleEmitter Entity::particleEmitter() const { return Rendering::Effects::particleEmitter(*this); }

// Engine::World::Entity: finding and checking entities (World.md). The submodule
// shares its name with the handle; inside Engine::World the handle is ::Engine::Entity.
namespace World::Entity {

// The first entity with this name in the caller's world; an invalid Entity if none.
::Engine::Entity findByName(const std::string& name);
// Whether `entity` still exists in the caller's world (entity.isValid()).
bool isValid(::Engine::Entity entity);

} // namespace World::Entity
} // namespace Engine
