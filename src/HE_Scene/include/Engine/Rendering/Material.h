#pragma once
// Engine::Rendering::Material: an entity's material parameters by name
// (docs/engine-api-inventory/Rendering.md). Scalars and Vec3s travel as a Color
// (x, y, z, w); unused components are 0.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine {

class Entity;

namespace Rendering::Material {

// The parameter's value in the entity's material ASSET (not a Details override);
// zero when the entity has no material or the material no such parameter.
Color param(::Engine::Entity entity, const std::string& name);
// Writes the SHARED material asset: every entity using it changes. False when
// the entity has no material or the material does not declare `name`.
bool  setParam(::Engine::Entity entity, const std::string& name, const Color& value);

} // namespace Rendering::Material

namespace Rendering {

// The member form of Rendering::Material: entity.material().param(name).
class EntityMaterial
{
public:
    explicit EntityMaterial(const ::Engine::Entity& e);
    Color param(const std::string& name) const;
    bool  setParam(const std::string& name, const Color& value) const;

private:
    uint32_t m_entity;
};

} // namespace Rendering
} // namespace Engine
