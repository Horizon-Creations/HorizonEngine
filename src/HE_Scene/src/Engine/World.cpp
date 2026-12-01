#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/TransformComponent.h"

namespace Engine {

bool Entity::isValid() const
{
    HE::api::Ctx& c = detail::ctx();
    return m_id != 0 && c.world && c.world->registry().valid(static_cast<entt::entity>(m_id));
}

namespace World::Transform {

namespace {
// Column `axis` of the entity's world matrix (composed on the spot: the stored
// one is a frame old), signed and normalised. Zero without a world or transform.
Vec3 worldAxis(Entity e, const Vec3& local)
{
    HE::api::Ctx& c = detail::ctx();
    if (!c.world || !e.isValid()) return Vec3(0.0f);
    const auto id = static_cast<entt::entity>(e.id());
    if (!c.world->registry().all_of<TransformComponent>(id)) return Vec3(0.0f);
    const Vec3 d = glm::mat3(HE::worldMatrixOf(*c.world, id)) * local;
    const float len = glm::length(d);
    return len > 1e-6f ? d / len : Vec3(0.0f);
}
} // namespace

Vec3 forward(Entity entity) { return worldAxis(entity, Vec3(0.0f, 0.0f, -1.0f)); }
Vec3 right(Entity entity)   { return worldAxis(entity, Vec3(1.0f, 0.0f, 0.0f)); }
Vec3 up(Entity entity)      { return worldAxis(entity, Vec3(0.0f, 1.0f, 0.0f)); }

} // namespace World::Transform

namespace World {
EntityTransform::EntityTransform(const Entity& e) : m_entity(e.id()) {}
Vec3 EntityTransform::forward() const { return Transform::forward(Entity(m_entity)); }
Vec3 EntityTransform::right() const   { return Transform::right(Entity(m_entity)); }
Vec3 EntityTransform::up() const      { return Transform::up(Entity(m_entity)); }
} // namespace World

} // namespace Engine
