#pragma once
// Engine::Entity: a thing in the world, as game code holds it (Thema 360,
// docs/engine-api-inventory/World.md). A handle: copying it copies the id, and a
// destroyed entity's handle stays invalid (entt versions its ids).
#include <Engine/EngineTypes.h>
#include <Engine/Content/Asset.h>
#include <cstdint>

namespace Engine {

namespace World { class EntityTransform; class EntityWater; class EntityLake; }
namespace Rendering { class EntityMaterial; }
namespace Physics { class EntityBody; class EntityJoint; }
namespace Animation { class EntityAnimator; class EntitySequence; }
namespace Gameplay { class EntityMovement; class EntityLocomotion; class EntityNavigation; }
namespace UI { class EntityHud; }
namespace Net { class EntityNet; }
class ParticleEmitter;
class Object;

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

    // World::Entity's functions on the handle (World.md "Handles").
    std::string name() const;
    void destroy() const;
    void setVisible(bool visible) const;
    bool isVisible() const;
    // Its place in the hierarchy (World::Entity below).
    Entity parent() const;
    bool setParent(Entity parent, bool keepWorld = true) const;
    std::vector<Entity> children() const;
    // The object on it (its class's instance; Engine/Scripting/Object.h).
    ::Engine::Object object() const;
    // Storage::SaveGame's entity state on the handle (Storage.md "Handles").
    bool saveState() const;
    bool hasSavedState() const;
    bool applySavedState() const;
    // Its tags (TagComponent): exact, case-sensitive names, sorted.
    bool hasTag(const std::string& tag) const;
    void addTag(const std::string& tag) const;
    void removeTag(const std::string& tag) const;
    std::vector<std::string> tags() const;
    // World::Water on the entity itself (also in water()): its share under water
    // and its lift / weight.
    float submergedShare() const;
    float buoyancy() const;

    // Its transform, read and written in place: entity.transform().forward().
    World::EntityTransform transform() const;
    // World::Water on a terrain or lake spline: terrain.water().paint(p, 4, 0).
    World::EntityWater water() const;
    // World::Water's lake calls on a lake spline: spline.lake().setLevel(31).
    World::EntityLake lake() const;
    // Its material's parameters: entity.material().setParam("Tint", c).
    Rendering::EntityMaterial material() const;
    // Its particle emitter: entity.particleEmitter().burst(20).
    ParticleEmitter particleEmitter() const;
    // Physics on it: entity.body().addImpulse(i), entity.joint().setMotor(2, 50).
    Physics::EntityBody body() const;
    Physics::EntityJoint joint() const;
    // Its animation: entity.animator().setParam("Speed", 3), entity.sequence().play().
    Animation::EntityAnimator animator() const;
    Animation::EntitySequence sequence() const;
    // Its character: entity.movement().isGrounded(), entity.locomotion().jump(),
    // entity.navigation().moveTo(p).
    Gameplay::EntityMovement movement() const;
    Gameplay::EntityLocomotion locomotion() const;
    Gameplay::EntityNavigation navigation() const;
    // Its entity UI element: entity.hud().setText("Score: 3").
    UI::EntityHud hud() const;
    // Replication and remote calls on it: entity.net().setVariable("hp", 90),
    // entity.net().callServer("Open").
    Net::EntityNet net() const;

private:
    uint32_t m_id = 0;
};

// Entities as one parameter (Physics::Query's `excluded`). Also made from the ids
// a HorizonCode Int list carries, so generated code passes its list as it is.
class EntityList : public std::vector<Entity>
{
public:
    using std::vector<Entity>::vector;
    EntityList() = default;
    EntityList(std::vector<Entity> v) : std::vector<Entity>(std::move(v)) {}
    EntityList(const std::vector<int>& ids) : std::vector<Entity>(ids.begin(), ids.end()) {}
};

} // namespace Engine

#include <Engine/World/Transform.h>
#include <Engine/World/Water.h>
#include <Engine/Rendering/Material.h>
#include <Engine/Rendering/Effects.h>
#include <Engine/Physics/Body.h>
#include <Engine/Physics/Joint.h>
#include <Engine/Animation/Animator.h>
#include <Engine/Animation/Sequence.h>
#include <Engine/Gameplay/Movement.h>
#include <Engine/Gameplay/Locomotion.h>
#include <Engine/Gameplay/Navigation.h>
#include <Engine/UI/Hud.h>
#include <Engine/Net/Rpc.h>

namespace Engine {
inline World::EntityTransform Entity::transform() const { return World::EntityTransform(*this); }
inline World::EntityWater Entity::water() const { return World::EntityWater(*this); }
inline World::EntityLake Entity::lake() const { return World::EntityLake(*this); }
inline float Entity::submergedShare() const { return World::Water::submergedShare(*this); }
inline float Entity::buoyancy() const { return World::Water::buoyancy(*this); }
inline Rendering::EntityMaterial Entity::material() const { return Rendering::EntityMaterial(*this); }
inline ParticleEmitter Entity::particleEmitter() const { return Rendering::Effects::particleEmitter(*this); }
inline Physics::EntityBody Entity::body() const { return Physics::EntityBody(*this); }
inline Physics::EntityJoint Entity::joint() const { return Physics::EntityJoint(*this); }
inline Animation::EntityAnimator Entity::animator() const { return Animation::EntityAnimator(*this); }
inline Animation::EntitySequence Entity::sequence() const { return Animation::EntitySequence(*this); }
inline Gameplay::EntityMovement Entity::movement() const { return Gameplay::EntityMovement(*this); }
inline Gameplay::EntityLocomotion Entity::locomotion() const { return Gameplay::EntityLocomotion(*this); }
inline Gameplay::EntityNavigation Entity::navigation() const { return Gameplay::EntityNavigation(*this); }
inline UI::EntityHud Entity::hud() const { return UI::EntityHud(*this); }
inline Net::EntityNet Entity::net() const { return Net::EntityNet(*this); }

// Engine::World::Entity: creating, finding and checking entities (World.md). The
// submodule shares its name with the handle; inside Engine::World the handle is
// ::Engine::Entity.
//
// An object (a HorizonCode class instance, on an entity or the Game Instance) is
// the ::Engine::Object handle (Engine/Scripting/Object.h, Scripting.md answer
// 100). destroyObject keeps its own name: an Object overload of destroy() would
// be ambiguous with Entity, which converts to Object.
namespace World::Entity {

// Its name; "" for an invalid entity.
std::string name(::Engine::Entity entity);
// A bare entity (name + transform) under `parent` (none = the root); an invalid
// Entity when the world refuses. An empty name becomes "Entity".
::Engine::Entity spawn(::Engine::Entity parent, const std::string& name = "Entity");
// Removes the entity and its children; held handles turn invalid.
void destroy(::Engine::Entity entity);
// An instance of the class at `position` (world space), turned as the class was
// authored, or by `rotation` (Euler degrees). Invalid for an unknown class.
::Engine::Entity spawnClass(const Content::ClassAsset& cls, Vec3 position);
::Engine::Entity spawnClass(const Content::ClassAsset& cls, Vec3 position, Vec3 rotation);
// Destroys an object: its instance, its entity and the entity's bodies.
void destroyObject(const ::Engine::Object& object);
// The entity of the class making the call (none in a Game Instance or a widget).
::Engine::Entity self();
// The object on self() (the animated character's, in an animator graph).
::Engine::Object selfObject();
// The object on `entity` (none if it has no class) and the entity an object sits on.
::Engine::Object object(::Engine::Entity entity);
::Engine::Entity owner(const ::Engine::Object& object);

// The first entity with this name in the caller's world; an invalid Entity if none.
::Engine::Entity findByName(const std::string& name);
// Whether `entity` still exists in the caller's world (entity.isValid()).
bool isValid(::Engine::Entity entity);
// Every renderable component on or off (the Outliner's eye). isVisible is true
// for an entity with nothing to draw, and for a mixed one.
void setVisible(::Engine::Entity entity, bool visible);
bool isVisible(::Engine::Entity entity);
// The entity it hangs on; an invalid Entity at the top level.
::Engine::Entity parent(::Engine::Entity entity);
// Hangs `entity`, with everything under it, on `parent` (an empty Entity takes it
// to the top level). keepWorld: it stays where it is, turned and sized as it was
// (exact under a rigid or evenly scaled parent); otherwise its LOCAL transform
// stays, so it jumps to the same offset under the new parent and its bodies jump
// along. When a Transform setter moves the parent later, static and kinematic bodies
// come along; a dynamic one and a character keep their own place and pull the entity
// back to it. Nothing comes along with a parent the simulation or an animation moves.
// saveState keeps the local transform and not the parent: hang the entity up again
// before applySavedState.
// False, and nothing changed, for a parent that is the entity itself, is
// under it or no longer exists, for the sky's sun and moon, and with keepWorld for
// a parent scaled to zero.
bool setParent(::Engine::Entity entity, ::Engine::Entity parent, bool keepWorld = true);
// The entities directly under it, in the Outliner's order.
std::vector<::Engine::Entity> children(::Engine::Entity entity);
// Tags (World.md): exact, case-sensitive; adding a present tag or removing a
// missing one does nothing; tags() is sorted and empty for an invalid entity.
bool hasTag(::Engine::Entity entity, const std::string& tag);
void addTag(::Engine::Entity entity, const std::string& tag);
void removeTag(::Engine::Entity entity, const std::string& tag);
std::vector<std::string> tags(::Engine::Entity entity);

} // namespace World::Entity

inline std::string Entity::name() const      { return World::Entity::name(*this); }
inline void Entity::destroy() const          { World::Entity::destroy(*this); }
inline void Entity::setVisible(bool v) const { World::Entity::setVisible(*this, v); }
inline bool Entity::isVisible() const        { return World::Entity::isVisible(*this); }
inline Entity Entity::parent() const         { return World::Entity::parent(*this); }
inline bool Entity::setParent(Entity p, bool keepWorld) const { return World::Entity::setParent(*this, p, keepWorld); }
inline std::vector<Entity> Entity::children() const { return World::Entity::children(*this); }
inline bool Entity::hasTag(const std::string& t) const    { return World::Entity::hasTag(*this, t); }
inline void Entity::addTag(const std::string& t) const    { World::Entity::addTag(*this, t); }
inline void Entity::removeTag(const std::string& t) const { World::Entity::removeTag(*this, t); }
inline std::vector<std::string> Entity::tags() const      { return World::Entity::tags(*this); }
} // namespace Engine
