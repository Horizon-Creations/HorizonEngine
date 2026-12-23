#include <Engine/World/Entity.h>
#include <Engine/World/EntityObject.h>
#include <Engine/World/Level.h>
#include <Engine/World/Streaming.h>
#include <Engine/World/Water.h>
#include <Engine/World/Weather.h>
#include <Engine/World/Environment.h>
#include <Engine/World/Trails.h>
#include <Engine/Content/Assets.h>
#include "EngineImpl.h"
#include "HorizonScene/CellRuntime.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/HierarchyComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include <ContentManager/ContentManager.h>
#include <algorithm>
#include <cmath>

namespace Engine {

bool Entity::isValid() const
{
    HE::impl::Ctx& c = detail::ctx();
    return m_id != 0 && c.world && c.world->registry().valid(static_cast<entt::entity>(m_id));
}

namespace World {
::Engine::Entity EntityObject::self() const
{
    return ::Engine::Entity(HE::impl::entity::self(detail::ctx()));
}
} // namespace World

namespace World::Level {
namespace sc = HE::impl::scene;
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
// Valid from the frame loadAdditive asked for it: a queued or loading zone counts.
bool isValid(::Engine::Zone zone)
{
    const int id = static_cast<int>(zone.id());
    return id != 0 && (sc::zoneInfo(id) != nullptr || sc::isZonePending(id));
}
void unload(::Engine::Zone zone) { sc::unloadZone(static_cast<int>(zone.id())); }
// Queued, so it orders after a loadAdditive of the same frame.
void setVisible(::Engine::Zone zone, bool visible) { sc::requestZoneVisible(static_cast<int>(zone.id()), visible); }
Vec3 position(::Engine::Zone zone) { return sc::zonePosition(detail::ctx(), static_cast<int>(zone.id())); }
void setPosition(::Engine::Zone zone, Vec3 position) { sc::requestZonePosition(static_cast<int>(zone.id()), position); }
Content::LevelAsset level(::Engine::Zone zone) { return Content::LevelAsset(sc::zoneScene(static_cast<int>(zone.id()))); }
} // namespace Zone
} // namespace World::Level

namespace World::Entity {
namespace en = HE::impl::entity;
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
void destroyObject(const ::Engine::Object& object) { en::destroyObject(detail::ctx(), object.id()); }
::Engine::Entity self() { return ::Engine::Entity(en::self(detail::ctx())); }
::Engine::Object selfObject() { return ::Engine::Object(en::selfObject(detail::ctx())); }
::Engine::Object object(::Engine::Entity entity)
{
    return ::Engine::Object(static_cast<uint32_t>(en::instance(detail::ctx(), entity.id())));
}
::Engine::Entity owner(const ::Engine::Object& object)
{
    // Made from an entity, the object sits on that one (class or not).
    if (object.sourceEntity()) return ::Engine::Entity(object.sourceEntity());
    return ::Engine::Entity(en::owned(detail::ctx(), object.id()));
}
::Engine::Entity findByName(const std::string& name)
{
    return ::Engine::Entity(en::findByName(detail::ctx(), name));
}
bool isValid(::Engine::Entity entity) { return entity.isValid(); }
void setVisible(::Engine::Entity entity, bool visible) { en::setVisible(detail::ctx(), entity.id(), visible); }
bool isVisible(::Engine::Entity entity) { return en::getVisible(detail::ctx(), entity.id()); }

namespace {
const HierarchyComponent* linksOf(::Engine::Entity e)
{
    return e.isValid() ? detail::ctx().world->registry().try_get<HierarchyComponent>(static_cast<entt::entity>(e.id()))
                       : nullptr;
}
// Every body on `e` and under it to where its transform stands now. Physics holds
// WORLD poses: left alone, the next step would write the old place back.
void moveBodies(HE::impl::Ctx& c, entt::entity e)
{
    const auto id = static_cast<uint32_t>(e);
    if (c.physics->hasPhysics(id))
        HE::impl::transform::setRotation(c, id, HE::impl::transform::getRotation(c, id));
    if (const auto* h = c.world->registry().try_get<HierarchyComponent>(e))
        for (const entt::entity child : h->children) moveBodies(c, child);
}
} // namespace

::Engine::Entity parent(::Engine::Entity entity)
{
    const HierarchyComponent* h = linksOf(entity);
    // Everything hangs on the world root; to game code that is "no parent".
    if (!h || h->parent == entt::null || h->parent == detail::ctx().world->rootEntity()) return {};
    return ::Engine::Entity(static_cast<uint32_t>(h->parent));
}
bool setParent(::Engine::Entity entity, ::Engine::Entity newParent, bool keepWorld)
{
    if (!entity.isValid() || (newParent.id() != 0 && !newParent.isValid())) return false;
    if (parent(entity).id() == newParent.id()) return true;
    HE::impl::Ctx& c = detail::ctx();
    const auto e  = static_cast<entt::entity>(entity.id());
    const auto to = newParent.id() != 0 ? static_cast<entt::entity>(newParent.id()) : c.world->rootEntity();
    const glm::mat4 before = HE::worldMatrixOf(*c.world, e);
    const glm::quat turned = HE::worldRotationOf(*c.world, e);
    // Nothing under a parent scaled to zero stands anywhere but in it.
    if (keepWorld && glm::determinant(glm::mat3(HE::worldMatrixOf(*c.world, to))) == 0.0f) return false;
    if (!c.world->reparentEntity(e, to)) return false;
    // Kept in place, the bodies are where they belong already.
    if (keepWorld)
    {
        HE::keepWorldPose(*c.world, e, before);
        // A matrix with a zero scale has no rotation to read, and a thing that is about
        // to pop up in the hand has one.
        auto* t = c.world->registry().try_get<TransformComponent>(e);
        if (t && (t->scale.x == 0.0f || t->scale.y == 0.0f || t->scale.z == 0.0f))
            t->rotation = HE::localRotationForWorld(*c.world, e, turned);
    }
    else if (c.physics) moveBodies(c, e);
    return true;
}
std::vector<::Engine::Entity> children(::Engine::Entity entity)
{
    std::vector<::Engine::Entity> out;
    if (const HierarchyComponent* h = linksOf(entity))
        for (const entt::entity c : h->children) out.emplace_back(static_cast<uint32_t>(c));
    return out;
}

bool hasTag(::Engine::Entity entity, const std::string& tag) { return en::hasTag(detail::ctx(), entity.id(), tag); }
void addTag(::Engine::Entity entity, const std::string& tag) { en::addTag(detail::ctx(), entity.id(), tag); }
void removeTag(::Engine::Entity entity, const std::string& tag) { en::removeTag(detail::ctx(), entity.id(), tag); }
std::vector<std::string> tags(::Engine::Entity entity) { return en::tags(detail::ctx(), entity.id()); }
} // namespace World::Entity

namespace World::Streaming {
namespace st = HE::impl::streaming;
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
namespace co = HE::impl::content;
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
    HE::impl::Ctx& c = detail::ctx();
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
    HE::impl::Ctx& c = detail::ctx();
    if (!c.world || !e.isValid()) return Vec3(0.0f);
    const auto id = static_cast<entt::entity>(e.id());
    if (!c.world->registry().all_of<TransformComponent>(id)) return Vec3(0.0f);
    const Vec3 d = glm::mat3(HE::worldMatrixOf(*c.world, id)) * local;
    const float len = glm::length(d);
    return len > 1e-6f ? d / len : Vec3(0.0f);
}
} // namespace

namespace tf = HE::impl::transform;
Vec3 position(::Engine::Entity e) { return tf::getPosition(detail::ctx(), e.id()); }
void setPosition(::Engine::Entity e, Vec3 p) { tf::setPosition(detail::ctx(), e.id(), p); }
Vec3 rotation(::Engine::Entity e) { return tf::getRotation(detail::ctx(), e.id()); }
void setRotation(::Engine::Entity e, Vec3 r) { tf::setRotation(detail::ctx(), e.id(), r); }
Vec3 scale(::Engine::Entity e) { return tf::getScale(detail::ctx(), e.id()); }
void setScale(::Engine::Entity e, Vec3 s) { tf::setScale(detail::ctx(), e.id(), s); }
Vec3 worldPosition(::Engine::Entity e) { return tf::getWorldPosition(detail::ctx(), e.id()); }
void setWorldPosition(::Engine::Entity e, Vec3 p) { tf::setWorldPosition(detail::ctx(), e.id(), p); }
// At the top level local IS world, and the triple stays spelt as it was set.
Vec3 worldRotation(::Engine::Entity e)
{
    if (!Entity::parent(e).isValid()) return rotation(e);
    return HE::eulerDegrees(glm::mat3_cast(
        HE::worldRotationOf(*detail::ctx().world, static_cast<entt::entity>(e.id()))));
}
void setWorldRotation(::Engine::Entity e, Vec3 r)
{
    if (Entity::parent(e).isValid())
        r = HE::localRotationForWorld(*detail::ctx().world, static_cast<entt::entity>(e.id()),
                                      glm::quat(glm::radians(r)));
    setRotation(e, r);   // moves the body along
}
void lookAt(::Engine::Entity e, Vec3 target)
{
    if (!e.isValid()) return;
    // Solved in the parent's space: the forward axis then ends on the target even
    // under a stretched parent, which a world rotation cannot promise. (Entity 0,
    // "no parent", is the root: the identity.)
    const glm::mat3 toLocal = glm::inverse(glm::mat3(HE::worldMatrixOf(
        *detail::ctx().world, static_cast<entt::entity>(Entity::parent(e).id()))));
    const Vec3  dir = toLocal * (target - worldPosition(e));
    const float len = glm::length(dir);
    if (!(len > 1e-6f) || !std::isfinite(len)) return;   // on the spot, or a parent scaled to zero
    const Vec3 back = -dir / len;
    Vec3 right = glm::cross(glm::normalize(toLocal * Vec3(0.0f, 1.0f, 0.0f)), back);
    if (glm::length(right) < 1e-4f)
    {
        // Straight up or down says nothing about the heading: keep the present one.
        const glm::mat3 now = glm::mat3_cast(glm::quat(glm::radians(rotation(e))));
        right = now[0] - back * glm::dot(now[0], back);
        if (glm::length(right) < 1e-4f) right = now[2] - back * glm::dot(now[2], back);
    }
    right = glm::normalize(right);
    setRotation(e, HE::eulerDegrees(glm::mat3(right, glm::cross(back, right), back)));
}
// Entity 0 is the world root to HE::impl, but "no entity" here: -1 for it too.
float distance(::Engine::Entity a, ::Engine::Entity b)
{
    return a.isValid() && b.isValid() ? HE::impl::entity::distance(detail::ctx(), a.id(), b.id()) : -1.0f;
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
Vec3 EntityTransform::worldRotation() const         { return Transform::worldRotation(m_entity); }
void EntityTransform::setWorldRotation(Vec3 r) const   { Transform::setWorldRotation(m_entity, r); }
void EntityTransform::lookAt(Vec3 t) const             { Transform::lookAt(m_entity, t); }
float EntityTransform::distance(const ::Engine::Entity& o) const { return Transform::distance(m_entity, o); }
Vec3 EntityTransform::forward() const { return Transform::forward(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::right() const   { return Transform::right(::Engine::Entity(m_entity)); }
Vec3 EntityTransform::up() const      { return Transform::up(::Engine::Entity(m_entity)); }
} // namespace World

namespace World::Water {
namespace wa = HE::impl::water;
namespace {
using Body = ::Engine::WaterBody;
// HE::impl speaks bodies as int, 0 = none (and out of range is no body either).
Body bodyOf(int id) { return Body(id > 0 && id <= 65535 ? static_cast<uint32_t>(id) : 0u); }
int idOf(Body b) { return static_cast<int>(b.id()); }
} // namespace
Body createLake(const ::Engine::Entity& terrain, const ::Engine::Entity& spline, float level, bool dig,
                float depth, float bank)
{
    return bodyOf(wa::createLake(detail::ctx(), terrain.id(), spline.id(), level, dig, depth, bank));
}
Body createLakeAtGround(const ::Engine::Entity& terrain, const ::Engine::Entity& spline, float above,
                        bool dig, float depth, float bank)
{
    return bodyOf(wa::createLakeAtGround(detail::ctx(), terrain.id(), spline.id(), above, dig, depth, bank));
}
int reshapeLake(const ::Engine::Entity& spline) { return wa::reshapeLake(detail::ctx(), spline.id()); }
int digLake(const ::Engine::Entity& spline, float depth, float bank)
{
    return wa::digLake(detail::ctx(), spline.id(), depth, bank);
}
bool setLakeLevel(const ::Engine::Entity& spline, float level)
{
    return wa::setLakeLevel(detail::ctx(), spline.id(), level);
}
bool removeLake(const ::Engine::Entity& spline) { return wa::removeLake(detail::ctx(), spline.id()); }
::Engine::Entity convertToLake(const ::Engine::Entity& terrain, Body body)
{
    return ::Engine::Entity(wa::convertToLake(detail::ctx(), terrain.id(), idOf(body)));
}
int paint(const ::Engine::Entity& terrain, Vec2 p, float radius, float falloff)
{
    return wa::paint(detail::ctx(), terrain.id(), p.x, p.y, radius, falloff);
}
int erase(const ::Engine::Entity& terrain, Vec2 p, float radius, float falloff)
{
    return wa::erase(detail::ctx(), terrain.id(), p.x, p.y, radius, falloff);
}
Body bodyAt(const ::Engine::Entity& terrain, Vec2 p) { return bodyOf(wa::bodyAt(detail::ctx(), terrain.id(), p.x, p.y)); }
WaterLevel levelAt(const ::Engine::Entity& terrain, Vec2 p)
{
    WaterLevel l;
    l.isWet = wa::levelAt(detail::ctx(), terrain.id(), p.x, p.y, l.level);
    if (!l.isWet) l.level = 0.0f;
    return l;
}
Body lakeBody(const ::Engine::Entity& spline) { return bodyOf(wa::lakeBody(detail::ctx(), spline.id())); }
::Engine::Entity lakeSpline(const ::Engine::Entity& terrain, Body body)
{
    return ::Engine::Entity(wa::lakeSpline(detail::ctx(), terrain.id(), idOf(body)));
}
int wetCellCount(const ::Engine::Entity& terrain, Body body)
{
    return wa::wetCells(detail::ctx(), terrain.id(), idOf(body));
}
WaterSurface surfaceAt(Vec2 p)
{
    WaterSurface s;
    s.isWet = wa::surfaceAt(detail::ctx(), p.x, p.y, s.height);
    if (!s.isWet) s.height = 0.0f;
    return s;
}
float depthAt(Vec2 p) { return wa::depthAt(detail::ctx(), p.x, p.y); }
Vec3 flowAt(Vec2 p) { return wa::flowAt(detail::ctx(), p.x, p.y); }
float submergedShare(const ::Engine::Entity& entity) { return wa::submerged(detail::ctx(), entity.id()); }
float buoyancy(const ::Engine::Entity& entity) { return wa::buoyancy(detail::ctx(), entity.id()); }
void disturb(Vec2 p, float radius, float strength) { wa::disturb(detail::ctx(), p.x, p.y, radius, strength); }
bool setFlow(const ::Engine::Entity& terrain, Body body, Vec2 flow)
{
    return wa::setFlow(detail::ctx(), terrain.id(), idOf(body), flow.x, flow.y);
}
namespace WaterBody {
bool isValid(::Engine::WaterBody body) { return body.id() > 0 && body.id() <= 65535; }
} // namespace WaterBody
} // namespace World::Water

namespace World {
EntityWater::EntityWater(const ::Engine::Entity& e) : m_entity(e.id()) {}
::Engine::WaterBody EntityWater::createLake(const ::Engine::Entity& spline, float level, bool dig,
                                            float depth, float bank) const
{ return Water::createLake(m_entity, spline, level, dig, depth, bank); }
::Engine::WaterBody EntityWater::createLakeAtGround(const ::Engine::Entity& spline, float above, bool dig,
                                                    float depth, float bank) const
{ return Water::createLakeAtGround(m_entity, spline, above, dig, depth, bank); }
int EntityWater::reshapeLake() const                        { return Water::reshapeLake(m_entity); }
int EntityWater::digLake(float depth, float bank) const     { return Water::digLake(m_entity, depth, bank); }
bool EntityWater::setLakeLevel(float level) const           { return Water::setLakeLevel(m_entity, level); }
bool EntityWater::removeLake() const                        { return Water::removeLake(m_entity); }
::Engine::Entity EntityWater::convertToLake(::Engine::WaterBody b) const { return Water::convertToLake(m_entity, b); }
int EntityWater::paint(Vec2 p, float r, float f) const      { return Water::paint(m_entity, p, r, f); }
int EntityWater::erase(Vec2 p, float r, float f) const      { return Water::erase(m_entity, p, r, f); }
::Engine::WaterBody EntityWater::bodyAt(Vec2 p) const       { return Water::bodyAt(m_entity, p); }
Water::WaterLevel EntityWater::levelAt(Vec2 p) const        { return Water::levelAt(m_entity, p); }
::Engine::WaterBody EntityWater::lakeBody() const           { return Water::lakeBody(m_entity); }
::Engine::Entity EntityWater::lakeSpline(::Engine::WaterBody b) const { return Water::lakeSpline(m_entity, b); }
int EntityWater::wetCellCount(::Engine::WaterBody b) const  { return Water::wetCellCount(m_entity, b); }
float EntityWater::submergedShare() const                   { return Water::submergedShare(m_entity); }
float EntityWater::buoyancy() const                         { return Water::buoyancy(m_entity); }
bool EntityWater::setFlow(::Engine::WaterBody b, Vec2 flow) const { return Water::setFlow(m_entity, b, flow); }

EntityLake::EntityLake(const ::Engine::Entity& e) : m_entity(e.id()) {}
bool EntityLake::setLevel(float level) const            { return Water::setLakeLevel(m_entity, level); }
int EntityLake::reshape() const                         { return Water::reshapeLake(m_entity); }
int EntityLake::dig(float depth, float bank) const      { return Water::digLake(m_entity, depth, bank); }
bool EntityLake::remove() const                         { return Water::removeLake(m_entity); }
::Engine::WaterBody EntityLake::body() const            { return Water::lakeBody(m_entity); }
} // namespace World

int WaterBody::wetCellCount(const Entity& terrain) const { return World::Water::wetCellCount(terrain, *this); }
Entity WaterBody::spline(const Entity& terrain) const    { return World::Water::lakeSpline(terrain, *this); }

// Environment and Weather: generated from the field lists (EnvironmentFields.h),
// forwarding to the HE::impl::env pair of each field.
namespace World::Environment {
namespace ev = HE::impl::env;
namespace {
// An int the component holds as one of the enum's entries; anything else is
// clamped into its range.
template <typename E> E clampEnum(int v)
{
    const int n = static_cast<int>(enumDesc(E{}).entries.size());
    return static_cast<E>(std::clamp(v, 0, n - 1));
}
} // namespace
#define HE_ENV_IMPL_FLOAT_Weather(m, Name)
#define HE_ENV_IMPL_FLOAT_Environment(m, Name)                                            \
    float m() { return ev::get##Name(detail::ctx()); }                                    \
    void set##Name(float value) { ev::set##Name(detail::ctx(), value); }
#define HE_ENV_IMPL_FLOAT(m, Name, disp, Module) HE_ENV_IMPL_FLOAT_##Module(m, Name)
#define HE_ENV_IMPL_BOOL(m, Name, disp, Pub)                                              \
    bool is##Pub() { return ev::get##Name(detail::ctx()); }                               \
    void set##Pub(bool value) { ev::set##Name(detail::ctx(), value); }
#define HE_ENV_IMPL_INT(m, Name, disp, Enum)                                              \
    Enum m() { return clampEnum<Enum>(ev::get##Name(detail::ctx())); }                    \
    void set##Name(Enum value)                                                            \
    { ev::set##Name(detail::ctx(), static_cast<int>(clampEnum<Enum>(static_cast<int>(value)))); }
#define HE_ENV_IMPL_COLOR(m, Name, disp)                                                  \
    Color m() { return Color(ev::get##Name(detail::ctx()), 1.0f); }                       \
    void set##Name(Color color) { ev::set##Name(detail::ctx(), Vec3(color)); }
HE_ENV_FIELDS_FLOAT(HE_ENV_IMPL_FLOAT)
HE_ENV_FIELDS_BOOL(HE_ENV_IMPL_BOOL)
HE_ENV_FIELDS_INT(HE_ENV_IMPL_INT)
HE_ENV_FIELDS_COLOR(HE_ENV_IMPL_COLOR)
#undef HE_ENV_IMPL_FLOAT
#undef HE_ENV_IMPL_FLOAT_Environment
#undef HE_ENV_IMPL_FLOAT_Weather
#undef HE_ENV_IMPL_BOOL
#undef HE_ENV_IMPL_INT
#undef HE_ENV_IMPL_COLOR
void fadeSeason(float season, float seconds) { ev::fadeSeason(detail::ctx(), season, seconds); }
} // namespace World::Environment

namespace World::Weather {
namespace ev = HE::impl::env;
#define HE_WX_IMPL_FLOAT_Environment(m, Name)
#define HE_WX_IMPL_FLOAT_Weather(m, Name)                                                 \
    float m() { return ev::get##Name(detail::ctx()); }                                    \
    void set##Name(float value) { ev::set##Name(detail::ctx(), value); }
#define HE_WX_IMPL_FLOAT(m, Name, disp, Module) HE_WX_IMPL_FLOAT_##Module(m, Name)
HE_ENV_FIELDS_FLOAT(HE_WX_IMPL_FLOAT)
#undef HE_WX_IMPL_FLOAT
#undef HE_WX_IMPL_FLOAT_Weather
#undef HE_WX_IMPL_FLOAT_Environment
} // namespace World::Weather

namespace World::Trails {
namespace tr = HE::impl::trail;
void stampFootprint(Vec2 p, float length, float width, float yawDegrees, float depth, TrailSurface surface)
{
    tr::footprint(detail::ctx(), p.x, p.y, length, width, yawDegrees, depth, static_cast<int>(surface));
}
void stampCapsule(Vec2 from, Vec2 to, float radius, float depth, TrailSurface surface)
{
    tr::press(detail::ctx(), from.x, from.y, to.x, to.y, radius, depth, static_cast<int>(surface));
}
void plowCapsule(Vec2 from, Vec2 to, float radius, float depth, float bermWidth, float bermHeight,
                 TrailSurface surface)
{
    tr::drag(detail::ctx(), from.x, from.y, to.x, to.y, radius, depth, bermWidth, bermHeight,
             static_cast<int>(surface));
}
float depthAt(Vec2 p) { return tr::depthAt(detail::ctx(), p.x, p.y); }
float heightOffsetAt(Vec2 p) { return tr::heightAt(detail::ctx(), p.x, p.y); }
void clear() { tr::clear(detail::ctx()); }
bool saveToSaveGame() { return tr::save(detail::ctx()); }
bool loadFromSaveGame(float elapsedSeconds) { return tr::load(detail::ctx(), elapsedSeconds); }
} // namespace World::Trails

} // namespace Engine
