#include <Engine/World/Entity.h>
#include <Engine/World/EntityObject.h>
#include <Engine/Gameplay/Player.h>
#include <Engine/World/Level.h>
#include <Engine/World/Streaming.h>
#include <Engine/Content/Assets.h>
#include "EngineImpl.h"
#include "HorizonScene/CellRuntime.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/TransformComponent.h"
#include <ContentManager/ContentManager.h>
#include <algorithm>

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
namespace sc = HE::api::scene;
void load(const Content::LevelAsset& level, bool hidden) { sc::load(level.path(), hidden); }
::Engine::Zone loadAdditive(const Content::LevelAsset& level, bool hidden, Vec3 position)
{
    return ::Engine::Zone(static_cast<uint32_t>(sc::loadAdditive(level.path(), hidden, position)));
}
void activatePending() { sc::activate(); }
bool hasPendingLevel() { return sc::hasPendingLevel(); }
std::vector<::Engine::Zone> loadedZones()
{
    std::vector<::Engine::Zone> out;
    for (int z : sc::loadedZones()) out.emplace_back(static_cast<uint32_t>(z));
    return out;
}
std::vector<Content::LevelAsset> available()
{
    std::vector<Content::LevelAsset> out;
    for (std::string& p : sc::availableScenes(detail::ctx())) out.emplace_back(std::move(p));
    return out;
}

namespace Zone {
bool isValid(::Engine::Zone zone) { return zone.id() != 0 && sc::zoneInfo(static_cast<int>(zone.id())) != nullptr; }
void unload(::Engine::Zone zone) { sc::unloadZone(static_cast<int>(zone.id())); }
// Queued, so it orders after a loadAdditive of the same frame.
void setVisible(::Engine::Zone zone, bool visible) { sc::requestZoneVisible(static_cast<int>(zone.id()), visible); }
Vec3 position(::Engine::Zone zone) { return sc::zonePosition(detail::ctx(), static_cast<int>(zone.id())); }
void setPosition(::Engine::Zone zone, Vec3 position) { sc::requestZonePosition(static_cast<int>(zone.id()), position); }
Content::LevelAsset level(::Engine::Zone zone) { return Content::LevelAsset(sc::zoneScene(static_cast<int>(zone.id()))); }
} // namespace Zone
} // namespace World::Level

namespace World::Entity {
namespace en = HE::api::entity;
std::string name(::Engine::Entity entity) { return en::getName(detail::ctx(), entity.id()); }
::Engine::Entity spawn(::Engine::Entity parent, const std::string& name)
{
    return ::Engine::Entity(en::spawn(detail::ctx(), parent.id(), name.empty() ? std::string("Entity") : name));
}
void destroy(::Engine::Entity entity) { en::destroy(detail::ctx(), entity.id()); }
::Engine::Entity spawnClass(const Content::ClassAsset& cls, Vec3 p)
{
    return ::Engine::Entity(en::spawnClass(detail::ctx(), cls.path(), p.x, p.y, p.z));
}
::Engine::Entity spawnClass(const Content::ClassAsset& cls, Vec3 p, Vec3 r)
{
    return ::Engine::Entity(en::spawnClassRotated(detail::ctx(), cls.path(), p.x, p.y, p.z, r.x, r.y, r.z));
}
void destroyObject(uint32_t object) { en::destroyObject(detail::ctx(), object); }
::Engine::Entity self() { return ::Engine::Entity(en::self(detail::ctx())); }
uint32_t selfObject() { return en::selfObject(detail::ctx()); }
uint32_t object(::Engine::Entity entity) { return en::instance(detail::ctx(), entity.id()); }
::Engine::Entity owner(uint32_t object) { return ::Engine::Entity(en::owned(detail::ctx(), object)); }
::Engine::Entity findByName(const std::string& name)
{
    return ::Engine::Entity(en::findByName(detail::ctx(), name));
}
bool isValid(::Engine::Entity entity) { return entity.isValid(); }
void setVisible(::Engine::Entity entity, bool visible) { en::setVisible(detail::ctx(), entity.id(), visible); }
bool isVisible(::Engine::Entity entity) { return en::getVisible(detail::ctx(), entity.id()); }
bool saveState(::Engine::Entity entity) { return en::saveState(detail::ctx(), entity.id()); }
bool hasSavedState(::Engine::Entity entity) { return en::hasSavedState(detail::ctx(), entity.id()); }
bool applySavedState(::Engine::Entity entity) { return en::applySavedState(detail::ctx(), entity.id()); }
} // namespace World::Entity

namespace World::Streaming {
namespace st = HE::api::streaming;
StreamingCell cellAt(Vec3 position)
{
    const st::Cell c = st::cellAt(detail::ctx(), position);
    return { c.x, c.z, c.exists };
}
bool isLoaded(const StreamingCell& cell) { return st::isLoaded(detail::ctx(), cell.x, cell.z); }
bool isSettled(Vec3 position, float radius) { return st::isSettled(detail::ctx(), position, radius); }
::Engine::StreamingPin pin(Vec3 position, float radius)
{
    return ::Engine::StreamingPin(static_cast<uint32_t>(std::max(0, st::pin(detail::ctx(), position, radius))));
}
namespace StreamingPin {
bool isValid(::Engine::StreamingPin pin)
{
    const HE::CellRuntime* r = st::installed();
    return pin.id() != 0 && r && r->isPinned(static_cast<int>(pin.id()));
}
bool unpin(::Engine::StreamingPin pin) { return st::unpin(detail::ctx(), static_cast<int>(pin.id())); }
} // namespace StreamingPin
} // namespace World::Streaming

namespace Content::Assets {
namespace co = HE::api::content;
AnyAsset load(const std::string& path)
{
    return co::loadId(detail::ctx(), path) != HE::UUID{} ? AnyAsset(path) : AnyAsset();
}
bool unload(const std::string& path) { return co::unload(detail::ctx(), path); }
bool isLoaded(const std::string& path) { return co::isLoaded(detail::ctx(), path); }
AssetType type(const std::string& path)
{
    // The two lists match entry for entry (Assets.h); Scene is spelled Level.
    static_assert(static_cast<int>(AssetType::CameraShake) == static_cast<int>(HE::AssetType::CameraShake));
    HE::api::Ctx& c = detail::ctx();
    if (!c.content || path.empty()) return AssetType::Unknown;
    const HE::UUID id = c.content->idForPath(path);
    return id == HE::UUID{} ? AssetType::Unknown : static_cast<AssetType>(c.content->assetType(id));
}
} // namespace Content::Assets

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

namespace tf = HE::api::transform;
Vec3 position(::Engine::Entity e) { return tf::getPosition(detail::ctx(), e.id()); }
void setPosition(::Engine::Entity e, Vec3 p) { tf::setPosition(detail::ctx(), e.id(), p); }
Vec3 rotation(::Engine::Entity e) { return tf::getRotation(detail::ctx(), e.id()); }
void setRotation(::Engine::Entity e, Vec3 r) { tf::setRotation(detail::ctx(), e.id(), r); }
Vec3 scale(::Engine::Entity e) { return tf::getScale(detail::ctx(), e.id()); }
void setScale(::Engine::Entity e, Vec3 s) { tf::setScale(detail::ctx(), e.id(), s); }
Vec3 worldPosition(::Engine::Entity e) { return tf::getWorldPosition(detail::ctx(), e.id()); }
void setWorldPosition(::Engine::Entity e, Vec3 p) { tf::setWorldPosition(detail::ctx(), e.id(), p); }
// Entity 0 is the world root to HE::api, but "no entity" here: -1 for it too.
float distance(::Engine::Entity a, ::Engine::Entity b)
{
    return a.isValid() && b.isValid() ? HE::api::entity::distance(detail::ctx(), a.id(), b.id()) : -1.0f;
}

Vec3 forward(::Engine::Entity entity) { return worldAxis(entity, Vec3(0.0f, 0.0f, -1.0f)); }
Vec3 right(::Engine::Entity entity) { return worldAxis(entity, Vec3(1.0f, 0.0f, 0.0f)); }
Vec3 up(::Engine::Entity entity) { return worldAxis(entity, Vec3(0.0f, 1.0f, 0.0f)); }

} // namespace World::Transform

namespace World {
EntityTransform::EntityTransform(const ::Engine::Entity& e) : m_entity(e.id()) {}
Vec3 EntityTransform::position() const              { return Transform::position(m_entity); }
void EntityTransform::setPosition(Vec3 p) const        { Transform::setPosition(m_entity, p); }
Vec3 EntityTransform::rotation() const              { return Transform::rotation(m_entity); }
void EntityTransform::setRotation(Vec3 r) const        { Transform::setRotation(m_entity, r); }
Vec3 EntityTransform::scale() const                 { return Transform::scale(m_entity); }
void EntityTransform::setScale(Vec3 s) const           { Transform::setScale(m_entity, s); }
Vec3 EntityTransform::worldPosition() const         { return Transform::worldPosition(m_entity); }
void EntityTransform::setWorldPosition(Vec3 p) const   { Transform::setWorldPosition(m_entity, p); }
float EntityTransform::distance(const ::Engine::Entity& o) const { return Transform::distance(m_entity, o); }
Vec3 EntityTransform::forward() const { return Transform::forward(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::right() const   { return Transform::right(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::up() const      { return Transform::up(::Engine::Entity(m_entity)); }
} // namespace World

} // namespace Engine
