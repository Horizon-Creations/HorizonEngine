#include <Engine/World/Entity.h>
#include <Engine/World/EntityObject.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/World/Level.h>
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

namespace World {
::Engine::Entity EntityObject::self() const
{
    return ::Engine::Entity(HE::api::entity::self(detail::ctx()));
}
} // namespace World

namespace Gameplay {
// A player's handle is its own instance (ctx.self); a character's is the object
// on its entity (EntityHost) — what HE::api::player speaks in.
void Player::possess(::Engine::Entity character)
{
    HE::api::Ctx& c = detail::ctx();
    HE::api::player::possess(c.self, HE::api::entity::instance(c, character.id()));
}
void Player::unpossess() { HE::api::player::unpossess(detail::ctx().self); }
::Engine::Entity Player::possessed() const
{
    HE::api::Ctx& c = detail::ctx();
    return ::Engine::Entity(HE::api::entity::owned(c, HE::api::player::possessed(c.self)));
}
} // namespace Gameplay

namespace World::Level {
void load(const Content::LevelAsset& level, bool hidden) { HE::api::scene::load(level.path(), hidden); }
} // namespace World::Level

namespace World::Entity {
::Engine::Entity findByName(const std::string& name)
{
    return ::Engine::Entity(HE::api::entity::findByName(detail::ctx(), name));
}
bool isValid(::Engine::Entity entity) { return entity.isValid(); }
} // namespace World::Entity

namespace World::Transform {

namespace {
// Column `axis` of the entity's world matrix (composed on the spot: the stored
// one is a frame old), signed and normalised. Zero without a world or transform.
Vec3 worldAxis(::Engine::Entity e, const Vec3& local)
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

Vec3 forward(::Engine::Entity entity) { return worldAxis(entity, Vec3(0.0f, 0.0f, -1.0f)); }
Vec3 right(::Engine::Entity entity) { return worldAxis(entity, Vec3(1.0f, 0.0f, 0.0f)); }
Vec3 up(::Engine::Entity entity) { return worldAxis(entity, Vec3(0.0f, 1.0f, 0.0f)); }

} // namespace World::Transform

namespace World {
EntityTransform::EntityTransform(const ::Engine::Entity& e) : m_entity(e.id()) {}
Vec3 EntityTransform::forward() const { return Transform::forward(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::right() const   { return Transform::right(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::up() const      { return Transform::up(::Engine::Entity(m_entity)); }
} // namespace World

} // namespace Engine
