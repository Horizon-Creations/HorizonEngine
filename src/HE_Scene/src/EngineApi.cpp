#include "HorizonScene/EngineApi.h"
#include <Application/SplashScreen.h>   // splashBelowDialogs
#include <cstdint>
#include <Types/TypeRegistry.h>   // kQualityLevelEnum / kQualitySettingEnum on the settings rows
#include <Engine/Engine.h>         // the public API rows (Thema 360)
#include <Diagnostics/HardwareInfo.h>   // hardware.* rows
#include "HorizonScene/ScriptApi.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/TrailSystem.h"
#include "HorizonScene/Components/WeatherComponent.h"
#include "HorizonScene/CellRuntime.h"   // the streaming group
#include "HorizonScene/TransformHierarchy.h"   // world position, composed on demand
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/AudioEngine.h"
#include "HorizonScene/Components/CameraComponent.h"
#include "HorizonScene/Components/CameraRigComponent.h"
#include "HorizonScene/CameraRigController.h"   // blendTo/isBlending live on the controller
#include "HorizonScene/Components/TransformComponent.h"
#include "HorizonScene/CookedStatic.h"
#include "HorizonScene/Components/HierarchyComponent.h"   // the parent chain the world/local boundary walks
#include "HorizonScene/Components/EnvironmentComponent.h"
#include "HorizonScene/EnvironmentPush.h"                // HE::fadeSeason
#include "HorizonScene/Components/NameComponent.h"
#include "HorizonScene/Components/NetworkComponent.h"   // the net group's owner/netId reads
#include "HorizonScene/Components/MeshComponent.h"
#include "HorizonScene/Components/SkeletalMeshComponent.h"
#include "HorizonScene/Components/AnimatorStateMachineComponent.h"
#include "HorizonScene/Components/AnimationLayerComponent.h"
#include "HorizonScene/Components/SequencePlayerComponent.h"
#include "HorizonScene/SequenceSystem.h"
#include "HorizonScene/Components/MovementComponent.h"
#include "HorizonScene/Components/TagComponent.h"
#include "HorizonScene/Components/CharacterControllerComponent.h"
#include "HorizonScene/Components/NavAgentComponent.h"
#include "HorizonScene/NavigationSystem.h"   // the pathfinder behind the nav group
#include "HorizonScene/WaterBrush.h"         // the water group: the brush,
#include "HorizonScene/WaterLake.h"          //   the lakes and
#include "HorizonScene/WaterField.h"         //   the model they edit
#include "HorizonScene/LandscapeRuntime.h"   //   a tile world's water region
#include "HorizonScene/Components/LandscapeWorldComponent.h"
#include <glm/gtc/matrix_transform.hpp>
#include "HorizonScene/WaterQuery.h"         // …and the questions the physics asks of it
#include "HorizonScene/WaterRipples.h"       // the rings water.disturb adds to
#include "HorizonScene/Components/TerrainComponent.h"
#include "HorizonScene/Components/SplineComponent.h"
#include "HorizonScene/EntityHost.h"
#include "HorizonScene/EntityVisibility.h"   // the one list of what "visible" flips
#include <UIWidget/UIShortcut.h>   // a menu entry's chord is checked where it is taken in
#include <glm/gtc/quaternion.hpp>
#include "HorizonScene/Components/LightComponent.h"
#include "HorizonScene/Components/ParticleSystemComponent.h"
#include "HorizonScene/Components/MaterialComponent.h"
#include "HorizonScene/ParticleSystem.h"        // the particle group drives the same pool
#include "HorizonScene/Components/FoliageComponent.h"
#include "HorizonScene/Components/EntityIdComponent.h"
#include "HorizonScene/Components/SaveStateComponent.h"
#include "HorizonScene/Components/WorldWidgetComponent.h"
#include <Hpak/ProjectExporter.h>   // sceneUuidForPath (packed scene index)
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/TypeRegistry.h>   // save-template schemas + struct field values
#include "HorizonScene/AntiCheat/AntiCheatHost.h"   // the anticheat group's service
#include "HorizonScene/Net/NetGameSession.h"        // the net group's service
#include "HorizonScene/Net/ValueWire.h"             // …and what may cross at all
#include "HorizonScene/Components/ReplicatedVarsComponent.h"  // the offline storage
#include <DebugDraw/DebugDraw.h>
#include <Platform/Process.h>      // the process group runs on HE::Proc
#include <Net/HttpsClient.h>       // …and the http group on the platform TLS stack
#include <atomic>                  // the file dialogs answer on another thread
#include <condition_variable>      // the http worker sleeps between requests
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <Diagnostics/Logger.h>   // loud save-v2 failures
#include <SDL3/SDL.h>              // input::pushSdlSnapshot (live keyboard/mouse poll)
#include <Window/Window.h>         // hiddenWindowRequested — dialogs stay shut in test runs
#include <nlohmann/json.hpp>
// The `db` group only. Kept out of EngineApi.h on purpose: no sqlite3* ever
// leaves this file, so nothing above HorizonScene has to know SQLite exists.
#include <sqlite3.h>
#include <algorithm>
#include <cctype>
#include <climits>  // INT_MIN: the one shift count whose negation overflows
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <chrono>   // datetime::now
#include <ctime>    // datetime: strftime + localtime_r/localtime_s
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <unordered_set>

// File-local alias. It used to arrive transitively from the public
// HorizonRendering/ShaderManager.h, which declared it at global scope and so
// leaked `fs` into every consumer of that header.
namespace fs = std::filesystem;


// The engine surface (transform/physics/material/ui/widget/cursor/entity) is a
// thin promotion of the language-neutral ScriptApi — same behavior, now bundled
// behind an explicit Ctx and grouped by subsystem, so one call reads the same in
// every frontend. The math group is native (pure C++). A later phase inverts the
// dependency (ScriptApi becomes a shim over HE::impl) and adds the subsystems that
// need new Ctx providers: audio, input, camera, time, scene, fs/save.

namespace HE::impl {


namespace {
// Flip every renderable component the entity carries. One definition for all
// callers — the per-entity toggle (entity::setVisible), zone hiding
// (scene::setZoneVisible) and the Outliner's eye mean exactly the same thing
// by "visible" — and that definition lives in EntityVisibility.h now, so the
// editor and this API cannot drift on which components count. Caller
// validates the entity.
void setEntityVisible(entt::registry& reg, entt::entity e, bool visible)
{
    HE::setEntityVisible(reg, e, visible);
}

// ── The local↔world boundary ─────────────────────────────────────────────────
// This API and PhysicsWorld do not speak the same space, and until these
// existed nothing converted between them. TransformComponent holds a LOCAL pose
// (relative to the parent), while EVERY position and rotation in PhysicsWorld's
// public API is a WORLD one — see the space convention at the top of that class.
// So every value handed to physics is converted here first, and PhysicsWorld
// converts back on its way into the transform.
//
// HE::localPositionForWorld does the world→local half; these are the missing
// other direction. Composed by walking the parent chain, never from
// TransformComponent::worldMatrix, for the reason TransformHierarchy.h gives:
// that matrix is only as fresh as the last propagateTransforms and is the
// identity for an entity spawned this frame.
//
// A top-level entity gets identity out of all of them, so its poses pass through
// untouched — which is why nothing noticed the missing conversion until the
// first parented physics entity.

// The matrix an entity's LOCAL pose is expressed in. Guarded exactly like
// HE::localPositionForWorld, which is the inverse direction: the two have to
// agree on what counts as "has a parent", and the world root carries no
// transform of its own.
glm::mat4 parentWorldMatrix(HorizonWorld& world, entt::entity e)
{
    entt::registry& reg = world.registry();
    if (!reg.valid(e)) return glm::mat4(1.0f);

    const auto*        h      = reg.try_get<HierarchyComponent>(e);
    const entt::entity parent = h ? h->parent : entt::null;
    if (parent == entt::null || parent == world.rootEntity() || !reg.valid(parent))
        return glm::mat4(1.0f);   // nothing above it: local IS world
    return HE::worldMatrixOf(world, parent);
}

// The world position an entity stands at while `localPos` is its local one.
glm::vec3 worldPositionForLocal(HorizonWorld& world, entt::entity e, const glm::vec3& localPos)
{
    return glm::vec3(parentWorldMatrix(world, e) * glm::vec4(localPos, 1.0f));
}

// The rotation half of the same. Built as parentRotation * localRotation rather
// than by decomposing the entity's own world matrix, because PhysicsWorld's
// write-back computes local = inverse(parentRotation) * world — composing from
// the parent is that expression's exact inverse, so a pose written here and
// mirrored back arrives as the local rotation it started as.
//
// Normalising the columns and folding a mirror onto X mirrors PhysicsWorld's
// own file-local decomposition; a shared home for it would be
// TransformHierarchy, next to the position half. A parent chain with
// NON-UNIFORM scale shears its children, and a sheared basis has no rotation to
// extract — what comes out is the closest one, the same limitation the
// write-back documents.
glm::quat worldRotationForLocal(HorizonWorld& world, entt::entity e,
                                const glm::vec3& localEulerDegrees)
{
    const glm::mat4 parentWorld = parentWorldMatrix(world, e);

    glm::vec3 axis[3] = { glm::vec3(parentWorld[0]), glm::vec3(parentWorld[1]),
                          glm::vec3(parentWorld[2]) };
    const float len[3]  = { glm::length(axis[0]), glm::length(axis[1]), glm::length(axis[2]) };
    // A zero scale is a real input (the inspector lets one be typed), and
    // dividing by it would put a NaN into the body, where it surfaces as "the
    // object disappeared".
    for (int i = 0; i < 3; ++i)
        axis[i] /= std::max(len[i], 1.0e-6f);
    // Column lengths cannot see a MIRROR: an odd number of negative scale axes
    // leaves three positive lengths and a left-handed basis, which quat_cast
    // reads as a rotation that does not exist. The determinant is what sees it.
    if (glm::determinant(glm::mat3(parentWorld)) < 0.0f)
        axis[0] = -axis[0];

    const glm::quat parentRot =
        glm::normalize(glm::quat_cast(glm::mat3(axis[0], axis[1], axis[2])));
    return glm::normalize(parentRot * glm::quat(glm::radians(localEulerDegrees)));
}

// Teleport an entity's physics representation to wherever its CURRENT local
// pose puts it in the world. The caller writes the transform first; this is the
// second half, for the entities that own their position in Jolt.
//
// It puts the local values back afterwards on purpose. PhysicsWorld mirrors the
// world pose it is given into the transform by converting it back, which for a
// child means passing through a matrix and its inverse: the value that lands is
// the one that went in only up to float noise, and a script nudging a child
// every frame would accumulate that noise. Restoring costs two assignments and
// makes the round trip exact — which is also what keeps an entity's saved pose
// byte-identical across save → load → save.
//
// `withRotation` picks the physics call: setPosition explicitly does not touch
// rotation, so turning an entity has to go through setTransform with the
// position it already has.
//
// Ctx::world and Ctx::physics must both be there — every caller has already
// asked hasPhysics, which needs both, so this one is not tolerant like the API
// functions above it.
bool teleportToLocalPose(Ctx& c, Entity e, TransformComponent& tc,
                         bool withRotation, bool resetVelocity)
{
    const auto      ent      = static_cast<entt::entity>(e);
    const auto      id       = static_cast<uint32_t>(e);
    const glm::vec3 localPos = tc.position;
    const glm::vec3 localRot = tc.rotation;

    const bool ok =
        withRotation
            ? c.physics->setTransform(id, worldPositionForLocal(*c.world, ent, localPos),
                                      worldRotationForLocal(*c.world, ent, localRot),
                                      resetVelocity)
            : c.physics->setPosition(id, worldPositionForLocal(*c.world, ent, localPos),
                                     resetVelocity);

    tc.position = localPos;
    tc.rotation = localRot;
    tc.dirty    = true;
    return ok;
}
} // namespace

// The save's value codec (defined with the rest of the save further down):
// entity.saveState writes a class's Save Game variables through it, so a
// variable and a template field of the same type are spelt the same on disk.
namespace save {
namespace {
nlohmann::json valueToJson(const Value& v);
Value valueFromJson(const nlohmann::json& j, const HE::StructField& f);
} // namespace
} // namespace save

// ── Entities ─────────────────────────────────────────────────────────────────
namespace entity {
std::string getName(Ctx& c, Entity e)                          { return c.world ? ScriptApi::getName(*c.world, e) : std::string(); }
Entity      spawn(Ctx& c, Entity parent, const std::string& n) { return c.world ? ScriptApi::spawn(*c.world, parent, n) : 0u; }
void        destroy(Ctx& c, Entity e)                          { if (c.world) ScriptApi::destroy(*c.world, e); }

// ── Spawning a class (the furnished entity) ──────────────────────────────────
namespace {
// The shared body of the two spawnClass rows. Split from them because the two
// differ only in what they hand the host as a rotation, and because the cppCall
// invariant wants one distinct C++ callee per registry row — not one function
// with an argument that tells the rows apart.
Entity spawnClassImpl(const char* who, Ctx& c, const std::string& classPath,
                      const float* position, const float* rotationEuler)
{
    // Every failure below is LOUD. A script author who gets a 0 back reads it as
    // "spawning is broken"; the log is the only place that can say which of the
    // four quite different reasons it was.
    if (!c.createObject)
    {
        HE_LOG_ERROR(Script, "%s: no Create Object service bound by the host — '%s' not spawned",
            who, classPath.c_str());
        return 0u;
    }
    const uint32_t ref = c.createObject(classPath, position, rotationEuler);
    if (ref == 0u)
    {
        HE_LOG_ERROR(Script, "%s: class '%s' could not be created (unknown or unreadable class asset)",
            who, classPath.c_str());
        return 0u;
    }
    if (!c.runtime)
    {
        // The object exists; nothing here can say which entity it landed on,
        // because the entity is recorded on the runtime (EntityHost::bind →
        // setOwnedEntity). Left alive rather than destroyed — it may well be
        // ticking correctly, and throwing away a working spawn to tidy up a
        // half-built Ctx would be the worse of the two failures.
        HE_LOG_ERROR(Script, "%s: no HorizonCode runtime in the Ctx, so the "
            "entity of '%s' cannot be looked up — the object was created and is "
            "still running", who, classPath.c_str());
        return 0u;
    }
    const Entity e = c.runtime->ownedEntity(ref);
    if (e == 0u)
    {
        // Created, but bodiless: the class is not an Entity class. The caller
        // asked for an entity and there is none, and the reference that could
        // still reach the object is not what this function returns — so leaving
        // it alive would strand an instance nothing can name, tick after tick.
        // Undo it, the way EntityHost::spawn undoes its entity when the logic
        // fails to bind.
        HE_LOG_ERROR(Script, "%s: '%s' is not an Entity class, "
            "so it has no entity — use the Create Object node for plain objects", who, classPath.c_str());
        if (c.destroyObject) c.destroyObject(ref);
        return 0u;
    }
    return e;
}
} // namespace

Entity spawnClass(Ctx& c, const std::string& classPath, float x, float y, float z)
{
    // The position is always stated (a call has no unwired pin to leave empty),
    // the rotation is not: nullptr means "as the class authored it", which a
    // zeroed triple would silently overwrite.
    const float pos[3] = { x, y, z };
    return spawnClassImpl("World.Entity.spawnClass", c, classPath, pos, nullptr);
}

Entity spawnClassRotated(Ctx& c, const std::string& classPath,
                         float x, float y, float z, float rx, float ry, float rz)
{
    const float pos[3] = { x, y, z };
    const float rot[3] = { rx, ry, rz };   // Euler degrees
    return spawnClassImpl("World.Entity.spawnClassRotated", c, classPath, pos, rot);
}

void destroyObject(Ctx& c, uint32_t objectRef)
{
    if (!c.destroyObject)
    {
        HE_LOG_ERROR(Script, "%s", "entity.destroyObject: no Destroy Object service bound by the host — ignored");
        return;
    }
    if (objectRef == 0u)
    {
        // Not the host's business: both applications drop a 0 ref silently, so
        // without this the mistake (an unset variable, a spawn that failed and
        // was never checked) leaves no trace at all.
        HE_LOG_WARN(Script, "%s", "entity.destroyObject: empty object reference — nothing to destroy");
        return;
    }
    c.destroyObject(objectRef);
}

float       distance(Ctx& c, Entity a, Entity b)
{
    if (!c.world) return -1.0f;
    return glm::length(transform::getWorldPosition(c, a) - transform::getWorldPosition(c, b));
}
Entity findByName(Ctx& c, const std::string& name)
{
    if (!c.world || name.empty()) return 0u;
    auto view = c.world->registry().view<NameComponent>();
    for (auto [e, nc] : view.each())
        if (nc.name == name) return (Entity)e;
    return 0u;
}
bool exists(Ctx& c, Entity e)
{
    // 0 is "no entity", not an entity that exists. It is the world root — always
    // valid, because HorizonWorld's constructor creates it first — and it is also
    // what findByName hands back when it finds nothing. So without this guard the
    // one idiom the row exists for, `if Entity Exists(Find By Name("Boss"))`,
    // answered YES for a boss that is not in the level.
    if (e == 0u) return false;
    return c.world && c.world->registry().valid((entt::entity)e);
}
bool hasTag(Ctx& c, Entity e, const std::string& tag)
{
    if (!exists(c, e)) return false;
    const auto* tg = c.world->registry().try_get<TagComponent>((entt::entity)e);
    return tg && std::binary_search(tg->tags.begin(), tg->tags.end(), tag);
}
void addTag(Ctx& c, Entity e, const std::string& tag)
{
    if (!exists(c, e) || tag.empty()) return;
    auto& tags = c.world->registry().get_or_emplace<TagComponent>((entt::entity)e).tags;
    const auto at = std::lower_bound(tags.begin(), tags.end(), tag);
    if (at == tags.end() || *at != tag) tags.insert(at, tag);
}
void removeTag(Ctx& c, Entity e, const std::string& tag)
{
    if (!exists(c, e)) return;
    auto& reg = c.world->registry();
    auto* tg = reg.try_get<TagComponent>((entt::entity)e);
    if (!tg) return;
    const auto at = std::lower_bound(tg->tags.begin(), tg->tags.end(), tag);
    if (at != tg->tags.end() && *at == tag) tg->tags.erase(at);
    if (tg->tags.empty()) reg.remove<TagComponent>((entt::entity)e);
}
std::vector<std::string> tags(Ctx& c, Entity e)
{
    if (!exists(c, e)) return {};
    const auto* tg = c.world->registry().try_get<TagComponent>((entt::entity)e);
    return tg ? tg->tags : std::vector<std::string>{};
}
Entity self(Ctx& c)
{
    return c.runtime ? c.runtime->ownedEntity(c.self) : 0u;
}
Entity owned(Ctx& c, uint32_t objectRef)
{
    return c.runtime ? c.runtime->ownedEntity(objectRef) : 0u;
}
uint32_t instance(Ctx& c, Entity e)
{
    // Asked of EntityHost rather than the Runtime on purpose: several instances
    // may own one entity — a character's class and its animator's sync graph
    // both do — so a reverse lookup in the runtime could not say which one is
    // meant. EntityHost holds exactly the class bindings, which is the answer.
    return c.entities ? static_cast<uint32_t>(c.entities->instanceOf((entt::entity)e)) : 0u;
}
uint32_t selfObject(Ctx& c)
{
    // NOT the caller's own instance: an animator's sync graph asking this means
    // "the character I animate", and that character's class is a different
    // instance sitting on the same entity.
    return instance(c, self(c));
}
void setVisible(Ctx& c, Entity e, bool visible)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return;
    setEntityVisible(c.world->registry(), (entt::entity)e, visible);
}
bool getVisible(Ctx& c, Entity e)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return true;
    // An entity with nothing to draw answers "visible", as it always did.
    return HE::entityVisibility(c.world->registry(), (entt::entity)e) != HE::Visibility::Hidden;
}

// ── Savegame state ───────────────────────────────────────────────────────────
namespace {
// The stable identity the save keys on ("hi:lo", the pak-index spelling).
std::string entityUuidKey(Ctx& c, Entity e)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return {};
    if (auto* idc = c.world->registry().try_get<EntityIdComponent>((entt::entity)e))
    {
        std::string key = std::to_string(idc->id.hi);
        key += ':';
        key += std::to_string(idc->id.lo);
        return key;
    }
    return {};
}
// Shared precondition walk for saveState/applySavedState — every miss logs.
const SaveStateComponent* saveStateGuard(const char* op, Ctx& c, Entity e, std::string& uuid)
{
    if (!save::inPlayMode())
    {
        HE_LOG_WARN(Script, "entity.%s: only available in play mode "
            "(the editor's SceneSerializer owns edit-mode state)", op);
        return nullptr;
    }
    if (save::activeId().empty())
    {
        HE_LOG_WARN(Script, "entity.%s: no active save — call SaveGame.create/load first", op);
        return nullptr;
    }
    uuid = entityUuidKey(c, e);
    if (uuid.empty())
    {
        HE_LOG_WARN(Script, "entity.%s: invalid entity", op);
        return nullptr;
    }
    auto* ss = c.world->registry().try_get<SaveStateComponent>((entt::entity)e);
    if (!ss || !ss->enabled)
    {
        HE_LOG_WARN(Script, "entity.%s: entity has no enabled SaveStateComponent", op);
        return nullptr;
    }
    return ss;
}

// The entity's HorizonCode class instance, or 0. Asked of EntityHost for the
// reason `instance` below gives: several instances may own one entity, and the
// class binding is the one whose variables are the entity's state.
HorizonCode::InstanceId classInstanceOf(Ctx& c, Entity e)
{
    if (!c.runtime || !c.entities) return 0;
    return c.entities->instanceOf((entt::entity)e);
}

// The class's Save Game variables, name-keyed (Runtime::savedVariablesOf).
// Empty for an entity without a class, or a class that ticks none.
nlohmann::json scriptVarsToJson(Ctx& c, Entity e)
{
    nlohmann::json vars = nlohmann::json::object();
    const HorizonCode::InstanceId inst = classInstanceOf(c, e);
    if (!inst) return vars;
    for (const std::string& name : c.runtime->savedVariablesOf(inst))
        vars[name] = save::valueToJson(c.runtime->getVariable(inst, name));
    return vars;
}

// The decode shape of one saved variable is the LIVE variable's: the instance
// was seeded from its declaration, and that works the same for an interpreted
// and a generated class (a CompiledVarInfo has no typeName to ask). A
// container's Value carries no element typeName in either backend, so a
// container of structs takes it from a live element or, if the container is
// empty right now, from the "__type" every saved struct element carries.
HE::StructField savedVarShape(const Value& live, const nlohmann::json& saved)
{
    HE::StructField f;
    f.type = live.type;           f.isArray = live.isArray;
    f.container = live.container; f.typeName = live.typeName;
    f.keyType = live.keyType;     f.keyTypeName = live.keyTypeName;
    if (f.type == PinType::Struct && f.typeName.empty() && !f.isArray)
    {
        // Both backends tag a scalar struct (generated toValue bakes its path),
        // so this is belt and braces: the saved object names its own type.
        if (saved.is_object() && saved.value("__type", std::string()).size())
            f.typeName = saved["__type"].get<std::string>();
    }
    else if (f.type == PinType::Struct && f.typeName.empty())
    {
        if (!live.items.empty()) f.typeName = live.items.front().typeName;
        const nlohmann::json* elems = saved.is_array() ? &saved
            : (saved.is_object() && saved.contains("values") ? &saved["values"] : nullptr);
        if (f.typeName.empty() && elems && elems->is_array())
            for (const auto& el : *elems)
                if (el.is_object() && el.value("__type", std::string()).size())
                { f.typeName = el["__type"].get<std::string>(); break; }
    }
    return f;
}

// Name-keyed and partial, like the rest of applySavedState: a variable the save
// lacks keeps its value, a saved name the class no longer marks Save Game (or
// no longer has) is skipped — the class decides what is state, not the file.
void applyScriptVars(Ctx& c, Entity e, const nlohmann::json& vars)
{
    const HorizonCode::InstanceId inst = classInstanceOf(c, e);
    if (!inst)
    {
        HE_LOG_WARN(Script, "%s", "entity.applySavedState: the save holds script variables, "
                                  "but the entity runs no HorizonCode class — skipped");
        return;
    }
    const std::vector<std::string> saved = c.runtime->savedVariablesOf(inst);
    std::string skipped;
    for (auto it = vars.begin(); it != vars.end(); ++it)
    {
        if (std::find(saved.begin(), saved.end(), it.key()) == saved.end())
        {
            if (!skipped.empty()) skipped += ", ";
            skipped += it.key();
            continue;
        }
        const Value live = c.runtime->getVariable(inst, it.key());
        c.runtime->setVariable(inst, it.key(),
                               save::valueFromJson(it.value(), savedVarShape(live, it.value())));
    }
    // Info, not a warning: a shipped game that unticked a variable in an update
    // meets this on every old save until it is written again.
    if (!skipped.empty())
        HE_LOG_INFO(Script, "%s", ("entity.applySavedState: not a Save Game variable of the "
                                   "class (any more), left as it is: " + skipped).c_str());
}
} // namespace

namespace
{
// A top-level entity's position is relative to the world's floating origin
// (HE::shiftWorldOrigin). The save holds it absolute, in double, so it comes
// back to the same place whatever the origin is when it is loaded. Below the
// top level a position is relative to the parent and the origin does not apply.
glm::dvec3 saveOriginFor(Ctx& c, Entity e)
{
    const auto* h = c.world->registry().try_get<HierarchyComponent>((entt::entity)e);
    return h && h->parent == c.world->rootEntity() ? c.world->origin() : glm::dvec3(0.0);
}
} // namespace

namespace
{
// What entity.saveState writes and entity.applySavedState applies, without their
// gates (play mode, an active save): the cells' in-memory state (CellState.h)
// keeps an unloaded cell's entities in exactly this form.
nlohmann::json captureStateJson(Ctx& c, Entity e, const SaveStateComponent& ss)
{
    nlohmann::json j = nlohmann::json::object();
    if (ss.saveTransform)
    {
        const glm::dvec3 origin = saveOriginFor(c, e);
        if (auto* t = c.world->registry().try_get<TransformComponent>((entt::entity)e))
            j["transform"] = {
                { "pos", { double(t->position.x) + origin.x, double(t->position.y) + origin.y,
                           double(t->position.z) + origin.z } },
                { "rot", { t->rotation.x, t->rotation.y, t->rotation.z } },
                { "scl", { t->scale.x,    t->scale.y,    t->scale.z } } };
    }
    if (ss.saveVisibility)
        j["visible"] = getVisible(c, e);
    // Only when there is something: an entity whose class ticks nothing (or
    // that has no class) writes exactly the state it wrote before this existed.
    if (ss.saveScriptVars)
        if (nlohmann::json vars = scriptVarsToJson(c, e); !vars.empty())
            j["vars"] = std::move(vars);
    return j;
}

void applyStateJson(Ctx& c, Entity e, const SaveStateComponent& ss, const nlohmann::json& j, uint8_t parts)
{
    // Partial application: only what the save carries touches the instance.
    if (parts & kStateWorld)
    {
        if (auto t = j.find("transform"); t != j.end() && t->is_object() && ss.saveTransform)
        {
            if (auto* tc = c.world->registry().try_get<TransformComponent>((entt::entity)e))
            {
                // Written raw below: a cooked entity leaves the block (its transform is scanned again) first.
                HE::uncookEntity(c.world->registry(), (entt::entity)e);
                auto vec3 = [&](const char* key, glm::vec3& out) {
                    auto it = t->find(key);
                    if (it != t->end() && it->is_array() && it->size() >= 3)
                        out = { (*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>() };
                };
                if (auto it = t->find("pos"); it != t->end() && it->is_array() && it->size() >= 3)
                {
                    const glm::dvec3 origin = saveOriginFor(c, e);
                    tc->position = glm::vec3((*it)[0].get<double>() - origin.x,
                                             (*it)[1].get<double>() - origin.y,
                                             (*it)[2].get<double>() - origin.z);
                }
                vec3("rot", tc->rotation);
                vec3("scl", tc->scale);

                // Restoring a physics entity means moving the BODY, not the
                // transform: the step overwrites the transform from Jolt, so a save
                // restore on the one kind of entity a save exists for (the player,
                // the crate the player pushed) used to be undone the same frame.
                // Velocity is reset because the save carries none — arriving with
                // the motion the entity had before the load is an artefact of the
                // restore, not restored state.
                //
                // The pose above is LOCAL — it came out of TransformComponent when
                // the save was written — so it goes through teleportToLocalPose,
                // which converts it to the world pose physics deals in and puts the
                // saved spelling back afterwards (setTransform would otherwise
                // return the rotation as degrees(eulerAngles(q)), the same
                // orientation written differently, and save → load → save would stop
                // being byte-identical).
                if (c.physics && c.physics->hasPhysics(static_cast<uint32_t>(e)))
                    teleportToLocalPose(c, e, *tc, /*withRotation=*/true, /*resetVelocity=*/true);
                else if (c.physics)
                    c.physics->moveChildBodies(static_cast<uint32_t>(e));   // see transform::setPosition
            }
        }
        if (auto v = j.find("visible"); v != j.end() && v->is_boolean() && ss.saveVisibility)
            setVisible(c, e, v->get<bool>());
    }
    if (parts & kStateScript)
        if (auto v = j.find("vars"); v != j.end() && v->is_object() && ss.saveScriptVars)
            applyScriptVars(c, e, *v);
}
} // namespace

bool saveState(Ctx& c, Entity e)
{
    std::string uuid;
    const SaveStateComponent* ss = saveStateGuard("saveState", c, e, uuid);
    if (!ss) return false;
    return save::setEntityState(uuid, captureStateJson(c, e, *ss).dump());
}

std::string stateOf(Ctx& c, Entity e)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return {};
    const auto* ss = c.world->registry().try_get<SaveStateComponent>((entt::entity)e);
    if (!ss || !ss->enabled) return {};
    return captureStateJson(c, e, *ss).dump();
}

bool applyState(Ctx& c, Entity e, const std::string& text, uint8_t parts)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return false;
    const auto* ss = c.world->registry().try_get<SaveStateComponent>((entt::entity)e);
    if (!ss || !ss->enabled) return false;
    nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return false;
    applyStateJson(c, e, *ss, j, parts);
    return true;
}

bool hasSavedState(Ctx& c, Entity e)
{
    const std::string uuid = entityUuidKey(c, e);
    return !uuid.empty() && save::hasEntityState(uuid);
}

bool applySavedState(Ctx& c, Entity e)
{
    std::string uuid;
    const SaveStateComponent* ss = saveStateGuard("applySavedState", c, e, uuid);
    if (!ss) return false;
    const std::string text = save::entityState(uuid);
    if (text.empty())
    {
        HE_LOG_WARN(Script, "%s",
            "entity.applySavedState: the active save holds no state for this entity");
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return false;
    applyStateJson(c, e, *ss, j, kStateAll);
    return true;
}
} // namespace entity

// ── Transform ────────────────────────────────────────────────────────────────
namespace transform {
glm::vec3 getPosition(Ctx& c, Entity e)                    { return c.world ? ScriptApi::getPosition(*c.world, e) : glm::vec3(0.0f); }
glm::vec3 getRotation(Ctx& c, Entity e)                    { return c.world ? ScriptApi::getRotation(*c.world, e) : glm::vec3(0.0f); }
glm::vec3 getScale(Ctx& c, Entity e)                       { return c.world ? ScriptApi::getScale(*c.world, e) : glm::vec3(1.0f); }
void      setScale(Ctx& c, Entity e, const glm::vec3& s)   { if (c.world) ScriptApi::setScale(*c.world, e, s); }

void setPosition(Ctx& c, Entity e, const glm::vec3& p)
{
    if (!c.world) return;
    // `p` is LOCAL, like everything TransformComponent holds, so the transform
    // write is the plain one and it always happens.
    ScriptApi::setPosition(*c.world, e, p);

    // An entity with a body or a character owns its position in Jolt, and the
    // step writes that pose back over TransformComponent — so the write above
    // used to be undone within the same frame and "set the position" quietly
    // meant nothing for exactly the entities a game moves most. Teleporting the
    // body as well is what makes it stick; teleportToLocalPose is what turns the
    // local value into the world one physics takes. Guarded by hasPhysics rather
    // than by the return value: PhysicsWorld logs when it is asked to move
    // something bodiless, and that is the common case here, not an error.
    auto&      reg = c.world->registry();
    const auto ent = static_cast<entt::entity>(e);
    auto*      tc  = reg.valid(ent) ? reg.try_get<TransformComponent>(ent) : nullptr;
    if (tc && c.physics && c.physics->hasPhysics(static_cast<uint32_t>(e)))
        teleportToLocalPose(c, e, *tc, /*withRotation=*/false, /*resetVelocity=*/false);
    // Nothing of its own to move, but the colliders of its parts stay where they were
    // built unless they are told. The teleport above does this itself.
    else if (tc && c.physics)
        c.physics->moveChildBodies(static_cast<uint32_t>(e));
}

void setRotation(Ctx& c, Entity e, const glm::vec3& r)
{
    if (!c.world) return;
    // `r` is LOCAL Euler degrees, so the transform write is the plain one, like
    // setPosition's.
    ScriptApi::setRotation(*c.world, e, r);

    // The same defect setPosition fixes, one axis further: the step writes
    // Jolt's orientation back over TransformComponent, so a script turning a
    // dynamic body was undone in the frame it happened. There is no
    // rotation-only teleport, so this goes through setTransform with the pose
    // the entity now has — position included, read from TransformComponent
    // rather than via getPosition so a physics entity that somehow lost its
    // transform does not get teleported to the origin as a side effect of being
    // turned. teleportToLocalPose converts both halves to world space and puts
    // the caller's Euler spelling back, so getRotation answers with what was
    // just set instead of an equivalent triple.
    auto&      reg = c.world->registry();
    const auto ent = static_cast<entt::entity>(e);
    auto*      tc  = reg.valid(ent) ? reg.try_get<TransformComponent>(ent) : nullptr;
    if (tc && c.physics && c.physics->hasPhysics(static_cast<uint32_t>(e)))
        teleportToLocalPose(c, e, *tc, /*withRotation=*/true, /*resetVelocity=*/false);
    else if (tc && c.physics)
        c.physics->moveChildBodies(static_cast<uint32_t>(e));   // as in setPosition
}

glm::vec3 getWorldPosition(Ctx& c, Entity e)
{
    return c.world ? HE::worldPositionOf(*c.world, static_cast<entt::entity>(e))
                   : glm::vec3(0.0f);
}

void setWorldPosition(Ctx& c, Entity e, const glm::vec3& p)
{
    if (!c.world) return;
    const auto ent = static_cast<entt::entity>(e);
    // Each side gets `p` in the space it stores: the transform holds a local
    // position, physics takes a world one — and `p` ALREADY IS the world one.
    //
    // Deliberately not delegating to setPosition: that one converts local→world
    // for physics, so handing it a converted `p` would run the value through a
    // matrix and its inverse for nothing, and this is the one function whose
    // entire job is landing a parented entity exactly where the caller said.
    // (It also used to be worse than that: setPosition read its argument as
    // local only after this had already made it local, and the body ended up at
    // the local value while the transform ended up at the parent's offset
    // removed twice.)
    ScriptApi::setPosition(*c.world, e, HE::localPositionForWorld(*c.world, ent, p));
    if (c.physics && c.physics->hasPhysics(static_cast<uint32_t>(e)))
        c.physics->setPosition(static_cast<uint32_t>(e), p);
    // As in setPosition. The root (an empty Entity) has no transform: nothing moved.
    else if (auto& reg = c.world->registry(); c.physics && reg.valid(ent) && reg.all_of<TransformComponent>(ent))
        c.physics->moveChildBodies(static_cast<uint32_t>(e));
}
} // namespace transform

// ── Physics ──────────────────────────────────────────────────────────────────
namespace physics {
// The single place that knows how a PhysicsWorld hit becomes an api hit.
static RaycastHit toApiHit(const PhysicsWorld::RaycastHit& r)
{
    return { r.hit, r.entityId, r.point, r.normal, r.distance, static_cast<int>(r.layer),
             r.contact, r.depth, r.surface };
}
RaycastHit raycast(Ctx& c, const glm::vec3& o, const glm::vec3& d, float maxDist)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->raycast(o, d, maxDist));
}
RaycastHit sphereCast(Ctx& c, const glm::vec3& o, const glm::vec3& d, float radius, float maxDist)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->sphereCast(o, d, radius, maxDist));
}
std::vector<Entity> overlapSphere(Ctx& c, const glm::vec3& center, float radius)
{
    return c.physics ? c.physics->overlapSphere(center, radius) : std::vector<Entity>{};
}

// The same three with a channel mask. The int comes from a script, so it is cast
// rather than trusted to be sixteen bits: a negative value is every bit set,
// which reads as "every channel" — the same thing the unmasked call does, and
// the harmless answer for a number nobody meant.
RaycastHit raycastLayers(Ctx& c, const glm::vec3& o, const glm::vec3& d, float maxDist, int layerMask,
                   const std::vector<Entity>& excluded)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->raycast(o, d, maxDist, PhysicsWorld::kNoEntity,
                                       static_cast<uint32_t>(layerMask), excluded));
}
RaycastHit sphereCastLayers(Ctx& c, const glm::vec3& o, const glm::vec3& d,
                            float radius, float maxDist, int layerMask,
                   const std::vector<Entity>& excluded)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->sphereCast(o, d, radius, maxDist, PhysicsWorld::kNoEntity,
                                          static_cast<uint32_t>(layerMask), excluded));
}
std::vector<Entity> overlapSphereLayers(Ctx& c, const glm::vec3& center, float radius, int layerMask,
                   const std::vector<Entity>& excluded)
{
    return c.physics ? c.physics->overlapSphere(center, radius, PhysicsWorld::kNoEntity,
                                                static_cast<uint32_t>(layerMask), excluded)
                     : std::vector<Entity>{};
}

// The oriented shapes and the multi-hit ray. Each takes its mask as a real
// parameter rather than a defaulted one: the row that calls it names five or
// seven inputs, and the invariant test in test_engine_api holds every cppCall to
// the arity its row declares.
RaycastHit boxCast(Ctx& c, const glm::vec3& origin, const glm::vec3& halfExtents,
                   const glm::vec3& rotation, const glm::vec3& d, float maxDist, int layerMask,
                   const std::vector<Entity>& excluded)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->boxCast(origin, halfExtents, rotation, d, maxDist,
                                       PhysicsWorld::kNoEntity, static_cast<uint32_t>(layerMask), excluded));
}
RaycastHit capsuleCast(Ctx& c, const glm::vec3& origin, float radius, float height,
                       const glm::vec3& rotation, const glm::vec3& d, float maxDist, int layerMask,
                   const std::vector<Entity>& excluded)
{
    if (!c.physics) return {};
    return toApiHit(c.physics->capsuleCast(origin, radius, height, rotation, d, maxDist,
                                           PhysicsWorld::kNoEntity,
                                           static_cast<uint32_t>(layerMask), excluded));
}
std::vector<Entity> overlapBox(Ctx& c, const glm::vec3& center, const glm::vec3& halfExtents,
                               const glm::vec3& rotation, int layerMask,
                   const std::vector<Entity>& excluded)
{
    return c.physics ? c.physics->overlapBox(center, halfExtents, rotation,
                                             PhysicsWorld::kNoEntity,
                                             static_cast<uint32_t>(layerMask), excluded)
                     : std::vector<Entity>{};
}
std::vector<Entity> overlapCapsule(Ctx& c, const glm::vec3& center, float radius, float height,
                                   const glm::vec3& rotation, int layerMask,
                   const std::vector<Entity>& excluded)
{
    return c.physics ? c.physics->overlapCapsule(center, radius, height, rotation,
                                                 PhysicsWorld::kNoEntity,
                                                 static_cast<uint32_t>(layerMask), excluded)
                     : std::vector<Entity>{};
}
std::vector<RaycastHit> raycastAll(Ctx& c, const glm::vec3& o, const glm::vec3& d,
                                   float maxDist, int layerMask,
                   const std::vector<Entity>& excluded)
{
    std::vector<RaycastHit> out;
    if (!c.physics) return out;
    const auto hits = c.physics->raycastAll(o, d, maxDist, PhysicsWorld::kNoEntity,
                                            static_cast<uint32_t>(layerMask), excluded);
    out.reserve(hits.size());
    for (const auto& h : hits) out.push_back(toApiHit(h));
    return out;
}
bool addForce(Ctx& c, Entity e, const glm::vec3& f)   { return c.physics && c.physics->addForce(e, f); }
bool addImpulse(Ctx& c, Entity e, const glm::vec3& i) { return c.physics && c.physics->addImpulse(e, i); }
bool addTorque(Ctx& c, Entity e, const glm::vec3& t)  { return c.physics && c.physics->addTorque(e, t); }
// `p` is WORLD and is passed straight through — the exception to the local rule
// that setPosition below obeys, argued in the header. Nothing to convert here is
// the whole point: the caller's point is already the point.
bool addForceAtPosition(Ctx& c, Entity e, const glm::vec3& f, const glm::vec3& p)
{ return c.physics && c.physics->addForceAtPosition(e, f, p); }
bool addImpulseAtPosition(Ctx& c, Entity e, const glm::vec3& i, const glm::vec3& p)
{ return c.physics && c.physics->addImpulseAtPosition(e, i, p); }
void setVelocity(Ctx& c, Entity e, const glm::vec3& v) { ScriptApi::setVelocity(c.physics, e, v); }
glm::vec3 getVelocity(Ctx& c, Entity e)                { return c.physics ? c.physics->getVelocity(e) : glm::vec3(0.0f); }
bool setAngularVelocity(Ctx& c, Entity e, const glm::vec3& w)
{ return c.physics && c.physics->setAngularVelocity(e, w); }
glm::vec3 getAngularVelocity(Ctx& c, Entity e)
{ return c.physics ? c.physics->getAngularVelocity(e) : glm::vec3(0.0f); }
bool isGrounded(Ctx& c, Entity e)                      { return ScriptApi::isGrounded(c.physics, e); }
void setGravity(Ctx& c, const glm::vec3& g)            { if (c.physics) c.physics->setGravity(g); }
glm::vec3 getGravity(Ctx& c)                           { return c.physics ? c.physics->gravity() : glm::vec3(0.0f); }

// Two functions rather than one with a defaulted flag: a registry row names one
// C++ callee, and test_engine_api holds that mapping distinct per row.
//
// `p` is a LOCAL position — see the header for why these two say local while
// PhysicsWorld underneath says world. Converted here, which is the only place
// that knows both spaces. Without a world there is no hierarchy to convert
// through, so the value passes as it is (and for a top-level entity that is the
// same answer either way).
bool setPosition(Ctx& c, Entity e, const glm::vec3& p)
{
    if (!c.physics) return false;
    const auto ent = static_cast<entt::entity>(e);
    return c.physics->setPosition(static_cast<uint32_t>(e),
                                  c.world ? worldPositionForLocal(*c.world, ent, p) : p);
}
bool setPositionAndReset(Ctx& c, Entity e, const glm::vec3& p)
{
    if (!c.physics) return false;
    const auto ent = static_cast<entt::entity>(e);
    return c.physics->setPosition(static_cast<uint32_t>(e),
                                  c.world ? worldPositionForLocal(*c.world, ent, p) : p,
                                  /*resetVelocity=*/true);
}
bool hasPhysics(Ctx& c, Entity e)
{
    return c.physics && c.physics->hasPhysics(static_cast<uint32_t>(e));
}

// A joint needs the WORLD as well as the PhysicsWorld: the component it writes
// lives in the registry, and the entity it names is resolved through the UUIDs
// that registry keeps. Without a world there is nowhere to put the joint, so
// this is one of the few rows that needs both halves of the Ctx.
bool addJoint(Ctx& c, Entity a, Entity b, int type, const glm::vec3& anchorA,
              const glm::vec3& anchorB, const glm::vec3& axis,
              float minLimit, float maxLimit)
{
    if (!c.physics || !c.world) return false;
    PhysicsWorld::JointDesc desc;
    // Out of range becomes Fixed, the type that reads no other field — the same
    // answer the scene loader gives a joint type it does not know, rather than
    // casting an arbitrary integer into an enum.
    desc.type     = (type >= 0 && type <= static_cast<int>(HE::JointType::Distance))
                        ? static_cast<HE::JointType>(type) : HE::JointType::Fixed;
    desc.anchorA  = anchorA;
    desc.anchorB  = anchorB;
    desc.axis     = axis;
    desc.minLimit = minLimit;
    desc.maxLimit = maxLimit;
    return c.physics->addJoint(*c.world, static_cast<uint32_t>(a),
                               static_cast<uint32_t>(b), desc);
}
bool removeJoint(Ctx& c, Entity a)
{
    return c.physics && c.world && c.physics->removeJoint(*c.world, static_cast<uint32_t>(a));
}
bool hasJoint(Ctx& c, Entity a)
{
    return c.physics && c.physics->hasJoint(static_cast<uint32_t>(a));
}
// The three below write the JointComponent, so they need the world for the same
// reason addJoint does.
bool setJointMotor(Ctx& c, Entity a, float targetSpeed, float maxForce)
{
    return c.physics && c.world &&
           c.physics->setJointMotor(*c.world, static_cast<uint32_t>(a), targetSpeed, maxForce);
}
bool setJointBreakForce(Ctx& c, Entity a, float breakForce)
{
    return c.physics && c.world &&
           c.physics->setJointBreakForce(*c.world, static_cast<uint32_t>(a), breakForce);
}
bool setJointCollideConnected(Ctx& c, Entity a, bool collide)
{
    return c.physics && c.world &&
           c.physics->setJointCollideConnected(*c.world, static_cast<uint32_t>(a), collide);
}
} // namespace physics

// ── Materials ────────────────────────────────────────────────────────────────
namespace material {
namespace {
// The entity's MaterialComponent asset, or a zero UUID (no world, content,
// entity or material).
HE::UUID materialAssetOf(Ctx& c, Entity e)
{
    if (!c.world || !c.content) return {};
    auto& reg = c.world->registry();
    const auto id = static_cast<entt::entity>(e);
    const auto* mc = reg.valid(id) ? reg.try_get<MaterialComponent>(id) : nullptr;
    return mc ? mc->materialAssetId : HE::UUID{};
}
} // namespace
// All four components travel; the shader reads only those its Param node uses,
// so a scalar as (x, 0, 0, 0) is safe.
glm::vec4 getParam(Ctx& c, Entity e, const std::string& n)
{
    const HE::UUID mat = materialAssetOf(c, e);
    float out[4] = { 0, 0, 0, 0 };
    if (mat == HE::UUID{}) return glm::vec4(0.0f);
    c.content->getMaterialParam(mat, n, out);
    return glm::vec4(out[0], out[1], out[2], out[3]);
}
bool setParam(Ctx& c, Entity e, const std::string& n, const glm::vec4& v)
{
    const HE::UUID mat = materialAssetOf(c, e);
    const float f[4] = { v.x, v.y, v.z, v.w };
    return mat != HE::UUID{} && c.content->setMaterialParam(mat, n, f, 4);
}
} // namespace material

// ── Animator ─────────────────────────────────────────────────────────────────
namespace animator {
namespace {
AnimatorStateMachineComponent* smOf(Ctx& c, Entity e)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    return reg.valid(id) ? reg.try_get<AnimatorStateMachineComponent>(id) : nullptr;
}
}
void setParam(Ctx& c, Entity e, const std::string& name, float value)
{
    // operator[] on purpose: a name the asset never declared is still a usable
    // parameter, exactly as it is when the scene file carries one. A transition
    // that reads an unknown name evaluates false rather than erroring, so a typo
    // is inert instead of fatal.
    if (auto* sm = smOf(c, e)) sm->params[name] = value;
}
float getParam(Ctx& c, Entity e, const std::string& name)
{
    if (auto* sm = smOf(c, e))
        if (auto it = sm->params.find(name); it != sm->params.end()) return it->second;
    return 0.0f;
}
std::string getState(Ctx& c, Entity e)
{
    auto* sm = smOf(c, e);
    return sm ? sm->currentStateName : std::string();
}
std::vector<std::string> notifiesOf(Ctx& c, const std::string& clipPath)
{
    std::vector<std::string> out;
    if (!c.content || clipPath.empty()) return out;
    // loadAsset by path, the way the audio group reaches a sound: it resolves
    // from the mounted paks or the disk registry and is a no-op for something
    // already resident.
    const AnimationClipAsset* clip = c.content->getAnimationClip(c.content->loadAsset(clipPath));
    if (!clip) return out;
    out.reserve(clip->notifies.size());
    // In authoring order, duplicates included: a clip may legitimately carry the
    // same name twice (two footsteps), and de-duplicating here would answer a
    // question nobody asked while hiding one somebody might.
    for (const AnimationNotify& n : clip->notifies) out.push_back(n.name);
    return out;
}

namespace {
AnimationLayerComponent::Layer* layerOf(Ctx& c, Entity e, const std::string& name)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    if (!reg.valid(id)) return nullptr;
    auto* lc = reg.try_get<AnimationLayerComponent>(id);
    if (!lc) return nullptr;
    // First match. Two layers may legitimately share a name (the inspector does
    // not stop it), and picking the first is the only answer that stays the same
    // when somebody adds a third.
    for (auto& l : lc->layers)
        if (l.name == name) return &l;
    return nullptr;
}
}

void setLayerWeight(Ctx& c, Entity e, const std::string& layerName, float weight)
{
    if (auto* l = layerOf(c, e, layerName))
        l->weight = std::clamp(weight, 0.0f, 1.0f);
}
float getLayerWeight(Ctx& c, Entity e, const std::string& layerName)
{
    auto* l = layerOf(c, e, layerName);
    return l ? l->weight : 0.0f;
}
void playLayer(Ctx& c, Entity e, const std::string& layerName)
{
    if (auto* l = layerOf(c, e, layerName))
    {
        l->playbackTime = 0.0f;
        l->playing      = true;
        // Un-primed, so a notify sitting exactly on frame 0 — which is how "the
        // reload starts here" is written — fires on the restarted playhead's
        // first frame instead of being missed by an open-at-the-origin span.
        l->notifiesPrimed = false;
    }
}
std::vector<std::string> layerNames(Ctx& c, Entity e)
{
    std::vector<std::string> out;
    if (!c.world) return out;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    if (!reg.valid(id)) return out;
    if (auto* lc = reg.try_get<AnimationLayerComponent>(id))
        for (const auto& l : lc->layers) out.push_back(l.name);
    return out;
}
} // namespace animator

// ── Sequence ─────────────────────────────────────────────────────────────────
// Thin over SequenceSystem's transport. Every row checks the world and the
// player itself: the parity harness calls them with an empty Ctx, and entt
// asserts on a stale handle before try_get could answer null.
namespace sequence {
namespace {
SequencePlayerComponent* playerOf(Ctx& c, Entity e)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    return reg.valid(id) ? reg.try_get<SequencePlayerComponent>(id) : nullptr;
}
}
bool play(Ctx& c, Entity e)
{
    if (!c.content || !playerOf(c, e)) return false;
    return SequenceSystem::play(*c.world, *c.content, (entt::entity)e);
}
void pause(Ctx& c, Entity e)
{
    if (playerOf(c, e)) SequenceSystem::pause(*c.world, (entt::entity)e);
}
void stop(Ctx& c, Entity e)
{
    if (playerOf(c, e)) SequenceSystem::stop(*c.world, (entt::entity)e);
}
void setTime(Ctx& c, Entity e, float seconds)
{
    if (c.content && playerOf(c, e)) SequenceSystem::setTime(*c.world, *c.content, (entt::entity)e, seconds);
}
float getTime(Ctx& c, Entity e)
{
    const auto* sp = playerOf(c, e);
    return sp ? sp->time : 0.0f;
}
float duration(Ctx& c, Entity e)
{
    const auto* sp = playerOf(c, e);
    if (!sp || !c.content) return 0.0f;
    const SequenceAsset* seq = c.content->getSequence(sp->sequenceId);
    return seq ? seq->duration : 0.0f;
}
bool isPlaying(Ctx& c, Entity e)
{
    const auto* sp = playerOf(c, e);
    return sp && sp->playing && !sp->paused;
}
void bindSlot(Ctx& c, Entity e, const std::string& binding, Entity target)
{
    if (!playerOf(c, e)) return;
    entt::entity to = entt::null;
    if (target != 0)
    {
        to = (entt::entity)target;
        if (!c.world->registry().valid(to))
        {
            // Not read as 0: clearing would put the asset's own actor back,
            // which is not what a script binding a despawned character meant.
            HE_LOG_WARN(Script, "Animation.Sequence.bindSlot: entity %u does not exist — binding \"%s\" left as it was",
                        static_cast<unsigned>(target), binding.c_str());
            return;
        }
    }
    SequenceSystem::bindSlotByName(*c.world, (entt::entity)e, binding, to);
}
} // namespace sequence

// ── Particles ────────────────────────────────────────────────────────────────
// The group that turns an emitter from scenery into an effect. Before this there
// was no way to fire one at all: `playing` was a checkbox with an off-switch and
// no on-switch, and the only shape an emitter had was "runs forever".
namespace {
ParticleSystemComponent* psOf(Ctx& c, Entity e, const char* who)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    ParticleSystemComponent* ps = reg.valid(id) ? reg.try_get<ParticleSystemComponent>(id) : nullptr;
    if (!ps)
    {
        // One throttle site for the whole group: it is one diagnostic — "that
        // entity has no emitter on it" — and it is the answer to the only way
        // these four rows can quietly do nothing.
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "%s: entity %u has no Particle System component",
                        who, static_cast<uint32_t>(e));
        return nullptr;
    }
    // Anything acting on an emitter may be the FIRST thing to touch it — a Burst
    // from a Begin Play runs before the particle system's own tick — and an
    // unresolved config is the authored effect replaced by the default one.
    if (c.content) ParticleSystem::resolveConfig(*ps, *c.content);
    return ps;
}
} // namespace

namespace particle {
void play(Ctx& c, Entity e)
{
    ParticleSystemComponent* ps = psOf(c, e, "Rendering.Effects.ParticleEmitter.play");
    if (!ps) return;
    // A restart, not a resume: the counter and the accumulator are this run's,
    // and leaving them would make the second firing of a one-shot emit nothing
    // (it has already made its maxParticles) and the first frame after it look
    // like a resumed pause. The live particles stay — a re-triggered effect
    // overlapping its own tail is what a machine gun looks like.
    ps->emitted         = 0;
    ps->emitAccumulator = 0.0f;
    ps->stopping        = false;
    ps->playing         = true;
}
void stop(Ctx& c, Entity e)
{
    // Soft: emit no more, but let what is already in the air live out its
    // lifetime. Clearing `playing` here instead would freeze a smoke cloud
    // mid-frame, and setting `visible` would only hide it while it kept
    // simulating and allocating.
    if (ParticleSystemComponent* ps = psOf(c, e, "Rendering.Effects.ParticleEmitter.stop")) ps->stopping = true;
}
bool isPlaying(Ctx& c, Entity e)
{
    if (!c.world) return false;
    const auto id = (entt::entity)e;
    auto& reg = c.world->registry();
    const ParticleSystemComponent* ps =
        reg.valid(id) ? reg.try_get<ParticleSystemComponent>(id) : nullptr;
    // Deliberately silent, unlike its four siblings: this is the row a graph asks
    // BEFORE deciding whether to act, so "there is no emitter" is an answer here,
    // not a mistake.
    return ps && ps->playing;
}
int burst(Ctx& c, Entity e, int count)
{
    ParticleSystemComponent* ps = psOf(c, e, "Rendering.Effects.ParticleEmitter.burst");
    if (!ps || count <= 0) return 0;
    const size_t before = ps->particles.size();
    // The emitter's own place in the world, composed rather than read out of the
    // cached matrix — a burst fired on the frame the effect was spawned would
    // otherwise land at the world origin. Same reason as ParticleSystem::update.
    const glm::vec3 at = c.world ? glm::vec3(HE::worldMatrixOf(*c.world, (entt::entity)e)[3])
                                 : glm::vec3(0.0f);
    ParticleSystem::burst({ ps->particles, ps->emitAccumulator, ps->emitted, ps->rng, ps->stopping },
                          ParticleSystem::emissionConfig(*c.world, (entt::entity)e, *ps), at, count);
    // A burst on a stopped emitter is a firing, so it un-stops it — otherwise the
    // particles would appear and the pool would be declared finished around them.
    ps->playing  = true;
    ps->stopping = false;
    return static_cast<int>(ps->particles.size() - before);
}
} // namespace particle

// ── Movement / Locomotion ────────────────────────────────────────────────────
namespace {
const CharacterControllerComponent* ccOf(Ctx& c, Entity e)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    return reg.valid(id) ? reg.try_get<CharacterControllerComponent>(id) : nullptr;
}
MovementComponent* mvOf(Ctx& c, Entity e)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    return reg.valid(id) ? reg.try_get<MovementComponent>(id) : nullptr;
}
} // namespace

namespace movement {
glm::vec3 velocity(Ctx& c, Entity e)
{
    const auto* cc = ccOf(c, e);
    return cc ? cc->velocity : glm::vec3(0.0f);
}
float speed(Ctx& c, Entity e)
{
    const glm::vec3 v = velocity(c, e);
    return glm::length(glm::vec2(v.x, v.z));   // horizontal only — falling is not running
}
float verticalSpeed(Ctx& c, Entity e) { return velocity(c, e).y; }
bool  isGrounded(Ctx& c, Entity e)
{
    const auto* cc = ccOf(c, e);
    return cc && cc->isGrounded;
}
namespace {
// Travel direction in the character's own frame. Both amounts come from the
// same projection, so they are computed together and read apart.
glm::vec2 localTravel(Ctx& c, Entity e)
{
    if (!c.world) return glm::vec2(0.0f);
    auto& reg = c.world->registry();
    const auto id = (entt::entity)e;
    if (!reg.valid(id)) return glm::vec2(0.0f);
    if (!reg.all_of<TransformComponent>(id)) return glm::vec2(0.0f);
    const glm::vec3 v = velocity(c, e);
    const glm::vec2 planar(v.x, v.z);
    if (glm::length(planar) < 1e-4f) return glm::vec2(0.0f);
    // The WORLD facing (HE::worldMatrixOf, composed on the spot): the local
    // rotation alone is wrong under a rotated parent. Flattened and normalised,
    // so scale and pitch do not shrink the amounts.
    const glm::mat3 w(HE::worldMatrixOf(*c.world, id));
    const auto flat = [](const glm::vec3& d) {
        const glm::vec2 p(d.x, d.z);
        const float len = glm::length(p);
        return len > 1e-6f ? p / len : glm::vec2(0.0f);
    };
    return { glm::dot(planar, flat(w * glm::vec3(0.0f, 0.0f, -1.0f))),
             glm::dot(planar, flat(w * glm::vec3(1.0f, 0.0f,  0.0f))) };
}
}
float forwardAmount(Ctx& c, Entity e) { return localTravel(c, e).x; }
float rightAmount(Ctx& c, Entity e)   { return localTravel(c, e).y; }
} // namespace movement

namespace locomotion {
void move(Ctx& c, Entity e, const glm::vec3& direction)
{
    // Accumulated, not assigned: two calls in one frame are two pushes, which is
    // what a caller adding "forward" and "strafe" separately means.
    if (auto* mv = mvOf(c, e)) mv->moveInput += direction;
}
void look(Ctx& c, Entity e, float yawDegrees, float pitchDegrees)
{
    if (auto* mv = mvOf(c, e)) { mv->lookYaw += yawDegrees; mv->lookPitch += pitchDegrees; }
}
void setMaxSpeed(Ctx& c, Entity e, float v)          { if (auto* mv = mvOf(c, e)) mv->maxSpeed = v; }
float maxSpeed(Ctx& c, Entity e)                     { const auto* mv = mvOf(c, e); return mv ? mv->maxSpeed : 0.0f; }
void setOrientToMovement(Ctx& c, Entity e, bool on)  { if (auto* mv = mvOf(c, e)) mv->orientToMovement = on; }
void setMoveSpace(Ctx& c, Entity e, int space)
{
    if (space != static_cast<int>(MovementComponent::Space::World) &&
        space != static_cast<int>(MovementComponent::Space::Camera)) return;
    if (auto* mv = mvOf(c, e)) mv->moveSpace = static_cast<MovementComponent::Space>(space);
}
int moveSpace(Ctx& c, Entity e)
{
    const auto* mv = mvOf(c, e);
    return mv ? static_cast<int>(mv->moveSpace) : static_cast<int>(MovementComponent::Space::World);
}
// Both jumps are PhysicsWorld::jumpCharacter — the grounded/coyote test, the
// velocity write and the write-back into the component that stops MovementSystem
// eating the jump all live there, at the one place that owns the character. What
// is added here is the null-Ctx half: without a PhysicsWorld nobody is
// simulating, and a jump that reported nothing would read as a broken jump.
bool jump(Ctx& c, Entity e)
{
    if (!c.physics)
    {
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "Gameplay.Locomotion.jump: no physics world — entity %u cannot jump",
                        static_cast<uint32_t>(e));
        return false;
    }
    return c.physics->jumpCharacter(static_cast<uint32_t>(e));
}
bool jumpWith(Ctx& c, Entity e, float v)
{
    if (!c.physics)
    {
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "Gameplay.Locomotion.jump: no physics world — entity %u cannot jump",
                        static_cast<uint32_t>(e));
        return false;
    }
    return c.physics->jumpCharacter(static_cast<uint32_t>(e), v);
}
} // namespace locomotion

// ── Navigation ───────────────────────────────────────────────────────────────
namespace nav {
namespace {
// The agent, or a log line saying why there is none. One throttle site for all
// six rows on purpose: it is one diagnostic ("that entity is not an agent"), and
// `who` names the row that asked, so a shared five-second budget still tells the
// author which call it was.
NavAgentComponent* agentOf(Ctx& c, Entity e, const char* who)
{
    NavAgentComponent* agent = nullptr;
    if (c.world)
    {
        auto&      reg = c.world->registry();
        const auto id  = static_cast<entt::entity>(e);
        if (reg.valid(id)) agent = reg.try_get<NavAgentComponent>(id);
    }
    if (!agent)
        HE_LOG_THROTTLE(Nav, Warning, 5.0,
                        "%s: entity %u has no NavAgentComponent (add one, or check the id)",
                        who, static_cast<uint32_t>(e));
    return agent;
}
} // namespace

// x/y/z are a WORLD point — the nav block in EngineApi.h says why this group
// breaks the local-unless-World rule rather than carrying the suffix.
//
// Straight through to NavigationSystem, which searches the route on the spot
// rather than on the next tick — that is what makes the bool a real answer
// instead of an optimistic one, and it owns the waypoint bookkeeping (which
// index is next, which target the path was planned for) that a second writer
// here would drift away from.
bool moveTo(Ctx& c, Entity e, float x, float y, float z)
{
    // Asked first only for the log line: the row that failed should name itself,
    // and NavigationSystem can only say which ENTITY had no agent.
    if (!agentOf(c, e, "Gameplay.Navigation.moveTo")) return false;
    return NavigationSystem::moveTo(*c.world, static_cast<entt::entity>(e),
                                    glm::vec3(x, y, z));
}

void stop(Ctx& c, Entity e)
{
    auto* agent = agentOf(c, e, "Gameplay.Navigation.stop");
    if (!agent) return;
    agent->moving  = false;
    agent->hasPath = false;
    agent->path.clear();
    agent->pathIdx = 0;
    // `drivingCharacter` is left alone on purpose: NavigationSystem uses the tick
    // it goes false to write the character's velocity back to zero, and clearing
    // it here would skip that step and leave the agent gliding on the last value
    // Jolt was given.
}

bool isMoving(Ctx& c, Entity e)
{
    const auto* agent = agentOf(c, e, "Gameplay.Navigation.isMoving");
    return agent && agent->moving;
}

bool hasPath(Ctx& c, Entity e)
{
    const auto* agent = agentOf(c, e, "Gameplay.Navigation.hasPath");
    return agent && agent->hasPath;
}

float remainingDistance(Ctx& c, Entity e)
{
    // NavigationSystem measures it — along the path's corners, not through the
    // walls between them. Asked here only for the log line, as in moveTo.
    if (!agentOf(c, e, "Gameplay.Navigation.remainingDistance")) return -1.0f;
    return NavigationSystem::remainingDistance(*c.world, static_cast<entt::entity>(e));
}

void setSpeed(Ctx& c, Entity e, float v)
{
    auto* agent = agentOf(c, e, "Gameplay.Navigation.setSpeed");
    if (!agent) return;
    // A negative speed would walk the agent backwards along its own path, past
    // the waypoint it came from, with no waypoint left to arrive at.
    agent->speed = std::max(0.0f, v);
}
} // namespace nav

// ── Water ────────────────────────────────────────────────────────────────────
namespace water {
namespace {
// A landscape and the two matrices the world/terrain-local boundary needs. The
// world matrix is composed on the spot (HE::worldMatrixOf), never read off the
// stored one, which is a frame old.
struct Land
{
    TerrainComponent* tc = nullptr;
    entt::entity      entity = entt::null;
    glm::mat4         toWorld{ 1.0f };
    glm::mat4         toLocal{ 1.0f };
    glm::vec2 xz(float x, float z) const
    {
        const glm::vec4 p = toLocal * glm::vec4(x, toWorld[3].y, z, 1.0f);
        return { p.x, p.z };
    }
    // A WORLD height and a terrain-local one, for a landscape that is moved and
    // uniformly scaled but not tipped over.
    float localY(float worldY) const { return (toLocal * glm::vec4(toWorld[3].x, worldY, toWorld[3].z, 1.0f)).y; }
    float worldY(float localY) const { return (toWorld * glm::vec4(0.0f, localY, 0.0f, 1.0f)).y; }
};

bool landOf(Ctx& c, Entity e, const char* who, Land& out)
{
    if (!c.world) return false;
    auto& reg = c.world->registry();
    const auto id = static_cast<entt::entity>(e);
    TerrainComponent* tc = reg.valid(id) ? reg.try_get<TerrainComponent>(id) : nullptr;
    if (!tc && reg.valid(id) && reg.all_of<LandscapeWorldComponent>(id))
    {
        // A tile world's water is part of its pack. Changing it while the game runs would need the edits kept beside the
        // pack and in the save; the editor changes it (the Landscape mode, the MCP terrain tools).
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "%s: entity %u is a tile landscape; its water is read-only for scripts "
                        "(it is edited in the editor's Landscape mode)", who, static_cast<uint32_t>(e));
        return false;
    }
    if (!tc)
    {
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "%s: entity %u is not a landscape (it has no TerrainComponent)",
                        who, static_cast<uint32_t>(e));
        return false;
    }
    out.tc = tc;
    out.entity = id;
    out.toWorld = HE::worldMatrixOf(*c.world, id);
    out.toLocal = glm::inverse(out.toWorld);
    return true;
}

// The field a read asks: the landscape's own, or on a tile world the water loaded around the camera
// (LandscapeRuntime::waterRegion, a terrain around its own centre with heights in absolute metres; a place outside it
// reads as dry). Null when there is none; `out.tc` stays null for a tile world, which nothing may write.
const TerrainComponent* waterOf(Ctx& c, Entity e, const char* who, Land& out, std::shared_ptr<const HE::LandscapeWaterRegion>& keep)
{
    if (!c.world) return nullptr;
    auto& reg = c.world->registry();
    const auto id = static_cast<entt::entity>(e);
    if (!reg.valid(id) || !reg.all_of<LandscapeWorldComponent>(id)) return landOf(c, e, who, out) ? out.tc : nullptr;
    const HE::LandscapeRuntime* rt = c.world->landscapeRuntime();
    keep = rt && rt->active() ? rt->waterRegion() : nullptr;
    if (!keep || !keep->terrain) return nullptr;
    out.entity = id;
    out.toWorld = glm::translate(glm::mat4(1.0f), glm::vec3(keep->centre - c.world->origin()));
    out.toLocal = glm::inverse(out.toWorld);
    return keep->terrain.get();
}

// A lake's spline on a tile world: the actions below would write the pack's water (see landOf).
bool tileLake(Ctx& c, entt::entity spline, const char* who)
{
    const HE::water::lake::Link l = HE::water::lake::linkOf(*c.world, spline);
    if (l.terrain == entt::null || !c.world->registry().all_of<LandscapeWorldComponent>(l.terrain)) return false;
    Land unused;
    landOf(c, static_cast<Entity>(l.terrain), who, unused);   // says why
    return true;
}

bool splineOf(Ctx& c, Entity e, const char* who, entt::entity& out)
{
    if (!c.world) return false;
    const auto id = static_cast<entt::entity>(e);
    if (!c.world->registry().valid(id) || !c.world->registry().all_of<SplineComponent>(id))
    {
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "%s: entity %u has no SplineComponent", who, static_cast<uint32_t>(e));
        return false;
    }
    out = id;
    return true;
}

int makeLake(Ctx& c, Entity terrain, Entity spline, bool fromGround, float levelOrAbove,
             bool dig, float depth, float bank, const char* who)
{
    Land land;
    entt::entity sp;
    if (!landOf(c, terrain, who, land) || !splineOf(c, spline, who, sp)) return 0;
    HE::water::lake::Params p;
    p.levelFromGround = fromGround;
    p.levelOffset     = fromGround ? levelOrAbove : 0.0f;
    p.level           = fromGround ? 0.0f : land.localY(levelOrAbove);
    p.dig             = dig;
    p.depth           = depth;
    p.bank            = bank;
    const HE::water::lake::Created made = HE::water::lake::create(*c.world, land.entity, sp, p);
    if (!made.ok)
    {
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "%s: %s", who, made.error.c_str());
        return 0;
    }
    return static_cast<int>(made.body);
}
} // namespace

int createLake(Ctx& c, Entity terrain, Entity spline, float level, bool dig, float depth, float bank)
{
    return makeLake(c, terrain, spline, false, level, dig, depth, bank, "World.Water.createLake");
}

int createLakeAtGround(Ctx& c, Entity terrain, Entity spline, float above, bool dig, float depth, float bank)
{
    return makeLake(c, terrain, spline, true, above, dig, depth, bank, "World.Water.createLakeAtGround");
}

int reshapeLake(Ctx& c, Entity spline)
{
    entt::entity sp;
    if (!splineOf(c, spline, "World.Water.reshapeLake", sp) || tileLake(c, sp, "World.Water.reshapeLake")) return -1;
    const HE::water::Result r = HE::water::lake::reshape(*c.world, sp);
    return r.ok ? static_cast<int>(r.changed) : -1;
}

int digLake(Ctx& c, Entity spline, float depth, float bank)
{
    entt::entity sp;
    if (!splineOf(c, spline, "World.Water.digLake", sp) || tileLake(c, sp, "World.Water.digLake")) return -1;
    const TerrainSculpt::Result r = HE::water::lake::dig(*c.world, sp, depth, bank);
    return r.ok ? static_cast<int>(r.changed) : -1;
}

bool setLakeLevel(Ctx& c, Entity spline, float level)
{
    entt::entity sp;
    if (!splineOf(c, spline, "World.Water.setLakeLevel", sp)) return false;
    const HE::water::lake::Link l = HE::water::lake::linkOf(*c.world, sp);
    if (l.body == HE::water::kNoBody) return false;
    Land land;
    if (!landOf(c, static_cast<Entity>(l.terrain), "World.Water.setLakeLevel", land)) return false;
    return HE::water::setLevel(*land.tc, l.body, land.localY(level));
}

bool removeLake(Ctx& c, Entity spline)
{
    entt::entity sp;
    return splineOf(c, spline, "World.Water.removeLake", sp) && !tileLake(c, sp, "World.Water.removeLake") &&
           HE::water::lake::remove(*c.world, sp);
}

Entity convertToLake(Ctx& c, Entity terrain, int body)
{
    Land land;
    if (!landOf(c, terrain, "World.Water.convertToLake", land)) return 0;
    if (body <= 0 || body > 65535) return 0;
    const HE::water::lake::Converted cv =
        HE::water::lake::convertBody(*c.world, land.entity, static_cast<uint16_t>(body));
    if (cv.spline == entt::null)
    {
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "World.Water.convertToLake: %s", cv.error.c_str());
        return 0;
    }
    return static_cast<Entity>(cv.spline);
}

namespace {
int dab(Ctx& c, Entity terrain, float x, float z, float radius, float falloff, bool erase, const char* who)
{
    Land land;
    if (!landOf(c, terrain, who, land)) return 0;
    HE::water::brush::Params p;
    p.radius  = std::max(0.0f, radius);
    p.falloff = std::max(0.0f, falloff);
    p.amount  = 1.0f;
    p.erase   = erase;
    const glm::vec2 at = land.xz(x, z);
    HE::water::brush::Stroke s;
    HE::water::brush::begin(s, *land.tc, at.x, at.y, p);
    const HE::water::brush::Dab d = HE::water::brush::dab(s, *land.tc, at.x, at.y, p);
    HE::water::brush::end(s, *land.tc);
    return static_cast<int>(d.cells);
}
} // namespace

int paint(Ctx& c, Entity terrain, float x, float z, float radius, float falloff)
{
    return dab(c, terrain, x, z, radius, falloff, false, "World.Water.paint");
}

int erase(Ctx& c, Entity terrain, float x, float z, float radius, float falloff)
{
    return dab(c, terrain, x, z, radius, falloff, true, "World.Water.erase");
}

int bodyAt(Ctx& c, Entity terrain, float x, float z)
{
    Land land;
    std::shared_ptr<const HE::LandscapeWaterRegion> keep;
    const TerrainComponent* tc = waterOf(c, terrain, "World.Water.bodyAt", land, keep);
    if (!tc) return 0;
    const glm::vec2 at = land.xz(x, z);
    return static_cast<int>(HE::water::bodyAt(*tc, at.x, at.y));
}

bool levelAt(Ctx& c, Entity terrain, float x, float z, float& worldLevel)
{
    Land land;
    std::shared_ptr<const HE::LandscapeWaterRegion> keep;
    const TerrainComponent* tc = waterOf(c, terrain, "World.Water.levelAt", land, keep);
    if (!tc) return false;
    const glm::vec2 at = land.xz(x, z);
    float local = 0.0f;
    if (!HE::water::levelAt(*tc, at.x, at.y, local)) return false;
    worldLevel = land.worldY(local);
    return true;
}

int lakeBody(Ctx& c, Entity spline)
{
    entt::entity sp;
    if (!splineOf(c, spline, "World.Water.lakeBody", sp)) return 0;
    return static_cast<int>(HE::water::lake::linkOf(*c.world, sp).body);
}

Entity lakeSpline(Ctx& c, Entity terrain, int body)
{
    Land land;
    std::shared_ptr<const HE::LandscapeWaterRegion> keep;
    const TerrainComponent* tc = waterOf(c, terrain, "World.Water.lakeSpline", land, keep);
    if (!tc || body <= 0 || body > 65535) return 0;
    const HE::water::Body* b = tc->water.findBody(static_cast<uint16_t>(body));
    if (!b || !b->fromSpline()) return 0;
    const entt::entity e = c.world->findByEntityId(b->sourceSpline);
    return e == entt::null ? 0 : static_cast<Entity>(e);
}

int wetCells(Ctx& c, Entity terrain, int body)
{
    Land land;
    std::shared_ptr<const HE::LandscapeWaterRegion> keep;
    const TerrainComponent* tc = waterOf(c, terrain, "World.Water.wetCellCount", land, keep);
    if (!tc) return 0;
    return static_cast<int>(tc->water.wetCells(body <= 0 ? HE::water::kNoBody : static_cast<uint16_t>(body)));
}

// ── What the water does to the things in it (Thema 179 step 5) ──────────────
namespace {
// The one question the rows below ask: the water at a world point, as the physics sees it.
// A fresh index each call: it is a view over the landscapes with water (nothing is
// rescanned for a point query), and it cannot be left holding the component pointers of a
// landscape that a script has just deleted. The clock is the physics' own, 0 without one.
bool surfaceNow(Ctx& c, float x, float z, HE::water::Surface& out)
{
    out = HE::water::Surface{};
    if (!c.world) return false;
    const HE::water::WaterIndex index = HE::water::WaterIndex::build(*c.world);
    return index.surfaceAt(x, z, c.physics ? c.physics->simTime() : 0.0, out);
}
} // namespace

bool surfaceAt(Ctx& c, float x, float z, float& height)
{
    HE::water::Surface s;
    if (!surfaceNow(c, x, z, s)) return false;
    height = s.height;
    return true;
}

float depthAt(Ctx& c, float x, float z)
{
    HE::water::Surface s;
    return surfaceNow(c, x, z, s) ? s.depth : 0.0f;
}

glm::vec3 flowAt(Ctx& c, float x, float z)
{
    HE::water::Surface s;
    return surfaceNow(c, x, z, s) ? s.flow : glm::vec3(0.0f);
}

float submerged(Ctx& c, Entity e)
{
    return c.physics ? c.physics->submergedFraction(static_cast<uint32_t>(e)) : 0.0f;
}

float buoyancy(Ctx& c, Entity e)
{
    return c.physics ? c.physics->waterLift(static_cast<uint32_t>(e)) : 0.0f;
}

void disturb(Ctx& c, float x, float z, float radius, float strength)
{
    if (!c.physics)
    {
        HE_LOG_THROTTLE(Terrain, Warning, 5.0, "%s: there is no physics world to hold the ring "
                        "(rings are made while the game plays)", "World.Water.disturb");
        return;
    }
    if (!std::isfinite(x) || !std::isfinite(z)) return;
    HE::water::Ripple r;
    r.pos      = glm::vec2(x, z);
    r.radius   = radius;
    r.strength = strength;
    r.kind     = WaterRippleScript;
    // A ring on moving water goes with it, like the rings a body makes.
    HE::water::Surface s;
    if (surfaceNow(c, x, z, s)) r.drift = glm::vec2(s.flow.x, s.flow.z);
    c.physics->waterRipples().add(r);   // clamps, and drops what is not a number or has no strength
}

bool setFlow(Ctx& c, Entity terrain, int body, float x, float z)
{
    Land land;
    if (!landOf(c, terrain, "World.Water.setFlow", land)) return false;
    if (body <= 0 || body > 65535 || !std::isfinite(x) || !std::isfinite(z)) return false;
    const HE::water::Body* b = land.tc->water.findBody(static_cast<uint16_t>(body));
    if (!b) return false;
    // World axes in, the landscape's own axes out. A current is a velocity: the landscape's
    // turn about Y carries it, its scale does not (the same rotation the query uses to carry
    // the stored current back out to the world).
    glm::mat3 turn(1.0f);
    for (int k = 0; k < 3; ++k)
    {
        const glm::vec3 col(land.toWorld[k]);
        const float len = glm::length(col);
        if (len > 1.0e-12f) turn[k] = col / len;
    }
    const glm::vec3 local = glm::transpose(turn) * glm::vec3(x, 0.0f, z);
    HE::water::BodyPhysics p = b->physics;
    p.flow = glm::vec2(local.x, local.z);
    return HE::water::setPhysics(*land.tc, static_cast<uint16_t>(body), p);
}
} // namespace water

// ── Entity UI ────────────────────────────────────────────────────────────────
namespace ui {
std::string getText(Ctx& c, Entity e)                        { return c.world ? ScriptApi::getUIText(*c.world, e) : std::string(); }
void        setText(Ctx& c, Entity e, const std::string& t)  { if (c.world) ScriptApi::setUIText(*c.world, e, t); }
glm::vec4   getColor(Ctx& c, Entity e)                       { return c.world ? ScriptApi::getUIColor(*c.world, e) : glm::vec4(1.0f); }
void        setColor(Ctx& c, Entity e, const glm::vec4& col) { if (c.world) ScriptApi::setUIColor(*c.world, e, col); }
bool        getVisible(Ctx& c, Entity e)                     { return c.world ? ScriptApi::isUIVisible(*c.world, e) : false; }
void        setVisible(Ctx& c, Entity e, bool v)             { if (c.world) ScriptApi::setUIVisible(*c.world, e, v); }
glm::vec2   getPosition(Ctx& c, Entity e)                    { return c.world ? ScriptApi::getUIPosition(*c.world, e) : glm::vec2(0.0f); }
void        setPosition(Ctx& c, Entity e, const glm::vec2& p){ if (c.world) ScriptApi::setUIPosition(*c.world, e, p); }
glm::vec2   getSize(Ctx& c, Entity e)                        { return c.world ? ScriptApi::getUISize(*c.world, e) : glm::vec2(0.0f); }
void        setSize(Ctx& c, Entity e, const glm::vec2& s)    { if (c.world) ScriptApi::setUISize(*c.world, e, s); }
bool        setMaterialParam(Ctx& c, Entity e, const std::string& n, const glm::vec4& v) { return c.world ? ScriptApi::setUIMaterialParam(*c.world, c.content, e, n, v) : false; }
bool        pointerOverUI(Ctx& c)                            { return c.world ? ScriptApi::pointerOverUI(*c.world) : false; }
} // namespace ui

// ── Live widgets ─────────────────────────────────────────────────────────────
namespace widget {
int  create(Ctx& c, const std::string& p)          { return c.world ? ScriptApi::createWidget(*c.world, c.content, p) : 0; }
void destroy(Ctx& c, int id)                        { if (c.world) ScriptApi::destroyWidget(*c.world, id); }
void show(Ctx& c, int id)                           { if (c.world) ScriptApi::showWidget(*c.world, id); }
void hide(Ctx& c, int id)                           { if (c.world) ScriptApi::hideWidget(*c.world, id); }
void setZOrder(Ctx& c, int id, int z)               { if (c.world) ScriptApi::setWidgetZOrder(*c.world, id, z); }
bool isVisible(Ctx& c, int id)                      { return c.world ? ScriptApi::isWidgetVisible(*c.world, id) : false; }
bool callFunction(Ctx& c, int id, const std::string& fn) { return c.world ? ScriptApi::callWidgetFunction(*c.world, id, fn) : false; }
int  addChild(Ctx& c, int id, const std::string& parent, const std::string& asset)
{ return c.world ? ScriptApi::addWidgetChild(*c.world, c.content, id, parent, asset) : 0; }
bool removeChild(Ctx& c, int id, int childId)
{ return c.world ? ScriptApi::removeWidgetChild(*c.world, id, childId) : false; }
int  clearChildren(Ctx& c, int id, const std::string& parent)
{ return c.world ? ScriptApi::clearWidgetChildren(*c.world, id, parent) : 0; }
bool setListCount(Ctx& c, int id, const std::string& list, int count)
{ return c.world ? ScriptApi::setListCount(*c.world, id, list, count) : false; }
int  listCount(Ctx& c, int id, const std::string& list)
{ return c.world ? ScriptApi::listCount(*c.world, id, list) : 0; }
int  listRow(Ctx& c, int id, const std::string& list, int index)
{ return c.world ? ScriptApi::listRow(*c.world, id, list, index) : 0; }
bool openMenu(Ctx& c, int id, const std::string& menu)
{ return c.world ? ScriptApi::openMenu(*c.world, id, menu) : false; }
bool showToast(Ctx& c, int id, const std::string& toast, const std::string& text)
{ return c.world ? ScriptApi::showToast(*c.world, id, toast, text) : false; }
int ofEntity(Ctx& c, Entity e)
{
    if (!c.world || !c.world->registry().valid((entt::entity)e)) return 0;
    const auto* ww = c.world->registry().try_get<WorldWidgetComponent>((entt::entity)e);
    if (!ww || ww->widgetId == 0) return 0;
    // Only an instance the component really made: an id left over from a run
    // that ended must not name somebody else's widget.
    const std::vector<int> placed = c.world->widgets().worldWidgets();
    return std::find(placed.begin(), placed.end(), ww->widgetId) != placed.end() ? ww->widgetId : 0;
}
bool refreshList(Ctx& c, int id, const std::string& list)
{ return c.world ? ScriptApi::refreshList(*c.world, id, list) : false; }
bool setListSelected(Ctx& c, int id, const std::string& list, int index, bool sel)
{ return c.world ? ScriptApi::setListSelected(*c.world, id, list, index, sel) : false; }
int  listSelected(Ctx& c, int id, const std::string& list)
{ return c.world ? ScriptApi::listSelected(*c.world, id, list) : -1; }
bool scrollListToItem(Ctx& c, int id, const std::string& list, int index)
{ return c.world ? ScriptApi::scrollListToItem(*c.world, id, list, index) : false; }

bool animate(Ctx& c, int id, const std::string& element, const std::string& prop,
             float to, float seconds, const std::string& easing)
{ return c.world ? ScriptApi::animateNumber(*c.world, id, element, prop, to, seconds, easing)
                 : false; }
bool animateColor(Ctx& c, int id, const std::string& element, const std::string& prop,
                  const glm::vec4& to, float seconds, const std::string& easing)
{ return c.world ? ScriptApi::animateColor(*c.world, id, element, prop, to, seconds, easing)
                 : false; }
bool animateVec2(Ctx& c, int id, const std::string& element, const std::string& prop,
                 const glm::vec2& to, float seconds, const std::string& easing)
{ return c.world ? ScriptApi::animateVec2(*c.world, id, element, prop, to, seconds, easing)
                 : false; }
int stopAnimation(Ctx& c, int id, const std::string& element, const std::string& prop)
{ return c.world ? ScriptApi::stopAnimation(*c.world, id, element, prop) : 0; }

uint32_t childRef(Ctx& c, int id, const std::string& element)
{ return c.world ? ScriptApi::childWidget(*c.world, id, element) : 0u; }
bool isDesignTime(Ctx& c) { return c.designTime; }

bool playAnimation(Ctx& c, int id, const std::string& clip, bool restore,
                   const std::string& direction)
{ return c.world ? ScriptApi::playClipAsAuthored(*c.world, id, clip, restore, direction)
                 : false; }
bool playAnimationLooped(Ctx& c, int id, const std::string& clip, bool loop,
                         const std::string& direction)
{ return c.world ? ScriptApi::playClip(*c.world, id, clip, loop, direction) : false; }
int stopAnimationClip(Ctx& c, int id, const std::string& clip)
{ return c.world ? ScriptApi::stopClip(*c.world, id, clip) : 0; }
bool isPlayingAnimation(Ctx& c, int id, const std::string& clip)
{ return c.world ? ScriptApi::isClipPlaying(*c.world, id, clip) : false; }
int stopAllAnimations(Ctx& c, int id)
{ return c.world ? ScriptApi::stopAllAnimations(*c.world, id) : 0; }
int restoreOriginalState(Ctx& c, int id)
{ return c.world ? ScriptApi::restoreOriginalState(*c.world, id) : 0; }
void showModal(Ctx& c, int id)
{ if (c.world) ScriptApi::showModalWidget(*c.world, id); }
void openPopup(Ctx& c, int id, float x, float y)
{ if (c.world) ScriptApi::openWidgetPopup(*c.world, id, x, y); }
void openPopupAtPointer(Ctx& c, int id)
{ if (c.world) ScriptApi::openWidgetPopupAtPointer(*c.world, id); }
bool closeTopLayer(Ctx& c)
{ return c.world ? ScriptApi::closeTopLayer(*c.world) : false; }
} // namespace widget

// ── Theme ────────────────────────────────────────────────────────────────────
namespace theme {
bool set(Ctx& c, const std::string& p)
{ return c.world ? ScriptApi::setTheme(*c.world, c.content, p) : false; }
void setMode(Ctx& c, const std::string& m)
{ if (c.world) ScriptApi::setThemeMode(*c.world, m); }
std::string mode(Ctx& c)
{ return c.world ? ScriptApi::themeMode(*c.world) : std::string("Dark"); }
std::string preference(Ctx& c)
{ return c.world ? ScriptApi::themePreference(*c.world) : std::string("System"); }
void setFontScale(Ctx& c, float s)
{ if (c.world) ScriptApi::setFontScale(*c.world, s); }
float fontScale(Ctx& c)
{ return c.world ? ScriptApi::fontScale(*c.world) : 1.0f; }
} // namespace theme

// ── Cursor ───────────────────────────────────────────────────────────────────
namespace cursor {
void setVisible(Ctx&, bool show) { ScriptApi::setCursorVisible(show); }
bool isVisible(Ctx&) { return ScriptApi::cursorVisible(); }
} // namespace cursor

// ── Application ──────────────────────────────────────────────────────────────
namespace app {
void quit(Ctx& c)
{
    // Loud, because "my Quit button does nothing" is otherwise unexplainable
    // from the graph: the row is bound, the host just never said what quitting
    // means here (an editor tool window, a test rig).
    if (!c.requestQuit)
    {
        HE_LOG_WARN(Script, "%s", "Platform.App.quit: no quit handler bound by the host — ignored");
        return;
    }
    c.requestQuit();
}

void setTitle(Ctx& c, const std::string& title)
{
    if (!c.setWindowTitle)
    {
        HE_LOG_WARN(Script, "%s", "Window.setTitle: no window bound by the host — ignored");
        return;
    }
    c.setWindowTitle(title);
}

void showTray(Ctx& c, const std::string& tooltip)
{
    if (!c.showTray)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Tray.show: no tray bound by the host — ignored");
        return;
    }
    c.showTray(tooltip);
}

void hideTray(Ctx& c)
{
    if (!c.hideTray)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Tray.hide: no tray bound by the host — ignored");
        return;
    }
    c.hideTray();
}

void addTrayItem(Ctx& c, const std::string& id, const std::string& label)
{
    if (!c.addTrayItem)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Tray.addItem: no tray bound by the host — ignored");
        return;
    }
    // An entry with no id could never be told apart in OnTrayItem, so it is
    // refused here rather than becoming a menu row that does nothing.
    if (id.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Tray.addItem: an entry needs an id — ignored");
        return;
    }
    c.addTrayItem(id, label.empty() ? id : label);
}

void clearTrayMenu(Ctx& c)
{
    if (!c.clearTrayMenu)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Tray.clearMenu: no tray bound by the host — ignored");
        return;
    }
    c.clearTrayMenu();
}

void addMenu(Ctx& c, const std::string& id, const std::string& label)
{
    if (!c.addMenu)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.add: no menu bar bound by the host — ignored");
        return;
    }
    // A menu with no id could never be filled, since addMenuItem names it.
    if (id.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.add: a menu needs an id — ignored");
        return;
    }
    c.addMenu(id, label.empty() ? id : label);
}

void addMenuItem(Ctx& c, const std::string& menuId, const std::string& id,
                 const std::string& label, const std::string& shortcut)
{
    if (!c.addMenuItem)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.addItem: no menu bar bound by the host — ignored");
        return;
    }
    if (id.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.addItem: an entry needs an id — ignored");
        return;
    }
    // A chord that does not parse is dropped and SAID, not carried along: it
    // would be drawn beside an entry that never answers to it, which is a lie
    // told to the person reading the menu. The entry itself still arrives —
    // losing a whole menu row over a typo in its shortcut helps nobody.
    std::string chord = shortcut;
    if (!chord.empty())
    {
        HE::UIShortcut parsed;
        if (!HE::uiParseShortcut(chord, parsed))
        {
            HE_LOG_WARN(Script, "Platform.Menu.addItem: '%s' is not a shortcut this engine can "
                                "express — entry '%s' gets none",
                        chord.c_str(), id.c_str());
            chord.clear();
        }
    }
    c.addMenuItem(menuId, id, label.empty() ? id : label, chord);
}

void addMenuSeparator(Ctx& c, const std::string& menuId)
{
    if (!c.addMenuSeparator)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.addSeparator: no menu bar bound by the host — ignored");
        return;
    }
    c.addMenuSeparator(menuId);
}

void setMenuItemEnabled(Ctx& c, const std::string& id, bool enabled)
{
    if (!c.setMenuItemEnabled)
    {
        HE_LOG_WARN(Script, "%s",
                    "Platform.Menu.setItemEnabled: no menu bar bound by the host — ignored");
        return;
    }
    if (id.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.setItemEnabled: which entry? — ignored");
        return;
    }
    c.setMenuItemEnabled(id, enabled);
}

void setMenuItemChecked(Ctx& c, const std::string& id, bool checked)
{
    if (!c.setMenuItemChecked)
    {
        HE_LOG_WARN(Script, "%s",
                    "Platform.Menu.setItemChecked: no menu bar bound by the host — ignored");
        return;
    }
    if (id.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.setItemChecked: which entry? — ignored");
        return;
    }
    c.setMenuItemChecked(id, checked);
}

bool menuItemEnabled(Ctx& c, const std::string& id)
{
    // Silent, like every other getter here: a graph that reads this to decide
    // what to draw reads it every frame.
    return c.menuItemEnabled ? c.menuItemEnabled(id) : false;
}

bool menuItemChecked(Ctx& c, const std::string& id)
{ return c.menuItemChecked ? c.menuItemChecked(id) : false; }

void clearMenuBar(Ctx& c)
{
    if (!c.clearMenuBar)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Menu.clear: no menu bar bound by the host — ignored");
        return;
    }
    c.clearMenuBar();
}

bool notify(Ctx& c, const std::string& title, const std::string& body)
{
    if (!c.notify)
    {
        HE_LOG_WARN(Script, "%s",
                    "Platform.Notification.show: no notification centre bound by the host — ignored");
        return false;
    }
    // A banner with nothing on it is a banner nobody can act on, and every
    // platform draws the title differently when it is missing.
    if (title.empty() && body.empty())
    {
        HE_LOG_WARN(Script, "%s", "Platform.Notification.show: neither title nor text — ignored");
        return false;
    }
    return c.notify(title, body);
}

bool notifyAvailable(Ctx& c)
{ return c.notifyAvailable ? c.notifyAvailable() : false; }

void setAutostart(Ctx& c, bool enabled)
{
    // The permission first: this asks the system to run a program at every
    // login, which is a bigger thing than running one now, not a smaller one.
    if (!perm::allowed(perm::get().processes, "Platform.App.setAutostart")) return;
    if (!c.setAutostart)
    {
        HE_LOG_WARN(Script, "%s", "Platform.App.setAutostart: no host support — ignored");
        return;
    }
    if (!c.setAutostart(enabled))
        HE_LOG_WARN(Script, "Platform.App.setAutostart: the system refused to %s the entry",
                    enabled ? "write" : "remove");
}

bool autostart(Ctx& c)
{
    // Reading it needs no permission: an application may always ask what it is
    // set to do, and refusing the question would only make a checkbox lie.
    if (!c.autostart) return false;
    return c.autostart();
}

void setSize(Ctx& c, int width, int height)
{
    if (!c.setWindowSize)
    {
        HE_LOG_WARN(Script, "%s", "Window.setSize: no window bound by the host — ignored");
        return;
    }
    // A window of zero or negative size is not a window. Rejected here rather
    // than passed on, because SDL's behaviour for it differs per platform and
    // "my app vanished" is a miserable thing to debug.
    if (width <= 0 || height <= 0)
    {
        HE_LOG_WARN(Script, "app.setSize(%d, %d): both sides must be positive — ignored",
                    width, height);
        return;
    }
    c.setWindowSize(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
}

glm::vec2 size(Ctx& c)
{
    // Silent zero rather than a warning: this is a getter, and a graph polling
    // the window size every tick would drown the log.
    return c.windowSize ? c.windowSize() : glm::vec2(0.0f);
}

void minimize(Ctx& c)
{
    if (!c.minimizeWindow)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Window.minimize: no window bound by the host — ignored");
        return;
    }
    c.minimizeWindow();
}

void maximize(Ctx& c, bool maximized)
{
    if (!c.setWindowMaximized)
    {
        HE_LOG_WARN(Script, "%s", "Platform.Window.setMaximized: no window bound by the host — ignored");
        return;
    }
    c.setWindowMaximized(maximized);
}

bool isMaximized(Ctx& c)
{
    // Silent like size(): a title bar asks this to decide which of two icons to
    // draw, which is every frame.
    return c.windowMaximized ? c.windowMaximized() : false;
}

void requestRedraw(Ctx& c)
{
    // Deliberately silent when unbound: a game host binds nothing here because a
    // game already draws every frame, and asking for a redraw there is a
    // harmless no-op rather than a mistake worth reporting.
    if (c.requestRedraw) c.requestRedraw();
}

// Silent when unbound, both: in the editor's Play there is no loading picture, and
// the script that holds one in the shipped game is not making a mistake there.
void holdLoadingScreen(Ctx& c, bool hold)
{
    if (c.holdLoadingScreen) c.holdLoadingScreen(hold);
}

void setLoadingProgress(Ctx& c, float progress)
{
    if (c.setLoadingProgress) c.setLoadingProgress(progress);
}
} // namespace app

// ── A second window (A5, docs/he-apps-plan.md §13.3) ─────────────────────────
namespace window {

int open(Ctx& c, const std::string& title, int width, int height)
{
    if (!c.openWindow)
    {
        // Loud, because "my tool window never appears" is unexplainable from
        // the graph otherwise: the row is bound, the HOST is what has no
        // windows to give (the editor, a test rig) — or the renderer has no
        // path to draw into one, which is where the host's own warning names
        // the backend.
        HE_LOG_WARN(Script, "%s",
            "Platform.Window.open: no window service bound by the host — nothing opened");
        return 0;
    }
    // A window of no size is a window nobody can find again. Clamped rather
    // than refused: the graph asked for a window, and the smallest useful one
    // is a better answer than none.
    const uint32_t w = static_cast<uint32_t>(width  > 0 ? width  : 640);
    const uint32_t h = static_cast<uint32_t>(height > 0 ? height : 480);
    return static_cast<int>(c.openWindow(title, w, h));
}

void close(Ctx& c, int id)
{
    if (id <= 0)
    {
        // 0 is the main window, and closing THAT is app.quit — a different
        // thing with a different name, and not something to reach by accident.
        HE_LOG_WARN(Script, "%s",
            "Window.close: this is the main window — use Platform.App.quit to end the application");
        return;
    }
    if (!c.closeWindow)
    {
        HE_LOG_WARN(Script, "%s",
            "Window.close: no window service bound by the host — ignored");
        return;
    }
    c.closeWindow(static_cast<uint32_t>(id));
}

void setTitle(Ctx& c, int id, const std::string& title)
{
    // The main window keeps its own row, so a graph that says window.setTitle(0)
    // lands where it expects rather than being told off for it.
    if (id <= 0) { app::setTitle(c, title); return; }
    if (!c.setWindowTitleOf)
    {
        HE_LOG_WARN(Script, "%s",
            "Window.setTitle: no window service bound by the host — ignored");
        return;
    }
    c.setWindowTitleOf(static_cast<uint32_t>(id), title);
}

void setSize(Ctx& c, int id, int width, int height)
{
    if (id <= 0) { app::setSize(c, width, height); return; }
    if (!c.setWindowSizeOf)
    {
        HE_LOG_WARN(Script, "%s",
            "Window.setSize: no window service bound by the host — ignored");
        return;
    }
    if (width <= 0 || height <= 0)
    {
        HE_LOG_WARN(Script, "Window.setSize: %dx%d is not a size — ignored", width, height);
        return;
    }
    c.setWindowSizeOf(static_cast<uint32_t>(id),
                      static_cast<uint32_t>(width), static_cast<uint32_t>(height));
}

glm::vec2 size(Ctx& c, int id)
{
    if (id <= 0) return app::size(c);
    return c.windowSizeOf ? c.windowSizeOf(static_cast<uint32_t>(id)) : glm::vec2(0.0f);
}

void show(Ctx& c, int id, int widgetId)
{
    if (c.world) ScriptApi::showWidgetInWindow(*c.world, widgetId,
                                               id > 0 ? static_cast<uint32_t>(id) : 0u);
}

} // namespace window

// ── Clipboard ────────────────────────────────────────────────────────────────
namespace clipboard {
std::string getText(Ctx&)
{
    // SDL hands back an owned copy even when the clipboard is empty (an empty
    // string), and null only on failure. Freed either way.
    char* raw = SDL_GetClipboardText();
    if (!raw) return {};
    std::string out(raw);
    SDL_free(raw);
    return out;
}

void setText(Ctx&, const std::string& text)
{
    if (!SDL_SetClipboardText(text.c_str()))
        HE_LOG_WARN(Script, "clipboard.setText failed: %s", SDL_GetError());
}

bool hasText(Ctx&) { return SDL_HasClipboardText(); }
} // namespace clipboard

// ── Native dialogs ───────────────────────────────────────────────────────────
namespace dialog {
void message(Ctx&, const std::string& title, const std::string& text, int kind)
{
    const SDL_MessageBoxFlags flag = kind == 2 ? SDL_MESSAGEBOX_ERROR
                                   : kind == 1 ? SDL_MESSAGEBOX_WARNING
                                               : SDL_MESSAGEBOX_INFORMATION;
    // Hidden mode (a test or script run): nobody is there to dismiss it, and
    // the block that is the point of the dialog would hold the run until its
    // deadline. Logged instead, so the text is still on record.
    if (HE::hiddenWindowRequested())
    {
        HE_LOG_INFO(Script, "UI.Dialog.showMessage (hidden mode, not shown): %s — %s",
                    title.c_str(), text.c_str());
        return;
    }
    HE::splashBelowDialogs();   // onBeginPlay runs while the splash is up
    // Null parent window: HE_Scene has no window handle, and a modeless box is
    // better than none. The call blocks until the user dismisses it, which is
    // the whole point of reaching for a native dialog.
    if (!SDL_ShowSimpleMessageBox(flag, title.c_str(), text.c_str(), nullptr))
        HE_LOG_WARN(Script, "UI.Dialog.showMessage failed: %s", SDL_GetError());
}

bool confirm(Ctx&, const std::string& title, const std::string& text,
             const std::string& affirmative, const std::string& negative)
{
    // Hidden mode: no one to ask, so the same answer a failed dialog gives
    // below — no. An unanswered question is not a yes.
    if (HE::hiddenWindowRequested())
    {
        HE_LOG_INFO(Script, "UI.Dialog.confirm (hidden mode, not shown): %s — answering no",
                    title.c_str());
        return false;
    }
    // Button 0 is the affirmative one and carries BOTH default flags: Return
    // takes it, Escape takes the other. A dialog where Escape does nothing traps
    // a keyboard user.
    SDL_MessageBoxButtonData buttons[2] = {
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1,
          affirmative.empty() ? "OK" : affirmative.c_str() },
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0,
          negative.empty() ? "Cancel" : negative.c_str() },
    };
    SDL_MessageBoxData data{};
    data.flags      = SDL_MESSAGEBOX_INFORMATION;
    data.title      = title.c_str();
    data.message    = text.c_str();
    data.numbuttons = 2;
    data.buttons    = buttons;

    int chosen = 0;
    HE::splashBelowDialogs();
    if (!SDL_ShowMessageBox(&data, &chosen))
    {
        // Answering "no" on failure is the safe direction: the caller asked
        // whether to go ahead with something, and an unanswered question is not
        // a yes.
        HE_LOG_WARN(Script, "UI.Dialog.confirm failed: %s — answering no", SDL_GetError());
        return false;
    }
    return chosen == 1;
}

// ── Picking a file or a folder ───────────────────────────────────────────────
namespace {
// SDL answers a file dialog through a callback, and says outright that it may
// arrive on another thread. It also does not take the dialog back: once shown,
// it WILL call back eventually, however long the person leaves it open.
//
// So the shared box lives on the HEAP and is owned by whoever finishes last.
// The stack version of this was a real crash: on the wait's deadline the caller
// returned, its frame went away, and SDL still held a pointer into it — one
// click after a long phone call and the callback writes through dead stack. The
// filter strings had the same lifetime, and SDL's own header says they must
// outlive the callback.
//
// `state` is the handover, and every transition is a CAS so exactly one side
// frees: 0 = waiting, 1 = the callback answered, 2 = the caller gave up. Whoever
// loses its CAS knows the other side has left and deletes the box.
struct PickState
{
    std::mutex        m;
    std::string       path;
    std::atomic<int>  state{ 0 };
    // Held here for the same reason: SDL keeps the filter list until it calls
    // back, so it cannot live in the frame that starts the dialog.
    std::string                  filterName, filterExt;
    std::vector<SDL_DialogFileFilter> filters;
};

void SDLCALL pickCallback(void* userdata, const char* const* filelist, int)
{
    auto* st = static_cast<PickState*>(userdata);
    {
        std::lock_guard<std::mutex> lock(st->m);
        // NULL is an error, an empty list is a cancel, and both leave the path
        // empty — a caller cannot act differently on the two anyway, and SDL has
        // already logged the error.
        if (filelist && filelist[0]) st->path = filelist[0];
    }
    int expected = 0;
    if (!st->state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel))
        delete st;   // the caller gave up; this box is ours to let go of
}

// "Text files:txt;md" → one SDL filter, stored IN the box (SDL keeps the list
// until it calls back). Empty spec = no filter at all, because SDL reads a null
// list as "show everything" and a filter that matches nothing is worse than none.
void parseFilterInto(PickState& st, const std::string& spec)
{
    if (spec.empty()) return;
    const std::size_t colon = spec.find(':');
    if (colon == std::string::npos) { st.filterName = spec; st.filterExt = "*"; }
    else
    {
        st.filterName = spec.substr(0, colon);
        st.filterExt  = spec.substr(colon + 1);
    }
    if (st.filterName.empty()) st.filterName = "Files";
    if (st.filterExt.empty())  st.filterExt  = "*";
    st.filters.push_back({ st.filterName.c_str(), st.filterExt.c_str() });
}

// Run one of the three pickers to an answer. `show` does the SDL call; this owns
// the waiting and the handover, which are the same for all three.
std::string runPicker(const char* who, const std::string& filter,
                      const std::function<void(PickState&, SDL_DialogFileCallback, void*)>& show)
{
    auto* st = new PickState();
    parseFilterInto(*st, filter);
    HE::splashBelowDialogs();
    show(*st, pickCallback, st);

    // A person may take a long time to find a file, so the deadline is generous
    // and exists only so a picker that never answers cannot hold this call
    // forever. SDL calls back on cancel and on error too, so reaching it means
    // something is genuinely wrong.
    constexpr int kMaxWaitMs = 5 * 60 * 1000;
    int waited = 0;
    while (st->state.load(std::memory_order_acquire) == 0 && waited < kMaxWaitMs)
    {
        // PUMP, never poll. Pumping is what the portal-based pickers need on
        // Linux, and it leaves every event in the queue for the application's
        // own loop — dispatching here would run script code inside a script
        // call, which is the one thing a modal must not do.
        SDL_PumpEvents();
        SDL_Delay(8);
        waited += 8;
    }

    if (st->state.load(std::memory_order_acquire) == 0)
    {
        // Give up, but only if the callback has not just won the race. The
        // dialog is still on screen and SDL still holds this pointer, so the box
        // is handed OVER rather than freed — the callback deletes it whenever
        // the person finally clicks.
        int expected = 0;
        if (st->state.compare_exchange_strong(expected, 2, std::memory_order_acq_rel))
        {
            HE_LOG_WARN(Script, "%s: the file dialog is still open after five minutes — "
                                "giving up on the answer", who);
            return {};
        }
        // Lost the race: the callback answered, so the box is ours after all.
    }

    std::string path;
    { std::lock_guard<std::mutex> lock(st->m); path = st->path; }
    delete st;
    // The choosing IS the permission: whatever came back is open to the scripts
    // from here on, with nothing set in the project. This is the ONLY caller of
    // grantPath — a row that granted its own argument would permit everything.
    if (!path.empty()) fs::grantPath(path);
    return path;
}
} // namespace

std::string openFile(Ctx&, const std::string& filter)
{
    return runPicker("UI.Dialog.openFile", filter,
        [](PickState& st, SDL_DialogFileCallback cb, void* ud) {
            SDL_ShowOpenFileDialog(cb, ud, nullptr,
                                   st.filters.empty() ? nullptr : st.filters.data(),
                                   static_cast<int>(st.filters.size()), nullptr,
                                   /*allow_many=*/false);
        });
}

std::string saveFile(Ctx&, const std::string& filter)
{
    return runPicker("UI.Dialog.saveFile", filter,
        [](PickState& st, SDL_DialogFileCallback cb, void* ud) {
            SDL_ShowSaveFileDialog(cb, ud, nullptr,
                                   st.filters.empty() ? nullptr : st.filters.data(),
                                   static_cast<int>(st.filters.size()), nullptr);
        });
}

std::string pickFolder(Ctx&)
{
    return runPicker("UI.Dialog.pickFolder", {},
        [](PickState&, SDL_DialogFileCallback cb, void* ud) {
            SDL_ShowOpenFolderDialog(cb, ud, nullptr, nullptr, /*allow_many=*/false);
        });
}
} // namespace dialog

// ── Camera ───────────────────────────────────────────────────────────────────
namespace {
// The world's main camera: isMain wins, else the first CameraComponent.
entt::entity mainCameraEntity(HorizonWorld* w)
{
    if (!w) return entt::null;
    entt::entity first = entt::null;
    auto view = w->registry().view<CameraComponent>();
    for (auto [e, cc] : view.each())
    {
        if (cc.isMain) return e;
        if (first == entt::null) first = e;
    }
    return first;
}
} // namespace
namespace camera {
glm::vec3 getPosition(Ctx& c)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return glm::vec3(0.0f);
    const auto* t = c.world->registry().try_get<TransformComponent>(e);
    return t ? t->position : glm::vec3(0.0f);
}
void setPosition(Ctx& c, const glm::vec3& p)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return;
    c.world->registry().get_or_emplace<TransformComponent>(e).position = p;
}
glm::vec3 getRotation(Ctx& c)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return glm::vec3(0.0f);
    const auto* t = c.world->registry().try_get<TransformComponent>(e);
    return t ? t->rotation : glm::vec3(0.0f);
}
void setRotation(Ctx& c, const glm::vec3& r)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return;
    c.world->registry().get_or_emplace<TransformComponent>(e).rotation = r;
}
float getFov(Ctx& c)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return 0.0f;
    return c.world->registry().get<CameraComponent>(e).fovDegrees;
}
void setFov(Ctx& c, float degrees)
{
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return;
    c.world->registry().get<CameraComponent>(e).fovDegrees = degrees;
}

// ── Camera rig ───────────────────────────────────────────────────────────────
namespace {
CameraRigComponent* rigOf(Ctx& c)
{
    if (!c.world) return nullptr;
    const entt::entity e = mainCameraEntity(c.world);
    if (e == entt::null) return nullptr;
    return c.world->registry().try_get<CameraRigComponent>(e);
}
} // namespace

void setRigMode(Ctx& c, int mode)
{
    if (auto* r = rigOf(c))
        r->mode = (mode == 0) ? CameraRigComponent::Mode::FirstPerson
                              : CameraRigComponent::Mode::ThirdPerson;
}
int getRigMode(Ctx& c)
{
    auto* r = rigOf(c);
    return r ? static_cast<int>(r->mode) : 0;
}
void setRigTarget(Ctx& c, int entityId)
{
    auto* r = rigOf(c);
    if (!r) return;
    // An empty id is the documented "follow the possessed player", so an entity
    // that does not resolve lands on that rather than on nothing at all.
    const auto e = static_cast<entt::entity>(static_cast<uint32_t>(entityId));
    r->target = (entityId > 0 && c.world->registry().valid(e)) ? c.world->entityId(e)
                                                               : HE::UUID{};
}
Entity getRigTarget(Ctx& c)
{
    auto* r = rigOf(c);
    if (!r || r->target == HE::UUID{}) return 0;
    const entt::entity e = c.world->findByEntityId(r->target);
    return e == entt::null ? 0u : static_cast<Entity>(e);
}
bool hasRig(Ctx& c) { return rigOf(c) != nullptr; }
void setArmLength(Ctx& c, float length)
{
    if (auto* r = rigOf(c)) r->armLength = length;
}
float getArmLength(Ctx& c)
{
    auto* r = rigOf(c);
    return r ? r->armLength : 0.0f;
}
void setTargetYawMode(Ctx& c, int mode)
{
    if (auto* r = rigOf(c))
    {
        // Anything outside the enum lands on Follow, the way it did when Follow
        // was the only thing "not 0" could mean.
        r->targetYaw = (mode == 0) ? CameraRigComponent::TargetYaw::Free
                     : (mode == 2) ? CameraRigComponent::TargetYaw::FollowSmoothed
                                   : CameraRigComponent::TargetYaw::Follow;
    }
}
int getTargetYawMode(Ctx& c)
{
    auto* r = rigOf(c);
    return r ? static_cast<int>(r->targetYaw) : 0;
}
float getRigYaw(Ctx& c)
{
    auto* r = rigOf(c);
    return r ? r->yaw : 0.0f;
}
float getRigPitch(Ctx& c)
{
    auto* r = rigOf(c);
    return r ? r->pitch : 0.0f;
}
void addYawPitch(Ctx& c, float dYaw, float dPitch)
{
    auto* r = rigOf(c);
    if (!r) return;
    r->yaw   += dYaw;
    r->pitch  = std::clamp(r->pitch + dPitch, r->pitchMin, r->pitchMax);
}

// ── Lag ──────────────────────────────────────────────────────────────────────
void setLagEnabled(Ctx& c, bool enabled)
{
    if (auto* r = rigOf(c)) r->lag.enabled = enabled;
}
bool getLagEnabled(Ctx& c)
{
    auto* r = rigOf(c);
    return r && r->lag.enabled;
}
void setLagSpeeds(Ctx& c, float position, float rotation)
{
    auto* r = rigOf(c);
    if (!r) return;
    // Negative would run the exponential smoother the wrong way and throw the
    // pivot away from its target; 0 is the documented "never catch up".
    r->lag.positionSpeed = std::max(0.0f, position);
    r->lag.rotationSpeed = std::max(0.0f, rotation);
}
void snapRig(Ctx& c)
{
    if (auto* r = rigOf(c)) r->snap();
}

// ── Shake ────────────────────────────────────────────────────────────────────
int playShake(Ctx& c, float posAmplitude, float rotAmplitude, float frequency,
              float duration)
{
    auto* r = rigOf(c);
    if (!r) return 0;

    // One scalar per family rather than six numbers: a script asking for "a
    // hit" wants a magnitude, and a shake that is stronger on one axis than
    // another reads as a slide, not as a shake. The component takes vectors so
    // the editor can go finer later.
    HE::ShakeInstance s;
    s.posAmplitude = glm::vec3(std::max(0.0f, posAmplitude));
    s.rotAmplitude = glm::vec3(std::max(0.0f, rotAmplitude));
    s.frequency    = std::max(0.0f, frequency);
    s.duration     = duration;   // <= 0 stays endless on purpose
    return static_cast<int>(r->playShake(s));
}
int playShakeAsset(Ctx& c, const std::string& path)
{
    auto* r = rigOf(c);
    if (!r || !c.content || path.empty()) return 0;
    const CameraShakeAsset* a = c.content->getCameraShake(c.content->loadAsset(path));
    HE::ShakeInstance s;
    // No chunk (a fresh stub) is the default shake; text that does not parse is
    // no shake at all, not a silent default.
    if (!a || (!a->json.empty() && !HE::shakeFromJson(a->json, s)))
    {
        HE_LOG_WARN(Script, "camera shake '%s' is not a readable CameraShake asset", path.c_str());
        return 0;
    }
    return static_cast<int>(r->playShake(s));
}
void stopShake(Ctx& c, int handle)
{
    if (handle <= 0) return;
    if (auto* r = rigOf(c)) r->stopShake(static_cast<uint32_t>(handle));
}
bool isShakePlaying(Ctx& c, int handle)
{
    auto* r = rigOf(c);
    if (!r || handle <= 0) return false;
    for (const auto& s : r->shakes)
        if (s.id == static_cast<uint32_t>(handle)) return true;
    return false;
}
void stopAllShakes(Ctx& c)
{
    if (auto* r = rigOf(c)) r->stopAllShakes();
}

// ── FOV kick ─────────────────────────────────────────────────────────────────
void kickFov(Ctx& c, float degrees, float attack, float hold, float decay)
{
    if (auto* r = rigOf(c)) r->kickFov(degrees, attack, hold, decay);
}

// ── Blending ─────────────────────────────────────────────────────────────────
void blendTo(Ctx& c, Entity camera, float seconds, int curve)
{
    if (!c.world) return;
    const auto e = static_cast<entt::entity>(camera);
    if (!c.world->registry().valid(e)) return;
    // Out of range is not an error worth swallowing the whole call for — a
    // graph that passes 7 gets the default pacing and a camera that switches.
    const HE::BlendCurve k =
        (curve == 0) ? HE::BlendCurve::Linear
      : (curve == 2) ? HE::BlendCurve::EaseOut
                     : HE::BlendCurve::SmoothStep;
    HE::CameraRigController::blendTo(*c.world, e, seconds, k);
}
bool isBlending(Ctx& c)
{
    if (!c.world) return false;
    return HE::CameraRigController::isBlending(c.world->registry());
}
} // namespace camera

// ── Environment ──────────────────────────────────────────────────────────────
namespace {
EnvironmentComponent* envOf(HorizonWorld* w)
{
    if (!w) return nullptr;
    auto view = w->registry().view<EnvironmentComponent>();
    for (auto e : view) return &view.get<EnvironmentComponent>(e);
    return nullptr;
}
} // namespace
// Implementations generated from the HE_ENV_FIELDS_* X-lists (EngineApi.h) —
// one get/set pair per component field, all with the null-tolerant contract.
namespace env {
#define HE_ENV_IMPL_FLOAT(m, Name, disp, ...) \
	float get##Name(Ctx& c)          { const auto* e = envOf(c.world); return e ? e->m : 0.0f; } \
	void  set##Name(Ctx& c, float v) { if (auto* e = envOf(c.world)) e->m = v; }
#define HE_ENV_IMPL_BOOL(m, Name, disp, ...) \
	bool  get##Name(Ctx& c)          { const auto* e = envOf(c.world); return e && e->m; } \
	void  set##Name(Ctx& c, bool v)  { if (auto* e = envOf(c.world)) e->m = v; }
#define HE_ENV_IMPL_INT(m, Name, disp, ...) \
	int   get##Name(Ctx& c)          { const auto* e = envOf(c.world); return e ? e->m : 0; } \
	void  set##Name(Ctx& c, int v)   { if (auto* e = envOf(c.world)) e->m = v; }
#define HE_ENV_IMPL_COLOR(m, Name, disp) \
	glm::vec3 get##Name(Ctx& c)                     { const auto* e = envOf(c.world); return e ? e->m : glm::vec3(0.0f); } \
	void      set##Name(Ctx& c, const glm::vec3& v) { if (auto* e = envOf(c.world)) e->m = v; }
HE_ENV_FIELDS_FLOAT(HE_ENV_IMPL_FLOAT)
HE_ENV_FIELDS_BOOL(HE_ENV_IMPL_BOOL)
HE_ENV_FIELDS_INT(HE_ENV_IMPL_INT)
HE_ENV_FIELDS_COLOR(HE_ENV_IMPL_COLOR)
#undef HE_ENV_IMPL_FLOAT
#undef HE_ENV_IMPL_BOOL
#undef HE_ENV_IMPL_INT
#undef HE_ENV_IMPL_COLOR
// The one sky call that is not a field: the season moved over time (the value itself is
// the `season` field above).
void fadeSeason(Ctx& c, float season, float seconds)
{ if (auto* e = envOf(c.world)) HE::fadeSeason(*e, season, seconds); }
} // namespace env

// ── Content ──────────────────────────────────────────────────────────────────
// Residency only. Nothing here returns a pointer INTO the manager, on purpose:
// the getters hand out addresses in a dense SlotMap, and the next registration
// moves the whole pool (see the warning in ContentManager.h). Every value that
// leaves this namespace is copied out.
namespace content {

bool     load(Ctx& c, const std::string& path)     { return loadId(c, path) != HE::UUID{}; }
bool     unload(Ctx& c, const std::string& path)
{
    // idForPath, not loadAsset: a path this manager has never seen must answer
    // "there was nothing to unload" rather than read it off the disk first.
    if (!c.content || path.empty()) return false;
    return unloadId(c, c.content->idForPath(path));
}
bool     isLoaded(Ctx& c, const std::string& path)
{ return c.content && !path.empty() && c.content->isLoaded(path); }
std::string typeName(Ctx& c, const std::string& path)
{
    if (!c.content || path.empty()) return {};
    return typeNameId(c, c.content->idForPath(path));
}

HE::UUID loadId(Ctx& c, const std::string& path)
{
    if (!c.content || path.empty()) return {};
    return c.content->loadAsset(path);
}
bool unloadId(Ctx& c, const HE::UUID& id)
{ return c.content && id != HE::UUID{} && c.content->unloadAsset(id); }
bool isLoadedId(Ctx& c, const HE::UUID& id)
{ return c.content && id != HE::UUID{} && c.content->isLoaded(id); }
std::string typeNameId(Ctx& c, const HE::UUID& id)
{
    if (!c.content || id == HE::UUID{}) return {};
    return HE::assetTypeName(c.content->assetType(id));
}

} // namespace content

// ── Streaming ────────────────────────────────────────────────────────────────
namespace streaming {

namespace
{
HE::CellRuntime* g_cells = nullptr;

// The world position plus the world's origin: what the streamer measures by.
glm::dvec3 absoluteOf(const Ctx& c, const glm::vec3& position)
{
    glm::dvec3 p(position);
    if (c.world) p += c.world->origin();
    return p;
}
} // namespace

void             install(HE::CellRuntime* runtime) { g_cells = runtime; }
HE::CellRuntime* installed() { return g_cells; }

Cell cellAt(Ctx& c, const glm::vec3& position)
{
    Cell out;
    if (!g_cells || !g_cells->active()) return out;
    const HE::CellManifest& m = g_cells->streamer().manifest();
    const glm::dvec3 p = absoluteOf(c, position);
    out.x = HE::CellManifest::cellIndex(p.x, m.cellSize);
    out.z = HE::CellManifest::cellIndex(p.z, m.cellSize);
    for (const HE::CellManifest::Cell& cell : m.cells)
        if (cell.x == out.x && cell.z == out.z) { out.exists = true; break; }
    return out;
}

bool isLoaded(Ctx&, int x, int z)
{
    return g_cells && g_cells->active() && g_cells->streamer().isLoaded(x, z);
}

bool isSettled(Ctx& c, const glm::vec3& position, float radius)
{
    if (!g_cells || !g_cells->active()) return true;
    return g_cells->streamer().isSettled(absoluteOf(c, position), std::max(0.0f, radius));
}

int pin(Ctx& c, const glm::vec3& position, float radius)
{
    return g_cells ? g_cells->pin(absoluteOf(c, position), radius) : 0;
}

bool unpin(Ctx&, int handle)
{
    return g_cells && g_cells->unpin(handle);
}

} // namespace streaming

// ── Audio ────────────────────────────────────────────────────────────────────
namespace audio {
namespace {
const AudioAsset* audioAsset(Ctx& c, const std::string& path)
{
    if (!c.content || path.empty()) return nullptr;
    const HE::UUID id = c.content->localized(c.content->loadAsset(path));
    const AudioAsset* a = c.content->getAudio(id);
    return (a && !a->audioData.empty()) ? a : nullptr;
}
bool g_playbackHeld = false;   // main thread only, like every script call
} // namespace
void setPlaybackHeld(bool held) { g_playbackHeld = held; }
bool playbackHeld() { return g_playbackHeld; }
int play(Ctx& c, const std::string& path, float volume, float pitch, bool loop)
{
    if (g_playbackHeld) return 0;
    const AudioAsset* a = audioAsset(c, path);
    if (!c.audio || !c.audio->isInitialized() || !a) return 0;
    return (int)c.audio->play(*a, volume, pitch, loop);
}
int playAt(Ctx& c, const std::string& path, const glm::vec3& pos,
           float volume, float pitch, bool loop, float minDist, float maxDist)
{
    if (g_playbackHeld) return 0;
    const AudioAsset* a = audioAsset(c, path);
    if (!c.audio || !c.audio->isInitialized() || !a) return 0;
    return (int)c.audio->playSpatial(*a, volume, pitch, loop,
                                     pos.x, pos.y, pos.z, minDist, maxDist);
}
void stop(Ctx& c, int handle)      { if (c.audio) c.audio->stop((uint64_t)(uint32_t)handle); }
void stopAll(Ctx& c)               { if (c.audio) c.audio->stopAll(); }
bool isPlaying(Ctx& c, int handle) { return c.audio && c.audio->isPlaying((uint64_t)(uint32_t)handle); }
void setRuntimeBusVolume(Ctx& c, const std::string& bus, float volume)
{
    if (!c.audio || !c.audio->isInitialized()) return;
    if (!std::isfinite(volume))
    {
        HE_LOG_WARN(Script, "Audio.Mixer.setVolume: volume for \"%s\" is not a number — ignored", bus.c_str());
        return;
    }
    volume = std::clamp(volume, 0.0f, 2.0f);
    if (bus.empty() || bus == "Master") { c.audio->setMasterRuntimeGain(volume); return; }
    // No bus on demand any more: a typo would have made a silent new bus.
    if (!c.audio->hasBus(bus))
    {
        HE_LOG_WARN(Script, "Audio.Mixer.setVolume: \"%s\" is not one of the project's audio buses — ignored",
                    bus.c_str());
        return;
    }
    c.audio->setBusRuntimeGain(bus, volume);
}
float runtimeBusVolume(Ctx& c, const std::string& bus)
{
    if (!c.audio) return 1.0f;
    return bus.empty() || bus == "Master" ? c.audio->getMasterRuntimeGain() : c.audio->getBusRuntimeGain(bus);
}
void setSoundPosition(Ctx& c, int handle, const glm::vec3& pos)
{
    if (c.audio) c.audio->setSoundPosition((uint64_t)(uint32_t)handle, pos.x, pos.y, pos.z);
}
glm::vec3 soundPosition(Ctx& c, int handle)
{
    glm::vec3 p(0.0f);
    if (c.audio) c.audio->getSoundPosition((uint64_t)(uint32_t)handle, p.x, p.y, p.z);
    return p;
}

// Per-instance transport. The engine already treats an unknown handle as a
// no-op, so the rows only have to survive a missing engine.
namespace {
uint64_t hnd(int handle) { return (uint64_t)(uint32_t)handle; }
} // namespace
void  pause(Ctx& c, int handle)    { if (c.audio) c.audio->pauseSound(hnd(handle)); }
void  resume(Ctx& c, int handle)   { if (c.audio) c.audio->resumeSound(hnd(handle)); }
bool  isPaused(Ctx& c, int handle) { return c.audio && c.audio->isPaused(hnd(handle)); }
void  setVolume(Ctx& c, int handle, float volume) { if (c.audio) c.audio->setSoundVolume(hnd(handle), volume); }
float getVolume(Ctx& c, int handle) { return c.audio ? c.audio->getSoundVolume(hnd(handle)) : 0.0f; }
void  setPitch(Ctx& c, int handle, float pitch)   { if (c.audio) c.audio->setSoundPitch(hnd(handle), pitch); }
float getPitch(Ctx& c, int handle)  { return c.audio ? c.audio->getSoundPitch(hnd(handle)) : 1.0f; }
void  setLooping(Ctx& c, int handle, bool loop)   { if (c.audio) c.audio->setSoundLooping(hnd(handle), loop); }
bool  isLooping(Ctx& c, int handle)  { return c.audio && c.audio->isSoundLooping(hnd(handle)); }
void seek(Ctx& c, int handle, float seconds)
{
    if (!c.audio) return;
    // Frames are the clip's own, so its rate is the conversion — 0 means the
    // handle is unknown, and there is nothing to seek.
    const int rate = c.audio->getSoundSampleRate(hnd(handle));
    if (rate <= 0) return;
    uint64_t frame = (uint64_t)(std::max(0.0, (double)seconds) * (double)rate);
    // Clamp here, not in miniaudio: a sound's seek is deferred to the mixer
    // thread, which rejects a target past the end instead of clamping it, and
    // until then the cursor would read back the impossible target.
    const uint64_t len = c.audio->getSoundLengthFrames(hnd(handle));
    if (len > 0 && frame > len) frame = len;
    c.audio->seekSound(hnd(handle), frame);
}
float getTime(Ctx& c, int handle)
{
    if (!c.audio) return 0.0f;
    const int rate = c.audio->getSoundSampleRate(hnd(handle));
    if (rate <= 0) return 0.0f;
    return (float)((double)c.audio->getSoundCursorFrames(hnd(handle)) / (double)rate);
}
float getLength(Ctx& c, int handle)
{
    if (!c.audio) return 0.0f;
    const int rate = c.audio->getSoundSampleRate(hnd(handle));
    if (rate <= 0) return 0.0f;
    return (float)((double)c.audio->getSoundLengthFrames(hnd(handle)) / (double)rate);
}
} // namespace audio

// ── Debug draw ───────────────────────────────────────────────────────────────
namespace debug {
namespace {
struct Timed { DebugLine seg; float ttl; };
std::vector<Timed>& queue() { static std::vector<Timed> q; return q; }
void push(const glm::vec3& a, const glm::vec3& b, const glm::vec3& col, float ttl)
{ queue().push_back({ { a, b, col }, ttl }); }
} // namespace
void line(const glm::vec3& a, const glm::vec3& b, const glm::vec3& color, float seconds)
{ push(a, b, color, seconds); }
void sphere(const glm::vec3& c0, float r, const glm::vec3& color, float seconds)
{
    // Expand to segments at submit time (three great circles), sharing one ttl.
    DebugDrawBuffer buf;
    buf.sphere(c0, r, color);
    for (const DebugLine& l : buf.lines()) queue().push_back({ l, seconds });
}
void box(const glm::vec3& mn, const glm::vec3& mx, const glm::vec3& color, float seconds)
{
    DebugDrawBuffer buf;
    buf.aabb(mn, mx, color);
    for (const DebugLine& l : buf.lines()) queue().push_back({ l, seconds });
}
void clear() { queue().clear(); }
void collect(float dt, std::vector<DebugLine>& out)
{
    auto& q = queue();
    for (const Timed& t : q) out.push_back(t.seg);     // draw everything alive NOW
    for (Timed& t : q) t.ttl -= dt;                     // then age
    q.erase(std::remove_if(q.begin(), q.end(),
        [](const Timed& t){ return t.ttl < 0.0f; }), q.end());
}
} // namespace debug

// ── Permissions ──────────────────────────────────────────────────────────────
namespace perm {
namespace {
Grants& state() { static Grants g; return g; }
} // namespace
void          set(const Grants& g) { state() = g; }
const Grants& get() { return state(); }
bool allowed(bool granted, const char* row)
{
    if (granted) return true;
    // Throttled rather than once-ever: a graph that calls this every tick would
    // otherwise print one line at startup and then look like it was working.
    HE_LOG_THROTTLE(Config, Warning, 10.0,
                    "%s: this project does not permit it. Turn the matching "
                    "permission on in the project's settings.", row);
    return false;
}
} // namespace perm

// ── Sandboxed fs + save store ────────────────────────────────────────────────
namespace prefs { void rootChanging(); }
namespace fs {
namespace {
std::string& root() { static std::string r; return r; }
std::vector<std::string>& grants() { static std::vector<std::string> g; return g; }

// A sandbox-relative path is valid when it has no root and no ".." component.
bool validRel(const std::string& rel)
{
    if (rel.empty()) return false;
    const std::filesystem::path p(rel);
    // has_root_directory too: on Windows "/tmp/x" is NOT is_absolute() (no
    // drive) yet root()/"/tmp/x" replaces everything after the drive letter —
    // a sandbox escape to C:\tmp. Rooted-anything is rejected.
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    for (const auto& part : p)
        if (part == "..") return false;
    return true;
}

// Is `p` at or under `base`? Compared on the LEXICALLY NORMAL forms, never as
// strings: "/home/me/docs" must not grant "/home/me/docs-private", and a "/.."
// inside the path must be spent before the comparison rather than after it.
bool under(const std::filesystem::path& p, const std::filesystem::path& base)
{
    const auto a = p.lexically_normal();
    const auto b = base.lexically_normal();
    auto ai = a.begin(); auto bi = b.begin();
    for (; bi != b.end(); ++ai, ++bi)
    {
        if (ai == a.end()) return false;
        if (*ai != *bi) return false;
    }
    return true;
}

// Somebody picked this path, or something above it, in a dialog.
bool isGranted(const std::filesystem::path& p)
{
    for (const std::string& g : grants())
        if (under(p, std::filesystem::path(g))) return true;
    return false;
}

// The ONE place a script's string becomes a real path, which is what lets the
// two routes into the filesystem stay two and not eleven:
//
//   relative  → always, under the sandbox root (what every row did before);
//   absolute  → only when the project granted `perm::files`, or when the user
//               picked this path (or a directory above it) in a dialog.
//
// An empty return means "no", and every row already treats it that way.
std::filesystem::path resolved(const std::string& rel)
{
    // The system stops reading at a zero byte and the checks below do not: to them
    // "..\0" is a name like any other, to the disk it is the parent directory.
    if (rel.find('\0') != std::string::npos) return {};
    const std::filesystem::path p(rel);
    if (!p.empty() && (p.is_absolute() || p.has_root_name() || p.has_root_directory()))
    {
        // A ".." is spent by lexically_normal before `under` compares, so a
        // granted "/home/me/docs" plus "/home/me/docs/../.ssh" does not resolve.
        if (perm::get().files || isGranted(p)) return p.lexically_normal();
        HE_LOG_THROTTLE(Config, Warning, 10.0,
                        "fs: '%s' is outside the project's sandbox. Either let the "
                        "user pick it in a file dialog, or turn on file access in "
                        "the project's settings.", rel.c_str());
        return {};
    }
    if (root().empty() || !validRel(rel)) return {};
    return std::filesystem::path(root()) / rel;
}
} // namespace
void setSandboxRoot(const std::string& absDir)
{
    if (absDir == root()) return;
    // Pending preferences are the OLD root's: write them there, not into the next.
    prefs::rootChanging();
    root() = absDir;
}
std::string sandboxRoot() { return root(); }
void grantPath(const std::string& absPath)
{
    if (absPath.empty()) return;
    const std::filesystem::path p = std::filesystem::path(absPath).lexically_normal();
    // A file grants its own path; a directory grants everything under it. Which
    // it is, is asked of the DISK and not of the string: a dialog's "save as"
    // names a file that does not exist yet, and treating that as a directory
    // would hand over the whole folder it sits in.
    std::error_code ec;
    const std::string s = p.string();
    for (const std::string& g : grants()) if (g == s) return;
    grants().push_back(s);
    HE_LOG_INFO(Config, "fs: granted '%s'%s", s.c_str(),
                std::filesystem::is_directory(p, ec) ? " (and everything under it)" : "");
}
const std::vector<std::string>& grantedPaths() { return grants(); }
void clearGrants() { grants().clear(); }
bool writeText(const std::string& rel, const std::string& text)
{
    const auto p = resolved(rel);
    if (p.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(text.data(), (std::streamsize)text.size());
    return f.good();
}
std::string readText(const std::string& rel)
{
    const auto p = resolved(rel);
    if (p.empty()) return {};
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::string out((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return out;
}
bool exists(const std::string& rel)
{
    const auto p = resolved(rel);
    std::error_code ec;
    return !p.empty() && std::filesystem::exists(p, ec);
}
bool remove(const std::string& rel)
{
    const auto p = resolved(rel);
    std::error_code ec;
    return !p.empty() && std::filesystem::is_regular_file(p, ec)
        && std::filesystem::remove(p, ec);
}
bool makeDir(const std::string& rel)
{
    const auto p = resolved(rel);
    std::error_code ec;
    return !p.empty() && (std::filesystem::create_directories(p, ec) ||
                          std::filesystem::is_directory(p, ec));
}

bool isDir(const std::string& path)
{
    const auto p = resolved(path);
    std::error_code ec;
    return !p.empty() && std::filesystem::is_directory(p, ec);
}

double size(const std::string& path)
{
    const auto p = resolved(path);
    std::error_code ec;
    if (p.empty() || !std::filesystem::is_regular_file(p, ec)) return -1.0;
    const auto n = std::filesystem::file_size(p, ec);
    return ec ? -1.0 : static_cast<double>(n);
}

double modified(const std::string& path)
{
    const auto p = resolved(path);
    std::error_code ec;
    if (p.empty()) return -1.0;
    const auto ft = std::filesystem::last_write_time(p, ec);
    if (ec) return -1.0;
    // Two clocks, converted by reading both at nearly the same instant. The
    // tidy C++20 route (file_clock::to_sys) is not equally present across the
    // three standard libraries this ships against, and a header that fails to
    // compile on the CI I cannot run is a worse trade than a conversion whose
    // error is the microseconds between these two calls.
    const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ft - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    return std::chrono::duration<double>(sys.time_since_epoch()).count();
}

std::vector<std::string> list(const std::string& dir)
{
    std::vector<std::string> out;
    // "" is the sandbox root itself. validRel refuses an empty string for every
    // other row, and rightly — there it would name the root DIRECTORY as a file
    // to read or delete. But "what is at the top of my sandbox" is an ordinary
    // question with no other spelling, so this row answers it and only this one.
    const auto p = dir.empty() ? std::filesystem::path(root()) : resolved(dir);
    std::error_code ec;
    if (p.empty() || !std::filesystem::is_directory(p, ec)) return out;
    // skip_permission_denied so one unreadable child does not turn the whole
    // listing into nothing — the caller asked what is in the folder, and "most
    // of it" is a better answer than "an error".
    for (std::filesystem::directory_iterator it(
             p, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
        out.push_back(it->path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}

bool rename(const std::string& from, const std::string& to)
{
    const auto a = resolved(from), b = resolved(to);
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    std::filesystem::rename(a, b, ec);
    return !ec;
}

bool copy(const std::string& from, const std::string& to)
{
    const auto a = resolved(from), b = resolved(to);
    std::error_code ec;
    if (a.empty() || b.empty() || !std::filesystem::is_regular_file(a, ec)) return false;
    // Never overwrite. This is the one row here that can destroy a file the
    // caller did not name, and skip_existing turning that into a plain false is
    // cheaper to debug than a lost document.
    if (std::filesystem::exists(b, ec)) return false;
    std::filesystem::create_directories(b.parent_path(), ec);
    ec.clear();
    return std::filesystem::copy_file(
        a, b, std::filesystem::copy_options::skip_existing, ec) && !ec;
}

// ── Watching ─────────────────────────────────────────────────────────────────
namespace {
// What "unchanged" means here. Not the timestamp alone: several filesystems
// carry it at one-second resolution, which is exactly the poll interval, so a
// file written twice inside one second would look untouched. Existence, kind
// and size answer the cases the timestamp sleeps through.
struct WatchStamp
{
    bool      exists = false;
    bool      isDir  = false;
    uintmax_t size   = 0;
    int64_t   mtime  = 0;
    bool operator!=(const WatchStamp& o) const
    {
        return exists != o.exists || isDir != o.isDir || size != o.size || mtime != o.mtime;
    }
};

WatchStamp stampOf(const std::filesystem::path& p)
{
    WatchStamp s;
    std::error_code ec;
    const auto st = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::exists(st)) return s;
    s.exists = true;
    s.isDir  = std::filesystem::is_directory(st);
    if (std::filesystem::is_regular_file(st))
    {
        const auto n = std::filesystem::file_size(p, ec);
        if (!ec) s.size = n;
        ec.clear();
    }
    // The file clock's own ticks, never converted to wall time: this number is
    // only ever compared with the previous one, and `fs.modified` already owns
    // the conversion (and its rounding) for the callers who need a date.
    const auto ft = std::filesystem::last_write_time(p, ec);
    if (!ec) s.mtime = static_cast<int64_t>(ft.time_since_epoch().count());
    return s;
}

struct WatchEntry
{
    int                               handle = 0;
    std::string                       spelling;  // exactly what the caller typed
    std::filesystem::path             path;      // …and what it meant on disk
    WatchStamp                        self;
    std::map<std::string, WatchStamp> children;  // while `path` is a directory
    bool                              tooBig = false;  // see kMaxWatchEntries
};

std::vector<WatchEntry>&  watches()     { static std::vector<WatchEntry> w;  return w; }
std::deque<std::string>& changeQueue() { static std::deque<std::string> q; return q; }
int&    nextWatchHandle() { static int h = 0;      return h; }
double& watchAccum()      { static double a = 0.0; return a; }

// A child's name appended to the caller's spelling, so the event names the file
// the way `fs.list` and `fs.readText` would.
std::string joinSpelling(const std::string& base, const std::string& name)
{
    if (base.empty()) return name;
    const char last = base.back();
    return (last == '/' || last == '\\') ? base + name : base + "/" + name;
}

void queueChange(std::string p)
{
    auto& q = changeQueue();
    // One event per path per drain. A save that rewrites a file twice inside a
    // poll interval is one change to whoever asked, not two.
    for (const std::string& s : q) if (s == p) return;
    if (q.size() >= 256) q.pop_front();
    q.push_back(std::move(p));
}

// False when the directory holds more entries than kMaxWatchEntries — the
// caller then degrades instead of comparing a list that costs more every second
// than the answer is worth.
bool readChildren(const std::filesystem::path& dir, std::map<std::string, WatchStamp>& out)
{
    out.clear();
    std::error_code ec;
    size_t n = 0;
    for (std::filesystem::directory_iterator it(
             dir, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec))
    {
        if (++n > kMaxWatchEntries) { out.clear(); return false; }
        WatchStamp s = stampOf(it->path());
        // A child DIRECTORY is watched for its coming and going, never for its
        // timestamp. That stamp moves when something is created inside it, on
        // some filesystems and not on others — so honouring it would make "one
        // level deep" mean one thing on Linux and another on Windows, and would
        // report a subfolder for a change the caller was told it would not hear
        // about.
        if (s.isDir) { s.size = 0; s.mtime = 0; }
        out.emplace(it->path().filename().string(), s);
    }
    return true;
}
} // namespace

int watch(const std::string& path)
{
    // "" is the sandbox root, exactly as in `list` and for the same reason:
    // "tell me when anything at the top of my sandbox moves" has no second
    // spelling, and validRel rightly refuses the empty string everywhere else.
    const auto p = path.empty() ? std::filesystem::path(root()) : resolved(path);
    if (p.empty()) return 0;
    if (static_cast<int>(watches().size()) >= kMaxWatches)
    {
        HE_LOG_WARN(Config, "fs.watch: already watching %d paths, refusing '%s'.",
                    kMaxWatches, path.c_str());
        return 0;
    }
    // The same path twice is two watches with two handles, deliberately: one
    // caller's unwatch must not switch off another's. The queue's per-path
    // dedupe is what keeps that from doubling the events.
    WatchEntry w;
    w.handle   = ++nextWatchHandle();
    w.spelling = path;
    w.path     = p;
    // Seeded now, so the first poll reports what happened AFTER the watch began
    // and not the state the file was already in.
    w.self     = stampOf(p);
    if (w.self.isDir) w.tooBig = !readChildren(p, w.children);
    watches().push_back(std::move(w));
    return watches().back().handle;
}

void unwatch(int handle)
{
    auto& w = watches();
    for (size_t i = 0; i < w.size(); ++i)
        if (w[i].handle == handle) { w.erase(w.begin() + static_cast<ptrdiff_t>(i)); return; }
}

void clearWatches() { watches().clear(); changeQueue().clear(); watchAccum() = 0.0; }

bool takeChange(std::string& path)
{
    auto& q = changeQueue();
    if (q.empty()) return false;
    path = std::move(q.front());
    q.pop_front();
    return true;
}

void pollWatches(double dtSeconds)
{
    if (watches().empty()) return;
    watchAccum() += dtSeconds > 0.0 ? dtSeconds : 0.0;
    if (watchAccum() < kWatchIntervalSeconds) return;
    watchAccum() = 0.0;

    for (WatchEntry& w : watches())
    {
        const WatchStamp now = stampOf(w.path);
        const bool selfChanged = now != w.self;
        const bool wasDir      = w.self.isDir;
        w.self = now;

        if (!now.isDir)
        {
            // A file, or a directory that has just stopped being one. Either way
            // its children are no longer anybody's business, and the one event
            // is about the path itself — reporting every vanished child of a
            // deleted folder would bury the fact that the folder is gone.
            w.children.clear();
            w.tooBig = false;
            if (selfChanged) queueChange(w.spelling);
            continue;
        }

        std::map<std::string, WatchStamp> fresh;
        if (!readChildren(w.path, fresh))
        {
            if (!w.tooBig)
                HE_LOG_WARN(Config, "fs.watch: '%s' holds more than %zu entries — reporting "
                                    "the directory itself instead of its children.",
                            w.spelling.c_str(), kMaxWatchEntries);
            w.tooBig = true;
            w.children.clear();
            // The directory's own timestamp still moves when a child comes or
            // goes, so this degradation still answers "something in there".
            if (selfChanged) queueChange(w.spelling);
            continue;
        }
        if (w.tooBig)  // it shrank back under the cap: reseed, report nothing
        {
            w.tooBig = false;
            w.children.swap(fresh);
            continue;
        }
        // The directory itself is only reported when it APPEARED (it was not a
        // directory a moment ago). Its timestamp moves whenever a child does,
        // and reporting both would fire twice for one save.
        if (selfChanged && !wasDir) queueChange(w.spelling);
        for (const auto& [name, st] : fresh)
        {
            const auto it = w.children.find(name);
            if (it == w.children.end() || it->second != st)
                queueChange(joinSpelling(w.spelling, name));
        }
        for (const auto& [name, st] : w.children)
        {
            (void)st;
            if (fresh.find(name) == fresh.end()) queueChange(joinSpelling(w.spelling, name));
        }
        w.children.swap(fresh);
    }
}
} // namespace fs

// ── Running another program ──────────────────────────────────────────────────
namespace process {
RunResult run(Ctx&, const std::string& exe, const std::vector<std::string>& args,
              double timeoutSeconds)
{
    RunResult r;
    if (!perm::allowed(perm::get().processes, "Platform.Process.run")) return r;
    if (exe.empty()) return r;

    HE::Proc::Options o;
    o.exe  = exe;
    o.args = args;
    // A graph node that never returns freezes the frame it was called on, so a
    // zero here is NOT "wait forever" the way HE::Proc reads it — it is the
    // default, thirty seconds. A script that really means forever has no way to
    // say so, which is the correct thing for a synchronous row on the UI thread.
    o.timeoutMs = static_cast<std::uint32_t>(
        (timeoutSeconds > 0.0 ? timeoutSeconds : 30.0) * 1000.0);

    const HE::Proc::Result res = HE::Proc::run(o);
    r.ok       = res.ok();
    r.exitCode = res.exitCode;
    r.out      = res.out;
    r.err      = res.err;
    if (res.launchFailed)
        HE_LOG_WARN(Config, "Platform.Process.run: could not start '%s' — is it installed and on PATH?",
                    exe.c_str());
    else if (res.timedOut)
        HE_LOG_WARN(Config, "Platform.Process.run: '%s' was killed after %.0f s", exe.c_str(),
                    timeoutSeconds > 0.0 ? timeoutSeconds : 30.0);
    return r;
}

bool openUrl(Ctx&, const std::string& url)
{
    if (!perm::allowed(perm::get().processes, "Platform.Process.openUrl")) return false;
    if (url.empty()) return false;
    // SDL's own opener rather than a shelled-out "open"/"xdg-open"/"start": it is
    // the one that already knows what this platform does, and it is not a shell,
    // so a URL with a quote in it is a URL and not an injection.
    if (SDL_OpenURL(url.c_str())) return true;
    HE_LOG_WARN(Config, "Platform.Process.openUrl: %s", SDL_GetError());
    return false;
}

std::string which(Ctx&, const std::string& exe)
{
    // Deliberately NOT gated: asking whether a tool is installed runs nothing.
    // A script that has to say "you need git for this" should be able to, in a
    // project that has not been given permission to run it — that is the message
    // the person needs in order to decide whether to grant it.
    if (exe.empty()) return {};
    const auto p = HE::Proc::which(exe);
    return p ? p->string() : std::string();
}
} // namespace process

// ── HTTP ─────────────────────────────────────────────────────────────────────
namespace http {
namespace {

struct Pending
{
    int         ticket = 0;
    std::string url, method, contentType, body;
};

struct Finished
{
    bool        ok = false;
    int         status = 0;
    std::string body, error;
};

// ONE worker, started on the first request and joined at shutdown. Not a thread
// per request: libcurl's implicit global init is not thread-safe, and a detached
// thread outliving these statics would write into freed memory on the way out.
// One queue, one thread, and shutdown has exactly one thing to wait for.
std::mutex                     g_mtx;
std::condition_variable        g_cv;
std::deque<Pending>            g_queue;        // waiting to go out
std::map<int, Finished>        g_done;         // answered, waiting to be read
std::deque<int>                g_doneOrder;    // eviction order, oldest first
std::deque<int>                g_delivery;     // finished, not yet handed to the frame
std::thread                    g_worker;
bool                           g_stop = false;
bool                           g_running = false;
int                            g_nextTicket = 1;

// How many answers are kept. A response nobody reads is a leak with a slow
// fuse, and an application that fires a request per second would find it.
constexpr std::size_t kMaxKept = 32;
// Shorter than HttpsClient's own 10 s default because shutdown waits for the
// request in flight: five seconds of "closing…" is a long time already.
constexpr int kTimeoutMs = 5000;

void workerLoop()
{
    for (;;)
    {
        Pending job;
        {
            std::unique_lock<std::mutex> lk(g_mtx);
            g_cv.wait(lk, [] { return g_stop || !g_queue.empty(); });
            // Stop wins over a full queue: what is still waiting was never sent,
            // and answering it during teardown helps nobody.
            if (g_stop) return;
            job = g_queue.front();
            g_queue.pop_front();
        }

        const std::vector<std::string> headers =
            job.method == "POST" ? std::vector<std::string>{ "Content-Type: " + job.contentType }
                                 : std::vector<std::string>{};
        const HE::Net::HttpsResponse r =
            HE::Net::httpsRequest(job.url, job.method, headers, job.body, kTimeoutMs);

        std::lock_guard<std::mutex> lk(g_mtx);
        Finished f;
        f.ok     = r.ok;
        f.status = r.statusCode;
        f.body   = r.body;
        f.error  = r.error;
        g_done[job.ticket] = std::move(f);
        g_doneOrder.push_back(job.ticket);
        while (g_doneOrder.size() > kMaxKept)
        {
            g_done.erase(g_doneOrder.front());
            g_doneOrder.pop_front();
        }
        g_delivery.push_back(job.ticket);
    }
}

// Queue a request and answer with its ticket. 0 = it never started, and the
// caller has already been told why.
int start(const char* row, const std::string& url, const std::string& method,
          const std::string& contentType, const std::string& body)
{
    if (!perm::allowed(perm::get().network, row)) return 0;
    if (url.empty())
    {
        HE_LOG_WARN(Script, "%s: no URL — ignored", row);
        return 0;
    }
    if (!HE::Net::httpsAvailable())
    {
        // Worth its own message: on a Linux built without libcurl EVERY request
        // fails, and "the network is broken" is the wrong thing to conclude.
        HE_LOG_WARN(Net, "%s: this build has no HTTP backend (%s)", row,
                    HE::Net::httpsBackendName());
        return 0;
    }

    std::lock_guard<std::mutex> lk(g_mtx);
    if (!g_running)
    {
        g_stop = false;
        g_worker = std::thread(workerLoop);
        g_running = true;
    }
    const int ticket = g_nextTicket++;
    g_queue.push_back({ ticket, url, method, contentType, body });
    g_cv.notify_one();
    return ticket;
}

// The answer for a ticket, or nullptr while it is in flight, unknown, forgotten
// or evicted. All four are the same answer on purpose: a caller cannot act
// differently on them, and pretending otherwise would invite it to try.
const Finished* look(int ticket)
{
    const auto it = g_done.find(ticket);
    return it == g_done.end() ? nullptr : &it->second;
}

} // namespace

int get(Ctx&, const std::string& url)
{ return start("Net.Http.get", url, "GET", {}, {}); }

int post(Ctx&, const std::string& url, const std::string& contentType,
         const std::string& body)
{
    return start("Net.Http.post", url, "POST",
                 contentType.empty() ? std::string("application/json") : contentType, body);
}

bool done(Ctx&, int ticket)
{ std::lock_guard<std::mutex> lk(g_mtx); return look(ticket) != nullptr; }

bool ok(Ctx&, int ticket)
{ std::lock_guard<std::mutex> lk(g_mtx); const Finished* f = look(ticket); return f && f->ok; }

int status(Ctx&, int ticket)
{ std::lock_guard<std::mutex> lk(g_mtx); const Finished* f = look(ticket); return f ? f->status : 0; }

std::string body(Ctx&, int ticket)
{ std::lock_guard<std::mutex> lk(g_mtx); const Finished* f = look(ticket); return f ? f->body : std::string(); }

std::string error(Ctx&, int ticket)
{ std::lock_guard<std::mutex> lk(g_mtx); const Finished* f = look(ticket); return f ? f->error : std::string(); }

void forget(Ctx&, int ticket)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_done.erase(ticket) == 0) return;
    for (auto it = g_doneOrder.begin(); it != g_doneOrder.end(); ++it)
        if (*it == ticket) { g_doneOrder.erase(it); break; }
}

bool available(Ctx&) { return HE::Net::httpsAvailable(); }

bool takeFinished(int& ticket)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_delivery.empty()) return false;
    ticket = g_delivery.front();
    g_delivery.pop_front();
    return true;
}

void shutdown()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (!g_running) return;
        g_stop = true;
        g_running = false;
        worker.swap(g_worker);
    }
    // Notified and joined OUTSIDE the lock: the worker takes it the moment it
    // wakes, and joining while holding it is the deadlock that writes itself.
    g_cv.notify_all();
    if (worker.joinable()) worker.join();

    std::lock_guard<std::mutex> lk(g_mtx);
    g_queue.clear();
    g_delivery.clear();
    g_done.clear();
    g_doneOrder.clear();
}

} // namespace http

// ── Anti-cheat ───────────────────────────────────────────────────────────────
// Thin over AntiCheatHost: the object holds the session, the policy and the
// pending responses; these rows only translate the pin types. A null host is
// anti-cheat OFF — the readers answer zero/empty and the exec rows do nothing —
// except `check`, which answers true (see the header for why).
namespace anticheat {
namespace {
HE::AntiCheat::AntiCheatHost* host(Ctx& c) { return c.antiCheat; }
HE::Net::ConnectionId conn(int player)
{ return player > 0 ? static_cast<HE::Net::ConnectionId>(player) : HE::Net::kInvalidConnection; }
} // namespace

bool check(Ctx& c, const std::string& rule, float value, int player)
{
    // TRUE without a host. Every other row's neutral answer is "nothing"; this
    // one's is "passes", because a check the engine cannot make must never
    // block the game (plan §4.3) — a client, or a session with anti-cheat off,
    // still has to apply the damage.
    HE::AntiCheat::AntiCheatHost* h = host(c);
    return h ? h->check(rule, value, conn(player)) : true;
}

void expectDisplacement(Ctx& c, int entity, float maxDistance)
{
    if (HE::AntiCheat::AntiCheatHost* h = host(c))
        h->expectDisplacement(entity > 0 ? static_cast<std::uint32_t>(entity) : 0u, maxDistance);
}

void report(Ctx& c, int player, const std::string& rule, float weight, const std::string& detail)
{
    if (HE::AntiCheat::AntiCheatHost* h = host(c)) h->report(conn(player), rule, weight, detail);
}

void setPlayerLabel(Ctx& c, int player, const std::string& label)
{
    if (HE::AntiCheat::AntiCheatHost* h = host(c)) h->setPlayerLabel(conn(player), label);
}

void respond(Ctx& c, int reportId, int response)
{
    if (HE::AntiCheat::AntiCheatHost* h = host(c))
        h->respond(reportId, response < 0 ? 0u : static_cast<std::uint32_t>(response));
}

void kick(Ctx& c, int player, int reasonCode)
{
    if (HE::AntiCheat::AntiCheatHost* h = host(c)) h->kick(conn(player), reasonCode);
}

int reportLevel(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportLevel(reportId) : 0; }
std::string reportRule(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportRule(reportId) : std::string(); }
int reportPlayer(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportPlayer(reportId) : 0; }
int reportEntity(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportEntity(reportId) : 0; }
float reportScore(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportScore(reportId) : 0.0f; }
std::string reportDetail(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportDetail(reportId) : std::string(); }
int reportReason(Ctx& c, int reportId)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->reportReason(reportId) : 0; }
float playerScore(Ctx& c, int player)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h ? h->playerScore(conn(player)) : 0.0f; }
bool isEnabled(Ctx& c)
{ HE::AntiCheat::AntiCheatHost* h = host(c); return h && h->isEnabled(); }
} // namespace anticheat

// ── Multiplayer ──────────────────────────────────────────────────────────────
namespace net {
namespace {
// The session, but ONLY when there is one running. `Ctx::net` is non-null for
// the whole life of the application — both hosts construct a session in OnInit
// and leave it idle until somebody hosts or joins — so a bare null check would
// answer "we are in a session" for every single-player game ever shipped.
NetGameSession* live(Ctx& c) { return (c.net && c.net->isActive()) ? c.net : nullptr; }
// The session including an idle one, for the rows that legitimately work
// outside a session: browsing the LAN, opening one, reading the last error.
NetGameSession* any(Ctx& c) { return c.net; }

HE::Net::Game::PlayerId pid(int player)
{ return player > 0 ? static_cast<HE::Net::Game::PlayerId>(player) : HE::Net::Game::kNoPlayer; }

// The shared half of every join row, so the two of them cannot drift on what an
// unnamed player is called.
NetGameSession::JoinOptions joinOptions(const NetGameSession& s, const std::string& code,
                                        const std::string& displayName)
{
    // From the project's Multiplayer page (plan §8.4), so a script that joins
    // gets the same tick rate and prediction bounds as the editor's Play as
    // Host and a `--join` on a command line.
    NetGameSession::JoinOptions o = s.defaultJoinOptions();
    o.displayName = displayName.empty() ? std::string("Player") : displayName;
    o.joinCode    = code;
    return o;
}
} // namespace

void setUseRelay(Ctx& c, bool use) { if (NetGameSession* s = any(c)) s->setUseRelay(use); }

bool host(Ctx& c, int port, const std::string& displayName, const std::string& joinCode)
{
    NetGameSession* s = any(c);
    if (!s) return false;
    // The page's numbers first; a port named in the call wins over the default,
    // and a 0 leaves the project's own (which may itself be 0: "let the OS pick").
    NetGameSession::HostOptions o = s->defaultHostOptions();
    if (port > 0 && port < 65536) o.port = static_cast<std::uint16_t>(port);
    o.displayName = displayName.empty() ? std::string("Host") : displayName;
    o.joinCode    = joinCode;
    return s->host(o);
}

bool joinDirect(Ctx& c, const std::string& address, int port, const std::string& code,
                const std::string& displayName)
{
    NetGameSession* s = any(c);
    if (!s || port <= 0 || port >= 65536) return false;
    return s->joinDirect(address, static_cast<std::uint16_t>(port),
                         joinOptions(*s, code, displayName));
}

bool joinLan(Ctx& c, int index, const std::string& code, const std::string& displayName)
{
    NetGameSession* s = any(c);
    if (!s || index < 0) return false;
    return s->joinLan(static_cast<std::size_t>(index), joinOptions(*s, code, displayName));
}

void leave(Ctx& c) { if (NetGameSession* s = any(c)) s->leave(); }

int status(Ctx& c)
{
    NetGameSession* s = any(c);
    return s ? static_cast<int>(s->status()) : 0;   // no session at all reads as Idle
}

std::string lastError(Ctx& c)
{ NetGameSession* s = any(c); return s ? s->lastError() : std::string(); }

std::string sessionId(Ctx& c)
{ NetGameSession* s = live(c); return s ? s->sessionId() : std::string(); }

std::string joinCode(Ctx& c)
{
    NetGameSession* s = live(c);
    // The host's secret and nobody else's. A client HOLDS the code it joined
    // with, so returning it here would let a client's own UI hand out seats to
    // a session it does not own.
    return (s && s->isAuthority()) ? s->joinCode() : std::string();
}

void refreshLan(Ctx& c) { if (NetGameSession* s = any(c)) s->refreshLan(); }

int lanSessionCount(Ctx& c)
{ NetGameSession* s = any(c); return s ? static_cast<int>(s->lanSessions().size()) : 0; }

std::string lanSessionName(Ctx& c, int index)
{
    NetGameSession* s = any(c);
    if (!s || index < 0) return {};
    const auto& found = s->lanSessions();
    if (static_cast<std::size_t>(index) >= found.size()) return {};
    return found[static_cast<std::size_t>(index)].hostName;
}

int lanSessionPlayers(Ctx& c, int index)
{
    NetGameSession* s = any(c);
    if (!s || index < 0) return 0;
    const auto& found = s->lanSessions();
    if (static_cast<std::size_t>(index) >= found.size()) return 0;
    return static_cast<int>(found[static_cast<std::size_t>(index)].participants);
}

bool isAuthority(Ctx& c)
{
    NetGameSession* s = live(c);
    // TRUE with no session, and this is the one inverted default in the group:
    // a single-player game is its own authority. See the header.
    return s ? s->isAuthority() : true;
}

bool isClient(Ctx& c)
{ NetGameSession* s = live(c); return s && s->isClient(); }

int localPlayer(Ctx& c)
{
    NetGameSession* s = live(c);
    // 1 offline, for isAuthority's reason: alone, you are player one.
    if (!s) return static_cast<int>(HE::Net::Game::kHostPlayer);
    return static_cast<int>(s->localPlayer());
}

int playerCount(Ctx& c)
{
    NetGameSession* s = live(c);
    // 1 offline: there is a player, and it is you.
    return s ? static_cast<int>(s->roster().size()) : 1;
}

int playerAt(Ctx& c, int index)
{
    NetGameSession* s = live(c);
    if (!s) return index == 0 ? static_cast<int>(HE::Net::Game::kHostPlayer) : 0;
    if (index < 0) return 0;
    const auto& players = s->roster().players();
    if (static_cast<std::size_t>(index) >= players.size()) return 0;
    return static_cast<int>(players[static_cast<std::size_t>(index)].id);
}

std::string playerName(Ctx& c, int player)
{
    NetGameSession* s = live(c);
    if (!s) return {};
    const auto* info = s->roster().find(pid(player));
    return info ? info->name : std::string();
}

float ping(Ctx& c, int player)
{ NetGameSession* s = live(c); return s ? s->pingMs(pid(player)) : 0.0f; }

void kick(Ctx& c, int player, int reasonCode)
{
    NetGameSession* s = live(c);
    if (!s || !s->isAuthority()) return;
    s->kick(pid(player), reasonCode);
}

int ownerOf(Ctx& c, int entity)
{
    if (!c.world || entity <= 0) return 0;
    const auto e = static_cast<entt::entity>(entity);
    if (!c.world->registry().valid(e)) return 0;
    const auto* nc = c.world->registry().try_get<NetworkComponent>(e);
    return nc ? static_cast<int>(nc->owner) : 0;
}

bool isLocallyControlled(Ctx& c, int entity)
{
    if (!c.world || entity <= 0) return false;
    const auto e = static_cast<entt::entity>(entity);
    if (!c.world->registry().valid(e)) return false;

    NetGameSession* s = live(c);
    // Offline every entity is ours to drive; there is nobody else.
    if (!s) return true;
    const auto* nc = c.world->registry().try_get<NetworkComponent>(e);
    // Not replicated at all = local by definition (a purely local effect).
    if (!nc || nc->netId == 0) return true;
    if (nc->owner == 0) return s->isAuthority();   // unowned: the authority drives it
    return nc->owner == s->localPlayer();
}

int localCharacter(Ctx& c)
{
    NetGameSession* s = live(c);
    if (!s) return 0;
    const auto e = static_cast<entt::entity>(s->localCharacter());
    return e == entt::null ? 0 : static_cast<int>(static_cast<std::uint32_t>(e));
}

// ── Replicated variables (plan §6.1) ────────────────────────────────────────
namespace {
// The entity, or entt::null. Shared by all sixteen rows below, so "entity 0" and
// "an id nothing answers to" mean one thing and not sixteen.
entt::entity varEntity(Ctx& c, int entity)
{
    if (!c.world || entity <= 0) return entt::null;
    const auto e = static_cast<entt::entity>(entity);
    return c.world->registry().valid(e) ? e : entt::null;
}

// The replicator, when a session is running. Null OFFLINE — which is the
// ordinary state, not an error: the three functions below then work directly on
// the component, so a graph behaves the same with and without a network.
PropertyReplicator* props(Ctx& c)
{
    NetGameSession* s = live(c);
    return s ? s->properties() : nullptr;
}

bool declareVar(Ctx& c, int entity, const std::string& name,
                const HorizonCode::Value& initial, bool notify)
{
    const entt::entity e = varEntity(c, entity);
    if (e == entt::null || name.empty()) return false;
    if (PropertyReplicator* p = props(c)) return p->declareVar(e, name, initial, notify);
    // Offline. The refusal the replicator would make for a Ref is made here
    // too, so a graph does not start working only to fail the day it is hosted.
    if (!HE::Net::Game::isReplicableType(initial.type)) return false;
    c.world->registry().get_or_emplace<ReplicatedVarsComponent>(e).declare(name, initial, notify);
    return true;
}

bool setVar(Ctx& c, int entity, const std::string& name, const HorizonCode::Value& v)
{
    const entt::entity e = varEntity(c, entity);
    if (e == entt::null || name.empty()) return false;
    if (PropertyReplicator* p = props(c)) return p->setVar(e, name, v);
    auto* rvc = c.world->registry().try_get<ReplicatedVarsComponent>(e);
    if (!rvc) return false;
    HorizonCode::Value* slot = rvc->find(name);
    // The declared type is the variable's, offline as in a session.
    if (!slot || slot->type != v.type) return false;
    *slot = v;
    return true;
}

// The value, or a type-zero of `t` when the name is not declared here.
HorizonCode::Value getVar(Ctx& c, int entity, const std::string& name, HorizonCode::PinType t)
{
    HorizonCode::Value zero;
    zero.type = t;
    const entt::entity e = varEntity(c, entity);
    if (e == entt::null || name.empty()) return zero;

    HorizonCode::Value out;
    if (PropertyReplicator* p = props(c))
    {
        if (!p->getVar(e, name, out)) return zero;
    }
    else
    {
        const auto* rvc = c.world->registry().try_get<ReplicatedVarsComponent>(e);
        const HorizonCode::Value* v = rvc ? rvc->find(name) : nullptr;
        if (!v) return zero;
        out = *v;
    }
    // A reader asking for a Bool must not be handed a String because somebody
    // declared the name with the wrong row. The zero is the honest answer; the
    // mismatch itself is caught at declaration time by whoever wrote the graph.
    return out.type == t && out.kind() == HorizonCode::ContainerKind::None ? out : zero;
}
} // namespace

bool declareVarBool(Ctx& c, int e, const std::string& n, bool v, bool notify)
{ return declareVar(c, e, n, HorizonCode::Value::ofBool(v), notify); }
bool declareVarInt(Ctx& c, int e, const std::string& n, int v, bool notify)
{ return declareVar(c, e, n, HorizonCode::Value::ofInt(v), notify); }
bool declareVarFloat(Ctx& c, int e, const std::string& n, float v, bool notify)
{ return declareVar(c, e, n, HorizonCode::Value::ofFloat(v), notify); }
bool declareVarString(Ctx& c, int e, const std::string& n, const std::string& v, bool notify)
{ return declareVar(c, e, n, HorizonCode::Value::ofString(v), notify); }
bool declareVarVec3(Ctx& c, int e, const std::string& n, const glm::vec3& v, bool notify)
{ return declareVar(c, e, n, HorizonCode::Value::ofVec3(v), notify); }

bool setVarBool(Ctx& c, int e, const std::string& n, bool v)
{ return setVar(c, e, n, HorizonCode::Value::ofBool(v)); }
bool setVarInt(Ctx& c, int e, const std::string& n, int v)
{ return setVar(c, e, n, HorizonCode::Value::ofInt(v)); }
bool setVarFloat(Ctx& c, int e, const std::string& n, float v)
{ return setVar(c, e, n, HorizonCode::Value::ofFloat(v)); }
bool setVarString(Ctx& c, int e, const std::string& n, const std::string& v)
{ return setVar(c, e, n, HorizonCode::Value::ofString(v)); }
bool setVarVec3(Ctx& c, int e, const std::string& n, const glm::vec3& v)
{ return setVar(c, e, n, HorizonCode::Value::ofVec3(v)); }

// ── Remote calls (plan §7) ───────────────────────────────────────────────────
namespace {
// Run the call HERE, on whatever HorizonCode class sits on the entity. This is
// the OFFLINE answer, and the answer on the side that is already the target.
//
// HorizonCode only, and that is the honest boundary rather than an oversight: a
// Lua or Python script that wants to call its own method offline writes
// `self:Open()` and needs nothing from the engine to do it. What genuinely
// cannot express a local call any other way is a GRAPH, and a graph is exactly
// what this reaches.
bool callHere(Ctx& c, int entity, const std::string& fn,
              const std::vector<HorizonCode::Value>& args)
{
    if (!c.runtime || !c.entities) return false;
    const entt::entity e = varEntity(c, entity);
    if (e == entt::null) return false;
    const HorizonCode::InstanceId inst = c.entities->instanceOf(e);
    if (!inst) return false;
    return c.runtime->callFunction(inst, fn, /*requirePublic*/ false, args);
}

RpcRouter* router(Ctx& c)
{
    NetGameSession* s = live(c);
    return s ? s->rpc() : nullptr;
}
} // namespace

bool callServer(Ctx& c, int entity, const std::string& fn,
                const std::vector<HorizonCode::Value>& args)
{
    if (fn.empty()) return false;
    RpcRouter* r = router(c);
    // OFFLINE, and on the host itself: the call runs here. A single-player game
    // is its own authority — the same decision net.isAuthority makes when it
    // answers true with no session (plan §7.1), followed through to its
    // conclusion, so a door built with CallServer works before anybody hosts.
    if (!r || (live(c) && live(c)->isAuthority())) return callHere(c, entity, fn, args);
    return r->callServer(varEntity(c, entity), fn, args);
}

bool callClient(Ctx& c, int player, int entity, const std::string& fn,
                const std::vector<HorizonCode::Value>& args)
{
    if (fn.empty()) return false;
    RpcRouter* r = router(c);
    if (!r) return callHere(c, entity, fn, args);   // offline: this IS the client
    NetGameSession* s = live(c);
    // The host addressing its own player, and a client addressing anybody: both
    // mean "here". A client never makes another machine run anything (§7.3).
    if (!s->isAuthority() || pid(player) == s->localPlayer())
        return callHere(c, entity, fn, args);
    return r->callClient(pid(player), varEntity(c, entity), fn, args);
}

bool callAllClients(Ctx& c, int entity, const std::string& fn,
                    const std::vector<HorizonCode::Value>& args)
{
    if (fn.empty()) return false;
    RpcRouter* r = router(c);
    NetGameSession* s = live(c);
    // Sent AND run here, when there is anybody to send to: a multicast reaches
    // every machine and the host is one of them.
    if (r && s && s->isAuthority()) r->callAllClients(varEntity(c, entity), fn, args);
    return callHere(c, entity, fn, args);
}

bool allowAnyClient(Ctx& c, int entity, const std::string& fn)
{
    RpcRouter* r = router(c);
    if (!r || fn.empty()) return false;
    r->allowAnyClient(varEntity(c, entity), fn);
    return true;
}

int rpcSender(Ctx& c)
{
    RpcRouter* r = router(c);
    return r ? static_cast<int>(r->rpcSender()) : 0;
}

bool getVarBool(Ctx& c, int e, const std::string& n)
{ return getVar(c, e, n, HorizonCode::PinType::Bool).b; }
int getVarInt(Ctx& c, int e, const std::string& n)
{ return getVar(c, e, n, HorizonCode::PinType::Int).i; }
float getVarFloat(Ctx& c, int e, const std::string& n)
{ return getVar(c, e, n, HorizonCode::PinType::Float).f; }
std::string getVarString(Ctx& c, int e, const std::string& n)
{ return getVar(c, e, n, HorizonCode::PinType::String).s; }
glm::vec3 getVarVec3(Ctx& c, int e, const std::string& n)
{ return getVar(c, e, n, HorizonCode::PinType::Vec3).v3; }

bool hasVar(Ctx& c, int entity, const std::string& name)
{
    const entt::entity e = varEntity(c, entity);
    if (e == entt::null || name.empty()) return false;
    if (PropertyReplicator* p = props(c)) return p->hasVar(e, name);
    const auto* rvc = c.world->registry().try_get<ReplicatedVarsComponent>(e);
    return rvc && rvc->find(name) != nullptr;
}

bool declareVarValue(Ctx& c, int entity, const std::string& name,
                     const HorizonCode::Value& initial, bool notify)
{
    if (initial.kind() != HorizonCode::ContainerKind::None) return false;
    return declareVar(c, entity, name, initial, notify);
}

HorizonCode::Value varValue(Ctx& c, int entity, const std::string& name)
{
    // "Not declared" is an Exec value: no type a variable can have.
    HorizonCode::Value none;
    none.type = HorizonCode::PinType::Exec;
    const entt::entity e = varEntity(c, entity);
    HorizonCode::Value out;
    if (e == entt::null || name.empty()) return none;
    if (PropertyReplicator* p = props(c)) return p->getVar(e, name, out) ? out : none;
    const auto* rvc = c.world->registry().try_get<ReplicatedVarsComponent>(e);
    const HorizonCode::Value* v = rvc ? rvc->find(name) : nullptr;
    return v ? *v : none;
}

bool setVarValue(Ctx& c, int entity, const std::string& name, HorizonCode::Value v)
{
    using P = HorizonCode::PinType;
    // A script's number has no declared type: it takes the variable's.
    const HorizonCode::Value cur = varValue(c, entity, name);
    if (cur.type == P::Float && v.type == P::Int)      v = HorizonCode::Value::ofFloat(static_cast<float>(v.i));
    else if (cur.type == P::Int && v.type == P::Float) v = HorizonCode::Value::ofInt(static_cast<int>(v.f));
    return setVar(c, entity, name, v);
}

std::uint32_t playerHandle(Ctx& c, int roster)
{
    if (roster <= 0) return 0u;
    if (roster == localPlayer(c))
        if (const std::uint32_t local = player::controllerAt(0)) return local;
    return remotePlayerHandle(static_cast<std::uint32_t>(roster));
}

int rosterOf(Ctx& c, std::uint32_t p)
{
    if (p == 0u) return 0;
    if (p & kRemotePlayerTag) return static_cast<int>(p & ~kRemotePlayerTag);
    // Every local Player is this machine; the session knows it by one roster id.
    for (int i = 0, n = player::localPlayerCount(); i < n; ++i)
        if (player::controllerAt(i) == p) return localPlayer(c);
    return 0;
}

int connectionOf(Ctx& c, int roster)
{
    NetGameSession* s = live(c);
    const auto* info = s ? s->roster().find(pid(roster)) : nullptr;
    return info ? static_cast<int>(info->conn) : 0;
}

int rosterOfConnection(Ctx& c, int connection)
{
    NetGameSession* s = live(c);
    if (!s || connection <= 0) return 0;
    const auto* info = s->roster().findByConnection(static_cast<HE::Net::ConnectionId>(connection));
    return info ? static_cast<int>(info->id) : 0;
}

int netIdOf(Ctx& c, int entity)
{
    if (!c.world || entity <= 0) return 0;
    const auto e = static_cast<entt::entity>(entity);
    if (!c.world->registry().valid(e)) return 0;
    const auto* nc = c.world->registry().try_get<NetworkComponent>(e);
    return nc ? static_cast<int>(nc->netId) : 0;
}

int entityOfNetId(Ctx& c, int netId)
{
    if (!c.world || netId <= 0) return 0;
    for (auto [e, nc] : c.world->registry().view<NetworkComponent>().each())
        if (nc.netId == static_cast<std::uint32_t>(netId)) return static_cast<int>(e);
    return 0;
}
} // namespace net

// ── HorizonCode variables from outside a graph (plan §4.5) ───────────────────
namespace hc {
uint32_t sourceEntity(const HorizonCode::Runtime& rt, uint32_t owner)
{
    if (owner == 0 || owner == rt.gameInstance()) return 0;
    return rt.ownedEntity(owner);
}

uint64_t subscriberToken(Ctx& c, uint32_t objectRef, uint32_t entity)
{
    // An entity names its script, class or not. No subscriber, no token: the
    // root is never a script's entity, and a token for it would be one nobody
    // can ever hear.
    if (entity != 0) return scriptToken(entity);
    if (objectRef == 0 || !c.runtime) return 0;
    if (const HorizonCode::CompiledInstance* ci = c.runtime->compiledOf(objectRef); ci && ci->nativeObject())
        return instanceToken(objectRef);
    const uint32_t owner = c.runtime->ownedEntity(objectRef);
    return owner != 0 ? scriptToken(owner) : 0;
}

bool watchToken(Ctx& c, uint32_t instance, const std::string& variable, uint64_t token)
{
    return c.runtime && instance != 0 && token != 0 && !variable.empty() &&
           c.runtime->watch(instance, variable, token);
}
void unwatchToken(Ctx& c, uint32_t instance, const std::string& variable, uint64_t token)
{
    if (c.runtime && instance != 0 && token != 0) c.runtime->unwatch(instance, variable, token);
}
std::string valueJson(Ctx& c, uint32_t instance, const std::string& variable)
{
    Value v;
    if (!c.runtime || !instance || !c.runtime->getPublicVariable(instance, variable, v)) return {};
    return save::valueToJson(v).dump();
}
} // namespace hc

// ── Printing ─────────────────────────────────────────────────────────────────
namespace print {
namespace {
// A4 in points, and the numbers a page of text is laid out with. Courier at 10
// with 12 of leading gives 80 columns and 60 rows on a 2 cm margin, which is a
// page of text as everyone has always known it.
constexpr float kPageW   = 595.0f;
constexpr float kPageH   = 842.0f;
constexpr float kMargin  = 56.0f;
constexpr float kFontPt  = 10.0f;
constexpr float kLeading = 12.0f;
// Courier is 0.6 em wide, every glyph — the whole reason it is the font here.
constexpr int   kCols = static_cast<int>((kPageW - 2 * kMargin) / (kFontPt * 0.6f));
constexpr int   kRows = static_cast<int>((kPageH - 2 * kMargin) / kLeading);

// UTF-8 in, WinAnsi out, as a PDF literal string. Three things happen here:
// the two delimiters and the backslash are escaped, a byte the encoding shares
// with Latin-1 is written as an octal escape (so the file stays 7-bit and no
// editor re-encodes it), and anything else becomes '?'.
//
// '?' rather than dropping it: a missing character is a word that quietly
// changed, a '?' is a word that visibly did not survive the encoding.
std::string pdfString(const std::string& utf8)
{
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); )
    {
        const unsigned char b = static_cast<unsigned char>(utf8[i]);
        if (b < 0x80)
        {
            if (b == '(' || b == ')' || b == '\\') { out += '\\'; out += static_cast<char>(b); }
            else if (b >= 0x20 && b < 0x7F)        { out += static_cast<char>(b); }
            else                                    { out += '?'; }   // control bytes
            ++i;
            continue;
        }
        // A multi-byte sequence. Only its CODE POINT matters, and only the
        // Latin-1 range of it survives — WinAnsi and Latin-1 agree from A0 up.
        uint32_t cp = 0;
        size_t   len = 1;
        if      ((b & 0xE0) == 0xC0) { cp = b & 0x1Fu; len = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0Fu; len = 3; }
        else if ((b & 0xF8) == 0xF0) { cp = b & 0x07u; len = 4; }
        else                         { out += '?'; ++i; continue; }
        if (i + len > utf8.size()) { out += '?'; break; }
        bool ok = true;
        for (size_t k = 1; k < len; ++k)
        {
            const unsigned char n = static_cast<unsigned char>(utf8[i + k]);
            if ((n & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (n & 0x3Fu);
        }
        if (ok && cp >= 0xA0 && cp <= 0xFF)
        {
            char esc[8];
            std::snprintf(esc, sizeof(esc), "\\%03o", static_cast<unsigned>(cp));
            out += esc;
        }
        else
            out += '?';
        i += ok ? len : 1;
    }
    return out;
}

// The text as the rows it will be printed as: '\n' always breaks, and a line
// longer than the page breaks at the last space that fits (or inside the word,
// when there is no space to break at — a run that overflowed the margin would
// simply be lost off the edge of the paper).
std::vector<std::string> layoutRows(const std::string& text)
{
    std::vector<std::string> rows;
    std::string line;
    auto flush = [&](std::string s)
    {
        // Measured in CHARACTERS, which for Courier is the same thing as points.
        while (static_cast<int>(s.size()) > kCols)
        {
            size_t at = s.rfind(' ', static_cast<size_t>(kCols));
            if (at == std::string::npos || at == 0) at = static_cast<size_t>(kCols);
            rows.push_back(s.substr(0, at));
            // The space the break ate does not start the next row.
            s.erase(0, at < s.size() && s[at] == ' ' ? at + 1 : at);
        }
        rows.push_back(std::move(s));
    };
    for (char ch : text)
    {
        if (ch == '\n')      { flush(line); line.clear(); }
        else if (ch != '\r') { line += ch; }
    }
    flush(line);
    return rows;
}
} // namespace

bool toPdf(Ctx&, const std::string& path, const std::string& text, const std::string& title)
{
    if (!perm::allowed(perm::get().files, "Platform.Printing.toPdf")) return false;
    const std::filesystem::path p = fs::resolved(path);
    if (p.empty()) return false;

    const std::vector<std::string> rows = layoutRows(text);
    const int pages = std::max(1, (static_cast<int>(rows.size()) + kRows - 1) / kRows);

    // Object numbering, fixed up front so the references can be written as the
    // objects are: 1 catalog, 2 pages, 3 font, then a page and a content stream
    // each, and the document info last.
    const int firstPageObj = 4;
    const int infoObj      = firstPageObj + pages * 2;

    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offsets(static_cast<size_t>(infoObj) + 1, 0);
    auto begin = [&](int n) { offsets[static_cast<size_t>(n)] = out.size();
                              out += std::to_string(n) + " 0 obj\n"; };
    auto end   = [&]()      { out += "endobj\n"; };

    begin(1);
    out += "<< /Type /Catalog /Pages 2 0 R >>\n";
    end();

    begin(2);
    out += "<< /Type /Pages /Count " + std::to_string(pages) + " /Kids [";
    for (int i = 0; i < pages; ++i)
        out += " " + std::to_string(firstPageObj + i * 2) + " 0 R";
    out += " ] >>\n";
    end();

    begin(3);
    // Base-14: no font file to embed and no licence to think about, which is the
    // other half of why this is Courier.
    out += "<< /Type /Font /Subtype /Type1 /BaseFont /Courier "
           "/Encoding /WinAnsiEncoding >>\n";
    end();

    for (int pg = 0; pg < pages; ++pg)
    {
        const int pageObj = firstPageObj + pg * 2;
        const int contObj = pageObj + 1;
        begin(pageObj);
        out += "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " +
               std::to_string(static_cast<int>(kPageW)) + " " +
               std::to_string(static_cast<int>(kPageH)) + "]"
               " /Resources << /Font << /F1 3 0 R >> >> /Contents " +
               std::to_string(contObj) + " 0 R >>\n";
        end();

        std::string body = "BT\n/F1 " + std::to_string(static_cast<int>(kFontPt)) + " Tf\n" +
                           std::to_string(static_cast<int>(kLeading)) + " TL\n" +
                           std::to_string(static_cast<int>(kMargin)) + " " +
                           std::to_string(static_cast<int>(kPageH - kMargin - kFontPt)) + " Td\n";
        for (int r = 0; r < kRows; ++r)
        {
            const size_t idx = static_cast<size_t>(pg) * kRows + static_cast<size_t>(r);
            if (idx >= rows.size()) break;
            body += "(" + pdfString(rows[idx]) + ") Tj\nT*\n";
        }
        body += "ET\n";

        begin(contObj);
        out += "<< /Length " + std::to_string(body.size()) + " >>\nstream\n";
        out += body;
        out += "endstream\n";
        end();
    }

    begin(infoObj);
    out += "<< /Producer (Horizon Engine)";
    if (!title.empty()) out += " /Title (" + pdfString(title) + ")";
    out += " >>\n";
    end();

    // The cross-reference table. Byte offsets, ten digits, and object 0 is the
    // head of the free list — the shape is fixed by the spec, not by taste.
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(infoObj + 1) + "\n";
    out += "0000000000 65535 f \n";
    for (int n = 1; n <= infoObj; ++n)
    {
        char line[32];
        std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[static_cast<size_t>(n)]);
        out += line;
    }
    out += "trailer\n<< /Size " + std::to_string(infoObj + 1) +
           " /Root 1 0 R /Info " + std::to_string(infoObj) + " 0 R >>\nstartxref\n" +
           std::to_string(xref) + "\n%%EOF\n";

    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    if (!f) return false;
    f.write(out.data(), static_cast<std::streamsize>(out.size()));
    return static_cast<bool>(f);
}

bool available(Ctx&)
{
#if defined(_WIN32)
    // Windows gets a false rather than a guess. Its printing goes through the
    // shell's "print" verb or through the spooler API, and neither is a program
    // to run with arguments — that is its own piece of work, the same answer
    // `notify` gave on this platform.
    return false;
#else
    // Asking whether a tool is installed runs nothing, so this is ungated for
    // the reason process::which is: an application should be able to say "there
    // is no printing here" without first being allowed to print.
    return HE::Proc::which("lp").has_value();
#endif
}

bool file(Ctx& c, const std::string& path)
{
    if (!perm::allowed(perm::get().processes, "Platform.Printing.printFile")) return false;
    if (!available(c))
    {
        HE_LOG_WARN(Config, "%s", "Platform.Printing.printFile: this build has no spooler to hand a file to.");
        return false;
    }
    // Its own resolved() as well: printing a file is reading it, and the path
    // arrives from a script exactly like every other one.
    const std::filesystem::path p = fs::resolved(path);
    if (p.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) return false;
#if defined(_WIN32)
    return false;   // unreachable: available() already said no
#else
    // An argv vector and never a command line, so a file called
    // "; rm -rf ~" is a file name.
    HE::Proc::Options o;
    o.exe       = "lp";
    o.args      = { p.string() };
    o.timeoutMs = 15000;
    const HE::Proc::Result res = HE::Proc::run(o);
    if (!res.ok())
        HE_LOG_WARN(Config, "Platform.Printing.printFile: lp returned %d: %s", res.exitCode, res.err.c_str());
    return res.ok();
#endif
}

} // namespace print

// ── SQLite ───────────────────────────────────────────────────────────────────
namespace db {
namespace {
struct Conn
{
    int          handle = 0;
    sqlite3*     db     = nullptr;
    std::string  err;             // what the last call on this connection said
};
std::vector<Conn>& conns()      { static std::vector<Conn> c; return c; }
int& nextDbHandle()             { static int h = 0;          return h; }

Conn* find(int handle)
{
    for (Conn& c : conns()) if (c.handle == handle) return &c;
    return nullptr;
}

// SQL can name files that no `resolved()` ever sees: `ATTACH DATABASE '/etc/x'`
// is one statement away from reading anything on the disk, and it arrives as a
// string rather than as a path argument. This is where those doors are shut.
//
// There are THREE of them, and only the first has the word ATTACH in it:
//   ATTACH/DETACH, the obvious one;
//   `VACUUM INTO '<path>'`, which writes a copy of the whole database anywhere
//     a string can spell — SQLite runs it through an internal attach, so the
//     same case catches it (the test is what says so, not the documentation);
//   `PRAGMA temp_store_directory` / `data_store_directory`, which move where
//     SQLite writes its own files. Deprecated by SQLite, still accepted, and a
//     pragma rather than a statement — which is why a lock aimed only at ATTACH
//     would have walked straight past them.
//
// The extension loader is compiled out as well (SQLITE_OMIT_LOAD_EXTENSION); it
// is refused here for the case where somebody turns that back on.
int authorize(void*, int action, const char* a1, const char*, const char*, const char*)
{
    switch (action)
    {
    case SQLITE_ATTACH:
    case SQLITE_DETACH:
        return SQLITE_DENY;
    case SQLITE_PRAGMA:
    {
        // Pragmas as a whole stay open: they are how a caller asks for foreign
        // keys, a journal mode or the schema. Only the two that name a
        // DIRECTORY are refused.
        if (!a1) return SQLITE_OK;
        const std::string_view p(a1);
        if (p == "temp_store_directory" || p == "data_store_directory")
            return SQLITE_DENY;
        return SQLITE_OK;
    }
    default:
        return SQLITE_OK;
    }
}

// The JSON array in front of the `?`s. Anything the array does not cover stays
// NULL, which is what an unbound parameter already is — a statement with more
// placeholders than values is the caller's mistake to see in the result, not a
// reason to refuse the whole call.
void bindParams(sqlite3_stmt* st, const std::string& params)
{
    if (params.empty()) return;
    nlohmann::json j = nlohmann::json::parse(params, nullptr, /*allow_exceptions=*/false);
    if (!j.is_array()) return;
    const int want = sqlite3_bind_parameter_count(st);
    for (size_t i = 0; i < j.size() && static_cast<int>(i) < want; ++i)
    {
        const nlohmann::json& v = j[i];
        const int at = static_cast<int>(i) + 1;
        if      (v.is_null())            sqlite3_bind_null(st, at);
        else if (v.is_boolean())         sqlite3_bind_int(st, at, v.get<bool>() ? 1 : 0);
        else if (v.is_number_integer())  sqlite3_bind_int64(st, at, v.get<int64_t>());
        else if (v.is_number())          sqlite3_bind_double(st, at, v.get<double>());
        else
        {
            // Everything else — a string, and an object or array written out as
            // its own JSON. A nested value bound as text is at least readable
            // again; refusing it would make one bad element throw the whole
            // statement away.
            const std::string s = v.is_string() ? v.get<std::string>() : v.dump();
            sqlite3_bind_text(st, at, s.c_str(), static_cast<int>(s.size()),
                              SQLITE_TRANSIENT);
        }
    }
}
} // namespace

int open(Ctx&, const std::string& path)
{
    if (!perm::allowed(perm::get().files, "Storage.Database.open")) return 0;
    if (static_cast<int>(conns().size()) >= kMaxConnections)
    {
        HE_LOG_WARN(Config, "db.open: %d connections are already open, refusing '%s'.",
                    kMaxConnections, path.c_str());
        return 0;
    }
    // The same one place every other row that names a file goes through. A
    // database that opened its own path would be the hole in Block C's model.
    const std::filesystem::path p = fs::resolved(path);
    if (p.empty()) return 0;
    // The directory has to exist — SQLite would answer "unable to open database
    // file" for a missing folder, which reads like a permission problem.
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);

    sqlite3* h = nullptr;
    const int rc = sqlite3_open_v2(p.string().c_str(), &h,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (rc != SQLITE_OK || !h)
    {
        HE_LOG_WARN(Config, "db.open: could not open '%s': %s", path.c_str(),
                    h ? sqlite3_errmsg(h) : "out of memory");
        if (h) sqlite3_close(h);
        return 0;
    }
    sqlite3_set_authorizer(h, &authorize, nullptr);
    Conn c;
    c.handle = ++nextDbHandle();
    c.db     = h;
    conns().push_back(c);
    return c.handle;
}

void close(Ctx&, int handle)
{
    auto& v = conns();
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i].handle == handle)
        {
            sqlite3_close(v[i].db);
            v.erase(v.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
}

void closeAll()
{
    for (Conn& c : conns()) sqlite3_close(c.db);
    conns().clear();
}

bool exec(Ctx&, int handle, const std::string& sql, const std::string& params)
{
    Conn* c = find(handle);
    if (!c) return false;
    c->err.clear();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(c->db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK)
    {
        c->err = sqlite3_errmsg(c->db);
        return false;
    }
    bindParams(st, params);
    // Stepped to the end even for a statement that returns rows: `exec` on a
    // SELECT is a caller who wanted the side effect and not the answer, and
    // stopping at the first row would leave a half-run statement behind.
    int rc = sqlite3_step(st);
    while (rc == SQLITE_ROW) rc = sqlite3_step(st);
    const bool ok = (rc == SQLITE_DONE);
    if (!ok) c->err = sqlite3_errmsg(c->db);
    sqlite3_finalize(st);
    return ok;
}

std::string query(Ctx&, int handle, const std::string& sql, const std::string& params)
{
    Conn* c = find(handle);
    if (!c) return "[]";
    c->err.clear();
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(c->db, sql.c_str(), -1, &st, nullptr) != SQLITE_OK)
    {
        c->err = sqlite3_errmsg(c->db);
        return "[]";
    }
    bindParams(st, params);

    nlohmann::json rows = nlohmann::json::array();
    const int cols = sqlite3_column_count(st);
    int n = 0;
    int rc = SQLITE_OK;
    bool truncated = false;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW)
    {
        if (n >= kMaxRows) { truncated = true; break; }
        nlohmann::json row = nlohmann::json::object();
        for (int i = 0; i < cols; ++i)
        {
            const char* name = sqlite3_column_name(st, i);
            if (!name) continue;
            switch (sqlite3_column_type(st, i))
            {
            case SQLITE_INTEGER:
                row[name] = static_cast<int64_t>(sqlite3_column_int64(st, i));
                break;
            case SQLITE_FLOAT:
                row[name] = sqlite3_column_double(st, i);
                break;
            case SQLITE_TEXT:
            {
                const unsigned char* t = sqlite3_column_text(st, i);
                row[name] = t ? reinterpret_cast<const char*>(t) : "";
                break;
            }
            // NULL and BLOB both. A blob has no honest JSON shape (see the
            // header), and pretending otherwise would put a lie in the data
            // rather than in the error.
            default:
                row[name] = nullptr;
                break;
            }
        }
        rows.push_back(std::move(row));
        ++n;
    }
    if (!truncated && rc != SQLITE_DONE) c->err = sqlite3_errmsg(c->db);
    sqlite3_finalize(st);
    if (truncated)
        c->err = "the result was cut off at " + std::to_string(kMaxRows) +
                 " rows — use LIMIT to ask for fewer";
    return rows.dump();
}

int changes(Ctx&, int handle)
{
    Conn* c = find(handle);
    return c ? sqlite3_changes(c->db) : 0;
}

double lastInsertId(Ctx&, int handle)
{
    Conn* c = find(handle);
    return c ? static_cast<double>(sqlite3_last_insert_rowid(c->db)) : 0.0;
}

std::string lastError(Ctx&, int handle)
{
    Conn* c = find(handle);
    return c ? c->err : std::string();
}

} // namespace db

// ── Timers ───────────────────────────────────────────────────────────────────
namespace timer {
namespace {
struct Entry
{
    int    handle    = 0;
    double interval  = 0.0;   // what a repeat is reset to
    double remaining = 0.0;   // …and how much of it is left
    bool   repeat    = false;
};
std::vector<Entry>& timers()    { static std::vector<Entry> t;  return t; }
std::deque<int>&    firedQueue(){ static std::deque<int> q;     return q; }
int& nextTimerHandle()          { static int h = 0;             return h; }

// The one place a timer is made, so `after` and `every` cannot drift apart on
// what counts as a refusal.
int start(double seconds, bool repeat)
{
    // Not a number, not a length of time, or shorter than the shortest interval
    // worth having: a "timer" that fires every frame is the frame loop, and the
    // graph already has that.
    if (!(seconds >= kMinIntervalSeconds)) return 0;
    if (static_cast<int>(timers().size()) >= kMaxTimers)
    {
        HE_LOG_WARN(Config, "timer: already running %d timers, refusing a new one.",
                    kMaxTimers);
        return 0;
    }
    Entry e;
    e.handle    = ++nextTimerHandle();
    e.interval  = seconds;
    e.remaining = seconds;
    e.repeat    = repeat;
    timers().push_back(e);
    return e.handle;
}
} // namespace

int  after(double seconds) { return start(seconds, /*repeat=*/false); }
int  every(double seconds) { return start(seconds, /*repeat=*/true);  }

bool cancel(int handle)
{
    auto& t = timers();
    for (size_t i = 0; i < t.size(); ++i)
        if (t[i].handle == handle)
        {
            t.erase(t.begin() + static_cast<ptrdiff_t>(i));
            // Anything of its already in the queue goes too. A one-shot
            // cancelled in the same frame it fired has not fired as far as the
            // caller is concerned, and delivering it anyway would be the one
            // case where cancel does not cancel.
            auto& q = firedQueue();
            q.erase(std::remove(q.begin(), q.end(), handle), q.end());
            return true;
        }
    return false;
}

bool active(int handle)
{
    for (const Entry& e : timers()) if (e.handle == handle) return true;
    return false;
}

double nextDueSeconds()
{
    double best = -1.0;
    for (const Entry& e : timers())
        if (best < 0.0 || e.remaining < best) best = e.remaining;
    return best;
}

void cancelAll() { timers().clear(); firedQueue().clear(); }

bool takeFired(int& handle)
{
    auto& q = firedQueue();
    if (q.empty()) return false;
    handle = q.front();
    q.pop_front();
    return true;
}

void poll(double dtSeconds)
{
    if (timers().empty() || !(dtSeconds > 0.0)) return;
    auto& t = timers();
    // One pass, and the one-shots are removed AFTER it: erasing inside the walk
    // would move the entries under it, and a timer that skipped its turn
    // because its neighbour fired is the kind of bug nobody finds twice.
    for (Entry& e : t)
    {
        e.remaining -= dtSeconds;
        if (e.remaining > 0.0) continue;
        firedQueue().push_back(e.handle);
        // ASSIGNED, not decremented by the interval: an application that was
        // away for five seconds owes a 100 ms timer one tick, not fifty.
        if (e.repeat) e.remaining = e.interval;
        else          e.remaining = -1.0;   // marked, swept below
    }
    t.erase(std::remove_if(t.begin(), t.end(),
                           [](const Entry& e){ return !e.repeat && e.remaining < 0.0; }),
            t.end());
    // A queue nobody drains is a leak with a slow fuse — a host that never
    // learned about OnTimer would grow one entry per tick forever.
    auto& q = firedQueue();
    if (q.size() > 256) q.erase(q.begin(), q.begin() + static_cast<ptrdiff_t>(q.size() - 256));
}

} // namespace timer

// ── JSON ─────────────────────────────────────────────────────────────────────
namespace json {
namespace {
// Walk a dotted path with optional [i] indices. Returns nullptr when any step is
// missing or the wrong kind. An empty path is the document itself, which is what
// makes count(text, "") work on a top-level array.
const nlohmann::json* walk(const nlohmann::json& doc, const std::string& path)
{
    const nlohmann::json* cur = &doc;
    size_t i = 0;
    while (i < path.size() && cur)
    {
        if (path[i] == '.') { ++i; continue; }
        if (path[i] == '[')
        {
            const size_t close = path.find(']', i);
            if (close == std::string::npos || !cur->is_array()) return nullptr;
            const std::string num = path.substr(i + 1, close - i - 1);
            // Reject anything that is not a plain non-negative integer: "[x]"
            // silently becoming index 0 would be a bug that reads like data.
            if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos)
                return nullptr;
            const size_t idx = static_cast<size_t>(std::stoull(num));
            if (idx >= cur->size()) return nullptr;
            cur = &(*cur)[idx];
            i = close + 1;
            continue;
        }
        const size_t next = path.find_first_of(".[", i);
        const std::string key = path.substr(i, next == std::string::npos ? std::string::npos : next - i);
        if (!cur->is_object()) return nullptr;
        const auto it = cur->find(key);
        if (it == cur->end()) return nullptr;
        cur = &(*it);
        i = (next == std::string::npos) ? path.size() : next;
    }
    return cur;
}

// The setter twin: creates missing OBJECT steps on the way down (an array index
// is never created — growing an array by writing past its end is a different
// operation and one nobody asked for). Null when the path runs through a
// non-object.
nlohmann::json* walkCreate(nlohmann::json& doc, const std::string& path)
{
    nlohmann::json* cur = &doc;
    size_t i = 0;
    while (i < path.size() && cur)
    {
        if (path[i] == '.') { ++i; continue; }
        if (path[i] == '[')
        {
            const size_t close = path.find(']', i);
            if (close == std::string::npos || !cur->is_array()) return nullptr;
            const std::string num = path.substr(i + 1, close - i - 1);
            if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos)
                return nullptr;
            const size_t idx = static_cast<size_t>(std::stoull(num));
            if (idx >= cur->size()) return nullptr;
            cur = &(*cur)[idx];
            i = close + 1;
            continue;
        }
        const size_t next = path.find_first_of(".[", i);
        const std::string key = path.substr(i, next == std::string::npos ? std::string::npos : next - i);
        if (cur->is_null()) *cur = nlohmann::json::object();
        if (!cur->is_object()) return nullptr;
        cur = &(*cur)[key];
        i = (next == std::string::npos) ? path.size() : next;
    }
    return cur;
}

nlohmann::json parse(const std::string& text)
{
    return nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
}

// Shared tail of the three setters: parse, walk, assign, re-serialise. Returns
// the input untouched on every failure, which is the documented contract.
template <typename T>
std::string setAt(const std::string& text, const std::string& path, T&& value)
{
    nlohmann::json doc = parse(text);
    if (doc.is_discarded())
    {
        // An empty (or blank) document is not a parse failure worth refusing —
        // building one up from nothing is the normal way to write JSON here.
        if (text.find_first_not_of(" \t\r\n") != std::string::npos) return text;
        doc = nlohmann::json::object();
    }
    nlohmann::json* slot = walkCreate(doc, path);
    if (!slot) return text;
    *slot = std::forward<T>(value);
    return doc.dump();
}
} // namespace

std::string getString(Ctx&, const std::string& text, const std::string& path,
                      const std::string& fallback)
{
    const nlohmann::json doc = parse(text);
    if (doc.is_discarded()) return fallback;
    const nlohmann::json* v = walk(doc, path);
    return (v && v->is_string()) ? v->get<std::string>() : fallback;
}

double getNumber(Ctx&, const std::string& text, const std::string& path, double fallback)
{
    const nlohmann::json doc = parse(text);
    if (doc.is_discarded()) return fallback;
    const nlohmann::json* v = walk(doc, path);
    return (v && v->is_number()) ? v->get<double>() : fallback;
}

bool getBool(Ctx&, const std::string& text, const std::string& path, bool fallback)
{
    const nlohmann::json doc = parse(text);
    if (doc.is_discarded()) return fallback;
    const nlohmann::json* v = walk(doc, path);
    return (v && v->is_boolean()) ? v->get<bool>() : fallback;
}

bool has(Ctx&, const std::string& text, const std::string& path)
{
    const nlohmann::json doc = parse(text);
    if (doc.is_discarded()) return false;
    return walk(doc, path) != nullptr;
}

int count(Ctx&, const std::string& text, const std::string& path)
{
    const nlohmann::json doc = parse(text);
    if (doc.is_discarded()) return 0;
    const nlohmann::json* v = walk(doc, path);
    return (v && v->is_array()) ? static_cast<int>(v->size()) : 0;
}

std::string setString(Ctx&, const std::string& text, const std::string& path,
                      const std::string& value) { return setAt(text, path, value); }
std::string setNumber(Ctx&, const std::string& text, const std::string& path, double value)
{ return setAt(text, path, value); }
std::string setBool(Ctx&, const std::string& text, const std::string& path, bool value)
{ return setAt(text, path, value); }
} // namespace json

// ── Preferences ──────────────────────────────────────────────────────────────
namespace prefs {
namespace {
constexpr const char* kFile = "Prefs.json";

struct State
{
    nlohmann::json doc = nlohmann::json::object();
    bool   loaded = false;
    bool   dirty  = false;
    double sinceWrite = 0.0;
};
State& state() { static State s; return s; }

nlohmann::json& doc()
{
    State& s = state();
    if (!s.loaded)
    {
        s.loaded = true;   // set FIRST: a failed read must not retry on every call
        const std::string text = fs::readText(kFile);
        if (!text.empty())
        {
            nlohmann::json parsed = nlohmann::json::parse(text, nullptr, false);
            if (parsed.is_object()) s.doc = std::move(parsed);
            else
                HE_LOG_WARN(Script, "%s", "prefs: Prefs.json is not a JSON object — starting empty");
        }
    }
    return s.doc;
}

// Memory only; poll/flush/save write it.
void store() { state().dirty = true; }

bool write()
{
    State& s = state();
    if (!s.dirty) return true;
    if (fs::sandboxRoot().empty()) return false;
    s.sinceWrite = 0.0;
    if (!fs::writeText(kFile, s.doc.dump(2)))
    {
        HE_LOG_WARN(Script, "%s", "prefs: could not write Prefs.json — settings will not persist");
        return false;
    }
    s.dirty = false;
    return true;
}
} // namespace

bool save(Ctx&) { return write(); }
void flush() { write(); }
void poll(double dtSeconds)
{
    State& s = state();
    if (!s.dirty) return;
    s.sinceWrite += dtSeconds;
    if (s.sinceWrite >= kFlushIntervalSeconds) write();
}
// The sandbox root moved (fs::setSandboxRoot): what is pending belongs to the old
// one, and the next read loads the new one's file.
void rootChanging()
{
    write();
    state() = State{};
}

std::string getString(Ctx&, const std::string& key, const std::string& fallback)
{
    const auto it = doc().find(key);
    return (it != doc().end() && it->is_string()) ? it->get<std::string>() : fallback;
}
double getNumber(Ctx&, const std::string& key, double fallback)
{
    const auto it = doc().find(key);
    return (it != doc().end() && it->is_number()) ? it->get<double>() : fallback;
}
bool getBool(Ctx&, const std::string& key, bool fallback)
{
    const auto it = doc().find(key);
    return (it != doc().end() && it->is_boolean()) ? it->get<bool>() : fallback;
}
void setString(Ctx&, const std::string& key, const std::string& value)
{ doc()[key] = value; store(); }
void setNumber(Ctx&, const std::string& key, double value) { doc()[key] = value; store(); }
void setBool  (Ctx&, const std::string& key, bool value)   { doc()[key] = value; store(); }
bool has      (Ctx&, const std::string& key) { return doc().contains(key); }
bool remove   (Ctx&, const std::string& key)
{
    if (!doc().contains(key)) return false;
    doc().erase(key);
    store();
    return true;
}
void clear(Ctx&) { doc() = nlohmann::json::object(); store(); }
} // namespace prefs

// ── Hardware (Thema 337) ─────────────────────────────────────────────────────
namespace hardware {
std::string cpuName()       { return HE::hardwareInfo().cpuName; }
int         cpuCores()      { return HE::hardwareInfo().cpuCores; }
int         cpuThreads()    { return HE::hardwareInfo().cpuThreads; }
std::string cpuArch()       { return HE::hardwareInfo().cpuArch; }
int         ramTotalMB()    { return static_cast<int>(HE::hardwareInfo().ramTotalMB); }
int         ramFreeMB()     { return static_cast<int>(HE::freeMemoryMB()); }
std::string gpuName()       { return HE::hardwareInfo().gpu.name; }
std::string gpuVendor()     { return HE::hardwareInfo().gpu.vendor; }
std::string gpuDriver()     { return HE::hardwareInfo().gpu.driver; }
int         gpuVramMB()     { return static_cast<int>(HE::hardwareInfo().gpu.vramMB); }
std::string graphicsApi()   { return HE::hardwareInfo().gpu.api; }
std::string osName()        { return HE::hardwareInfo().osName; }
std::string osVersion()     { return HE::hardwareInfo().osVersion; }
int         displayWidth()  { return HE::hardwareInfo().display.width; }
int         displayHeight() { return HE::hardwareInfo().display.height; }
float       displayRefreshHz() { return HE::hardwareInfo().display.refreshHz; }
float       displayScale()  { const HE::HardwareInfo h = HE::hardwareInfo(); return h.display.valid() ? h.display.scale : 0.0f; }
std::string displayName()   { return HE::hardwareInfo().display.name; }
bool        hasBattery()    { return HE::hardwareInfo().hasBattery; }
bool        onBattery()     { return HE::onBattery(); }
std::string summary()       { return HE::hardwareSummary(); }
namespace {
std::string gpuLine(const HE::GpuInfo& g) { return HE::describeGpu(g); }
}
int displayCount()   { return static_cast<int>(HE::hardwareInfo().displays.size()); }
std::vector<std::string> displayNames()
{
    std::vector<std::string> o;
    for (auto& d : HE::hardwareInfo().displays) o.push_back(d.name.empty() ? "Display " + std::to_string(d.id) : d.name);
    return o;
}
std::string displayAt(int index)
{
    const auto h = HE::hardwareInfo();
    return index >= 0 && index < static_cast<int>(h.displays.size()) ? HE::describeDisplay(h.displays[static_cast<size_t>(index)]) : std::string{};
}
int currentDisplayIndex()
{
    const auto h = HE::hardwareInfo();
    for (size_t i = 0; i < h.displays.size(); ++i)
        if (h.displays[i].current) return static_cast<int>(i);
    return -1;
}
int                      gpuCount()   { return static_cast<int>(HE::hardwareInfo().gpus.size()); }
std::vector<std::string> gpuNames()   { std::vector<std::string> o; for (auto& g : HE::hardwareInfo().gpus) o.push_back(g.name); return o; }
std::vector<std::string> gpuIds()     { std::vector<std::string> o; for (auto& g : HE::hardwareInfo().gpus) o.push_back(g.id); return o; }
std::string gpuAt(int index)
{
    const auto h = HE::hardwareInfo();
    return index >= 0 && index < static_cast<int>(h.gpus.size()) ? gpuLine(h.gpus[static_cast<size_t>(index)]) : std::string{};
}
std::string activeGpuId()  { return HE::hardwareInfo().gpu.id; }
std::string preferredGpu() { return HE::loadPreferredGpu(); }
bool setPreferredGpu(const std::string& id)
{
    if (!id.empty() && HE::findGpuIndex(HE::hardwareInfo().gpus, id) < 0) return false;
    return HE::savePreferredGpu(id);
}
std::string gpuChoiceNote()
{
    const HE::GpuSelection s = HE::gpuSelection();
    return s.note;
}
std::string recommendedPreset()       { return HE::qualityPresetName(HE::recommendQualityPreset(HE::hardwareInfo())); }
std::string recommendedPresetReason() { return HE::recommendQualityReason(HE::hardwareInfo()); }
std::string info(int property) { return HE::hardwarePropertyText(property); }
} // namespace hardware

// ── Date and time ────────────────────────────────────────────────────────────
namespace datetime {
namespace {
// localtime_r/localtime_s rather than localtime: this is called from script
// threads and the shared static buffer is exactly the kind of race that shows up
// once a month as a wrong timestamp.
std::tm localParts(double epochSeconds, bool utc)
{
    // floor, not a cast: a cast rounds -0.5 (half a second before 1970) up into 1970.
    const std::time_t t = static_cast<std::time_t>(std::floor(epochSeconds));
    std::tm out{};
#ifdef _WIN32
    if (utc) gmtime_s(&out, &t); else localtime_s(&out, &t);
#else
    if (utc) gmtime_r(&t, &out); else localtime_r(&t, &out);
#endif
    return out;
}
} // namespace

double now(Ctx&)
{
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string format(Ctx&, double epochSeconds, const std::string& fmt, bool utc)
{
    if (fmt.empty()) return {};
    const std::tm parts = localParts(epochSeconds, utc);
    // 512 is generous for a timestamp; a format that still overruns it gets an
    // empty string rather than a truncated half-date pretending to be one.
    char buf[512];
    const size_t n = std::strftime(buf, sizeof(buf), fmt.c_str(), &parts);
    return n > 0 ? std::string(buf, n) : std::string();
}

int year   (Ctx&, double s, bool utc) { return localParts(s, utc).tm_year + 1900; }
int month  (Ctx&, double s, bool utc) { return localParts(s, utc).tm_mon + 1; }
int day    (Ctx&, double s, bool utc) { return localParts(s, utc).tm_mday; }
int hour   (Ctx&, double s, bool utc) { return localParts(s, utc).tm_hour; }
int minute (Ctx&, double s, bool utc) { return localParts(s, utc).tm_min; }
int second (Ctx&, double s, bool utc) { return localParts(s, utc).tm_sec; }
int weekday(Ctx&, double s, bool utc) { return localParts(s, utc).tm_wday; }
} // namespace datetime

namespace save {
namespace {

using P = PinType;

// ── The one active save document ─────────────────────────────────────────────
struct ActiveSave
{
    std::string        id;
    std::string        templatePath;    // content-relative SaveGameTemplate asset
    HE::StructDef      schema;          // resolved template fields
    std::vector<Value> fields;          // values, schema order
    nlohmann::json     entities = nlohmann::json::object(); // uuid → state blob
};
std::unique_ptr<ActiveSave>& active() { static std::unique_ptr<ActiveSave> a; return a; }
int& gen() { static int g = 0; return g; }
std::string& defaultTpl() { static std::string t; return t; }
bool& playMode() { static bool p = false; return p; }

bool validId(const std::string& id)
{
    if (id.empty()) return false;
    for (char c : id)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
            return false;
    return true;
}
std::string savePath(const std::string& id) { return "Saves/" + id + ".json"; }

// Resolve a template asset into a field schema. Loud on every miss.
bool resolveTemplate(::ContentManager* cm, const std::string& path, HE::StructDef& out)
{
    if (!cm)
    { HE_LOG_WARN(Script, "%s", "SaveGame: no content manager — cannot resolve the template"); return false; }
    if (path.empty())
    { HE_LOG_WARN(Script, "%s", "SaveGame: no SaveGameTemplate configured (project default is empty)"); return false; }
    const HE::UUID id = cm->loadAsset(path);
    const SaveGameTemplateAsset* a = cm->getSaveGameTemplate(id);
    if (!a)
    {
        HE_LOG_WARN(Script, "%s",
            ("SaveGame: SaveGameTemplate '" + path + "' not found").c_str());
        return false;
    }
    if (!HE::TypeRegistry::structFromJson(a->json, out))
    {
        HE_LOG_WARN(Script, "%s",
            ("SaveGame: SaveGameTemplate '" + path + "' has invalid JSON").c_str());
        return false;
    }
    out.name = a->name;
    out.assetPath = path;
    return true;
}

// Seed a fresh field vector from the schema defaults. A SaveGameTemplate IS a
// StructDef, so this is field-for-field the same seeding the type registry does
// for a struct — and it USED to spell the rule out a second time here, which
// meant every new field shape (containers, most recently) had to be remembered
// in two places. It asks the registry now; the two cannot disagree.
std::vector<Value> seedFields(const HE::StructDef& schema)
{
    auto& reg = HE::TypeRegistry::instance();
    std::vector<Value> out;
    out.reserve(schema.fields.size());
    for (const HE::StructField& f : schema.fields) out.push_back(reg.makeFieldDefault(f));
    return out;
}

// ── Field values ⇄ JSON (name-keyed, mirrors the script-boundary shapes) ─────
nlohmann::json valueToJson(const Value& v);
Value valueFromJson(const nlohmann::json& j, const HE::StructField& f);

nlohmann::json scalarToJson(const Value& v)
{
    switch (v.type)
    {
    case P::Float:  return v.f;
    case P::Double: return v.d;
    case P::Int:    return v.i;
    case P::Enum:   return v.i;
    case P::Bool:   return v.b;
    case P::String: return v.s;
    case P::Vec2:   return nlohmann::json::array({ v.v2.x, v.v2.y });
    // Vec3/Vec4 used to fall to `null` here — a template field of either type
    // was saved as nothing and loaded as zero, without a word.
    case P::Vec3:   return nlohmann::json::array({ v.v3.x, v.v3.y, v.v3.z });
    case P::Vec4:   return nlohmann::json::array({ v.v4.x, v.v4.y, v.v4.z, v.v4.w });
    case P::Color:  return nlohmann::json::array({ v.col.x, v.col.y, v.col.z, v.col.w });
    case P::Transform:
        return nlohmann::json{
            { "pos", { v.tpos.x, v.tpos.y, v.tpos.z } },
            { "rot", { v.trot.x, v.trot.y, v.trot.z } },
            { "scl", { v.tscl.x, v.tscl.y, v.tscl.z } } };
    case P::Struct:
    {
        HE::StructDef def;
        nlohmann::json o = nlohmann::json::object();
        o["__type"] = v.typeName;
        if (HE::TypeRegistry::instance().getStruct(v.typeName, def))
            for (size_t i = 0; i < def.fields.size() && i < v.items.size(); ++i)
                o[def.fields[i].name] = valueToJson(v.items[i]);
        return o;
    }
    default: return nullptr;
    }
}
nlohmann::json valueToJson(const Value& v)
{
    if (!v.isArray) return scalarToJson(v);
    if (v.kind() == HorizonCode::ContainerKind::Map)
    {
        // PARALLEL ARRAYS, never a JSON object keyed by the map's own keys: the
        // keys are not all strings (Int/Enum/Ref are legal), and nlohmann's
        // object is a sorted std::map — it would silently alphabetize them and
        // the save would come back in a different iteration order than it went
        // out, which is the one thing a map here promises not to do.
        nlohmann::json ks = nlohmann::json::array(), vs = nlohmann::json::array();
        const size_t n = std::min(v.keys.size(), v.items.size());
        for (size_t i = 0; i < n; ++i)
        { ks.push_back(scalarToJson(v.keys[i])); vs.push_back(scalarToJson(v.items[i])); }
        return nlohmann::json{ { "keys", std::move(ks) }, { "values", std::move(vs) } };
    }
    // Array and Set share the encoding: an ordered list. A set is re-deduped on
    // the way back in, so a hand-edited save cannot smuggle a duplicate in.
    nlohmann::json a = nlohmann::json::array();
    for (const Value& it : v.items) a.push_back(scalarToJson(it));
    return a;
}

Value scalarFromJson(const nlohmann::json& j, HorizonCode::PinType t, const std::string& typeName)
{
    Value v; v.type = t; v.typeName = typeName;
    switch (t)
    {
    case P::Float:  if (j.is_number())  v.f = j.get<float>(); break;
    case P::Double: if (j.is_number())  v.d = j.get<double>(); break;
    case P::Int:
    case P::Enum:   if (j.is_number())  v.i = j.get<int>();   break;
    case P::Bool:   if (j.is_boolean()) v.b = j.get<bool>();  break;
    case P::String: if (j.is_string())  v.s = j.get<std::string>(); break;
    case P::Vec2:
        if (j.is_array() && j.size() >= 2)
            v.v2 = { j[0].get<float>(), j[1].get<float>() };
        break;
    case P::Vec3:
        if (j.is_array() && j.size() >= 3)
            v.v3 = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
        break;
    case P::Vec4:
        if (j.is_array() && j.size() >= 4)
            v.v4 = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
        break;
    case P::Color:
        if (j.is_array() && j.size() >= 4)
            v.col = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
        break;
    case P::Transform:
        if (j.is_object())
        {
            auto vec3 = [&](const char* key, glm::vec3& out, const glm::vec3& def) {
                out = def;
                auto it = j.find(key);
                if (it != j.end() && it->is_array() && it->size() >= 3)
                    out = { (*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>() };
            };
            vec3("pos", v.tpos, glm::vec3(0.0f));
            vec3("rot", v.trot, glm::vec3(0.0f));
            vec3("scl", v.tscl, glm::vec3(1.0f));
        }
        break;
    case P::Struct:
    {
        // Seed defaults, then overwrite the fields present — a schema edit
        // between write and load keeps missing fields at their defaults. A
        // field renamed since the write is found under its former name.
        v = HE::TypeRegistry::instance().makeDefaultValue(typeName);
        HE::StructDef def;
        if (j.is_object() && HE::TypeRegistry::instance().getStruct(typeName, def))
            for (size_t i = 0; i < def.fields.size() && i < v.items.size(); ++i)
            {
                const std::string key = def.storedKey(def.fields[i],
                    [&j](const std::string& k) { return j.contains(k); });
                if (!key.empty()) v.items[i] = valueFromJson(j.at(key), def.fields[i]);
            }
        break;
    }
    default: break;
    }
    return v;
}
Value valueFromJson(const nlohmann::json& j, const HE::StructField& f)
{
    using CK = HorizonCode::ContainerKind;
    if (!f.isArray) return scalarFromJson(j, f.type, f.typeName);
    Value v; v.isArray = true; v.container = f.kind();
    v.type = f.type; v.typeName = f.typeName;
    if (v.container == CK::Map)
    {
        v.keyType = f.keyType; v.keyTypeName = f.keyTypeName;
        const auto ks = j.is_object() ? j.value("keys",   nlohmann::json::array())
                                      : nlohmann::json::array();
        const auto vs = j.is_object() ? j.value("values", nlohmann::json::array())
                                      : nlohmann::json::array();
        const size_t n = std::min(ks.size(), vs.size());
        for (size_t i = 0; i < n; ++i)
        {
            Value key = scalarFromJson(ks[i], f.keyType, f.keyTypeName);
            // Last write wins on a repeated key, first position kept — the same
            // rule a sequence of Map Set nodes follows.
            bool dup = false;
            for (size_t k = 0; k < v.keys.size(); ++k)
                if (HorizonCode::scalarValueEquals(v.keys[k], key, f.keyType))
                { v.items[k] = scalarFromJson(vs[i], f.type, f.typeName); dup = true; break; }
            if (dup) continue;
            v.keys.push_back(std::move(key));
            v.items.push_back(scalarFromJson(vs[i], f.type, f.typeName));
        }
        return v;
    }
    if (j.is_array())
        for (const auto& e : j)
        {
            Value it = scalarFromJson(e, f.type, f.typeName);
            if (v.container == CK::Set)
            {
                bool dup = false;
                for (const Value& have : v.items)
                    if (HorizonCode::scalarValueEquals(have, it, f.type)) { dup = true; break; }
                if (dup) continue;   // a set keeps the FIRST occurrence
            }
            v.items.push_back(std::move(it));
        }
    return v;
}

// Field lookup with the loud-failure contract.
int fieldIndex(const char* op, const std::string& name)
{
    if (!active())
    {
        HE_LOG_WARN(Script, "SaveGame.%s: no active save — call SaveGame.create/load first", op);
        return -1;
    }
    for (size_t i = 0; i < active()->schema.fields.size(); ++i)
        if (active()->schema.fields[i].name == name) return (int)i;
    HE_LOG_WARN(Script, "SaveGame.%s: template '%s' has no field '%s'",
        op, active()->templatePath.c_str(), name.c_str());
    return -1;
}
bool typeMismatch(const char* op, const HE::StructField& f, std::initializer_list<P> accepted)
{
    for (P t : accepted) if (f.type == t && !f.isArray) return false;
    HE_LOG_WARN(Script, "SaveGame.%s: field '%s' has a different type", op, f.name.c_str());
    return true;
}

} // namespace

void setDefaultTemplate(const std::string& p) { defaultTpl() = p; }
std::string defaultTemplate() { return defaultTpl(); }
void setPlayMode(bool p) { playMode() = p; }
bool inPlayMode() { return playMode(); }

bool create(const std::string& id, ::ContentManager* cm, const std::string& templatePath)
{
    if (!validId(id))
    { HE_LOG_WARN(Script, "SaveGame.create: invalid id '%s' (use A-Z a-z 0-9 _ -)", id.c_str()); return false; }
    const std::string tpl = templatePath.empty() ? defaultTpl() : templatePath;
    HE::StructDef schema;
    if (!resolveTemplate(cm, tpl, schema)) return false;
    auto doc = std::make_unique<ActiveSave>();
    doc->id = id;
    doc->templatePath = tpl;
    doc->fields = seedFields(schema);
    doc->schema = std::move(schema);
    active() = std::move(doc);
    ++gen();
    return true;
}

bool load(const std::string& id, ::ContentManager* cm)
{
    if (!validId(id))
    { HE_LOG_WARN(Script, "SaveGame.load: invalid id '%s'", id.c_str()); return false; }
    const std::string text = fs::readText(savePath(id));
    if (text.empty())
    { HE_LOG_WARN(Script, "SaveGame.load: no save '%s'", id.c_str()); return false; }
    nlohmann::json j = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object())
    { HE_LOG_WARN(Script, "SaveGame.load: save '%s' is corrupt", id.c_str()); return false; }

    HE::StructDef schema;
    if (!resolveTemplate(cm, j.value("template", std::string{}), schema)) return false;

    auto doc = std::make_unique<ActiveSave>();
    doc->id = id;
    doc->templatePath = schema.assetPath;
    doc->fields = seedFields(schema);          // defaults first — partial files load clean
    // Name-keyed; a template field renamed since the write is found under its
    // former name, and the next write() stores it under the current one.
    if (auto f = j.find("fields"); f != j.end() && f->is_object())
        for (size_t i = 0; i < schema.fields.size(); ++i)
        {
            const std::string key = schema.storedKey(schema.fields[i],
                [&f](const std::string& k) { return f->contains(k); });
            if (!key.empty()) doc->fields[i] = valueFromJson(f->at(key), schema.fields[i]);
        }
    if (auto e = j.find("entities"); e != j.end() && e->is_object())
        doc->entities = *e;
    doc->schema = std::move(schema);
    active() = std::move(doc);
    ++gen();
    return true;
}

bool write()
{
    if (!active())
    { HE_LOG_WARN(Script, "%s", "SaveGame.write: no active save"); return false; }
    nlohmann::json j;
    j["template"] = active()->templatePath;
    nlohmann::json f = nlohmann::json::object();
    for (size_t i = 0; i < active()->schema.fields.size(); ++i)
        f[active()->schema.fields[i].name] = valueToJson(active()->fields[i]);
    j["fields"]   = std::move(f);
    j["entities"] = active()->entities;

    // Atomic: temp + rename inside the sandbox (fs::writeText would truncate the
    // only copy before the new bytes are durable).
    const std::string rel = savePath(active()->id);
    const std::string tmpRel = rel + ".tmp";
    if (!fs::writeText(tmpRel, j.dump(2)))
    { HE_LOG_WARN(Script, "%s", "SaveGame.write: sandbox write failed (no sandbox root?)"); return false; }
    std::error_code ec;
    const std::filesystem::path root(fs::sandboxRoot());
    std::filesystem::rename(root / tmpRel, root / rel, ec);
    if (ec)
    {
        std::filesystem::remove(root / tmpRel, ec);
        HE_LOG_WARN(Script, "%s", "SaveGame.write: atomic replace failed");
        return false;
    }
    return true;
}

void close() { active().reset(); }
std::string activeId() { return active() ? active()->id : std::string{}; }
int generation() { return gen(); }

std::vector<std::string> list()
{
    std::vector<std::string> out;
    const std::string root = fs::sandboxRoot();
    if (root.empty()) return out;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(root) / "Saves";
    std::filesystem::directory_iterator it(dir, ec), end;
    for (; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
        const std::string id = it->path().stem().string();
        if (validId(id)) out.push_back(id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool exists(const std::string& id) { return validId(id) && fs::exists(savePath(id)); }
bool remove(const std::string& id) { return validId(id) && fs::remove(savePath(id)); }

std::vector<std::string> fields()
{
    std::vector<std::string> out;
    if (!active()) return out;
    for (const auto& f : active()->schema.fields) out.push_back(f.name);
    return out;
}

bool setNumber(const std::string& field, float v)
{
    const int i = fieldIndex("setNumber", field);
    if (i < 0) return false;
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("setNumber", f, { P::Float, P::Int, P::Enum })) return false;
    Value& dst = active()->fields[i];
    dst.type = f.type; dst.typeName = f.typeName;
    if (f.type == P::Float) dst.f = v;
    else                    dst.i = (int)v;
    return true;
}
float getNumber(const std::string& field, float def)
{
    const int i = fieldIndex("getNumber", field);
    if (i < 0) return def;
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("getNumber", f, { P::Float, P::Int, P::Enum })) return def;
    const Value& v = active()->fields[i];
    return f.type == P::Float ? v.f : (float)v.i;
}
bool setString(const std::string& field, const std::string& v)
{
    const int i = fieldIndex("setString", field);
    if (i < 0) return false;
    if (typeMismatch("setString", active()->schema.fields[i], { P::String })) return false;
    active()->fields[i] = Value::ofString(v);
    return true;
}
std::string getString(const std::string& field, const std::string& def)
{
    const int i = fieldIndex("getString", field);
    if (i < 0) return def;
    if (typeMismatch("getString", active()->schema.fields[i], { P::String })) return def;
    return active()->fields[i].s;
}
bool setBool(const std::string& field, bool v)
{
    const int i = fieldIndex("setBool", field);
    if (i < 0) return false;
    if (typeMismatch("setBool", active()->schema.fields[i], { P::Bool })) return false;
    active()->fields[i] = Value::ofBool(v);
    return true;
}
bool getBool(const std::string& field, bool def)
{
    const int i = fieldIndex("getBool", field);
    if (i < 0) return def;
    if (typeMismatch("getBool", active()->schema.fields[i], { P::Bool })) return def;
    return active()->fields[i].b;
}
bool setVec3(const std::string& field, const glm::vec3& v)
{
    const int i = fieldIndex("setVec3", field);
    if (i < 0) return false;
    if (typeMismatch("setVec3", active()->schema.fields[i], { P::Vec3 })) return false;
    active()->fields[i] = Value::ofVec3(v);
    return true;
}
glm::vec3 getVec3(const std::string& field, const glm::vec3& def)
{
    const int i = fieldIndex("vec3", field);
    if (i < 0) return def;
    if (typeMismatch("vec3", active()->schema.fields[i], { P::Vec3 })) return def;
    return active()->fields[i].v3;
}
bool setEnum(const std::string& field, int v)
{
    const int i = fieldIndex("setEnum", field);
    if (i < 0) return false;
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("setEnum", f, { P::Enum })) return false;
    Value& dst = active()->fields[i];
    dst.type = P::Enum; dst.typeName = f.typeName; dst.i = v;
    return true;
}
int getEnum(const std::string& field, int def)
{
    const int i = fieldIndex("enumValue", field);
    if (i < 0) return def;
    if (typeMismatch("enumValue", active()->schema.fields[i], { P::Enum })) return def;
    return active()->fields[i].i;
}
bool setStructV(const std::string& field, const Value& v)
{
    const int i = fieldIndex("setStruct", field);
    if (i < 0) return false;
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("setStruct", f, { P::Struct })) return false;
    if (v.type != P::Struct || v.typeName != f.typeName)
    {
        HE_LOG_WARN(Script, "%s",
            ("SaveGame.setStruct: field '" + field + "' holds '" + f.typeName +
             "', got '" + v.typeName + "'").c_str());
        return false;
    }
    active()->fields[i] = v;
    return true;
}
Value getStructV(const std::string& field)
{
    const int i = fieldIndex("getStruct", field);
    if (i < 0) return {};
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("getStruct", f, { P::Struct })) return {};
    return active()->fields[i];
}

bool setStructJson(const std::string& field, const std::string& json)
{
    const int i = fieldIndex("setStructJson", field);
    if (i < 0) return false;
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("setStructJson", f, { P::Struct })) return false;
    nlohmann::json j = nlohmann::json::parse(json, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object())
    {
        HE_LOG_WARN(Script, "%s",
            ("SaveGame.setStructJson: field '" + field + "' — invalid JSON").c_str());
        return false;
    }
    active()->fields[i] = valueFromJson(j, f);
    return true;
}
std::string getStructJson(const std::string& field)
{
    const int i = fieldIndex("getStructJson", field);
    if (i < 0) return {};
    const HE::StructField& f = active()->schema.fields[i];
    if (typeMismatch("getStructJson", f, { P::Struct })) return {};
    return valueToJson(active()->fields[i]).dump();
}

bool setEntityState(const std::string& uuid, const std::string& json)
{
    if (!active())
    { HE_LOG_WARN(Script, "%s", "SaveGame: entity state needs an active save"); return false; }
    nlohmann::json j = nlohmann::json::parse(json, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded()) return false;
    active()->entities[uuid] = std::move(j);
    return true;
}
std::string entityState(const std::string& uuid)
{
    if (!active()) return {};
    auto it = active()->entities.find(uuid);
    return it != active()->entities.end() ? it->dump() : std::string{};
}
bool hasEntityState(const std::string& uuid)
{
    return active() && active()->entities.contains(uuid);
}

} // namespace save

// ── Trails in snow and sand ──────────────────────────────────────────────────
namespace trail {
namespace {
TrailSystem::Runtime* rtOf(Ctx& c) { return c.world ? &TrailSystem::runtime(*c.world) : nullptr; }
HE::TrailSurface surfaceOf(int s) { return s == 1 ? HE::TrailSurface::Sand : HE::TrailSurface::Snow; }
const WeatherComponent* weatherIn(Ctx& c)
{
    if (!c.world) return nullptr;
    for (auto [e, wc] : c.world->registry().view<WeatherComponent>().each()) return &wc;
    return nullptr;
}
constexpr const char* kSaveSlot = "__trails__";
} // namespace

void footprint(Ctx& c, float x, float z, float length, float width, float yawDegrees, float depth, int surface)
{
    if (TrailSystem::Runtime* rt = rtOf(c))
        rt->field.stampEllipse(x, z, length * 0.5f, width * 0.5f, glm::radians(yawDegrees), depth, surfaceOf(surface));
}
void press(Ctx& c, float x0, float z0, float x1, float z1, float radius, float depth, int surface)
{
    if (TrailSystem::Runtime* rt = rtOf(c)) rt->field.stampCapsule(x0, z0, x1, z1, radius, depth, surfaceOf(surface));
}
void drag(Ctx& c, float x0, float z0, float x1, float z1, float radius, float depth,
          float bermWidth, float bermHeight, int surface)
{
    if (TrailSystem::Runtime* rt = rtOf(c))
        rt->field.plowCapsule(x0, z0, x1, z1, radius, depth, bermWidth, bermHeight, surfaceOf(surface));
}
float depthAt(Ctx& c, float x, float z)
{
    TrailSystem::Runtime* rt = rtOf(c);
    return rt ? std::max(rt->field.sample(x, z), 0.0f) : 0.0f;
}
float heightAt(Ctx& c, float x, float z)
{
    TrailSystem::Runtime* rt = rtOf(c);
    return rt ? -rt->field.sample(x, z) * rt->settings.displacementMeters : 0.0f;
}
void clear(Ctx& c)
{
    if (TrailSystem::Runtime* rt = rtOf(c)) rt->field.clear();
}
bool save(Ctx& c)
{
    if (!c.world) return false;
    return ::HE::impl::save::setEntityState(kSaveSlot, TrailSystem::toJson(*c.world));
}
bool load(Ctx& c, float elapsedSeconds)
{
    if (!c.world || save::activeId().empty()) return false;
    const std::string json = save::entityState(kSaveSlot);
    if (json.empty()) { clear(c); return true; }   // a save written before trails existed, or never saved: clean ground
    const bool ok = TrailSystem::fromJson(*c.world, json, static_cast<double>(elapsedSeconds), weatherIn(c));
    if (!ok) HE_LOG_WARN(Script, "%s", "World.Trails.loadFromSaveGame: the save's trail slot is damaged, the trails were left as they are");
    return ok;
}
int pageCount(Ctx& c)
{
    TrailSystem::Runtime* rt = rtOf(c);
    return rt ? static_cast<int>(rt->field.pageCount()) : 0;
}
} // namespace trail

// ── Scene transitions ────────────────────────────────────────────────────────
namespace scene {
namespace {
std::vector<Request>& requests() { static std::vector<Request> q; return q; }
int& nextZone() { static int z = 1; return z; }
std::unordered_map<int, ZoneInfo>& zones() { static std::unordered_map<int, ZoneInfo> z; return z; }
bool& pendingLevel() { static bool p = false; return p; }
// Additive zones the app took (takeRequests) and has not noted yet. Cleared at
// the next take: a load that failed never notes its zone, and by then the app
// has run the batch it took.
std::unordered_set<int>& inFlight() { static std::unordered_set<int> z; return z; }
} // namespace
void load(const std::string& scenePath, bool hidden)
{ Request r; r.kind = (int)RequestKind::Switch; r.path = scenePath; r.hidden = hidden; requests().push_back(std::move(r)); }
int loadAdditive(const std::string& scenePath, bool hidden, const glm::vec3& position)
{
    Request r; r.kind = (int)RequestKind::Additive; r.path = scenePath; r.zone = nextZone()++;
    r.hidden = hidden; r.pos = position;
    requests().push_back(r);
    return r.zone;
}
void unloadZone(int zone)
{ Request r; r.kind = (int)RequestKind::UnloadZone; r.zone = zone; requests().push_back(std::move(r)); }
void activate()
{ Request r; r.kind = (int)RequestKind::Activate; requests().push_back(std::move(r)); }
void requestZoneVisible(int zone, bool visible)
{ Request r; r.kind = (int)RequestKind::ZoneVisible; r.zone = zone; r.flag = visible; requests().push_back(std::move(r)); }
void showZone(int zone) { requestZoneVisible(zone, true); }
void hideZone(int zone) { requestZoneVisible(zone, false); }
void requestZonePosition(int zone, const glm::vec3& p)
{ Request r; r.kind = (int)RequestKind::ZonePosition; r.zone = zone; r.pos = p; requests().push_back(std::move(r)); }
std::vector<Request> takeRequests()
{
    std::vector<Request> out = std::move(requests());
    requests().clear();
    inFlight().clear();
    for (const Request& r : out)
        if (r.kindOf() == RequestKind::Additive) inFlight().insert(r.zone);
    return out;
}

// ── Zone table (maintained by the app after executing requests) ──────────────
void noteZoneLoaded(int zone, ZoneInfo info) { inFlight().erase(zone); zones()[zone] = std::move(info); }
void noteZoneUnloaded(int zone)              { inFlight().erase(zone); zones().erase(zone); }
void clearZones()                            { zones().clear(); inFlight().clear(); }
const ZoneInfo* zoneInfo(int zone)
{
    auto it = zones().find(zone);
    return it == zones().end() ? nullptr : &it->second;
}
bool isZonePending(int zone)
{
    // Still queued: an Additive for it, no UnloadZone after it.
    bool pending = false;
    for (const Request& r : requests())
        if (r.zone == zone)
        {
            if (r.kindOf() == RequestKind::Additive)   pending = true;
            if (r.kindOf() == RequestKind::UnloadZone) pending = false;
        }
    // Or taken by the app and being loaded (noteZoneLoaded ends that).
    return pending || inFlight().count(zone) > 0;
}
void notePendingLevel(bool pending) { pendingLevel() = pending; }
bool hasPendingLevel()              { return pendingLevel(); }

std::vector<int> loadedZones()
{
    std::vector<int> out;
    out.reserve(zones().size());
    for (const auto& [id, z] : zones()) out.push_back(id);
    std::sort(out.begin(), out.end());
    return out;
}
std::string zoneScene(int zone)
{
    const ZoneInfo* z = zoneInfo(zone);
    return z ? z->path : std::string();
}
glm::vec3 zonePosition(Ctx& c, int zone)
{
    const ZoneInfo* z = zoneInfo(zone);
    if (!z || !c.world) return glm::vec3(0.0f);
    const auto e = (entt::entity)z->root;
    if (!c.world->registry().valid(e)) return glm::vec3(0.0f);
    const auto* t = c.world->registry().try_get<TransformComponent>(e);
    return t ? t->position : glm::vec3(0.0f);
}
void setZonePosition(Ctx& c, int zone, const glm::vec3& p)
{
    const ZoneInfo* z = zoneInfo(zone);
    if (!z || !c.world) return;
    const auto e = (entt::entity)z->root;
    if (!c.world->registry().valid(e)) return;
    // Children follow via the hierarchy's world-matrix composition — but only
    // what is DRAWN does. A physics representation is baked once, out of the
    // pose the entity had when it was built, and nothing re-derives it when an
    // ancestor moves: without the rebuild below a moved zone renders at its new
    // place and collides at its old one.
    c.world->registry().get_or_emplace<TransformComponent>(e).position = p;

    // Rebuild every zone body from the pose the entity has NOW. addEntity tears
    // the old representation down first, so this is a move, not a leak — at the
    // price of a dynamic body's velocity, which a zone placement is entitled to
    // drop. Gated on hasPhysics so the placement both applications do straight
    // after loading a zone (setZonePosition, THEN their addEntity pass) stays
    // the no-op it is today.
    if (c.physics)
    {
        auto& reg = c.world->registry();
        for (uint32_t id : z->entities)
            if (reg.valid((entt::entity)id) && c.physics->hasPhysics(id))
                c.physics->addEntity(*c.world, id);
    }
}
void setZoneVisible(Ctx& c, int zone, bool visible)
{
    const ZoneInfo* z = zoneInfo(zone);
    if (!z || !c.world) return;
    auto& reg = c.world->registry();
    for (uint32_t id : z->entities)
    {
        const auto e = (entt::entity)id;
        if (reg.valid(e)) setEntityVisible(reg, e, visible);
    }
}
std::vector<std::string> availableScenes(Ctx& c)
{
    std::vector<std::string> out;
    if (!c.content) return out;
    // Shipped builds: the packed scene index (a JSON string array).
    const auto bytes = c.content->readMountedEntry(sceneUuidForPath(kSceneIndexEntry));
    if (!bytes.empty())
    {
        const auto j = nlohmann::json::parse(bytes.begin(), bytes.end(), nullptr, false);
        if (j.is_array())
        {
            for (const auto& e : j) if (e.is_string()) out.push_back(e.get<std::string>());
            return out;
        }
    }
    // Dev builds: scan the project (parent of the content root) for .hescene.
    const std::string root = c.content->contentRoot();
    if (root.empty()) return out;
    const auto projRoot = std::filesystem::path(root).parent_path();
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(
        projRoot, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;
    while (!ec && it != end)
    {
        const bool regular = it->is_regular_file(ec);
        if (!ec && regular && it->path().extension() == ".hescene")
            out.push_back(it->path().lexically_relative(projRoot).generic_string());
        ec.clear();
        it.increment(ec);
    }
    std::sort(out.begin(), out.end());
    return out;
}
} // namespace scene

// ── String library ───────────────────────────────────────────────────────────
namespace str {
namespace {
// Bytes of the UTF-8 character at s[i]: 1..4, and 1 for a byte that does not
// start a well-formed sequence (a stray continuation, a truncated tail, an
// overlong lead), so invalid input still moves forward one character per byte.
size_t charLen(const std::string& s, size_t i, uint32_t* cp = nullptr)
{
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = b(i);
    size_t n = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3
             : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    if (n == 0 || i + n > s.size()) { if (cp) *cp = 0xFFFFFFFFu; return 1; }
    uint32_t v = n == 1 ? c : c & (0x7F >> n);
    for (size_t k = 1; k < n; ++k)
    {
        if ((b(i + k) & 0xC0) != 0x80) { if (cp) *cp = 0xFFFFFFFFu; return 1; }
        v = (v << 6) | (b(i + k) & 0x3F);
    }
    if (cp) *cp = v;
    return n;
}
// Byte offset of code point `index` (clamped to the end).
size_t byteOffset(const std::string& s, int index)
{
    size_t i = 0;
    for (int k = 0; k < index && i < s.size(); ++k) i += charLen(s, i);
    return i;
}
void append(std::string& out, uint32_t v)
{
    if (v < 0x80) out += static_cast<char>(v);
    else if (v < 0x800) { out += static_cast<char>(0xC0 | (v >> 6)); out += static_cast<char>(0x80 | (v & 0x3F)); }
    else if (v < 0x10000) { out += static_cast<char>(0xE0 | (v >> 12)); out += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (v & 0x3F)); }
    else { out += static_cast<char>(0xF0 | (v >> 18)); out += static_cast<char>(0x80 | ((v >> 12) & 0x3F));
           out += static_cast<char>(0x80 | ((v >> 6) & 0x3F)); out += static_cast<char>(0x80 | (v & 0x3F)); }
}
// Simple (one-to-one) case mapping, locale-independent on purpose: std::toupper
// follows the process locale and would change bytes inside a UTF-8 sequence.
// shortcut: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic only; the
// rest of Unicode passes through unchanged. Upgrade to a generated table from
// UnicodeData.txt when a game needs another script's case.
uint32_t toUpperCp(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c < 0x80) return c;
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7)) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x17F)
    {
        if (c == 0x131) return 'I';
        if (c == 0x17F) return 'S';
        const bool oddUpper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        if (c == 0x138 || c == 0x149) return c;                 // no capital
        return oddUpper ? ((c & 1) ? c : c - 1) : ((c & 1) ? c - 1 : c);
    }
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) return c - 32;  // Greek; final sigma stays
    if (c == 0x3C2) return 0x3A3;
    if (c >= 0x430 && c <= 0x44F) return c - 32;               // Cyrillic
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}
uint32_t toLowerCp(uint32_t c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 0x80) return c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7)) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c >= 0x100 && c <= 0x17F)
    {
        if (c == 0x130) return 'i';
        if (c == 0x138 || c == 0x149 || c == 0x17F || c == 0x131) return c;
        const bool oddUpper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        return oddUpper ? ((c & 1) ? c + 1 : c) : ((c & 1) ? c : c + 1);
    }
    if (c >= 0x391 && c <= 0x3A9 && c != 0x3A2) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}
std::string mapCase(const std::string& s, uint32_t (*fn)(uint32_t))
{
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();)
    {
        uint32_t cp = 0;
        const size_t n = charLen(s, i, &cp);
        if (cp == 0xFFFFFFFFu) out.append(s, i, n);   // an invalid byte stays as it was
        else append(out, fn(cp));
        i += n;
    }
    return out;
}
} // namespace

int length(const std::string& s)
{
    int n = 0;
    for (size_t i = 0; i < s.size(); i += charLen(s, i)) ++n;
    return n;
}
int byteLength(const std::string& s) { return (int)s.size(); }
std::string substring(const std::string& s, int start, int count)
{
    if (start < 0) { count += start; start = 0; }
    if (count <= 0) return {};
    const size_t b = byteOffset(s, start);
    if (b >= s.size()) return {};
    size_t e = b;
    for (int k = 0; k < count && e < s.size(); ++k) e += charLen(s, e);
    return s.substr(b, e - b);
}
bool equals(const std::string& a, const std::string& b)
{ return a == b; }
bool contains(const std::string& s, const std::string& needle)
{ return needle.empty() || s.find(needle) != std::string::npos; }
int find(const std::string& s, const std::string& needle)
{
    const size_t p = s.find(needle);
    if (p == std::string::npos) return -1;
    // A byte match that starts inside a character is still a match of the same
    // bytes; count the characters before it.
    int n = 0;
    for (size_t i = 0; i < p; i += charLen(s, i)) ++n;
    return n;
}
std::string replace(const std::string& s, const std::string& from, const std::string& to)
{
    if (from.empty()) return s;
    std::string out; out.reserve(s.size());
    size_t pos = 0;
    while (true)
    {
        const size_t hit = s.find(from, pos);
        if (hit == std::string::npos) { out.append(s, pos, std::string::npos); return out; }
        out.append(s, pos, hit - pos);
        out += to;
        pos = hit + from.size();
    }
}
std::string toUpper(std::string const& s) { return mapCase(s, &toUpperCp); }
std::string toLower(std::string const& s) { return mapCase(s, &toLowerCp); }
std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}
bool startsWith(const std::string& s, const std::string& p)
{ return s.size() >= p.size() && s.compare(0, p.size(), p) == 0; }
bool endsWith(const std::string& s, const std::string& p)
{ return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0; }
float toNumber(const std::string& s)
{
    char* end = nullptr;
    const float v = std::strtof(s.c_str(), &end);
    return end == s.c_str() ? 0.0f : v;
}
} // namespace str

// ── Math ─────────────────────────────────────────────────────────────────────
namespace math {
float sin(float x)   { return std::sin(x); }
float cos(float x)   { return std::cos(x); }
float tan(float x)   { return std::tan(x); }
float sqrt(float x)  { return std::sqrt(x); }
float abs(float x)   { return std::fabs(x); }
float floor(float x) { return std::floor(x); }
float ceil(float x)  { return std::ceil(x); }
float round(float x) { return std::round(x); }
float sign(float x)  { return (float)((x > 0.0f) - (x < 0.0f)); }
float pow(float b, float e) { return std::pow(b, e); }
float mod(float a, float b)
{
    if (b != 0.0f) return std::fmod(a, b);
    // The result stays 0 (not the NaN fmod would give), but a zero divisor is
    // said: the same row backs the HorizonCode Modulo node (both backends)
    // and Engine.Core.Math.mod in Lua and Python, so one line here covers every
    // frontend (Lua's own `%` is language semantics and stays as it is).
    // Under Script like the rest of the API — a
    // HorizonCode caller is attributed to its node by the exec site, not by
    // the category; a Lua caller must not read as HorizonCode.
    HE_LOG_ERROR(Script, "%s", "Core.Math.mod: modulo by zero — the result is 0");
    return 0.0f;
}
float atan2(float y, float x) { return std::atan2(y, x); }
float radians(float deg) { return glm::radians(deg); }
float degrees(float rad) { return glm::degrees(rad); }
float min(float a, float b) { return a < b ? a : b; }
float max(float a, float b) { return a > b ? a : b; }
float clamp(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
float lerp(float a, float b, float t)    { return a + (b - a) * t; }
float length(const glm::vec2& v)                   { return glm::length(v); }
float distance(const glm::vec2& a, const glm::vec2& b) { return glm::length(a - b); }
float     length3(const glm::vec3& v)   { return glm::length(v); }
float     distance3(const glm::vec3& a, const glm::vec3& b) { return glm::length(a - b); }
// glm::normalize divides by the length unconditionally, so a zero vector comes
// back as NaN and poisons everything downstream. Gameplay wants "no direction".
glm::vec3 normalize3(const glm::vec3& v)
{
    const float len = glm::length(v);
    return len > 1e-8f ? v / len : glm::vec3(0.0f);
}
float     dot3(const glm::vec3& a, const glm::vec3& b)   { return glm::dot(a, b); }
glm::vec3 cross(const glm::vec3& a, const glm::vec3& b)  { return glm::cross(a, b); }
// Bitwise: through uint32_t, so the two's-complement pattern is what gets
// operated on and no signed-overflow rule has a say. The casts are
// value-preserving both ways on every platform the engine builds for.
int bitAnd(int a, int b) { return (int)((uint32_t)a & (uint32_t)b); }
int bitOr(int a, int b)  { return (int)((uint32_t)a | (uint32_t)b); }
int bitXor(int a, int b) { return (int)((uint32_t)a ^ (uint32_t)b); }
int bitNot(int x)        { return (int)(~(uint32_t)x); }
// The shifts guard the count themselves (see EngineApi.h): C++ leaves a count
// outside 0..31 undefined, and a graph pin can carry any number. A negative
// count is the opposite shift, not an error — a script that computes
// `shiftLeft(x, -n)` gets what it wrote.
int shiftLeft(int x, int count)
{
    if (count < 0) return count == INT_MIN ? (x < 0 ? -1 : 0) : shiftRight(x, -count);
    if (count >= 32) return 0;
    return (int)((uint32_t)x << count);
}
int shiftRight(int x, int count)
{
    if (count < 0) return count == INT_MIN ? 0 : shiftLeft(x, -count);
    // Arithmetic: the sign bit slides in from the left, so a negative value
    // stays negative and saturates at -1 once every value bit has left.
    if (count >= 32) return x < 0 ? -1 : 0;
    if (x >= 0) return (int)((uint32_t)x >> count);
    // For negative x: shift the ones' complement (non-negative) and flip back —
    // the identity ~(~x >> n) == x >> n (arithmetic) without relying on the
    // implementation-defined pre-C++20 behaviour of a signed `>>`.
    return (int)~((uint32_t)~x >> count);
}
} // namespace math

// ── Random ───────────────────────────────────────────────────────────────────
namespace random {
static std::mt19937& gen() { static std::mt19937 g(0x9E3779B9u); return g; } // fixed default seed → reproducible
void  seed(uint32_t s)          { gen().seed(s); }
float value()                   { return std::uniform_real_distribution<float>(0.0f, 1.0f)(gen()); }
float range(float lo, float hi) { if (hi < lo) std::swap(lo, hi);
                                  return lo == hi ? lo : std::uniform_real_distribution<float>(lo, hi)(gen()); }
int   rangeInt(int lo, int hi)  { if (hi < lo) std::swap(lo, hi);
                                  return std::uniform_int_distribution<int>(lo, hi)(gen()); }
bool  chance(float p)           { return value() < (p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p)); }
} // namespace random

// ── Time / frame ─────────────────────────────────────────────────────────────
namespace time {
namespace {
struct Clock
{
    float    delta           = 0.0f;   // scaled — what deltaTime() answers
    float    unscaledDelta   = 0.0f;   // as the app measured it
    double   elapsed         = 0.0;    // sum of the SCALED deltas
    double   unscaledElapsed = 0.0;    // sum of the RAW deltas — runs through a pause
    uint64_t frame           = 0;
    float    scale           = 1.0f;   // AUTHORED scale; a pause never overwrites it
    uint32_t pauseReasons    = 0;      // bitset of PauseReason
    float    hitStop         = 0.0f;   // real-time seconds of freeze left
};
Clock& clk() { static Clock c; return c; }

float effectiveScaleOf(const Clock& c)
{
    return (c.pauseReasons != 0 || c.hitStop > 0.0f) ? 0.0f : c.scale;
}
}
// The scale is applied ONCE, here: elapsed accumulates the scaled delta, so a
// paused game's clock stands still and a script that integrates elapsed() sees
// the same time base as one integrating deltaTime().
//
// The hit-stop countdown burns REAL seconds and is decremented BEFORE the delta
// is formed — it has to be, because a window that counted down in game time
// could never end: it is the thing holding game time at zero.
void  advance(float dt)
{
    Clock& c = clk();
    c.unscaledDelta    = dt;
    c.unscaledElapsed += dt;
    if (c.hitStop > 0.0f) c.hitStop = std::max(0.0f, c.hitStop - dt);
    c.delta    = dt * effectiveScaleOf(c);
    c.elapsed += c.delta;
    ++c.frame;
}
void  reset()                    { clk() = Clock{}; }  // scale 1 again: play never starts paused
void  resetControls()
{
    Clock& c = clk();
    c.scale   = 1.0f;
    c.hitStop = 0.0f;
    // FocusLost survives: it belongs to the WINDOW, not to the scene. Clearing it
    // here would let a scene load resume a game whose window is still in the
    // background, and nothing would ever put the reason back — the focus event
    // that set it is long gone.
    c.pauseReasons &= (uint32_t)PauseReason::FocusLost;
}
float deltaTime()                { return clk().delta; }
float unscaledDeltaTime()        { return clk().unscaledDelta; }
double elapsed()                 { return clk().elapsed; }
double unscaledElapsed()         { return clk().unscaledElapsed; }
int   frameCount()               { return (int)clk().frame; }
void  setTimeScale(float scale)  { clk().scale = std::clamp(scale, 0.0f, kMaxTimeScale); }
float timeScale()                { return clk().scale; }
void  pause (PauseReason reason) { clk().pauseReasons |=  (uint32_t)reason; }
void  resume(PauseReason reason) { clk().pauseReasons &= ~(uint32_t)reason; }
bool  isPaused()                 { return clk().pauseReasons != 0; }
// Non-positive is a no-op rather than a clear: hitStop(0) from a graph that
// computed its duration should not cancel a freeze somebody else just started.
void  hitStop(float seconds)     { if (seconds > 0.0f) { Clock& c = clk(); c.hitStop = std::max(c.hitStop, seconds); } }
bool  isFrozen()                 { return clk().hitStop > 0.0f; }
float effectiveScale()           { return effectiveScaleOf(clk()); }
} // namespace time

// ── Player possession ────────────────────────────────────────────────────────
namespace player {
namespace {
struct Table
{
    // controller → possessed character. Small by construction (one entry per
    // local player), so a vector of pairs would do — the map is for the reverse
    // lookup staying honest when a controller possesses a different character.
    std::unordered_map<uint32_t, uint32_t> byController;
    std::vector<uint32_t>                  controllers;   // session order
};
Table& tbl() { static Table t; return t; }
}

void possess(uint32_t controller, uint32_t character)
{
    if (controller == 0) return;
    // One character has ONE controller: taking it away from whoever held it is
    // the whole point of possessing, and leaving both entries would make
    // controllerOf answer with whichever the map happened to hash first.
    if (character != 0)
        for (auto& [c, ch] : tbl().byController)
            if (ch == character && c != controller) ch = 0;
    tbl().byController[controller] = character;
}
void unpossess(uint32_t controller) { tbl().byController.erase(controller); }

uint32_t possessed(uint32_t controller)
{
    const auto it = tbl().byController.find(controller);
    return it != tbl().byController.end() ? it->second : 0u;
}
uint32_t controllerOf(uint32_t character)
{
    if (character == 0) return 0u;
    for (const auto& [c, ch] : tbl().byController)
        if (ch == character) return c;
    return 0u;
}
uint32_t controller() { return tbl().controllers.empty() ? 0u : tbl().controllers.front(); }
uint32_t character()  { return possessed(controller()); }
uint32_t controllerAt(int index)
{
    const auto& c = tbl().controllers;
    return index >= 0 && static_cast<size_t>(index) < c.size() ? c[static_cast<size_t>(index)] : 0u;
}
int localPlayerCount() { return static_cast<int>(tbl().controllers.size()); }

void setControllers(const std::vector<uint32_t>& controllers)
{ tbl().controllers = controllers; }
void clear() { tbl() = Table{}; }
} // namespace player

// ── Input ────────────────────────────────────────────────────────────────────
namespace input {
namespace {
struct Snapshot
{
    std::unordered_set<std::string> keys;
    uint32_t buttons = 0;
    glm::vec2 pos{0.0f}, delta{0.0f}, scroll{0.0f};
    bool  padConnected = false;
    float padAxes[SDL_GAMEPAD_AXIS_COUNT] = {};
    bool  padButtons[SDL_GAMEPAD_BUTTON_COUNT] = {};
    std::vector<TouchPoint> touches;
};
Snapshot& snap() { static Snapshot s; return s; }
}
void setMouse(const glm::vec2& p, const glm::vec2& d, uint32_t mask, const glm::vec2& sc)
{ Snapshot& s = snap(); s.pos = p; s.delta = d; s.buttons = mask; s.scroll = sc; }
void setKeysDown(const std::vector<std::string>& names)
{ Snapshot& s = snap(); s.keys.clear(); for (const auto& n : names) s.keys.insert(n); }
void clear() { snap() = Snapshot{}; }
bool      keyDown(const std::string& n) { return snap().keys.count(n) != 0; }
bool      mouseButton(int i)            { return i >= 0 && i < 32 && (snap().buttons & (1u << i)) != 0; }
glm::vec2 mousePosition()               { return snap().pos; }
glm::vec2 mouseDelta()                  { return snap().delta; }
glm::vec2 scrollDelta()                 { return snap().scroll; }
void setTouches(const std::vector<TouchPoint>& t) { snap().touches = t; }
const std::vector<TouchPoint>& touches() { return snap().touches; }
void pushSdlSnapshot(float dx, float dy, const glm::vec2& wheel)
{
    int n = 0;
    const bool* ks = SDL_GetKeyboardState(&n);
    std::vector<std::string> down;
    if (ks)
        for (int sc = 0; sc < n; ++sc)
            if (ks[sc]) { const char* name = SDL_GetScancodeName((SDL_Scancode)sc); if (name && name[0]) down.emplace_back(name); }
    float mx = 0.0f, my = 0.0f;
    const SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
    uint32_t buttons = 0;
    if (mb & SDL_BUTTON_MASK(SDL_BUTTON_LEFT))   buttons |= 1u << 0;
    if (mb & SDL_BUTTON_MASK(SDL_BUTTON_RIGHT))  buttons |= 1u << 1;
    if (mb & SDL_BUTTON_MASK(SDL_BUTTON_MIDDLE)) buttons |= 1u << 2;
    if (mb & SDL_BUTTON_MASK(SDL_BUTTON_X1))     buttons |= 1u << 3;
    if (mb & SDL_BUTTON_MASK(SDL_BUTTON_X2))     buttons |= 1u << 4;
    setMouse({ mx, my }, { dx, dy }, buttons, wheel);
    setKeysDown(down);
    // Touch screens only: a Mac trackpad is an "indirect" touch device, and its
    // fingers are the pointer the mouse already reports.
    std::vector<TouchPoint> touches;
    int devCount = 0;
    if (SDL_TouchID* devs = SDL_GetTouchDevices(&devCount))
    {
        for (int d = 0; d < devCount; ++d)
        {
            if (SDL_GetTouchDeviceType(devs[d]) != SDL_TOUCH_DEVICE_DIRECT) continue;
            int n = 0;
            if (SDL_Finger** fingers = SDL_GetTouchFingers(devs[d], &n))
            {
                for (int f = 0; f < n; ++f)
                    touches.push_back({ static_cast<int>(fingers[f]->id), { fingers[f]->x, fingers[f]->y } });
                SDL_free(fingers);
            }
        }
        SDL_free(devs);
    }
    setTouches(touches);
}
void setGamepad(bool connected,
                const float* axes, size_t axisCount,
                const bool* buttons, size_t buttonCount)
{
    Snapshot& s = snap();
    s.padConnected = connected;
    const size_t na = std::min(axisCount,   (size_t)SDL_GAMEPAD_AXIS_COUNT);
    const size_t nb = std::min(buttonCount, (size_t)SDL_GAMEPAD_BUTTON_COUNT);
    for (size_t i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i)
        s.padAxes[i] = (axes && i < na) ? axes[i] : 0.0f;
    for (size_t i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
        s.padButtons[i] = (buttons && i < nb) && buttons[i];
}
bool gamepadConnected() { return snap().padConnected; }
bool gamepadButton(const std::string& name)
{
    const SDL_GamepadButton b = SDL_GetGamepadButtonFromString(name.c_str());
    return b != SDL_GAMEPAD_BUTTON_INVALID && snap().padButtons[b];
}
float gamepadAxis(const std::string& name)
{
    const SDL_GamepadAxis a = SDL_GetGamepadAxisFromString(name.c_str());
    return a != SDL_GAMEPAD_AXIS_INVALID ? snap().padAxes[a] : 0.0f;
}

// Beside the Snapshot, not in it, for the reason the mode below gives: the
// snapshot is rewritten every frame, the sink and the gate's edges must not be.
namespace {
struct RumbleState
{
    RumbleSink sink;
    bool allowed    = false;
    bool gamePaused = false;
};
RumbleState& rumbleState() { static RumbleState r; return r; }

void stopPads()
{
    if (rumbleState().sink.stop) rumbleState().sink.stop();
}

// Seconds → SDL milliseconds. <= 0 (and NaN) is SDL's 0, "until stopped". A
// POSITIVE duration must never round to that 0 — a 0.0004 s tick asked for
// would turn into a buzz that never ends — so it is at least 1 ms, and at most
// SDL's own cap, which it would apply anyway.
uint32_t rumbleMs(float seconds)
{
    if (!(seconds > 0.0f)) return 0;
    const float ms = seconds * 1000.0f + 0.5f;
    if (ms >= 65535.0f) return 65535;
    return std::max<uint32_t>(1u, static_cast<uint32_t>(ms));
}
}

void setRumbleSink(RumbleSink sink) { rumbleState().sink = std::move(sink); }

void setRumbleGate(bool allowed, bool gamePaused)
{
    RumbleState& r = rumbleState();
    const bool closing = r.allowed && !allowed;
    const bool pausing = allowed && gamePaused && !r.gamePaused;
    r.allowed    = allowed;
    r.gamePaused = gamePaused;
    if (closing || pausing) stopPads();
}

bool rumble(float low, float high, float duration)
{
    const RumbleState& r = rumbleState();
    return r.allowed && r.sink.rumble && r.sink.rumble(low, high, rumbleMs(duration));
}

bool rumbleTriggers(float left, float right, float duration)
{
    const RumbleState& r = rumbleState();
    return r.allowed && r.sink.rumbleTriggers
        && r.sink.rumbleTriggers(left, right, rumbleMs(duration));
}

// Not gated: stopping is always safe, and a closed gate has already stopped.
void stopRumble() { stopPads(); }

// Beside the Snapshot for the same reason as the rumble state: installed once
// per session by the PlayerHost, never rewritten by a frame.
namespace {
BindingService& bindingService() { static BindingService s; return s; }
}

void setBindingService(BindingService service) { bindingService() = std::move(service); }

bool rebindBegin(const std::string& action, const std::string& device, size_t player)
{
    const BindingService& s = bindingService();
    return s.rebindBegin && s.rebindBegin(action, device, player);
}
void rebindCancel(size_t player)
{
    if (const BindingService& s = bindingService(); s.rebindCancel) s.rebindCancel(player);
}
bool isRebinding(size_t player)
{
    const BindingService& s = bindingService();
    return s.isRebinding && s.isRebinding(player);
}
std::string rebindConflict(size_t player)
{
    const BindingService& s = bindingService();
    return s.rebindConflict ? s.rebindConflict(player) : std::string();
}
std::string bindingName(const std::string& action, const std::string& device, size_t player)
{
    const BindingService& s = bindingService();
    return s.bindingName ? s.bindingName(action, device, player) : std::string();
}
void resetBindings(size_t player)
{
    if (const BindingService& s = bindingService(); s.resetBindings) s.resetBindings(player);
}
bool saveBindings(size_t player)
{
    const BindingService& s = bindingService();
    return s.saveBindings && s.saveBindings(player);
}

// The action states live beside the Snapshot rather than in it for the same
// reason the mode below does: the snapshot is overwritten by pushSdlSnapshot
// every frame, and that call comes from a different place (the app's frame)
// than the one that knows the actions (PlayerHost::tick). Two writers into one
// struct would have each wiping the other's half.
namespace {
std::vector<std::vector<ActionState>>& actions() { static std::vector<std::vector<ActionState>> a; return a; }
const ActionState* findAction(const std::string& name, size_t player)
{
    if (player >= actions().size()) return nullptr;
    for (const ActionState& a : actions()[player])
        if (a.name == name) return &a;
    return nullptr;
}
}
void setActions(std::vector<ActionState> states, size_t player)
{
    if (actions().size() <= player) actions().resize(player + 1);
    actions()[player] = std::move(states);
}
void clearActions() { actions().clear(); }
bool actionDown(const std::string& n, size_t p)     { const ActionState* a = findAction(n, p); return a && a->down; }
bool actionPressed(const std::string& n, size_t p)  { const ActionState* a = findAction(n, p); return a && a->pressed; }
bool actionReleased(const std::string& n, size_t p) { const ActionState* a = findAction(n, p); return a && a->released; }
float actionAxis(const std::string& n, size_t p)    { const ActionState* a = findAction(n, p); return a ? a->x : 0.0f; }
glm::vec2 actionAxis2D(const std::string& n, size_t p)
{ const ActionState* a = findAction(n, p); return a ? glm::vec2(a->x, a->y) : glm::vec2(0.0f); }

// Deliberately NOT part of Snapshot: the snapshot is this frame's readings and
// is overwritten wholesale every frame, while the mode is a decision that has to
// outlive the frame that made it. A mode inside Snapshot would be reset by the
// next pushSdlSnapshot, which is the bug this comment exists to prevent.
Mode& modeState() { static Mode m = Mode::GameAndUI; return m; }

void setMode(Mode m) { modeState() = m; }
Mode mode()          { return modeState(); }
} // namespace input

// ── Registry ─────────────────────────────────────────────────────────────────
namespace {

using P  = PinType;
using VV = std::vector<Value>;

// Value readers — tolerant of missing args (return the type's zero).
float       aF (const VV& a, size_t k) { return k < a.size() ? a[k].f   : 0.0f; }
// Double reads go by the value's OWN type, like aV3 below: the datetime/fs rows
// were Float-typed until the precision fix, and a C++ caller handing the
// registry a Float (or an Int from `os.time()`-shaped code) still means that
// number — reading `.d` unconditionally would turn it into 1970.
double      aD (const VV& a, size_t k)
{
    if (k >= a.size()) return 0.0;
    const Value& v = a[k];
    switch (v.type)
    {
        case P::Double: return v.d;
        case P::Float:  return (double)v.f;
        case P::Int:
        case P::Enum:   return (double)v.i;
        case P::Bool:   return v.b ? 1.0 : 0.0;
        default:        return 0.0;
    }
}
bool        aB (const VV& a, size_t k) { return k < a.size() ? a[k].b   : false; }
int         aI (const VV& a, size_t k) { return k < a.size() ? a[k].i   : 0; }
// A Ref pin carries its instance handle in `ref`, not in `i` — reading it as an
// int would silently hand every object reference through as 0.
uint32_t    aR (const VV& a, size_t k) { return k < a.size() ? a[k].ref : 0u; }
std::string aS (const VV& a, size_t k) { return k < a.size() ? a[k].s   : std::string(); }
// An Enum pin of an engine-defined enum (the registry key travels with the pin, so
// the editor draws it in the enum's name and a Switch on Enum can follow it).
ApiParam    enumP(const char* name, const char* typeName)
{
    ApiParam p{ name, P::Enum };
    p.typeName = typeName;
    return p;
}
// The matching result Value: the entry's number, typed as the enum.
Value       ofEnum(int entryValue, const char* typeName)
{
    Value v = Value::ofInt(entryValue);
    v.type     = P::Enum;
    v.typeName = typeName;
    return v;
}
// Engine:: enums (HE_ENGINE_ENUM, Engine/EngineTypes.h). The first use registers
// the enum with the TypeRegistry under its own key, so the editor, the Switch on
// Enum and the Lua/Python tables see exactly the C++ declaration.
template <typename E>
const char* engineEnumKey()
{
    static const char* key = []
    {
        const auto& d = enumDesc(E{});
        HE::EnumDef def;
        def.name      = d.name;
        def.assetPath = d.key;
        def.flags     = d.flags;
        for (size_t i = 0; i < d.entries.size(); ++i)
            def.entries.push_back({ d.entries[i], d.valueOf(i), {} });
        HE::TypeRegistry::instance().registerEngineEnum(std::move(def));
        return d.key.c_str();
    }();
    return key;
}
template <typename E> ApiParam engineEnumP(const char* name) { return enumP(name, engineEnumKey<E>()); }
// An asset pin (Thema 360): a String pin carrying the content-relative path, its
// typeName "asset:<AssetType name>" saying which kind — what the graph editor
// offers in its dropdown (HcEditorUtil::paramSourceOf) and what a script passes.
// Typed only for the editor: a wire from any String still connects.
ApiParam assetP(const char* name, HE::AssetType type)
{
    static std::deque<std::string> s_keys;
    std::string key = std::string("asset:") + HE::assetTypeName(type);
    const char* stable = nullptr;
    for (const std::string& k : s_keys) if (k == key) stable = k.c_str();
    if (!stable) { s_keys.push_back(std::move(key)); stable = s_keys.back().c_str(); }
    ApiParam p{ name, P::String };
    p.typeName = stable;
    return p;
}
// An Object pin (Scripting.md, answer 100): a Ref pin typed handle:Object, so a
// Player, a Widget or Get Self wires in. A script may hand it an Engine.Entity,
// which arrives as an Int: then it is that entity's Object (C++'s implicit
// Entity → Object), the entity kept so a script-only entity can subscribe.
ApiParam objectP(const char* name)
{
    ApiParam p{ name, P::Ref };
    p.handle = "Object";
    return p;
}
::Engine::Object aObj(const VV& a, size_t k)
{
    if (k >= a.size()) return {};
    if (a[k].type == P::Int) return ::Engine::Object(::Engine::Entity(static_cast<uint32_t>(a[k].i)));
    return ::Engine::Object(a[k].ref);
}
Value ofObject(const ::Engine::Object& o) { return Value::ofRef(o.id()); }
template <typename E> E        aE(const VV& a, size_t k) { return static_cast<E>(aI(a, k)); }
template <typename E> Value    ofEngineEnum(E v) { return ofEnum(static_cast<int>(v), engineEnumKey<E>()); }
template <typename E> Value    ofEngineEnums(const std::vector<E>& v)
{
    Value arr = Value::ofArray(P::Enum, engineEnumKey<E>());
    for (E e : v) arr.items.push_back(ofEngineEnum(e));
    return arr;
}
// The four rows of one mode feature of the public API (Rendering.<Tech>.<Feature>:
// isAvailable, availableModes, setMode, mode). Ids and C++ paths are built from the
// feature's path, so they need storage that outlives the table.
const char* internStr(std::string s)
{
    static std::deque<std::string> s_strings;
    s_strings.push_back(std::move(s));
    return s_strings.back().c_str();
}
template <typename Mode>
void addModeRows(std::vector<ApiFn>& t, const std::string& path, bool (*isAvailable)(),
                 std::vector<Mode> (*availableModes)(), void (*setMode)(Mode), Mode (*mode)())
{
    std::string cpp = "Engine::" + path;
    for (size_t at = cpp.find('.'); at != std::string::npos; at = cpp.find('.', at)) cpp.replace(at, 1, "::");
    ApiParam modesOut = engineEnumP<Mode>("modes");
    modesOut.isArray = true;
    t.push_back({ internStr(path + ".isAvailable"), "Rendering", false, {}, {{"available", P::Bool}},
        internStr(cpp + "::isAvailable"),
        [isAvailable](Ctx&, const VV&){ return VV{ Value::ofBool(isAvailable()) }; } });
    t.push_back({ internStr(path + ".availableModes"), "Rendering", false, {}, { modesOut },
        internStr(cpp + "::availableModes"),
        [availableModes](Ctx&, const VV&){ return VV{ ofEngineEnums(availableModes()) }; } });
    t.push_back({ internStr(path + ".setMode"), "Rendering", true, { engineEnumP<Mode>("mode") }, {},
        internStr(cpp + "::setMode"),
        [setMode](Ctx&, const VV& a){ setMode(aE<Mode>(a, 0)); return VV{}; } });
    t.push_back({ internStr(path + ".mode"), "Rendering", false, {}, { engineEnumP<Mode>("mode") },
        internStr(cpp + "::mode"),
        [mode](Ctx&, const VV&){ return VV{ ofEngineEnum(mode()) }; } });
}

glm::vec2   aV2(const VV& a, size_t k) { return k < a.size() ? a[k].v2  : glm::vec2(0.0f); }
// Vector reads go by the value's OWN type, not by one hard-coded field. These
// rows used to be Color-typed (Color doubled as the vec3 type), so a caller may
// still hand over a Color — from a graph authored back then, or from Lua/Python
// passing four numbers. Reading `.col` unconditionally would return zeros for
// the Vec3 values every current caller sends.
glm::vec3   aV3(const VV& a, size_t k)
{
    if (k >= a.size()) return glm::vec3(0.0f);
    const Value& v = a[k];
    switch (v.type)
    {
        case P::Vec3:  return v.v3;
        case P::Vec4:  return glm::vec3(v.v4);
        case P::Color: return glm::vec3(v.col);
        default:       return glm::vec3(0.0f);
    }
}
glm::vec4   aV4(const VV& a, size_t k)
{
    if (k >= a.size()) return glm::vec4(0.0f);
    const Value& v = a[k];
    switch (v.type)
    {
        case P::Vec4:  return v.v4;
        case P::Color: return v.col;
        case P::Vec3:  return glm::vec4(v.v3, 0.0f);
        default:       return glm::vec4(0.0f);
    }
}
Value       v3 (const glm::vec3& v)    { return Value::ofVec3(v); }
// An RGB colour. It is three floats like a vector, but it stays a Color pin so
// the editor offers a colour picker for it — and it is opaque, because that is
// what a colour without an alpha channel means.
Value       rgb(const glm::vec3& v)    { return Value::ofColor(glm::vec4(v, 1.0f)); }

} // namespace

const std::vector<ApiFn>& registry()
{
    static const std::vector<ApiFn> table = []
    {
        std::vector<ApiFn> t;

        // ── Public engine API (Thema 360): Engine::<Module>::<Submodule>. The id is
        // the C++ path with '.' (scripts spell it the same, under the root Engine).
        {
            namespace R = ::Engine::Rendering;
            t.push_back({ "Rendering.activeUpscaler", "Rendering", false, {}, { engineEnumP<R::Upscaler>("upscaler") },
                "Engine::Rendering::activeUpscaler",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(R::activeUpscaler()) }; } });
            ApiParam upscalersOut = engineEnumP<R::Upscaler>("upscalers");
            upscalersOut.isArray = true;
            t.push_back({ "Rendering.availableUpscalers", "Rendering", false, {}, { upscalersOut },
                "Engine::Rendering::availableUpscalers",
                [](Ctx&, const VV&){ return VV{ ofEngineEnums(R::availableUpscalers()) }; } });
            t.push_back({ "Rendering.setActiveUpscaler", "Rendering", true, { engineEnumP<R::Upscaler>("upscaler") }, {},
                "Engine::Rendering::setActiveUpscaler",
                [](Ctx&, const VV& a){ R::setActiveUpscaler(aE<R::Upscaler>(a, 0)); return VV{}; } });
#define HE_MODE_ROWS(TECH, FEATURE)                                                                 \
            addModeRows<R::TECH::TECH##FEATURE##Mode>(t, "Rendering." #TECH "." #FEATURE,         \
                &R::TECH::FEATURE::isAvailable, &R::TECH::FEATURE::availableModes,                 \
                &R::TECH::FEATURE::setMode, &R::TECH::FEATURE::mode);
            HE_MODE_ROWS(DLSS, Upscaling)    HE_MODE_ROWS(DLSS, FrameGen)    HE_MODE_ROWS(DLSS, LowLatency)
            HE_MODE_ROWS(FSR, Upscaling)     HE_MODE_ROWS(FSR, FrameGen)     HE_MODE_ROWS(FSR, LowLatency)
            HE_MODE_ROWS(XeSS, Upscaling)    HE_MODE_ROWS(XeSS, FrameGen)    HE_MODE_ROWS(XeSS, LowLatency)
            HE_MODE_ROWS(MetalFX, Upscaling) HE_MODE_ROWS(MetalFX, FrameGen)
#undef HE_MODE_ROWS
            namespace FG = R::DLSS::FrameGen;
            t.push_back({ "Rendering.DLSS.FrameGen.isDynamicAvailable", "Rendering", false, {}, {{"available", P::Bool}},
                "Engine::Rendering::DLSS::FrameGen::isDynamicAvailable",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(FG::isDynamicAvailable()) }; } });
            t.push_back({ "Rendering.DLSS.FrameGen.setDynamic", "Rendering", true, {{"on", P::Bool}}, {},
                "Engine::Rendering::DLSS::FrameGen::setDynamic",
                [](Ctx&, const VV& a){ FG::setDynamic(aB(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.DLSS.FrameGen.isDynamic", "Rendering", false, {}, {{"on", P::Bool}},
                "Engine::Rendering::DLSS::FrameGen::isDynamic",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(FG::isDynamic()) }; } });
        }
        // Engine::Localization: the game's texts by key, in the player's language (Localization.md).
        {
            namespace L = ::Engine::Localization;
            const auto list = [](const std::vector<std::string>& in) { Value out = Value::ofArray(P::String); for (const std::string& s : in) out.items.push_back(Value::ofString(s)); return VV{ out }; };
            const auto args = [](const VV& a, size_t i) { std::vector<std::string> out; if (i < a.size()) for (const Value& v : a[i].items) out.push_back(v.s); return out; };
            ApiParam argsIn{ "args", P::String };              argsIn.isArray = true;
            ApiParam languagesOut{ "languages", P::String };   languagesOut.isArray = true;
            t.push_back({ "Localization.language", "Localization", false, {}, {{"language", P::String}}, "Engine::Localization::language",
                [](Ctx&, const VV&){ return VV{ Value::ofString(L::language()) }; } });
            t.push_back({ "Localization.setLanguage", "Localization", true, {{"language", P::String}}, {{"ok", P::Bool}}, "Engine::Localization::setLanguage",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(L::setLanguage(aS(a, 0))) }; } });
            t.push_back({ "Localization.languages", "Localization", false, {}, { languagesOut }, "Engine::Localization::languages",
                [list](Ctx&, const VV&){ return list(L::languages()); } });
            t.push_back({ "Localization.systemLanguages", "Localization", false, {}, { languagesOut }, "Engine::Localization::systemLanguages",
                [list](Ctx&, const VV&){ return list(L::systemLanguages()); } });
            t.push_back({ "Localization.nativeName", "Localization", false, {{"language", P::String}}, {{"name", P::String}}, "Engine::Localization::nativeName",
                [](Ctx&, const VV& a){ return VV{ Value::ofString(L::nativeName(aS(a, 0))) }; } });
            t.push_back({ "Localization.hasKey", "Localization", false, {{"key", P::String}}, {{"has", P::Bool}}, "Engine::Localization::hasKey",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(L::hasKey(aS(a, 0))) }; } });
            t.push_back({ "Localization.text", "Localization", false, { {"key", P::String}, argsIn }, {{"text", P::String}}, "Engine::Localization::text",
                [args](Ctx&, const VV& a){ return VV{ Value::ofString(L::text(aS(a, 0), args(a, 1))) }; } });
            t.push_back({ "Localization.live", "Localization", false, { {"key", P::String}, argsIn }, {{"text", P::String}}, "Engine::Localization::live",
                [args](Ctx&, const VV& a){ return VV{ Value::ofString(L::live(aS(a, 0), args(a, 1))) }; } });
            t.push_back({ "Localization.formatNumber", "Localization", false, { {"value", P::Double}, {"decimals", P::Int} }, {{"text", P::String}}, "Engine::Localization::formatNumber",
                [](Ctx&, const VV& a){ return VV{ Value::ofString(L::formatNumber(aD(a, 0), a.size() > 1 ? static_cast<int>(aI(a, 1)) : -1)) }; } });
        }
        // Engine::Settings: the player's settings, an options menu's rows (Settings.md).
        {
            namespace S  = ::Engine::Settings;
            namespace G  = ::Engine::Settings::Graphics;
            namespace Au = ::Engine::Settings::Audio;
            namespace D  = ::Engine::Settings::Display;
            namespace Co = ::Engine::Settings::Controls;
            t.push_back({ "Settings.save", "Settings", true, {}, {{"ok", P::Bool}}, "Engine::Settings::save",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(S::save()) }; } });
            t.push_back({ "Settings.reset", "Settings", true, {}, {}, "Engine::Settings::reset",
                [](Ctx&, const VV&){ S::reset(); return VV{}; } });

            t.push_back({ "Settings.Graphics.level", "Graphics", false, { engineEnumP<G::QualitySetting>("area") },
                { engineEnumP<G::QualityLevel>("level") }, "Engine::Settings::Graphics::level",
                [](Ctx&, const VV& a){ return VV{ ofEngineEnum(G::level(aE<G::QualitySetting>(a, 0))) }; } });
            t.push_back({ "Settings.Graphics.setLevel", "Graphics", true,
                { engineEnumP<G::QualitySetting>("area"), engineEnumP<G::QualityLevel>("level") }, {{"ok", P::Bool}},
                "Engine::Settings::Graphics::setLevel",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(G::setLevel(aE<G::QualitySetting>(a, 0), aE<G::QualityLevel>(a, 1))) }; } });
            t.push_back({ "Settings.Graphics.value", "Graphics", false, { engineEnumP<G::QualityField>("field") },
                {{"value", P::Float}}, "Engine::Settings::Graphics::value",
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(G::value(aE<G::QualityField>(a, 0))) }; } });
            t.push_back({ "Settings.Graphics.setValue", "Graphics", true,
                { engineEnumP<G::QualityField>("field"), {"value", P::Float} }, {{"ok", P::Bool}},
                "Engine::Settings::Graphics::setValue",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(G::setValue(aE<G::QualityField>(a, 0), aF(a, 1))) }; } });
            t.push_back({ "Settings.Graphics.renderScale", "Graphics", false, {}, {{"scale", P::Float}},
                "Engine::Settings::Graphics::renderScale",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(G::renderScale()) }; } });
            t.push_back({ "Settings.Graphics.setRenderScale", "Graphics", true, {{"scale", P::Float}}, {},
                "Engine::Settings::Graphics::setRenderScale",
                [](Ctx&, const VV& a){ G::setRenderScale(aF(a, 0)); return VV{}; } });
            t.push_back({ "Settings.Graphics.isAutoQuality", "Graphics", false, {}, {{"enabled", P::Bool}},
                "Engine::Settings::Graphics::isAutoQuality",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(G::isAutoQuality()) }; } });
            t.push_back({ "Settings.Graphics.setAutoQuality", "Graphics", true, {{"enabled", P::Bool}}, {{"ok", P::Bool}},
                "Engine::Settings::Graphics::setAutoQuality",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(G::setAutoQuality(aB(a, 0))) }; } });
            t.push_back({ "Settings.Graphics.autoQualityLevel", "Graphics", false, {}, { engineEnumP<G::QualityLevel>("level") },
                "Engine::Settings::Graphics::autoQualityLevel",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(G::autoQualityLevel()) }; } });
            t.push_back({ "Settings.Graphics.recommendedLevel", "Graphics", false, {}, { engineEnumP<G::QualityLevel>("level") },
                "Engine::Settings::Graphics::recommendedLevel",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(G::recommendedLevel()) }; } });
            t.push_back({ "Settings.Graphics.recommendedLevelReason", "Graphics", false, {}, {{"text", P::String}},
                "Engine::Settings::Graphics::recommendedLevelReason",
                [](Ctx&, const VV&){ return VV{ Value::ofString(G::recommendedLevelReason()) }; } });

            // A bus is its name: a String pin typed for the editor's project-bus dropdown.
            ApiParam busIn{ "bus", P::String };
            busIn.typeName = kAudioBusTypeName;
            ApiParam busesOut{ "buses", P::String, /*isArray=*/true };
            busesOut.typeName = kAudioBusTypeName;
            t.push_back({ "Settings.Audio.setVolume", "Audio", true, { busIn, {"volume", P::Float} }, {},
                "Engine::Settings::Audio::setVolume",
                [](Ctx&, const VV& a){ Au::setVolume(::Engine::Audio::AudioBus(aS(a, 0), ::Engine::Audio::AudioBus::Unchecked{}), aF(a, 1)); return VV{}; } });
            t.push_back({ "Settings.Audio.volume", "Audio", false, { busIn }, {{"volume", P::Float}},
                "Engine::Settings::Audio::volume",
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Au::volume(::Engine::Audio::AudioBus(aS(a, 0), ::Engine::Audio::AudioBus::Unchecked{}))) }; } });
            t.push_back({ "Settings.Audio.buses", "Audio", false, {}, { busesOut }, "Engine::Settings::Audio::buses",
                [](Ctx&, const VV&){
                    Value arr = Value::ofArray(P::String, kAudioBusTypeName);
                    for (const auto& b : Au::buses()) arr.items.push_back(Value::ofString(b.name()));
                    return VV{ std::move(arr) }; } });

            t.push_back({ "Settings.Display.setWindowMode", "Display", true, { engineEnumP<D::WindowMode>("mode") }, {},
                "Engine::Settings::Display::setWindowMode",
                [](Ctx&, const VV& a){ D::setWindowMode(aE<D::WindowMode>(a, 0)); return VV{}; } });
            t.push_back({ "Settings.Display.windowMode", "Display", false, {}, { engineEnumP<D::WindowMode>("mode") },
                "Engine::Settings::Display::windowMode",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(D::windowMode()) }; } });
            // DisplayResolution is the built-in struct (items in definition order:
            // width, height, refreshRate).
            auto resValue = [](const D::DisplayResolution& r)
            {
                Value v = HE::TypeRegistry::instance().makeDefaultValue(HE::kDisplayResolutionStruct);
                if (v.items.size() == 3)
                {
                    v.items[0] = Value::ofInt(r.width);
                    v.items[1] = Value::ofInt(r.height);
                    v.items[2] = Value::ofFloat(r.refreshRate);
                }
                return v;
            };
            ApiParam resIn{ "resolution", P::Struct };
            resIn.typeName = HE::kDisplayResolutionStruct;
            ApiParam resOut = resIn;
            ApiParam resList{ "resolutions", P::Struct, /*isArray=*/true };
            resList.typeName = HE::kDisplayResolutionStruct;
            t.push_back({ "Settings.Display.setResolution", "Display", true, { resIn }, {},
                "Engine::Settings::Display::setResolution",
                [](Ctx&, const VV& a){
                    D::DisplayResolution r;
                    if (!a.empty() && a[0].items.size() == 3)
                        r = { a[0].items[0].i, a[0].items[1].i, a[0].items[2].f };
                    D::setResolution(r);
                    return VV{}; } });
            t.push_back({ "Settings.Display.resolution", "Display", false, {}, { resOut },
                "Engine::Settings::Display::resolution",
                [resValue](Ctx&, const VV&){ return VV{ resValue(D::resolution()) }; } });
            t.push_back({ "Settings.Display.availableResolutions", "Display", false, {}, { resList },
                "Engine::Settings::Display::availableResolutions",
                [resValue](Ctx&, const VV&){
                    Value arr = Value::ofArray(P::Struct, HE::kDisplayResolutionStruct);
                    for (const auto& r : D::availableResolutions()) arr.items.push_back(resValue(r));
                    return VV{ std::move(arr) }; } });
            t.push_back({ "Settings.Display.setVSync", "Display", true, {{"enabled", P::Bool}}, {},
                "Engine::Settings::Display::setVSync",
                [](Ctx&, const VV& a){ D::setVSync(aB(a, 0)); return VV{}; } });
            t.push_back({ "Settings.Display.isVSyncEnabled", "Display", false, {}, {{"enabled", P::Bool}},
                "Engine::Settings::Display::isVSyncEnabled",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(D::isVSyncEnabled()) }; } });

            auto floatPair = [&](const char* set, const char* get, const char* name, void(*setFn)(float), float(*getFn)())
            {
                t.push_back({ internStr(std::string("Settings.Controls.") + set), "Controls", true, {{name, P::Float}}, {},
                    internStr(std::string("Engine::Settings::Controls::") + set),
                    [setFn](Ctx&, const VV& a){ setFn(aF(a, 0)); return VV{}; } });
                t.push_back({ internStr(std::string("Settings.Controls.") + get), "Controls", false, {}, {{name, P::Float}},
                    internStr(std::string("Engine::Settings::Controls::") + get),
                    [getFn](Ctx&, const VV&){ return VV{ Value::ofFloat(getFn()) }; } });
            };
            auto boolPair = [&](const char* set, const char* get, void(*setFn)(bool), bool(*getFn)())
            {
                t.push_back({ internStr(std::string("Settings.Controls.") + set), "Controls", true, {{"invert", P::Bool}}, {},
                    internStr(std::string("Engine::Settings::Controls::") + set),
                    [setFn](Ctx&, const VV& a){ setFn(aB(a, 0)); return VV{}; } });
                t.push_back({ internStr(std::string("Settings.Controls.") + get), "Controls", false, {}, {{"invert", P::Bool}},
                    internStr(std::string("Engine::Settings::Controls::") + get),
                    [getFn](Ctx&, const VV&){ return VV{ Value::ofBool(getFn()) }; } });
            };
            floatPair("setStickDeadzone", "stickDeadzone", "deadzone", &Co::setStickDeadzone, &Co::stickDeadzone);
            floatPair("setStickLookSensitivity", "stickLookSensitivity", "scale",
                      &Co::setStickLookSensitivity, &Co::stickLookSensitivity);
            boolPair("setStickLookInvertY", "isStickLookInvertY", &Co::setStickLookInvertY, &Co::isStickLookInvertY);
            floatPair("setMouseLookSensitivity", "mouseLookSensitivity", "scale",
                      &Co::setMouseLookSensitivity, &Co::mouseLookSensitivity);
            boolPair("setMouseLookInvertY", "isMouseLookInvertY", &Co::setMouseLookInvertY, &Co::isMouseLookInvertY);
        }
        // Engine::Core: the language-level utilities (Core.md). Rows built from
        // one function each share a helper per shape; the id and the C++ path are
        // spelled once, "Core.<Sub>.<fn>" ↔ "Engine::Core::<Sub>::<fn>".
        {
            auto cpp = [](const char* id) {
                std::string s = std::string("Engine::") + id;
                for (size_t p; (p = s.find('.')) != std::string::npos;) s.replace(p, 1, "::");
                return internStr(s);
            };
            auto row = [&](const char* id, bool exec, std::vector<ApiParam> in, std::vector<ApiParam> out,
                           std::function<VV(Ctx&, const VV&)> fn) {
                const char* sub = internStr(std::string(id).substr(5, std::string(id).find('.', 5) - 5));
                t.push_back({ id, sub, exec, std::move(in), std::move(out), cpp(id), std::move(fn) });
            };

            namespace Lg = ::Engine::Core::Log;
            row("Core.Log.info", true, {{"message", P::String}}, {},
                [](Ctx&, const VV& a){ Lg::info(aS(a, 0)); return VV{}; });
            row("Core.Log.warning", true, {{"message", P::String}}, {},
                [](Ctx&, const VV& a){ Lg::warning(aS(a, 0)); return VV{}; });
            row("Core.Log.error", true, {{"message", P::String}}, {},
                [](Ctx&, const VV& a){ Lg::error(aS(a, 0)); return VV{}; });

            // Time: the getters are pure (constant within a frame); whatever changes
            // the clock is exec. Pause/resume take no reason: a script's pause must
            // not be able to lift the one the window set when it lost focus.
            namespace Tm = ::Engine::Core::Time;
            auto timeF = [&](const char* id, const char* out, float (*fn)()) {
                row(id, false, {}, {{out, P::Float}}, [fn](Ctx&, const VV&){ return VV{ Value::ofFloat(fn()) }; }); };
            auto timeB = [&](const char* id, const char* out, bool (*fn)()) {
                row(id, false, {}, {{out, P::Bool}}, [fn](Ctx&, const VV&){ return VV{ Value::ofBool(fn()) }; }); };
            timeF("Core.Time.deltaTime", "dt", &Tm::deltaTime);
            timeF("Core.Time.unscaledDeltaTime", "dt", &Tm::unscaledDeltaTime);
            row("Core.Time.elapsed", false, {}, {{"seconds", P::Double}},
                [](Ctx&, const VV&){ return VV{ Value::ofDouble(Tm::elapsed()) }; });
            row("Core.Time.unscaledElapsed", false, {}, {{"seconds", P::Double}},
                [](Ctx&, const VV&){ return VV{ Value::ofDouble(Tm::unscaledElapsed()) }; });
            row("Core.Time.frameCount", false, {}, {{"frame", P::Int}},
                [](Ctx&, const VV&){ return VV{ Value::ofInt(Tm::frameCount()) }; });
            row("Core.Time.setTimeScale", true, {{"scale", P::Float}}, {},
                [](Ctx&, const VV& a){ Tm::setTimeScale(aF(a, 0)); return VV{}; });
            timeF("Core.Time.timeScale", "scale", &Tm::timeScale);
            timeF("Core.Time.effectiveScale", "scale", &Tm::effectiveScale);
            row("Core.Time.pause", true, {}, {}, [](Ctx&, const VV&){ Tm::pause(); return VV{}; });
            row("Core.Time.resume", true, {}, {}, [](Ctx&, const VV&){ Tm::resume(); return VV{}; });
            timeB("Core.Time.isPaused", "paused", &Tm::isPaused);
            row("Core.Time.hitStop", true, {{"seconds", P::Float}}, {},
                [](Ctx&, const VV& a){ Tm::hitStop(aF(a, 0)); return VV{}; });
            timeB("Core.Time.isFrozen", "frozen", &Tm::isFrozen);

            // Timers: unpermissioned on purpose (a timer reaches nothing; what it
            // fires is this application's own graph). On Timer carries the id back.
            namespace Ti = ::Engine::Core::Timer;
            ApiParam timerIn{ "timer", P::Int };
            timerIn.handle = "Timer";
            const ApiParam timerOut = timerIn;
            row("Core.Timer.after", true, {{"seconds", P::Float}}, { timerOut },
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Ti::after(aF(a, 0)).id())) }; });
            row("Core.Timer.every", true, {{"seconds", P::Float}}, { timerOut },
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Ti::every(aF(a, 0)).id())) }; });
            row("Core.Timer.cancel", true, { timerIn }, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Ti::cancel(static_cast<uint32_t>(aI(a, 0)))) }; });
            row("Core.Timer.isActive", false, { timerIn }, {{"active", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Ti::isActive(static_cast<uint32_t>(aI(a, 0)))) }; });
            row("Core.Timer.cancelAll", true, {}, {}, [](Ctx&, const VV&){ Ti::cancelAll(); return VV{}; });

            // Math (pure). Bitwise rows stay on Int pins: a Float pin would round
            // every pattern above 2^24.
            namespace Ma = ::Engine::Core::Math;
            auto unary = [&](const char* id, float (*fn)(float), const char* p0 = "x") {
                row(id, false, {{p0, P::Float}}, {{"result", P::Float}},
                    [fn](Ctx&, const VV& a){ return VV{ Value::ofFloat(fn(aF(a, 0))) }; }); };
            auto binary = [&](const char* id, float (*fn)(float, float), const char* p0, const char* p1) {
                row(id, false, {{p0, P::Float}, {p1, P::Float}}, {{"result", P::Float}},
                    [fn](Ctx&, const VV& a){ return VV{ Value::ofFloat(fn(aF(a, 0), aF(a, 1))) }; }); };
            auto binaryI = [&](const char* id, int (*fn)(int, int), const char* p0, const char* p1) {
                row(id, false, {{p0, P::Int}, {p1, P::Int}}, {{"result", P::Int}},
                    [fn](Ctx&, const VV& a){ return VV{ Value::ofInt(fn(aI(a, 0), aI(a, 1))) }; }); };
            unary("Core.Math.sin", &Ma::sin);     unary("Core.Math.cos", &Ma::cos);
            unary("Core.Math.tan", &Ma::tan);     unary("Core.Math.sqrt", &Ma::sqrt);
            unary("Core.Math.abs", &Ma::abs);     unary("Core.Math.floor", &Ma::floor);
            unary("Core.Math.ceil", &Ma::ceil);   unary("Core.Math.round", &Ma::round);
            unary("Core.Math.sign", &Ma::sign);
            unary("Core.Math.radians", &Ma::radians, "degrees");
            unary("Core.Math.degrees", &Ma::degrees, "radians");
            binary("Core.Math.atan2", &Ma::atan2, "y", "x");
            binary("Core.Math.pow", &Ma::pow, "base", "exp");
            binary("Core.Math.mod", &Ma::mod, "a", "b");
            binary("Core.Math.min", &Ma::min, "a", "b");
            binary("Core.Math.max", &Ma::max, "a", "b");
            row("Core.Math.clamp", false, {{"x", P::Float}, {"lo", P::Float}, {"hi", P::Float}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::clamp(aF(a, 0), aF(a, 1), aF(a, 2))) }; });
            row("Core.Math.lerp", false, {{"a", P::Float}, {"b", P::Float}, {"t", P::Float}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::lerp(aF(a, 0), aF(a, 1), aF(a, 2))) }; });
            binaryI("Core.Math.bitAnd", &Ma::bitAnd, "a", "b");
            binaryI("Core.Math.bitOr", &Ma::bitOr, "a", "b");
            binaryI("Core.Math.bitXor", &Ma::bitXor, "a", "b");
            row("Core.Math.bitNot", false, {{"x", P::Int}}, {{"result", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(Ma::bitNot(aI(a, 0))) }; });
            binaryI("Core.Math.shiftLeft", &Ma::shiftLeft, "x", "count");
            binaryI("Core.Math.shiftRight", &Ma::shiftRight, "x", "count");
            // length/distance are Vec2/Vec3 overloads in C++; a row names one
            // function, so the Vec3 rows are their length3/distance3 twins.
            row("Core.Math.length", false, {{"v", P::Vec2}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::length(aV2(a, 0))) }; });
            row("Core.Math.distance", false, {{"a", P::Vec2}, {"b", P::Vec2}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::distance(aV2(a, 0), aV2(a, 1))) }; });
            row("Core.Math.length3", false, {{"v", P::Vec3}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::length3(aV3(a, 0))) }; });
            row("Core.Math.distance3", false, {{"a", P::Vec3}, {"b", P::Vec3}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::distance3(aV3(a, 0), aV3(a, 1))) }; });
            row("Core.Math.normalize", false, {{"v", P::Vec3}}, {{"result", P::Vec3}},
                [](Ctx&, const VV& a){ return VV{ v3(Ma::normalize(aV3(a, 0))) }; });
            row("Core.Math.dot", false, {{"a", P::Vec3}, {"b", P::Vec3}}, {{"result", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ma::dot(aV3(a, 0), aV3(a, 1))) }; });
            row("Core.Math.cross", false, {{"a", P::Vec3}, {"b", P::Vec3}}, {{"result", P::Vec3}},
                [](Ctx&, const VV& a){ return VV{ v3(Ma::cross(aV3(a, 0), aV3(a, 1))) }; });

            // Random: stateful, so exec, and a HorizonCode node caches one draw per run.
            namespace Rn = ::Engine::Core::Random;
            row("Core.Random.setSeed", true, {{"seed", P::Int}}, {},
                [](Ctx&, const VV& a){ Rn::setSeed(aI(a, 0)); return VV{}; });
            row("Core.Random.value", true, {}, {{"value", P::Float}},
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Rn::value()) }; });
            row("Core.Random.range", true, {{"min", P::Float}, {"max", P::Float}}, {{"value", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Rn::range(aF(a, 0), aF(a, 1))) }; });
            row("Core.Random.rangeInt", true, {{"min", P::Int}, {"max", P::Int}}, {{"value", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(Rn::rangeInt(aI(a, 0), aI(a, 1))) }; });
            row("Core.Random.chance", true, {{"probability", P::Float}}, {{"value", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Rn::chance(aF(a, 0))) }; });

            // String (pure, UTF-8). String Equals is its own row because the
            // Equals operator node is Float on both sides.
            namespace St = ::Engine::Core::String;
            auto strS = [&](const char* id, std::string (*fn)(const std::string&)) {
                row(id, false, {{"s", P::String}}, {{"result", P::String}},
                    [fn](Ctx&, const VV& a){ return VV{ Value::ofString(fn(aS(a, 0))) }; }); };
            auto strB = [&](const char* id, bool (*fn)(const std::string&, const std::string&),
                            const char* p0, const char* p1, const char* out) {
                row(id, false, {{p0, P::String}, {p1, P::String}}, {{out, P::Bool}},
                    [fn](Ctx&, const VV& a){ return VV{ Value::ofBool(fn(aS(a, 0), aS(a, 1))) }; }); };
            row("Core.String.length", false, {{"s", P::String}}, {{"length", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(St::length(aS(a, 0))) }; });
            row("Core.String.byteLength", false, {{"s", P::String}}, {{"length", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(St::byteLength(aS(a, 0))) }; });
            strB("Core.String.equals", &St::equals, "a", "b", "result");
            row("Core.String.substring", false, {{"s", P::String}, {"start", P::Int}, {"count", P::Int}}, {{"result", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(St::substring(aS(a, 0), aI(a, 1), aI(a, 2))) }; });
            strB("Core.String.contains", &St::contains, "s", "needle", "contains");
            row("Core.String.find", false, {{"s", P::String}, {"needle", P::String}}, {{"index", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(St::find(aS(a, 0), aS(a, 1))) }; });
            row("Core.String.replace", false, {{"s", P::String}, {"from", P::String}, {"to", P::String}}, {{"result", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(St::replace(aS(a, 0), aS(a, 1), aS(a, 2))) }; });
            strS("Core.String.toUpper", &St::toUpper);
            strS("Core.String.toLower", &St::toLower);
            strS("Core.String.trim", &St::trim);
            strB("Core.String.startsWith", &St::startsWith, "s", "prefix", "result");
            strB("Core.String.endsWith", &St::endsWith, "s", "suffix", "result");
            row("Core.String.toNumber", false, {{"s", P::String}}, {{"number", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(St::toNumber(aS(a, 0))) }; });

            // Json: text in, text out, addressed by a dotted path.
            namespace Js = ::Engine::Core::Json;
            const ApiParam jText{ "text", P::String }, jPath{ "path", P::String };
            row("Core.Json.string", false, { jText, jPath, {"fallback", P::String} }, {{"value", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Js::string(aS(a, 0), aS(a, 1), aS(a, 2))) }; });
            row("Core.Json.number", false, { jText, jPath, {"fallback", P::Float} }, {{"value", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Js::number(aS(a, 0), aS(a, 1), aF(a, 2))) }; });
            row("Core.Json.boolean", false, { jText, jPath, {"fallback", P::Bool} }, {{"value", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Js::boolean(aS(a, 0), aS(a, 1), aB(a, 2))) }; });
            row("Core.Json.has", false, { jText, jPath }, {{"present", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Js::has(aS(a, 0), aS(a, 1))) }; });
            row("Core.Json.count", false, { jText, jPath }, {{"count", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(Js::count(aS(a, 0), aS(a, 1))) }; });
            row("Core.Json.withString", false, { jText, jPath, {"value", P::String} }, {{"result", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Js::withString(aS(a, 0), aS(a, 1), aS(a, 2))) }; });
            row("Core.Json.withNumber", false, { jText, jPath, {"value", P::Float} }, {{"result", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Js::withNumber(aS(a, 0), aS(a, 1), aF(a, 2))) }; });
            row("Core.Json.withBoolean", false, { jText, jPath, {"value", P::Bool} }, {{"result", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Js::withBoolean(aS(a, 0), aS(a, 1), aB(a, 2))) }; });

            // DateTime: the WALL clock, on Double pins (a Float steps 128 s at
            // today's epoch). One row per field and zone, all the same shape.
            namespace Dt = ::Engine::Core::DateTime;
            row("Core.DateTime.now", false, {}, {{"epochSeconds", P::Double}},
                [](Ctx&, const VV&){ return VV{ Value::ofDouble(Dt::now()) }; });
            const ApiParam epochIn{ "epochSeconds", P::Double };
            row("Core.DateTime.format", false, { epochIn, {"pattern", P::String} }, {{"text", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Dt::format(aD(a, 0), aS(a, 1))) }; });
            row("Core.DateTime.utcFormat", false, { epochIn, {"pattern", P::String} }, {{"text", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Dt::utcFormat(aD(a, 0), aS(a, 1))) }; });
            struct Part { const char* id; int (*fn)(double); };
            static const Part kParts[] = {
                { "Core.DateTime.year", &Dt::year },      { "Core.DateTime.utcYear", &Dt::utcYear },
                { "Core.DateTime.month", &Dt::month },    { "Core.DateTime.utcMonth", &Dt::utcMonth },
                { "Core.DateTime.day", &Dt::day },        { "Core.DateTime.utcDay", &Dt::utcDay },
                { "Core.DateTime.hour", &Dt::hour },      { "Core.DateTime.utcHour", &Dt::utcHour },
                { "Core.DateTime.minute", &Dt::minute },  { "Core.DateTime.utcMinute", &Dt::utcMinute },
                { "Core.DateTime.second", &Dt::second },  { "Core.DateTime.utcSecond", &Dt::utcSecond },
            };
            for (const Part& p : kParts)
                row(p.id, false, { epochIn }, {{"value", P::Int}},
                    [fn = p.fn](Ctx&, const VV& a){ return VV{ Value::ofInt(fn(aD(a, 0))) }; });
            row("Core.DateTime.weekday", false, { epochIn }, { engineEnumP<Dt::Weekday>("weekday") },
                [](Ctx&, const VV& a){ return VV{ ofEngineEnum(Dt::weekday(aD(a, 0))) }; });
            row("Core.DateTime.utcWeekday", false, { epochIn }, { engineEnumP<Dt::Weekday>("weekday") },
                [](Ctx&, const VV& a){ return VV{ ofEngineEnum(Dt::utcWeekday(aD(a, 0))) }; });

            // Debug draw: timed world-space shapes the app drains each frame.
            // Missing colour/seconds fall back to the C++ defaults (yellow, one frame).
            namespace Db = ::Engine::Core::Debug;
            auto colorOr = [](const VV& a, size_t k) { return k < a.size() ? aV4(a, k) : ::Engine::Color(1, 1, 0, 1); };
            row("Core.Debug.drawLine", true,
                {{"from", P::Vec3}, {"to", P::Vec3}, {"color", P::Color}, {"seconds", P::Float}}, {},
                [colorOr](Ctx&, const VV& a){ Db::drawLine(aV3(a, 0), aV3(a, 1), colorOr(a, 2), aF(a, 3)); return VV{}; });
            row("Core.Debug.drawSphere", true,
                {{"center", P::Vec3}, {"radius", P::Float}, {"color", P::Color}, {"seconds", P::Float}}, {},
                [colorOr](Ctx&, const VV& a){
                    Db::drawSphere(aV3(a, 0), a.size() > 1 ? aF(a, 1) : 1.0f, colorOr(a, 2), aF(a, 3)); return VV{}; });
            row("Core.Debug.drawBox", true,
                {{"min", P::Vec3}, {"max", P::Vec3}, {"color", P::Color}, {"seconds", P::Float}}, {},
                [colorOr](Ctx&, const VV& a){ Db::drawBox(aV3(a, 0), aV3(a, 1), colorOr(a, 2), aF(a, 3)); return VV{}; });
            row("Core.Debug.clearDrawings", true, {}, {}, [](Ctx&, const VV&){ Db::clearDrawings(); return VV{}; });
            row("Core.Debug.trailPageCount", false, {}, {{"pages", P::Int}},
                [](Ctx&, const VV&){ return VV{ Value::ofInt(Db::trailPageCount()) }; });
        }
        {
            // World (World.md): levels and zones, entities, transforms, streaming;
            // then Content (Content.md). "World.<Sub>.<fn>" ↔ "Engine::World::<Sub>::<fn>".
            namespace Tr = ::Engine::World::Transform;
            namespace En = ::Engine::World::Entity;
            namespace Lv = ::Engine::World::Level;
            namespace Sm = ::Engine::World::Streaming;
            namespace As = ::Engine::Content::Assets;
            auto handleP = [](const char* name, const char* handle)
            {
                ApiParam p{ name, P::Int };
                p.handle = handle;
                return p;
            };
            auto cpp = [](const char* id) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                return internStr(s);
            };
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn,
                           const char* cppCall = nullptr) {
                t.push_back({ id, cat, exec, std::move(in), std::move(out), cppCall ? cppCall : cpp(id), std::move(fn) });
            };
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };
            auto entV = [](::Engine::Entity e) { return Value::ofInt(static_cast<int>(e.id())); };
            const ApiParam entityIn = handleP("entity", "Entity"), entityOut = handleP("entity", "Entity");
            const ApiParam zoneIn = handleP("zone", "Zone"), pinIn = handleP("pin", "StreamingPin");

            // Level: every load and zone change is a request the app carries out at
            // the end of the frame. "hidden" unwired = false = present at once.
            row("World.Level.load", "Level", true, { assetP("level", HE::AssetType::Scene), {"hidden", P::Bool} }, {},
                [](Ctx&, const VV& a){ Lv::load(aS(a, 0), aB(a, 1)); return VV{}; });
            row("World.Level.loadAdditive", "Level", true,
                { assetP("level", HE::AssetType::Scene), {"hidden", P::Bool}, {"position", P::Vec3} }, { handleP("zone", "Zone") },
                [](Ctx&, const VV& a){
                    return VV{ Value::ofInt(static_cast<int>(Lv::loadAdditive(aS(a, 0), aB(a, 1), aV3(a, 2)).id())) }; });
            row("World.Level.activatePending", "Level", true, {}, {},
                [](Ctx&, const VV&){ Lv::activatePending(); return VV{}; });
            row("World.Level.hasPendingLevel", "Level", false, {}, {{"pending", P::Bool}},
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Lv::hasPendingLevel()) }; });
            ApiParam zoneList = handleP("zones", "Zone");
            zoneList.isArray = true;
            row("World.Level.loadedZones", "Level", false, {}, { zoneList },
                [](Ctx&, const VV&){
                    Value arr = Value::ofArray(P::Int);
                    for (const ::Engine::Zone z : Lv::loadedZones()) arr.items.push_back(Value::ofInt(static_cast<int>(z.id())));
                    return VV{ std::move(arr) }; });
            ApiParam levelList = assetP("levels", HE::AssetType::Scene);
            levelList.isArray = true;
            row("World.Level.available", "Level", false, {}, { levelList },
                [](Ctx&, const VV&){
                    Value arr = Value::ofArray(P::String);
                    for (const auto& l : Lv::available()) arr.items.push_back(Value::ofString(l.path()));
                    return VV{ std::move(arr) }; });
            namespace Zn = ::Engine::World::Level::Zone;
            auto zone = [](const VV& a) { return ::Engine::Zone(static_cast<uint32_t>(aI(a, 0))); };
            row("World.Level.Zone.isValid", "Level", false, { zoneIn }, {{"valid", P::Bool}},
                [zone](Ctx&, const VV& a){ return VV{ Value::ofBool(Zn::isValid(zone(a))) }; });
            row("World.Level.Zone.unload", "Level", true, { zoneIn }, {},
                [zone](Ctx&, const VV& a){ Zn::unload(zone(a)); return VV{}; });
            // Queued like the load, so it orders after a Load Level Additive of the same chain.
            row("World.Level.Zone.setVisible", "Level", true, { zoneIn, {"visible", P::Bool} }, {},
                [zone](Ctx&, const VV& a){ Zn::setVisible(zone(a), aB(a, 1)); return VV{}; });
            row("World.Level.Zone.position", "Level", false, { zoneIn }, {{"position", P::Vec3}},
                [zone](Ctx&, const VV& a){ return VV{ v3(Zn::position(zone(a))) }; });
            row("World.Level.Zone.setPosition", "Level", true, { zoneIn, {"position", P::Vec3} }, {},
                [zone](Ctx&, const VV& a){ Zn::setPosition(zone(a), aV3(a, 1)); return VV{}; });
            row("World.Level.Zone.level", "Level", false, { zoneIn }, { assetP("level", HE::AssetType::Scene) },
                [zone](Ctx&, const VV& a){ return VV{ Value::ofString(Zn::level(zone(a)).path()) }; });

            // Entity. `parent` is no handle pin on purpose: a typed first pin would make
            // spawn a method of the parent (parent:spawn), which is not what it is.
            row("World.Entity.name", "Entity", false, { entityIn }, {{"name", P::String}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofString(En::name(ent(a, 0))) }; });
            row("World.Entity.spawn", "Entity", true, {{"parent", P::Int}, {"name", P::String}}, { entityOut },
                [ent, entV](Ctx&, const VV& a){ return VV{ entV(En::spawn(ent(a, 0), aS(a, 1))) }; });
            row("World.Entity.destroy", "Entity", true, { entityIn }, {},
                [ent](Ctx&, const VV& a){ En::destroy(ent(a, 0)); return VV{}; });
            // A CLASS — components, placement, physics and logic, through the host's
            // Create Object service. Without `rotation` it keeps the authored one,
            // which is not (0,0,0): two rows of one C++ overload set.
            row("World.Entity.spawnClass", "Entity", true,
                { assetP("cls", HE::AssetType::HorizonCodeClass), {"position", P::Vec3} }, { entityOut },
                [entV](Ctx&, const VV& a){ return VV{ entV(En::spawnClass(aS(a, 0), aV3(a, 1))) }; });
            row("World.Entity.spawnClassRotated", "Entity", true,
                { assetP("cls", HE::AssetType::HorizonCodeClass), {"position", P::Vec3}, {"rotation", P::Vec3} }, { entityOut },
                [entV](Ctx&, const VV& a){ return VV{ entV(En::spawnClass(aS(a, 0), aV3(a, 1), aV3(a, 2))) }; },
                "Engine::World::Entity::spawnClass");
            // Objects travel on Ref pins typed handle:Object (Scripting.md).
            row("World.Entity.destroyObject", "Entity", true, { objectP("object") }, {},
                [](Ctx&, const VV& a){ En::destroyObject(aObj(a, 0)); return VV{}; });
            row("World.Entity.self", "Entity", false, {}, { entityOut },
                [entV](Ctx&, const VV&){ return VV{ entV(En::self()) }; });
            row("World.Entity.selfObject", "Entity", false, {}, { objectP("object") },
                [](Ctx&, const VV&){ return VV{ ofObject(En::selfObject()) }; });
            row("World.Entity.object", "Entity", false, { entityIn }, { objectP("object") },
                [ent](Ctx&, const VV& a){ return VV{ ofObject(En::object(ent(a, 0))) }; });
            row("World.Entity.owner", "Entity", false, { objectP("object") }, { entityOut },
                [entV](Ctx&, const VV& a){ return VV{ entV(En::owner(aObj(a, 0))) }; });
            row("World.Entity.findByName", "Entity", false, {{"name", P::String}}, { entityOut },
                [entV](Ctx&, const VV& a){ return VV{ entV(En::findByName(aS(a, 0))) }; });
            row("World.Entity.isValid", "Entity", false, { entityIn }, {{"valid", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(En::isValid(ent(a, 0))) }; });
            row("World.Entity.setVisible", "Entity", true, { entityIn, {"visible", P::Bool} }, {},
                [ent](Ctx&, const VV& a){ En::setVisible(ent(a, 0), aB(a, 1)); return VV{}; });
            row("World.Entity.isVisible", "Entity", false, { entityIn }, {{"visible", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(En::isVisible(ent(a, 0))) }; });
            // Tags (TagComponent): exact names, the list sorted.
            row("World.Entity.hasTag", "Entity", false, { entityIn, {"tag", P::String} }, {{"has", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(En::hasTag(ent(a, 0), aS(a, 1))) }; });
            row("World.Entity.addTag", "Entity", true, { entityIn, {"tag", P::String} }, {},
                [ent](Ctx&, const VV& a){ En::addTag(ent(a, 0), aS(a, 1)); return VV{}; });
            row("World.Entity.removeTag", "Entity", true, { entityIn, {"tag", P::String} }, {},
                [ent](Ctx&, const VV& a){ En::removeTag(ent(a, 0), aS(a, 1)); return VV{}; });
            {
                ApiParam tagsOut{ "tags", P::String };
                tagsOut.isArray = true;
                row("World.Entity.tags", "Entity", false, { entityIn }, { tagsOut },
                    [ent](Ctx&, const VV& a){
                        Value arr = Value::ofArray(P::String);
                        for (const std::string& t : En::tags(ent(a, 0))) arr.items.push_back(Value::ofString(t));
                        return VV{ std::move(arr) }; });
            }
            // The hierarchy. An empty parent is the top level, never Self; keepWorld
            // unwired or left off = true (kDefs).
            row("World.Entity.parent", "Entity", false, { entityIn }, { handleP("parent", "Entity") },
                [ent, entV](Ctx&, const VV& a){ return VV{ entV(En::parent(ent(a, 0))) }; });
            row("World.Entity.setParent", "Entity", true,
                { entityIn, handleP("parent", "Entity"), {"keepWorld", P::Bool} }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){
                    return VV{ Value::ofBool(En::setParent(ent(a, 0), ent(a, 1), a.size() > 2 ? aB(a, 2) : true)) }; });
            {
                ApiParam childrenOut = handleP("children", "Entity");
                childrenOut.isArray = true;
                row("World.Entity.children", "Entity", false, { entityIn }, { childrenOut },
                    [ent, entV](Ctx&, const VV& a){
                        Value arr = Value::ofArray(P::Int);
                        for (const ::Engine::Entity& e : En::children(ent(a, 0))) arr.items.push_back(entV(e));
                        return VV{ std::move(arr) }; });
            }

            // Transform: LOCAL except the world… rows; the directions are world space.
            auto getV3 = [&](const char* id, const char* out, ::Engine::Vec3 (*fn)(::Engine::Entity)) {
                row(id, "Transform", false, { entityIn }, {{out, P::Vec3}},
                    [ent, fn](Ctx&, const VV& a){ return VV{ v3(fn(ent(a, 0))) }; });
            };
            auto setV3 = [&](const char* id, const char* in, void (*fn)(::Engine::Entity, ::Engine::Vec3)) {
                row(id, "Transform", true, { entityIn, {in, P::Vec3} }, {},
                    [ent, fn](Ctx&, const VV& a){ fn(ent(a, 0), aV3(a, 1)); return VV{}; });
            };
            getV3("World.Transform.position", "position", &Tr::position);
            setV3("World.Transform.setPosition", "position", &Tr::setPosition);
            getV3("World.Transform.rotation", "rotation", &Tr::rotation);
            setV3("World.Transform.setRotation", "rotation", &Tr::setRotation);
            getV3("World.Transform.scale", "scale", &Tr::scale);
            setV3("World.Transform.setScale", "scale", &Tr::setScale);
            getV3("World.Transform.worldPosition", "position", &Tr::worldPosition);
            setV3("World.Transform.setWorldPosition", "position", &Tr::setWorldPosition);
            getV3("World.Transform.worldRotation", "rotation", &Tr::worldRotation);
            setV3("World.Transform.setWorldRotation", "rotation", &Tr::setWorldRotation);
            setV3("World.Transform.lookAt", "target", &Tr::lookAt);
            row("World.Transform.distance", "Transform", false, { handleP("a", "Entity"), handleP("b", "Entity") },
                {{"distance", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Tr::distance(ent(a, 0), ent(a, 1))) }; });
            getV3("World.Transform.forward", "direction", &Tr::forward);
            getV3("World.Transform.right", "direction", &Tr::right);
            getV3("World.Transform.up", "direction", &Tr::up);

            // Streaming: the level's cells. Unpermissioned: a pin loads what the level
            // would load anyway if the camera went there, and the rest only asks.
            ApiParam cellP{ "cell", P::Struct };
            cellP.typeName = HE::kStreamingCellStruct;
            row("World.Streaming.cellAt", "Streaming", false, {{"position", P::Vec3}}, { cellP },
                [](Ctx&, const VV& a){
                    const Sm::StreamingCell c = Sm::cellAt(aV3(a, 0));
                    Value v = HE::TypeRegistry::instance().makeDefaultValue(HE::kStreamingCellStruct);
                    if (v.items.size() == 3)
                    {
                        v.items[0] = Value::ofInt(c.x);
                        v.items[1] = Value::ofInt(c.z);
                        v.items[2] = Value::ofBool(c.exists);
                    }
                    return VV{ std::move(v) }; });
            row("World.Streaming.isLoaded", "Streaming", false, { cellP }, {{"loaded", P::Bool}},
                [](Ctx&, const VV& a){
                    Sm::StreamingCell c;
                    if (!a.empty() && a[0].items.size() == 3)
                        c = { a[0].items[0].i, a[0].items[1].i, a[0].items[2].b };
                    return VV{ Value::ofBool(Sm::isLoaded(c)) }; });
            row("World.Streaming.isSettled", "Streaming", false, {{"position", P::Vec3}, {"radius", P::Float}},
                {{"settled", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Sm::isSettled(aV3(a, 0), aF(a, 1))) }; });
            row("World.Streaming.pin", "Streaming", true, {{"position", P::Vec3}, {"radius", P::Float}},
                { handleP("pin", "StreamingPin") },
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Sm::pin(aV3(a, 0), aF(a, 1)).id())) }; });
            namespace Sp = ::Engine::World::Streaming::StreamingPin;
            row("World.Streaming.StreamingPin.isValid", "Streaming", false, { pinIn }, {{"valid", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Sp::isValid(static_cast<uint32_t>(aI(a, 0)))) }; });
            row("World.Streaming.StreamingPin.unpin", "Streaming", true, { pinIn }, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Sp::unpin(static_cast<uint32_t>(aI(a, 0)))) }; });

            // Water: the landscape's lakes, ponds and brush, then what the water does
            // to the things in it. The terrain and the spline are Entities but not
            // "entity": an unwired one is no lake, never Self. Positions are Vec2
            // (world X, Z). Entering and leaving are the events OnEnterWater/OnLeaveWater.
            namespace Wa = ::Engine::World::Water;
            const ApiParam terrainIn = handleP("terrain", "Entity"), splineIn = handleP("spline", "Entity");
            const ApiParam bodyIn = handleP("body", "WaterBody"), bodyOut = handleP("body", "WaterBody");
            auto body = [](const VV& a, size_t k) { return ::Engine::WaterBody(static_cast<uint32_t>(std::max(0, aI(a, k)))); };
            auto bodyV = [](::Engine::WaterBody b) { return Value::ofInt(static_cast<int>(b.id())); };
            row("World.Water.createLake", "Water", true,
                { terrainIn, splineIn, {"level", P::Float}, {"dig", P::Bool}, {"depth", P::Float}, {"bank", P::Float} },
                { bodyOut },
                [ent, bodyV](Ctx&, const VV& a){ return VV{ bodyV(Wa::createLake(
                    ent(a, 0), ent(a, 1), aF(a, 2), aB(a, 3), aF(a, 4), aF(a, 5))) }; });
            row("World.Water.createLakeAtGround", "Water", true,
                { terrainIn, splineIn, {"above", P::Float}, {"dig", P::Bool}, {"depth", P::Float}, {"bank", P::Float} },
                { bodyOut },
                [ent, bodyV](Ctx&, const VV& a){ return VV{ bodyV(Wa::createLakeAtGround(
                    ent(a, 0), ent(a, 1), aF(a, 2), aB(a, 3), aF(a, 4), aF(a, 5))) }; });
            row("World.Water.reshapeLake", "Water", true, { splineIn }, {{"changed", P::Int}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofInt(Wa::reshapeLake(ent(a, 0))) }; });
            row("World.Water.digLake", "Water", true, { splineIn, {"depth", P::Float}, {"bank", P::Float} },
                {{"lowered", P::Int}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofInt(Wa::digLake(ent(a, 0), aF(a, 1), aF(a, 2))) }; });
            row("World.Water.setLakeLevel", "Water", true, { splineIn, {"level", P::Float} }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Wa::setLakeLevel(ent(a, 0), aF(a, 1))) }; });
            row("World.Water.removeLake", "Water", true, { splineIn }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Wa::removeLake(ent(a, 0))) }; });
            row("World.Water.convertToLake", "Water", true, { terrainIn, bodyIn }, { handleP("spline", "Entity") },
                [ent, body, entV](Ctx&, const VV& a){ return VV{ entV(Wa::convertToLake(ent(a, 0), body(a, 1))) }; });
            row("World.Water.paint", "Water", true,
                { terrainIn, {"position", P::Vec2}, {"radius", P::Float}, {"falloff", P::Float} }, {{"cells", P::Int}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofInt(Wa::paint(ent(a, 0), aV2(a, 1), aF(a, 2), aF(a, 3))) }; });
            row("World.Water.erase", "Water", true,
                { terrainIn, {"position", P::Vec2}, {"radius", P::Float}, {"falloff", P::Float} }, {{"cells", P::Int}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofInt(Wa::erase(ent(a, 0), aV2(a, 1), aF(a, 2), aF(a, 3))) }; });
            row("World.Water.bodyAt", "Water", false, { terrainIn, {"position", P::Vec2} }, { bodyOut },
                [ent, bodyV](Ctx&, const VV& a){ return VV{ bodyV(Wa::bodyAt(ent(a, 0), aV2(a, 1))) }; });
            // Two pins whose names are the struct's members (Wa::WaterLevel), as the
            // generated C++ reads them.
            row("World.Water.levelAt", "Water", false, { terrainIn, {"position", P::Vec2} },
                {{"isWet", P::Bool}, {"level", P::Float}},
                [ent](Ctx&, const VV& a){ const Wa::WaterLevel l = Wa::levelAt(ent(a, 0), aV2(a, 1));
                    return VV{ Value::ofBool(l.isWet), Value::ofFloat(l.level) }; });
            row("World.Water.lakeBody", "Water", false, { splineIn }, { bodyOut },
                [ent, bodyV](Ctx&, const VV& a){ return VV{ bodyV(Wa::lakeBody(ent(a, 0))) }; });
            row("World.Water.lakeSpline", "Water", false, { terrainIn, bodyIn }, { handleP("spline", "Entity") },
                [ent, body, entV](Ctx&, const VV& a){ return VV{ entV(Wa::lakeSpline(ent(a, 0), body(a, 1))) }; });
            row("World.Water.wetCellCount", "Water", false, { terrainIn, bodyIn }, {{"cells", P::Int}},
                [ent, body](Ctx&, const VV& a){ return VV{ Value::ofInt(Wa::wetCellCount(ent(a, 0), body(a, 1))) }; });
            row("World.Water.surfaceAt", "Water", false, {{"position", P::Vec2}},
                {{"isWet", P::Bool}, {"height", P::Float}},
                [](Ctx&, const VV& a){ const Wa::WaterSurface s = Wa::surfaceAt(aV2(a, 0));
                    return VV{ Value::ofBool(s.isWet), Value::ofFloat(s.height) }; });
            row("World.Water.depthAt", "Water", false, {{"position", P::Vec2}}, {{"depth", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Wa::depthAt(aV2(a, 0))) }; });
            row("World.Water.flowAt", "Water", false, {{"position", P::Vec2}}, {{"flow", P::Vec3}},
                [](Ctx&, const VV& a){ return VV{ v3(Wa::flowAt(aV2(a, 0))) }; });
            row("World.Water.submergedShare", "Water", false, { entityIn }, {{"share", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Wa::submergedShare(ent(a, 0))) }; });
            row("World.Water.buoyancy", "Water", false, { entityIn }, {{"lift", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Wa::buoyancy(ent(a, 0))) }; });
            row("World.Water.disturb", "Water", true,
                {{"position", P::Vec2}, {"radius", P::Float}, {"strength", P::Float}}, {},
                [](Ctx&, const VV& a){ Wa::disturb(aV2(a, 0), aF(a, 1), aF(a, 2)); return VV{}; });
            row("World.Water.setFlow", "Water", true, { terrainIn, bodyIn, {"flow", P::Vec2} }, {{"ok", P::Bool}},
                [ent, body](Ctx&, const VV& a){ return VV{ Value::ofBool(Wa::setFlow(ent(a, 0), body(a, 1), aV2(a, 2))) }; });
            row("World.Water.WaterBody.isValid", "Water", false, { bodyIn }, {{"valid", P::Bool}},
                [body](Ctx&, const VV& a){ return VV{ Value::ofBool(Wa::WaterBody::isValid(body(a, 0))) }; });

            // Environment and Weather: every field of the Sky's EnvironmentComponent,
            // generated from its field lists (EnvironmentFields.h). get = pure, set = exec.
            namespace Ev = ::Engine::World::Environment;
            namespace Wx = ::Engine::World::Weather;
            auto floatField = [&](const char* get, const char* set, const char* cat, float (*g)(), void (*s)(float)) {
                row(get, cat, false, {}, {{"value", P::Float}}, [g](Ctx&, const VV&){ return VV{ Value::ofFloat(g()) }; });
                row(set, cat, true, {{"value", P::Float}}, {}, [s](Ctx&, const VV& a){ s(aF(a, 0)); return VV{}; });
            };
#define HE_ENV_ROW_FLOAT_Environment(m, Name) \
            floatField("World.Environment." #m, "World.Environment.set" #Name, "Environment", &Ev::m, &Ev::set##Name);
#define HE_ENV_ROW_FLOAT_Weather(m, Name) \
            floatField("World.Weather." #m, "World.Weather.set" #Name, "Weather", &Wx::m, &Wx::set##Name);
#define HE_ENV_ROW_FLOAT(m, Name, disp, Module) HE_ENV_ROW_FLOAT_##Module(m, Name)
#define HE_ENV_ROW_BOOL(m, Name, disp, Pub) \
            row("World.Environment.is" #Pub, "Environment", false, {}, {{"enabled", P::Bool}}, \
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Ev::is##Pub()) }; }); \
            row("World.Environment.set" #Pub, "Environment", true, {{"enabled", P::Bool}}, {}, \
                [](Ctx&, const VV& a){ Ev::set##Pub(aB(a, 0)); return VV{}; });
#define HE_ENV_ROW_INT(m, Name, disp, Enum) \
            row("World.Environment." #m, "Environment", false, {}, { engineEnumP<Ev::Enum>("value") }, \
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Ev::m()) }; }); \
            row("World.Environment.set" #Name, "Environment", true, { engineEnumP<Ev::Enum>("value") }, {}, \
                [](Ctx&, const VV& a){ Ev::set##Name(static_cast<Ev::Enum>(aI(a, 0))); return VV{}; });
#define HE_ENV_ROW_COLOR(m, Name, disp) \
            row("World.Environment." #m, "Environment", false, {}, {{"color", P::Color}}, \
                [](Ctx&, const VV&){ return VV{ Value::ofColor(Ev::m()) }; }); \
            row("World.Environment.set" #Name, "Environment", true, {{"color", P::Color}}, {}, \
                [](Ctx&, const VV& a){ Ev::set##Name(aV4(a, 0)); return VV{}; });
            HE_ENV_FIELDS_FLOAT(HE_ENV_ROW_FLOAT)
            HE_ENV_FIELDS_BOOL(HE_ENV_ROW_BOOL)
            HE_ENV_FIELDS_INT(HE_ENV_ROW_INT)
            HE_ENV_FIELDS_COLOR(HE_ENV_ROW_COLOR)
            row("World.Environment.fadeSeason", "Environment", true, {{"season", P::Float}, {"seconds", P::Float}}, {},
                [](Ctx&, const VV& a){ Ev::fadeSeason(aF(a, 0), aF(a, 1)); return VV{}; });
#undef HE_ENV_ROW_FLOAT
#undef HE_ENV_ROW_FLOAT_Environment
#undef HE_ENV_ROW_FLOAT_Weather
#undef HE_ENV_ROW_BOOL
#undef HE_ENV_ROW_INT
#undef HE_ENV_ROW_COLOR

            // Trails in snow and sand: positions are Vec2 (world X, Z).
            namespace Tl = ::Engine::World::Trails;
            const ApiParam surfaceIn = engineEnumP<Tl::TrailSurface>("surface");
            auto surf = [](const VV& a, size_t k) { return static_cast<Tl::TrailSurface>(aI(a, k) == 1 ? 1 : 0); };
            row("World.Trails.stampFootprint", "Trails", true,
                {{"position", P::Vec2}, {"length", P::Float}, {"width", P::Float}, {"yawDegrees", P::Float},
                 {"depth", P::Float}, surfaceIn}, {},
                [surf](Ctx&, const VV& a){ Tl::stampFootprint(aV2(a, 0), aF(a, 1), aF(a, 2), aF(a, 3), aF(a, 4), surf(a, 5));
                    return VV{}; });
            row("World.Trails.stampCapsule", "Trails", true,
                {{"from", P::Vec2}, {"to", P::Vec2}, {"radius", P::Float}, {"depth", P::Float}, surfaceIn}, {},
                [surf](Ctx&, const VV& a){ Tl::stampCapsule(aV2(a, 0), aV2(a, 1), aF(a, 2), aF(a, 3), surf(a, 4));
                    return VV{}; });
            row("World.Trails.plowCapsule", "Trails", true,
                {{"from", P::Vec2}, {"to", P::Vec2}, {"radius", P::Float}, {"depth", P::Float},
                 {"bermWidth", P::Float}, {"bermHeight", P::Float}, surfaceIn}, {},
                [surf](Ctx&, const VV& a){ Tl::plowCapsule(aV2(a, 0), aV2(a, 1), aF(a, 2), aF(a, 3), aF(a, 4), aF(a, 5),
                                                           surf(a, 6)); return VV{}; });
            row("World.Trails.depthAt", "Trails", false, {{"position", P::Vec2}}, {{"depth", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Tl::depthAt(aV2(a, 0))) }; });
            row("World.Trails.heightOffsetAt", "Trails", false, {{"position", P::Vec2}}, {{"meters", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Tl::heightOffsetAt(aV2(a, 0))) }; });
            row("World.Trails.clear", "Trails", true, {}, {}, [](Ctx&, const VV&){ Tl::clear(); return VV{}; });
            row("World.Trails.saveToSaveGame", "Trails", true, {}, {{"ok", P::Bool}},
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Tl::saveToSaveGame()) }; });
            row("World.Trails.loadFromSaveGame", "Trails", true, {{"elapsedSeconds", P::Float}}, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Tl::loadFromSaveGame(aF(a, 0))) }; });

            // Content.Assets: residency by path (Content.md). Only load reads from disk.
            row("Content.Assets.load", "Assets", true, {{"path", P::String}}, {{"asset", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(As::load(aS(a, 0)).path()) }; });
            row("Content.Assets.unload", "Assets", true, {{"path", P::String}}, {{"unloaded", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(As::unload(aS(a, 0))) }; });
            row("Content.Assets.isLoaded", "Assets", false, {{"path", P::String}}, {{"loaded", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(As::isLoaded(aS(a, 0))) }; });
            row("Content.Assets.type", "Assets", false, {{"path", P::String}}, { engineEnumP<As::AssetType>("type") },
                [](Ctx&, const VV& a){ return VV{ ofEngineEnum(As::type(aS(a, 0))) }; });
        }
        {
            // Physics and Animation (Physics.md, Animation.md).
            namespace Bo = ::Engine::Physics::Body;
            namespace Qu = ::Engine::Physics::Query;
            namespace Jo = ::Engine::Physics::Joint;
            namespace Si = ::Engine::Physics::Simulation;
            namespace Ani = ::Engine::Animation::Animator;
            namespace Seq = ::Engine::Animation::Sequence;
            using ::Engine::Physics::JointType;
            auto handleP = [](const char* name, const char* handle)
            {
                ApiParam p{ name, P::Int };
                p.handle = handle;
                return p;
            };
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };
            const ApiParam entityIn = handleP("entity", "Entity");

            // Query. Every query ends in layerMask and excluded. A script may leave
            // them off (and raycast's maxDistance): an omitted mask is every channel,
            // never 0, which would see nothing. A graph's pin starts at 65535 (kDefs).
            auto mask = [](const VV& a, size_t k) { return k < a.size() ? static_cast<uint32_t>(aI(a, k)) : ::Engine::Physics::CollisionMask::All; };
            auto excl = [](const VV& a, size_t k) {
                ::Engine::EntityList l;
                if (k < a.size()) for (const Value& v : a[k].items) l.push_back(::Engine::Entity(static_cast<uint32_t>(v.i)));
                return l;
            };
            ApiParam exclIn = handleP("excluded", "Entity");
            exclIn.isArray = true;
            const ApiParam maskIn{ "layerMask", P::Int };
            // The hit's pins are named like Qu::RaycastHit's members. New ones go last: a
            // saved node wires its results by index.
            const std::vector<ApiParam> hitOut = { {"hit", P::Bool}, handleP("entity", "Entity"), {"point", P::Vec3},
                                                   {"normal", P::Vec3}, {"distance", P::Float}, {"layer", P::Int},
                                                   {"contact", P::Vec3}, {"depth", P::Float}, {"surface", P::String} };
            auto hitV = [](const Qu::RaycastHit& h) {
                return VV{ Value::ofBool(h.hit), Value::ofInt(static_cast<int>(h.entity.id())), v3(h.point), v3(h.normal),
                           Value::ofFloat(h.distance), Value::ofInt(h.layer),
                           v3(h.contact), Value::ofFloat(h.depth), Value::ofString(h.surface) };
            };
            ApiParam entitiesOut = handleP("entities", "Entity");
            entitiesOut.isArray = true;
            auto entsV = [](const std::vector<::Engine::Entity>& es) {
                Value arr = Value::ofArray(P::Int);
                for (const ::Engine::Entity& e : es) arr.items.push_back(Value::ofInt(static_cast<int>(e.id())));
                return VV{ std::move(arr) };
            };
            row("Physics.Query.raycast", "Query", false,
                {{"origin", P::Vec3}, {"direction", P::Vec3}, {"maxDistance", P::Float}, maskIn, exclIn}, hitOut,
                [=](Ctx&, const VV& a){ return hitV(Qu::raycast(aV3(a, 0), aV3(a, 1), a.size() > 2 ? aF(a, 2) : 1000.0f,
                                                                mask(a, 3), excl(a, 4))); });
            row("Physics.Query.sphereCast", "Query", false,
                {{"origin", P::Vec3}, {"direction", P::Vec3}, {"radius", P::Float}, {"maxDistance", P::Float}, maskIn, exclIn},
                hitOut,
                [=](Ctx&, const VV& a){ return hitV(Qu::sphereCast(aV3(a, 0), aV3(a, 1), aF(a, 2), aF(a, 3), mask(a, 4),
                                                                   excl(a, 5))); });
            row("Physics.Query.overlapSphere", "Query", false,
                {{"center", P::Vec3}, {"radius", P::Float}, maskIn, exclIn}, { entitiesOut },
                [=](Ctx&, const VV& a){ return entsV(Qu::overlapSphere(aV3(a, 0), aF(a, 1), mask(a, 2), excl(a, 3))); });
            row("Physics.Query.boxCast", "Query", false,
                {{"origin", P::Vec3}, {"halfExtents", P::Vec3}, {"rotation", P::Vec3}, {"direction", P::Vec3},
                 {"maxDistance", P::Float}, maskIn, exclIn}, hitOut,
                [=](Ctx&, const VV& a){ return hitV(Qu::boxCast(aV3(a, 0), aV3(a, 1), aV3(a, 2), aV3(a, 3), aF(a, 4),
                                                                mask(a, 5), excl(a, 6))); });
            row("Physics.Query.capsuleCast", "Query", false,
                {{"origin", P::Vec3}, {"radius", P::Float}, {"height", P::Float}, {"rotation", P::Vec3},
                 {"direction", P::Vec3}, {"maxDistance", P::Float}, maskIn, exclIn}, hitOut,
                [=](Ctx&, const VV& a){ return hitV(Qu::capsuleCast(aV3(a, 0), aF(a, 1), aF(a, 2), aV3(a, 3), aV3(a, 4),
                                                                    aF(a, 5), mask(a, 6), excl(a, 7))); });
            row("Physics.Query.overlapBox", "Query", false,
                {{"center", P::Vec3}, {"halfExtents", P::Vec3}, {"rotation", P::Vec3}, maskIn, exclIn}, { entitiesOut },
                [=](Ctx&, const VV& a){ return entsV(Qu::overlapBox(aV3(a, 0), aV3(a, 1), aV3(a, 2), mask(a, 3), excl(a, 4))); });
            row("Physics.Query.overlapCapsule", "Query", false,
                {{"center", P::Vec3}, {"radius", P::Float}, {"height", P::Float}, {"rotation", P::Vec3}, maskIn, exclIn},
                { entitiesOut },
                [=](Ctx&, const VV& a){ return entsV(Qu::overlapCapsule(aV3(a, 0), aF(a, 1), aF(a, 2), aV3(a, 3),
                                                                         mask(a, 4), excl(a, 5))); });
            // Six PARALLEL lists (a graph value is a list of ONE type): index i of
            // each names the same hit. A Thunk row: C++ answers one list of RaycastHit.
            // No contacts and depths: a ray's are its points and 0.
            ApiParam pointsOut{ "points", P::Vec3 }, normalsOut{ "normals", P::Vec3 };
            ApiParam distancesOut{ "distances", P::Float }, layersOut{ "layers", P::Int }, surfacesOut{ "surfaces", P::String };
            pointsOut.isArray = normalsOut.isArray = distancesOut.isArray = layersOut.isArray = surfacesOut.isArray = true;
            row("Physics.Query.raycastAll", "Query", false,
                {{"origin", P::Vec3}, {"direction", P::Vec3}, {"maxDistance", P::Float}, maskIn, exclIn},
                { entitiesOut, pointsOut, normalsOut, distancesOut, layersOut, surfacesOut },
                [=](Ctx&, const VV& a){
                    Value es = Value::ofArray(P::Int), ps = Value::ofArray(P::Vec3), ns = Value::ofArray(P::Vec3);
                    Value ds = Value::ofArray(P::Float), ls = Value::ofArray(P::Int), ss = Value::ofArray(P::String);
                    for (const Qu::RaycastHit& h : Qu::raycastAll(aV3(a, 0), aV3(a, 1), aF(a, 2), mask(a, 3), excl(a, 4)))
                    {
                        es.items.push_back(Value::ofInt(static_cast<int>(h.entity.id())));
                        ps.items.push_back(v3(h.point));
                        ns.items.push_back(v3(h.normal));
                        ds.items.push_back(Value::ofFloat(h.distance));
                        ls.items.push_back(Value::ofInt(h.layer));
                        ss.items.push_back(Value::ofString(h.surface));
                    }
                    return VV{ std::move(es), std::move(ps), std::move(ns), std::move(ds), std::move(ls), std::move(ss) }; });

            // Body: setters answer false without a body. Velocities are world axes,
            // the angular one radians per second; the AtPosition point is WORLD.
            auto setV3 = [&](const char* id, const char* in, bool (*fn)(const ::Engine::Entity&, ::Engine::Vec3)) {
                row(id, "Body", true, { entityIn, {in, P::Vec3} }, {{"ok", P::Bool}},
                    [ent, fn](Ctx&, const VV& a){ return VV{ Value::ofBool(fn(ent(a, 0), aV3(a, 1))) }; });
            };
            auto getV3 = [&](const char* id, const char* out, ::Engine::Vec3 (*fn)(const ::Engine::Entity&)) {
                row(id, "Body", false, { entityIn }, {{out, P::Vec3}},
                    [ent, fn](Ctx&, const VV& a){ return VV{ v3(fn(ent(a, 0))) }; });
            };
            setV3("Physics.Body.setVelocity", "velocity", &Bo::setVelocity);
            getV3("Physics.Body.velocity", "velocity", &Bo::velocity);
            setV3("Physics.Body.setAngularVelocity", "angularVelocity", &Bo::setAngularVelocity);
            getV3("Physics.Body.angularVelocity", "angularVelocity", &Bo::angularVelocity);
            setV3("Physics.Body.addForce", "force", &Bo::addForce);
            setV3("Physics.Body.addImpulse", "impulse", &Bo::addImpulse);
            setV3("Physics.Body.addTorque", "torque", &Bo::addTorque);
            row("Physics.Body.addForceAtPosition", "Body", true, { entityIn, {"force", P::Vec3}, {"worldPoint", P::Vec3} },
                {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Bo::addForceAtPosition(ent(a, 0), aV3(a, 1), aV3(a, 2))) }; });
            row("Physics.Body.addImpulseAtPosition", "Body", true, { entityIn, {"impulse", P::Vec3}, {"worldPoint", P::Vec3} },
                {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Bo::addImpulseAtPosition(ent(a, 0), aV3(a, 1), aV3(a, 2))) }; });
            // LOCAL, like World.Transform.setPosition; "resetVelocity" unwired = keep it.
            row("Physics.Body.teleport", "Body", true, { entityIn, {"localPosition", P::Vec3}, {"resetVelocity", P::Bool} },
                {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Bo::teleport(ent(a, 0), aV3(a, 1), aB(a, 2))) }; });
            row("Physics.Body.hasBody", "Body", false, { entityIn }, {{"has", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Bo::hasBody(ent(a, 0))) }; });

            // Joint: addressed by the entity that owns it (A). Broken joints arrive as
            // the event OnJointBroken.
            row("Physics.Joint.add", "Joint", true,
                { handleP("entityA", "Entity"), handleP("entityB", "Entity"), engineEnumP<JointType>("type"),
                  {"anchorA", P::Vec3}, {"anchorB", P::Vec3}, {"axis", P::Vec3}, {"minLimit", P::Float}, {"maxLimit", P::Float} },
                {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::add(ent(a, 0), ent(a, 1), aE<JointType>(a, 2),
                    aV3(a, 3), aV3(a, 4), aV3(a, 5), aF(a, 6), aF(a, 7))) }; });
            row("Physics.Joint.remove", "Joint", true, { entityIn }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::remove(ent(a, 0))) }; });
            row("Physics.Joint.has", "Joint", false, { entityIn }, {{"has", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::has(ent(a, 0))) }; });
            row("Physics.Joint.setMotor", "Joint", true, { entityIn, {"targetSpeed", P::Float}, {"maxForce", P::Float} },
                {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::setMotor(ent(a, 0), aF(a, 1), aF(a, 2))) }; });
            row("Physics.Joint.setBreakForce", "Joint", true, { entityIn, {"breakForce", P::Float} }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::setBreakForce(ent(a, 0), aF(a, 1))) }; });
            row("Physics.Joint.setCollideConnected", "Joint", true, { entityIn, {"collide", P::Bool} }, {{"ok", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Jo::setCollideConnected(ent(a, 0), aB(a, 1))) }; });

            row("Physics.Simulation.setGravity", "Simulation", true, {{"gravity", P::Vec3}}, {},
                [](Ctx&, const VV& a){ Si::setGravity(aV3(a, 0)); return VV{}; });
            row("Physics.Simulation.gravity", "Simulation", false, {}, {{"gravity", P::Vec3}},
                [](Ctx&, const VV&){ return VV{ v3(Si::gravity()) }; });

            // Animator: names are authored per controller, so they stay strings.
            auto strings = [](const std::vector<std::string>& v) {
                Value arr = Value::ofArray(P::String);
                for (const std::string& s : v) arr.items.push_back(Value::ofString(s));
                return VV{ std::move(arr) };
            };
            ApiParam namesOut{ "names", P::String };
            namesOut.isArray = true;
            row("Animation.Animator.setParam", "Animator", true, { entityIn, {"name", P::String}, {"value", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Ani::setParam(ent(a, 0), aS(a, 1), aF(a, 2)); return VV{}; });
            row("Animation.Animator.param", "Animator", false, { entityIn, {"name", P::String} }, {{"value", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ani::param(ent(a, 0), aS(a, 1))) }; });
            row("Animation.Animator.state", "Animator", false, { entityIn }, {{"state", P::String}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofString(Ani::state(ent(a, 0))) }; });
            row("Animation.Animator.notifiesOf", "Animator", false, { assetP("clip", HE::AssetType::AnimationClip) },
                { namesOut },
                [strings](Ctx&, const VV& a){ return strings(Ani::notifiesOf(aS(a, 0))); });
            row("Animation.Animator.setLayerWeight", "Animator", true,
                { entityIn, {"layer", P::String}, {"weight", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Ani::setLayerWeight(ent(a, 0), aS(a, 1), aF(a, 2)); return VV{}; });
            row("Animation.Animator.layerWeight", "Animator", false, { entityIn, {"layer", P::String} },
                {{"weight", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ani::layerWeight(ent(a, 0), aS(a, 1))) }; });
            row("Animation.Animator.playLayer", "Animator", true, { entityIn, {"layer", P::String} }, {},
                [ent](Ctx&, const VV& a){ Ani::playLayer(ent(a, 0), aS(a, 1)); return VV{}; });
            row("Animation.Animator.layerNames", "Animator", false, { entityIn }, { namesOut },
                [ent, strings](Ctx&, const VV& a){ return strings(Ani::layerNames(ent(a, 0))); });

            // Sequence: the transport of the owner's Sequence Player. The end comes
            // back as the notify "SequenceFinished" (OnAnimationNotify).
            row("Animation.Sequence.play", "Sequence", true, { entityIn }, {{"started", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Seq::play(ent(a, 0))) }; });
            row("Animation.Sequence.pause", "Sequence", true, { entityIn }, {},
                [ent](Ctx&, const VV& a){ Seq::pause(ent(a, 0)); return VV{}; });
            row("Animation.Sequence.stop", "Sequence", true, { entityIn }, {},
                [ent](Ctx&, const VV& a){ Seq::stop(ent(a, 0)); return VV{}; });
            row("Animation.Sequence.setTime", "Sequence", true, { entityIn, {"seconds", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Seq::setTime(ent(a, 0), aF(a, 1)); return VV{}; });
            row("Animation.Sequence.time", "Sequence", false, { entityIn }, {{"seconds", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Seq::time(ent(a, 0))) }; });
            row("Animation.Sequence.duration", "Sequence", false, { entityIn }, {{"seconds", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Seq::duration(ent(a, 0))) }; });
            row("Animation.Sequence.isPlaying", "Sequence", false, { entityIn }, {{"playing", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Seq::isPlaying(ent(a, 0))) }; });
            // By the slot's NAME; target unwired (invalid) restores the authored actor.
            row("Animation.Sequence.bindSlot", "Sequence", true,
                { entityIn, {"binding", P::String}, handleP("target", "Entity") }, {},
                [ent](Ctx&, const VV& a){ Seq::bindSlot(ent(a, 0), aS(a, 1), ent(a, 2)); return VV{}; });
        }
        // Engine::Gameplay: what a character does and who drives it (Gameplay.md).
        {
            namespace Mo = ::Engine::Gameplay::Movement;
            namespace Lo = ::Engine::Gameplay::Locomotion;
            namespace Na = ::Engine::Gameplay::Navigation;
            using Pl = ::Engine::Gameplay::Player;
            auto handleP = [](const char* name, const char* handle, P type = P::Int)
            {
                ApiParam p{ name, type };
                p.handle = handle;
                return p;
            };
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };
            const ApiParam entityIn = handleP("entity", "Entity");

            // Movement: read-only, so a sync graph may call it (its palette allows the group).
            auto moF = [&](const char* id, const char* out, float (*fn)(const ::Engine::Entity&)) {
                row(id, "Movement", false, { entityIn }, {{out, P::Float}},
                    [ent, fn](Ctx&, const VV& a){ return VV{ Value::ofFloat(fn(ent(a, 0))) }; });
            };
            moF("Gameplay.Movement.speed", "speed", &Mo::speed);
            moF("Gameplay.Movement.verticalSpeed", "speed", &Mo::verticalSpeed);
            row("Gameplay.Movement.isGrounded", "Movement", false, { entityIn }, {{"grounded", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Mo::isGrounded(ent(a, 0))) }; });
            row("Gameplay.Movement.velocity", "Movement", false, { entityIn }, {{"velocity", P::Vec3}},
                [ent](Ctx&, const VV& a){ return VV{ v3(Mo::velocity(ent(a, 0))) }; });
            // A Physics.Query hit without contact and depth: the ground's are the point and 0.
            row("Gameplay.Movement.ground", "Movement", false, { entityIn },
                { {"hit", P::Bool}, handleP("entity", "Entity"), {"point", P::Vec3}, {"normal", P::Vec3},
                  {"distance", P::Float}, {"layer", P::Int}, {"surface", P::String} },
                [ent](Ctx&, const VV& a){
                    const ::Engine::Physics::Query::RaycastHit g = Mo::ground(ent(a, 0));
                    return VV{ Value::ofBool(g.hit), Value::ofInt(static_cast<int>(g.entity.id())), v3(g.point), v3(g.normal),
                               Value::ofFloat(g.distance), Value::ofInt(g.layer), Value::ofString(g.surface) }; });
            row("Gameplay.Movement.groundVelocity", "Movement", false, { entityIn }, {{"velocity", P::Vec3}},
                [ent](Ctx&, const VV& a){ return VV{ v3(Mo::groundVelocity(ent(a, 0))) }; });
            moF("Gameplay.Movement.forwardAmount", "amount", &Mo::forwardAmount);
            moF("Gameplay.Movement.rightAmount", "amount", &Mo::rightAmount);

            // Locomotion: the writes, not offered to a sync graph.
            row("Gameplay.Locomotion.move", "Locomotion", true, { entityIn, {"direction", P::Vec3} }, {},
                [ent](Ctx&, const VV& a){ Lo::move(ent(a, 0), aV3(a, 1)); return VV{}; });
            row("Gameplay.Locomotion.look", "Locomotion", true,
                { entityIn, {"yawDegrees", P::Float}, {"pitchDegrees", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Lo::look(ent(a, 0), aF(a, 1), aF(a, 2)); return VV{}; });
            row("Gameplay.Locomotion.setMaxSpeed", "Locomotion", true, { entityIn, {"speed", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Lo::setMaxSpeed(ent(a, 0), aF(a, 1)); return VV{}; });
            row("Gameplay.Locomotion.maxSpeed", "Locomotion", false, { entityIn }, {{"speed", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Lo::maxSpeed(ent(a, 0))) }; });
            row("Gameplay.Locomotion.setOrientToMovement", "Locomotion", true, { entityIn, {"enabled", P::Bool} }, {},
                [ent](Ctx&, const VV& a){ Lo::setOrientToMovement(ent(a, 0), aB(a, 1)); return VV{}; });
            // One jump (answer 31): an unwired / omitted speed is 0 = the authored Jump Speed.
            row("Gameplay.Locomotion.jump", "Locomotion", true, { entityIn, {"speed", P::Float} }, {{"jumped", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Lo::jump(ent(a, 0), a.size() > 1 ? aF(a, 1) : 0.0f)) }; });
            // The Movement component's "Move Direction Is" (Gameplay.md question 2).
            row("Gameplay.Locomotion.setMoveSpace", "Locomotion", true,
                { entityIn, engineEnumP<Lo::MoveSpace>("space") }, {},
                [ent](Ctx&, const VV& a){ Lo::setMoveSpace(ent(a, 0), aE<Lo::MoveSpace>(a, 1)); return VV{}; });
            row("Gameplay.Locomotion.moveSpace", "Locomotion", false, { entityIn },
                { engineEnumP<Lo::MoveSpace>("space") },
                [ent](Ctx&, const VV& a){ return VV{ ofEngineEnum(Lo::moveSpace(ent(a, 0))) }; });

            // Navigation: the destination is a WORLD point (the NavMesh is baked in world space).
            row("Gameplay.Navigation.moveTo", "Navigation", true, { entityIn, {"destination", P::Vec3} },
                {{"started", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Na::moveTo(ent(a, 0), aV3(a, 1))) }; });
            row("Gameplay.Navigation.stop", "Navigation", true, { entityIn }, {},
                [ent](Ctx&, const VV& a){ Na::stop(ent(a, 0)); return VV{}; });
            row("Gameplay.Navigation.isMoving", "Navigation", false, { entityIn }, {{"moving", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Na::isMoving(ent(a, 0))) }; });
            row("Gameplay.Navigation.hasPath", "Navigation", false, { entityIn }, {{"hasPath", P::Bool}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Na::hasPath(ent(a, 0))) }; });
            row("Gameplay.Navigation.remainingDistance", "Navigation", false, { entityIn }, {{"distance", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Na::remainingDistance(ent(a, 0))) }; });
            row("Gameplay.Navigation.setSpeed", "Navigation", true, { entityIn, {"speed", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Na::setSpeed(ent(a, 0), aF(a, 1)); return VV{}; });

            // Player: both handles are object references (Ref pins), so a graph wires
            // Get Self and Create Object into them as before. The ones taking a Player
            // first are its member surface too (HorizonCode.h engineClasses()).
            const ApiParam playerIn = handleP("player", "Player", P::Ref);
            const ApiParam characterIn = handleP("character", "PlayerCharacter", P::Ref);
            auto pl = [](const VV& a, size_t k) { return ::Engine::Player(aR(a, k)); };
            auto ch = [](const VV& a, size_t k) { return ::Engine::PlayerCharacter(aR(a, k)); };
            row("Gameplay.Player.possess", "Player", true, { playerIn, characterIn }, {},
                [pl, ch](Ctx&, const VV& a){ Pl::possess(pl(a, 0), ch(a, 1)); return VV{}; });
            row("Gameplay.Player.unpossess", "Player", true, { playerIn }, {},
                [pl](Ctx&, const VV& a){ Pl::unpossess(pl(a, 0)); return VV{}; });
            row("Gameplay.Player.possessed", "Player", false, { playerIn }, { characterIn },
                [pl](Ctx&, const VV& a){ return VV{ Value::ofRef(Pl::possessed(pl(a, 0)).id()) }; });
            row("Gameplay.Player.controllerOf", "Player", false, { characterIn }, { playerIn },
                [ch](Ctx&, const VV& a){ return VV{ Value::ofRef(Pl::controllerOf(ch(a, 0)).id()) }; });
            row("Gameplay.Player.localPlayer", "Player", false, {{"index", P::Int}}, { playerIn },
                [](Ctx&, const VV& a){ return VV{ Value::ofRef(Pl::localPlayer(aI(a, 0)).id()) }; });
            row("Gameplay.Player.localCount", "Player", false, {}, {{"count", P::Int}},
                [](Ctx&, const VV&){ return VV{ Value::ofInt(Pl::localCount()) }; });
            row("Gameplay.Player.localCharacter", "Player", false, {}, { characterIn },
                [](Ctx&, const VV&){ return VV{ Value::ofRef(Pl::localCharacter().id()) }; });
            row("Gameplay.Player.isLocal", "Player", false, { playerIn }, {{"local", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Pl::isLocal(pl(a, 0))) }; });
            row("Gameplay.Player.index", "Player", false, { playerIn }, {{"index", P::Int}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofInt(Pl::index(pl(a, 0))) }; });
        }
        {
            // Rendering: the main camera, materials and particle effects (Rendering.md).
            namespace Cam = ::Engine::Rendering::Camera;
            namespace Mat = ::Engine::Rendering::Material;
            namespace Fx  = ::Engine::Rendering::Effects;
            auto handleP = [](const char* name, const char* handle)
            {
                ApiParam p{ name, P::Int };
                p.handle = handle;
                return p;
            };
            // The rig's target and a blend's camera are Entities, but not named
            // "entity": 0 there means "the possessed player" / nothing, never Self.
            const ApiParam entityIn  = handleP("entity", "Entity");
            const ApiParam targetIn  = handleP("target", "Entity");
            const ApiParam cameraIn  = handleP("camera", "Entity");
            const ApiParam targetOut = handleP("target", "Entity");
            const ApiParam shakeIn   = handleP("shake", "CameraShake");
            const ApiParam shakeOut  = handleP("shake", "CameraShake");
            const ApiParam emitterIn  = handleP("emitter", "ParticleEmitter");
            const ApiParam emitterOut = handleP("emitter", "ParticleEmitter");
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };

            t.push_back({ "Rendering.Camera.position", "Camera", false, {}, {{"position", P::Vec3}},
                "Engine::Rendering::Camera::position",
                [](Ctx&, const VV&){ return VV{ v3(Cam::position()) }; } });
            t.push_back({ "Rendering.Camera.setPosition", "Camera", true, {{"position", P::Vec3}}, {},
                "Engine::Rendering::Camera::setPosition",
                [](Ctx&, const VV& a){ Cam::setPosition(aV3(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.rotation", "Camera", false, {}, {{"rotation", P::Vec3}},
                "Engine::Rendering::Camera::rotation",
                [](Ctx&, const VV&){ return VV{ v3(Cam::rotation()) }; } });
            t.push_back({ "Rendering.Camera.setRotation", "Camera", true, {{"rotation", P::Vec3}}, {},
                "Engine::Rendering::Camera::setRotation",
                [](Ctx&, const VV& a){ Cam::setRotation(aV3(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.fov", "Camera", false, {}, {{"degrees", P::Float}},
                "Engine::Rendering::Camera::fov",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Cam::fov()) }; } });
            t.push_back({ "Rendering.Camera.setFov", "Camera", true, {{"degrees", P::Float}}, {},
                "Engine::Rendering::Camera::setFov",
                [](Ctx&, const VV& a){ Cam::setFov(aF(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.hasRig", "Camera", false, {}, {{"has", P::Bool}},
                "Engine::Rendering::Camera::hasRig",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Cam::hasRig()) }; } });
            t.push_back({ "Rendering.Camera.setRigMode", "Camera", true, { engineEnumP<Cam::CameraRigMode>("mode") }, {},
                "Engine::Rendering::Camera::setRigMode",
                [](Ctx&, const VV& a){ Cam::setRigMode(aE<Cam::CameraRigMode>(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.rigMode", "Camera", false, {}, { engineEnumP<Cam::CameraRigMode>("mode") },
                "Engine::Rendering::Camera::rigMode",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Cam::rigMode()) }; } });
            t.push_back({ "Rendering.Camera.setRigTarget", "Camera", true, { targetIn }, {},
                "Engine::Rendering::Camera::setRigTarget",
                [ent](Ctx&, const VV& a){ Cam::setRigTarget(ent(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.rigTarget", "Camera", false, {}, { targetOut },
                "Engine::Rendering::Camera::rigTarget",
                [](Ctx&, const VV&){ return VV{ Value::ofInt(static_cast<int>(Cam::rigTarget().id())) }; } });
            t.push_back({ "Rendering.Camera.setArmLength", "Camera", true, {{"length", P::Float}}, {},
                "Engine::Rendering::Camera::setArmLength",
                [](Ctx&, const VV& a){ Cam::setArmLength(aF(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.armLength", "Camera", false, {}, {{"length", P::Float}},
                "Engine::Rendering::Camera::armLength",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Cam::armLength()) }; } });
            t.push_back({ "Rendering.Camera.setArmOffset", "Camera", true, {{"offset", P::Vec3}}, {},
                "Engine::Rendering::Camera::setArmOffset",
                [](Ctx&, const VV& a){ Cam::setArmOffset(aV3(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.armOffset", "Camera", false, {}, {{"offset", P::Vec3}},
                "Engine::Rendering::Camera::armOffset",
                [](Ctx&, const VV&){ return VV{ v3(Cam::armOffset()) }; } });
            t.push_back({ "Rendering.Camera.setPivotOffset", "Camera", true, {{"offset", P::Vec3}}, {},
                "Engine::Rendering::Camera::setPivotOffset",
                [](Ctx&, const VV& a){ Cam::setPivotOffset(aV3(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.pivotOffset", "Camera", false, {}, {{"offset", P::Vec3}},
                "Engine::Rendering::Camera::pivotOffset",
                [](Ctx&, const VV&){ return VV{ v3(Cam::pivotOffset()) }; } });
            t.push_back({ "Rendering.Camera.setTargetYawMode", "Camera", true, { engineEnumP<Cam::CameraTargetYawMode>("mode") }, {},
                "Engine::Rendering::Camera::setTargetYawMode",
                [](Ctx&, const VV& a){ Cam::setTargetYawMode(aE<Cam::CameraTargetYawMode>(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.targetYawMode", "Camera", false, {}, { engineEnumP<Cam::CameraTargetYawMode>("mode") },
                "Engine::Rendering::Camera::targetYawMode",
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Cam::targetYawMode()) }; } });
            t.push_back({ "Rendering.Camera.rigYaw", "Camera", false, {}, {{"degrees", P::Float}},
                "Engine::Rendering::Camera::rigYaw",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Cam::rigYaw()) }; } });
            t.push_back({ "Rendering.Camera.rigPitch", "Camera", false, {}, {{"degrees", P::Float}},
                "Engine::Rendering::Camera::rigPitch",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Cam::rigPitch()) }; } });
            t.push_back({ "Rendering.Camera.addYawPitch", "Camera", true, {{"deltaYaw", P::Float}, {"deltaPitch", P::Float}}, {},
                "Engine::Rendering::Camera::addYawPitch",
                [](Ctx&, const VV& a){ Cam::addYawPitch(aF(a, 0), aF(a, 1)); return VV{}; } });
            t.push_back({ "Rendering.Camera.setRigRoll", "Camera", true, {{"degrees", P::Float}}, {},
                "Engine::Rendering::Camera::setRigRoll",
                [](Ctx&, const VV& a){ Cam::setRigRoll(aF(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.rigRoll", "Camera", false, {}, {{"degrees", P::Float}},
                "Engine::Rendering::Camera::rigRoll",
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Cam::rigRoll()) }; } });
            t.push_back({ "Rendering.Camera.setLagEnabled", "Camera", true, {{"enabled", P::Bool}}, {},
                "Engine::Rendering::Camera::setLagEnabled",
                [](Ctx&, const VV& a){ Cam::setLagEnabled(aB(a, 0)); return VV{}; } });
            t.push_back({ "Rendering.Camera.isLagEnabled", "Camera", false, {}, {{"enabled", P::Bool}},
                "Engine::Rendering::Camera::isLagEnabled",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Cam::isLagEnabled()) }; } });
            t.push_back({ "Rendering.Camera.setLagSpeeds", "Camera", true, {{"position", P::Float}, {"rotation", P::Float}}, {},
                "Engine::Rendering::Camera::setLagSpeeds",
                [](Ctx&, const VV& a){ Cam::setLagSpeeds(aF(a, 0), aF(a, 1)); return VV{}; } });
            t.push_back({ "Rendering.Camera.snapRig", "Camera", true, {}, {},
                "Engine::Rendering::Camera::snapRig",
                [](Ctx&, const VV&){ Cam::snapRig(); return VV{}; } });
            t.push_back({ "Rendering.Camera.playShake", "Camera", true, { engineEnumP<Cam::ShakePreset>("preset") }, { shakeOut },
                "Engine::Rendering::Camera::playShake",
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Cam::playShake(aE<Cam::ShakePreset>(a, 0)).id())) }; } });
            // C++ has it as the playShake(asset) overload; a row names one distinct
            // function, so the row (and the scripts) use its playShakeAsset twin.
            t.push_back({ "Rendering.Camera.playShakeAsset", "Camera", true, { assetP("shake", HE::AssetType::CameraShake) }, { shakeOut },
                "Engine::Rendering::Camera::playShakeAsset",
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Cam::playShakeAsset(aS(a, 0)).id())) }; } });
            t.push_back({ "Rendering.Camera.stopAllShakes", "Camera", true, {}, {},
                "Engine::Rendering::Camera::stopAllShakes",
                [](Ctx&, const VV&){ Cam::stopAllShakes(); return VV{}; } });
            t.push_back({ "Rendering.Camera.kickFov", "Camera", true, {{"degrees", P::Float}, {"attack", P::Float}, {"hold", P::Float}, {"decay", P::Float}}, {},
                "Engine::Rendering::Camera::kickFov",
                [](Ctx&, const VV& a){ Cam::kickFov(aF(a, 0), aF(a, 1), aF(a, 2), aF(a, 3)); return VV{}; } });
            t.push_back({ "Rendering.Camera.blendTo", "Camera", true,
                { cameraIn, {"seconds", P::Float}, engineEnumP<Cam::CameraBlendCurve>("curve") }, {},
                "Engine::Rendering::Camera::blendTo",
                [ent](Ctx&, const VV& a){ Cam::blendTo(ent(a, 0), aF(a, 1), aE<Cam::CameraBlendCurve>(a, 2)); return VV{}; } });
            t.push_back({ "Rendering.Camera.isBlending", "Camera", false, {}, {{"blending", P::Bool}},
                "Engine::Rendering::Camera::isBlending",
                [](Ctx&, const VV&){ return VV{ Value::ofBool(Cam::isBlending()) }; } });
            // The result pins are named like the members of ScreenPoint and ScreenRay.
            t.push_back({ "Rendering.Camera.worldToScreen", "Camera", false, {{"position", P::Vec3}},
                {{"position", P::Vec2}, {"isInFront", P::Bool}, {"isOnScreen", P::Bool}},
                "Engine::Rendering::Camera::worldToScreen",
                [](Ctx&, const VV& a){
                    const Cam::ScreenPoint s = Cam::worldToScreen(aV3(a, 0));
                    return VV{ Value::ofVec2(s.position), Value::ofBool(s.isInFront), Value::ofBool(s.isOnScreen) }; } });
            t.push_back({ "Rendering.Camera.screenToRay", "Camera", false, {{"position", P::Vec2}},
                {{"origin", P::Vec3}, {"direction", P::Vec3}},
                "Engine::Rendering::Camera::screenToRay",
                [](Ctx&, const VV& a){
                    const Cam::ScreenRay r = Cam::screenToRay(aV2(a, 0));
                    return VV{ v3(r.origin), v3(r.direction) }; } });
            t.push_back({ "Rendering.Camera.CameraShake.stop", "Camera", true, { shakeIn }, {},
                "Engine::Rendering::Camera::CameraShake::stop",
                [](Ctx&, const VV& a){ Cam::CameraShake::stop(static_cast<uint32_t>(aI(a, 0))); return VV{}; } });
            t.push_back({ "Rendering.Camera.CameraShake.isPlaying", "Camera", false, { shakeIn }, {{"playing", P::Bool}},
                "Engine::Rendering::Camera::CameraShake::isPlaying",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Cam::CameraShake::isPlaying(static_cast<uint32_t>(aI(a, 0)))) }; } });

            t.push_back({ "Rendering.Material.param", "Material", false, { entityIn, {"name", P::String} }, {{"value", P::Color}},
                "Engine::Rendering::Material::param",
                [ent](Ctx&, const VV& a){ return VV{ Value::ofColor(Mat::param(ent(a, 0), aS(a, 1))) }; } });
            t.push_back({ "Rendering.Material.setParam", "Material", true,
                { entityIn, {"name", P::String}, {"value", P::Color} }, {{"ok", P::Bool}},
                "Engine::Rendering::Material::setParam",
                [ent](Ctx&, const VV& a){ return VV{ Value::ofBool(Mat::setParam(ent(a, 0), aS(a, 1), aV4(a, 2))) }; } });

            // Effects: the emitter is a handle (its id is the entity's), so a
            // trail's play next to it can never be the same node.
            t.push_back({ "Rendering.Effects.particleEmitter", "Effects", false, { entityIn }, { emitterOut },
                "Engine::Rendering::Effects::particleEmitter",
                [ent](Ctx&, const VV& a){ return VV{ Value::ofInt(static_cast<int>(Fx::particleEmitter(ent(a, 0)).id())) }; } });
            t.push_back({ "Rendering.Effects.ParticleEmitter.play", "Effects", true, { emitterIn }, {},
                "Engine::Rendering::Effects::ParticleEmitter::play",
                [](Ctx&, const VV& a){ Fx::ParticleEmitter::play(static_cast<uint32_t>(aI(a, 0))); return VV{}; } });
            t.push_back({ "Rendering.Effects.ParticleEmitter.stop", "Effects", true, { emitterIn }, {},
                "Engine::Rendering::Effects::ParticleEmitter::stop",
                [](Ctx&, const VV& a){ Fx::ParticleEmitter::stop(static_cast<uint32_t>(aI(a, 0))); return VV{}; } });
            t.push_back({ "Rendering.Effects.ParticleEmitter.burst", "Effects", true, { emitterIn, {"count", P::Int} }, {{"emitted", P::Int}},
                "Engine::Rendering::Effects::ParticleEmitter::burst",
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(Fx::ParticleEmitter::burst(static_cast<uint32_t>(aI(a, 0)), aI(a, 1))) }; } });
            t.push_back({ "Rendering.Effects.ParticleEmitter.isPlaying", "Effects", false, { emitterIn }, {{"playing", P::Bool}},
                "Engine::Rendering::Effects::ParticleEmitter::isPlaying",
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Fx::ParticleEmitter::isPlaying(static_cast<uint32_t>(aI(a, 0)))) }; } });
            // Factors: left off or unwired = 1 = as authored (kDefs), never an effect at 0.
            auto setFxScale = [&](const char* id, const char* cpp, void (*fn)(::Engine::ParticleEmitter, float)) {
                t.push_back({ id, "Effects", true, { emitterIn, {"scale", P::Float} }, {}, cpp,
                    [fn](Ctx&, const VV& a){
                        fn(static_cast<uint32_t>(aI(a, 0)), a.size() > 1 ? aF(a, 1) : 1.0f); return VV{}; } });
            };
            setFxScale("Rendering.Effects.ParticleEmitter.setRateScale",
                       "Engine::Rendering::Effects::ParticleEmitter::setRateScale", &Fx::ParticleEmitter::setRateScale);
            setFxScale("Rendering.Effects.ParticleEmitter.setSpeedScale",
                       "Engine::Rendering::Effects::ParticleEmitter::setSpeedScale", &Fx::ParticleEmitter::setSpeedScale);
            setFxScale("Rendering.Effects.ParticleEmitter.setSizeScale",
                       "Engine::Rendering::Effects::ParticleEmitter::setSizeScale", &Fx::ParticleEmitter::setSizeScale);
            setFxScale("Rendering.Effects.ParticleEmitter.setLifetimeScale",
                       "Engine::Rendering::Effects::ParticleEmitter::setLifetimeScale", &Fx::ParticleEmitter::setLifetimeScale);
        }

        // Engine::Input: the devices of this frame, the project's actions per
        // player, and the routing between game and UI (Input.md). The apps push
        // the snapshot each frame, so the getters are pure.
        {
            namespace In = ::Engine::Input;
            namespace Ac = ::Engine::Input::Actions;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto en = [](const VV& a, size_t k) { return aI(a, k); };
            row("Input.Keyboard.isDown", "Keyboard", false, { engineEnumP<In::Key>("key") }, {{"down", P::Bool}},
                [en](Ctx&, const VV& a){ return VV{ Value::ofBool(In::Keyboard::isDown(static_cast<In::Key>(en(a, 0)))) }; });

            row("Input.Mouse.isDown", "Mouse", false, { engineEnumP<In::MouseButton>("button") }, {{"down", P::Bool}},
                [en](Ctx&, const VV& a){
                    return VV{ Value::ofBool(In::Mouse::isDown(static_cast<In::MouseButton>(en(a, 0)))) }; });
            row("Input.Mouse.position", "Mouse", false, {}, {{"position", P::Vec2}},
                [](Ctx&, const VV&){ return VV{ Value::ofVec2(In::Mouse::position()) }; });
            row("Input.Mouse.delta", "Mouse", false, {}, {{"delta", P::Vec2}},
                [](Ctx&, const VV&){ return VV{ Value::ofVec2(In::Mouse::delta()) }; });
            row("Input.Mouse.scrollDelta", "Mouse", false, {}, {{"scroll", P::Vec2}},
                [](Ctx&, const VV&){ return VV{ Value::ofVec2(In::Mouse::scrollDelta()) }; });

            row("Input.Touch.count", "Touch", false, {}, {{"count", P::Int}},
                [](Ctx&, const VV&){ return VV{ Value::ofInt(In::Touch::count()) }; });
            row("Input.Touch.position", "Touch", false, {{"index", P::Int}}, {{"position", P::Vec2}},
                [](Ctx&, const VV& a){ return VV{ Value::ofVec2(In::Touch::position(static_cast<int>(aI(a, 0)))) }; });
            row("Input.Touch.id", "Touch", false, {{"index", P::Int}}, {{"id", P::Int}},
                [](Ctx&, const VV& a){ return VV{ Value::ofInt(In::Touch::id(static_cast<int>(aI(a, 0)))) }; });

            row("Input.Gamepad.isConnected", "Gamepad", false, {}, {{"connected", P::Bool}},
                [](Ctx&, const VV&){ return VV{ Value::ofBool(In::Gamepad::isConnected()) }; });
            row("Input.Gamepad.isDown", "Gamepad", false, { engineEnumP<In::GamepadButton>("button") }, {{"down", P::Bool}},
                [en](Ctx&, const VV& a){
                    return VV{ Value::ofBool(In::Gamepad::isDown(static_cast<In::GamepadButton>(en(a, 0)))) }; });
            row("Input.Gamepad.axis", "Gamepad", false, { engineEnumP<In::GamepadAxis>("axis") }, {{"value", P::Float}},
                [en](Ctx&, const VV& a){
                    return VV{ Value::ofFloat(In::Gamepad::axis(static_cast<In::GamepadAxis>(en(a, 0)))) }; });
            row("Input.Gamepad.rumble", "Gamepad", true,
                {{"low", P::Float}, {"high", P::Float}, {"duration", P::Float}}, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(In::Gamepad::rumble(aF(a, 0), aF(a, 1), aF(a, 2))) }; });
            row("Input.Gamepad.rumbleTriggers", "Gamepad", true,
                {{"left", P::Float}, {"right", P::Float}, {"duration", P::Float}}, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){
                    return VV{ Value::ofBool(In::Gamepad::rumbleTriggers(aF(a, 0), aF(a, 1), aF(a, 2))) }; });
            row("Input.Gamepad.stopRumble", "Gamepad", true, {}, {},
                [](Ctx&, const VV&){ In::Gamepad::stopRumble(); return VV{}; });

            // Actions: the player comes last, an object reference (Ref pin);
            // unwired or left off in Lua/Python it is local player 1.
            ApiParam playerIn{ "player", P::Ref };
            playerIn.handle = "Player";
            const ApiParam actionIn{ "action", P::String };
            const ApiParam deviceIn = engineEnumP<In::InputDevice>("device");
            auto pl = [](const VV& a, size_t k) { return ::Engine::Player(aR(a, k)); };
            row("Input.Actions.isDown", "Actions", false, { actionIn, playerIn }, {{"down", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Ac::isDown(aS(a, 0), pl(a, 1))) }; });
            row("Input.Actions.wasPressed", "Actions", false, { actionIn, playerIn }, {{"pressed", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Ac::wasPressed(aS(a, 0), pl(a, 1))) }; });
            row("Input.Actions.wasReleased", "Actions", false, { actionIn, playerIn }, {{"released", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Ac::wasReleased(aS(a, 0), pl(a, 1))) }; });
            row("Input.Actions.axis", "Actions", false, { actionIn, playerIn }, {{"value", P::Float}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ac::axis(aS(a, 0), pl(a, 1))) }; });
            row("Input.Actions.axis2D", "Actions", false, { actionIn, playerIn }, {{"value", P::Vec2}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofVec2(Ac::axis2D(aS(a, 0), pl(a, 1))) }; });
            row("Input.Actions.beginRebind", "Actions", true, { actionIn, deviceIn, playerIn }, {{"ok", P::Bool}},
                [pl, en](Ctx&, const VV& a){
                    return VV{ Value::ofBool(Ac::beginRebind(aS(a, 0), static_cast<In::InputDevice>(en(a, 1)), pl(a, 2))) }; });
            row("Input.Actions.cancelRebind", "Actions", true, { playerIn }, {},
                [pl](Ctx&, const VV& a){ Ac::cancelRebind(pl(a, 0)); return VV{}; });
            row("Input.Actions.isRebinding", "Actions", false, { playerIn }, {{"rebinding", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Ac::isRebinding(pl(a, 0))) }; });
            row("Input.Actions.rebindConflicts", "Actions", false, { playerIn }, {{"actions", P::String, /*isArray=*/true}},
                [pl](Ctx&, const VV& a){
                    Value arr = Value::ofArray(P::String);
                    for (const std::string& s : Ac::rebindConflicts(pl(a, 0))) arr.items.push_back(Value::ofString(s));
                    return VV{ std::move(arr) }; });
            row("Input.Actions.bindingName", "Actions", false, { actionIn, deviceIn, playerIn }, {{"name", P::String}},
                [pl, en](Ctx&, const VV& a){
                    return VV{ Value::ofString(Ac::bindingName(aS(a, 0), static_cast<In::InputDevice>(en(a, 1)), pl(a, 2))) }; });
            row("Input.Actions.resetBindings", "Actions", true, { playerIn }, {},
                [pl](Ctx&, const VV& a){ Ac::resetBindings(pl(a, 0)); return VV{}; });
            row("Input.Actions.saveBindings", "Actions", true, { playerIn }, {{"ok", P::Bool}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofBool(Ac::saveBindings(pl(a, 0))) }; });

            // One node with the mode as an enum pin replaces the three "Set Input Mode: …".
            row("Input.Routing.setMode", "Routing", true, { engineEnumP<In::InputMode>("mode") }, {},
                [en](Ctx&, const VV& a){ In::Routing::setMode(static_cast<In::InputMode>(en(a, 0))); return VV{}; });
            row("Input.Routing.mode", "Routing", false, {}, { engineEnumP<In::InputMode>("mode") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(In::Routing::mode()) }; });
        }

        // Engine::Audio: sounds by handle and the runtime bus layer (Audio.md).
        {
            namespace Pb = ::Engine::Audio::Playback;
            namespace Sn = ::Engine::Audio::Playback::Sound;
            namespace Mx = ::Engine::Audio::Mixer;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            ApiParam soundIn{ "sound", P::Int };
            soundIn.handle = "Sound";
            auto snd = [](const VV& a) { return ::Engine::Sound(static_cast<uint32_t>(aI(a, 0))); };
            // Two results (answer 39): the Sound, invalid on failure, and whether it started.
            auto played = [](const Pb::PlayResult& r) {
                return VV{ Value::ofInt(static_cast<int>(r.sound.id())), Value::ofBool(r.success) };
            };
            // Lua/Python may leave the trailing arguments off; each answers its default.
            auto fOr = [](const VV& a, size_t k, float d) { return a.size() > k ? aF(a, k) : d; };
            row("Audio.Playback.play", "Playback", true,
                { assetP("asset", HE::AssetType::Audio), {"volume", P::Float}, {"pitch", P::Float}, {"loop", P::Bool} },
                { soundIn, {"success", P::Bool} },
                [played, fOr](Ctx&, const VV& a){
                    return played(Pb::play(aS(a, 0), fOr(a, 1, 1.0f), fOr(a, 2, 1.0f), aB(a, 3))); });
            row("Audio.Playback.playAt", "Playback", true,
                { assetP("asset", HE::AssetType::Audio), {"position", P::Vec3}, {"volume", P::Float},
                  {"pitch", P::Float}, {"loop", P::Bool}, {"minDistance", P::Float}, {"maxDistance", P::Float} },
                { soundIn, {"success", P::Bool} },
                [played, fOr](Ctx&, const VV& a){
                    return played(Pb::playAt(aS(a, 0), aV3(a, 1), fOr(a, 2, 1.0f), fOr(a, 3, 1.0f), aB(a, 4),
                                             fOr(a, 5, 1.0f), fOr(a, 6, 20.0f))); });
            {
                ApiParam layersIn = assetP("layers", HE::AssetType::Audio), soundsOut = soundIn;
                soundsOut.name   = "sounds";
                layersIn.isArray = soundsOut.isArray = true;
                row("Audio.Playback.playLayers", "Playback", true,
                    { layersIn, {"volume", P::Float}, {"loop", P::Bool} }, { soundsOut },
                    [fOr](Ctx&, const VV& a){
                        std::vector<std::string> layers;
                        if (!a.empty()) for (const Value& v : a[0].items) layers.push_back(v.s);
                        Value arr = Value::ofArray(P::Int);
                        for (const ::Engine::Sound s : Pb::playLayers(layers, fOr(a, 1, 1.0f), aB(a, 2)))
                            arr.items.push_back(Value::ofInt(static_cast<int>(s.id())));
                        return VV{ std::move(arr) }; });
            }
            row("Audio.Playback.stopAll", "Playback", true, {}, {},
                [](Ctx&, const VV&){ Pb::stopAll(); return VV{}; });

            // The Sound's own functions (sound:pause() in Lua and Python).
            auto act = [&](const char* id, void (*fn)(::Engine::Sound)) {
                row(id, "Sound", true, { soundIn }, {}, [snd, fn](Ctx&, const VV& a){ fn(snd(a)); return VV{}; });
            };
            auto askB = [&](const char* id, const char* out, bool (*fn)(::Engine::Sound)) {
                row(id, "Sound", false, { soundIn }, {{out, P::Bool}},
                    [snd, fn](Ctx&, const VV& a){ return VV{ Value::ofBool(fn(snd(a))) }; });
            };
            auto askF = [&](const char* id, const char* out, float (*fn)(::Engine::Sound)) {
                row(id, "Sound", false, { soundIn }, {{out, P::Float}},
                    [snd, fn](Ctx&, const VV& a){ return VV{ Value::ofFloat(fn(snd(a))) }; });
            };
            auto setF = [&](const char* id, const char* in, void (*fn)(::Engine::Sound, float), float def = 0.0f) {
                row(id, "Sound", true, { soundIn, {in, P::Float} }, {},
                    [snd, fOr, fn, def](Ctx&, const VV& a){ fn(snd(a), fOr(a, 1, def)); return VV{}; });
            };
            // The bus is its name, a String pin typed for the project-bus dropdown
            // (as Settings.Audio's).
            ApiParam busIn{ "bus", P::String };
            busIn.typeName = kAudioBusTypeName;
            act("Audio.Playback.Sound.stop", &Sn::stop);
            act("Audio.Playback.Sound.pause", &Sn::pause);
            act("Audio.Playback.Sound.resume", &Sn::resume);
            askB("Audio.Playback.Sound.isPlaying", "playing", &Sn::isPlaying);
            askB("Audio.Playback.Sound.isPaused", "paused", &Sn::isPaused);
            setF("Audio.Playback.Sound.setVolume", "volume", &Sn::setVolume);
            askF("Audio.Playback.Sound.volume", "volume", &Sn::volume);
            row("Audio.Playback.Sound.fadeTo", "Sound", true, { soundIn, {"volume", P::Float}, {"seconds", P::Float} }, {},
                [snd, fOr](Ctx&, const VV& a){ Sn::fadeTo(snd(a), fOr(a, 1, 1.0f), fOr(a, 2, 1.0f)); return VV{}; });
            setF("Audio.Playback.Sound.fadeOut", "seconds", &Sn::fadeOut, 1.0f);
            setF("Audio.Playback.Sound.setLowPass", "hz", &Sn::setLowPass, 800.0f);
            row("Audio.Playback.Sound.setBus", "Sound", true, { soundIn, busIn }, {},
                [snd](Ctx&, const VV& a){ Sn::setBus(snd(a), ::Engine::Audio::AudioBus(aS(a, 1), ::Engine::Audio::AudioBus::Unchecked{})); return VV{}; });
            setF("Audio.Playback.Sound.setPitch", "pitch", &Sn::setPitch);
            askF("Audio.Playback.Sound.pitch", "pitch", &Sn::pitch);
            row("Audio.Playback.Sound.setLooping", "Sound", true, { soundIn, {"loop", P::Bool} }, {},
                [snd](Ctx&, const VV& a){ Sn::setLooping(snd(a), aB(a, 1)); return VV{}; });
            askB("Audio.Playback.Sound.isLooping", "looping", &Sn::isLooping);
            row("Audio.Playback.Sound.setPosition", "Sound", true, { soundIn, {"position", P::Vec3} }, {},
                [snd](Ctx&, const VV& a){ Sn::setPosition(snd(a), aV3(a, 1)); return VV{}; });
            row("Audio.Playback.Sound.position", "Sound", false, { soundIn }, {{"position", P::Vec3}},
                [snd](Ctx&, const VV& a){ return VV{ v3(Sn::position(snd(a))) }; });
            setF("Audio.Playback.Sound.seek", "seconds", &Sn::seek);
            askF("Audio.Playback.Sound.time", "seconds", &Sn::time);
            askF("Audio.Playback.Sound.length", "seconds", &Sn::length);

            // The runtime layer.
            row("Audio.Mixer.setVolume", "Mixer", true, { busIn, {"volume", P::Float} }, {},
                [](Ctx&, const VV& a){ Mx::setVolume(::Engine::Audio::AudioBus(aS(a, 0), ::Engine::Audio::AudioBus::Unchecked{}), aF(a, 1)); return VV{}; });
            row("Audio.Mixer.volume", "Mixer", false, { busIn }, {{"volume", P::Float}},
                [](Ctx&, const VV& a){ return VV{ Value::ofFloat(Mx::volume(::Engine::Audio::AudioBus(aS(a, 0), ::Engine::Audio::AudioBus::Unchecked{}))) }; });
            row("Audio.Mixer.setLowPass", "Mixer", true, { busIn, {"hz", P::Float} }, {},
                [fOr](Ctx&, const VV& a){ Mx::setLowPass(::Engine::Audio::AudioBus(aS(a, 0), ::Engine::Audio::AudioBus::Unchecked{}), fOr(a, 1, 800.0f)); return VV{}; });
            // The handle itself (Audio.md "Additions"): built from a name (an
            // unknown one warns and stays invalid), and its name and validity.
            namespace Au = ::Engine::Audio;
            ApiParam busOut{ "bus", P::String };
            busOut.typeName = kAudioBusTypeName;
            row("Audio.AudioBus.AudioBus", "AudioBus", false, { {"name", P::String} }, { busOut },
                // The constructor warns about an unknown name (C++ does too).
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Au::AudioBus(aS(a, 0)).name()) }; });
            row("Audio.AudioBus.name", "AudioBus", false, { busIn }, {{"name", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(aS(a, 0)) }; });
            row("Audio.AudioBus.isValid", "AudioBus", false, { busIn }, {{"valid", P::Bool}},
                [](Ctx&, const VV& a){
                    return VV{ Value::ofBool(Au::AudioBus(aS(a, 0), Au::AudioBus::Unchecked{}).isValid()) }; });
        }

        // Engine::UI: live widgets and their elements (UI.md). A Widget is the
        // object reference the Create Widget node hands out (a Ref pin), so the
        // built-in nodes and these rows wire together; a WidgetElement is an Int.
        {
            using W = ::Engine::UI::Widget;
            namespace El = ::Engine::UI::WidgetElement;
            namespace U = ::Engine::UI;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto handleP = [](const char* name, const char* handle, P type)
            {
                ApiParam p{ name, type };
                p.handle = handle;
                return p;
            };
            const ApiParam widgetIn = handleP("widget", "Widget", P::Ref);
            const ApiParam elementIn = handleP("element", "WidgetElement", P::Int);
            auto wg = [](const VV& a, size_t k) { return ::Engine::Widget(aR(a, k)); };
            auto el = [](const VV& a, size_t k) { return ::Engine::WidgetElement(static_cast<uint32_t>(aI(a, k))); };
            auto wOut = [](::Engine::Widget w) { return VV{ Value::ofRef(w.id()) }; };
            auto eOut = [](::Engine::WidgetElement e) { return VV{ Value::ofInt(static_cast<int>(e.id())) }; };
            auto en = [](const VV& a, size_t k) { return aI(a, k); };
            auto B = [](bool v) { return VV{ Value::ofBool(v) }; };
            auto I = [](int v) { return VV{ Value::ofInt(v) }; };

            // Lifecycle and layers.
            row("UI.Widget.create", "Widget", true, { assetP("asset", HE::AssetType::Widget) },
                { handleP("widget", "Widget", P::Ref) },
                [wOut](Ctx&, const VV& a){ return wOut(W::create(aS(a, 0))); });
            row("UI.Widget.destroy", "Widget", true, { widgetIn }, {},
                [wg](Ctx&, const VV& a){ W::destroy(wg(a, 0)); return VV{}; });
            row("UI.Widget.show", "Widget", true, { widgetIn }, {},
                [wg](Ctx&, const VV& a){ W::show(wg(a, 0)); return VV{}; });
            row("UI.Widget.hide", "Widget", true, { widgetIn }, {},
                [wg](Ctx&, const VV& a){ W::hide(wg(a, 0)); return VV{}; });
            row("UI.Widget.isVisible", "Widget", false, { widgetIn }, {{"visible", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::isVisible(wg(a, 0))); });
            row("UI.Widget.setZOrder", "Widget", true, { widgetIn, {"z", P::Int} }, {},
                [wg](Ctx&, const VV& a){ W::setZOrder(wg(a, 0), aI(a, 1)); return VV{}; });
            row("UI.Widget.callFunction", "Widget", true, { widgetIn, {"name", P::String} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::callFunction(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.isDesignTime", "Widget", false, {}, {{"designTime", P::Bool}},
                [B](Ctx&, const VV&){ return B(W::isDesignTime()); });
            row("UI.Widget.showModal", "Widget", true, { widgetIn }, {},
                [wg](Ctx&, const VV& a){ W::showModal(wg(a, 0)); return VV{}; });
            row("UI.Widget.openPopup", "Widget", true, { widgetIn, {"position", P::Vec2} }, {},
                [wg](Ctx&, const VV& a){ W::openPopup(wg(a, 0), aV2(a, 1)); return VV{}; });
            row("UI.Widget.openPopupAtPointer", "Widget", true, { widgetIn }, {},
                [wg](Ctx&, const VV& a){ W::openPopupAtPointer(wg(a, 0)); return VV{}; });
            row("UI.Widget.closeTopLayer", "Widget", true, {}, {{"closed", P::Bool}},
                [B](Ctx&, const VV&){ return B(W::closeTopLayer()); });

            // Children: a child is a live widget, addressed in its parent by element name.
            row("UI.Widget.removeChild", "Widget", true, { widgetIn, handleP("child", "Widget", P::Ref) }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::removeChild(wg(a, 0), wg(a, 1))); });
            row("UI.Widget.clearChildren", "Widget", true, { widgetIn, {"parent", P::String} }, {{"removed", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::clearChildren(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.child", "Widget", false, { widgetIn, {"element", P::String} },
                { handleP("child", "Widget", P::Ref) },
                [wg, wOut](Ctx&, const VV& a){ return wOut(W::child(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.element", "Widget", false, { widgetIn, {"name", P::String} }, { elementIn },
                [wg, eOut](Ctx&, const VV& a){ return eOut(W::element(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.focusedElement", "Widget", false, { widgetIn }, { elementIn },
                [wg, eOut](Ctx&, const VV& a){ return eOut(W::focusedElement(wg(a, 0))); });
            // A HorizonCode object (an embedded component's Get Self) → the widget it is the logic of.
            row("UI.Widget.ofScript", "Widget", false, { objectP("script") }, { handleP("widget", "Widget", P::Ref) },
                [wOut](Ctx&, const VV& a){ return wOut(W::ofScript(aObj(a, 0))); });

            // Lists, addressed by the ListView's element name.
            row("UI.Widget.setListCount", "Widget", true, { widgetIn, {"list", P::String}, {"count", P::Int} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::setListCount(wg(a, 0), aS(a, 1), aI(a, 2))); });
            row("UI.Widget.listCount", "Widget", false, { widgetIn, {"list", P::String} }, {{"count", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::listCount(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.listRow", "Widget", false, { widgetIn, {"list", P::String}, {"index", P::Int} },
                { handleP("row", "Widget", P::Ref) },
                [wg, wOut](Ctx&, const VV& a){ return wOut(W::listRow(wg(a, 0), aS(a, 1), aI(a, 2))); });
            row("UI.Widget.refreshList", "Widget", true, { widgetIn, {"list", P::String} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::refreshList(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.openMenu", "Widget", true, { widgetIn, {"menu", P::String} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::openMenu(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.showToast", "Widget", true, { widgetIn, {"toast", P::String}, {"text", P::String} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::showToast(wg(a, 0), aS(a, 1), aS(a, 2))); });
            // `entity` is no handle pin, like spawn's parent: a typed first pin
            // would make this a method of Entity, and the function is Widget's.
            row("UI.Widget.ofEntity", "Widget", false, { {"entity", P::Int} },
                { handleP("widget", "Widget", P::Ref) },
                [wOut](Ctx&, const VV& a){ return wOut(W::ofEntity(::Engine::Entity(static_cast<uint32_t>(aI(a, 0))))); });
            row("UI.Widget.setListSelected", "Widget", true,
                { widgetIn, {"list", P::String}, {"index", P::Int}, {"selected", P::Bool} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::setListSelected(wg(a, 0), aS(a, 1), aI(a, 2), aB(a, 3))); });
            row("UI.Widget.selectedIndex", "Widget", false, { widgetIn, {"list", P::String} }, {{"index", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::selectedIndex(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.scrollListToItem", "Widget", true, { widgetIn, {"list", P::String}, {"index", P::Int} }, {{"ok", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::scrollListToItem(wg(a, 0), aS(a, 1), aI(a, 2))); });
            row("UI.Widget.selectionMode", "Widget", false, { widgetIn, {"list", P::String} },
                { engineEnumP<U::ListSelectionMode>("mode") },
                [wg](Ctx&, const VV& a){ return VV{ ofEngineEnum(W::selectionMode(wg(a, 0), aS(a, 1))) }; });
            row("UI.Widget.setSelectionMode", "Widget", true,
                { widgetIn, {"list", P::String}, engineEnumP<U::ListSelectionMode>("mode") }, {{"ok", P::Bool}},
                [wg, en, B](Ctx&, const VV& a){
                    return B(W::setSelectionMode(wg(a, 0), aS(a, 1), static_cast<U::ListSelectionMode>(en(a, 2)))); });

            // Authored clips, by name.
            row("UI.Widget.playClip", "Widget", true,
                { widgetIn, {"clip", P::String}, {"restoreAfterCompleted", P::Bool},
                  engineEnumP<U::WidgetAnimDirection>("direction") }, {{"ok", P::Bool}},
                [wg, en, B](Ctx&, const VV& a){
                    return B(W::playClip(wg(a, 0), aS(a, 1), aB(a, 2), static_cast<U::WidgetAnimDirection>(en(a, 3)))); });
            row("UI.Widget.playClipLooped", "Widget", true,
                { widgetIn, {"clip", P::String}, {"loop", P::Bool},
                  engineEnumP<U::WidgetAnimDirection>("direction") }, {{"ok", P::Bool}},
                [wg, en, B](Ctx&, const VV& a){
                    return B(W::playClipLooped(wg(a, 0), aS(a, 1), aB(a, 2), static_cast<U::WidgetAnimDirection>(en(a, 3)))); });
            row("UI.Widget.stopClip", "Widget", true, { widgetIn, {"clip", P::String} }, {{"stopped", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::stopClip(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.isClipPlaying", "Widget", false, { widgetIn, {"clip", P::String} }, {{"playing", P::Bool}},
                [wg, B](Ctx&, const VV& a){ return B(W::isClipPlaying(wg(a, 0), aS(a, 1))); });
            row("UI.Widget.stopAllAnimations", "Widget", true, { widgetIn }, {{"stopped", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::stopAllAnimations(wg(a, 0))); });
            row("UI.Widget.restoreOriginalState", "Widget", true, { widgetIn }, {{"restored", P::Int}},
                [wg, I](Ctx&, const VV& a){ return I(W::restoreOriginalState(wg(a, 0))); });

            // One element (element:setText(t) in Lua and Python).
            row("UI.WidgetElement.name", "WidgetElement", false, { elementIn }, {{"name", P::String}},
                [el](Ctx&, const VV& a){ return VV{ Value::ofString(El::name(el(a, 0))) }; });
            row("UI.WidgetElement.parent", "WidgetElement", false, { elementIn }, { handleP("parent", "WidgetElement", P::Int) },
                [el, eOut](Ctx&, const VV& a){ return eOut(El::parent(el(a, 0))); });
            row("UI.WidgetElement.text", "WidgetElement", false, { elementIn }, {{"text", P::String}},
                [el](Ctx&, const VV& a){ return VV{ Value::ofString(El::text(el(a, 0))) }; });
            row("UI.WidgetElement.setText", "WidgetElement", true, { elementIn, {"text", P::String} }, {},
                [el](Ctx&, const VV& a){ El::setText(el(a, 0), aS(a, 1)); return VV{}; });
            row("UI.WidgetElement.setVisible", "WidgetElement", true, { elementIn, {"visible", P::Bool} }, {},
                [el](Ctx&, const VV& a){ El::setVisible(el(a, 0), aB(a, 1)); return VV{}; });
            row("UI.WidgetElement.isEnabled", "WidgetElement", false, { elementIn }, {{"enabled", P::Bool}},
                [el, B](Ctx&, const VV& a){ return B(El::isEnabled(el(a, 0))); });
            row("UI.WidgetElement.setEnabled", "WidgetElement", true, { elementIn, {"enabled", P::Bool} }, {},
                [el](Ctx&, const VV& a){ El::setEnabled(el(a, 0), aB(a, 1)); return VV{}; });
            row("UI.WidgetElement.opacity", "WidgetElement", false, { elementIn }, {{"opacity", P::Float}},
                [el](Ctx&, const VV& a){ return VV{ Value::ofFloat(El::opacity(el(a, 0))) }; });
            row("UI.WidgetElement.setOpacity", "WidgetElement", true, { elementIn, {"opacity", P::Float} }, {},
                [el](Ctx&, const VV& a){ El::setOpacity(el(a, 0), aF(a, 1)); return VV{}; });
            row("UI.WidgetElement.setImage", "WidgetElement", true, { elementIn, assetP("texture", HE::AssetType::Texture) },
                {{"ok", P::Bool}},
                [el, B](Ctx&, const VV& a){ return B(El::setImage(el(a, 0), aS(a, 1))); });
            row("UI.WidgetElement.setMaterial", "WidgetElement", true, { elementIn, assetP("material", HE::AssetType::Material) },
                {{"ok", P::Bool}},
                [el, B](Ctx&, const VV& a){ return B(El::setMaterial(el(a, 0), aS(a, 1))); });
            row("UI.WidgetElement.setFont", "WidgetElement", true, { elementIn, assetP("font", HE::AssetType::Font) },
                {{"ok", P::Bool}},
                [el, B](Ctx&, const VV& a){ return B(El::setFont(el(a, 0), aS(a, 1))); });
            row("UI.WidgetElement.focus", "WidgetElement", true, { elementIn }, {{"ok", P::Bool}},
                [el, B](Ctx&, const VV& a){ return B(El::focus(el(a, 0))); });
            row("UI.WidgetElement.setItems", "WidgetElement", true,
                { elementIn, {"items", P::String, /*isArray=*/true} }, {},
                [el](Ctx&, const VV& a){
                    std::vector<std::string> items;
                    if (a.size() > 1) for (const Value& v : a[1].items) items.push_back(v.s);
                    El::setItems(el(a, 0), items);
                    return VV{}; });
            row("UI.WidgetElement.selectedIndex", "WidgetElement", false, { elementIn }, {{"index", P::Int}},
                [el, I](Ctx&, const VV& a){ return I(El::selectedIndex(el(a, 0))); });
            row("UI.WidgetElement.selectedText", "WidgetElement", false, { elementIn }, {{"text", P::String}},
                [el](Ctx&, const VV& a){ return VV{ Value::ofString(El::selectedText(el(a, 0))) }; });
            row("UI.WidgetElement.value", "WidgetElement", false, { elementIn }, {{"value", P::Float}},
                [el](Ctx&, const VV& a){ return VV{ Value::ofFloat(El::value(el(a, 0))) }; });
            row("UI.WidgetElement.setValue", "WidgetElement", true, { elementIn, {"value", P::Float} }, {},
                [el](Ctx&, const VV& a){ El::setValue(el(a, 0), aF(a, 1)); return VV{}; });
            row("UI.WidgetElement.addChild", "WidgetElement", true,
                { elementIn, assetP("widgetTemplate", HE::AssetType::Widget) }, { handleP("child", "Widget", P::Ref) },
                [el, wOut](Ctx&, const VV& a){ return wOut(El::addChild(el(a, 0), aS(a, 1))); });
            // Three rows for three pin types: a graph wires a pin, and a pin has a type.
            // Lua/Python may leave the ease off (Linear).
            auto ease = [en](const VV& a, size_t k) { return static_cast<U::UIEase>(a.size() > k ? en(a, k) : 0); };
            const ApiParam propIn = engineEnumP<U::WidgetProperty>("property");
            const ApiParam easeIn = engineEnumP<U::UIEase>("ease");
            auto prop = [en](const VV& a) { return static_cast<U::WidgetProperty>(en(a, 1)); };
            row("UI.WidgetElement.animate", "WidgetElement", true,
                { elementIn, propIn, {"to", P::Float}, {"seconds", P::Float}, easeIn }, {{"ok", P::Bool}},
                [el, prop, ease, B](Ctx&, const VV& a){ return B(El::animate(el(a, 0), prop(a), aF(a, 2), aF(a, 3), ease(a, 4))); });
            row("UI.WidgetElement.animateColor", "WidgetElement", true,
                { elementIn, propIn, {"to", P::Color}, {"seconds", P::Float}, easeIn }, {{"ok", P::Bool}},
                [el, prop, ease, B](Ctx&, const VV& a){ return B(El::animateColor(el(a, 0), prop(a), aV4(a, 2), aF(a, 3), ease(a, 4))); });
            row("UI.WidgetElement.animateVec2", "WidgetElement", true,
                { elementIn, propIn, {"to", P::Vec2}, {"seconds", P::Float}, easeIn }, {{"ok", P::Bool}},
                [el, prop, ease, B](Ctx&, const VV& a){ return B(El::animateVec2(el(a, 0), prop(a), aV2(a, 2), aF(a, 3), ease(a, 4))); });
            // Lua/Python may leave the property off: every tween of the element
            // (as stopAllAnimations), not property 0 (RenderOpacity).
            row("UI.WidgetElement.stopAnimation", "WidgetElement", true, { elementIn, propIn }, {{"stopped", P::Int}},
                [el, prop, I](Ctx&, const VV& a){
                    return I(a.size() < 2 ? El::stopAllAnimations(el(a, 0)) : El::stopAnimation(el(a, 0), prop(a))); });
            row("UI.WidgetElement.stopAllAnimations", "WidgetElement", true, { elementIn }, {{"stopped", P::Int}},
                [el, I](Ctx&, const VV& a){ return I(El::stopAllAnimations(el(a, 0))); });

            // Hud: an entity's UI element (entity:hud():setText(t) in Lua and Python).
            namespace Hd = ::Engine::UI::Hud;
            const ApiParam entityIn = handleP("entity", "Entity", P::Int);
            auto ent = [](const VV& a) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, 0))); };
            row("UI.Hud.text", "Hud", false, { entityIn }, {{"text", P::String}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofString(Hd::text(ent(a))) }; });
            row("UI.Hud.setText", "Hud", true, { entityIn, {"text", P::String} }, {},
                [ent](Ctx&, const VV& a){ Hd::setText(ent(a), aS(a, 1)); return VV{}; });
            row("UI.Hud.color", "Hud", false, { entityIn }, {{"color", P::Color}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofColor(Hd::color(ent(a))) }; });
            row("UI.Hud.setColor", "Hud", true, { entityIn, {"color", P::Color} }, {},
                [ent](Ctx&, const VV& a){ Hd::setColor(ent(a), aV4(a, 1)); return VV{}; });
            row("UI.Hud.isVisible", "Hud", false, { entityIn }, {{"visible", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Hd::isVisible(ent(a))); });
            row("UI.Hud.setVisible", "Hud", true, { entityIn, {"visible", P::Bool} }, {},
                [ent](Ctx&, const VV& a){ Hd::setVisible(ent(a), aB(a, 1)); return VV{}; });
            row("UI.Hud.position", "Hud", false, { entityIn }, {{"position", P::Vec2}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofVec2(Hd::position(ent(a))) }; });
            row("UI.Hud.setPosition", "Hud", true, { entityIn, {"position", P::Vec2} }, {},
                [ent](Ctx&, const VV& a){ Hd::setPosition(ent(a), aV2(a, 1)); return VV{}; });
            row("UI.Hud.size", "Hud", false, { entityIn }, {{"size", P::Vec2}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofVec2(Hd::size(ent(a))) }; });
            row("UI.Hud.setSize", "Hud", true, { entityIn, {"size", P::Vec2} }, {},
                [ent](Ctx&, const VV& a){ Hd::setSize(ent(a), aV2(a, 1)); return VV{}; });
            row("UI.Hud.setMaterialParam", "Hud", true, { entityIn, {"name", P::String}, {"value", P::Color} },
                {{"ok", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Hd::setMaterialParam(ent(a), aS(a, 1), aV4(a, 2))); });
            row("UI.Hud.setImage", "Hud", true, { entityIn, assetP("texture", HE::AssetType::Texture) }, {{"ok", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Hd::setImage(ent(a), aS(a, 1))); });
            row("UI.Hud.rotation", "Hud", false, { entityIn }, {{"degrees", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Hd::rotation(ent(a))) }; });
            row("UI.Hud.setRotation", "Hud", true, { entityIn, {"degrees", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Hd::setRotation(ent(a), aF(a, 1)); return VV{}; });
            row("UI.Hud.textSize", "Hud", false, { entityIn }, {{"size", P::Vec2}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofVec2(Hd::textSize(ent(a))) }; });

            // Theme: one place decides what the whole application looks like, and
            // the reader's text size beside it (one switch for the whole application).
            namespace Th = ::Engine::UI::Theme;
            row("UI.Theme.set", "Theme", true, { assetP("theme", HE::AssetType::Theme) }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Th::set(aS(a, 0))); });
            row("UI.Theme.setPreference", "Theme", true, { engineEnumP<U::ThemePreference>("preference") }, {},
                [en](Ctx&, const VV& a){ Th::setPreference(static_cast<U::ThemePreference>(en(a, 0))); return VV{}; });
            row("UI.Theme.preference", "Theme", false, {}, { engineEnumP<U::ThemePreference>("preference") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Th::preference()) }; });
            row("UI.Theme.mode", "Theme", false, {}, { engineEnumP<U::ThemeMode>("mode") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Th::mode()) }; });
            row("UI.Theme.setFontScale", "Theme", true, { {"scale", P::Float} }, {},
                [](Ctx&, const VV& a){ Th::setFontScale(aF(a, 0)); return VV{}; });
            row("UI.Theme.fontScale", "Theme", false, {}, {{"scale", P::Float}},
                [](Ctx&, const VV&){ return VV{ Value::ofFloat(Th::fontScale()) }; });

            // Cursor: process-wide. isPointerOverUI is a per-frame snapshot (pure,
            // like the input rows), what stops a menu click reaching the game.
            namespace Cu = ::Engine::UI::Cursor;
            row("UI.Cursor.setVisible", "Cursor", true, { {"visible", P::Bool} }, {},
                [](Ctx&, const VV& a){ Cu::setVisible(aB(a, 0)); return VV{}; });
            row("UI.Cursor.isVisible", "Cursor", false, {}, {{"visible", P::Bool}},
                [B](Ctx&, const VV&){ return B(Cu::isVisible()); });
            row("UI.Cursor.isPointerOverUI", "Cursor", false, {}, {{"over", P::Bool}},
                [B](Ctx&, const VV&){ return B(Cu::isPointerOverUI()); });

            // Dialog: the blocking, OS-drawn kind. What the pickers return is
            // GRANTED to the file rows for the rest of the session.
            namespace Dg = ::Engine::UI::Dialog;
            row("UI.Dialog.showMessage", "Dialog", true,
                { {"title", P::String}, {"text", P::String}, engineEnumP<U::MessageKind>("kind") }, {},
                [en](Ctx&, const VV& a){
                    Dg::showMessage(aS(a, 0), aS(a, 1), static_cast<U::MessageKind>(a.size() > 2 ? en(a, 2) : 0));
                    return VV{}; });
            row("UI.Dialog.confirm", "Dialog", true,
                { {"title", P::String}, {"text", P::String}, {"affirmative", P::String}, {"negative", P::String} },
                {{"confirmed", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Dg::confirm(aS(a, 0), aS(a, 1), aS(a, 2), aS(a, 3))); });
            row("UI.Dialog.openFile", "Dialog", true, { {"filter", P::String} }, {{"path", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Dg::openFile(aS(a, 0))) }; });
            row("UI.Dialog.saveFile", "Dialog", true, { {"filter", P::String} }, {{"path", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Dg::saveFile(aS(a, 0))) }; });
            row("UI.Dialog.pickFolder", "Dialog", true, {}, {{"path", P::String}},
                [](Ctx&, const VV&){ return VV{ Value::ofString(Dg::pickFolder()) }; });
        }

        // Engine::Net: sessions, replicated variables, remote calls and HTTP
        // (Net.md). A player is the Gameplay handle (a Ref pin, like the Player
        // rows); an HttpRequest and a LanSession are Ints.
        {
            namespace Se = ::Engine::Net::Session;
            namespace Re = ::Engine::Net::Replication;
            namespace Rp = ::Engine::Net::Rpc;
            namespace Ht = ::Engine::Net::Http;
            namespace Hr = ::Engine::Net::Http::HttpRequest;
            namespace Ls = ::Engine::Net::Session::LanSession;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto handleP = [](const char* name, const char* handle, P type)
            {
                ApiParam p{ name, type };
                p.handle = handle;
                return p;
            };
            const ApiParam playerIn = handleP("player", "Player", P::Ref);
            const ApiParam entityIn = handleP("entity", "Entity", P::Int);
            const ApiParam requestIn = handleP("request", "HttpRequest", P::Int);
            const ApiParam lanIn = handleP("session", "LanSession", P::Int);
            auto pl = [](const VV& a, size_t k) { return ::Engine::Player(aR(a, k)); };
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };
            auto req = [](const VV& a) { return ::Engine::HttpRequest(static_cast<uint32_t>(aI(a, 0))); };
            auto pOut = [](::Engine::Player p) { return VV{ Value::ofRef(p.id()) }; };
            auto B = [](bool v) { return VV{ Value::ofBool(v) }; };
            auto I = [](int v) { return VV{ Value::ofInt(v) }; };
            auto S = [](std::string v) { return VV{ Value::ofString(std::move(v)) }; };
            // OnDisconnected carries this enum; no row does, so register it here.
            (void)engineEnumKey<Se::DisconnectReason>();

            // Session: opening, joining, the LAN list and the roster.
            // joinCode came later: a saved Host Session node still sends two arguments.
            row("Net.Session.host", "Session", true,
                { {"port", P::Int}, {"displayName", P::String}, {"joinCode", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Se::host(aI(a, 0), aS(a, 1), aS(a, 2))); });
            row("Net.Session.setUseRelay", "Session", true, { {"use", P::Bool} }, {},
                [](Ctx&, const VV& a){ Se::setUseRelay(aB(a, 0)); return VV{}; });
            row("Net.Session.joinDirect", "Session", true,
                { {"address", P::String}, {"port", P::Int}, {"code", P::String}, {"displayName", P::String} },
                {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Se::joinDirect(aS(a, 0), aI(a, 1), aS(a, 2), aS(a, 3))); });
            row("Net.Session.joinLan", "Session", true,
                { {"index", P::Int}, {"code", P::String}, {"displayName", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Se::joinLan(aI(a, 0), aS(a, 1), aS(a, 2))); });
            row("Net.Session.leave", "Session", true, {}, {}, [](Ctx&, const VV&){ Se::leave(); return VV{}; });
            row("Net.Session.status", "Session", false, {}, { engineEnumP<Se::SessionStatus>("status") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Se::status()) }; });
            row("Net.Session.lastError", "Session", false, {}, {{"error", P::String}},
                [S](Ctx&, const VV&){ return S(Se::lastError()); });
            row("Net.Session.sessionId", "Session", false, {}, {{"sessionId", P::String}},
                [S](Ctx&, const VV&){ return S(Se::sessionId()); });
            row("Net.Session.joinCode", "Session", false, {}, {{"code", P::String}},
                [S](Ctx&, const VV&){ return S(Se::joinCode()); });
            row("Net.Session.refreshLan", "Session", true, {}, {}, [](Ctx&, const VV&){ Se::refreshLan(); return VV{}; });
            ApiParam lanList = handleP("sessions", "LanSession", P::Int);
            lanList.isArray = true;
            row("Net.Session.lanSessions", "Session", false, {}, { lanList },
                [](Ctx&, const VV&){
                    Value list = Value::ofArray(P::Int);
                    for (const ::Engine::LanSession& s : Se::lanSessions())
                        list.items.push_back(Value::ofInt(static_cast<int>(s.id())));
                    return VV{ list }; });
            row("Net.Session.lanSessionCount", "Session", false, {}, {{"count", P::Int}},
                [I](Ctx&, const VV&){ return I(Se::lanSessionCount()); });
            row("Net.Session.lanSessionName", "Session", false, { {"index", P::Int} }, {{"name", P::String}},
                [S](Ctx&, const VV& a){ return S(Se::lanSessionName(aI(a, 0))); });
            row("Net.Session.lanSessionPlayers", "Session", false, { {"index", P::Int} }, {{"players", P::Int}},
                [I](Ctx&, const VV& a){ return I(Se::lanSessionPlayers(aI(a, 0))); });
            row("Net.Session.LanSession.name", "LanSession", false, { lanIn }, {{"name", P::String}},
                [S](Ctx&, const VV& a){ return S(Ls::name(static_cast<uint32_t>(aI(a, 0)))); });
            row("Net.Session.LanSession.players", "LanSession", false, { lanIn }, {{"players", P::Int}},
                [I](Ctx&, const VV& a){ return I(Ls::players(static_cast<uint32_t>(aI(a, 0)))); });
            // TRUE offline: a single-player game is its own authority (EngineApi.h).
            row("Net.Session.isAuthority", "Session", false, {}, {{"isAuthority", P::Bool}},
                [B](Ctx&, const VV&){ return B(Se::isAuthority()); });
            row("Net.Session.isClient", "Session", false, {}, {{"isClient", P::Bool}},
                [B](Ctx&, const VV&){ return B(Se::isClient()); });
            row("Net.Session.localPlayer", "Session", false, {}, { playerIn },
                [pOut](Ctx&, const VV&){ return pOut(Se::localPlayer()); });
            row("Net.Session.playerCount", "Session", false, {}, {{"count", P::Int}},
                [I](Ctx&, const VV&){ return I(Se::playerCount()); });
            row("Net.Session.playerAt", "Session", false, { {"index", P::Int} }, { playerIn },
                [pOut](Ctx&, const VV& a){ return pOut(Se::playerAt(aI(a, 0))); });
            row("Net.Session.playerName", "Session", false, { playerIn }, {{"name", P::String}},
                [S, pl](Ctx&, const VV& a){ return S(Se::playerName(pl(a, 0))); });
            row("Net.Session.ping", "Session", false, { playerIn }, {{"ms", P::Float}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofFloat(Se::ping(pl(a, 0))) }; });
            // One kick (answer 62); an omitted reason is 0.
            row("Net.Session.kick", "Session", true, { playerIn, {"reasonCode", P::Int} }, {},
                [pl](Ctx&, const VV& a){ Se::kick(pl(a, 0), a.size() > 1 ? aI(a, 1) : 0); return VV{}; });

            // Replication: ownership and the replicated variables of Lua, Python and
            // C++ classes (a HorizonCode class ticks Replicated instead). One typed
            // row per type: a typed-pin graph has no "any" pin. C++ has the
            // overloads besides; Lua and Python have one dynamic declareVariable,
            // setVariable and variable besides (ScriptContext, PyScriptBackend).
            row("Net.Replication.owner", "Replication", false, { entityIn }, { playerIn },
                [ent, pOut](Ctx&, const VV& a){ return pOut(Re::owner(ent(a, 0))); });
            row("Net.Replication.isLocallyControlled", "Replication", false, { entityIn }, {{"local", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Re::isLocallyControlled(ent(a, 0))); });
            const ApiParam nameIn{ "name", P::String };
            row("Net.Replication.declareVariableBool", "Replication", true,
                  { entityIn, nameIn, {"initial", P::Bool}, {"notify", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::declareVariable(ent(a, 0), aS(a, 1), aB(a, 2), aB(a, 3))); });
            row("Net.Replication.declareVariableInt", "Replication", true,
                  { entityIn, nameIn, {"initial", P::Int}, {"notify", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::declareVariable(ent(a, 0), aS(a, 1), aI(a, 2), aB(a, 3))); });
            row("Net.Replication.declareVariableFloat", "Replication", true,
                  { entityIn, nameIn, {"initial", P::Float}, {"notify", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::declareVariable(ent(a, 0), aS(a, 1), aF(a, 2), aB(a, 3))); });
            row("Net.Replication.declareVariableString", "Replication", true,
                  { entityIn, nameIn, {"initial", P::String}, {"notify", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::declareVariable(ent(a, 0), aS(a, 1), aS(a, 2), aB(a, 3))); });
            row("Net.Replication.declareVariableVec3", "Replication", true,
                  { entityIn, nameIn, {"initial", P::Vec3}, {"notify", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::declareVariable(ent(a, 0), aS(a, 1), aV3(a, 2), aB(a, 3))); });
            row("Net.Replication.setVariableBool", "Replication", true,
                  { entityIn, nameIn, {"value", P::Bool} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::setVariable(ent(a, 0), aS(a, 1), aB(a, 2))); });
            row("Net.Replication.setVariableInt", "Replication", true,
                  { entityIn, nameIn, {"value", P::Int} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::setVariable(ent(a, 0), aS(a, 1), aI(a, 2))); });
            row("Net.Replication.setVariableFloat", "Replication", true,
                  { entityIn, nameIn, {"value", P::Float} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::setVariable(ent(a, 0), aS(a, 1), aF(a, 2))); });
            row("Net.Replication.setVariableString", "Replication", true,
                  { entityIn, nameIn, {"value", P::String} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::setVariable(ent(a, 0), aS(a, 1), aS(a, 2))); });
            row("Net.Replication.setVariableVec3", "Replication", true,
                  { entityIn, nameIn, {"value", P::Vec3} }, {{"ok", P::Bool}},
                  [ent, B](Ctx&, const VV& a){ return B(Re::setVariable(ent(a, 0), aS(a, 1), aV3(a, 2))); });
            row("Net.Replication.variableBool", "Replication", false, { entityIn, nameIn }, {{"value", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Re::variableBool(ent(a, 0), aS(a, 1))); });
            row("Net.Replication.variableInt", "Replication", false, { entityIn, nameIn }, {{"value", P::Int}},
                [ent, I](Ctx&, const VV& a){ return I(Re::variableInt(ent(a, 0), aS(a, 1))); });
            row("Net.Replication.variableFloat", "Replication", false, { entityIn, nameIn }, {{"value", P::Float}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofFloat(Re::variableFloat(ent(a, 0), aS(a, 1))) }; });
            row("Net.Replication.variableString", "Replication", false, { entityIn, nameIn }, {{"value", P::String}},
                [ent, S](Ctx&, const VV& a){ return S(Re::variableString(ent(a, 0), aS(a, 1))); });
            row("Net.Replication.variableVec3", "Replication", false, { entityIn, nameIn }, {{"value", P::Vec3}},
                [ent](Ctx&, const VV& a){ return VV{ Value::ofVec3(Re::variableVec3(ent(a, 0), aS(a, 1))) }; });
            row("Net.Replication.hasVariable", "Replication", false, { entityIn, nameIn }, {{"declared", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Re::hasVariable(ent(a, 0), aS(a, 1))); });

            // Rpc: the explicit form of a function header's Run On mode. The rows
            // carry no arguments (a pin has a type, an argument list has no one
            // shape); C++, Lua and Python pass the call's arguments after
            // `function` (Thunk rows, hand-bound in ScriptContext/PyScriptBackend).
            const ApiParam fnIn{ "function", P::String };
            row("Net.Rpc.callServer", "Rpc", true, { entityIn, fnIn }, {{"ok", P::Bool}},
                [](Ctx& c, const VV& a){ return VV{ Value::ofBool(net::callServer(c, aI(a, 0), aS(a, 1), VV(a.begin() + std::min<size_t>(a.size(), 2), a.end()))) }; });
            row("Net.Rpc.callClient", "Rpc", true, { playerIn, entityIn, fnIn }, {{"ok", P::Bool}},
                [](Ctx& c, const VV& a){
                    return VV{ Value::ofBool(net::callClient(c, net::rosterOf(c, aR(a, 0)), aI(a, 1), aS(a, 2),
                                                             VV(a.begin() + std::min<size_t>(a.size(), 3), a.end()))) }; });
            row("Net.Rpc.callAllClients", "Rpc", true, { entityIn, fnIn }, {{"ok", P::Bool}},
                [](Ctx& c, const VV& a){ return VV{ Value::ofBool(net::callAllClients(c, aI(a, 0), aS(a, 1), VV(a.begin() + std::min<size_t>(a.size(), 2), a.end()))) }; });
            row("Net.Rpc.setAllowAnyClient", "Rpc", true, { entityIn, fnIn }, {{"ok", P::Bool}},
                [ent, B](Ctx&, const VV& a){ return B(Rp::setAllowAnyClient(ent(a, 0), aS(a, 1))); });
            row("Net.Rpc.sender", "Rpc", false, {}, { playerIn },
                [pOut](Ctx&, const VV&){ return pOut(Rp::sender()); });

            // Http: the two that START something are exec rows, the readers are
            // pure. A request answers later, as onHttpResponse.
            row("Net.Http.get", "Http", true, { {"url", P::String} }, { requestIn },
                [I](Ctx&, const VV& a){ return I(static_cast<int>(Ht::get(aS(a, 0)).id())); });
            row("Net.Http.post", "Http", true, { {"url", P::String}, {"contentType", P::String}, {"body", P::String} },
                { requestIn },
                [I](Ctx&, const VV& a){ return I(static_cast<int>(Ht::post(aS(a, 0), aS(a, 1), aS(a, 2)).id())); });
            row("Net.Http.isAvailable", "Http", false, {}, {{"available", P::Bool}},
                [B](Ctx&, const VV&){ return B(Ht::isAvailable()); });
            row("Net.Http.HttpRequest.isValid", "HttpRequest", false, { requestIn }, {{"valid", P::Bool}},
                [B, req](Ctx&, const VV& a){ return B(Hr::isValid(req(a))); });
            row("Net.Http.HttpRequest.isDone", "HttpRequest", false, { requestIn }, {{"done", P::Bool}},
                [B, req](Ctx&, const VV& a){ return B(Hr::isDone(req(a))); });
            row("Net.Http.HttpRequest.isOk", "HttpRequest", false, { requestIn }, {{"ok", P::Bool}},
                [B, req](Ctx&, const VV& a){ return B(Hr::isOk(req(a))); });
            row("Net.Http.HttpRequest.status", "HttpRequest", false, { requestIn }, {{"status", P::Int}},
                [I, req](Ctx&, const VV& a){ return I(Hr::status(req(a))); });
            row("Net.Http.HttpRequest.body", "HttpRequest", false, { requestIn }, {{"body", P::String}},
                [S, req](Ctx&, const VV& a){ return S(Hr::body(req(a))); });
            row("Net.Http.HttpRequest.error", "HttpRequest", false, { requestIn }, {{"error", P::String}},
                [S, req](Ctx&, const VV& a){ return S(Hr::error(req(a))); });
            row("Net.Http.HttpRequest.forget", "HttpRequest", true, { requestIn }, {},
                [req](Ctx&, const VV& a){ Hr::forget(req(a)); return VV{}; });

            // AntiCheat (docs/anti-cheat-plan.md §4.3): what a game DECLARES or
            // DECIDES, and the report onCheatDetected hands over (an Int handle).
            namespace Ac = ::Engine::Net::AntiCheat;
            namespace Ar = ::Engine::Net::AntiCheat::AntiCheatReport;
            const ApiParam reportIn = handleP("report", "AntiCheatReport", P::Int);
            auto rep = [](const VV& a) { return ::Engine::AntiCheatReport(static_cast<uint32_t>(aI(a, 0))); };
            row("Net.AntiCheat.expectDisplacement", "AntiCheat", true, { entityIn, {"maxDistance", P::Float} }, {},
                [ent](Ctx&, const VV& a){ Ac::expectDisplacement(ent(a, 0), aF(a, 1)); return VV{}; });
            row("Net.AntiCheat.report", "AntiCheat", true,
                { playerIn, {"rule", P::String}, {"weight", P::Float}, {"detail", P::String} }, {},
                [pl](Ctx&, const VV& a){ Ac::report(pl(a, 0), aS(a, 1), aF(a, 2), aS(a, 3)); return VV{}; });
            row("Net.AntiCheat.setPlayerLabel", "AntiCheat", true, { playerIn, {"label", P::String} }, {},
                [pl](Ctx&, const VV& a){ Ac::setPlayerLabel(pl(a, 0), aS(a, 1)); return VV{}; });
            row("Net.AntiCheat.playerScore", "AntiCheat", false, { playerIn }, {{"score", P::Float}},
                [pl](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ac::playerScore(pl(a, 0))) }; });
            row("Net.AntiCheat.isEnabled", "AntiCheat", false, {}, {{"enabled", P::Bool}},
                [B](Ctx&, const VV&){ return B(Ac::isEnabled()); });
            row("Net.AntiCheat.AntiCheatReport.level", "AntiCheatReport", false, { reportIn },
                { engineEnumP<Ac::AntiCheatLevel>("level") },
                [rep](Ctx&, const VV& a){ return VV{ ofEngineEnum(Ar::level(rep(a))) }; });
            row("Net.AntiCheat.AntiCheatReport.rule", "AntiCheatReport", false, { reportIn }, {{"rule", P::String}},
                [S, rep](Ctx&, const VV& a){ return S(Ar::rule(rep(a))); });
            row("Net.AntiCheat.AntiCheatReport.player", "AntiCheatReport", false, { reportIn }, { playerIn },
                [pOut, rep](Ctx&, const VV& a){ return pOut(Ar::player(rep(a))); });
            row("Net.AntiCheat.AntiCheatReport.entity", "AntiCheatReport", false, { reportIn }, { entityIn },
                [I, rep](Ctx&, const VV& a){ return I(static_cast<int>(Ar::entity(rep(a)).id())); });
            row("Net.AntiCheat.AntiCheatReport.score", "AntiCheatReport", false, { reportIn }, {{"score", P::Float}},
                [rep](Ctx&, const VV& a){ return VV{ Value::ofFloat(Ar::score(rep(a))) }; });
            row("Net.AntiCheat.AntiCheatReport.detail", "AntiCheatReport", false, { reportIn }, {{"detail", P::String}},
                [S, rep](Ctx&, const VV& a){ return S(Ar::detail(rep(a))); });
            row("Net.AntiCheat.AntiCheatReport.reason", "AntiCheatReport", false, { reportIn }, {{"reasonCode", P::Int}},
                [I, rep](Ctx&, const VV& a){ return I(Ar::reason(rep(a))); });
            // An enum pin holding a SUM of the bits: the dropdown picks one, an Int
            // wire (Flag + Kick = 24, or 0 for log only) carries a set.
            row("Net.AntiCheat.AntiCheatReport.respond", "AntiCheatReport", true,
                { reportIn, engineEnumP<Ac::AntiCheatResponse>("responses") }, {},
                [rep](Ctx&, const VV& a){
                    Ar::respond(rep(a), aE<Ac::AntiCheatResponse>(a, 1)); return VV{}; });
        }

        // Engine::Storage: preferences, sandboxed files, SQLite and the savegame
        // (Storage.md). FileWatch, Connection and Save are Int handles; the save's
        // fields keep the template's dropdowns (HcEditorUtil, "Storage.SaveGame.").
        {
            namespace Pr = ::Engine::Storage::Prefs;
            namespace Fs = ::Engine::Storage::FileSystem;
            namespace Fw = ::Engine::Storage::FileSystem::FileWatch;
            namespace Db = ::Engine::Storage::Database;
            namespace Dc = ::Engine::Storage::Database::Connection;
            namespace Sg = ::Engine::Storage::SaveGame;
            namespace Sh = ::Engine::Storage::SaveGame::Save;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto handleP = [](const char* name, const char* handle, P type)
            {
                ApiParam p{ name, type };
                p.handle = handle;
                return p;
            };
            const ApiParam entityIn = handleP("entity", "Entity", P::Int);
            const ApiParam watchIn  = handleP("watch", "FileWatch", P::Int);
            const ApiParam dbIn     = handleP("database", "Connection", P::Int);
            const ApiParam saveIn   = handleP("save", "Save", P::Int);
            const ApiParam pathIn{ "path", P::String }, keyIn{ "key", P::String }, fieldIn{ "field", P::String };
            ApiParam names{ "names", P::String };
            names.isArray = true;
            auto ent = [](const VV& a, size_t k) { return ::Engine::Entity(static_cast<uint32_t>(aI(a, k))); };
            auto B = [](bool v) { return VV{ Value::ofBool(v) }; };
            auto F = [](float v) { return VV{ Value::ofFloat(v) }; };
            auto I = [](int v) { return VV{ Value::ofInt(v) }; };
            auto D = [](double v) { return VV{ Value::ofDouble(v) }; };
            auto S = [](std::string v) { return VV{ Value::ofString(std::move(v)) }; };
            auto L = [](const std::vector<std::string>& v) {
                Value arr = Value::ofArray(P::String);
                for (const std::string& s : v) arr.items.push_back(Value::ofString(s));
                return VV{ std::move(arr) }; };
            auto H = [](uint32_t id) { return VV{ Value::ofInt(static_cast<int>(id)) }; };
            auto handleOf = [](const VV& a, size_t k) { return static_cast<uint32_t>(aI(a, k)); };
            // Generic Enum pins: any template's enum wires in (an empty typeName
            // accepts every definition, as the save's Struct pins do); the save
            // checks the field.
            const ApiParam enumIn{ "fallback", P::Enum }, enumValueIn{ "value", P::Enum };
            auto E = [](int v) { Value e = Value::ofInt(v); e.type = P::Enum; return VV{ e }; };

            // Prefs: memory, written every 2 s while changed, on quit and on save().
            row("Storage.Prefs.string", "Prefs", false, { keyIn, {"fallback", P::String} }, {{"value", P::String}},
                [S](Ctx&, const VV& a){ return S(Pr::string(aS(a, 0), aS(a, 1))); });
            row("Storage.Prefs.number", "Prefs", false, { keyIn, {"fallback", P::Float} }, {{"value", P::Float}},
                [F](Ctx&, const VV& a){ return F(Pr::number(aS(a, 0), aF(a, 1))); });
            row("Storage.Prefs.boolean", "Prefs", false, { keyIn, {"fallback", P::Bool} }, {{"value", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pr::boolean(aS(a, 0), aB(a, 1))); });
            row("Storage.Prefs.setString", "Prefs", true, { keyIn, {"value", P::String} }, {},
                [](Ctx&, const VV& a){ Pr::setString(aS(a, 0), aS(a, 1)); return VV{}; });
            row("Storage.Prefs.setNumber", "Prefs", true, { keyIn, {"value", P::Float} }, {},
                [](Ctx&, const VV& a){ Pr::setNumber(aS(a, 0), aF(a, 1)); return VV{}; });
            row("Storage.Prefs.setBool", "Prefs", true, { keyIn, {"value", P::Bool} }, {},
                [](Ctx&, const VV& a){ Pr::setBool(aS(a, 0), aB(a, 1)); return VV{}; });
            row("Storage.Prefs.has", "Prefs", false, { keyIn }, {{"present", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pr::has(aS(a, 0))); });
            row("Storage.Prefs.remove", "Prefs", true, { keyIn }, {{"removed", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pr::remove(aS(a, 0))); });
            row("Storage.Prefs.clear", "Prefs", true, {}, {}, [](Ctx&, const VV&){ Pr::clear(); return VV{}; });
            row("Storage.Prefs.save", "Prefs", true, {}, {{"ok", P::Bool}},
                [B](Ctx&, const VV&){ return B(Pr::save()); });

            // FileSystem: the sandbox; a watch answers with onFileChanged.
            row("Storage.FileSystem.writeText", "FileSystem", true, { pathIn, {"text", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::writeText(aS(a, 0), aS(a, 1))); });
            row("Storage.FileSystem.readText", "FileSystem", true, { pathIn }, {{"text", P::String}},
                [S](Ctx&, const VV& a){ return S(Fs::readText(aS(a, 0))); });
            row("Storage.FileSystem.exists", "FileSystem", false, { pathIn }, {{"exists", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::exists(aS(a, 0))); });
            row("Storage.FileSystem.remove", "FileSystem", true, { pathIn }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::remove(aS(a, 0))); });
            row("Storage.FileSystem.makeDirectory", "FileSystem", true, { pathIn }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::makeDirectory(aS(a, 0))); });
            row("Storage.FileSystem.isDirectory", "FileSystem", false, { pathIn }, {{"isDirectory", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::isDirectory(aS(a, 0))); });
            // Doubles: `modifiedTime` is Core.DateTime's clock (a file's age is
            // now - modifiedTime), and a float counts bytes exactly only to 16 MiB.
            row("Storage.FileSystem.size", "FileSystem", false, { pathIn }, {{"bytes", P::Double}},
                [D](Ctx&, const VV& a){ return D(Fs::size(aS(a, 0))); });
            row("Storage.FileSystem.modifiedTime", "FileSystem", false, { pathIn }, {{"time", P::Double}},
                [D](Ctx&, const VV& a){ return D(Fs::modifiedTime(aS(a, 0))); });
            row("Storage.FileSystem.list", "FileSystem", false, { {"directory", P::String} }, { names },
                [L](Ctx&, const VV& a){ return L(Fs::list(aS(a, 0))); });
            row("Storage.FileSystem.rename", "FileSystem", true, { {"from", P::String}, {"to", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::rename(aS(a, 0), aS(a, 1))); });
            row("Storage.FileSystem.copy", "FileSystem", true, { {"from", P::String}, {"to", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Fs::copy(aS(a, 0), aS(a, 1))); });
            row("Storage.FileSystem.watch", "FileSystem", true, { pathIn }, { watchIn },
                [H](Ctx&, const VV& a){ return H(Fs::watch(aS(a, 0)).id()); });
            row("Storage.FileSystem.FileWatch.isValid", "FileWatch", false, { watchIn }, {{"valid", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Fw::isValid(handleOf(a, 0))); });
            row("Storage.FileSystem.FileWatch.stop", "FileWatch", true, { watchIn }, {},
                [handleOf](Ctx&, const VV& a){ Fw::stop(handleOf(a, 0)); return VV{}; });

            // Database: `open` is behind the Files permission; the readers answer
            // about a connection this game already opened. `params` is a JSON array
            // bound to the `?`s, the reason a graph never pastes a value into SQL.
            row("Storage.Database.open", "Database", true, { pathIn }, { dbIn },
                [H](Ctx&, const VV& a){ return H(Db::open(aS(a, 0)).id()); });
            row("Storage.Database.Connection.isValid", "Connection", false, { dbIn }, {{"valid", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Dc::isValid(handleOf(a, 0))); });
            row("Storage.Database.Connection.close", "Connection", true, { dbIn }, {},
                [handleOf](Ctx&, const VV& a){ Dc::close(handleOf(a, 0)); return VV{}; });
            row("Storage.Database.Connection.execute", "Connection", true,
                { dbIn, {"sql", P::String}, {"params", P::String} }, {{"ok", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Dc::execute(handleOf(a, 0), aS(a, 1), aS(a, 2))); });
            row("Storage.Database.Connection.query", "Connection", true,
                { dbIn, {"sql", P::String}, {"params", P::String} }, {{"rows", P::String}},
                [S, handleOf](Ctx&, const VV& a){ return S(Dc::query(handleOf(a, 0), aS(a, 1), aS(a, 2))); });
            row("Storage.Database.Connection.changes", "Connection", false, { dbIn }, {{"rows", P::Int}},
                [I, handleOf](Ctx&, const VV& a){ return I(Dc::changes(handleOf(a, 0))); });
            // A Double, not an Int: a row id past 2^31 must not wrap (HC converts on the wire).
            row("Storage.Database.Connection.lastInsertId", "Connection", false, { dbIn }, {{"id", P::Double}},
                [D, handleOf](Ctx&, const VV& a){ return D(Dc::lastInsertId(handleOf(a, 0))); });
            row("Storage.Database.Connection.lastError", "Connection", false, { dbIn }, {{"error", P::String}},
                [S, handleOf](Ctx&, const VV& a){ return S(Dc::lastError(handleOf(a, 0))); });

            // SaveGame: ONE active template-shaped document (EngineApi.h). Field
            // access validates against the template and fails LOUD.
            row("Storage.SaveGame.create", "SaveGame", true, {{"id", P::String}}, { saveIn },
                [H](Ctx&, const VV& a){ return H(Sg::create(aS(a, 0)).id()); });
            row("Storage.SaveGame.load", "SaveGame", true, {{"id", P::String}}, { saveIn },
                [H](Ctx&, const VV& a){ return H(Sg::load(aS(a, 0)).id()); });
            row("Storage.SaveGame.write", "SaveGame", true, {}, {{"ok", P::Bool}}, [B](Ctx&, const VV&){ return B(Sg::write()); });
            row("Storage.SaveGame.close", "SaveGame", true, {}, {}, [](Ctx&, const VV&){ Sg::close(); return VV{}; });
            row("Storage.SaveGame.activeId", "SaveGame", false, {}, {{"id", P::String}},
                [S](Ctx&, const VV&){ return S(Sg::activeId()); });
            ApiParam ids{ "ids", P::String };
            ids.isArray = true;
            row("Storage.SaveGame.list", "SaveGame", false, {}, { ids }, [L](Ctx&, const VV&){ return L(Sg::list()); });
            row("Storage.SaveGame.exists", "SaveGame", false, {{"id", P::String}}, {{"exists", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::exists(aS(a, 0))); });
            row("Storage.SaveGame.remove", "SaveGame", true, {{"id", P::String}}, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::remove(aS(a, 0))); });
            row("Storage.SaveGame.fields", "SaveGame", false, {}, { names }, [L](Ctx&, const VV&){ return L(Sg::fields()); });
            row("Storage.SaveGame.setNumber", "SaveGame", true, { fieldIn, {"value", P::Float} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::setNumber(aS(a, 0), aF(a, 1))); });
            row("Storage.SaveGame.number", "SaveGame", false, { fieldIn, {"fallback", P::Float} }, {{"value", P::Float}},
                [F](Ctx&, const VV& a){ return F(Sg::number(aS(a, 0), aF(a, 1))); });
            row("Storage.SaveGame.setString", "SaveGame", true, { fieldIn, {"value", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::setString(aS(a, 0), aS(a, 1))); });
            row("Storage.SaveGame.string", "SaveGame", false, { fieldIn, {"fallback", P::String} }, {{"value", P::String}},
                [S](Ctx&, const VV& a){ return S(Sg::string(aS(a, 0), aS(a, 1))); });
            row("Storage.SaveGame.setBool", "SaveGame", true, { fieldIn, {"value", P::Bool} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::setBool(aS(a, 0), aB(a, 1))); });
            row("Storage.SaveGame.boolean", "SaveGame", false, { fieldIn, {"fallback", P::Bool} }, {{"value", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::boolean(aS(a, 0), aB(a, 1))); });
            row("Storage.SaveGame.setVec3", "SaveGame", true, { fieldIn, {"value", P::Vec3} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::setVec3(aS(a, 0), aV3(a, 1))); });
            row("Storage.SaveGame.vec3", "SaveGame", false, { fieldIn, {"fallback", P::Vec3} }, {{"value", P::Vec3}},
                [](Ctx&, const VV& a){ return VV{ Value::ofVec3(Sg::vec3(aS(a, 0), aV3(a, 1))) }; });
            row("Storage.SaveGame.setEnum", "SaveGame", true, { fieldIn, enumValueIn }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Sg::setEnum(aS(a, 0), aI(a, 1))); });
            row("Storage.SaveGame.enumValue", "SaveGame", false, { fieldIn, enumIn }, {{"value", P::Enum}},
                [E](Ctx&, const VV& a){ return E(Sg::enumValue(aS(a, 0), aI(a, 1))); });
            // Thunk rows: the pin is a typed Struct Value, C++ speaks the save's JSON.
            row("Storage.SaveGame.setStruct", "SaveGame", true, { fieldIn, {"value", P::Struct} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(save::setStructV(aS(a, 0), a.size() > 1 ? a[1] : Value{})); });
            row("Storage.SaveGame.structValue", "SaveGame", false, { fieldIn }, {{"value", P::Struct}},
                [](Ctx&, const VV& a){ return VV{ save::getStructV(aS(a, 0)) }; });
            row("Storage.SaveGame.saveEntityState", "SaveGame", true, { entityIn }, {{"ok", P::Bool}},
                [B, ent](Ctx&, const VV& a){ return B(Sg::saveEntityState(ent(a, 0))); });
            row("Storage.SaveGame.applyEntityState", "SaveGame", true, { entityIn }, {{"ok", P::Bool}},
                [B, ent](Ctx&, const VV& a){ return B(Sg::applyEntityState(ent(a, 0))); });
            row("Storage.SaveGame.hasEntityState", "SaveGame", false, { entityIn }, {{"has", P::Bool}},
                [B, ent](Ctx&, const VV& a){ return B(Sg::hasEntityState(ent(a, 0))); });
            // The Save handle: the same calls on a document that must still be the active one.
            row("Storage.SaveGame.Save.isValid", "Save", false, { saveIn }, {{"valid", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Sh::isValid(handleOf(a, 0))); });
            row("Storage.SaveGame.Save.number", "Save", false, { saveIn, fieldIn, {"fallback", P::Float} }, {{"value", P::Float}},
                [F, handleOf](Ctx&, const VV& a){ return F(Sh::number(handleOf(a, 0), aS(a, 1), aF(a, 2))); });
            row("Storage.SaveGame.Save.setNumber", "Save", true, { saveIn, fieldIn, {"value", P::Float} }, {{"ok", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Sh::setNumber(handleOf(a, 0), aS(a, 1), aF(a, 2))); });
            row("Storage.SaveGame.Save.string", "Save", false, { saveIn, fieldIn, {"fallback", P::String} }, {{"value", P::String}},
                [S, handleOf](Ctx&, const VV& a){ return S(Sh::string(handleOf(a, 0), aS(a, 1), aS(a, 2))); });
            row("Storage.SaveGame.Save.setString", "Save", true, { saveIn, fieldIn, {"value", P::String} }, {{"ok", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Sh::setString(handleOf(a, 0), aS(a, 1), aS(a, 2))); });
            row("Storage.SaveGame.Save.write", "Save", true, { saveIn }, {{"ok", P::Bool}},
                [B, handleOf](Ctx&, const VV& a){ return B(Sh::write(handleOf(a, 0))); });
            row("Storage.SaveGame.Save.close", "Save", true, { saveIn }, {},
                [handleOf](Ctx&, const VV& a){ Sh::close(handleOf(a, 0)); return VV{}; });
        }

        // Engine::Platform: the application, its windows, tray, menu bar and
        // notifications, the clipboard, other programs, the project's
        // permissions, printing and the machine (Platform.md). Window is an Int
        // handle (the main window a tag, Window::kMain); the four Process.run
        // results are ProcessResult's members.
        {
            namespace Ap = ::Engine::Platform::App;
            namespace Wn = ::Engine::Platform::Window;
            namespace Ww = ::Engine::Platform::Window::Window;
            namespace Tr = ::Engine::Platform::Tray;
            namespace Mn = ::Engine::Platform::Menu;
            namespace Nt = ::Engine::Platform::Notification;
            namespace Cb = ::Engine::Platform::Clipboard;
            namespace Pr = ::Engine::Platform::Process;
            namespace Pm = ::Engine::Platform::Permissions;
            namespace Pt = ::Engine::Platform::Printing;
            namespace Hw = ::Engine::Platform::Hardware;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn) {
                std::string s = std::string("Engine::") + id;
                for (size_t q; (q = s.find('.')) != std::string::npos;) s.replace(q, 1, "::");
                t.push_back({ id, cat, exec, std::move(in), std::move(out), internStr(s), std::move(fn) });
            };
            auto handleP = [](const char* name, const char* handle, P type)
            {
                ApiParam p{ name, type };
                p.handle = handle;
                return p;
            };
            const ApiParam windowIn = handleP("window", "Window", P::Int);
            const ApiParam idIn{ "id", P::String }, menuIn{ "menu", P::String }, labelIn{ "label", P::String };
            auto win = [](const VV& a, size_t k) { return ::Engine::Window(static_cast<uint32_t>(aI(a, k))); };
            auto W = [](::Engine::Window w) { return VV{ Value::ofInt(static_cast<int>(w.id())) }; };
            auto B = [](bool v) { return VV{ Value::ofBool(v) }; };
            auto I = [](int v) { return VV{ Value::ofInt(v) }; };
            auto F = [](float v) { return VV{ Value::ofFloat(v) }; };
            auto S = [](std::string v) { return VV{ Value::ofString(std::move(v)) }; };
            auto L = [](const std::vector<std::string>& v) {
                Value arr = Value::ofArray(P::String);
                for (const std::string& s : v) arr.items.push_back(Value::ofString(s));
                return VV{ std::move(arr) }; };
            ApiParam namesOut{ "names", P::String }, idsOut{ "ids", P::String };
            namesOut.isArray = idsOut.isArray = true;

            // App: the lifecycle. In the editor quit stops play mode.
            row("Platform.App.quit", "App", true, {}, {}, [](Ctx&, const VV&){ Ap::quit(); return VV{}; });
            row("Platform.App.requestRedraw", "App", true, {}, {},
                [](Ctx&, const VV&){ Ap::requestRedraw(); return VV{}; });
            row("Platform.App.holdLoadingScreen", "App", true, { {"hold", P::Bool} }, {},
                [](Ctx&, const VV& a){ Ap::holdLoadingScreen(aB(a, 0)); return VV{}; });
            row("Platform.App.setLoadingProgress", "App", true, { {"progress", P::Float} }, {},
                [](Ctx&, const VV& a){ Ap::setLoadingProgress(aF(a, 0)); return VV{}; });
            row("Platform.App.setAutostart", "App", true, { {"enabled", P::Bool} }, {},
                [](Ctx&, const VV& a){ Ap::setAutostart(aB(a, 0)); return VV{}; });
            row("Platform.App.isAutostartEnabled", "App", false, {}, {{"enabled", P::Bool}},
                [B](Ctx&, const VV&){ return B(Ap::isAutostartEnabled()); });

            // Window: the main window's three title-bar buttons, then any window.
            row("Platform.Window.open", "Window", true, { {"title", P::String}, {"size", P::Vec2} }, { windowIn },
                [W](Ctx&, const VV& a){ return W(Wn::open(aS(a, 0), aV2(a, 1))); });
            row("Platform.Window.main", "Window", false, {}, { windowIn },
                [W](Ctx&, const VV&){ return W(Wn::main()); });
            row("Platform.Window.minimize", "Window", true, {}, {},
                [](Ctx&, const VV&){ Wn::minimize(); return VV{}; });
            row("Platform.Window.setMaximized", "Window", true, { {"maximized", P::Bool} }, {},
                [](Ctx&, const VV& a){ Wn::setMaximized(aB(a, 0)); return VV{}; });
            row("Platform.Window.isMaximized", "Window", false, {}, {{"maximized", P::Bool}},
                [B](Ctx&, const VV&){ return B(Wn::isMaximized()); });
            row("Platform.Window.Window.isValid", "Window", false, { windowIn }, {{"valid", P::Bool}},
                [B, win](Ctx&, const VV& a){ return B(Ww::isValid(win(a, 0))); });
            row("Platform.Window.Window.close", "Window", true, { windowIn }, {},
                [win](Ctx&, const VV& a){ Ww::close(win(a, 0)); return VV{}; });
            row("Platform.Window.Window.setTitle", "Window", true, { windowIn, {"title", P::String} }, {},
                [win](Ctx&, const VV& a){ Ww::setTitle(win(a, 0), aS(a, 1)); return VV{}; });
            row("Platform.Window.Window.setSize", "Window", true, { windowIn, {"size", P::Vec2} }, {},
                [win](Ctx&, const VV& a){ Ww::setSize(win(a, 0), aV2(a, 1)); return VV{}; });
            row("Platform.Window.Window.size", "Window", false, { windowIn }, {{"size", P::Vec2}},
                [win](Ctx&, const VV& a){ return VV{ Value::ofVec2(Ww::size(win(a, 0))) }; });
            row("Platform.Window.Window.show", "Window", true, { windowIn, handleP("widget", "Widget", P::Ref) }, {},
                [win](Ctx&, const VV& a){ Ww::show(win(a, 0), ::Engine::Widget(aR(a, 1))); return VV{}; });

            // Tray and menu bar: entries by id; choosing one fires onTrayItem / onMenuItem.
            row("Platform.Tray.show", "Tray", true, { {"tooltip", P::String} }, {},
                [](Ctx&, const VV& a){ Tr::show(aS(a, 0)); return VV{}; });
            row("Platform.Tray.hide", "Tray", true, {}, {}, [](Ctx&, const VV&){ Tr::hide(); return VV{}; });
            row("Platform.Tray.addItem", "Tray", true, { idIn, labelIn }, {},
                [](Ctx&, const VV& a){ Tr::addItem(aS(a, 0), aS(a, 1)); return VV{}; });
            row("Platform.Tray.clearMenu", "Tray", true, {}, {}, [](Ctx&, const VV&){ Tr::clearMenu(); return VV{}; });
            row("Platform.Menu.add", "Menu", true, { idIn, labelIn }, {},
                [](Ctx&, const VV& a){ Mn::add(aS(a, 0), aS(a, 1)); return VV{}; });
            // The chord goes last: empty is "no shortcut".
            row("Platform.Menu.addItem", "Menu", true, { menuIn, idIn, labelIn, {"shortcut", P::String} }, {},
                [](Ctx&, const VV& a){ Mn::addItem(aS(a, 0), aS(a, 1), aS(a, 2), aS(a, 3)); return VV{}; });
            row("Platform.Menu.addSeparator", "Menu", true, { menuIn }, {},
                [](Ctx&, const VV& a){ Mn::addSeparator(aS(a, 0)); return VV{}; });
            row("Platform.Menu.clear", "Menu", true, {}, {}, [](Ctx&, const VV&){ Mn::clear(); return VV{}; });
            row("Platform.Menu.setItemEnabled", "Menu", true, { idIn, {"enabled", P::Bool} }, {},
                [](Ctx&, const VV& a){ Mn::setItemEnabled(aS(a, 0), aB(a, 1)); return VV{}; });
            row("Platform.Menu.setItemChecked", "Menu", true, { idIn, {"checked", P::Bool} }, {},
                [](Ctx&, const VV& a){ Mn::setItemChecked(aS(a, 0), aB(a, 1)); return VV{}; });
            row("Platform.Menu.isItemEnabled", "Menu", false, { idIn }, {{"enabled", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Mn::isItemEnabled(aS(a, 0))); });
            row("Platform.Menu.isItemChecked", "Menu", false, { idIn }, {{"checked", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Mn::isItemChecked(aS(a, 0))); });
            row("Platform.Notification.show", "Notification", true, { {"title", P::String}, {"text", P::String} },
                {{"shown", P::Bool}}, [B](Ctx&, const VV& a){ return B(Nt::show(aS(a, 0), aS(a, 1))); });
            row("Platform.Notification.isAvailable", "Notification", false, {}, {{"available", P::Bool}},
                [B](Ctx&, const VV&){ return B(Nt::isAvailable()); });

            row("Platform.Clipboard.text", "Clipboard", false, {}, {{"text", P::String}},
                [S](Ctx&, const VV&){ return S(Cb::text()); });
            row("Platform.Clipboard.setText", "Clipboard", true, { {"text", P::String} }, {},
                [](Ctx&, const VV& a){ Cb::setText(aS(a, 0)); return VV{}; });
            row("Platform.Clipboard.hasText", "Clipboard", false, {}, {{"has", P::Bool}},
                [B](Ctx&, const VV&){ return B(Cb::hasText()); });

            // run answers four pins, ProcessResult's members: a caller that only
            // wants "did it work" reads ok, one that explains a failure needs the rest.
            ApiParam argsIn{ "args", P::String };
            argsIn.isArray = true;
            row("Platform.Process.run", "Process", true, { {"exe", P::String}, argsIn, {"timeoutSeconds", P::Float} },
                { {"ok", P::Bool}, {"exitCode", P::Int}, {"out", P::String}, {"err", P::String} },
                [](Ctx&, const VV& a){
                    std::vector<std::string> args;
                    if (a.size() > 1) for (const Value& v : a[1].items) args.push_back(v.s);
                    const Pr::ProcessResult r = Pr::run(aS(a, 0), args, aF(a, 2));
                    return VV{ Value::ofBool(r.ok), Value::ofInt(r.exitCode),
                               Value::ofString(r.out), Value::ofString(r.err) }; });
            row("Platform.Process.openUrl", "Process", true, { {"url", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pr::openUrl(aS(a, 0))); });
            row("Platform.Process.which", "Process", false, { {"exe", P::String} }, {{"path", P::String}},
                [S](Ctx&, const VV& a){ return S(Pr::which(aS(a, 0))); });

            row("Platform.Permissions.isFilesGranted", "Permissions", false, {}, {{"granted", P::Bool}},
                [B](Ctx&, const VV&){ return B(Pm::isFilesGranted()); });
            row("Platform.Permissions.isProcessesGranted", "Permissions", false, {}, {{"granted", P::Bool}},
                [B](Ctx&, const VV&){ return B(Pm::isProcessesGranted()); });
            row("Platform.Permissions.isNetworkGranted", "Permissions", false, {}, {{"granted", P::Bool}},
                [B](Ctx&, const VV&){ return B(Pm::isNetworkGranted()); });

            // Printing: a PDF is a file ("Files outside the project"), a print job
            // runs another program ("Run other programs"), isAvailable is neither.
            row("Platform.Printing.toPdf", "Printing", true,
                { {"path", P::String}, {"text", P::String}, {"title", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pt::toPdf(aS(a, 0), aS(a, 1), aS(a, 2))); });
            row("Platform.Printing.printFile", "Printing", true, { {"path", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Pt::printFile(aS(a, 0))); });
            row("Platform.Printing.isAvailable", "Printing", false, {}, {{"available", P::Bool}},
                [B](Ctx&, const VV&){ return B(Pt::isAvailable()); });

            // Hardware: read-only, ungated; unknown reads empty, 0 or Unknown.
            auto hs = [&](const char* id, const char* out, std::string (*fn)()) {
                row(id, "Hardware", false, {}, {{out, P::String}}, [S, fn](Ctx&, const VV&){ return S(fn()); }); };
            auto hi = [&](const char* id, const char* out, int (*fn)()) {
                row(id, "Hardware", false, {}, {{out, P::Int}}, [I, fn](Ctx&, const VV&){ return I(fn()); }); };
            hs("Platform.Hardware.cpuName", "name", Hw::cpuName);
            hi("Platform.Hardware.cpuCores", "cores", Hw::cpuCores);
            hi("Platform.Hardware.cpuThreads", "threads", Hw::cpuThreads);
            row("Platform.Hardware.cpuArchitecture", "Hardware", false, {},
                { engineEnumP<Hw::CpuArchitecture>("architecture") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Hw::cpuArchitecture()) }; });
            hi("Platform.Hardware.ramTotalMB", "mb", Hw::ramTotalMB);
            hi("Platform.Hardware.ramFreeMB", "mb", Hw::ramFreeMB);
            hs("Platform.Hardware.gpuName", "name", Hw::gpuName);
            row("Platform.Hardware.gpuVendor", "Hardware", false, {}, { engineEnumP<Hw::GpuVendor>("vendor") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Hw::gpuVendor()) }; });
            hs("Platform.Hardware.gpuDriver", "driver", Hw::gpuDriver);
            hi("Platform.Hardware.gpuVramMB", "mb", Hw::gpuVramMB);
            row("Platform.Hardware.graphicsApi", "Hardware", false, {}, { engineEnumP<Hw::GraphicsApi>("api") },
                [](Ctx&, const VV&){ return VV{ ofEngineEnum(Hw::graphicsApi()) }; });
            hs("Platform.Hardware.osName", "name", Hw::osName);
            hs("Platform.Hardware.osVersion", "version", Hw::osVersion);
            row("Platform.Hardware.displaySize", "Hardware", false, {}, {{"pixels", P::Vec2}},
                [](Ctx&, const VV&){ return VV{ Value::ofVec2(Hw::displaySize()) }; });
            row("Platform.Hardware.displayRefreshRate", "Hardware", false, {}, {{"hz", P::Float}},
                [F](Ctx&, const VV&){ return F(Hw::displayRefreshRate()); });
            row("Platform.Hardware.displayScale", "Hardware", false, {}, {{"scale", P::Float}},
                [F](Ctx&, const VV&){ return F(Hw::displayScale()); });
            hs("Platform.Hardware.displayName", "name", Hw::displayName);
            row("Platform.Hardware.hasBattery", "Hardware", false, {}, {{"yes", P::Bool}},
                [B](Ctx&, const VV&){ return B(Hw::hasBattery()); });
            row("Platform.Hardware.isOnBattery", "Hardware", false, {}, {{"yes", P::Bool}},
                [B](Ctx&, const VV&){ return B(Hw::isOnBattery()); });
            hs("Platform.Hardware.summary", "text", Hw::summary);
            row("Platform.Hardware.info", "Hardware", false, { engineEnumP<Hw::HardwareProperty>("property") },
                {{"text", P::String}},
                [S](Ctx&, const VV& a){ return S(Hw::info(aE<Hw::HardwareProperty>(a, 0))); });
            hi("Platform.Hardware.displayCount", "count", Hw::displayCount);
            row("Platform.Hardware.displayNames", "Hardware", false, {}, { namesOut },
                [L](Ctx&, const VV&){ return L(Hw::displayNames()); });
            row("Platform.Hardware.displayDescription", "Hardware", false, { {"index", P::Int} }, {{"text", P::String}},
                [S](Ctx&, const VV& a){ return S(Hw::displayDescription(aI(a, 0))); });
            hi("Platform.Hardware.currentDisplayIndex", "index", Hw::currentDisplayIndex);
            hi("Platform.Hardware.gpuCount", "count", Hw::gpuCount);
            row("Platform.Hardware.gpuNames", "Hardware", false, {}, { namesOut },
                [L](Ctx&, const VV&){ return L(Hw::gpuNames()); });
            row("Platform.Hardware.gpuIds", "Hardware", false, {}, { idsOut },
                [L](Ctx&, const VV&){ return L(Hw::gpuIds()); });
            row("Platform.Hardware.gpuDescription", "Hardware", false, { {"index", P::Int} }, {{"text", P::String}},
                [S](Ctx&, const VV& a){ return S(Hw::gpuDescription(aI(a, 0))); });
            hs("Platform.Hardware.activeGpuId", "id", Hw::activeGpuId);
            hs("Platform.Hardware.preferredGpu", "id", Hw::preferredGpu);
            row("Platform.Hardware.setPreferredGpu", "Hardware", true, { {"id", P::String} }, {{"ok", P::Bool}},
                [B](Ctx&, const VV& a){ return B(Hw::setPreferredGpu(aS(a, 0))); });
            hs("Platform.Hardware.gpuChoiceNote", "text", Hw::gpuChoiceNote);
        }

        // ── Engine::Scripting (Scripting.md): the Game Instance and HorizonCode
        // variables from outside a graph (plan §4.5). The subscriber is whose
        // script / native class hears onChanged_<Var>; left empty it is the
        // caller (the C++ function's rule, so generated code needs none of its
        // own). `target` is whose variable: gameInstance() for the Game Instance.
        {
            namespace Hc = ::Engine::Scripting::HorizonCode;
            auto row = [&](const char* id, const char* cat, bool exec, std::vector<ApiParam> in,
                           std::vector<ApiParam> out, std::function<VV(Ctx&, const VV&)> fn,
                           const char* cppCall) {
                t.push_back({ id, cat, exec, std::move(in), std::move(out), cppCall, std::move(fn) });
            };
            row("Scripting.gameInstance", "Scripting", false, {}, { objectP("gameInstance") },
                [](Ctx&, const VV&){ return VV{ ofObject(::Engine::Scripting::gameInstance()) }; },
                "Engine::Scripting::gameInstance");
            row("Scripting.Object.as", "Object", false,
                { objectP("object"), assetP("cls", HE::AssetType::HorizonCodeClass) }, { objectP("object") },
                [](Ctx&, const VV& a){ return VV{ ofObject(::Engine::Scripting::Object::as(aObj(a, 0), aS(a, 1))) }; },
                "Engine::Scripting::Object::as");
            row("Scripting.HorizonCode.watchVariable", "HorizonCode", true,
                { objectP("subscriber"), objectP("target"), {"variable", P::String} }, {{"ok", P::Bool}},
                [](Ctx&, const VV& a){ return VV{ Value::ofBool(Hc::watchVariable(aObj(a, 0), aObj(a, 1), aS(a, 2))) }; },
                "Engine::Scripting::HorizonCode::watchVariable");
            row("Scripting.HorizonCode.unwatchVariable", "HorizonCode", true,
                { objectP("subscriber"), objectP("target"), {"variable", P::String} }, {},
                [](Ctx&, const VV& a){ Hc::unwatchVariable(aObj(a, 0), aObj(a, 1), aS(a, 2)); return VV{}; },
                "Engine::Scripting::HorizonCode::unwatchVariable");
            // The pin stays String (the JSON text); C++ answers an Engine::Json.
            row("Scripting.HorizonCode.variable", "HorizonCode", false,
                { objectP("target"), {"name", P::String} }, {{"json", P::String}},
                [](Ctx&, const VV& a){ return VV{ Value::ofString(Hc::variable(aObj(a, 0), aS(a, 1)).text()) }; },
                "Engine::Scripting::HorizonCode::variable");
        }

        // ── Readable editor names (post-pass; id stays the stable identifier) ──
        // What menus and node titles show — "Sine" under Math, not "math.sin".
        static const std::pair<const char*, const char*> kNames[] = {
            { "Rendering.DLSS.Upscaling.isAvailable", "Is DLSS Available" },
            { "Rendering.DLSS.Upscaling.availableModes", "Available DLSS Modes" },
            { "Rendering.DLSS.Upscaling.setMode", "Set DLSS Mode" },
            { "Rendering.DLSS.Upscaling.mode", "Get DLSS Mode" },
            { "Rendering.DLSS.FrameGen.isAvailable", "Is DLSS Frame Gen Available" },
            { "Rendering.DLSS.FrameGen.availableModes", "Available DLSS Frame Gen Modes" },
            { "Rendering.DLSS.FrameGen.setMode", "Set DLSS Frame Gen Mode" },
            { "Rendering.DLSS.FrameGen.mode", "Get DLSS Frame Gen Mode" },
            { "Rendering.DLSS.LowLatency.isAvailable", "Is DLSS Low Latency Available" },
            { "Rendering.DLSS.LowLatency.availableModes", "Available DLSS Low Latency Modes" },
            { "Rendering.DLSS.LowLatency.setMode", "Set DLSS Low Latency Mode" },
            { "Rendering.DLSS.LowLatency.mode", "Get DLSS Low Latency Mode" },
            { "Rendering.FSR.Upscaling.isAvailable", "Is FSR Available" },
            { "Rendering.FSR.Upscaling.availableModes", "Available FSR Modes" },
            { "Rendering.FSR.Upscaling.setMode", "Set FSR Mode" },
            { "Rendering.FSR.Upscaling.mode", "Get FSR Mode" },
            { "Rendering.FSR.FrameGen.isAvailable", "Is FSR Frame Gen Available" },
            { "Rendering.FSR.FrameGen.availableModes", "Available FSR Frame Gen Modes" },
            { "Rendering.FSR.FrameGen.setMode", "Set FSR Frame Gen Mode" },
            { "Rendering.FSR.FrameGen.mode", "Get FSR Frame Gen Mode" },
            { "Rendering.FSR.LowLatency.isAvailable", "Is FSR Low Latency Available" },
            { "Rendering.FSR.LowLatency.availableModes", "Available FSR Low Latency Modes" },
            { "Rendering.FSR.LowLatency.setMode", "Set FSR Low Latency Mode" },
            { "Rendering.FSR.LowLatency.mode", "Get FSR Low Latency Mode" },
            { "Rendering.XeSS.Upscaling.isAvailable", "Is XeSS Available" },
            { "Rendering.XeSS.Upscaling.availableModes", "Available XeSS Modes" },
            { "Rendering.XeSS.Upscaling.setMode", "Set XeSS Mode" },
            { "Rendering.XeSS.Upscaling.mode", "Get XeSS Mode" },
            { "Rendering.XeSS.FrameGen.isAvailable", "Is XeSS Frame Gen Available" },
            { "Rendering.XeSS.FrameGen.availableModes", "Available XeSS Frame Gen Modes" },
            { "Rendering.XeSS.FrameGen.setMode", "Set XeSS Frame Gen Mode" },
            { "Rendering.XeSS.FrameGen.mode", "Get XeSS Frame Gen Mode" },
            { "Rendering.XeSS.LowLatency.isAvailable", "Is XeSS Low Latency Available" },
            { "Rendering.XeSS.LowLatency.availableModes", "Available XeSS Low Latency Modes" },
            { "Rendering.XeSS.LowLatency.setMode", "Set XeSS Low Latency Mode" },
            { "Rendering.XeSS.LowLatency.mode", "Get XeSS Low Latency Mode" },
            { "Rendering.MetalFX.Upscaling.isAvailable", "Is MetalFX Available" },
            { "Rendering.MetalFX.Upscaling.availableModes", "Available MetalFX Modes" },
            { "Rendering.MetalFX.Upscaling.setMode", "Set MetalFX Mode" },
            { "Rendering.MetalFX.Upscaling.mode", "Get MetalFX Mode" },
            { "Rendering.MetalFX.FrameGen.isAvailable", "Is MetalFX Frame Gen Available" },
            { "Rendering.MetalFX.FrameGen.availableModes", "Available MetalFX Frame Gen Modes" },
            { "Rendering.MetalFX.FrameGen.setMode", "Set MetalFX Frame Gen Mode" },
            { "Rendering.MetalFX.FrameGen.mode", "Get MetalFX Frame Gen Mode" },
            { "Rendering.DLSS.FrameGen.isDynamicAvailable", "Is DLSS Dynamic Frame Gen Available" },
            { "Rendering.DLSS.FrameGen.setDynamic", "Set DLSS Dynamic Frame Gen" },
            { "Rendering.DLSS.FrameGen.isDynamic", "Is DLSS Dynamic Frame Gen" },
            { "Rendering.activeUpscaler", "Get Active Upscaler" },
            { "Rendering.availableUpscalers", "Available Upscalers" },
            { "Rendering.setActiveUpscaler", "Set Active Upscaler" },
            { "World.Level.load", "Load Level" },
            { "World.Entity.findByName", "Find Entity By Name" },
            { "World.Entity.isValid",    "Is Entity Valid" },
            { "World.Transform.forward", "Get Forward Vector" },
            { "World.Transform.right",   "Get Right Vector" },
            { "World.Transform.up",      "Get Up Vector" },
            { "Rendering.Camera.position", "Get Camera Position" },
            { "Rendering.Camera.setPosition", "Set Camera Position" },
            { "Rendering.Camera.rotation", "Get Camera Rotation" },
            { "Rendering.Camera.setRotation", "Set Camera Rotation" },
            { "Rendering.Camera.fov", "Get Camera FOV" },
            { "Rendering.Camera.setFov", "Set Camera FOV" },
            { "Rendering.Camera.hasRig", "Has Camera Rig" },
            { "Rendering.Camera.setRigMode", "Set Camera Mode" },
            { "Rendering.Camera.rigMode", "Get Camera Mode" },
            { "Rendering.Camera.setRigTarget", "Set Camera Target" },
            { "Rendering.Camera.rigTarget", "Get Camera Target" },
            { "Rendering.Camera.setArmLength", "Set Camera Distance" },
            { "Rendering.Camera.armLength", "Get Camera Distance" },
            { "Rendering.Camera.setArmOffset", "Set Camera Shoulder Offset" },
            { "Rendering.Camera.armOffset", "Get Camera Shoulder Offset" },
            { "Rendering.Camera.setPivotOffset", "Set Camera Pivot Offset" },
            { "Rendering.Camera.pivotOffset", "Get Camera Pivot Offset" },
            { "Rendering.Camera.setRigRoll", "Set Camera Roll" }, { "Rendering.Camera.rigRoll", "Get Camera Roll" },
            { "Rendering.Camera.worldToScreen", "World To Screen" },
            { "Rendering.Camera.screenToRay", "Screen To Ray" },
            { "Rendering.Camera.setTargetYawMode", "Set Target Rotation Mode" },
            { "Rendering.Camera.targetYawMode", "Get Target Rotation Mode" },
            { "Rendering.Camera.rigYaw", "Get Camera Yaw" },
            { "Rendering.Camera.rigPitch", "Get Camera Pitch" },
            { "Rendering.Camera.addYawPitch", "Turn Camera" },
            { "Rendering.Camera.setLagEnabled", "Set Camera Lag" },
            { "Rendering.Camera.isLagEnabled", "Get Camera Lag" },
            { "Rendering.Camera.setLagSpeeds", "Set Camera Lag Speeds" },
            { "Rendering.Camera.snapRig", "Snap Camera" },
            { "Rendering.Camera.playShake", "Play Camera Shake" },
            { "Rendering.Camera.playShakeAsset", "Play Camera Shake Asset" },
            { "Rendering.Camera.stopAllShakes", "Stop All Camera Shakes" },
            { "Rendering.Camera.kickFov", "Kick Camera FOV" },
            { "Rendering.Camera.blendTo", "Blend To Camera" },
            { "Rendering.Camera.isBlending", "Is Camera Blending" },
            { "Rendering.Camera.CameraShake.stop", "Stop Camera Shake" },
            { "Rendering.Camera.CameraShake.isPlaying", "Is Camera Shake Playing" },
            { "Rendering.Material.param", "Get Material Param" },
            { "Rendering.Material.setParam", "Set Material Param" },
            { "Rendering.Effects.particleEmitter", "Get Particle Emitter" },
            { "Rendering.Effects.ParticleEmitter.play", "Play Effect" },
            { "Rendering.Effects.ParticleEmitter.stop", "Stop Effect" },
            { "Rendering.Effects.ParticleEmitter.burst", "Burst Particles" },
            { "Rendering.Effects.ParticleEmitter.isPlaying", "Is Effect Playing" },
            { "Rendering.Effects.ParticleEmitter.setRateScale", "Set Effect Rate Scale" },
            { "Rendering.Effects.ParticleEmitter.setSpeedScale", "Set Effect Speed Scale" },
            { "Rendering.Effects.ParticleEmitter.setSizeScale", "Set Effect Size Scale" },
            { "Rendering.Effects.ParticleEmitter.setLifetimeScale", "Set Effect Lifetime Scale" },
            { "Core.Log.info", "Log" }, { "Core.Log.warning", "Log Warning" }, { "Core.Log.error", "Log Error" },
            { "Core.String.byteLength", "String Byte Length" },
            { "Core.DateTime.utcFormat", "Format Time UTC" }, { "Core.DateTime.utcYear", "Year UTC" },
            { "Core.DateTime.utcMonth", "Month UTC" }, { "Core.DateTime.utcDay", "Day UTC" },
            { "Core.DateTime.utcHour", "Hour UTC" }, { "Core.DateTime.utcMinute", "Minute UTC" },
            { "Core.DateTime.utcSecond", "Second UTC" }, { "Core.DateTime.utcWeekday", "Weekday UTC" },
            { "World.Entity.name", "Get Name" },       { "World.Entity.spawn", "Spawn Entity" },
            { "World.Entity.destroy", "Destroy Entity" }, { "World.Transform.distance", "Distance Between" },
            { "World.Entity.spawnClass", "Spawn Class" },
            { "World.Entity.spawnClassRotated", "Spawn Class Rotated" },
            // NOT plain "Destroy Object": that name already belongs to the
            // built-in node (HcGraphHost's Reference section), and both feed the
            // same add-menu. The "(Ref)" suffix is that menu's own spelling for
            // "takes an object reference" — Call Function (Ref), Get (Ref).
            { "World.Entity.destroyObject", "Destroy Object (Ref)" },
            { "World.Entity.self", "Get Owning Entity" }, { "World.Entity.owner", "Get Entity Of" },
            { "World.Entity.object", "Get Object On Entity" },
            { "World.Entity.selfObject", "Get Owning Object" },
            { "World.Entity.setVisible", "Set Entity Visible" }, { "World.Entity.isVisible", "Get Entity Visible" },
            { "World.Entity.hasTag", "Has Tag" }, { "World.Entity.addTag", "Add Tag" },
            { "World.Entity.removeTag", "Remove Tag" }, { "World.Entity.tags", "Get Tags" },
            { "World.Transform.position", "Get Position" }, { "World.Transform.setPosition", "Set Position" },
            { "World.Transform.worldPosition", "Get World Position" },
            { "World.Transform.setWorldPosition", "Set World Position" },
            { "World.Transform.worldRotation", "Get World Rotation" },
            { "World.Transform.setWorldRotation", "Set World Rotation" },
            { "World.Transform.lookAt", "Look At" },
            { "World.Entity.parent", "Get Parent" }, { "World.Entity.setParent", "Set Parent" },
            { "World.Entity.children", "Get Children" },
            { "World.Transform.rotation", "Get Rotation" }, { "World.Transform.setRotation", "Set Rotation" },
            { "World.Transform.scale", "Get Scale" },       { "World.Transform.setScale", "Set Scale" },
            { "World.Level.loadAdditive", "Load Level Additive" },
            { "World.Level.activatePending", "Activate Loaded Level" },
            { "World.Level.hasPendingLevel", "Has Pending Level" },
            { "World.Level.loadedZones", "Loaded Zones" },
            { "World.Level.available", "Available Levels" },
            { "World.Level.Zone.isValid", "Is Zone Valid" },
            { "World.Level.Zone.unload", "Unload Zone" },
            { "World.Level.Zone.setVisible", "Set Zone Visible" },
            { "World.Level.Zone.position", "Get Zone Position" },
            { "World.Level.Zone.setPosition", "Set Zone Position" },
            { "World.Level.Zone.level", "Get Zone Level" },
            { "World.Streaming.cellAt", "Cell At" },     { "World.Streaming.isLoaded", "Is Cell Loaded" },
            { "World.Streaming.isSettled", "Is Area Settled" },
            { "World.Streaming.pin", "Pin Cells" },
            { "World.Streaming.StreamingPin.isValid", "Is Pin Held" },
            { "World.Streaming.StreamingPin.unpin", "Unpin Cells" },
            { "World.Water.createLake", "Create Lake" },
            { "World.Water.createLakeAtGround", "Create Lake At Ground" },
            { "World.Water.reshapeLake", "Reshape Lake" },  { "World.Water.digLake", "Dig Lake" },
            { "World.Water.setLakeLevel", "Set Lake Level" }, { "World.Water.removeLake", "Remove Lake" },
            { "World.Water.convertToLake", "Convert Pond To Lake" },
            { "World.Water.paint", "Paint Water" },         { "World.Water.erase", "Erase Water" },
            { "World.Water.bodyAt", "Water Body At" },      { "World.Water.levelAt", "Water Level At" },
            { "World.Water.lakeBody", "Get Lake Body" },    { "World.Water.lakeSpline", "Get Lake Spline" },
            { "World.Water.wetCellCount", "Count Wet Cells" },
            { "World.Water.surfaceAt", "Water Surface At" }, { "World.Water.depthAt", "Water Depth At" },
            { "World.Water.flowAt", "Water Flow At" },
            { "World.Water.submergedShare", "Get Submerged Share" },
            { "World.Water.buoyancy", "Get Water Buoyancy" },
            { "World.Water.disturb", "Disturb Water" },     { "World.Water.setFlow", "Set Water Flow" },
            { "World.Water.WaterBody.isValid", "Is Water Body Valid" },
#define HE_ENV_NAME_FLOAT_Environment(m, Name, disp) \
            { "World.Environment." #m, "Get " disp }, { "World.Environment.set" #Name, "Set " disp },
#define HE_ENV_NAME_FLOAT_Weather(m, Name, disp) \
            { "World.Weather." #m, "Get " disp }, { "World.Weather.set" #Name, "Set " disp },
#define HE_ENV_NAME_FLOAT(m, Name, disp, Module) HE_ENV_NAME_FLOAT_##Module(m, Name, disp)
#define HE_ENV_NAME_BOOL(m, Name, disp, Pub) \
            { "World.Environment.is" #Pub, "Get " disp }, { "World.Environment.set" #Pub, "Set " disp },
#define HE_ENV_NAME_ROW(m, Name, disp, ...) \
            { "World.Environment." #m, "Get " disp }, { "World.Environment.set" #Name, "Set " disp },
            HE_ENV_FIELDS_FLOAT(HE_ENV_NAME_FLOAT)
            HE_ENV_FIELDS_BOOL(HE_ENV_NAME_BOOL)
            HE_ENV_FIELDS_INT(HE_ENV_NAME_ROW)
            HE_ENV_FIELDS_COLOR(HE_ENV_NAME_ROW)
            { "World.Environment.fadeSeason", "Fade Season" },
#undef HE_ENV_NAME_FLOAT
#undef HE_ENV_NAME_FLOAT_Environment
#undef HE_ENV_NAME_FLOAT_Weather
#undef HE_ENV_NAME_BOOL
#undef HE_ENV_NAME_ROW
            { "World.Trails.stampFootprint", "Trail Footprint" }, { "World.Trails.stampCapsule", "Trail Press" },
            { "World.Trails.plowCapsule", "Trail Drag" },         { "World.Trails.depthAt", "Trail Depth At" },
            { "World.Trails.heightOffsetAt", "Trail Height At" }, { "World.Trails.clear", "Clear Trails" },
            { "World.Trails.saveToSaveGame", "Save Trails" },     { "World.Trails.loadFromSaveGame", "Load Trails" },
            { "Content.Assets.load", "Load Asset" },     { "Content.Assets.unload", "Unload Asset" },
            { "Content.Assets.isLoaded", "Is Asset Loaded" }, { "Content.Assets.type", "Asset Type" },
            { "Animation.Animator.setParam", "Set Animator Param" }, { "Animation.Animator.param", "Get Animator Param" },
            { "Animation.Animator.state", "Get Animator State" },
            { "Animation.Animator.notifiesOf", "Get Clip Notifies" },
            { "Animation.Animator.setLayerWeight", "Set Layer Weight" },
            { "Animation.Animator.layerWeight", "Get Layer Weight" },
            { "Animation.Animator.playLayer", "Play Layer" },
            { "Animation.Animator.layerNames", "Get Layer Names" },
            { "Animation.Sequence.play", "Play Sequence" },         { "Animation.Sequence.pause", "Pause Sequence" },
            { "Animation.Sequence.stop", "Stop Sequence" },         { "Animation.Sequence.setTime", "Set Sequence Time" },
            { "Animation.Sequence.time", "Get Sequence Time" },     { "Animation.Sequence.duration", "Get Sequence Duration" },
            { "Animation.Sequence.isPlaying", "Is Sequence Playing" }, { "Animation.Sequence.bindSlot", "Bind Sequence Slot" },
            { "Gameplay.Movement.speed", "Get Speed" }, { "Gameplay.Movement.verticalSpeed", "Get Vertical Speed" },
            { "Gameplay.Movement.isGrounded", "Is Grounded" }, { "Gameplay.Movement.velocity", "Get Velocity" },
            { "Gameplay.Movement.ground", "Get Ground" }, { "Gameplay.Movement.groundVelocity", "Get Ground Velocity" },
            { "Gameplay.Movement.forwardAmount", "Get Forward Amount" },
            { "Gameplay.Movement.rightAmount", "Get Right Amount" },
            { "Gameplay.Locomotion.move", "Move" }, { "Gameplay.Locomotion.look", "Look" },
            { "Gameplay.Locomotion.setMaxSpeed", "Set Max Speed" }, { "Gameplay.Locomotion.maxSpeed", "Get Max Speed" },
            { "Gameplay.Locomotion.setOrientToMovement", "Set Orient To Movement" },
            { "Gameplay.Locomotion.setMoveSpace", "Set Move Space" },
            { "Gameplay.Locomotion.moveSpace", "Get Move Space" },
            { "Gameplay.Locomotion.jump", "Jump" },
            { "Gameplay.Navigation.moveTo", "Move To" },
            // Not a bare "Stop" — Audio already spells its own "Stop Sound", and
            // the drag-off menu lists the registry flat, where an unqualified
            // "Stop" next to it is a coin toss.
            { "Gameplay.Navigation.stop", "Stop Moving" },
            { "Gameplay.Navigation.isMoving", "Is Moving" }, { "Gameplay.Navigation.hasPath", "Has Path" },
            { "Gameplay.Navigation.remainingDistance", "Remaining Distance" },
            // Locomotion owns "Set Max Speed"; this one is the agent's pace.
            { "Gameplay.Navigation.setSpeed", "Set Agent Speed" },
            { "Gameplay.Player.possess", "Possess" },          { "Gameplay.Player.unpossess", "Un Possess" },
            { "Gameplay.Player.possessed", "Get Possessed Character" },
            { "Gameplay.Player.controllerOf", "Get Player" },
            { "Gameplay.Player.localPlayer", "Get Player At" },
            { "Gameplay.Player.localCount", "Local Player Count" },
            { "Gameplay.Player.localCharacter", "Get Player Character" },
            { "Gameplay.Player.isLocal", "Is Local Player" },
            { "Gameplay.Player.index", "Get Player Index" },
            { "Physics.Query.raycast", "Raycast" },          { "Physics.Query.sphereCast", "Sphere Cast" },
            { "Physics.Query.overlapSphere", "Overlap Sphere" }, { "Physics.Query.boxCast", "Box Cast" },
            { "Physics.Query.capsuleCast", "Capsule Cast" },  { "Physics.Query.overlapBox", "Overlap Box" },
            { "Physics.Query.overlapCapsule", "Overlap Capsule" }, { "Physics.Query.raycastAll", "Raycast All" },
            { "Physics.Body.setVelocity", "Set Velocity" },
            // Suffixed: Movement owns a "Get Velocity", and the drag-off menu lists
            // the registry flat, where two identically named rows are a coin toss.
            { "Physics.Body.velocity", "Get Velocity (Physics)" },
            { "Physics.Body.setAngularVelocity", "Set Angular Velocity" },
            { "Physics.Body.angularVelocity", "Get Angular Velocity" },
            { "Physics.Body.addForce", "Add Force" },         { "Physics.Body.addImpulse", "Add Impulse" },
            { "Physics.Body.addTorque", "Add Torque" },
            { "Physics.Body.addForceAtPosition", "Add Force At Position" },
            { "Physics.Body.addImpulseAtPosition", "Add Impulse At Position" },
            { "Physics.Body.teleport", "Teleport (Physics)" }, { "Physics.Body.hasBody", "Has Physics" },
            { "Physics.Joint.add", "Add Joint" },             { "Physics.Joint.remove", "Remove Joint" },
            { "Physics.Joint.has", "Has Joint" },             { "Physics.Joint.setMotor", "Set Joint Motor" },
            { "Physics.Joint.setBreakForce", "Set Joint Break Force" },
            { "Physics.Joint.setCollideConnected", "Set Joint Collide Connected" },
            { "Physics.Simulation.setGravity", "Set Gravity" }, { "Physics.Simulation.gravity", "Get Gravity" },
            { "UI.Hud.text", "Get UI Text" },        { "UI.Hud.setText", "Set UI Text" },
            { "UI.Hud.color", "Get UI Color" },      { "UI.Hud.setColor", "Set UI Color" },
            { "UI.Hud.isVisible", "Get UI Visible" }, { "UI.Hud.setVisible", "Set UI Visible" },
            { "UI.Hud.position", "Get UI Position" }, { "UI.Hud.setPosition", "Set UI Position" },
            { "UI.Hud.size", "Get UI Size" },        { "UI.Hud.setSize", "Set UI Size" },
            { "UI.Hud.setMaterialParam", "Set UI Material Param" }, { "UI.Hud.setImage", "Set UI Image" },
            { "UI.Hud.rotation", "Get UI Rotation" }, { "UI.Hud.setRotation", "Set UI Rotation" },
            { "UI.Hud.textSize", "Get UI Text Size" },
            { "UI.Theme.set", "Set Theme" }, { "UI.Theme.setPreference", "Set Theme Mode" },
            { "UI.Theme.mode", "Get Theme Mode" }, { "UI.Theme.preference", "Get Theme Preference" },
            { "UI.Theme.setFontScale", "Set Text Size" }, { "UI.Theme.fontScale", "Get Text Size" },
            { "UI.Cursor.setVisible", "Set Cursor Visible" }, { "UI.Cursor.isVisible", "Is Cursor Visible" },
            { "UI.Cursor.isPointerOverUI", "Is Pointer Over UI" },
            { "UI.Dialog.showMessage", "Show Message Dialog" }, { "UI.Dialog.confirm", "Show Confirm Dialog" },
            { "UI.Dialog.openFile", "Open File Dialog" }, { "UI.Dialog.saveFile", "Save File Dialog" },
            { "UI.Dialog.pickFolder", "Pick Folder Dialog" },
            { "UI.Widget.create", "Create Widget" },   { "UI.Widget.destroy", "Destroy Widget" },
            { "UI.Widget.show", "Show Widget" },       { "UI.Widget.hide", "Hide Widget" },
            { "UI.Widget.setZOrder", "Set Widget Z-Order" }, { "UI.Widget.isVisible", "Is Widget Visible" },
            { "UI.Widget.callFunction", "Call Widget Function" },
            { "UI.Widget.isDesignTime", "Is Design Time" },
            { "UI.Widget.ofEntity", "World Widget Of" },
            { "UI.Widget.showModal", "Show Modal Widget" },
            { "UI.Widget.openPopup", "Open Popup" },
            { "UI.Widget.openPopupAtPointer", "Open Popup At Pointer" },
            { "UI.Widget.closeTopLayer", "Close Top Layer" },
            { "UI.Widget.removeChild", "Remove Widget Child" },
            { "UI.Widget.clearChildren", "Clear Widget Children" },
            { "UI.Widget.child", "Get Child Widget" },
            { "UI.Widget.element", "Get Widget Element" },
            { "UI.Widget.focusedElement", "Get Focused Element" },
            { "UI.Widget.ofScript", "Get Widget Of Script" },
            { "UI.Widget.setListCount", "Set List Count" },
            { "UI.Widget.listCount", "Get List Count" },
            { "UI.Widget.listRow", "Get List Row" },
            { "UI.Widget.refreshList", "Refresh List" },
            { "UI.Widget.openMenu", "Open Menu" },
            { "UI.Widget.showToast", "Show Toast" },
            { "UI.Widget.setListSelected", "Set List Selected" },
            { "UI.Widget.selectedIndex", "Get List Selected" },
            { "UI.Widget.scrollListToItem", "Scroll List To Item" },
            { "UI.Widget.selectionMode", "Get List Selection Mode" },
            { "UI.Widget.setSelectionMode", "Set List Selection Mode" },
            { "UI.Widget.playClip", "Play Animation" },
            { "UI.Widget.playClipLooped", "Play Animation Looped" },
            { "UI.Widget.stopClip", "Stop Animation" },
            { "UI.Widget.isClipPlaying", "Is Animation Playing" },
            { "UI.Widget.stopAllAnimations", "Stop All Animations" },
            { "UI.Widget.restoreOriginalState", "Restore Original State" },
            { "UI.WidgetElement.name", "Get Element Name" },
            { "UI.WidgetElement.parent", "Get Element Parent" },
            { "UI.WidgetElement.text", "Get Element Text" },
            { "UI.WidgetElement.setText", "Set Element Text" },
            { "UI.WidgetElement.setVisible", "Set Element Visible" },
            { "UI.WidgetElement.isEnabled", "Is Element Enabled" },
            { "UI.WidgetElement.setEnabled", "Set Element Enabled" },
            { "UI.WidgetElement.opacity", "Get Element Opacity" },
            { "UI.WidgetElement.setOpacity", "Set Element Opacity" },
            { "UI.WidgetElement.setImage", "Set Element Image" },
            { "UI.WidgetElement.setMaterial", "Set Element Material" },
            { "UI.WidgetElement.setFont", "Set Element Font" },
            { "UI.WidgetElement.focus", "Focus Element" },
            { "UI.WidgetElement.setItems", "Set Element Items" },
            { "UI.WidgetElement.selectedIndex", "Get Selected Index" },
            { "UI.WidgetElement.selectedText", "Get Selected Text" },
            { "UI.WidgetElement.value", "Get Element Value" },
            { "UI.WidgetElement.setValue", "Set Element Value" },
            { "UI.WidgetElement.addChild", "Add Widget Child" },
            // Animation. "Animate" alone would be a coin toss in the flat
            // drag-off list, so each says WHAT it animates — and the three
            // typed rows say it in the words a graph author is thinking in
            // ("a number", "a colour", "a point"), not in pin-type spelling.
            { "UI.WidgetElement.animate", "Animate Number" },
            { "UI.WidgetElement.animateColor", "Animate Color" },
            { "UI.WidgetElement.animateVec2", "Animate Vec2" },
            { "UI.WidgetElement.stopAnimation", "Stop Animating Property" },
            { "UI.WidgetElement.stopAllAnimations", "Stop All Element Animations" },
            { "Platform.App.quit", "Quit Application" },
            { "Platform.App.requestRedraw", "Request Redraw" },
            { "Platform.App.holdLoadingScreen", "Hold Loading Screen" },
            { "Platform.App.setLoadingProgress", "Set Loading Progress" },
            { "Platform.App.setAutostart", "Set Start at Login" },
            { "Platform.App.isAutostartEnabled", "Starts at Login" },
            { "Platform.Window.open", "Open Window" },          { "Platform.Window.main", "Main Window" },
            { "Platform.Window.minimize", "Minimize Window" },  { "Platform.Window.setMaximized", "Maximize Window" },
            { "Platform.Window.isMaximized", "Is Window Maximized" },
            { "Platform.Window.Window.isValid", "Is Window Valid" },
            { "Platform.Window.Window.close", "Close Window" },
            { "Platform.Window.Window.setTitle", "Set Window Title" },
            { "Platform.Window.Window.setSize", "Set Window Size" },
            { "Platform.Window.Window.size", "Get Window Size" },
            { "Platform.Window.Window.show", "Show Widget In Window" },
            { "Platform.Tray.show", "Show Tray Icon" },         { "Platform.Tray.hide", "Hide Tray Icon" },
            { "Platform.Tray.addItem", "Add Tray Item" },       { "Platform.Tray.clearMenu", "Clear Tray Menu" },
            { "Platform.Menu.add", "Add Menu" },                { "Platform.Menu.addItem", "Add Menu Item" },
            { "Platform.Menu.addSeparator", "Add Menu Separator" },
            { "Platform.Menu.clear", "Clear Menu Bar" },
            { "Platform.Menu.setItemEnabled", "Set Menu Item Enabled" },
            { "Platform.Menu.setItemChecked", "Set Menu Item Checked" },
            { "Platform.Menu.isItemEnabled", "Is Menu Item Enabled" },
            { "Platform.Menu.isItemChecked", "Is Menu Item Checked" },
            { "Platform.Notification.show", "Notify" },
            { "Platform.Notification.isAvailable", "Notifications Available" },
            { "Platform.Clipboard.text", "Get Clipboard Text" },
            { "Platform.Clipboard.setText", "Set Clipboard Text" },
            { "Platform.Clipboard.hasText", "Has Clipboard Text" },
            { "Platform.Process.run", "Run Program" },          { "Platform.Process.openUrl", "Open URL" },
            { "Platform.Process.which", "Find Program" },
            { "Platform.Permissions.isFilesGranted", "Is File Access Granted" },
            { "Platform.Permissions.isProcessesGranted", "Is Process Access Granted" },
            { "Platform.Permissions.isNetworkGranted", "Is Network Access Granted" },
            { "Platform.Printing.toPdf", "Write PDF" },         { "Platform.Printing.printFile", "Print File" },
            { "Platform.Printing.isAvailable", "Printing Available" },
            { "Core.Json.string", "JSON Get String" }, { "Core.Json.number", "JSON Get Number" },
            { "Core.Json.boolean", "JSON Get Bool" },     { "Core.Json.has", "JSON Has" },
            { "Core.Json.count", "JSON Array Count" },
            { "Core.Json.withString", "JSON Set String" }, { "Core.Json.withNumber", "JSON Set Number" },
            { "Core.Json.withBoolean", "JSON Set Bool" },
            { "Localization.language", "Get Language" }, { "Localization.setLanguage", "Set Language" },
            { "Localization.languages", "Get Languages" }, { "Localization.systemLanguages", "Get System Languages" },
            { "Localization.nativeName", "Get Language Name" }, { "Localization.hasKey", "Has Text Key" },
            { "Localization.text", "Get Localized Text" }, { "Localization.live", "Make Live Text" },
            { "Localization.formatNumber", "Format Number (Localized)" },
            { "Settings.save", "Save Settings" }, { "Settings.reset", "Reset Settings" },
            { "Settings.Graphics.level", "Get Quality Level" }, { "Settings.Graphics.setLevel", "Set Quality Level" },
            { "Settings.Graphics.value", "Get Quality Value" }, { "Settings.Graphics.setValue", "Set Quality Value" },
            { "Settings.Graphics.renderScale", "Get Render Scale" }, { "Settings.Graphics.setRenderScale", "Set Render Scale" },
            { "Settings.Graphics.isAutoQuality", "Get Auto Quality" }, { "Settings.Graphics.setAutoQuality", "Set Auto Quality" },
            { "Settings.Graphics.autoQualityLevel", "Get Auto Quality Level" },
            { "Settings.Graphics.recommendedLevel", "Get Recommended Quality Level" },
            { "Settings.Graphics.recommendedLevelReason", "Get Recommended Level Reason" },
            { "Settings.Audio.setVolume", "Set Bus Volume" }, { "Settings.Audio.volume", "Get Bus Volume" },
            { "Settings.Audio.buses", "Get Audio Buses" },
            { "Settings.Display.setWindowMode", "Set Window Mode" }, { "Settings.Display.windowMode", "Get Window Mode" },
            { "Settings.Display.setResolution", "Set Resolution" }, { "Settings.Display.resolution", "Get Resolution" },
            { "Settings.Display.availableResolutions", "Available Resolutions" },
            { "Settings.Display.setVSync", "Set VSync" }, { "Settings.Display.isVSyncEnabled", "Get VSync" },
            { "Settings.Controls.setStickDeadzone", "Set Stick Deadzone" },
            { "Settings.Controls.stickDeadzone", "Get Stick Deadzone" },
            { "Settings.Controls.setStickLookSensitivity", "Set Stick Look Sensitivity" },
            { "Settings.Controls.stickLookSensitivity", "Get Stick Look Sensitivity" },
            { "Settings.Controls.setStickLookInvertY", "Set Invert Stick Look" },
            { "Settings.Controls.isStickLookInvertY", "Get Invert Stick Look" },
            { "Settings.Controls.setMouseLookSensitivity", "Set Mouse Look Sensitivity" },
            { "Settings.Controls.mouseLookSensitivity", "Get Mouse Look Sensitivity" },
            { "Settings.Controls.setMouseLookInvertY", "Set Invert Mouse Look" },
            { "Settings.Controls.isMouseLookInvertY", "Get Invert Mouse Look" },
            { "Platform.Hardware.cpuName", "Get CPU Name" },
            { "Platform.Hardware.cpuCores", "Get CPU Cores" },
            { "Platform.Hardware.cpuThreads", "Get CPU Threads" },
            { "Platform.Hardware.cpuArchitecture", "Get CPU Architecture" },
            { "Platform.Hardware.ramTotalMB", "Get RAM Total" },
            { "Platform.Hardware.ramFreeMB", "Get RAM Free" },
            { "Platform.Hardware.gpuName", "Get GPU Name" },
            { "Platform.Hardware.gpuVendor", "Get GPU Vendor" },
            { "Platform.Hardware.gpuDriver", "Get GPU Driver" },
            { "Platform.Hardware.gpuVramMB", "Get GPU Memory" },
            { "Platform.Hardware.graphicsApi", "Get Graphics API" },
            { "Platform.Hardware.osName", "Get OS Name" },
            { "Platform.Hardware.osVersion", "Get OS Version" },
            { "Platform.Hardware.displaySize", "Get Display Size" },
            { "Platform.Hardware.displayRefreshRate", "Get Display Refresh Rate" },
            { "Platform.Hardware.displayScale", "Get Display Scale" },
            { "Platform.Hardware.displayName", "Get Display Name" },
            { "Platform.Hardware.hasBattery", "Has Battery" },
            { "Platform.Hardware.isOnBattery", "Is On Battery" },
            { "Platform.Hardware.summary", "Get Hardware Summary" },
            { "Platform.Hardware.info", "Get Hardware Info" },
            { "Platform.Hardware.gpuCount", "Get GPU Count" },
            { "Platform.Hardware.activeGpuId", "Get Active GPU Id" },
            { "Platform.Hardware.preferredGpu", "Get Preferred GPU" },
            { "Platform.Hardware.setPreferredGpu", "Set Preferred GPU" },
            { "Platform.Hardware.gpuChoiceNote", "Get GPU Choice Note" },
            { "Platform.Hardware.displayCount", "Get Display Count" },
            { "Platform.Hardware.currentDisplayIndex", "Get Current Display Index" },
            { "Platform.Hardware.displayNames", "Display Names" },
            { "Platform.Hardware.displayDescription", "Get Display Description" },
            { "Platform.Hardware.gpuNames", "GPU Names" }, { "Platform.Hardware.gpuIds", "GPU Ids" },
            { "Platform.Hardware.gpuDescription", "Get GPU Description" },
            
            
            
            
            
            
            
            
            
            
            
            
            
            
            { "Core.DateTime.now", "Now" }, { "Core.DateTime.format", "Format Time" },
            { "Core.DateTime.year", "Year" }, { "Core.DateTime.month", "Month" }, { "Core.DateTime.day", "Day" },
            { "Core.DateTime.hour", "Hour" }, { "Core.DateTime.minute", "Minute" },
            { "Core.DateTime.second", "Second" }, { "Core.DateTime.weekday", "Weekday" },
            { "Core.Math.sin", "Sine" },   { "Core.Math.cos", "Cosine" }, { "Core.Math.tan", "Tangent" },
            { "Core.Math.sqrt", "Square Root" }, { "Core.Math.abs", "Absolute" },
            { "Core.Math.floor", "Floor" }, { "Core.Math.ceil", "Ceil" }, { "Core.Math.round", "Round" },
            { "Core.Math.sign", "Sign" },   { "Core.Math.pow", "Power" }, { "Core.Math.mod", "Modulo" },
            // "Bitwise" spelled out: bare And/Or/Not are the bool logic nodes
            // one menu over, and a palette search for "and" must tell them apart.
            { "Core.Math.bitAnd", "Bitwise AND" }, { "Core.Math.bitOr", "Bitwise OR" },
            { "Core.Math.bitXor", "Bitwise XOR" }, { "Core.Math.bitNot", "Bitwise NOT" },
            { "Core.Math.shiftLeft", "Shift Left" }, { "Core.Math.shiftRight", "Shift Right" },
            // Spelled out both ways round: "Radians" alone says nothing about
            // which direction it converts when you meet it in the add menu.
            { "Core.Math.radians", "Degrees to Radians" }, { "Core.Math.degrees", "Radians to Degrees" },
            { "Core.Math.atan2", "Atan2" }, { "Core.Math.min", "Min" },   { "Core.Math.max", "Max" },
            { "Core.Math.clamp", "Clamp" }, { "Core.Math.lerp", "Lerp" },
            { "Core.Math.length", "Length (Vec2)" }, { "Core.Math.distance", "Distance (Vec2)" },
            { "Core.Math.length3", "Length (Vec3)" }, { "Core.Math.distance3", "Distance (Vec3)" },
            { "Core.Math.normalize", "Normalize (Vec3)" }, { "Core.Math.dot", "Dot Product" },
            { "Core.Math.cross", "Cross Product" },
            { "Core.Random.setSeed", "Seed Random" },   { "Core.Random.value", "Random Value" },
            { "Core.Random.range", "Random Range" }, { "Core.Random.rangeInt", "Random Range (Int)" },
            { "Core.Random.chance", "Random Chance" },
            { "Core.Time.deltaTime", "Delta Time" }, { "Core.Time.elapsed", "Elapsed Time" },
            { "Core.Time.frameCount", "Frame Count" },
            { "Core.Time.setTimeScale", "Set Time Scale" }, { "Core.Time.timeScale", "Get Time Scale" },
            { "Core.Time.unscaledDeltaTime", "Unscaled Delta Time" },
            { "Core.Time.unscaledElapsed", "Unscaled Elapsed Time" },
            // "Pause Game", not "Pause": in a palette next to Delay and Play
            // Animation the bare word reads as "pause this chain".
            { "Core.Time.pause", "Pause Game" }, { "Core.Time.resume", "Resume Game" },
            { "Core.Time.isPaused", "Is Paused" },
            { "Core.Time.hitStop", "Hit Stop" }, { "Core.Time.isFrozen", "Is Frozen" },
            { "Core.Time.effectiveScale", "Effective Time Scale" },
            { "Input.Keyboard.isDown", "Key Down" },    { "Input.Mouse.isDown", "Mouse Button" },
            { "Input.Mouse.position", "Mouse Position" }, { "Input.Mouse.delta", "Mouse Delta" },
            { "Input.Mouse.scrollDelta", "Scroll Delta" },
            { "Input.Touch.count", "Touch Count" }, { "Input.Touch.position", "Touch Position" },
            { "Input.Touch.id", "Touch Id" },
            { "Input.Gamepad.isConnected", "Gamepad Connected" },
            { "Input.Gamepad.isDown", "Gamepad Button" },
            { "Input.Gamepad.axis", "Gamepad Axis" },
            { "Input.Gamepad.rumble", "Rumble Gamepad" },
            { "Input.Gamepad.rumbleTriggers", "Rumble Gamepad Triggers" },
            { "Input.Gamepad.stopRumble", "Stop Gamepad Rumble" },
            { "Input.Actions.beginRebind", "Rebind Input Action" },
            { "Input.Actions.cancelRebind", "Cancel Rebind" },
            { "Input.Actions.isRebinding", "Is Rebinding" },
            { "Input.Actions.rebindConflicts", "Rebind Conflicts" },
            { "Input.Actions.bindingName", "Input Binding Name" },
            { "Input.Actions.resetBindings", "Reset Input Bindings" },
            { "Input.Actions.saveBindings", "Save Input Bindings" },
            { "Input.Actions.isDown", "Input Action Down" },
            { "Input.Actions.wasPressed", "Input Action Pressed" },
            { "Input.Actions.wasReleased", "Input Action Released" },
            { "Input.Actions.axis", "Input Action Axis" },
            { "Input.Actions.axis2D", "Input Action Axis 2D" },
            { "Input.Routing.setMode", "Set Input Mode" },
            { "Input.Routing.mode", "Input Mode" },
            // Environment display names — generated from the same X-lists as
            // the functions ("Get "/"Set " + the display string per field).
            { "Core.String.equals", "String Equals" },
            { "Core.String.length", "String Length" },  { "Core.String.substring", "Substring" },
            { "Core.String.contains", "String Contains" }, { "Core.String.find", "String Find" },
            { "Core.String.replace", "String Replace" },   { "Core.String.toUpper", "To Upper" },
            { "Core.String.toLower", "To Lower" },         { "Core.String.trim", "Trim" },
            { "Core.String.startsWith", "Starts With" },   { "Core.String.endsWith", "Ends With" },
            { "Core.String.toNumber", "To Number" },
            { "Audio.Playback.play", "Play Sound" },  { "Audio.Playback.playAt", "Play Sound At" },
            { "Audio.Playback.stopAll", "Stop All Sounds" },
            { "Audio.Playback.playLayers", "Play Sound Layers" },
            { "Audio.Playback.Sound.fadeTo", "Fade Sound" }, { "Audio.Playback.Sound.fadeOut", "Fade Out Sound" },
            { "Audio.Playback.Sound.setLowPass", "Set Sound Low Pass" },
            { "Audio.Playback.Sound.setBus", "Set Sound Bus" },
            { "Audio.Mixer.setLowPass", "Set Bus Low Pass (Runtime)" },
            { "Audio.Playback.Sound.stop", "Stop Sound" },
            { "Audio.Playback.Sound.pause", "Pause Sound" }, { "Audio.Playback.Sound.resume", "Resume Sound" },
            { "Audio.Playback.Sound.isPlaying", "Is Sound Playing" },
            { "Audio.Playback.Sound.isPaused", "Is Sound Paused" },
            { "Audio.Playback.Sound.setVolume", "Set Sound Volume" },
            { "Audio.Playback.Sound.volume", "Get Sound Volume" },
            { "Audio.Playback.Sound.setPitch", "Set Sound Pitch" },
            { "Audio.Playback.Sound.pitch", "Get Sound Pitch" },
            { "Audio.Playback.Sound.setLooping", "Set Sound Looping" },
            { "Audio.Playback.Sound.isLooping", "Is Sound Looping" },
            { "Audio.Playback.Sound.setPosition", "Set Sound Position" },
            { "Audio.Playback.Sound.position", "Get Sound Position" },
            { "Audio.Playback.Sound.seek", "Seek Sound" },
            { "Audio.Playback.Sound.time", "Get Sound Time" },
            { "Audio.Playback.Sound.length", "Get Sound Length" },
            { "Audio.Mixer.setVolume", "Set Bus Volume (Runtime)" },
            { "Audio.Mixer.volume", "Get Bus Volume (Runtime)" },
            { "Audio.AudioBus.AudioBus", "Make Audio Bus" },
            { "Audio.AudioBus.name", "Get Bus Name" },
            { "Audio.AudioBus.isValid", "Is Audio Bus Valid" },
            { "Core.Debug.drawLine", "Draw Debug Line" },   { "Core.Debug.drawSphere", "Draw Debug Sphere" },
            { "Core.Debug.drawBox", "Draw Debug Box" },     { "Core.Debug.clearDrawings", "Clear Debug Draw" },
            { "Storage.Prefs.string", "Get Pref String" },   { "Storage.Prefs.number", "Get Pref Number" },
            { "Storage.Prefs.boolean", "Get Pref Bool" },    { "Storage.Prefs.setString", "Set Pref String" },
            { "Storage.Prefs.setNumber", "Set Pref Number" }, { "Storage.Prefs.setBool", "Set Pref Bool" },
            { "Storage.Prefs.has", "Has Pref" },             { "Storage.Prefs.remove", "Remove Pref" },
            { "Storage.Prefs.clear", "Clear Prefs" },        { "Storage.Prefs.save", "Save Prefs" },
            { "Storage.FileSystem.writeText", "Write Text File" }, { "Storage.FileSystem.readText", "Read Text File" },
            { "Storage.FileSystem.exists", "File Exists" },        { "Storage.FileSystem.remove", "Delete File" },
            { "Storage.FileSystem.makeDirectory", "Make Directory" },
            { "Storage.FileSystem.isDirectory", "Is Directory" },  { "Storage.FileSystem.size", "File Size" },
            { "Storage.FileSystem.modifiedTime", "File Modified Time" },
            { "Storage.FileSystem.list", "List Directory" },
            { "Storage.FileSystem.rename", "Rename File" },        { "Storage.FileSystem.copy", "Copy File" },
            { "Storage.FileSystem.watch", "Watch File" },
            { "Storage.FileSystem.FileWatch.isValid", "Is Watching File" },
            { "Storage.FileSystem.FileWatch.stop", "Stop Watching File" },
            { "Storage.Database.open", "Open Database" },
            { "Storage.Database.Connection.isValid", "Is Database Open" },
            { "Storage.Database.Connection.close", "Close Database" },
            { "Storage.Database.Connection.execute", "Run SQL" },
            { "Storage.Database.Connection.query", "Query SQL" },
            { "Storage.Database.Connection.changes", "Rows Changed" },
            { "Storage.Database.Connection.lastInsertId", "Last Insert Id" },
            { "Storage.Database.Connection.lastError", "Database Error" },
            { "Core.Timer.after", "Timer After" },      { "Core.Timer.every", "Timer Every" },
            { "Core.Timer.cancel", "Cancel Timer" },    { "Core.Timer.isActive", "Timer Is Running" },
            { "Core.Timer.cancelAll", "Cancel All Timers" },
            { "Net.AntiCheat.expectDisplacement", "Expect Displacement" },
            { "Net.AntiCheat.report", "Report Observation" },
            { "Net.AntiCheat.setPlayerLabel", "Set Player Label" },
            { "Net.AntiCheat.playerScore", "Player Score" },
            { "Net.AntiCheat.isEnabled", "Anti-Cheat Enabled" },
            { "Net.AntiCheat.AntiCheatReport.level", "Report Level" },
            { "Net.AntiCheat.AntiCheatReport.rule", "Report Rule" },
            { "Net.AntiCheat.AntiCheatReport.player", "Report Player" },
            { "Net.AntiCheat.AntiCheatReport.entity", "Report Entity" },
            { "Net.AntiCheat.AntiCheatReport.score", "Report Score" },
            { "Net.AntiCheat.AntiCheatReport.detail", "Report Detail" },
            { "Net.AntiCheat.AntiCheatReport.reason", "Report Reason" },
            { "Net.AntiCheat.AntiCheatReport.respond", "Respond To Report" },
            { "Net.Session.host", "Host Session" },          { "Net.Session.joinDirect", "Join By Address" },
            { "Net.Session.setUseRelay", "Set Use Relay" },
            { "Net.Session.joinLan", "Join LAN Session" },   { "Net.Session.leave", "Leave Session" },
            { "Net.Session.status", "Session Status" },      { "Net.Session.lastError", "Session Error" },
            { "Net.Session.sessionId", "Session Id" },       { "Net.Session.joinCode", "Join Code" },
            { "Net.Session.refreshLan", "Refresh LAN Sessions" },
            { "Net.Session.lanSessions", "LAN Sessions" },
            { "Net.Session.lanSessionCount", "LAN Session Count" },
            { "Net.Session.lanSessionName", "LAN Session Name" },
            { "Net.Session.lanSessionPlayers", "LAN Session Players" },
            { "Net.Session.LanSession.name", "LAN Session Name (Session)" },
            { "Net.Session.LanSession.players", "LAN Session Players (Session)" },
            { "Net.Session.isAuthority", "Is Authority" },   { "Net.Session.isClient", "Is Client" },
            { "Net.Session.localPlayer", "Local Player" },   { "Net.Session.playerCount", "Player Count" },
            { "Net.Session.playerAt", "Player At" },         { "Net.Session.playerName", "Player Name" },
            { "Net.Session.ping", "Player Ping" },           { "Net.Session.kick", "Kick From Session" },
            { "Net.Replication.owner", "Owner Of" },
            { "Net.Replication.isLocallyControlled", "Is Locally Controlled" },
            { "Net.Rpc.callServer", "Call Server" },
            { "Net.Rpc.callClient", "Call Client" },
            { "Net.Rpc.callAllClients", "Call All Clients" },
            { "Net.Rpc.setAllowAnyClient", "Allow Any Client" },
            { "Net.Rpc.sender", "Call Sender" },
            { "Net.Replication.declareVariableBool", "Declare Replicated Bool" },
            { "Net.Replication.declareVariableInt", "Declare Replicated Int" },
            { "Net.Replication.declareVariableFloat", "Declare Replicated Float" },
            { "Net.Replication.declareVariableString", "Declare Replicated String" },
            { "Net.Replication.declareVariableVec3", "Declare Replicated Vector" },
            { "Net.Replication.setVariableBool", "Set Replicated Bool" },
            { "Net.Replication.setVariableInt", "Set Replicated Int" },
            { "Net.Replication.setVariableFloat", "Set Replicated Float" },
            { "Net.Replication.setVariableString", "Set Replicated String" },
            { "Net.Replication.setVariableVec3", "Set Replicated Vector" },
            { "Net.Replication.variableBool", "Get Replicated Bool" },
            { "Net.Replication.variableInt", "Get Replicated Int" },
            { "Net.Replication.variableFloat", "Get Replicated Float" },
            { "Net.Replication.variableString", "Get Replicated String" },
            { "Net.Replication.variableVec3", "Get Replicated Vector" },
            { "Net.Replication.hasVariable", "Has Replicated Variable" },
            { "Net.Http.get", "HTTP Get" },              { "Net.Http.post", "HTTP Post" },
            { "Net.Http.isAvailable", "HTTP Available" },
            { "Net.Http.HttpRequest.isValid", "Request Started" },
            { "Net.Http.HttpRequest.isDone", "Response Arrived" }, { "Net.Http.HttpRequest.isOk", "Response OK" },
            { "Net.Http.HttpRequest.status", "Response Status" },  { "Net.Http.HttpRequest.body", "Response Body" },
            { "Net.Http.HttpRequest.error", "Response Error" },    { "Net.Http.HttpRequest.forget", "Forget Response" },
            { "Scripting.gameInstance", "Get Game Instance Object" },
            { "Scripting.Object.as", "Cast Object To Class" },
            { "Scripting.HorizonCode.watchVariable", "Watch Variable" },
            { "Scripting.HorizonCode.unwatchVariable", "Stop Watching Variable" },
            { "Scripting.HorizonCode.variable", "Get Variable As JSON" },
            { "Storage.SaveGame.create", "Create Save" },        { "Storage.SaveGame.load", "Load Save" },
            { "Storage.SaveGame.write", "Write Save" },          { "Storage.SaveGame.close", "Close Save" },
            { "Storage.SaveGame.activeId", "Active Save Id" },   { "Storage.SaveGame.list", "List Saves" },
            { "Storage.SaveGame.exists", "Save Exists" },        { "Storage.SaveGame.remove", "Delete Save" },
            { "Storage.SaveGame.fields", "Save Fields" },
            { "Storage.SaveGame.setNumber", "Set Saved Number" }, { "Storage.SaveGame.number", "Get Saved Number" },
            { "Storage.SaveGame.setString", "Set Saved String" }, { "Storage.SaveGame.string", "Get Saved String" },
            { "Storage.SaveGame.setBool", "Set Saved Bool" },     { "Storage.SaveGame.boolean", "Get Saved Bool" },
            { "Storage.SaveGame.setStruct", "Set Saved Struct" }, { "Storage.SaveGame.structValue", "Get Saved Struct" },
            { "Storage.SaveGame.setVec3", "Set Saved Vec3" },     { "Storage.SaveGame.vec3", "Get Saved Vec3" },
            { "Storage.SaveGame.setEnum", "Set Saved Enum" },     { "Storage.SaveGame.enumValue", "Get Saved Enum" },
            { "Storage.SaveGame.saveEntityState", "Save Entity State" },
            { "Storage.SaveGame.applyEntityState", "Apply Saved State" },
            { "Storage.SaveGame.hasEntityState", "Has Saved State" },
            { "Storage.SaveGame.Save.isValid", "Is Save Valid" },
            { "Storage.SaveGame.Save.number", "Get Saved Number (Save)" },
            { "Storage.SaveGame.Save.setNumber", "Set Saved Number (Save)" },
            { "Storage.SaveGame.Save.string", "Get Saved String (Save)" },
            { "Storage.SaveGame.Save.setString", "Set Saved String (Save)" },
            { "Storage.SaveGame.Save.write", "Write Save (Save)" },
            { "Storage.SaveGame.Save.close", "Close Save (Save)" },
            { "Core.Debug.trailPageCount", "Trail Page Count" },
        };
        for (auto& fn : t)
        {
            fn.displayName = fn.id; // fallback: never null, worst case the id shows
            for (const auto& [id, name] : kNames)
                if (std::strcmp(fn.id, id) == 0) { fn.displayName = name; break; }
        }

        // ── Pin defaults that are not 0 (ApiParam::def) ──────────────────────
        // The same values the thunks fall back on when an argument is missing;
        // without them a fresh Play Sound node played at volume 0, pitch 0.
        {
            struct Def { const char* fn; const char* param; float v; };
            static constexpr Def kDefs[] = {
                { "Audio.Playback.play",   "volume", 1.0f }, { "Audio.Playback.play",   "pitch", 1.0f },
                { "Audio.Playback.playAt", "volume", 1.0f }, { "Audio.Playback.playAt", "pitch", 1.0f },
                { "Audio.Playback.playAt", "minDistance", 1.0f }, { "Audio.Playback.playAt", "maxDistance", 20.0f },
                { "Audio.Playback.Sound.setVolume", "volume", 1.0f },
                { "Audio.Playback.Sound.setPitch",  "pitch",  1.0f },
                { "Audio.Playback.playLayers", "volume", 1.0f },
                { "Audio.Playback.Sound.fadeTo",  "volume",  1.0f }, { "Audio.Playback.Sound.fadeTo", "seconds", 1.0f },
                { "Audio.Playback.Sound.fadeOut", "seconds", 1.0f },   // 0 is a hard stop
                { "Audio.Playback.Sound.setLowPass", "hz", 800.0f }, { "Audio.Mixer.setLowPass", "hz", 800.0f },
                { "Audio.Mixer.setVolume", "volume", 1.0f },
                { "Settings.Audio.setVolume",                   "volume", 1.0f },
                { "Settings.Graphics.setRenderScale",           "scale",  1.0f },
                { "Settings.Controls.setStickLookSensitivity",  "scale",  1.0f },
                { "Settings.Controls.setMouseLookSensitivity",  "scale",  1.0f },
                // A mask of 0 sees nothing: a fresh query node sees every channel.
                { "Physics.Query.raycast",        "maxDistance", 1000.0f },
                { "Physics.Query.raycast",        "layerMask", 65535.0f },
                { "Physics.Query.sphereCast",     "layerMask", 65535.0f },
                { "Physics.Query.overlapSphere",  "layerMask", 65535.0f },
                { "Physics.Query.boxCast",        "layerMask", 65535.0f },
                { "Physics.Query.capsuleCast",    "layerMask", 65535.0f },
                { "Physics.Query.overlapBox",     "layerMask", 65535.0f },
                { "Physics.Query.overlapCapsule", "layerMask", 65535.0f },
                { "Physics.Query.raycastAll",     "layerMask", 65535.0f },
                { "World.Entity.setParent", "keepWorld", 1.0f },   // a Bool: ticked
                { "Rendering.Effects.ParticleEmitter.setRateScale",     "scale", 1.0f },
                { "Rendering.Effects.ParticleEmitter.setSpeedScale",    "scale", 1.0f },
                { "Rendering.Effects.ParticleEmitter.setSizeScale",     "scale", 1.0f },
                { "Rendering.Effects.ParticleEmitter.setLifetimeScale", "scale", 1.0f },
            };
            for (auto& fn : t)
                for (const Def& d : kDefs)
                    if (std::strcmp(fn.id, d.fn) == 0)
                        for (auto& p : fn.params)
                            if (std::strcmp(p.name, d.param) == 0) p.def = d.v;
        }

        // ── Second post-pass: the Target pin defaults to the caller ──────────
        // A character's own graph called Jump on itself and still had to wire Get
        // Owning Entity into the Entity pin — for Jump, and again for Move, and
        // again for every read of its own speed. The pin is now optional: left at
        // 0 it means "the entity of the class that made this call".
        //
        // Zero is the right sentinel and needs no new one. HorizonWorld's
        // constructor creates the world root as its very FIRST entity, so in a
        // fresh entt registry the root is index 0 version 0 — the raw value 0.
        // createEntity() therefore never hands 0 to anything, destroyEntity()
        // already knows it as isBuiltin() and refuses to delete it, and the
        // scripting surface already uses 0 as "no entity" in both directions:
        // findByName, spawn, spawnClass, instance, self and owned all return it
        // on failure.
        //
        // Not claimed: that the root is component-free. A scene FILE can put a
        // transform or a character on it — applyComponents does not exclude the
        // root, and migrateLegacyRootEnvironment exists because shipped scenes
        // once did. What is claimed is only that no gameplay entity is ever
        // numbered 0, which is what makes the substitution unambiguous.
        //
        // ONE rule, applied here rather than row by row: a leading parameter
        // named "entity" is the thing the row acts on. Writing it into each of
        // the sixty-odd rows by hand is how it would end up true for Jump and
        // forgotten for Set Max Speed, and the whole value of the convention is
        // that an author never has to ask which nodes have it.
        static constexpr const char* kNoSelfDefault[] = {
            // A validity question must not answer about a different entity than
            // the one asked about. "Is Entity Valid" of a lookup that failed has
            // to stay false, or the check it exists for is worthless.
            "World.Entity.isValid",
            // Deleting the caller because a Find By Name missed is the one
            // mistake with no way back. Destroy Self stays explicit: wire Get
            // Owning Entity and mean it.
            "World.Entity.destroy",
        };
        for (auto& fn : t)
        {
            if (fn.params.empty() || std::strcmp(fn.params[0].name, "entity") != 0) continue;
            bool excluded = false;
            for (const char* id : kNoSelfDefault)
                if (std::strcmp(fn.id, id) == 0) { excluded = true; break; }
            if (excluded) continue;

            fn.params[0].selfDefault = true;
            // Wrapping the thunk instead of touching the row's lambda keeps the
            // free C++ functions honest: locomotion::jump(c, 0) still means the
            // root entity, which is what a direct C++ caller (and the planned
            // cppCall codegen) reads it as. The substitution belongs to the
            // SCRIPTING surface, so it lives on the scripting surface's edge —
            // and there is exactly one, since both applications and both text
            // languages dispatch through ApiFn::invoke. Generated C++ calling
            // the function directly asks entityOrSelf itself.
            fn.invoke = [inner = std::move(fn.invoke), id = fn.id]
                        (Ctx& c, const VV& a) -> VV
            {
                if (a.empty() || a[0].i != 0) return inner(c, a);
                const Entity me = entityOrSelf(c, 0u, id);
                if (me == 0u) return inner(c, a);
                VV withSelf = a;
                withSelf[0] = Value::ofInt(static_cast<int>(me));
                return inner(c, withSelf);
            };
        }

        // ── The public API's rows: their add-menu group is their module path ─
        // "Rendering » DLSS » Upscaling" (» is the font's menu path separator; Design B: the path is the menu's
        // filter and the tooltip's provenance, never a node of its own).
        {
            static std::deque<std::string> s_paths;   // stable c_str()s for ApiFn::category
            for (auto& fn : t)
            {
                if (!isEngineApiId(fn.id)) continue;
                const std::string id = fn.id;
                std::string path = id.substr(0, id.rfind('.'));
                for (size_t at = path.find('.'); at != std::string::npos; at = path.find('.', at))
                    path.replace(at, 1, " \xc2\xbb ");
                s_paths.push_back(std::move(path));
                fn.category = s_paths.back().c_str();
            }
        }

        // ── The public API's rows run inside the caller's context ───────────
        // Engine:: functions take no Ctx (Engine/Context.h); the dispatch every
        // language goes through (ApiFn::invoke) opens the scope they read it
        // from. After the self-default wrap above, so the scope covers it too.
        for (auto& fn : t)
        {
            if (!isEngineApiId(fn.id)) continue;
            fn.invoke = [inner = std::move(fn.invoke)](Ctx& c, const VV& a) -> VV
            {
                ::Engine::detail::CallerScope scope(c);
                return inner(c, a);
            };
        }

        // ── Third post-pass: the Widget pin of every UI.Widget row ───────────
        // The same courtesy for the same reason: unwired, the Widget pin means
        // the widget whose graph runs ("Play Animation" with nothing wired but
        // the clip it picked). Every row whose first pin is a Widget, Destroy and
        // Hide included (owner, backlog 2026-12-02): a widget closing itself is
        // the common case, and a graph outside any widget still gets nothing.
        // UNWIRED only (leader, backlog B): the interpreter and generated C++ mark
        // such a value (HorizonCode::kUnwiredSelf). A wired 0 (an unset variable)
        // is no widget: the row warns and does nothing, so Destroy or Hide of an
        // empty variable can never hit the caller. Lua and Python have no unwired
        // pin; their 0 is no widget too.
        for (auto& fn : t)
        {
            const bool wanted = std::strncmp(fn.id, "UI.Widget.", 10) == 0 && !fn.params.empty() &&
                                fn.params[0].handle && std::strcmp(fn.params[0].handle, "Widget") == 0;
            if (!wanted) continue;

            fn.params[0].selfDefault = true;
            // Wrapped at the scripting edge, like the entity pass: the free C++
            // widget::playAnimation(c, 0, …) still means widget 0, which is what
            // a direct caller and the planned cppCall codegen read it as.
            fn.invoke = [inner = std::move(fn.invoke), id = fn.id]
                        (Ctx& c, const VV& a) -> VV
            {
                if (a.empty() || a[0].ref != 0u) return inner(c, a);
                // Wired and empty: widget 0 is no widget, so the row finds nothing
                // to act on and answers its neutral value (what generated C++ gets).
                if (a[0].typeName != HorizonCode::kUnwiredSelf)
                {
                    widgetOrNone(c, 0u, id);
                    return inner(c, a);
                }
                const uint32_t me = widgetOrSelf(c, 0u, id);
                if (me == 0u) return inner(c, a);
                VV withSelf = a;
                withSelf[0] = Value::ofRef(me);
                return inner(c, withSelf);
            };
        }

        // ── Fourth post-pass: how generated C++ calls each row (CppForm) ─────
        // Ctx unless named here. A wrong entry is not a silent mistake:
        // test_engine_api_direct.cpp calls every row in the form named here, so
        // it stops compiling.
        // `invoke` does more than forward, so a direct call would need a second
        // marshalling written somewhere else — exactly what this table exists to
        // prevent. These stay on hc::callApi:
        static constexpr const char* kThunkRows[] = {
            // Results are parallel arrays the thunk builds from a vector of structs.
            "Physics.Query.raycastAll",
            // Every argument after `function` is forwarded as the call's own.
            "Net.Rpc.callServer", "Net.Rpc.callClient", "Net.Rpc.callAllClients",
            // A Struct field travels as a Value (its pin is typed); C++ reads and
            // writes the save file's own JSON text of it.
            "Storage.SaveGame.setStruct", "Storage.SaveGame.structValue",
            // The struct Settings.Display.DisplayResolution travels as a Value; the
            // C++ signature takes Engine::Settings::Display::DisplayResolution.
            "Settings.Display.setResolution", "Settings.Display.resolution",
            "Settings.Display.availableResolutions",
            // C++ answers List<AudioBus>; the pin is the names.
            "Settings.Audio.buses",
            // C++ answers an Engine::Json; the pin is its text.
            "Scripting.HorizonCode.variable",
            // The AudioBus handle is a class: its constructor and members.
            "Audio.AudioBus.AudioBus", "Audio.AudioBus.name", "Audio.AudioBus.isValid",
            // Lists of handles and asset references, and the built-in struct
            // World.Streaming.StreamingCell: C++ answers typed values, the pins carry
            // ids, paths and a Value.
            "World.Level.loadedZones", "World.Level.available", "World.Level.Zone.level",
            "World.Streaming.cellAt", "World.Streaming.isLoaded", "Content.Assets.load",
            "Net.Session.lanSessions",
        };
        auto named = [](const char* id, const auto& list)
        {
            for (const char* n : list)
                if (std::strcmp(id, n) == 0) return true;
            return false;
        };
        for (auto& fn : t)
        {
            if (named(fn.id, kThunkRows))                     fn.cppForm = CppForm::Thunk;
            // The public API (Engine::…) never takes a Ctx: it reads the caller's
            // through Engine's ambient context, so every one of its rows is Free.
            else if (isEngineApiId(fn.id))                    fn.cppForm = CppForm::Free;
        }

        return t;
    }();
    return table;
}

Entity entityOrSelf(Ctx& c, Entity e, const char* row)
{
    if (e != 0u) return e;
    const Entity me = entity::self(c);
    if (me == 0u)
    {
        // No caller to stand in: a text script (Lua and Python have
        // no instance at all), or a class not bound to an entity.
        // Loud, because the alternative is the engine's most
        // expensive failure mode — a call that does nothing and says
        // nothing. Throttled per row, since a Tick would repeat it
        // sixty times a second.
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "%s: Entity is empty and there is no calling object to "
                        "stand in for it - wire an entity into the pin",
                        row);
    }
    return me;
}

uint32_t widgetOrNone(Ctx&, uint32_t widget, const char* row)
{
    if (widget == 0u)
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "%s: the Widget wired into the pin is empty (an unset variable?) - "
                        "nothing done", row);
    return widget;
}

uint32_t widgetOrSelf(Ctx& c, uint32_t widget, const char* row)
{
    if (widget != 0u || !c.world || !c.self) return widget;
    const int me = ScriptApi::widgetOfScript(*c.world, c.self);
    if (me == 0)
    {
        HE_LOG_THROTTLE(Script, Warning, 5.0,
                        "%s: Widget is empty and the caller is not a widget - "
                        "wire a widget into the pin", row);
        return 0u;
    }
    return static_cast<uint32_t>(me);
}

bool isEngineApiId(std::string_view id)
{
    // Old ids start with a lower-case group ("settings.setUpscaler"); the public
    // API's are its C++ path ("Rendering.DLSS.Upscaling.setMode").
    return !id.empty() && id[0] >= 'A' && id[0] <= 'Z';
}

std::string replacementHint(std::string_view oldId)
{
    struct Rename { const char* old; const char* now; };
    static constexpr Rename kRenames[] = {
#include "EngineApiRenames.inc"
    };
    for (const Rename& r : kRenames)
        if (oldId == r.old)
            return *r.now ? std::string("now ") + r.now : std::string("removed without replacement");
    return {};
}

const std::vector<EngineHandle>& engineHandles()
{
    static const std::vector<EngineHandle> k = {
        { "Entity", "World.Entity", { "World.Transform", "World.Water", "Rendering.Material",
                                      "Physics.Body", "Physics.Joint", "Animation.Animator", "Animation.Sequence",
                                      "Gameplay.Movement", "Gameplay.Locomotion", "Gameplay.Navigation",
                                      "UI.Hud", "Net.Replication:net", "Net.Rpc:net", "Net.AntiCheat:net" },
          // The save state of an entity is the save's (Storage.md "Handles").
          { { "Storage.SaveGame.saveEntityState", "saveState" },
            { "Storage.SaveGame.applyEntityState", "applySavedState" },
            { "Storage.SaveGame.hasEntityState", "hasSavedState" } },
          // World.md "Handles": the entity's own water reads, and the lake calls
          // on a lake spline named for the lake (both stay in water() too).
          { { "World.Water.submergedShare", "", "submergedShare" },
            { "World.Water.buoyancy", "", "buoyancy" },
            { "World.Water.setLakeLevel", "lake", "setLevel" },
            { "World.Water.reshapeLake", "lake", "reshape" },
            { "World.Water.digLake", "lake", "dig" },
            { "World.Water.removeLake", "lake", "remove" },
            { "World.Water.lakeBody", "lake", "body" } } },
        { "CameraShake", "Rendering.Camera.CameraShake", {} },
        { "ParticleEmitter", "Rendering.Effects.ParticleEmitter", {} },
        { "Timer", "Core.Timer", {} },
        { "Sound", "Audio.Playback.Sound", {} },
        { "Zone", "World.Level.Zone", {} },
        { "StreamingPin", "World.Streaming.StreamingPin", {} },
        // The body is the second argument of these two (terrain first).
        { "WaterBody", "World.Water.WaterBody", {}, {},
          { { "World.Water.wetCellCount", "", "wetCellCount", 1 },
            { "World.Water.lakeSpline", "", "spline", 1 } } },
        // Object references (Ref pins), not entities: a player and the character it
        // possesses (Gameplay.md). controllerOf is the character's accessor.
        { "Player", "Gameplay.Player", {},
          // The roster's functions on the player (Net.md "Handles").
          { { "Net.Session.playerName", "name" }, { "Net.Session.ping", "ping" }, { "Net.Session.kick", "kick" },
            // …and the anti-cheat's.
            { "Net.AntiCheat.report", "report" }, { "Net.AntiCheat.setPlayerLabel", "setLabel" },
            { "Net.AntiCheat.playerScore", "score" } } },
        { "PlayerCharacter", "Gameplay.PlayerCharacter", {} },
        // A live widget (a Ref, like the players) and one element in it (UI.md).
        { "Widget", "UI.Widget", {} },
        { "WidgetElement", "UI.WidgetElement", {} },
        // A started HTTP request and a row of the LAN list (Net.md).
        { "HttpRequest", "Net.Http.HttpRequest", {} },
        { "LanSession", "Net.Session.LanSession", {} },
        // An anti-cheat report (onCheatDetected), a file watch, a database
        // connection and the active save document (Net.md, Storage.md).
        { "AntiCheatReport", "Net.AntiCheat.AntiCheatReport", {} },
        { "FileWatch", "Storage.FileSystem.FileWatch", {} },
        { "Connection", "Storage.Database.Connection", {} },
        { "Save", "Storage.SaveGame.Save", {} },
        // A window (Platform.md): Window.main() and open() hand it out.
        { "Window", "Platform.Window.Window", {} },
        // Any HorizonCode object (Scripting.md, answer 100): a Ref like the
        // players and widgets. Its variables are Scripting.HorizonCode's.
        { "Object", "Scripting.Object", {},
          { { "Scripting.HorizonCode.variable", "variable" },
            { "Scripting.HorizonCode.watchVariable", "watchVariable" },
            { "Scripting.HorizonCode.unwatchVariable", "unwatchVariable" } } },
    };
    return k;
}

HandleRole handleRoleOf(const ApiFn& fn)
{
    HandleRole r;
    if (!isEngineApiId(fn.id) || fn.params.empty() || !fn.params[0].handle || !*fn.params[0].handle)
        return r;
    for (const EngineHandle& h : engineHandles())
        if (std::string_view(h.name) == fn.params[0].handle) r.handle = &h;
    if (!r.handle) return r;
    const std::string_view id = fn.id;
    const std::string_view path = id.substr(0, id.rfind('.'));
    const bool accessor = fn.results.size() == 1 && fn.results[0].handle && *fn.results[0].handle;
    // A view's row stays in the view even when it answers a handle
    // (terrain.water().bodyAt(p) is a WaterBody, not an accessor of the terrain).
    const std::string_view rowName = id.substr(id.rfind('.') + 1);
    for (const EngineHandleMember& m : r.handle->members)
        if (id == m.rowId) { r.form = HandleForm::Method; r.name = m.name; return r; }
    if (path == r.handle->ownPath)
    {
        r.form = HandleForm::Method;
        r.name = rowName;
    }
    else
    {
        for (const char* v : r.handle->views)
        {
            // "Path" or "Path:member"; the member defaults to the submodule's name.
            const std::string_view entry = v;
            const size_t colon = entry.find(':');
            if (path != entry.substr(0, colon)) continue;
            r.form = HandleForm::View;
            if (colon != std::string_view::npos) r.name = entry.substr(colon + 1);
            else
            {
                r.name = path.substr(path.rfind('.') + 1);
                r.name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(r.name[0])));
            }
        }
        if (r.form == HandleForm::None && accessor) { r.form = HandleForm::Method; r.name = rowName; }
    }
    return r;
}

bool groupAllowed(std::string_view apiId, const std::vector<const char*>& allowed)
{
    if (allowed.empty()) return true;
    // A group is a leading run of whole segments: "entity", or "Core.Math" for a
    // public submodule. Whole segments, not a prefix — "entityfoo.bar" must not
    // pass as "entity".
    for (const char* g : allowed)
    {
        if (!g) continue;
        const std::string_view gv = g;
        if (apiId.substr(0, gv.size()) == gv && (apiId.size() == gv.size() || apiId[gv.size()] == '.'))
            return true;
    }
    return false;
}

bool designTimeAllows(const std::string& apiId)
{
    if (apiId == "UI.Widget.isDesignTime" || apiId == "UI.Widget.child") return true;
    // Groups whose pure rows compute from their arguments alone (datetime: and
    // the clock). Exec rows stay out even here — random's are exec because
    // they turn the process-wide generator, which is a side effect too.
    static const std::vector<const char*> kPureGroups = { "Core.Math", "Core.String", "Core.Json", "Core.DateTime" };
    if (!groupAllowed(apiId, kPureGroups)) return false;
    const ApiFn* fn = find(apiId);
    return fn && !fn->isExec;
}

std::function<std::vector<Value>(uint32_t, const std::string&, const std::vector<Value>&)>
designTimeCallApi(WidgetManager* widgets, std::vector<std::string>* refused)
{
    return [widgets, refused](uint32_t self, const std::string& apiId,
                              const std::vector<Value>& args) -> std::vector<Value>
    {
        if (!designTimeAllows(apiId))
        {
            if (refused && std::find(refused->begin(), refused->end(), apiId) == refused->end())
                refused->push_back(apiId);
            return {};
        }
        // Get Child Widget: the world has no widgets at design time, the
        // throwaway manager does — the one the page and its embeds live in.
        if (apiId == "UI.Widget.child")
        {
            int id = args.empty() ? 0 : (int)args[0].ref;
            // An unwired Widget pin means the caller's own widget — the same
            // courtesy the registry's thunk extends (selfDefault), which needs
            // a world and therefore cannot run here.
            if (id == 0 && widgets) id = widgets->widgetIdForScript(self);
            const std::string name = args.size() > 1 ? args[1].s : std::string{};
            return { Value::ofRef(widgets ? widgets->childInstance(id, name) : 0u) };
        }
        Ctx c;
        c.self       = self;
        c.designTime = true;
        const ApiFn* fn = find(apiId);
        return fn ? fn->invoke(c, args) : std::vector<Value>{};
    };
}

const ApiFn* find(const std::string& id)
{
    // Every script call (Lua, Python, the HorizonCode interpreter) and every
    // codegen validation pass lands here, so this must not be a linear walk over
    // ~140 rows. The index is built once from registry(), whose vector lives for
    // the process and never reallocates after construction — so the ApiFn* stay
    // valid, and string_view keys can borrow the rows' string-literal ids instead
    // of copying them. Function-local static ⇒ the build is thread-safe, which it
    // needs to be: codegen runs on a worker thread while scripts run on the main one.
    // Duplicate ids (should not exist) resolve to the first row, as the scan did.
    static const std::unordered_map<std::string_view, const ApiFn*> index = []
    {
        const std::vector<ApiFn>& table = registry();
        std::unordered_map<std::string_view, const ApiFn*> m;
        m.reserve(table.size());
        for (const ApiFn& fn : table) m.emplace(fn.id, &fn);
        return m;
    }();

    const auto it = index.find(std::string_view(id));
    return it == index.end() ? nullptr : it->second;
}

} // namespace HE::impl
