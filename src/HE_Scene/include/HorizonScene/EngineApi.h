#pragma once
#include <HorizonCode/HorizonCode.h>          // HorizonCode::Value, PinType
#include <HorizonCode/HorizonCodeRuntime.h>   // Ctx::runtime (who is calling)
#include <Types/UUID.h>                       // HE::UUID (content::*Id asset handles)
#include <Project/QualitySettings.h>            // settings::Host carries the project's graphics + shadows
#include <Types/Enums.h>                      // HE::WindowMode (settings::Values)
#include <Engine/World/EnvironmentFields.h>     // HE_ENV_FIELDS_* (env::get/set per field)
#include <glm/glm.hpp>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class HorizonWorld;
class PhysicsWorld;
class ContentManager;
class AudioEngine;
class EntityHost;
class NetGameSession;
class WidgetManager;
namespace HE::AntiCheat { class AntiCheatHost; }
namespace HE { class CellRuntime; }
struct DebugLine;      // HE_Core DebugDraw.h (renderer debug-line vertex pair)
struct HeSaveServices;    // HorizonGameServices.h (global scope, C ABI)
struct HePhysicsServices; //   "
struct HeInputServices;   //   "
struct HeContentServices; //   "
struct HeAntiCheatServices; // "
struct HeNetServices;     //   "
struct HeHcServices;      //   "

// ── HE::api ──────────────────────────────────────────────────────────────────
// The single, engine-wide C++ gameplay API. Every scripting frontend reaches the
// engine through THIS surface — Lua, Python, the HorizonCode interpreter, and the
// future HorizonCode→C++ codegen — described once in a machine-readable registry
// (see the bottom of this header). One row per function feeds all consumers, so
// "completing HorizonCode" is filling the registry, not growing an enum + switch.
// See docs/horizoncode-cpp-codegen-plan.md and docs/horizoncode-completion-plan.md.
//
// Design shape (the constraint every entry obeys, so the same signature binds a
// std::function thunk in the interpreter AND a direct call in generated C++):
//   • free functions over an explicit Ctx — no hidden globals;
//   • plain value/handle types on the boundary — no engine internals, no
//     std::function, so both frontends bind the same signature;
//   • a fixed side-effect classification (isExec) per function.
//
// Tolerance: any Ctx handle may be null — getters then return neutral defaults and
// setters/actions are no-ops (matching the old ScriptApi's forgiving contract).
//
// NB: HorizonCode has no Vec3 pin type yet, so a vec3 (position/rotation/scale,
// ray hit point/normal) is carried on the wire in a Color value's xyz (w unused).
// A dedicated Vec3 pin can replace this later without touching the C++ signatures.
namespace HE::api {

using Value   = HorizonCode::Value;
using PinType = HorizonCode::PinType;
using Entity  = uint32_t;   // raw entt handle, as scripts see it (self.entityId)

// The host handles every call needs; bundle them once instead of threading three
// pointers through every signature. Any may be null (see the tolerance note).
struct Ctx
{
    HorizonWorld*   world   = nullptr;
    PhysicsWorld*   physics = nullptr;
    ContentManager* content = nullptr;
    AudioEngine*    audio   = nullptr;
    // WHO is calling. `self` is the HorizonCode instance whose graph made this
    // call (0 outside HorizonCode — Lua, Python and native game logic have no
    // instance), and `runtime` is where that id can be looked up.
    //
    // Everything else in this struct is a world-level service; these two are the
    // caller's identity, and they exist because "which entity am I on?" cannot be
    // answered from world state alone. Both null/0 is an ordinary state, not an
    // error: the affected rows then return their neutral default like every
    // other null-Ctx call.
    HorizonCode::Runtime* runtime = nullptr;
    uint32_t              self    = 0;
    // Which HorizonCode CLASS instance sits on a given entity. The runtime
    // alone cannot answer that: several instances may own the same entity (a
    // character's class and its animator's sync graph both do), so a reverse
    // lookup there would be ambiguous by construction. EntityHost holds the one
    // that means "the class on this entity", so that is who gets asked.
    // Null outside a play session — the affected row then returns 0, like every
    // other null-Ctx call.
    EntityHost*           entities = nullptr;
    // What "quit" means to the host. A callback rather than a handle because
    // HE_Scene has no Application to call, and because the answer differs per
    // host: the packaged game closes its window, the editor stops PIE. Unset is
    // an ordinary state, like every null handle above — app::quit then says so
    // and does nothing.
    std::function<void()> requestQuit;
    // How the host makes an OBJECT of a HorizonCode class — the same service the
    // built-in Create Object / Destroy Object nodes go through
    // (HorizonCode::Runtime::Services), so the text languages reach exactly what
    // a graph reaches. A callback rather than a handle for requestQuit's reason
    // (HE_Scene has no Application to ask) and, more importantly, because the
    // host does MORE than EntityHost::spawn: it resolves the class's engine base
    // (a class deriving from an Entity class is one), sends only Entity classes
    // through EntityHost, and registers a PlayerCharacter with the PlayerHost —
    // the only point at which the PlayerHost can learn a character exists, and
    // without it a project with no controller loses its input. Reaching past
    // this callback into EntityHost would skip all three.
    //
    // position/rotationEuler are 3 floats each, or nullptr for "place it as the
    // class authored it". A zero vector is NOT the same thing — that distinction
    // is what keeps every graph with an unwired Location pin spawning where it
    // always did (see HorizonCode::Context::createObject). Rotation is Euler
    // DEGREES.
    //
    // Unset is an ordinary state, like requestQuit above: entity::spawnClass
    // then logs and returns 0.
    //
    // New members still go at the END: the two applications build their Ctx by
    // positional aggregate init. The script frontends no longer do — they assign
    // member by member through one apiCtx() builder each, which is what stopped
    // them shipping a Ctx with half its fields defaulted (eleven audio rows and
    // every runtime row were silently dead from Lua and Python because five call
    // sites each filled in the first three members and left the rest).
    std::function<uint32_t(const std::string& classPath, const float* position,
                           const float* rotationEuler)> createObject;
    std::function<void(uint32_t objectId)> destroyObject;

    // The host's WINDOW, as the three things a script may do to it, plus one for
    // the frame. Callbacks for the same reason requestQuit is one: HE_Scene
    // cannot reach an HE::Application, and the answer differs per host (a
    // packaged app owns its window outright; the editor must not let a previewed
    // graph resize the editor). Unset = the row logs once and does nothing, like
    // every other unbound service here.
    std::function<void(const std::string&)>   setWindowTitle;
    std::function<void(uint32_t, uint32_t)>   setWindowSize;
    std::function<glm::vec2()>                windowSize;
    // Draw one more frame. An event-driven application (docs/he-apps-plan.md A2)
    // sleeps until something happens, and a script changing a widget is exactly
    // the kind of "something" that carries no OS event with it.
    std::function<void()> requestRedraw;
    // The tray icon (docs/he-apps-plan.md A7). Callbacks like the window rows
    // above, and unbound in the editor for the same reason: a previewed graph
    // must not put an icon in the menu bar of the machine somebody is working on.
    std::function<void(const std::string& tooltip)>                 showTray;
    std::function<void()>                                           hideTray;
    std::function<void(const std::string& id, const std::string&)>  addTrayItem;
    std::function<void()>                                           clearTrayMenu;
    // Starting with the machine. Bound where the application knows its own name
    // and where its executable is, which is the host and nowhere else.
    std::function<bool(bool enabled)>                               setAutostart;
    std::function<bool()>                                           autostart;
    // The menu bar. One callback per operation rather than a shared "apply this
    // whole menu" so a graph can build it row by row, which is how a graph
    // builds anything.
    std::function<void(const std::string& id, const std::string& label)>       addMenu;
    std::function<void(const std::string& menuId, const std::string& id,
                       const std::string& label,
                       const std::string& shortcut)>                           addMenuItem;
    std::function<void(const std::string& menuId)>                             addMenuSeparator;
    std::function<void()>                                                      clearMenuBar;
    // A notification in the system's own notification centre. Bound in the host
    // because every platform answers it somewhere else — and unbound in the
    // editor, for the reason the tray is: a previewed graph must not put a
    // banner on the screen of somebody who is working.
    std::function<bool(const std::string& title, const std::string& body)>     notify;
    std::function<bool()>                                                      notifyAvailable;
    // The other two buttons on a window's own title bar (plan F3). Close was
    // requestQuit from the start; these are the ones the bar had nothing to
    // call, which is why a borderless window could be shipped with three
    // buttons of which two did nothing.
    //
    // Maximised is a BOOL and not two rows, because that is what a button on a
    // title bar toggles — and it is asked of the platform rather than
    // remembered, since somebody can maximise a window by double-clicking its
    // bar without any of this being told.
    std::function<void()>     minimizeWindow;
    std::function<void(bool)> setWindowMaximized;
    std::function<bool()>     windowMaximized;
    // What a menu row can do right now, and what it says (AppMenu.h). Four
    // callbacks rather than a wider addMenuItem: a graph drawn before this
    // existed keeps its four pins, and these are the two things that change
    // WHILE the application runs — Paste greys out when the clipboard empties,
    // and a view option ticks when the view changes.
    std::function<void(const std::string& id, bool)> setMenuItemEnabled;
    std::function<void(const std::string& id, bool)> setMenuItemChecked;
    std::function<bool(const std::string& id)>       menuItemEnabled;
    std::function<bool(const std::string& id)>       menuItemChecked;
    // ── A SECOND window (A5, docs/he-apps-plan.md §13.3) ────────────────────
    // Separate rows from the four above rather than a window id added to them:
    // pin indices are what a saved graph holds on to, so a widened setWindowSize
    // would rewire every call anybody had already drawn. The four above keep
    // meaning the MAIN window, always.
    //
    // openWindow answers 0 when it refused — no host, or a renderer with no
    // second-window path (Capabilities::supportsSecondaryWindows). Unbound in
    // the editor, like the tray and the menu bar and for the same reason: a
    // previewed graph must not open windows on the screen of somebody working.
    std::function<uint32_t(const std::string& title, uint32_t w, uint32_t h)> openWindow;
    std::function<void(uint32_t id)>                                closeWindow;
    std::function<void(uint32_t id, const std::string& title)>      setWindowTitleOf;
    std::function<void(uint32_t id, uint32_t w, uint32_t h)>        setWindowSizeOf;
    // Logical points; (0,0) for a window that is gone (Platform.Window.Window.size).
    std::function<glm::vec2(uint32_t id)>                           windowSizeOf;
    // The anti-cheat's event/response side (docs/anti-cheat-plan.md §5): the
    // `anticheat` rows read and write through it. Null is anti-cheat OFF —
    // every reader answers its neutral default, `check` says "passes" (the one
    // row whose neutral answer is true: an engine that cannot check must not
    // block the game), every other exec row is a no-op. Bound per session by
    // the two applications and by ScriptContext::HostServices for Lua/Python.
    HE::AntiCheat::AntiCheatHost* antiCheat = nullptr;
    // The gameplay session (docs/gameplay-replication-plan.md §5.7): the `net`
    // rows read and write through it. Null is SINGLE PLAYER — which is not an
    // error state but the ordinary one, and the rows say so: isAuthority is
    // true (in a game with no network, you are the authority), the player list
    // holds you alone, and every call that would reach a peer is a no-op.
    // Bound per session by the two applications, like antiCheat above.
    //
    // Nothing reads it yet: the rows are step 5. It sits here now so the
    // applications' aggregate init stops changing shape once they do.
    NetGameSession* net = nullptr;
    // The widget designer running a PreConstruct to show what it does
    // (docs/widget-pre-construct-design.md §5). Only designTimeCallApi below
    // builds a Ctx with it set; the game, PIE and every script frontend leave
    // it false. What `UI.Widget.isDesignTime` answers.
    bool designTime = false;
};

// ── Entities: identity / lifecycle / query ───────────────────────────────────
namespace entity {
    std::string getName(Ctx&, Entity e);                              // "" if invalid
    Entity      spawn(Ctx&, Entity parent, const std::string& name);  // 0 on failure
    void        destroy(Ctx&, Entity e);
    float       distance(Ctx&, Entity a, Entity b);                   // -1 if either invalid
    Entity      findByName(Ctx&, const std::string& name);            // first match, 0 if none
    bool        exists(Ctx&, Entity e);
    // An entity's tags (TagComponent): exact, case-sensitive names, kept sorted.
    // add of a present tag and remove of a missing one do nothing; an invalid
    // entity has none.
    bool        hasTag(Ctx&, Entity e, const std::string& tag);
    void        addTag(Ctx&, Entity e, const std::string& tag);
    void        removeTag(Ctx&, Entity e, const std::string& tag);
    std::vector<std::string> tags(Ctx&, Entity e);
    // ── Spawning a CLASS: the furnished entity ───────────────────────────────
    // spawn() above makes a BARE entity — a name and a transform, nothing else.
    // These make what a game actually spawns: a projectile that arrives with
    // its mesh, its collider, its rigid body and its logic already running,
    // because an author furnished the class in the editor. They instantiate a
    // HorizonCode class through the host's Create Object service
    // (Ctx::createObject — see there for why it is not EntityHost directly).
    // Components, placement, physics and the logic binding all happen BEFORE
    // the class's Construct and BeginPlay run; EntityHost::spawn documents why
    // that order is not negotiable.
    //
    // They return the ENTITY, because that is what every other row here takes:
    // a spawn can be moved, pushed and read in the next statement. The way back
    // to the HorizonCode OBJECT — for Call Function, Bind Event or a Cast — is
    // entity.instance.
    //
    // SPACE: x/y/z is where the entity ends up, full stop. Both hosts spawn a
    // class UNPARENTED, so the pose written into its transform is a world pose
    // and there is no parent for "local" to be relative to. (The rule the rest
    // of this API obeys — a position paired with an ENTITY is local unless the
    // name says World — is about entities that already sit somewhere in a
    // hierarchy. A spawn does not yet.) Rotation is Euler DEGREES.
    // spawnClass leaves the rotation the class authored, spawnClassRotated
    // states both — which is also why there are two functions rather than one
    // with optional arguments: "as authored" and "zero degrees" are different
    // requests, and a defaulted 0,0,0 could not tell them apart.
    //
    // 0 = nothing spawned, and every way of getting there is logged: no host
    // service bound, an unknown class, or a class that is not an Entity class
    // (a plain Object has no entity to hand back — Create Object is the node
    // for those, and one created that way here is destroyed again rather than
    // left alive with nothing able to name it).
    Entity spawnClass(Ctx&, const std::string& classPath, float x, float y, float z);
    Entity spawnClassRotated(Ctx&, const std::string& classPath,
                             float x, float y, float z,
                             float rx, float ry, float rz);
    // Destroy a spawned OBJECT by its reference: the class instance, the entity
    // under it and that entity's physics bodies (the host's destroyObject owns
    // that teardown — see EditorApplication/GameApplication). The built-in
    // Destroy Object node calls the same service; this row is how Lua, Python
    // and generated C++ reach it.
    //
    // entity.destroy is the other half of the pair and NOT a synonym: it takes
    // an entity and removes it, after which EntityHost reaps the orphaned
    // instance on its next tick. Destroying the object is the direct route when
    // a reference is what you are holding.
    void destroyObject(Ctx&, uint32_t objectRef);
    // Deliberately NOT here: a general entity.addComponent. It reads like the
    // obvious companion to spawn(), and the game-readiness audit asks for it, so
    // this says why it is absent rather than overlooked. It needs two things
    // this API has no place for yet: a component TYPE registry (name → emplace,
    // for every component type the engine has), and a per-type way to hand over
    // parameters — a mesh component needs its asset, a rigid body its mass and
    // motion type, a light its colour and range. That is a project of its own,
    // with the component reflection the editor's Details panel already wants.
    // Meanwhile the case it would serve ("spawn a projectile that has a mesh
    // and a body") is what spawnClass covers, from a class an author furnished
    // once instead of a call site assembling it piece by piece every time.
    // ── which entity a HorizonCode object sits on ────────────────────────────
    // An Entity-class instance is BOUND to a scene entity by EntityHost; these
    // are how a graph gets from itself (or from another object reference) to
    // that entity, which is what every transform/physics/material call takes.
    // 0 = this object owns no entity (a plain Object, a widget, a level script).
    Entity      self(Ctx&);                     // the calling instance's entity
    Entity      owned(Ctx&, uint32_t objectRef);// another object's entity
    // The HorizonCode class instance sitting on `e` (0 when there is none) —
    // the inverse of `owned`. This is what turns "Get Owning Entity" into
    // something a Cast can take: Cast works on object references, and an entity
    // is not one until you ask which object is on it.
    uint32_t    instance(Ctx&, Entity e);
    // The class instance on the CALLER's own entity — `instance(self())` in one
    // step, and the one a sync graph almost always wants: it animates a
    // character and needs that character's class to read anything the author
    // put on it. Cast takes what this returns.
    uint32_t    selfObject(Ctx&);
    // Per-entity visibility: flips every renderable component the entity carries
    // (mesh, skeletal mesh, light, particles, foliage). getVisible reads the
    // first renderable found (true when the entity has none).
    void        setVisible(Ctx&, Entity e, bool visible);
    bool        getVisible(Ctx&, Entity e);
    // ── Savegame state (SaveStateComponent + the ACTIVE save) ────────────────
    // saveState writes the component-flagged attributes under the entity's
    // stable UUID into the active save; applySavedState applies every attribute
    // PRESENT there back onto the instance (partial by design). Both require
    // play mode (PIE/packaged — the SceneSerializer owns edit-mode persistence),
    // an active save, and an enabled SaveStateComponent — anything missing
    // fails LOUD (log + false). hasSavedState only needs an active save.
    // Script state: the entity's HorizonCode class's Save Game variables
    // (Variable::saveGame) ride along under "vars" when saveScriptVars is on;
    // Lua/Python script state is not captured (see SaveStateComponent.h).
    bool saveState(Ctx&, Entity e);
    bool hasSavedState(Ctx&, Entity e);
    bool applySavedState(Ctx&, Entity e);
    // The same state without the save: what saveState would write (JSON text),
    // and the application of such a text, for an engine store that is not the
    // active save — the cells' CellState (CellState.h), which keeps an unloaded
    // cell's entities in memory. No play-mode or active-save gate and no log for
    // an entity without an enabled SaveStateComponent: stateOf answers "" and
    // applyState false, quietly, because a cell is full of such entities. Not
    // script rows. `parts` picks what applyState touches: the world half
    // (transform, visibility) can go on before an entity's body and its script
    // exist, the script half (Save Game variables) needs the class instance.
    enum : uint8_t { kStateWorld = 1, kStateScript = 2, kStateAll = 3 };
    std::string stateOf(Ctx&, Entity e);
    bool        applyState(Ctx&, Entity e, const std::string& text, uint8_t parts = kStateAll);
}

// ── Transform (Euler degrees for rotation) ───────────────────────────────────
namespace transform {
    glm::vec3 getPosition(Ctx&, Entity e);                    // default (0,0,0)
    // Sets the LOCAL position — the exact value getPosition reads back, and for
    // a child the offset inside its parent — and TELEPORTS an entity that has a
    // physics representation to the world position that local one puts it at.
    //
    // Both halves are needed: the physics step writes Jolt's pose back over
    // TransformComponent every frame, so a plain transform write on a body or a
    // character was undone within the same frame and looked like nothing
    // happened. Physics deals in world poses only, so the local→world conversion
    // happens on the way there — nothing else in this API asks the caller to
    // think about it. Velocity is kept; physics.setPositionAndReset is the call
    // that says otherwise.
    //
    // This is the ONE teleport: Engine::World::Transform::setPosition (every
    // language) routes through here rather than writing the transform, so
    // "set the position" means the same thing in every language.
    void      setPosition(Ctx&, Entity e, const glm::vec3& p);
    glm::vec3 getRotation(Ctx&, Entity e);                    // default (0,0,0)
    // Sets the LOCAL rotation and teleports a physics entity for the same reason
    // setPosition does — the step writes Jolt's orientation back too, so a turned
    // body used to snap back within the frame. The entity's own position and its
    // velocity are left as they are, and the Euler triple that comes back out of
    // getRotation is the one passed in.
    void      setRotation(Ctx&, Entity e, const glm::vec3& r);
    glm::vec3 getScale(Ctx&, Entity e);                       // default (1,1,1)
    void      setScale(Ctx&, Entity e, const glm::vec3& s);

    // The six above are LOCAL: what the entity's own transform holds, which for
    // a child is relative to its parent. These two are the world-space pair.
    //
    // For an entity with no parent the two answer the same thing, which is why
    // the distinction goes unnoticed until the first attached object: a weapon
    // parented to a hand, a chunk under a terrain, a character parented to a
    // moving platform. Asking getPosition there answers "where it sits inside
    // its parent", which is almost never the question a graph is asking.
    //
    // Composed by walking the parent chain at the moment of the call rather
    // than reading TransformComponent::worldMatrix — see TransformHierarchy.h
    // for why that cached matrix is not trustworthy from gameplay code.
    glm::vec3 getWorldPosition(Ctx&, Entity e);               // default (0,0,0)
    // Puts the entity AT `p`, whatever its parents do, and teleports a physics
    // entity there for the same reason setPosition does.
    //
    // One conversion per side, not a detour through setPosition: the transform
    // gets `p` with the parent's offset removed, physics gets `p` unchanged
    // (physics already speaks world). Converting to local and back through the
    // local setter would be the same value twice through a matrix and its
    // inverse — and this is the one call whose entire job is landing a parented
    // entity exactly where the caller said.
    void      setWorldPosition(Ctx&, Entity e, const glm::vec3& p);
}

// ── Physics (queries, forces, and the character-controller helpers) ──────────
// Everything here is a no-op / neutral default without a PhysicsWorld in the
// Ctx. WITH one, a call that cannot land (no body on that entity, wrong motion
// type) says so in the log rather than doing nothing quietly — see
// PhysicsWorld, which owns those rules.
namespace physics {
    struct RaycastHit {
        bool      hit = false;
        Entity    entity = 0;
        glm::vec3 point{0.0f};
        glm::vec3 normal{0.0f};
        float     distance = 0.0f;
        // Which collision channel the thing that was hit sits in — 0..15, an
        // index into the project's collision layers. Appended last, so a script
        // that never asked for it is unaffected.
        int       layer = 0;
    };
    RaycastHit raycast(Ctx&, const glm::vec3& origin, const glm::vec3& dir, float maxDist);
    // A sphere is what a ray is not: it has width, so it does not slip through
    // the corner the caller would have hit. Same hit shape as raycast, but it
    // ignores triggers — a sweep asks what would BLOCK it, and a trigger blocks
    // nothing.
    RaycastHit sphereCast(Ctx&, const glm::vec3& origin, const glm::vec3& dir,
                          float radius, float maxDist);
    // Every entity in range, in one call: the query an explosion and a melee
    // swing are both built from. Empty without physics.
    std::vector<Entity> overlapSphere(Ctx&, const glm::vec3& center, float radius);

    // ── The same three, restricted to a set of collision channels ────────────
    // `layerMask` is a BITFIELD, not a channel index: bit N means channel N may
    // be seen. 65535 is every channel and reproduces the three above exactly;
    // 0 sees nothing at all, which is a legal thing to ask for and a very easy
    // thing to write by accident.
    //
    // Separate entries rather than a fourth parameter on the three above, and
    // that is the whole reason they exist as their own names: a HorizonCode node
    // saved before a parameter was added draws one input too few, and the value
    // the missing one contributes is a zero — which for a mask means "see
    // nothing". Every existing graph would have kept its shape and quietly
    // stopped hitting anything. So the three originals keep their signatures
    // forever and the mask arrives under a new name.
    RaycastHit raycastLayers(Ctx&, const glm::vec3& origin, const glm::vec3& dir,
                             float maxDist, int layerMask,
                             const std::vector<Entity>& excluded = {});
    RaycastHit sphereCastLayers(Ctx&, const glm::vec3& origin, const glm::vec3& dir,
                                float radius, float maxDist, int layerMask,
                             const std::vector<Entity>& excluded = {});
    std::vector<Entity> overlapSphereLayers(Ctx&, const glm::vec3& center, float radius,
                                            int layerMask,
                             const std::vector<Entity>& excluded = {});

    // ── The shapes that have an orientation, and the ray that keeps going ────
    // A sphere is the one shape that needs no rotation, which is why it was the
    // one that existed. `rotation` is an Euler triple in DEGREES and is read
    // exactly as an entity's own rotation is, so a box cast at (0, 45, 0) is the
    // same box a body at (0, 45, 0) is.
    //
    // Each carries `layerMask` from its first day — a bitfield, as above — so
    // none of these ever needs a second name to gain one. `excluded` (every
    // masked query) lists entities the query ignores: Physics::Query's list.
    //
    // The capsule's `height` is its FULL height including the caps, the same
    // number the Collider component shows, so a character's own two fields sweep
    // that character's own shape.
    RaycastHit boxCast(Ctx&, const glm::vec3& origin, const glm::vec3& halfExtents,
                       const glm::vec3& rotation, const glm::vec3& dir, float maxDist,
                       int layerMask,
                             const std::vector<Entity>& excluded = {});
    RaycastHit capsuleCast(Ctx&, const glm::vec3& origin, float radius, float height,
                           const glm::vec3& rotation, const glm::vec3& dir, float maxDist,
                           int layerMask,
                             const std::vector<Entity>& excluded = {});
    std::vector<Entity> overlapBox(Ctx&, const glm::vec3& center, const glm::vec3& halfExtents,
                                   const glm::vec3& rotation, int layerMask,
                             const std::vector<Entity>& excluded = {});
    std::vector<Entity> overlapCapsule(Ctx&, const glm::vec3& center, float radius, float height,
                                       const glm::vec3& rotation, int layerMask,
                             const std::vector<Entity>& excluded = {});

    // Every body on the line rather than the first, nearest first, one entry per
    // entity. The shot that goes through two enemies, and the sight line that
    // needs to know it crossed a window before it reached the player.
    //
    // The registry hands this out as PARALLEL ARRAYS — entities, points,
    // normals, distances, layers — because a graph value is a list of one type
    // and there is no list-of-structs. Index i of each names the same hit, and
    // all five are the same length.
    std::vector<RaycastHit> raycastAll(Ctx&, const glm::vec3& origin, const glm::vec3& dir,
                                       float maxDist, int layerMask,
                             const std::vector<Entity>& excluded = {});

    // Pushing a rigid body around. A force is continuous and has to be applied
    // every frame, an impulse lands once, a torque spins. All three need a
    // DYNAMIC rigid body on the entity and answer false when there is none.
    bool addForce(Ctx&, Entity e, const glm::vec3& force);
    bool addImpulse(Ctx&, Entity e, const glm::vec3& impulse);
    bool addTorque(Ctx&, Entity e, const glm::vec3& torque);

    // The same push applied somewhere other than the centre of mass, so it turns
    // the body as well as moving it: a crate that tumbles away from a blast
    // instead of sliding away from it.
    //
    // `position` is a WORLD point — the one deliberate exception to the rule
    // stated on setPosition below, that a position next to an entity is local.
    // It is not a pose, it is where in the world the push lands, and every
    // source of one (a raycast hit, an explosion's centre) is already world. Put
    // through the parent chain instead, "push the door at its handle" would mean
    // a different point depending on what the door is parented to.
    bool addForceAtPosition(Ctx&, Entity e, const glm::vec3& force, const glm::vec3& position);
    bool addImpulseAtPosition(Ctx&, Entity e, const glm::vec3& impulse, const glm::vec3& position);

    // Velocity in m/s — ONE pair for characters and rigid bodies. It addresses
    // the character controller when the entity has one and the rigid body
    // otherwise, which is precisely what setVelocity did while it was
    // character-only: an existing project keeps its behaviour, and a crate
    // becomes steerable through the call that was already there. The full
    // argument lives on PhysicsWorld::setVelocity.
    void       setVelocity(Ctx&, Entity e, const glm::vec3& v);
    glm::vec3  getVelocity(Ctx&, Entity e);
    bool       isGrounded(Ctx&, Entity e);

    // Spin, in RADIANS per second about the world axes — the only value on this
    // surface that is not in degrees, because it is a rate rather than a pose.
    // A full turn a second is (0, 6.283, 0).
    //
    // Rigid bodies only, and no character dispatch like the pair above: a
    // character controller has no spin to hold, so an entity that is only a
    // controller reads zero and refuses the write.
    bool       setAngularVelocity(Ctx&, Entity e, const glm::vec3& radiansPerSecond);
    glm::vec3  getAngularVelocity(Ctx&, Entity e);

    // TELEPORT — where the entity IS, not a push towards it. Both write Jolt
    // directly and mirror the value into the transform in the same call, so the
    // camera, the render extraction and every script that reads the position
    // afterwards see one pose instead of the old one until the next step.
    // Nothing sweeps on the way: a target inside geometry stays inside it.
    //
    // `position` is LOCAL, exactly like transform.setPosition's — a deliberate
    // decision, because the two are documented below as the same operation
    // reached from two directions, and one of them meaning something else for
    // parented entities would make that sentence a trap. The rule for this whole
    // API is: a position paired with an ENTITY is local unless the name says
    // World. (PhysicsWorld underneath speaks world poses only; the conversion
    // lives in EngineApi.cpp, at the one boundary that knows both.)
    //
    // The gap that leaves, named rather than hidden: raycast/sphereCast report
    // WORLD points, so "teleport onto what I hit" needs
    // transform.setWorldPosition for a parented entity. There is no world+reset
    // variant — a graph that needs both writes the world position first and
    // stops the linear velocity with setVelocity(0) (which is less than
    // ...AndReset does: that one zeroes the angular velocity as well).
    //
    // Rotation is left alone, and the character controller wins over the rigid
    // body when an entity has both — the full argument for both rules lives on
    // PhysicsWorld::setPosition.
    //
    // ...AndReset zeroes the velocity as well, which is what a respawn wants: a
    // player put back at a checkpoint should not arrive carrying the fall that
    // killed them.
    //
    // Both answer false (and log) for an entity with no body and no character.
    // transform.setPosition is the call for those — and it performs this same
    // teleport, from the same local position, for the entities that do have
    // physics, so a graph that only ever moves things one way keeps working.
    bool setPosition(Ctx&, Entity e, const glm::vec3& position);
    bool setPositionAndReset(Ctx&, Entity e, const glm::vec3& position);

    // ── Joints ──────────────────────────────────────────────────────────────
    // Tie two rigid bodies together: a door on its frame, a link in a chain, a
    // rope between a grapple and the wall it stuck to.
    //
    // `type` is HE::JointType as an int — 0 Fixed, 1 Point, 2 Hinge, 3 Slider,
    // 4 Distance — because the graph has no enum type. WHICH OF THE OTHER
    // ARGUMENTS MATTERS DEPENDS ON IT, and the table lives on JointComponent
    // where the fields do; the short version is that Fixed reads none of them,
    // Point and Hinge use `anchorA` as one shared pivot, Slider uses `axis`, and
    // Distance is the only one that reads `anchorB`.
    //
    // The anchors are LOCAL to their own entity, by the rule that governs this
    // whole surface — unlike addForceAtPosition's world point, an anchor IS a
    // pose, and a prefab has to carry it wherever it is dropped.
    //
    // `minLimit`/`maxLimit` are DEGREES for a hinge and metres for a slider, and
    // min >= max means no limit at all.
    //
    // Writes the entity's Joint component and builds from it, so a joint made at
    // runtime is still there after a save and a load. Idempotent: an entity that
    // already has a joint has it replaced. False when it could not be built —
    // most often because one of the two has no rigid body (a Character
    // Controller is not one), and the log says which.
    bool addJoint(Ctx&, Entity a, Entity b, int type, const glm::vec3& anchorA,
                  const glm::vec3& anchorB, const glm::vec3& axis,
                  float minLimit, float maxLimit);

    // Cut it loose again — the constraint and the component both, so it does not
    // come back on the next load. True when there was one to remove.
    bool removeJoint(Ctx&, Entity a);

    // Is this entity jointed to something RIGHT NOW? A joint whose partner has
    // not spawned yet is authored but not built, and this answers about the
    // simulation rather than about the component.
    bool hasJoint(Ctx&, Entity a);

    // The three settings addJoint does NOT take. They are their own rows rather
    // than four more arguments on that one because a node stored in a graph
    // cannot grow an input later: a row that gained a parameter would silently
    // read a zero for it in every graph saved before today. Each of these also
    // does something on its own — a motor is started and stopped while the game
    // runs, not authored once — so they would have needed a row regardless.
    //
    // Drive a HINGE or a SLIDER: the door opens, the platform rises.
    // `targetSpeed` is RADIANS per second for a hinge and metres per second for
    // a slider — a rate, so radians, the same rule setAngularVelocity follows.
    // `maxForce` IS THE SWITCH: at or below zero the motor is off, and a target
    // of zero with force behind it is a brake that holds the joint still.
    // Refused with a log on the other three types, which have no axis to drive.
    bool setJointMotor(Ctx&, Entity a, float targetSpeed, float maxForce);

    // How much force the joint carries before it lets go, in newtons; 0 never
    // breaks. When it does break, the joint AND its component are gone — the
    // door is off its hinges — and the pair arrives once as the event OnJointBroken.
    bool setJointBreakForce(Ctx&, Entity a, float breakForce);

    // May the two jointed bodies touch each other? False by default, which is
    // what a chain of overlapping links needs.
    bool setJointCollideConnected(Ctx&, Entity a, bool collide);

    // Does this entity have a body or a character controller at all? The guard
    // to ask before pushing, and the one honest answer to "why did my impulse do
    // nothing" — false without a PhysicsWorld too.
    bool hasPhysics(Ctx&, Entity e);

    // World gravity in m/s². Rigid bodies only — a character controller falls
    // by its own component's gravity value.
    void      setGravity(Ctx&, const glm::vec3& g);
    glm::vec3 getGravity(Ctx&);
}

// ── Animator (the state machine's parameters) ────────────────────────────────
// The state machine READS these and never writes them: a transition compares,
// nothing more. Gameplay code is the only writer, which is what makes the FSM
// steerable at all — until this existed, a parameter kept the value its asset
// defaulted to, forever, and every authored transition was unreachable.
//
// Values live on the entity's AnimatorStateMachineComponent, so two characters
// sharing one asset hold their own. Unknown entity or no state machine: setting
// is a no-op, reading gives 0 / "".
namespace animator {
    void        setParam(Ctx&, Entity e, const std::string& name, float value);
    float       getParam(Ctx&, Entity e, const std::string& name);   // 0 when unset
    std::string getState(Ctx&, Entity e);                            // "" when none

    // The notify names written on an animation clip's timeline, by the clip's
    // ASSET PATH — a clip is addressed by path everywhere else a script reaches
    // an asset, and a UUID has no pin type to travel in.
    //
    // Notify names are free strings with no registry behind them, so a typo
    // fires nothing and reports nothing. This is the answer to that: it is the
    // read a debug view makes, and the read a graph makes instead of guessing.
    // There is deliberately no way to FIRE one from here — notifies are received,
    // and a second source for them would be a second thing that could be wrong.
    // Empty for an unknown path, a clip with no notifies, or no content manager.
    std::vector<std::string> notifiesOf(Ctx&, const std::string& clipPath);

    // ── Animation layers ─────────────────────────────────────────────────────
    // A layer's weight is the one thing about it that gameplay decides: the
    // aim offset comes up while a weapon is raised, the reload layer fades in
    // for the length of the reload, the hit reaction blends out over half a
    // second. Everything else about a layer — which clip, which mask, override
    // or additive — is authored, and authored things belong in the editor.
    //
    // Layers are addressed BY NAME rather than by index, because an index is
    // the number that changes when somebody reorders the stack in the
    // inspector, and a script that then fades the wrong body part is a bug with
    // no visible cause. Names are the author's own labels.
    //
    // Unknown entity, no layer component or no layer by that name: setting is a
    // no-op, reading gives 0. The clamp to 0..1 is the same one the blender
    // applies, said here so a script reading back what it wrote gets what the
    // pose actually used.
    void  setLayerWeight(Ctx&, Entity e, const std::string& layerName, float weight);
    float getLayerWeight(Ctx&, Entity e, const std::string& layerName);
    // Restart a layer's own playhead from 0 and re-prime its notifies, so a
    // one-shot layer (a reload, a flinch) plays again rather than resuming
    // wherever it stopped. The weight is left alone — fading in is the caller's
    // decision and usually happens over several frames.
    void  playLayer(Ctx&, Entity e, const std::string& layerName);
    // The layer names on this entity, in stack order. The read a debug view
    // makes, and the read a graph makes instead of guessing at a typo'd name.
    std::vector<std::string> layerNames(Ctx&, Entity e);
}

// ── Sequence: playing a cutscene ─────────────────────────────────────────────
// The transport of a Sequence Player component (docs/sequencer-cinematics-plan.md
// §3.5), a thin layer over SequenceSystem. `e` is the entity carrying the
// player — the cutscene's owner — never one of its actors.
//
// The end arrives as the notify "SequenceFinished" on the owner
// (SequenceSystem::kSequenceFinished), through OnAnimationNotify, at the natural
// end and after a stop of a running player; see SequenceSystem.h.
//
// Unknown entity or no Sequence Player: the actions do nothing, play answers
// false, the reads answer 0/false.
namespace sequence {
    // Start from the top (or from where setTime put it), or resume a pause.
    // False without a player, and on a switched-off owner.
    bool  play(Ctx&, Entity e);
    void  pause(Ctx&, Entity e);
    // Stop and rewind to 0. A running cutscene sends SequenceFinished — which is
    // what a skip key wants.
    void  stop(Ctx&, Entity e);
    // Jump; nothing between the old and the new time fires. Clamped to the
    // sequence's length (wrapped, for a looping player).
    void  setTime(Ctx&, Entity e, float seconds);
    float getTime(Ctx&, Entity e);
    // The sequence's length in seconds; 0 while it is still loading.
    float duration(Ctx&, Entity e);
    // The clock is running: false when stopped, finished, or paused.
    bool  isPlaying(Ctx&, Entity e);
    // Play the binding named `binding` with `target` instead of the entity the
    // sequence names — "the player", spawned at runtime, is the reason. By NAME,
    // the label the editor shows; it may be called before the sequence has
    // loaded. A target of 0 — this API's "no entity" — clears the override and
    // the asset's own actor plays again; a target that does not exist is
    // refused with a warning rather than read as 0.
    void  bindSlot(Ctx&, Entity e, const std::string& binding, Entity target);
}

// ── Particles: firing an effect ──────────────────────────────────────────────
// A Particle System component used to have one control, an inspector checkbox
// that could turn it OFF. Nothing could turn one on, nothing could fire one, and
// a non-looping emitter shut itself down before its first particle existed — so
// there was no muzzle flash, no impact dust and no explosion in the engine, only
// scenery that had been running since the scene loaded.
//
// The intended shape of a hit effect is a spawned one: a class carrying a
// non-looping emitter with `destroyWhenFinished`, created at the impact point
// with Spawn Class. It plays and then takes its own entity with it, so a graph
// firing a hundred of them leaks nothing and counts nothing down by hand.
namespace particle {
    // Fire (or re-fire) the emitter from the start. A one-shot that has already
    // run needs this to run again — it is a restart, not a resume.
    void play(Ctx&, Entity e);
    // Emit nothing more; the particles already out live their lifetime. NOT the
    // same as hiding it (which keeps it simulating) or clearing `playing` (which
    // would freeze the cloud where it is).
    void stop(Ctx&, Entity e);
    // Whether the emitter is still running — either still emitting, or with
    // particles still alive. False once a one-shot has completely finished.
    bool isPlaying(Ctx&, Entity e);
    // `count` particles at once, ignoring the emit rate. Answers how many were
    // actually made: the emitter's maxParticles is a real cap, and a burst that
    // silently produced eight of the thirty asked for would be unexplainable
    // from the graph.
    int  burst(Ctx&, Entity e, int count);
}

// ── Movement: what a character is doing ──────────────────────────────────────
// READS only, and that is the whole design. These are the questions an animator
// asks — how fast, on the ground, which way relative to where I face — and the
// answers are derived from the character controller on the spot rather than
// stored a second time next to it.
//
// Split from `locomotion` below on purpose: this group is what a sync graph may
// call, and a sync graph runs in the ANIMATION phase. Anything that moves a
// character from there would be a transform write after physics has already run,
// which is the ordering bug the animation split exists to prevent.
namespace movement {
    float     speed(Ctx&, Entity e);          // horizontal metres/second
    float     verticalSpeed(Ctx&, Entity e);  // signed; negative = falling
    bool      isGrounded(Ctx&, Entity e);
    glm::vec3 velocity(Ctx&, Entity e);
    // Travel direction in the character's OWN frame: +1 forward, -1 back for
    // the first, +1 right for the second. This is what a 2D blend space wants,
    // and computing it here keeps the trigonometry out of every graph.
    float     forwardAmount(Ctx&, Entity e);
    float     rightAmount(Ctx&, Entity e);
}

// ── Locomotion: telling a character what to do ───────────────────────────────
// The write half. Belongs in a PlayerCharacter's graph, in the gameplay phase —
// deliberately NOT in a sync graph's palette.
namespace locomotion {
    void move(Ctx&, Entity e, const glm::vec3& direction);  // world space, length 0..1
    void look(Ctx&, Entity e, float yawDegrees, float pitchDegrees);
    void setMaxSpeed(Ctx&, Entity e, float metresPerSecond);
    float maxSpeed(Ctx&, Entity e);                         // 0 without a Movement component
    void setOrientToMovement(Ctx&, Entity e, bool on);
    // The space a move() direction is read in (Movement's "Move Direction Is"):
    // MovementComponent::Space as its number, 0 World, 1 Camera. moveSpace is 0
    // without a Movement component; an unknown number is ignored.
    void setMoveSpace(Ctx&, Entity e, int space);
    int  moveSpace(Ctx&, Entity e);
    // Leave the ground. The grounded test and the jump both read the character
    // controller's own state, so `if movement.isGrounded then locomotion.jump()`
    // can never disagree with the engine — which is why there is no second
    // "canJump" row: the one that already exists IS the answer.
    //
    // Returns whether the character actually left the ground, so
    // `if (jump()) playSound()` does the obvious thing. False mid-air is an
    // ORDINARY answer and stays silent: a player holds the button, and a warning
    // per frame would bury the log. Only a call with nothing to act on — no
    // character controller on the entity — says so.
    //
    // jump() takes the speed the author tuned on the component
    // (CharacterControllerComponent::jumpSpeed); jumpWith() overrides it for the
    // one call, which is what a charged jump or a low hop through a gap needs.
    bool jump(Ctx&, Entity e);
    bool jumpWith(Ctx&, Entity e, float metresPerSecond);
}

// ── Navigation: sending an agent across the NavMesh ──────────────────────────
// The whole script surface of the pathfinder. Until these rows existed, an
// author could bake a NavMesh in the editor and then had exactly two ImGui
// buttons to start an agent with — nothing in Lua, Python or HorizonCode, and
// so no reactive AI of any kind and nothing moving at all in a packaged game.
//
// Every row addresses the entity's NavAgentComponent; NavigationSystem does the
// walking, and it steers a character controller rather than writing the
// transform, so an agent collides and falls like the player does.
//
// SPACE — decided here, once, for the whole group: a nav target is a WORLD
// position. That is a NAMED EXCEPTION to this API's otherwise universal rule
// that a position paired with an ENTITY is local unless the name says World, and
// it is deliberate: the NavMesh is baked in world space and hands its waypoints
// back in world space, so a point on it has nothing whatever to do with the
// agent's parent. Rebasing a destination onto whatever the agent happens to be
// parented to would send it somewhere nobody asked for, and every source a
// destination realistically comes from — another entity's world position, a
// raycast hit, a patrol marker — is already world. (entity.spawnClass carries
// the same exception for the same kind of reason.) The row is `moveTo` and not
// `moveToWorld` because the suffix exists to separate a world row from a LOCAL
// twin, and this group has none to be confused with: there is exactly one way to
// name a nav destination. This paragraph is what the suffix would have said.
//
// Nothing here is silent about a missing service: no agent component, no baked
// NavMesh, no route — each says which, throttled, because these are polled every
// frame and the failure that reads as "navigation is broken" is the one that
// said nothing.
namespace nav {
    // Plan a route to a WORLD point and start walking it. The search happens in
    // this call, not on the next tick, so the answer is a real one: false (and a
    // log line saying which) when the entity has no NavAgentComponent, when the
    // scene has no baked NavMesh, when either end is off it, or when no route
    // connects them. An author branches on that and barks instead of watching an
    // NPC stand still wondering why.
    //
    // A false answer leaves the agent STOPPED, and its targetPos set to the place
    // it could not reach — an NPC told to go somewhere new must not keep walking
    // to the old place as if nothing had been said, and the destination on record
    // is what the Inspector then shows the author.
    bool  moveTo(Ctx&, Entity e, float x, float y, float z);   // x/y/z are WORLD
    // Give up the current route. The agent stops where it stands; whatever
    // velocity NavigationSystem was writing is unwound by NavigationSystem on its
    // next tick, so a stopped agent does not glide on.
    void  stop(Ctx&, Entity e);
    bool  isMoving(Ctx&, Entity e);
    // Is there a route to follow? NOT the same question as isMoving, and the pair
    // is how "walking" is told apart from "was sent somewhere it cannot reach":
    // isMoving is the order that was given, this is whether there turned out to
    // be a way.
    bool  hasPath(Ctx&, Entity e);
    // Metres left along the remaining waypoints (not the straight line to the
    // target — a route around a wall is longer than the crow flies). -1 when
    // there is no path to measure, which is a different answer from 0: 0 is
    // arrival.
    float remainingDistance(Ctx&, Entity e);
    // Walking speed in m/s. Per agent, so a fleeing NPC and a patrolling one
    // share a class and not a pace. Negative is clamped to 0.
    void  setSpeed(Ctx&, Entity e, float metresPerSecond);
    // Deliberately NOT here yet: a random reachable point in a radius, which is
    // what a patrol or a wander behaviour actually wants ("go somewhere near
    // here, forever"). It needs a Detour query of its own on NavigationSystem
    // (dtNavMeshQuery::findRandomPointAroundCircle) rather than a rearrangement
    // of these rows, so it is named as the next step instead of guessed at here.
}

// ── Water: lakes, ponds and the brush (Thema 174) ────────────────────────────
// The scriptable face of the landscape's water (WaterField.h, WaterLake.h,
// WaterBrush.h): the same model the editor's Lake panel and Water brush edit, so a
// graph, a script or an MCP client makes and shapes exactly what a hand can.
//
// ENTITIES AND IDS. A landscape and a spline are entities (Int); a body of water is
// the Int id the landscape's water field gives it (0 = none). A lake is a body whose
// source is a closed spline, so the lake rows take the SPLINE: it is the one handle
// an author already has.
//
// SPACE. x, z and level are WORLD, like the nav group and for the same reason: they
// come from raycasts, markers and other entities' positions. The landscape's own
// storage is terrain-local and the rows convert at the edge, through the landscape's
// world matrix composed on the spot (HE::worldMatrixOf — never the stored one).
//
// WHAT RUNS WHEN. The rows change the model; the water SURFACE is built by the world
// tick (TerrainSystem::updateTerrains), so a lake made in this frame has its sheet at
// the next one. Moving a lake's spline reshapes its water by itself in that same
// tick; `reshapeLake` is for a caller that wants it now and wants the number. Nothing
// here digs except `createLake` with dig, `createLakeAtGround` with dig and `digLake`:
// reshaping never touches the ground.
//
// UNDO. These rows write the world directly, like every exec row. In the editor they
// are for play-in-editor (the world is restored when play stops); an external MCP
// client reaches the undoable form through the `terrain_lake` tool, and the pure rows
// (bodyAt, levelAt, lakeBody, lakeSpline, wetCells) are callable from MCP as they are.
namespace water {
    // A lake from a closed spline over a landscape: the water at `level` (world Y),
    // and with `dig` a bed `depth` metres below it with a `bank` slope back to the
    // old ground (all in metres). The body's id, or 0 with a log line saying why
    // not (not a landscape, not a closed spline of three points, the spline already
    // is a lake, the outline lies off the landscape).
    int  createLake(Ctx&, Entity terrain, Entity spline, float level, bool dig, float depth, float bank);
    // The same with the level taken from the lowest ground under the outline plus
    // `above` metres (read before any digging).
    int  createLakeAtGround(Ctx&, Entity terrain, Entity spline, float above, bool dig, float depth, float bank);
    // Bring the water of the lake in line with its spline now. Cells that moved, or
    // -1 when the spline is not a lake (or is not a closed shape at the moment).
    // The brush share survives (WaterLake.h, "the merge rule").
    int  reshapeLake(Ctx&, Entity spline);
    // Dig the bed again under the lake's current outline. Terrain vertices lowered,
    // or -1 when the spline is not a lake.
    int  digLake(Ctx&, Entity spline, float depth, float bank);
    // Move the lake's surface to a WORLD height. The shape and the ground stay.
    bool setLakeLevel(Ctx&, Entity spline, float level);
    // The lake's water and its link to the spline go; the spline and the ground stay.
    bool removeLake(Ctx&, Entity spline);
    // A painted pond (a body with no spline) becomes the lake of a new closed
    // spline that is created for it, a child of the landscape. The spline entity,
    // 0 when the body is not a pond or too small to outline.
    Entity convertToLake(Ctx&, Entity terrain, int body);

    // One full-strength dab of the brush at a WORLD point: on water it widens that
    // body at its level, on dry ground it starts a new pond 0.3 m above the ground.
    // Cells whose water changed.
    int  paint(Ctx&, Entity terrain, float x, float z, float radius, float falloff);
    // One dab of the eraser: water taken out of every body under it.
    int  erase(Ctx&, Entity terrain, float x, float z, float radius, float falloff);

    // Reading. Pure.
    int   bodyAt(Ctx&, Entity terrain, float x, float z);                       // 0 = dry
    bool  levelAt(Ctx&, Entity terrain, float x, float z, float& worldLevel);   // false = dry
    int   lakeBody(Ctx&, Entity spline);                                        // 0 = not a lake
    Entity lakeSpline(Ctx&, Entity terrain, int body);                          // 0 = a pond, or no such body
    int   wetCells(Ctx&, Entity terrain, int body);                             // body 0 = all water

    // ── What the water does to the things in it (Thema 179 step 5) ───────────
    // The scriptable face of the water physics (WaterQuery.h, PhysicsWorld::applyWater):
    // where the surface is, how deep, which way it flows, how far a body is under it and
    // what lifts it, and the moment a body goes in or comes out. Unlike the rows above
    // these take NO landscape: the caller has a position or a body, seldom the landscape,
    // and the answer is the one the physics itself gets (the highest surface at that
    // point wins when landscapes overlap). Everything is WORLD space, the current too.
    //
    // THE SURFACE IS THE PHYSICS' ONE: the level of the body of water plus the two waves
    // the physics carries (Physics/WaterWaves.h — the heights and directions of the engine
    // water material, not its phase), at the physics clock (PhysicsWorld::simTime). With no
    // physics world in the Ctx, or an editor that is not playing, the clock stands at 0 and
    // the surface at its level plus the waves at t = 0. The rings a body makes (RippleField)
    // are display and are not in these numbers.
    //
    // PURE: surfaceAt, depthAt, flowAt, submerged, buoyancy only read. disturb and setFlow
    // write. Entering and leaving arrive as the events OnEnterWater / OnLeaveWater
    // (CollisionSystem drains PhysicsWorld::pollWaterEvents).
    //
    // UNDO. Like every exec row these write the world directly: they are for play, where
    // the world is restored when play stops. The undoable form of a body of water's
    // settings is the Water tab of the Landscape panel.

    // Is there water at (x, z), and how high is its surface there? False when it is dry
    // (`height` untouched), because the ground stands above the water or there is no water.
    bool      surfaceAt(Ctx&, float x, float z, float& height);
    // Metres of water over the ground at (x, z), waves included; 0 when it is dry.
    float     depthAt(Ctx&, float x, float z);
    // The current at (x, z) in m/s, WORLD axes (the landscape's turn carried in); zero
    // where it is dry or the water stands still.
    glm::vec3 flowAt(Ctx&, float x, float z);
    // The share (0..1) of the body's volume under water as of the latest physics step
    // that served it; 0 for an entity that is not in water, has no body or does not exist.
    // A body at rest keeps the share it came to rest with: a stone on the bed stays 1.
    float     submerged(Ctx&, Entity e);
    // How many times its own weight the water lifts the body right now (buoyancy factor
    // times submerged share): 1 floats where it is, above 1 rises, below 1 sinks. 0 for
    // an entity that is not in water.
    float     buoyancy(Ctx&, Entity e);

    // A ring on the water at (x, z): a footstep, a shot, a thrown stone. `radius` is the
    // size it starts at (m, held to 0.05..6), `strength` 0..1. It travels with the current
    // where the water has one. Display only — it moves no body — and it shows in play (the
    // application packs the rings of the physics world every frame), on every surface
    // that uses the engine water material, landscape water or not. Does nothing without a
    // physics world, which owns the list.
    void      disturb(Ctx&, float x, float z, float radius, float strength);
    // The current of a body of water, in WORLD m/s on x and z (held to ±50 m/s per axis).
    // `terrain` is the landscape and `body` the id of the water (water.bodyAt). False for
    // an entity that is no landscape or a body that does not exist. The water's other
    // settings (density, drags, splash, on/off) are authored in the editor.
    bool      setFlow(Ctx&, Entity terrain, int body, float x, float z);
}

// ── Materials (node-graph param by name) ─────────────────────────────────────
namespace material {
    glm::vec4 getParam(Ctx&, Entity e, const std::string& name);                       // (0,0,0,0)
    bool      setParam(Ctx&, Entity e, const std::string& name, const glm::vec4& v);   // false if none
}

// ── Entity UI (entities carrying UI components) ──────────────────────────────
namespace ui {
    std::string getText(Ctx&, Entity e);
    void        setText(Ctx&, Entity e, const std::string& text);
    glm::vec4   getColor(Ctx&, Entity e);                     // default (1,1,1,1)
    void        setColor(Ctx&, Entity e, const glm::vec4& c);
    bool        getVisible(Ctx&, Entity e);
    void        setVisible(Ctx&, Entity e, bool visible);
    glm::vec2   getPosition(Ctx&, Entity e);
    void        setPosition(Ctx&, Entity e, const glm::vec2& p);
    glm::vec2   getSize(Ctx&, Entity e);
    void        setSize(Ctx&, Entity e, const glm::vec2& s);
    bool        setMaterialParam(Ctx&, Entity e, const std::string& name, const glm::vec4& v);
    // Is the pointer over an interactive UI element this frame (a live widget's
    // button, slider, text field…)? The one question a game has to ask before
    // acting on a click of its own: a press on "Start" must not also shoot.
    // False without a world, and while the mouse is captured for FPS look.
    bool        pointerOverUI(Ctx&);
}

// ── Live widgets (WidgetManager — exist OUTSIDE the entity world) ────────────
// Only the last three have a registry row. A widget's lifecycle is the job of the
// built-in Create/Show/Hide/Destroy Widget nodes (Create Widget picks its asset
// from a list, where a registry row could only take a typed path), and those nodes
// call the host's own hooks rather than coming through here. The first four stay
// anyway, as the C++ shape of the same operations — but be honest about what
// that means today: only create() has callers (two in tests), and destroy/show/
// hide have none at all since their rows went. They are kept, not used, so
// whoever finds them looking dead is looking correctly.
namespace widget {
    int  create(Ctx&, const std::string& path);   // 0 on failure
    void destroy(Ctx&, int id);
    void show(Ctx&, int id);
    void hide(Ctx&, int id);
    // The id doubles as the widget's runtime Ref (widget id == scriptId), which is
    // what the registry rows below take — see the "Live widgets" block in the .cpp.
    void setZOrder(Ctx&, int id, int z);
    bool isVisible(Ctx&, int id);
    bool callFunction(Ctx&, int id, const std::string& fn);   // PUBLIC fns only
    // Build the interface while it runs. addChild grafts a widget asset under a
    // NAMED element and returns the new instance (0 = not found), which is the
    // handle Set External / Call External / Bind Event take — a row is an object
    // like any other. Without these three a list of arbitrary length cannot be
    // written at all: every element would have to exist in the designer first.
    int  addChild(Ctx&, int id, const std::string& parentName, const std::string& assetPath);
    bool removeChild(Ctx&, int id, int childId);
    int  clearChildren(Ctx&, int id, const std::string& parentName);

    // ── Lists (docs/he-apps-plan.md B2) ─────────────────────────────────────
    // The one thing addChild cannot do well: ten thousand rows. A ListView is
    // given a COUNT and a row template and realizes only what fits on screen, so
    // this group is deliberately thin — say how many items there are, answer
    // OnRowBind for the rows it puts up, and reach a row when you need to.
    bool setListCount(Ctx&, int id, const std::string& listName, int count);
    int  listCount(Ctx&, int id, const std::string& listName);
    // The live row instance showing that item — 0 when it is scrolled out. The
    // handle Set External / Call External take, exactly like addChild's.
    int  listRow(Ctx&, int id, const std::string& listName, int index);
    bool refreshList(Ctx&, int id, const std::string& listName);
    bool setListSelected(Ctx&, int id, const std::string& listName, int index, bool selected);
    int  listSelected(Ctx&, int id, const std::string& listName);   // -1 = none
    bool scrollListToItem(Ctx&, int id, const std::string& listName, int index);

    // ── Animation (docs/he-apps-plan.md B8) ─────────────────────────────────
    // Move a property of one element to a value over `seconds`, along a named
    // curve ("Linear", "Out Quad", "Out Back"… — HE::uiEaseName). Three rows
    // rather than one: a number, a colour and a point are three different pins
    // in a graph, and a row taking "some value" would be a pin nobody can wire.
    //
    // On a themed element it is a script write stretched over time and follows
    // the same rule as any other: while it runs it wins, and the theme reclaims
    // the property at its next apply.
    bool animate(Ctx&, int id, const std::string& element, const std::string& prop,
                 float to, float seconds, const std::string& easing);
    bool animateColor(Ctx&, int id, const std::string& element, const std::string& prop,
                      const glm::vec4& to, float seconds, const std::string& easing);
    bool animateVec2(Ctx&, int id, const std::string& element, const std::string& prop,
                     const glm::vec2& to, float seconds, const std::string& easing);
    // How many were stopped. Empty `prop` stops everything on that element; the
    // value stays where it got to, because a stop is not a rewind.
    int  stopAnimation(Ctx&, int id, const std::string& element, const std::string& prop);

    // The component embedded in the slot of that name, as a REFERENCE (0 = no
    // such slot, or nothing in it). A component is another instance, so this is
    // the handle its functions, its events and its public variables are reached
    // through — the same one listRow hands out for a list row.
    uint32_t childRef(Ctx&, int id, const std::string& element);

    // Is this graph running in the widget DESIGNER rather than in the game?
    // True only while the designer runs a PreConstruct to draw its result
    // (Ctx::designTime); false in the game, in PIE and everywhere else. The
    // usual shape: PreConstruct → Branch(Is Design Time) → placeholder data on
    // true, the real data on false.
    bool isDesignTime(Ctx&);

    // ── Authored clips ──────────────────────────────────────────────────────
    // The animations the widget carries, made in the designer's timeline. By
    // NAME, because the name is what the timeline shows and what a graph can
    // type. An embedded component's clips are found too — a page can play the
    // animation its component brought with it.
    //
    // In a GRAPH, an empty Widget pin means the widget whose graph is calling —
    // playing one's own animation is the overwhelming case and should not need
    // a wire. That substitution sits on the scripting edge (the registry's
    // third post-pass), so these C++ functions still read `id` 0 as widget 0.
    // `direction` is a UIAnimDirection name ("Forward", "Backward",
    // "Ping Pong"); an unknown one plays forwards rather than nothing.
    // `restore` puts the properties the clip drove back the way they were when
    // it FINISHES — not when it is stopped, and never for a loop.
    bool playAnimation(Ctx&, int id, const std::string& clip, bool restore = false,
                       const std::string& direction = {});
    bool playAnimationLooped(Ctx&, int id, const std::string& clip, bool loop,
                             const std::string& direction = {});
    int  stopAnimationClip(Ctx&, int id, const std::string& clip);
    bool isPlayingAnimation(Ctx&, int id, const std::string& clip);
    // Everything moving in the widget, clips and single properties both — what
    // a screen being torn down reaches for without naming what it started.
    int  stopAllAnimations(Ctx&, int id);
    // Stop everything and put every property an animation ever touched back the
    // way it was before it did. Returns how many were put back.
    int  restoreOriginalState(Ctx&, int id);

    // ── Layers (docs/he-apps-plan.md B4) ────────────────────────────────────
    // A dialog, a menu, a context menu. All three are "input belongs to this
    // until it lets go"; they differ in whether the screen behind is dimmed and
    // in what makes them leave.
    void showModal(Ctx&, int id);
    // In render-target pixels, the space every coordinate here is in. The
    // pointer variant is the one a context menu wants and needs no numbers.
    void openPopup(Ctx&, int id, float x, float y);
    void openPopupAtPointer(Ctx&, int id);
    bool closeTopLayer(Ctx&);          // false = nothing was open
}

// ── Theme (docs/he-apps-plan.md D1) ──────────────────────────────────────────
// What the whole application looks like, in one place. Every element bound to a
// colour ROLE re-resolves the moment either of these is called, which is what
// makes "follow the system" or a Preferences switch one line instead of a
// reload.
namespace theme {
    bool        set(Ctx&, const std::string& assetPath);   // false = not found / unreadable
    void        setMode(Ctx&, const std::string& mode);    // "Light", "Dark" or "System"
    std::string mode(Ctx&);        // what it RESOLVED to: "Light" or "Dark"
    std::string preference(Ctx&);  // what was ASKED for: + "System"
    // The reader's text size (B10): a factor on every authored font size and on
    // nothing else. Clamped to 0.5 … 3, and fontScale gives back what it was
    // clamped TO, not what was asked for.
    void        setFontScale(Ctx&, float scale);
    float       fontScale(Ctx&);
}

// ── Cursor (host-app hook) ───────────────────────────────────────────────────
namespace cursor {
    void setVisible(Ctx&, bool show);
    bool isVisible(Ctx&);
}

// ── Application (host-app hook) ──────────────────────────────────────────────
// Ending the session is the other half of a main menu, and the half no script
// could reach: without this a shipped game has no way to close itself. Goes
// through Ctx::requestQuit — see there for why the host supplies it.
namespace app {
    void quit(Ctx&);
    // The window an application lives in. All four are no-ops (with one warning)
    // when the host bound no window — see the callbacks on Ctx.
    void      setTitle(Ctx&, const std::string& title);
    void      setSize(Ctx&, int width, int height);
    glm::vec2 size(Ctx&);                 // logical points; (0,0) when unbound
    void      requestRedraw(Ctx&);        // draw one more frame (event-driven apps)

    // ── The other two title-bar buttons (plan F3) ───────────────────────────
    // A window that draws its own frame draws three buttons. Close has been
    // app.quit since the beginning; these are the two that had nothing behind
    // them, so a borderless window shipped with two buttons that did nothing.
    //
    // maximize takes a BOOL and covers restoring, because that is the one thing
    // the button does: `maximize(not isMaximized())` is the whole handler. Ask
    // isMaximized rather than remembering — a window can be maximised by
    // double-clicking its bar, and nothing tells the graph.
    void      minimize(Ctx&);
    void      maximize(Ctx&, bool maximized);
    bool      isMaximized(Ctx&);          // false when unbound, silently

    // ── The tray (plan A7) ──────────────────────────────────────────────────
    // An icon in the system's tray / menu bar, with a menu of the application's
    // own entries. showTray puts it there (again with a new tooltip if it is
    // already up), hideTray takes it away, and the menu is built by adding
    // entries to it.
    //
    // An entry is an ID and a LABEL, not just a label: clicking one fires
    // OnTrayItem with the id, so translating the menu does not silently rewire
    // what its entries do.
    void showTray(Ctx&, const std::string& tooltip);
    void hideTray(Ctx&);
    void addTrayItem(Ctx&, const std::string& id, const std::string& label);
    void clearTrayMenu(Ctx&);

    // ── Starting with the machine (plan A7) ─────────────────────────────────
    // Behind the "Run other programs" permission, and not because it runs one
    // now: it asks the SYSTEM to run one, every login, without anybody being
    // there. That is the same door, and a project that has not opened it should
    // not be able to arrange it.
    void setAutostart(Ctx&, bool enabled);
    bool autostart(Ctx&);

    // ── The menu bar (plan A6) ──────────────────────────────────────────────
    // Built, not authored: addMenu opens a menu, addMenuItem fills it, and
    // clearMenuBar starts over — which is how a menu usually changes, as a set.
    // Choosing an entry fires OnMenuItem with its id, the same shape the tray
    // has.
    //
    // WHERE it appears is the platform's answer, not the application's: Windows
    // and Linux get a strip drawn along the top of the window, macOS gets the
    // system bar next to the Apple symbol (HE_Game/AppMacMenu) and no strip.
    // Same calls, same ids, same event — only WidgetManager::menuBarHeight()
    // tells them apart, and on macOS it is 0 because the bar is not in the
    // window to leave room for.
    //
    // An entry may carry a SHORTCUT, written the way people write one
    // ("Ctrl+Shift+S", UIWidget/UIShortcut.h; Cmd on a Mac is that Ctrl). It
    // fires the same OnMenuItem the entry fires when it is chosen, because it is
    // the same entry answered a faster way — not a second event to keep in step.
    // Empty means no shortcut, and a chord this engine cannot express is
    // refused with a warning rather than silently shown beside an entry that
    // would never answer to it.
    void addMenu(Ctx&, const std::string& id, const std::string& label);
    void addMenuItem(Ctx&, const std::string& menuId, const std::string& id,
                     const std::string& label, const std::string& shortcut = "");
    void addMenuSeparator(Ctx&, const std::string& menuId);
    void clearMenuBar(Ctx&);

    // ── The two things about a row that change while the program runs ───────
    // Greying an entry out and ticking it. By the ENTRY's id, the same id
    // OnMenuItem carries — so a row is addressed by what it DOES, and an id
    // used in two menus is one command offered twice and is set in both.
    //
    // Not part of addMenuItem, and not a rebuild: replacing the bar closes an
    // open menu, so greying out Paste as the clipboard empties would shut the
    // menu somebody is reading. These change the one row and leave the rest
    // standing, open menu included.
    //
    // Disabling stops the CHORD as well as the click. A greyed-out Save whose
    // Ctrl+S still saves is the bug nobody finds by hand.
    void setMenuItemEnabled(Ctx&, const std::string& id, bool enabled);
    void setMenuItemChecked(Ctx&, const std::string& id, bool checked);
    // …and what it says now, so a tick can be flipped rather than remembered.
    // False for an id no row carries.
    bool menuItemEnabled(Ctx&, const std::string& id);
    bool menuItemChecked(Ctx&, const std::string& id);

    // ── Notifications (plan C, Welle 3) ─────────────────────────────────────
    // A banner in the system's notification centre — what an application says
    // when it has finished something the person is no longer watching. It is
    // NOT a dialog: nothing waits for it, nothing comes back from it, and the
    // system decides whether it is shown at all (Do Not Disturb, the user's
    // settings for this app, a full screen).
    //
    // Ungated on purpose, unlike the file and process rows. A notification
    // cannot read anything, reach anywhere or start anything; the worst it can
    // do is be annoying, and that is what the system's own per-app switch is
    // for.
    //
    // True means "handed to the system", never "somebody read it".
    bool notify(Ctx&, const std::string& title, const std::string& body);
    // Can this build put one there at all? False in the editor (nothing is
    // bound), and on a Linux without notify-send. Worth asking once rather than
    // discovering it per notification.
    bool notifyAvailable(Ctx&);

    // ── The PLAYER's VSync (see namespace settings; the window mode is there) ──
    // Over what the export configured (config.json GameVSync), applied at once
    // and persisted with settings::save. The getter answers the player's
    // choice, else the configured one. In play-in-editor it is recorded and
    // saved but not applied: the window is the editor's.
    void setVSync(bool enabled);
    bool vsync();
}

// ── A second window (A5, docs/he-apps-plan.md §13.3) ─────────────────────────
// A tool window beside the main one, a document per window, a panel taken off
// to the side. Its own widget tree, its own dialogs: a modal here seals THIS
// window and the one next to it carries on.
//
// A group of its own rather than more parameters on app.*: pin indices are what
// a saved graph holds on to, and widening app.setSize would rewire every call
// anybody had already drawn. So app.* keeps meaning the main window, always,
// and everything here takes the id open() handed back.
//
// Not every renderer can do it. Software can (a window's own surface is all it
// draws into anyway) and Metal can; OpenGL, Vulkan and D3D cannot, and open()
// answers 0 there with one warning rather than putting an empty black window on
// the screen. It answers 0 in the editor too, where nothing is bound — the
// pattern the tray and the menu bar already follow.
namespace window {
    // Open one. Answers its id, or 0 when it was refused. The size is in the
    // same logical points app.setSize takes.
    int  open(Ctx&, const std::string& title, int width, int height);
    // Close it. Everything that hung in it is destroyed with it and the graph
    // gets OnWindowClosed — the same event the window's own close button fires,
    // because it is the same thing happening.
    void close(Ctx&, int id);
    void setTitle(Ctx&, int id, const std::string& title);
    void setSize(Ctx&, int id, int width, int height);
    // Logical points; id 0 is the main window (app::size). (0,0) when unbound.
    glm::vec2 size(Ctx&, int id);
    // Put a widget in it and show it. A real move: whatever the widget held in
    // the window it came from (a grab, the focus) stays behind, because a
    // dialog that keeps its old window modal is a window nobody can click.
    // id 0 brings it back to the main window.
    void show(Ctx&, int id, int widgetId);
}

// ── Clipboard ────────────────────────────────────────────────────────────────
// The system clipboard, as text. Already wired into the focused TextInput for
// Ctrl+C/X/V; this is the same clipboard for a graph that wants to put something
// there itself ("Copy result", "Paste from clipboard").
namespace clipboard {
    std::string getText(Ctx&);                    // "" when empty or unavailable
    void        setText(Ctx&, const std::string& text);
    bool        hasText(Ctx&);
}

// ── Native dialogs ───────────────────────────────────────────────────────────
// The blocking, OS-drawn kind. An application that has to tell the user
// something before it can go on ("unsaved changes", "that file is not readable")
// needs one that is not made of widgets, because a widget dialog cannot exist
// before the widget tree does.
namespace dialog {
    // Kind: 0 = info, 1 = warning, 2 = error. Anything else is treated as info.
    void message(Ctx&, const std::string& title, const std::string& text, int kind);
    // Returns true for the FIRST button (the affirmative one). The two labels
    // are given rather than fixed, so a graph can ask "Save"/"Discard" instead of
    // only ever "Yes"/"No".
    bool confirm(Ctx&, const std::string& title, const std::string& text,
                 const std::string& affirmative, const std::string& negative);

    // ── Picking a file or a folder ───────────────────────────────────────────
    // The native pickers, and the ONE mechanism by which a script gets at a path
    // outside its sandbox: whatever comes back is handed to fs::grantPath, so
    // the very next fs call on it works with no permission set anywhere. That is
    // the plan's model — the choosing is the permission.
    //
    // Synchronous, like message/confirm above and unlike SDL's own file dialogs,
    // which answer through a callback on some other thread. A graph pin cannot
    // hold a continuation, so these wait: they pump SDL's event queue (which is
    // what the pickers need on Linux) WITHOUT dispatching it, so the app's own
    // loop still sees every event afterwards and no script re-enters mid-frame.
    // The frame is blocked meanwhile, which is exactly what a modal is.
    //
    // "" means the person cancelled, which is a normal answer and not an error.
    // `filter` is a description and a semicolon-separated extension list in one
    // string — "Text files:txt;md" — or empty for "anything". One string because
    // a graph pin is one value, and a filter nobody can type is a filter nobody
    // uses.
    // No title: SDL's pickers do not take one, the platform supplies its own,
    // and a pin that does nothing is worse here than anywhere else — pin INDICES
    // are what a saved graph stores, so removing a dead one later would rewire
    // every graph past it. Cheaper to not have it.
    std::string openFile(Ctx&, const std::string& filter);
    std::string saveFile(Ctx&, const std::string& filter);
    std::string pickFolder(Ctx&);
}

// ── Camera (the world's main camera: isMain, else the first CameraComponent) ──
namespace camera {
    glm::vec3 getPosition(Ctx&);
    void      setPosition(Ctx&, const glm::vec3& p);
    glm::vec3 getRotation(Ctx&);                      // euler degrees
    void      setRotation(Ctx&, const glm::vec3& r);
    float     getFov(Ctx&);                           // degrees; 0 when no camera
    void      setFov(Ctx&, float degrees);

    // ── Camera rig (CameraRigComponent on the main camera) ───────────────────
    // No-ops / zeros when the main camera carries no rig, so a graph written
    // against a rig does not have to guard every call.
    void  setRigMode(Ctx&, int mode);          // 0 = first person, 1 = third person
    int   getRigMode(Ctx&);
    void  setRigTarget(Ctx&, int entityId);    // 0 / invalid = follow the possessed player
    // The explicit target; 0 while the rig follows the possessed player (or
    // there is no rig, or the target is gone).
    Entity getRigTarget(Ctx&);
    // Whether the main camera carries a rig at all: getRigMode answers first
    // person both with a first-person rig and without one.
    bool  hasRig(Ctx&);
    void  setArmLength(Ctx&, float length);
    float getArmLength(Ctx&);
    void  setTargetYawMode(Ctx&, int mode);    // 0 = free, 1 = follow camera
    int   getTargetYawMode(Ctx&);

    // Where the rig is looking. getRigYaw is what makes coupled rotation usable:
    // a character that turns with the camera has to move relative to it, and
    // this is the value that makes "forward" mean forward instead of sideways.
    float getRigYaw(Ctx&);
    float getRigPitch(Ctx&);
    void  addYawPitch(Ctx&, float dYaw, float dPitch);

    // ── Lag ──────────────────────────────────────────────────────────────────
    // The knobs are scene data; these set them from a script. snapRig is the
    // one that is not a knob: it tells the rig to SET its pose on the next
    // frame instead of easing into it, which is what a teleport, a respawn or a
    // cut needs — the script knows before the rig could possibly work it out.
    void  setLagEnabled(Ctx&, bool enabled);
    bool  getLagEnabled(Ctx&);
    void  setLagSpeeds(Ctx&, float position, float rotation);
    void  snapRig(Ctx&);

    // ── Shake ────────────────────────────────────────────────────────────────
    // Returns a handle. `duration <= 0` runs until it is stopped — that is the
    // "engine rumble while the vehicle is on" case, and it is the reason the
    // handle exists at all. A one-shot may drop it. 0 means there was no rig.
    int   playShake(Ctx&, float posAmplitude, float rotAmplitude,
                    float frequency, float duration);
    // The shake a CameraShake asset (content-relative path) describes; 0 without
    // a rig, a content manager, or when the path is not a readable CameraShake.
    int   playShakeAsset(Ctx&, const std::string& path);
    void  stopShake(Ctx&, int handle);
    // True until the shake ran out or was stopped (the rig frees its slot then).
    bool  isShakePlaying(Ctx&, int handle);
    void  stopAllShakes(Ctx&);

    // ── FOV kick ─────────────────────────────────────────────────────────────
    // An additive offset with an attack/hold/decay envelope. Negative degrees
    // zoom in. It never touches the camera's own fovDegrees, so getFov/setFov
    // keep meaning the value the author set.
    void  kickFov(Ctx&, float degrees, float attack, float hold, float decay);

    // ── Blending between cameras ─────────────────────────────────────────────
    // Hand the view to another camera over `seconds`, curve 0 linear,
    // 1 smoothstep, 2 ease-out. `seconds <= 0` is a cut. This is the only way a
    // blend starts: setting isMain by hand stays a hard cut.
    void  blendTo(Ctx&, Entity camera, float seconds, int curve);
    bool  isBlending(Ctx&);

    // ── The PLAYER's stick look (settings, see namespace settings) ───────────
    // Not the rig's fields: those are the project's design and stay scene data.
    // These sit on top of every rig, persist with settings.save and outlive
    // scene switches.
    //
    // The sensitivity is a SCALE on the rig's own degrees per second (1 = as
    // designed, 2 = twice as fast), not a replacement for it — a project with a
    // slow vehicle rig and a fast on-foot rig keeps the difference between them
    // whatever the player picks. Clamped to 0.05..10.
    //
    // Invert replaces the rig's stickInvertY once the player has chosen; until
    // then stickInvertY() answers false and the rig's own value applies.
    void  setStickSensitivityScale(float scale);
    float stickSensitivityScale();                      // 1 when never chosen
    void  setStickInvertY(bool invert);
    bool  stickInvertY();
}

// ── Environment (the world's EnvironmentComponent) ───────────────────────────
// The field lists live in <Engine/World/EnvironmentFields.h> (the public
// World::Environment and World::Weather are generated from them too); the
// internal get/set pair per field is declared here. Colours are vec3.

namespace env {
#define HE_ENV_DECL_FLOAT(m, Name, disp, ...) float     get##Name(Ctx&); void set##Name(Ctx&, float);
#define HE_ENV_DECL_BOOL(m, Name, disp, ...)  bool      get##Name(Ctx&); void set##Name(Ctx&, bool);
#define HE_ENV_DECL_INT(m, Name, disp, ...)   int       get##Name(Ctx&); void set##Name(Ctx&, int);
#define HE_ENV_DECL_COLOR(m, Name, disp) glm::vec3 get##Name(Ctx&); void set##Name(Ctx&, const glm::vec3&);
HE_ENV_FIELDS_FLOAT(HE_ENV_DECL_FLOAT)
HE_ENV_FIELDS_BOOL(HE_ENV_DECL_BOOL)
HE_ENV_FIELDS_INT(HE_ENV_DECL_INT)
HE_ENV_FIELDS_COLOR(HE_ENV_DECL_COLOR)
#undef HE_ENV_DECL_FLOAT
#undef HE_ENV_DECL_BOOL
#undef HE_ENV_DECL_INT
#undef HE_ENV_DECL_COLOR
}

// ── Content (Ctx.content — the app's ContentManager; null → neutral) ─────────
// Residency, not access. There is no getStaticMesh row here and there will not
// be one: the ContentManager hands out pointers into a dense SlotMap, and the
// NEXT registration moves every asset in the pool — invalidating not just the
// pointer but every std::string it owns. Inside one translation unit that is a
// trap; across a scripting boundary, whose call order the engine does not know,
// it would be a guarantee. What crosses here is values only: a UUID, a bool, a
// name.
//
// Two spellings of the same four operations, because the two kinds of caller
// hold different handles:
//   · path-keyed (load/unload/isLoaded/typeName) — what the registry exposes,
//     because a content-relative path is the only asset handle HorizonCode,
//     Lua and Python have (PinType has no UUID pin, and inventing a text form
//     for one would be new surface for nothing);
//   · id-keyed (…Id) — what a native C++ module gets, because the UUID is what
//     the manager is keyed by and it survives a rename.
// Only `load` reads the disk. The path-keyed rest resolve through the manager's
// path index and answer "no" for an asset that was never loaded, so asking a
// question can never turn into a load.
namespace content {
    // Load (or return the already-resident) asset at a content-relative path.
    bool        load(Ctx&, const std::string& path);
    // Drop it again. false = it was not loaded in the first place.
    bool        unload(Ctx&, const std::string& path);
    bool        isLoaded(Ctx&, const std::string& path);
    // The asset's kind, spelled as HE::assetTypeName does ("StaticMesh",
    // "Texture", …). "" for an asset this manager does not know — load first.
    std::string typeName(Ctx&, const std::string& path);

    // The same four keyed by UUID. loadId returns a zero UUID on failure.
    HE::UUID    loadId(Ctx&, const std::string& path);
    bool        unloadId(Ctx&, const HE::UUID& id);
    bool        isLoadedId(Ctx&, const HE::UUID& id);
    std::string typeNameId(Ctx&, const HE::UUID& id);
}

// ── Streaming (the scene's cells, HE::CellRuntime; Thema 183 step 3) ─────────
// A scene split into cells loads them around the camera. What a script needs on
// top: which cell a place is in and whether it is there (a cell is loaded once its
// last slice is built), whether a whole area is ready to stand on (isSettled —
// a teleport waits for it before it lets the player go, or the player falls
// through a floor still being built), and a pin that keeps the cells around a
// place loaded although no camera is there.
//
// Positions are world positions, as everywhere in this API (the world origin is
// added here). The application installs its runtime for the session — the game
// at start-up, the editor while it plays. Nothing installed, or a scene without
// cells, is not an error: cellAt finds no cell, isLoaded is false, pin hands out
// 0, and isSettled is TRUE, because there is nothing to wait for — a teleport
// gate written for a split level must not hang in one that is not.
namespace streaming {
    struct Cell { int x = 0; int z = 0; bool exists = false; };
    // The grid square `position` falls into; `exists` = the scene has a cell
    // there (something was split out of that square).
    Cell cellAt(Ctx&, const glm::vec3& position);
    // That cell is built in full. False for a cell that is still loading, out, or
    // not in the scene.
    bool isLoaded(Ctx&, int x, int z);
    // Every cell within `radius` m of `position` is built, its bodies with it (or
    // has failed for good). True without cells.
    bool isSettled(Ctx&, const glm::vec3& position, float radius);
    // Keep the cells within `radius` m of `position` loaded (not positive: the
    // scene's own load radius) until unpin, or the end of the session. A handle,
    // 0 when nothing streams.
    int  pin(Ctx&, const glm::vec3& position, float radius);
    // False for a handle that is not pinned.
    bool unpin(Ctx&, int handle);

    // The application's runtime, for the session (null to take it away again).
    void install(HE::CellRuntime* runtime);
    HE::CellRuntime* installed();
}

// ── Audio (Ctx.audio — the app's AudioEngine; null → no-ops) ─────────────────
namespace audio {
    // Play an audio ASSET (content-relative .hasset path). Returns a handle
    // (0 on failure) for stop/isPlaying.
    int  play(Ctx&, const std::string& path, float volume, float pitch, bool loop);
    int  playAt(Ctx&, const std::string& path, const glm::vec3& pos,
                float volume, float pitch, bool loop, float minDist, float maxDist);
    void stop(Ctx&, int handle);
    void stopAll(Ctx&);
    bool isPlaying(Ctx&, int handle);
    // The game's runtime layer of a bus (Engine::Audio::Mixer), "Master" = the
    // master: multiplied with the project's and the player's volume, never saved.
    // Clamped 0..2; an unknown bus or a non-finite value warns and changes nothing.
    void  setRuntimeBusVolume(Ctx&, const std::string& bus, float volume);
    float runtimeBusVolume(Ctx&, const std::string& bus);   // 1 when never set
    void setSoundPosition(Ctx&, int handle, const glm::vec3& pos); // move a spatial sound
    glm::vec3 soundPosition(Ctx&, int handle);   // zero for a 2D or gone sound
    // While held, play()/playAt() start nothing and return 0. The editor holds
    // it for as long as an application's live preview runs: the preview plays
    // no sound (every edit re-runs its OnInit).
    void setPlaybackHeld(bool held);

    // ── Per-instance transport, on the handle play()/playAt() returned ────────
    // Everything here is a no-op (or the neutral value) for a handle that is
    // unknown, finished or stopped — a script may keep a handle past the end of
    // its sound and never has to check first.
    //
    // Pause keeps the voice and its cursor; resume continues from there. That
    // is what stop() does NOT do — a stopped handle is gone, and "play it again"
    // means a new play() from the top. isPlaying() answers false while paused,
    // so isPaused() is the way to tell "paused" from "finished".
    void  pause(Ctx&, int handle);
    void  resume(Ctx&, int handle);
    bool  isPaused(Ctx&, int handle);
    // Live parameters: the same knobs play() took, changed on a running sound.
    // getVolume/getPitch read back what is on the voice now (0 / 1 when unknown).
    void  setVolume(Ctx&, int handle, float volume);
    float getVolume(Ctx&, int handle);
    void  setPitch(Ctx&, int handle, float pitch);
    float getPitch(Ctx&, int handle);
    void  setLooping(Ctx&, int handle, bool loop);
    bool  isLooping(Ctx&, int handle);
    // Playhead and length in SECONDS of the clip (its own sample rate, so pitch
    // does not distort them — see AudioEngine::getSoundCursorFrames). seek()
    // clamps to the clip; a negative time goes to the start. "Time", not
    // "position": setSoundPosition above is where the sound IS in the world.
    void  seek(Ctx&, int handle, float seconds);
    float getTime(Ctx&, int handle);
    float getLength(Ctx&, int handle);
}

// ── Debug draw (process-global timed queue; the app drains it each frame) ─────
// Submissions live for `seconds` (0 = exactly one frame). collect() advances the
// timers and appends the alive primitives as line segments — the app forwards
// them to IRenderer::SetDebugLines.
namespace debug {
    void line(const glm::vec3& a, const glm::vec3& b, const glm::vec3& color, float seconds);
    void sphere(const glm::vec3& center, float radius, const glm::vec3& color, float seconds);
    void box(const glm::vec3& mn, const glm::vec3& mx, const glm::vec3& color, float seconds);
    void clear();
    // App hook: advance by dt, append alive segments to `out` (DebugLine from
    // HE_Core DebugDraw.h), drop expired entries.
    void collect(float dt, std::vector<DebugLine>& out);
}

// ── What a script may reach outside its own project (docs/he-apps-plan.md C) ──
// Three doors, declared in the .heproj and carried into the packaged build's
// project.hcfg. All THREE are shut unless a project says otherwise, which is what
// keeps every project written before them behaving exactly as it did.
//
// This is a one-way door in the plan's own risk list, so it is stated once, here:
//
//   The permission is about what a SCRIPT may name on its own. It is not about
//   what a PERSON may choose. A path the user picked in a file dialog is granted
//   for the rest of the session whatever `files` says — the choosing IS the
//   permission, and that is the whole model the plan asks for ("der Dialog
//   ERTEILT den Pfad, dann ist er frei"). `files` is the blanket that lets a
//   script name an absolute path with nobody having picked it.
//
// The editor is gated by the same block as the shipped app rather than by a
// looser rule of its own. A preview that may delete a stranger's directory while
// the export may not is the worse of the two failures: the damage happens on the
// author's machine, to the author's files, before anybody could have shipped it.
namespace perm {
    struct Grants
    {
        bool files     = false;   // fs beyond the sandbox, without a dialog
        bool processes = false;   // process.run / process.openUrl
        bool network    = false;  // reserved for `http` (Welle 3); nothing reads it yet
    };
    // App hook, called at project load and at app boot. Replacing the whole
    // struct rather than setting flags one at a time: a half-applied permission
    // set is a state nobody should be able to observe.
    void          set(const Grants& g);
    const Grants& get();
    // "May this row run?" — logs once per row name when it may not, because a
    // script that silently does nothing is the hardest failure to diagnose and
    // the likeliest one here (the answer is a project setting, not the code).
    bool allowed(bool granted, const char* row);
}

// ── Sandboxed file I/O (fs) + save-game store (save) ─────────────────────────
// Paths are RELATIVE to a per-project sandbox root the app sets (editor: the
// project's Saved/ dir; game: the per-user pref dir). Absolute paths and ".."
// are rejected there — a script can never walk out of the sandbox by accident.
//
// An ABSOLUTE path is a second, deliberate route, open only when the project
// grants `perm::files` or when the path was GRANTED at runtime by somebody
// picking it in a dialog (see grantPath). Both are checked in the one place that
// turns a script's string into a real path, so a row added later cannot forget.
namespace fs {
    void        setSandboxRoot(const std::string& absDir);  // app hook (created on demand)
    std::string sandboxRoot();
    // Open an absolute path (or a whole directory) to the scripts for the rest of
    // this session. Called by the file dialogs with whatever the user picked, and
    // by nothing else — a row that granted its own argument would be a permission
    // model that permits everything.
    void        grantPath(const std::string& absPath);
    // Every grant so far, for a host that wants to show or persist them. Grants
    // are session-scoped on purpose: a project that needs a path every time
    // should ask for `perm::files`, not accumulate a list nobody can audit.
    const std::vector<std::string>& grantedPaths();
    void        clearGrants();
    bool        writeText(const std::string& rel, const std::string& text);
    std::string readText(const std::string& rel);            // "" when missing/invalid
    bool        exists(const std::string& rel);
    bool        remove(const std::string& rel);               // files only
    bool        makeDir(const std::string& rel);

    // ── The rest of what an application needs from a filesystem ──────────────
    // isDir answers about the same path `exists` does, separately, because
    // "there is something there" and "I may list it" are different questions and
    // one bool cannot carry both.
    bool        isDir(const std::string& path);
    // Bytes, and seconds since the epoch — the same clock `datetime` speaks, so
    // a file's age is a subtraction and not a second time format to learn.
    // -1 when the path is unreachable, which no real file can be.
    double      size(const std::string& path);
    double      modified(const std::string& path);
    // The immediate children of a directory, names only, sorted. Names rather
    // than full paths so joining stays the caller's decision, and sorted because
    // a directory's own order is the filesystem's business and differs between
    // two machines showing "the same" list.
    std::vector<std::string> list(const std::string& dir);
    bool        rename(const std::string& from, const std::string& to);
    // Files only, and it does NOT overwrite: a copy that silently replaced the
    // destination would be the one row here that can destroy data the caller
    // never named.
    bool        copy(const std::string& from, const std::string& to);

    // ── Watching (plan C, the last open row of the fs line) ──────────────────
    // `watch` names a file or a directory and hands back a handle; from then on
    // the application fires OnFileChanged with the PATH whenever that file, or
    // an immediate child of that directory, appears, disappears or changes. 0
    // means it did not start — an unreachable path (the same refusal every row
    // here gives) or too many watches already.
    //
    // The path comes back in the CALLER'S spelling. A script that watched the
    // relative "docs" is told about "docs/notes.txt", never about the absolute
    // path underneath: an absolute path is exactly what `resolved` would refuse
    // to open again unless the project granted files, so the event would carry
    // a name its own receiver could not read.
    //
    // The event carries one value, and "what happened" is three (appeared,
    // vanished, changed). The path is the one that fits, and `exists`, `size`
    // and `modified` answer the rest — the same trade the HTTP ticket makes.
    //
    // Polling, not an OS notifier, and not on a thread. The sandbox root, the
    // grants and the permission bits are process-wide statics that no lock
    // guards; a watcher thread calling `resolved` would race every dialog. The
    // frame already wakes on its own heartbeat (100 ms), so the scan sits there
    // and costs a stat per watch every `kWatchIntervalSeconds`.
    //
    // A directory watch is ONE level deep. Recursion would turn a watch on a
    // home folder into a full-disk walk every second, and a script that wants a
    // tree can watch the branches it cares about.
    int         watch(const std::string& path);
    void        unwatch(int handle);

    // ── Host side (not script rows) ──────────────────────────────────────────
    // Called once per frame by the application. Does the actual stat work at
    // most every kWatchIntervalSeconds; everything else is an early return.
    void        pollWatches(double dtSeconds);
    // The frame loop drains this and fires OnFileChanged, for the same reason it
    // drains finished HTTP tickets: firing a graph belongs in the frame.
    bool        takeChange(std::string& path);
    // Drop every watch. Belongs wherever clearGrants() is called — a watch that
    // outlived its grant would keep reporting a path the script may no longer
    // open.
    void        clearWatches();
    // Longest a change may go unnoticed. One second is the editor's own file
    // cadence rounded down, and the number the plan's stopgap ("fs.modified in a
    // Delay loop") already taught scripts to expect.
    inline constexpr double kWatchIntervalSeconds = 1.0;
    // Beyond this many watches the row refuses instead of quietly scanning
    // forever, and beyond this many entries a directory is watched for its own
    // existence only. Both are the same bargain: a script cannot turn a
    // one-line call into an unbounded per-second cost.
    inline constexpr int    kMaxWatches   = 32;
    inline constexpr size_t kMaxWatchEntries = 4096;
}

// ── Running another program (process) ────────────────────────────────────────
// Straight onto HE::Proc, which is a real subprocess API — argv vector rather
// than a shell string, stdout and stderr apart, honest exit codes, a timeout.
// Every row here needs `perm::processes`; without it they log once and return
// their neutral answer.
//
// run() is SYNCHRONOUS and therefore takes a timeout with a real default: a
// graph node that never returns freezes the frame it was called on, and an
// application that hangs on a subprocess looks exactly like one that crashed.
namespace process {
    struct RunResult
    {
        bool        ok = false;      // ran to completion and exited zero
        int         exitCode = -1;
        std::string out, err;
    };
    RunResult run(Ctx&, const std::string& exe, const std::vector<std::string>& args,
                  double timeoutSeconds);
    // Hand a URL (or a file) to whatever the desktop opens it with. The one row
    // here an ordinary application really wants — "open the manual", "show this
    // in the file manager" — and the only one that reaches outside without
    // running anything the caller named.
    bool        openUrl(Ctx&, const std::string& url);
    // Where the OS would find `exe`, or "" — so a script can say "you need git"
    // instead of failing to launch it.
    std::string which(Ctx&, const std::string& exe);
}

// ── HTTP (asynchronous; plan C, Welle 3) ─────────────────────────────────────
// A request is STARTED here and answered later: `get`/`post` hand back a ticket
// number and return immediately, the work happens on one worker thread, and the
// finished ticket arrives at the application as OnHttpResponse. Then the readers
// below say what came back. Blocking would have been half a line of code and the
// wrong half — the frame loop is what draws the window, and a script that waits
// ten seconds for a server is a program somebody force-quits.
//
// Why a ticket and not the answer: an event carries ONE value, and a response is
// four (ok, status, body, error). The ticket is the one thing that fits, and it
// is also what tells two requests in flight apart.
//
// The transport is HE::Net::httpsRequest, which delegates to NSURLSession,
// WinHTTP or libcurl — certificate validation is exactly the thing not to write
// by hand. http:// and https:// both work.
//
// Behind the project's "Network access" permission (perm::network). A refused
// call returns 0 and logs once; 0 is never a valid ticket, so "did it start" is
// the same question everywhere.
namespace http {
    // Start a request. Returns the ticket, or 0 when the permission is missing,
    // the URL is empty, or this build has no TLS backend at all.
    int  get(Ctx&, const std::string& url);
    // `contentType` empty means application/json — the one an app posting from a
    // graph almost always wants, and spelling it out every time is a way to get
    // it wrong once.
    int  post(Ctx&, const std::string& url, const std::string& contentType,
              const std::string& body);

    // Readers. Unpermissioned on purpose: they answer about a request this
    // process already made, and a gate here would only hide the answer from the
    // code that was allowed to ask the question.
    bool        done(Ctx&, int ticket);    // false while in flight or unknown
    bool        ok(Ctx&, int ticket);      // reached the server and got an answer
    int         status(Ctx&, int ticket);  // HTTP status, 0 when there is none
    std::string body(Ctx&, int ticket);
    std::string error(Ctx&, int ticket);   // "" unless ok is false
    // Drop a finished response. Optional politeness: the table keeps the last 32
    // and evicts the oldest by itself, so a long-running app cannot grow through
    // it. Reading a forgotten (or evicted) ticket answers like an unknown one.
    void        forget(Ctx&, int ticket);
    // Does this build have a TLS backend? False on a Linux built without libcurl,
    // where every request fails — a thing an application should be able to say
    // out loud rather than discover per request.
    bool        available(Ctx&);

    // ── Host side (not script rows) ──────────────────────────────────────────
    // The frame loop takes finished tickets out of here and fires OnHttpResponse.
    // Delivery is the host's because firing a graph belongs in the frame, not on
    // the worker — the same rule the tray's clicks follow.
    bool takeFinished(int& ticket);
    // Stop the worker and join it. Called at shutdown; a request already in
    // flight still has to end, so this waits up to the request timeout.
    void shutdown();
}

// ── Anti-cheat (docs/anti-cheat-plan.md §4.3, §5) ────────────────────────────
// The game's side of the host's anti-cheat: declare what a move is allowed to
// be, report what the engine cannot see, and answer the report the engine made.
// A report arrives as OnCheatDetected with a TICKET — one Int, because an event
// carries one value and a report is a dozen — and the report* readers say the
// rest, exactly the shape http.* has.
//
// Host-side by nature. On a client, and in a session with anti-cheat off, every
// exec row is a no-op and every reader answers its neutral default; the one
// exception is `check`, which answers TRUE without a service: an engine that
// cannot make a check must never block the game (plan §4.3).
//
// The kick is a FRAME-END action. `respond` inside the OnCheatDetected handler
// replaces what the policy would do for that report — the whole set, Log
// always included, so respond(id, 0) is "log only" — and the host executes the
// result when the frame ends, never where the event fired (plan §5.3).
namespace anticheat {
    // Response bits for `respond`, the same numbers the project's policy uses:
    // 1 log, 2 event, 4 telemetry, 8 flag, 16 kick, 32 ban.
    bool        check(Ctx&, const std::string& rule, float value, int player);
    void        expectDisplacement(Ctx&, int entity, float maxDistance);
    void        report(Ctx&, int player, const std::string& rule, float weight,
                       const std::string& detail);
    void        setPlayerLabel(Ctx&, int player, const std::string& label);
    void        respond(Ctx&, int reportId, int response);
    void        kick(Ctx&, int player, int reasonCode);
    // Readers. Level: 0 Info, 1 Suspect, 2 Confirmed, 3 Hard.
    int         reportLevel(Ctx&, int reportId);
    std::string reportRule(Ctx&, int reportId);
    int         reportPlayer(Ctx&, int reportId);   // 0 on a client's own notice: "you"
    int         reportEntity(Ctx&, int reportId);   // network id, 0 = none
    float       reportScore(Ctx&, int reportId);
    std::string reportDetail(Ctx&, int reportId);
    int         reportReason(Ctx&, int reportId);   // the notice's reason code (kick's)
    float       playerScore(Ctx&, int player);
    bool        isEnabled(Ctx&);
}

// ── Multiplayer (docs/gameplay-replication-plan.md §7.1) ─────────────────────
// Opening a session, joining one, and asking who is in it. `Ctx::net` is the
// NetGameSession; null — and, just as importantly, a session that exists but is
// IDLE — is a single-player game, and every row answers accordingly.
//
// THE NEUTRAL ANSWERS ARE NOT ALL "NOTHING", and that is the point of the
// group. `isAuthority` is TRUE offline: a single-player game is its own
// authority, so a graph written as "Is Authority? → apply the damage" runs
// unchanged with no session, with a host, and on a listen server. If it
// answered false offline, every such graph would go silent the moment somebody
// played alone, which is exactly the bug the convention in §7.5 exists to
// prevent. `localPlayer` is 1 for the same reason: offline you are player one.
//
// PlayerId, NOT ConnectionId. Every `player` here is the roster id — minted
// once per join and never handed out twice — so a score or a name keyed on it
// cannot be inherited by whoever the transport gives the connection to next.
namespace net {
    // ── Lifecycle ──
    // Open a session on `port` (0 = the project's Default port, which may itself
    // be 0 and then means "let the OS choose"). Everything else — seats, tick
    // rate, prediction bounds, LAN announce — comes from the project's
    // Multiplayer page through NetGameSession::defaultHostOptions; displayName
    // is what the others see.
    bool        host(Ctx&, int port, const std::string& displayName);
    // Join by address. `code` is the host's join secret — without it the crypto
    // handshake never completes, so a wrong one is a failure to connect and not
    // a refusal anybody can read.
    bool        joinDirect(Ctx&, const std::string& address, int port,
                           const std::string& code, const std::string& displayName);
    // Join the index'th session the LAN browser has heard (see refreshLan).
    bool        joinLan(Ctx&, int index, const std::string& code,
                        const std::string& displayName);
    void        leave(Ctx&);
    // 0 Idle, 1 Hosting, 2 Connecting, 3 Joined, 4 Failed.
    int         status(Ctx&);
    std::string lastError(Ctx&);
    std::string sessionId(Ctx&);
    // The code a joiner needs. EMPTY on a client, always: it is the host's
    // secret, and a client that could read it could hand out seats.
    std::string joinCode(Ctx&);

    // ── Finding one on the LAN ──
    // Start (or restart) the browser. It runs independently of the session, so
    // a main menu may look for a game before it has joined anything.
    void        refreshLan(Ctx&);
    int         lanSessionCount(Ctx&);
    std::string lanSessionName(Ctx&, int index);
    int         lanSessionPlayers(Ctx&, int index);

    // ── Roles ──
    // True on the host, on a dedicated server, and OFFLINE (see above). This is
    // the row a graph asks before it simulates anything; `isClient` is the
    // narrow question and is false offline.
    bool        isAuthority(Ctx&);
    bool        isClient(Ctx&);
    int         localPlayer(Ctx&);

    // ── Roster ──
    int         playerCount(Ctx&);
    int         playerAt(Ctx&, int index);          // PlayerId of the index'th, 0 = none
    std::string playerName(Ctx&, int player);
    // Round trip in milliseconds, 0 when there is no sample (ourselves, a
    // session on an injected transport, a player nobody has timed yet).
    float       ping(Ctx&, int player);
    // Host only: remove a player. One path with the anti-cheat's kick, so a
    // session that logs one logs the other (reason code 0 = "asked to leave").
    // `reasonCode` is the game's own number; with anti-cheat on the kick takes
    // its path and the code reaches the report's reason.
    void        kick(Ctx&, int player, int reasonCode = 0);

    // ── Entities ──
    // Who owns this entity, as a PlayerId. 0 = the host, or nobody.
    int         ownerOf(Ctx&, int entity);
    // Does THIS machine drive it? True for the host's own entities offline and
    // for whatever kMsgControl named on a client.
    bool        isLocallyControlled(Ctx&, int entity);
    // The entity this side drives, or 0.
    int         localCharacter(Ctx&);

    // ── Replicated variables (plan §6.1) ─────────────────────────────────────
    // For the three frontends whose variables the engine cannot see: a Lua
    // local, a Python attribute and a C++ member all live inside their own
    // runtime. A HorizonCode class needs NONE of this — it ticks the Replicated
    // box in the variable list and the engine reads the variable itself — and
    // these rows refuse a name such a class already declares, so one property
    // never ends up with two storages.
    //
    // DECLARE FIRST, in onInit. The declaration is what puts the name in the
    // property table both peers count indices with; setVar on an undeclared
    // name answers false rather than inventing one mid-session, when the other
    // side has no index for it. `notify` asks for onRep_<name>(self, old) /
    // (Python too) when a value arrives (never on the authority — it set it).
    //
    // TYPED, one row per type, like the savegame rows: a typed-pin graph has no
    // "any" pin, and the type is also what a client checks an arriving value
    // against before applying it.
    //
    // OFFLINE they are ordinary local storage. That is not a special case but
    // the point: a graph written for multiplayer has to behave identically in a
    // single-player session, or it is two graphs.
    //
    // WRITING ON A CLIENT WORKS, and the authority's next value replaces it
    // (E4, §6.3) — that is what makes `ammo -= 1` predictable. What a client
    // wants the host to AGREE to goes through CallServer, which is step 7.
    bool        declareVarBool(Ctx&, int entity, const std::string& name, bool initial, bool notify);
    bool        declareVarInt(Ctx&, int entity, const std::string& name, int initial, bool notify);
    bool        declareVarFloat(Ctx&, int entity, const std::string& name, float initial, bool notify);
    bool        declareVarString(Ctx&, int entity, const std::string& name,
                                 const std::string& initial, bool notify);
    bool        declareVarVec3(Ctx&, int entity, const std::string& name,
                               const glm::vec3& initial, bool notify);

    bool        setVarBool(Ctx&, int entity, const std::string& name, bool value);
    bool        setVarInt(Ctx&, int entity, const std::string& name, int value);
    bool        setVarFloat(Ctx&, int entity, const std::string& name, float value);
    bool        setVarString(Ctx&, int entity, const std::string& name, const std::string& value);
    bool        setVarVec3(Ctx&, int entity, const std::string& name, const glm::vec3& value);

    // The declared default's type-zero when the name is unknown — false, 0,
    // "" — which is the same answer every other reader row here gives.
    bool        getVarBool(Ctx&, int entity, const std::string& name);
    int         getVarInt(Ctx&, int entity, const std::string& name);
    float       getVarFloat(Ctx&, int entity, const std::string& name);
    std::string getVarString(Ctx&, int entity, const std::string& name);
    glm::vec3   getVarVec3(Ctx&, int entity, const std::string& name);

    // Is this name declared on this entity at all — by a script or by the
    // entity's HorizonCode class? The one row that tells "not declared" apart
    // from "declared and still at its default".
    bool        hasVar(Ctx&, int entity, const std::string& name);

    // ── Remote calls (docs/gameplay-replication-plan.md §7) ─────────────────
    // "Run this function over there." No return values, ever: an RPC is
    // fire-and-forget, because handing one back would need a request/response
    // protocol and a graph that waited for one would stall the frame.
    //
    // `args` is empty from the registry rows — a pin has a type and an argument
    // list does not have one shape (§7.2) — and carries the real arguments when
    // Lua or Python calls in variadically. For HorizonCode the ordinary form is
    // the Run On mode at the function's header; these rows are the explicit
    // spelling of the same message.
    //
    // OFFLINE, AND ON THE SIDE THAT IS ALREADY THE TARGET, THEY RUN LOCALLY.
    // That follows net.isAuthority answering true with no session: a graph must
    // behave the same before anybody hosts, or every door in every project
    // would be built twice. Locally means the HorizonCode class on the entity —
    // a Lua or Python script calling its own method offline writes `self:Open()`
    // and needs nothing from the engine.
    bool        callServer(Ctx&, int entity, const std::string& fn,
                           const std::vector<HorizonCode::Value>& args);
    bool        callClient(Ctx&, int player, int entity, const std::string& fn,
                           const std::vector<HorizonCode::Value>& args);
    bool        callAllClients(Ctx&, int entity, const std::string& fn,
                               const std::vector<HorizonCode::Value>& args);
    // May a client that does not OWN this entity call `fn` on it? The
    // HorizonCode twin of this is a checkbox at the function header; Lua,
    // Python and a native module have no header, so they say it here. Host
    // only, and only while a session runs.
    bool        allowAnyClient(Ctx&, int entity, const std::string& fn);
    // Who made the call being delivered right now, as a PlayerId. 0 outside a
    // delivery, which is what a graph asking at any other moment gets.
    int         rpcSender(Ctx&);

    // ── The public API's Player (Engine::Net, Thema 360) ─────────────────────
    // The public API names a player by its Gameplay handle, an object reference,
    // and the roster speaks PlayerIds. This machine's roster id is its local
    // Player (player::controllerAt(0)); every other player — the remote ones,
    // and ours while no Player object exists — is its roster id with
    // kRemotePlayerTag set, so it can never be mistaken for a live object.
    // shortcut: assumes fewer than 2^30 HorizonCode instances per run; give remote
    // players real Player objects if that ever stops holding.
    inline constexpr std::uint32_t kRemotePlayerTag = HorizonCode::kRemoteRefTag;   // Is Valid knows it
    constexpr std::uint32_t remotePlayerHandle(std::uint32_t roster)
    { return roster ? (kRemotePlayerTag | roster) : 0u; }
    std::uint32_t playerHandle(Ctx&, int roster);
    int           rosterOf(Ctx&, std::uint32_t player);
    // The anti-cheat speaks transport connections and network ids (AntiCheatHost);
    // the public API speaks players and entities. 0 both ways for none (the host's
    // own player has no connection; an entity that is not replicated no net id).
    int           connectionOf(Ctx&, int roster);
    int           rosterOfConnection(Ctx&, int connection);
    int           netIdOf(Ctx&, int entity);
    int           entityOfNetId(Ctx&, int netId);

    // Replicated variables of any type, for the scripts' dynamic forms
    // (declareVariable / setVariable / variable). setVarValue converts a number
    // to the declared numeric type (Lua's 5 into a Float); varValue answers an
    // empty Value when the name is not declared.
    bool               declareVarValue(Ctx&, int entity, const std::string& name,
                                       const HorizonCode::Value& initial, bool notify);
    bool               setVarValue(Ctx&, int entity, const std::string& name, HorizonCode::Value value);
    HorizonCode::Value varValue(Ctx&, int entity, const std::string& name);
}

// ── HorizonCode variables from outside a graph (docs/bind-to-variable-binding-plan.md §4.5) ──
// A Lua or Python script, a native class, or the native module, subscribes to a
// PUBLIC variable of a HorizonCode instance — the class on an entity, or the
// Game Instance — and hears every change the frame-end compare reports
// (Runtime::exchangeState): onChanged_<Var>(self, source, old, new) in Lua and
// Python, Scripting::Object::onVariableChanged(source, var, old, new) in a
// native class, IGameLogic::onHcVariableChanged(source, var) in the module.
// `source` is the entity whose class owns the variable, 0 for the Game
// Instance. The HorizonCode side of the variable is untouched: a subscription
// calls no OnChanged_<Var> and sends no <Var>Changed — those belong to the
// Notify on Change tick alone.
//
// The public rows are Scripting.HorizonCode.{watchVariable,unwatchVariable,
// variable} (Engine/Scripting/HorizonCode.h): target and subscriber are
// Objects. The SUBSCRIBER is passed explicitly, for the reason
// Net.Replication's rows take an entity: a Lua or Python call reaches the
// table without a caller (Ctx::self is 0 for them). Who hears it is the token
// subscriberToken answers.
namespace hc {
    // Runtime::watch tokens as the hosts hand them out: the high half says
    // which frontend, the low half which entity's script, which native class
    // instance (0 for the native module, which has one subscriber per
    // process). The hosts route on it (HcWatchEvents) and sweep a whole kind
    // when that frontend goes away.
    inline constexpr uint64_t kScriptTokenKind   = 1ull;
    inline constexpr uint64_t kNativeTokenKind   = 2ull;
    inline constexpr uint64_t kInstanceTokenKind = 3ull;
    inline uint64_t scriptToken(uint32_t entity)     { return (kScriptTokenKind << 32) | entity; }
    inline uint64_t nativeToken()                    { return kNativeTokenKind << 32; }
    inline uint64_t instanceToken(uint32_t instance) { return (kInstanceTokenKind << 32) | instance; }
    inline bool     isScriptToken(uint64_t t)        { return (t >> 32) == kScriptTokenKind; }
    inline bool     isNativeToken(uint64_t t)        { return (t >> 32) == kNativeTokenKind; }
    inline bool     isInstanceToken(uint64_t t)      { return (t >> 32) == kInstanceTokenKind; }
    inline uint32_t tokenEntity(uint64_t t)          { return static_cast<uint32_t>(t); }
    inline uint32_t tokenInstance(uint64_t t)        { return static_cast<uint32_t>(t); }

    // Who hears a subscription of the object `objectRef` / the entity `entity`
    // (an Object made from an entity has only that): a native class instance
    // itself (onVariableChanged), else the text script on the object's entity
    // (a graph has Notify on Change and Bind Event for itself, so a graph's
    // own watch still reaches its entity's script, as it always did). 0 = nobody.
    uint64_t    subscriberToken(Ctx&, uint32_t objectRef, uint32_t entity);
    // Subscribe `token` to `instance`'s `variable`. False = no runtime, no
    // token, no such instance or no PUBLIC variable of that name (the door Get
    // (Ref) uses). Subscribing twice is one subscription.
    bool        watchToken(Ctx&, uint32_t instance, const std::string& variable, uint64_t token);
    void        unwatchToken(Ctx&, uint32_t instance, const std::string& variable, uint64_t token);
    // The variable's current value as JSON text (the save document's shape:
    // numbers, strings, arrays, structs as objects), "" when it cannot be read
    // for any of watch's reasons. What a handler that wants more than `new`
    // reads.
    std::string valueJson(Ctx&, uint32_t instance, const std::string& variable);

    // ── Host side: the C ABI's entity-addressed forms (queue item 13) ────────
    // `target` is an entity (its class) or 0 for the Game Instance.
    std::string getJson(Ctx&, int target, const std::string& variable);
    // The native module's subscription: one token for the whole module.
    bool        watchNative(Ctx&, int target, const std::string& variable);
    void        unwatchNative(Ctx&, int target, const std::string& variable);
    // The instance `target` stands for (0 = the Game Instance), 0 if none.
    uint32_t    targetInstance(Ctx&, int target);
    // The other way round, for a callback: the entity an owner stands for, 0
    // for the Game Instance (or anything not on an entity).
    uint32_t    sourceEntity(const HorizonCode::Runtime& rt, uint32_t owner);
}

// ── JSON ─────────────────────────────────────────────────────────────────────
// Reading and writing JSON text, addressed by a dotted PATH: "user.name",
// "items[2].id", "" for the document itself. Text in, text out, because that is
// what a typed-pin graph can carry — an in-memory document type would need a
// handle, a lifetime and a way to leak one.
//
// ── Printing (plan C, the `print` row) ───────────────────────────────────────
// The plan's own words were "ehrlich gesagt: erstmal nicht", and this is the
// small honest half of it rather than the whole: text becomes a PDF, and a file
// is handed to whatever the system prints with. Laying out a WIDGET TREE onto
// paper is a different piece of work — a second renderer with a second set of
// units — and is not here.
//
// COURIER, and that is a decision rather than a taste. The wrap has to know how
// wide a line is, and Courier is the one base-14 font where that is a
// multiplication instead of a table of 256 widths: every glyph is 0.6 em. A
// proportional font would need that table, and without it a line of capitals
// runs past the margin — a defect you only see on paper, which is the worst
// place to find one.
//
// The PDF is uncompressed on purpose. It is a few kilobytes either way, and an
// uncompressed one can be read back by a test (and by a person with an editor),
// which is what makes "it wrote a PDF" a checkable claim rather than a hope.
namespace print {
    // Write `text` as a PDF at `path`. Behind `perm::files` and through
    // fs::resolved(), like every other row that names a file. Lines break at
    // '\n' and at the page's own width; pages break by line count. `title` goes
    // into the document's Info dictionary and may be empty.
    bool toPdf(Ctx&, const std::string& path, const std::string& text,
               const std::string& title);
    // Hand a file to the system's printing. Behind `perm::processes`: this is
    // running another program, and the fact that the program is a spooler does
    // not change what the permission is about. True means HANDED OVER, not
    // printed — what the queue does next is between the user and their printer,
    // the same honesty `notify` settled on.
    bool file(Ctx&, const std::string& path);
    // Can this build reach a spooler at all? False on Windows, where printing
    // needs its own piece of work rather than a guess (see the .cpp).
    bool available(Ctx&);
}

// ── SQLite (plan C, the `db` row) ────────────────────────────────────────────
// A real database, for the applications that outgrow `prefs`. SQLite, vendored
// as the amalgamation (see the root CMakeLists) rather than taken from the
// system: macOS ships one, Linux usually does and Windows never, and a script
// row that only exists on two platforms is worse than none.
//
// Two decisions run through everything here:
//
//   RESULTS ARE JSON TEXT. `query` gives back an array of objects, one per row,
//   and the `json` group already owns the readers for that — a pin cannot carry
//   a table, and an in-memory result type would need a handle, a lifetime and a
//   way to leak one. Text is what a typed-pin graph can hold, the same answer
//   the json group itself landed on.
//
//   PARAMETERS ARE A JSON ARRAY, and that is not a convenience. A graph that
//   built its SQL by pasting strings together would be a graph with an
//   injection hole in it, and the person writing it would have no way to know.
//   `?` in the SQL, values in the array, bound by SQLite itself.
//
// Behind `perm::files`, and `open` goes through fs::resolved() like every other
// row that names a path — a database is a file, and the one place a script's
// string becomes a real path is the whole of Block C's model. SQL can name
// files too (`ATTACH DATABASE '/etc/…'`), which no resolved() would ever see;
// an authorizer refuses ATTACH, DETACH and extension loading, so the model has
// no second door.
namespace db {
    // Open (creating it if need be) and hand back a handle. 0 means it did not
    // open: no permission, a path the sandbox refuses, or SQLite could not.
    int  open(Ctx&, const std::string& path);
    void close(Ctx&, int handle);
    // Statements that return no rows: CREATE, INSERT, UPDATE, DELETE, and the
    // pragmas SQLite still allows. `params` is a JSON array bound to the `?`s;
    // "" and "[]" both mean none. False when the statement failed — `lastError`
    // then says why, in SQLite's own words.
    bool exec(Ctx&, int handle, const std::string& sql, const std::string& params);
    // …and the one that does: a JSON array of objects, "[]" when nothing
    // matched, "[]" as well when the statement failed (lastError is how the two
    // are told apart — an error string in place of a result would be a document
    // the json group would happily parse as data).
    //
    // A BLOB column comes back as null, deliberately. JSON has no byte string,
    // and base64 here would be an encoding the graph has no decoder for — a
    // silent lie in the shape of data. Store bytes as text or keep them in a
    // file and put the path in the row.
    std::string query(Ctx&, int handle, const std::string& sql, const std::string& params);
    // Rows the LAST exec changed, and the rowid the last insert made. Both are
    // per connection and both are what a caller needs to say "nothing matched"
    // apart from "it worked".
    int         changes(Ctx&, int handle);
    double      lastInsertId(Ctx&, int handle);
    // Why the last call on this connection failed, or "". Unpermissioned like
    // the HTTP readers: it answers about work this application already did.
    std::string lastError(Ctx&, int handle);

    // ── Host side (not script rows) ──────────────────────────────────────────
    // Close every connection. Belongs at shutdown beside http::shutdown(), and
    // wherever the grants are cleared: a handle that outlived its permission
    // would be a path the script may no longer open, still open.
    void closeAll();
    // More than this many connections at once and `open` refuses. An
    // application with sixteen databases open has a design problem, not a
    // limit problem.
    inline constexpr int kMaxConnections = 16;
    // A result longer than this is cut off rather than built: a SELECT without a
    // WHERE on a large table would otherwise turn one graph node into a string
    // the size of the database. It is not silent — `lastError` says the result
    // was truncated, which is the difference between a short answer and a wrong
    // one. LIMIT is how a caller asks for less on purpose.
    inline constexpr int kMaxRows = 10000;
}

// ── Timers (plan C) ──────────────────────────────────────────────────────────
// HorizonCode has always had Delay, which is a graph standing still until a
// moment passes. That is not a timer: a clock, an autosave and a poll all want
// something to happen AGAIN, without a graph parked in a wait. `after` fires
// once, `every` fires until somebody stops it, and both hand back a handle that
// arrives with the event — the same shape fs.watch and the HTTP ticket have,
// and the reason two timers in flight can be told apart.
//
// No permission. A timer cannot read anything, start anything or reach
// anywhere; the worst it can do is fire, and what it fires is this
// application's own graph.
//
// Delivery is the host's, in the frame, like every other event here — a timer
// that ran a graph from somewhere else would be running script code in the
// middle of whatever the frame was doing.
namespace timer {
    // Fire once, `seconds` from now. 0 means it did not start: too many timers
    // already, or an interval that is not a real length of time.
    int  after(double seconds);
    // …and again every `seconds`, until `cancel`. The repeat is measured from
    // the moment it FIRED, not from when it was due: an application that was
    // away for five seconds owes its 100 ms timer one tick, not fifty. Fifty
    // would arrive as a burst that does the same work fifty times over, which
    // is never what a repeating timer was asked for.
    int  every(double seconds);
    // False when the handle is unknown — already fired (a one-shot), already
    // cancelled, or never given out. A caller cannot act differently on those,
    // so they answer the same.
    bool cancel(int handle);
    bool active(int handle);
    // How long until the next one is due, or a negative number when none is.
    // The host uses it to shorten its idle wait: the loop wakes on a 100 ms
    // heartbeat, so without this a clock in this engine is a clock that runs up
    // to a tenth of a second late on every tick.
    double nextDueSeconds();

    // ── Host side (not script rows) ──────────────────────────────────────────
    void poll(double dtSeconds);
    // The frame loop drains this and fires OnTimer, for the same reason it
    // drains finished HTTP tickets and file changes.
    bool takeFired(int& handle);
    // Drop every timer. Belongs at shutdown, beside http::shutdown() and
    // fs::clearWatches(): a timer left standing would keep asking a runtime
    // that has stopped listening.
    void cancelAll();
    // Beyond this many the row refuses rather than letting one line of script
    // turn into an unbounded per-frame cost, and below this interval a repeat
    // is a busy loop wearing a timer's clothes.
    inline constexpr int    kMaxTimers          = 64;
    inline constexpr double kMinIntervalSeconds = 0.001;
}

// Every getter takes the value to return when the path is missing, the type is
// wrong or the text does not parse. None of them throw and none of them log:
// asking a document whether it has something is a normal thing to do.
namespace json {
    std::string getString(Ctx&, const std::string& text, const std::string& path,
                          const std::string& fallback);
    double      getNumber(Ctx&, const std::string& text, const std::string& path, double fallback);
    bool        getBool  (Ctx&, const std::string& text, const std::string& path, bool fallback);
    bool        has      (Ctx&, const std::string& text, const std::string& path);
    // Elements at `path` when it names an array, else 0. Lets a graph walk
    // "items[0]", "items[1]", … without guessing where to stop.
    int         count    (Ctx&, const std::string& text, const std::string& path);
    // Setters return the WHOLE document as new text. Missing intermediate
    // objects are created; a path through something that is not an object (or
    // text that does not parse) returns the input unchanged.
    std::string setString(Ctx&, const std::string& text, const std::string& path,
                          const std::string& value);
    std::string setNumber(Ctx&, const std::string& text, const std::string& path, double value);
    std::string setBool  (Ctx&, const std::string& text, const std::string& path, bool value);
}

// ── Preferences ──────────────────────────────────────────────────────────────
// Small persistent settings: window position, last folder, "don't show this
// again". Deliberately NOT the save system — that one is shaped by a
// SaveGameTemplate asset and belongs to a game's progress, while these are
// key/value scraps an application accumulates. Stored as one JSON file inside
// the same sandbox the fs group uses, kept in memory: a change is written at
// most once per kFlushIntervalSeconds (poll, from the frame loop), on quit
// (flush, from the hosts) and on an explicit save() — never per set, which a
// slider dragged every frame would turn into sixty writes a second (owner
// answer 80). A crash loses at most the last interval.
namespace prefs {
    std::string getString(Ctx&, const std::string& key, const std::string& fallback);
    double      getNumber(Ctx&, const std::string& key, double fallback);
    bool        getBool  (Ctx&, const std::string& key, bool fallback);
    void        setString(Ctx&, const std::string& key, const std::string& value);
    void        setNumber(Ctx&, const std::string& key, double value);
    void        setBool  (Ctx&, const std::string& key, bool value);
    bool        has      (Ctx&, const std::string& key);
    bool        remove   (Ctx&, const std::string& key);
    void        clear    (Ctx&);
    // Write pending changes now. False without a sandbox or when the write failed;
    // true when there was nothing to write.
    bool        save     (Ctx&);

    // ── Host side (not script rows) ──────────────────────────────────────────
    // The frame loop: writes when something changed and the interval is up.
    void poll(double dtSeconds);
    // Quit, and a sandbox root about to move: write what is pending.
    void flush();
    inline constexpr double kFlushIntervalSeconds = 2.0;
}

// ── Player settings: what a settings menu changes ────────────────────────────
// The player's own choices over the project's: stick deadzone, stick look
// speed and invert, VSync, fullscreen, volume. Each value is OPTIONAL — "never
// chosen" means the project's (or the application's) own, so a project that
// changes its defaults later still reaches every player who did not override
// them. The same reasoning as the binding overrides (input.rebindBegin).
//
// The public face is Engine::Settings (Graphics, Audio, Display, Controls);
// what lives here is the store and its persistence, with a few setters still
// filed under their old groups (input::setStickDeadzone, camera::…, app::setVSync).
//
// Changes apply AT ONCE, through the Host the application installs, and last
// for the session. save() writes them to prefs (one key, "settings", holding
// a JSON object) and the application loads and applies them at start-up.
// Nothing is written until save — the same contract as input.saveBindings, so
// a menu's slider does not hit the disk on every step of a drag.
namespace settings {
    // One display mode in pixels (Window::DisplayModeInfo, without HE_Core's window).
    struct DisplayMode
    {
        int   width = 0, height = 0;
        float refreshRate = 0.0f;
        bool operator==(const DisplayMode& o) const
        { return width == o.width && height == o.height && std::fabs(refreshRate - o.refreshRate) < 0.01f; }
    };
    struct Values
    {
        std::optional<float> stickDeadzone;           // 0..0.9
        std::optional<float> stickSensitivityScale;   // 0.05..10
        std::optional<bool>  stickInvertY;
        std::optional<float> mouseSensitivityScale;   // 0.05..10, on every rig's own mouse sensitivity
        std::optional<bool>  mouseInvertY;
        std::optional<bool>  vsync;
        std::optional<HE::WindowMode> windowMode;
        // Exclusive fullscreen's mode; applied only while windowMode is Fullscreen.
        std::optional<DisplayMode>    resolution;
        // The player's gain per bus, a FACTOR on the mixer's own (1 = as authored).
        std::map<std::string, float> volumes;          // bus → 0..2, kMaster = master
        // The player's graphics choice (HE::QualityPreset, ProjectSettings.h): a
        // named preset, then single values over it (HE::qualityFieldName). Both
        // empty = the project's own graphics, untouched. A preset chosen after
        // single values replaces them. "Custom" is never stored: it is what the
        // values read as once a single value has moved off a preset.
        std::optional<std::string>   qualityPreset;     // "Low" … "Ultra"
        std::map<std::string, float> quality;           // field name → value
        // Automatic quality (HE::QualityGovernor): the player's own switch. Unset = what
        // the project says (ProjectAutoQuality::enabled). Choosing a preset sets it to
        // false — a fixed preset and automation exclude each other.
        std::optional<bool>          autoQuality;
        std::optional<std::string> upscaler;           // kUpscalers: "Off", "FSR", "DLSS", "XeSS", "MetalFX"
        std::optional<std::string> upscalerMode;       // kUpscalerModes: "NativeAA" … "UltraPerformance"
        std::optional<int>         frameGeneration;    // frames shown per rendered one, 1 = off, up to 6
        std::optional<bool>        frameGenerationDynamic;   // NVIDIA dynamic MFG: frameGeneration is the most per frame
        std::optional<std::string> lowLatency;         // kLowLatencyModes: "Off", "On", "OnBoost" (NVIDIA Reflex)
    };
    // What the renderer the game runs on can do, asked at call time (a backend
    // can load its upscaler runtime after the window is up).
    struct GraphicsSupport
    {
        bool fsr = false, dlss = false, xess = false, metalFX = false;
        bool renderScale = false;        // the backend sizes its scene targets by the scale
        int  maxFrameGeneration = 1;     // 1 = no frame generation (FSR's, with FSR as the upscaler)
        int  maxFrameGenerationDLSS = 1; // NVIDIA DLSS-G's, with DLSS as the upscaler
        int  maxFrameGenerationXeSS = 1; // Intel XeSS-FG's, with XeSS as the upscaler
        bool dynamicFrameGenerationDLSS = false; // NVIDIA dynamic multi frame generation, with DLSS
        bool reflex = false;             // NVIDIA Reflex low latency (Streamline on an NVIDIA GPU)
        bool antiLag = false;            // AMD Anti-Lag 2 (an AMD GPU whose driver offers it)
    };
    inline constexpr const char* kLowLatencyModes[] = { "Off", "On", "OnBoost" };
    // The upscaler names (the AAMethod each stands for) and the quality modes,
    // with the per-axis render scale ffx_upscale.h documents for each.
    inline constexpr const char* kUpscalers[]     = { "Off", "FSR", "DLSS", "XeSS", "MetalFX" };
    inline constexpr const char* kUpscalerModes[] = { "NativeAA", "Quality", "Balanced", "Performance",
                                                      "UltraPerformance" };
    inline constexpr const char* kMaster   = "Master";
    inline constexpr const char* kPrefsKey = "settings";

    // What the application offers. The base values are what a setting falls
    // back to when the player never chose it — the configured VSync, the app's
    // deadzone — so the getters can answer and reset() can go back to them.
    // Every hook may be empty (a test, an application without a window).
    struct Host
    {
        float stickDeadzone = 0.15f;
        bool  vsync         = true;
        HE::WindowMode windowMode = HE::WindowMode::Windowed;
        std::function<void(float)> applyStickDeadzone;
        std::function<void(bool)>  applyVSync;
        // The window mode in force, and the exclusive mode with it (only ever
        // given with Fullscreen; nullopt = desktop fullscreen).
        std::function<void(HE::WindowMode, const std::optional<DisplayMode>&)> applyDisplay;
        // The modes of the display the window is on, and the window's own size
        // (with the display's rate) for resolution() outside exclusive fullscreen.
        std::function<std::vector<DisplayMode>()> displayModes;
        std::function<DisplayMode()>              windowResolution;
        // One bus (kMaster = master) whose player gain changed. nullopt = the
        // player no longer sets it: factor 1. Only the buses that changed are
        // called; the mixer's own fader (project value, a script's fade) is not
        // touched — the two multiply (AudioEngine::setBusPlayerGain).
        std::function<void(const std::string& bus, std::optional<float> volume)> applyVolume;
        // The project's buses (AudioBusConfig names, without Master).
        std::function<std::vector<std::string>()> buses;
        // The project's graphics and shadows, as the application holds them when it
        // installs: what the quality rows fall back to and what reset() returns to.
        HE::ProjectGraphics       baseGraphics;
        HE::ProjectShadowSettings baseShadows;
        // The graphics + shadows the player's choice comes to (base, then preset,
        // then single values; `enabled` on, `preset` = what the values read as).
        // Called at install when the player chose anything, after every change to
        // the quality values, and when reset() takes them back (with the base).
        // The application puts them where its renderer push reads them.
        std::function<void(const HE::ProjectGraphics&, const HE::ProjectShadowSettings&)> applyQuality;
        // Automatic quality: what the project says, and whether this application can run
        // it at all. Only the exported game says yes: a controller that moves quality by
        // the frame time must not run in the editor, whose frames every comparison there
        // depends on. Where it is false the auto rows answer "off" and setAutoQuality
        // refuses (logged).
        HE::ProjectAutoQuality baseAuto;
        bool                   autoQualityAvailable = false;
        // The project's upscaler (kUpscalers name, "Off" when its AA is none)
        // and render scale, for the getters before the player chooses.
        std::string upscaler    = "Off";
        float       renderScale = 1.0f;
        int         frameGeneration = 1;   // the project's (config "FrameGeneration"), 1 = off
        bool        frameGenerationDynamic = false;   // the project's (config "FrameGenerationDynamic")

        // Empty = nothing is supported (a test, an application without a renderer).
        std::function<GraphicsSupport()> graphicsSupport;
    };
    // install applies every value once (the start-up apply); uninstall only
    // drops the hooks. The values stay — the camera rig keeps reading them.
    void install(Host host);
    void uninstall();
    bool installed();

    // prefs → values, applied through the host when one is installed (else
    // install applies them when it comes). Replaces what was held,
    // so a play session in the editor starts from what was saved rather than
    // from the last session's unsaved changes. False when the stored text is
    // not an object; the values are then the defaults.
    bool          load();
    const Values& values();
    // Replace in memory and apply (tests, and load paths that already hold one).
    void          set(const Values& v);

    std::string toJson(const Values& v);
    bool        fromJson(const std::string& json, Values& out);

    // ── Audio ──
    // The player's gain on a mixer bus, kMaster ("Master") for everything at
    // once; 0..2, multiplied with the bus's own fader. volume() answers the
    // player's value, 1 (as authored) when never set. buses() is Master and
    // then the project's buses.
    void  setVolume(const std::string& bus, float volume);
    float volume(const std::string& bus);
    std::vector<std::string> buses();

    // ── Display ──
    // The window mode applies at once (the editor's Play records it only). A
    // resolution is exclusive fullscreen's: refused (false, logged) for a mode
    // availableResolutions() does not list, and in Windowed / Borderless
    // ignored (debug log, false). resolution() is the chosen mode in Fullscreen,
    // else the window's own size; zeros without a host.
    void        setWindowMode(HE::WindowMode mode);
    HE::WindowMode windowMode();
    bool        setResolution(const DisplayMode& mode);
    DisplayMode resolution();
    std::vector<DisplayMode> availableResolutions();

    // ── Mouse look (the rig controller reads values() itself) ──
    // A scale on every rig's own mouse sensitivity (1 = as designed, 0.05..10),
    // and invert Y over the mouse's pitch (off until chosen).
    void  setMouseSensitivityScale(float scale);
    float mouseSensitivityScale();
    void  setMouseInvertY(bool invert);
    bool  mouseInvertY();
    // ── Graphics quality (HE::QualityPreset) ──
    // The player's choice, applied through Host::applyQuality and kept by save().
    // A preset name is case-insensitive ("Low", "Medium", "High", "Ultra");
    // "Custom" is accepted and changes nothing (the values stay as they are),
    // anything else logs and answers false. A single value is one of
    // qualityFields() — bools as 0/1, ints as numbers, clamped into the field's
    // range; an unknown name logs and answers false. Choosing a preset drops the
    // single values chosen before it.
    bool setQualityPreset(const std::string& name);
    // What the effective values read as: a preset name, or "Custom".
    std::string qualityPreset();
    std::vector<std::string> qualityPresetNames();   // Low … Ultra, Custom
    bool  setQualityValue(const std::string& field, float value);
    // 0 for an unknown field (logged). Without a host, the field's default.
    float qualityValue(const std::string& field);
    std::vector<std::string> qualityFields();

    // ── The same settings as levels: Low … Ultra per area ──
    // `setting` is a QualitySetting (the built-in enum), `level` a QualityLevel
    // (Low 0, Medium 1, High 2, Ultra 3, Custom 4); both travel as ints. A graph
    // switches on the answer with Switch on Enum.
    //   qualityLevel  what the area reads as: the preset row its values equal,
    //                 else Custom (tie-break: see HE::qualityLevelOf).
    //   setQualityLevel  writes that area from the level's preset row, over the
    //                 player's other choices; Overall is the preset. Custom keeps
    //                 what is there and answers true. False (logged) for a setting
    //                 or level out of range.
    int  qualityLevel(int setting);
    bool setQualityLevel(int setting, int level);

    // ── Automatic quality ──
    // The game moves its OVERALL level by itself to hold the project's target frame
    // rate (HE::QualityGovernor: smoothed frame time, a step per few seconds, no
    // pumping). Layers over the preset: project values → the governor's level →
    // the player's preset (which ends automation) → the player's single values, so
    // an area the player pinned stays pinned. The governor's level is never saved.
    //   autoQuality         is it running now
    //   setAutoQuality      switch it on or off (saved by Save Settings). On, it starts
    //                       from the project's overall preset; the player's own preset
    //                       is dropped, their single values stay. False and logged where
    //                       the application cannot run it (the editor).
    //   autoQualityLevel    the governor's level as a QualityLevel (Low … Ultra), Custom
    //                       when automation is off
    //   tickAutoQuality     the game calls this once a frame with the real frame time
    bool autoQuality();
    bool setAutoQuality(bool on);
    int  autoQualityLevel();
    void tickAutoQuality(float realFrameSeconds);
    // Persist everything above (NOT the bindings — input.saveBindings) and
    // answer whether the prefs file took it. Nothing chosen removes the key.
    bool  save();
    // Back to the project's values, applied at once. Not saved until save().
    void  resetToDefaults();

    // Upscaling and frame generation. The lists answer what THIS machine can
    // run; a setter given something else warns and changes nothing. The game
    // reads the choice every frame (aaMethodFor / renderScaleFor), so it applies
    // at once; Save Settings keeps it. The editor's Play records it only.
    std::vector<std::string> upscalers();            // available ones, "Off" first
    bool        isUpscalerAvailable(const std::string& name);
    void        setUpscaler(const std::string& name);
    std::string upscaler();                          // effective; "Off" when the choice is not available here
    std::vector<std::string> upscalerModes();        // NativeAA only when the backend has no render scale
    void        setUpscalerMode(const std::string& mode);
    std::string upscalerMode();
    std::vector<int> frameGenerationModes();         // multipliers above 1, empty = none
    bool        isFrameGenerationAvailable();
    void        setFrameGeneration(int multiplier);  // 1 = off
    int         frameGeneration();                   // effective; 1 when the choice is not available here
    // NVIDIA dynamic multi frame generation (DLSS as the upscaler): the multiplier follows the display's rate per frame,
    // frameGeneration() the most it may use. Off where it does not run.
    bool        isFrameGenerationDynamicAvailable();
    void        setFrameGenerationDynamic(bool on);
    bool        frameGenerationDynamic();            // effective
    // Low latency: NVIDIA Reflex "Off", "On", "OnBoost" where Reflex runs (an NVIDIA GPU with Streamline), AMD Anti-Lag 2
    // "Off", "On" where it runs (an AMD GPU and driver), else none. Default On; with DLSS frame generation the renderer
    // keeps Reflex at least On.
    std::vector<std::string> lowLatencyModes();
    bool        isLowLatencyAvailable();
    void        setLowLatency(const std::string& mode);
    std::string lowLatency();                        // effective; "Off" where Reflex does not run
    int         lowLatencyModeFor();                 // the renderer push: 0 off, 1 on, 2 on + boost
    // For the renderer push, not rows: the configured AAMethod / render scale
    // with the player's choice over them (unchanged when they chose nothing).
    int   aaMethodFor(int configuredMethod);
    float renderScaleFor(float configuredScale);
    // The kUpscalers name of an AAMethod, "Off" for one that is no upscaler (for Host::upscaler).
    const char* upscalerNameOf(int aaMethod);
}

// ── Hardware (Thema 337) ─────────────────────────────────────────────────────
// What machine the game runs on, for a settings screen or an "about" box. All reads: the values come
// from HE::hardwareInfo (Diagnostics/HardwareInfo.h) - detected once at start-up, the GPU from the
// renderer, the display from the window system. Type and model names and sizes only; nothing here
// identifies the machine or the person, and nothing is sent anywhere. A value the machine could not
// tell reads as "" (text) or 0 (numbers), never as a guess.
namespace hardware {
    std::string cpuName();
    int         cpuCores();          // physical cores; 0 = unknown
    int         cpuThreads();        // logical processors
    std::string cpuArch();           // "x64", "arm64", "x86"
    int         ramTotalMB();
    int         ramFreeMB();         // available right now
    std::string gpuName();
    std::string gpuVendor();
    std::string gpuDriver();
    int         gpuVramMB();         // dedicated video memory; 0 = unknown
    std::string graphicsApi();       // the API the renderer runs on: D3D11, D3D12, OpenGL, Vulkan, Metal, Software
    std::string osName();
    std::string osVersion();
    int         displayWidth();      // the display the window is on
    int         displayHeight();
    float       displayRefreshHz();
    float       displayScale();      // OS content scale, 1.25 = 125 %
    std::string displayName();
    bool        hasBattery();
    bool        onBattery();         // a battery exists AND the machine runs on it
    std::string summary();           // the main facts, one line per group
    // What preset this machine can probably carry ("Low" ... "Ultra"), from the numbers above, and
    // the numbers it came from. A suggestion for a settings screen: nothing applies it by itself.
    std::string recommendedPreset();
    std::string recommendedPresetReason();
    // Every graphics adapter of the machine (hardware.gpu* above describes the one in use). gpuIds() are the
    // stable ids a GPU choice is saved with ("10de:2786:0"), gpuNames() the display names in the same order,
    // gpuAt(i) one adapter as a text line ("NVIDIA GeForce RTX 4070 (12010 MB, driver 621.01)", "" past the
    // end), activeGpuId() the id of the one the renderer runs on ("" before a renderer exists).
    int                       gpuCount();
    std::vector<std::string>  gpuNames();
    std::vector<std::string>  gpuIds();
    std::string               gpuAt(int index);
    std::string               activeGpuId();
    // Which graphics card the game starts on. The choice is an id from gpuIds() ("" = the system's default
    // card), kept for the NEXT start: the card a running game uses never changes under it. setPreferredGpu
    // answers false for an id that is not in gpuIds(), and for a choice that could not be saved.
    // gpuChoiceNote() says in a sentence what came of the choice at this start ("the chosen graphics card
    // (10de:2786:0)", "... was not found; the system's default graphics card runs instead", "OpenGL cannot
    // choose the graphics card"). A backend or a platform that cannot choose is told there, not hidden.
    std::string               preferredGpu();
    bool                      setPreferredGpu(const std::string& id);
    std::string               gpuChoiceNote();
    // The displays that are connected right now. displayCount() and displayNames() list them, displayAt(i)
    // describes one ("DELL U2723QE (3840x2160 @ 60 Hz, scale 1.50, primary, current)", "" past the end),
    // currentDisplayIndex() is the one the window is on (-1 when unknown) and follows the window as it is dragged
    // to another monitor. displayWidth/Height/Name above always describe the current one.
    int                       displayCount();
    std::vector<std::string>  displayNames();
    std::string               displayAt(int index);
    int                       currentDisplayIndex();
    // One HardwareProperty (Diagnostics/HardwareInfo.h) as text.
    std::string              info(int property);
}

// ── Date and time ────────────────────────────────────────────────────────────
// The WALL clock, unlike the time group, which is the game's. An application
// showing "last saved 14:32" needs the one that keeps running when the game is
// paused and matches what the operating system says.
namespace datetime {
    // Seconds since the Unix epoch, with the fraction (Thema 360: sub-second).
    // A double, and a Double pin in the registry: a Float pin cannot hold it
    // (128 s steps at today's epoch).
    double      now(Ctx&);
    // strftime format ("%Y-%m-%d %H:%M:%S" and friends), in LOCAL time, or in
    // UTC with `utc` (the same instant, only the decomposition differs).
    std::string format(Ctx&, double epochSeconds, const std::string& fmt, bool utc = false);
    // Individual fields of the local (or UTC) time, since a graph pulling one
    // number out of a formatted string is a parser nobody wanted to write.
    int         year  (Ctx&, double epochSeconds, bool utc = false);
    int         month (Ctx&, double epochSeconds, bool utc = false);   // 1..12
    int         day   (Ctx&, double epochSeconds, bool utc = false);   // 1..31
    int         hour  (Ctx&, double epochSeconds, bool utc = false);   // 0..23
    int         minute(Ctx&, double epochSeconds, bool utc = false);   // 0..59
    int         second(Ctx&, double epochSeconds, bool utc = false);   // 0..60 (leap second)
    int         weekday(Ctx&, double epochSeconds, bool utc = false);  // 0 = Sunday
}
// ── Savegames: one ACTIVE, template-shaped save document ─────────────────────
// A save is { id, templateRef, fields, entities }: its fields are declared by a
// SaveGameTemplate asset (typed, with defaults — so scripts never have to
// remember what lives where; save.fields() and the editor's field dropdowns
// enumerate them), and serialized entity state (SaveStateComponent) is appended
// under entity UUIDs. Exactly one save is active at a time.
//
// create()/load() and every field accessor work purely IN MEMORY — only
// write()/list()/exists()/remove() touch disk (Saves/<id>.json under the fs
// sandbox; write is atomic temp+rename). Ids are restricted to
// [A-Za-z0-9_-]+ so they round-trip as filenames. Failures are LOUD: a call
// without an active save, an unknown field, or a type mismatch logs and
// returns false / the default — never silently.
namespace save {
    // App hooks.
    void setDefaultTemplate(const std::string& contentRelPath); // editor: .heproj; game: hcfg
    std::string defaultTemplate();

    // Lifecycle. create() seeds the fields from the template's defaults
    // (explicit `templatePath` empty → the project default; none configured →
    // fail). load() reads Saves/<id>.json, resolves the template it names and
    // re-validates every stored field against it (unknown/missing template =
    // loud failure). Both replace the previously active save.
    bool create(const std::string& id, ::ContentManager* cm,
                const std::string& templatePath = {});
    bool load(const std::string& id, ::ContentManager* cm);
    bool write();                    // persist the active save (atomic)
    void close();                    // drop the active save (PIE stop / project switch)
    std::string activeId();          // "" = none
    // Counts every create/load that made a document active (Storage::SaveGame::Save
    // holds it: a handle from an older document is no longer valid). 0 = none yet.
    int  generation();

    // Disk queries (independent of the active save).
    std::vector<std::string> list(); // ids of every save under Saves/
    bool exists(const std::string& id);
    bool remove(const std::string& id);

    // Template introspection: the active save's field names.
    std::vector<std::string> fields();

    // Typed field access, validated against the template. getNumber/setNumber
    // cover Float, Int and Enum fields (int-backed); Vec2/Color/Transform
    // fields are reachable by wrapping them in a struct field.
    bool        setNumber(const std::string& field, float v);
    float       getNumber(const std::string& field, float def);
    bool        setString(const std::string& field, const std::string& v);
    std::string getString(const std::string& field, const std::string& def);
    bool        setBool(const std::string& field, bool v);
    bool        getBool(const std::string& field, bool def);
    // Vec3 and Enum fields by their own type (Thema 360, Storage.md).
    bool        setVec3(const std::string& field, const glm::vec3& v);
    glm::vec3   getVec3(const std::string& field, const glm::vec3& def);
    bool        setEnum(const std::string& field, int v);
    int         getEnum(const std::string& field, int def);
    bool               setStructV(const std::string& field, const HorizonCode::Value& v);
    HorizonCode::Value getStructV(const std::string& field);
    // JSON text form of a Struct field (the save file's own encoding) — the
    // C++ GameLogic boundary, which has no Value type. Same validation.
    bool        setStructJson(const std::string& field, const std::string& json);
    std::string getStructJson(const std::string& field);      // "" on failure

    // Entity-state section (SaveStateComponent, see entity.saveState /
    // applySavedState): an opaque JSON object per entity UUID.
    bool        setEntityState(const std::string& uuid, const std::string& json);
    std::string entityState(const std::string& uuid);   // "" = none
    bool        hasEntityState(const std::string& uuid);

    // Play-mode gate for the entity-state API (the SceneSerializer owns
    // edit-mode persistence): set by the editor's PIE toggle and the game.
    void setPlayMode(bool inPlay);
    bool inPlayMode();
}

// ── Trails in snow and sand ──────────────────────────────────────────────────
// What walks, drives and drags over snow or sand leaves a mark that heals with the weather (Thema 328;
// Trails/TrailField.h). Two verbs, and they differ on purpose:
//   footprint / press   a pit and nothing else: a boot, a paw, a wheel set down.
//   drag                a groove dragged along a segment WITH the displaced material heaped along both sides: a sled,
//                       a plough, a foot dragged through, a tyre that digs in. Call it every frame with the last and
//                       the new position (a fast mover leaves a line, not dots).
// `surface` picks the healing and the look: 0 snow, 1 sand. Depth and heap height are 0..1 (1 = as deep as the
// surface goes; the ground follows by TrailSettings::displacementMeters, 0.3 m, where the landscape refines its
// chunks, otherwise the mark is a shading effect only). x/z are world metres, yaw degrees around +Y (0 = +X). The field's
// texel is 0.25 m: a footprint narrower than about 0.4 m hardly registers, make boots and paws at least that wide.
// Without a world these do nothing and the queries answer 0.
namespace trail {
    void  footprint(Ctx&, float x, float z, float length, float width, float yawDegrees, float depth, int surface);
    void  press(Ctx&, float x0, float z0, float x1, float z1, float radius, float depth, int surface);
    void  drag(Ctx&, float x0, float z0, float x1, float z1, float radius, float depth,
               float bermWidth, float bermHeight, int surface);
    // How deep it is pressed here, 0..1 (0 on a heap and on untouched ground): what footstep audio and tracking read.
    float depthAt(Ctx&, float x, float z);
    // The ground's offset in metres: negative in a pit, positive on a heap, 0 untouched.
    float heightAt(Ctx&, float x, float z);
    void  clear(Ctx&);
    // Into / out of the ACTIVE save (save.create / save.load first): the entity-state slot "__trails__". load() applies
    // `elapsedSeconds` of healing in one go (game time since the save was written, capped at a day, with the current
    // weather); a save written on clean ground clears the trails. False without an active save or for a damaged slot.
    bool  save(Ctx&);
    bool  load(Ctx&, float elapsedSeconds);
    int   pageCount(Ctx&);
}

// ── C++ GameLogic services (HorizonGameServices.h) ───────────────────────────
// Fill the C-ABI tables a GameLogic library receives via HE_SetEngineServicesV2.
// `binding` must outlive the tables' use (the app owns both).
//
// The two handle kinds are deliberately different. `world` and `physics` are
// RESOLVERS, called per bridge call: both are rebuilt on a scene switch (the
// bodies belong to the world that is going away), and a raw pointer to either
// would be a dangling one in the game library's hands the moment a level
// changed. `content` is a raw pointer because the ContentManager belongs to the
// Application and survives every scene switch.
struct GameServicesBinding
{
    std::function<HorizonWorld*()> world;     // may return null (calls then no-op loud)
    std::function<PhysicsWorld*()> physics;   // may return null (physics rows then neutral)
    ContentManager*                content = nullptr;
    // A resolver like `world`: the anti-cheat host belongs to a SESSION, and a
    // module that kept a raw pointer would hold one past the session's end.
    // Null (unbound, or resolving to null) = anti-cheat OFF for the module —
    // readers neutral, check passes, the rest no-ops.
    std::function<HE::AntiCheat::AntiCheatHost*()> antiCheat;
    // The HorizonCode side, resolvers like `world`: the runtime and the entity
    // host the hc table reads and subscribes through. Unbound = the hc rows
    // answer their neutral default (nothing watched, "" read).
    std::function<HorizonCode::Runtime*()> runtime;
    std::function<EntityHost*()>           entities;
};
void fillSaveServices(::HeSaveServices& out, GameServicesBinding* binding);
void fillPhysicsServices(::HePhysicsServices& out, GameServicesBinding* binding);
// Input is a process-global snapshot, so this one needs no binding at all —
// `binding` is taken anyway so the three fill functions read the same at the
// call site and a later input service that DOES need the world can be added
// without changing every caller.
void fillInputServices(::HeInputServices& out, GameServicesBinding* binding);
// Content reaches the ContentManager through `binding->content` — the raw
// pointer, for the reason the struct's comment gives.
void fillContentServices(::HeContentServices& out, GameServicesBinding* binding);
// Anti-cheat resolves per call through `binding->antiCheat`, like the world.
void fillAntiCheatServices(::HeAntiCheatServices& out, GameServicesBinding* binding);
// The multiplayer table (docs/gameplay-replication-plan.md §7). Same shape and
// same lifetime rule as the one above: the binding resolves the session per
// call, so a session that ends leaves nothing dangling in a module's hands.
void fillNetServices(::HeNetServices& out, GameServicesBinding* binding);
// HorizonCode variables (watch/unwatch/read), through the same hc::* the
// registry rows use. Resolves runtime and entity host per call.
void fillHcServices(::HeHcServices& out, GameServicesBinding* binding);

// ── Scene transitions (process-global request queue; the app executes) ────────
// load() requests a full deferred world switch at a safe frame boundary;
// loadAdditive() streams another scene INTO the running world (returns a zone id
// so it can be unloaded again) — together they give seamless level transitions:
// additively load the next zone, move the player, unload the zone behind.
// `hidden` defers presentation: a hidden zone loads with its meshes invisible
// until showZone; a hidden level PRELOADS in the background and swaps in on
// activate(). Zone queries (loaded zones, their scene + position) read a
// process-global zone table the app maintains after executing requests.
// Editor PIE consumes the requests with a notice (game-runtime feature).
namespace scene {
    void load(const std::string& scenePath, bool hidden = false);
    // `position` places the zone's root when it loads (unwired/zero = as
    // authored — the merge root is a fresh identity entity, so zero is a no-op).
    int  loadAdditive(const std::string& scenePath, bool hidden = false,
                      const glm::vec3& position = glm::vec3(0.0f)); // → zone id
    void unloadZone(int zone);
    void activate();   // swap in the level preloaded with load(path, hidden=true)
    // Queued variants of show/hide/move — they order correctly with a load
    // requested the SAME frame (the direct setters below only see zones that
    // already finished loading).
    void requestZoneVisible(int zone, bool visible);
    // Show Zone / Hide Zone as two callees rather than one with a bool: the
    // registry rows below expose them as separate functions, and ApiFn::cppCall
    // has to name a function whose signature matches that row's params exactly
    // (a shared requestZoneVisible would drop the bool that tells them apart).
    void showZone(int zone);
    void hideZone(int zone);
    void requestZonePosition(int zone, const glm::vec3& p);

    // ── Zone queries / control (direct; operate on the app-maintained table) ──
    std::vector<int>         loadedZones();
    std::string              zoneScene(int zone);            // "" unknown
    glm::vec3                zonePosition(Ctx&, int zone);   // the zone root's position
    // Moves the zone root, then REBUILDS the zone's physics bodies from where
    // their entities now are: a body is baked once and nothing re-derives it
    // when an ancestor moves, so without the rebuild a moved zone would render
    // at its new place and collide at its old one. Costs the velocity of any
    // dynamic body in the zone — the rebuild tears the old one down first.
    void                     setZonePosition(Ctx&, int zone, const glm::vec3& p); // move the whole zone
    void                     setZoneVisible(Ctx&, int zone, bool visible);        // flip its meshes
    // Every scene the game can load: the packed scene index in shipped builds,
    // a project scan (.hescene, project-relative) in dev builds.
    std::vector<std::string> availableScenes(Ctx&);
    bool                     hasPendingLevel();              // a hidden load awaits activate()

    // ── App hooks ─────────────────────────────────────────────────────────────
    // What a queued Request asks the app to do. The app dispatch (game runtime and
    // editor PIE) switches on Request::kindOf() instead of repeating the raw numbers.
    enum class RequestKind : int
    {
        Switch       = 0,  // full world switch — or, with hidden, a background PRELOAD
        Additive     = 1,  // additive zone load
        UnloadZone   = 2,  // unload an additive zone
        Activate     = 3,  // present the level preloaded by Switch + hidden
        ZoneVisible  = 4,  // show/hide a zone (queued so it orders after a load)
        ZonePosition = 5,  // move a zone (queued so it orders after a load)
    };
    struct Request
    {
        // Stays `int` on the wire: the numbering is the queue's public contract
        // (test_engine_api.cpp asserts it) and RequestKind is the typed view of it.
        int         kind = 0;
        std::string path;
        int         zone = 0;
        bool        hidden = false;                 // load: defer presentation
        bool        flag = false;                   // ZoneVisible: target visibility
        glm::vec3   pos{ 0.0f };                    // Additive: placement; ZonePosition: target
        RequestKind kindOf() const { return static_cast<RequestKind>(kind); }
    };
    std::vector<Request> takeRequests();
    struct ZoneInfo { std::string path; uint32_t root = 0; std::vector<uint32_t> entities; };
    void            noteZoneLoaded(int zone, ZoneInfo info);
    void            noteZoneUnloaded(int zone);
    void            clearZones();          // world switched — zones are gone
    const ZoneInfo* zoneInfo(int zone);    // nullptr unknown
    // A zone loadAdditive handed out whose load is queued or being executed:
    // Zone.isValid is true from the frame that asks for it, not one frame later.
    bool            isZonePending(int zone);
    void            notePendingLevel(bool pending);
    // The well-known scene-index name (packed under sceneUuidForPath(this)).
    inline const char* kSceneIndexEntry = "__scene_index__";
}

// ── String library (pure; complements the Concat/ToString nodes) ─────────────
// C++ namespace `str`, behind the Core.String.* rows (namespace `string` would shadow
// std::string in this header's users).
// Strings are UTF-8 (Thema 360, owner answer 95): length, substring and find
// count code points, not bytes; an invalid byte counts as one character.
namespace str {
    int         length(const std::string& s);
    int         byteLength(const std::string& s);   // the UTF-8 byte count
    // Exact, case-sensitive. The node HorizonCode was missing: its Equals is
    // Float (the interpreter compares |a-b| < 1e-6), so two strings arriving
    // there both coerce to 0 and every id equals every other one. Anything that
    // routes on a String — On Menu Item, On Tray Item, a dropped file's name —
    // needs this to branch at all. Case-insensitive is toLower on both sides,
    // which is a decision the caller should have to make visible.
    bool        equals(const std::string& a, const std::string& b);
    std::string substring(const std::string& s, int start, int count); // clamped
    bool        contains(const std::string& s, const std::string& needle);
    int         find(const std::string& s, const std::string& needle);   // -1 if absent
    std::string replace(const std::string& s, const std::string& from, const std::string& to); // all
    std::string toUpper(const std::string& s);   // Latin, Greek, Cyrillic letters (see EngineApi.cpp)
    std::string toLower(const std::string& s);
    std::string trim(const std::string& s);      // ASCII whitespace both ends
    bool        startsWith(const std::string& s, const std::string& prefix);
    bool        endsWith(const std::string& s, const std::string& suffix);
    float       toNumber(const std::string& s);  // 0 when unparsable
}

// ── Math library (pure; no engine state) ─────────────────────────────────────
// Beyond HorizonCode's built-in Add/Sub/Mul/Div/compare operator nodes — the
// standard-library functions gameplay needs. Deterministic, so codegen inlines
// them and the interpreter may freely re-evaluate.
namespace math {
    float sin(float x);
    float cos(float x);
    float tan(float x);
    float sqrt(float x);
    float abs(float x);
    float floor(float x);
    float ceil(float x);
    float round(float x);
    float sign(float x);                         // -1 / 0 / 1
    float pow(float base, float exp);
    float mod(float a, float b);                 // b == 0: logged as an error, result 0
    float atan2(float y, float x);
    // Angle conversion, named the GLSL way: radians() RETURNS radians.
    // Everything the engine hands out as an angle is in DEGREES (rotations,
    // camera yaw/pitch, FOV) while sin/cos/tan take radians, so without these
    // every graph that does trigonometry on an engine angle has to multiply by
    // a magic 0.0174533.
    float radians(float degrees);
    float degrees(float radians);
    float min(float a, float b);
    float max(float a, float b);
    float clamp(float x, float lo, float hi);
    float lerp(float a, float b, float t);
    float length(const glm::vec2& v);
    float distance(const glm::vec2& a, const glm::vec2& b);
    // 3D versions of the same, plus what a vector type is actually for. The
    // suffix marks the width, except for cross — a cross product only exists in
    // 3D, so there is nothing to disambiguate it from.
    float     length3(const glm::vec3& v);
    float     distance3(const glm::vec3& a, const glm::vec3& b);
    glm::vec3 normalize3(const glm::vec3& v);            // zero vector stays zero
    float     dot3(const glm::vec3& a, const glm::vec3& b);
    glm::vec3 cross(const glm::vec3& a, const glm::vec3& b);
    // Bitwise operations on the 32-bit Int type (flags, masks, packed ids).
    // A pure language feature: no privileged access anywhere near this. The
    // bool nodes And/Or/Not are logic and stay separate — these work on the
    // BITS of an Int, two's complement, so bitNot(0) == -1.
    int bitAnd(int a, int b);
    int bitOr(int a, int b);
    int bitXor(int a, int b);
    int bitNot(int x);
    // Shifts are defined for EVERY count, unlike C++'s (UB at >= 32 or < 0):
    // a negative count shifts the other way, |count| >= 32 shifts everything
    // out (0 for left and logical-right; -1 for an arithmetic right shift of
    // a negative value, as if the sign had kept sliding in). shiftRight is
    // ARITHMETIC (sign-preserving, -8 >> 1 == -4) like Python's `>>` and the
    // C++ the codegen would write — not Lua's logical `>>`, which works on
    // 64-bit integers anyway.
    int shiftLeft(int x, int count);
    int shiftRight(int x, int count);
}

// ── Random (seeded PRNG; process-global state) ───────────────────────────────
// Stateful — each draw advances the generator — so in HorizonCode these are exec
// nodes (isExec) that cache one value per run, not pure data chips (which would
// re-roll on every pin read). seed() makes a run reproducible, so the codegen
// parity harness can pin a seed and compare. No engine state → no Ctx.
namespace random {
    void  seed(uint32_t s);
    float value();                       // uniform [0, 1)
    float range(float min, float max);   // uniform [min, max)  (swaps if min > max)
    int   rangeInt(int min, int max);    // uniform [min, max]  inclusive
    bool  chance(float p);               // true with probability p (clamped 0..1)
}

// ── Time / frame (process-global clock; the app advances it once per frame) ───
// Getters are pure (constant within a frame) → pure data nodes in HorizonCode.
// deltaTime() is SCALED by the time scale (Unity semantics): a script that
// already integrates against it slows down, speeds up and pauses for free, and
// the app loops read this ONE value for every gameplay tick. Anything that must
// keep running while the game is paused (a pause menu, debug primitives) uses
// the app's raw frame dt or unscaledDeltaTime() instead.
//
// The effective scale is COMPOSED from three independent channels rather than
// being one float that every effect overwrites — with a single variable, a hit
// effect's slow motion ending at scale 1 also lifts the pause menu somebody else
// had set, and two simultaneous effects cannot layer at all:
//
//     effective = (any pause reason || hit-stop running) ? 0 : authored scale
//     delta     = unscaledDelta * effective
//
namespace time {
    void  advance(float dtSeconds);      // app hook: called once per rendered frame (RAW dt)
    void  reset();                       // app hook: zero on play-start (also restores scale 1)
    // Scene-swap hook: clears the CONTROLS (scale, pause reasons, hit-stop) but
    // leaves elapsed/frameCount running. A scene load must not strand the new
    // scene in the old one's slow motion, but elapsed() is a session clock and
    // throwing it away at every door would make it useless for one.
    void  resetControls();
    float deltaTime();                   // last frame's dt (seconds), SCALED
    float unscaledDeltaTime();           // last frame's dt as the app measured it
    // Double: a float clock steps in ~2 ms after a day of uptime (Thema 360).
    double elapsed();                    // scaled seconds since reset
    double unscaledElapsed();            // raw seconds since reset — runs through pause and hit-stop
    int   frameCount();                  // frames since reset
    // 0 = paused, 1 = normal, up to kMaxTimeScale. Clamped HERE so every
    // frontend (Lua, Python, HorizonCode, C++) inherits the same bounds.
    // This is the AUTHORED scale — what somebody asked for, not necessarily what
    // is in effect: a pause or a hit-stop overrides it without erasing it, so the
    // script that dialed in slow motion still reads back its own number.
    void  setTimeScale(float scale);
    float timeScale();
    inline constexpr float kMaxTimeScale = 5.0f;

    // Pause reasons are a SET, not a counter: pause(Menu) twice and resume(Menu)
    // once leaves the game running, and a script's pause cannot lift the one the
    // window put in place when it lost focus. Script is the reason a frontend
    // uses when it does not name one, so scripts share a channel with each other
    // and with nobody else.
    enum class PauseReason : uint32_t {
        Menu      = 1u << 0,
        FocusLost = 1u << 1,
        Debug     = 1u << 2,
        Script    = 1u << 3,
    };
    void  pause (PauseReason reason = PauseReason::Script);
    void  resume(PauseReason reason = PauseReason::Script);
    // "The game is paused" as ONE predicate rather than a `== 0.0f` spelled out
    // at every gate (input dispatch, latent flow). It answers "a pause reason is
    // set", NOT "the clock stands still": a hit-stop also stops the clock, but it
    // must not read as paused, because PlayerHost DROPS input events while paused
    // and a 100 ms freeze that eats the player's button press is a bug, not a
    // feature. By the same token setTimeScale(0) alone is slow motion down to a
    // standstill, not a pause.
    bool  isPaused();

    // Hit-stop: freeze gameplay for a REAL-TIME window (typically 0.08–0.12 s) and
    // then return to exactly where it came from — including a slow motion that was
    // already running, which it never touches. Re-triggering takes the longer of
    // the two remaining windows instead of adding them up, so a burst of hits
    // cannot accumulate into a half-second stall.
    void  hitStop(float seconds);
    bool  isFrozen();                    // a hit-stop window is still running
    float effectiveScale();              // what actually multiplies dt this frame
}

// ── Player possession (process-global table; PlayerHost owns it) ─────────────
// The Player is the engine's central point of contact for a player:
// input events reach IT, and it decides what to do with them. Possessing a
// PlayerCharacter tells the engine to forward those same events to the character
// as well — the controller keeps handling them either way, with or without a
// character, so a controller is never made passive by possessing one.
//
// The table is process-global for the same reason input/time/random are: it is
// per-session state with exactly one owner (PlayerHost) and no world of its own
// — a controller outlives any particular scene. Refs are HorizonCode instance
// handles; 0 means "none", and a handle whose instance is gone reads as none.
namespace player {
    void     possess(uint32_t controller, uint32_t character);
    void     unpossess(uint32_t controller);
    uint32_t possessed(uint32_t controller);     // what this controller drives
    uint32_t controllerOf(uint32_t character);   // who drives this character
    uint32_t controller();                       // the (first) player controller
    uint32_t character();                        // what it possesses (0 = none)
    // Local players (couch co-op): the session's controllers are the local
    // players, sorted by asset path — index 0 is controller(). With two or
    // more, controller i reads pad slot i (PlayerHost). 0 = no such player.
    uint32_t controllerAt(int index);
    int      localPlayerCount();
    // App hooks: PlayerHost registers the session's controllers so controller()
    // has something to answer, and clears the table when the session ends.
    void     setControllers(const std::vector<uint32_t>& controllers);
    void     clear();
}

// ── Input (process-global snapshot; the app pushes it each frame) ─────────────
// Key names follow SDL scancode names ("W", "Space", "Left", "Escape", …) so the
// query side stays SDL-free here while the app populates it from real devices.
// Getters are pure (constant within a frame) → pure data nodes in HorizonCode.
namespace input {
    // App hooks (populate the snapshot).
    // `scroll` is the wheel's travel this frame: x horizontal, y vertical
    // (positive away from the user).
    void setMouse(const glm::vec2& pos, const glm::vec2& delta, uint32_t buttonMask, const glm::vec2& scroll);
    void setKeysDown(const std::vector<std::string>& downKeyNames);
    void clear();
    // Push the current SDL keyboard/mouse state into the snapshot above, so the
    // input.* registry nodes and scripts poll fresh values this frame. Mouse delta +
    // scroll are left at 0 here to avoid consuming SDL's relative-motion accumulator
    // the free-fly camera controller uses; position + buttons + keys (by SDL scancode
    // name, e.g. "W"/"Space") are polled. Called once per frame by whichever app owns
    // the SDL window — the packaged game every frame, the editor only while playing
    // (edit mode leaves the snapshot untouched).
    // `dx`/`dy` is the frame's mouse MOVEMENT. It has to be handed in: the rest
    // of this snapshot is polled (SDL_GetMouseState), and a movement cannot be —
    // it only exists as motion events, accumulated by Input. Until this took a
    // parameter it was hardcoded to zero, which is why the "Mouse Delta" node
    // has always answered (0,0). Pass 0,0 where the mouse is not the caller's
    // to give (the editor outside play mode). `wheel` is the frame's wheel travel
    // (both axes), handed in for the same reason.
    void pushSdlSnapshot(float dx = 0.0f, float dy = 0.0f, const glm::vec2& wheel = glm::vec2(0.0f));
    // App hook: the merged gamepad state for this frame. PUSHED, not polled —
    // Input (HE_Core) owns the SDL devices, and this snapshot deliberately has
    // no second opinion about them (the mouse-delta ownership conflict that
    // pushSdlSnapshot documents above is not getting a gamepad sibling).
    // `axes` are the DEADZONE-FILTERED values (what gameplay wants; a script
    // reading a resting stick sees exactly 0.0). Raw values stay queryable in
    // C++ via Input::gamepad() for calibration UI.
    void setGamepad(bool connected,
                    const float* axes, size_t axisCount,
                    const bool* buttons, size_t buttonCount);
    // Script queries.
    bool      keyDown(const std::string& name);
    bool      mouseButton(int index);    // 0 = left, 1 = right, 2 = middle, 3/4 = X1/X2
    glm::vec2 mousePosition();
    glm::vec2 mouseDelta();
    glm::vec2 scrollDelta();
    // Gamepad queries. Names are SDL's mapping-string tables, Xbox layout:
    // buttons "a"/"b"/"x"/"y"/"leftshoulder"/"dpup"/…, axes "leftx"/"lefty"/
    // "rightx"/"righty"/"lefttrigger"/"righttrigger". Sticks read -1..+1
    // (SDL convention: Y positive DOWNWARD), triggers 0..1.
    bool  gamepadConnected();
    bool  gamepadButton(const std::string& name);
    float gamepadAxis(const std::string& name);

    // ── Rumble: the one input row that WRITES to a device ────────────────────
    // The reverse of setGamepad: Input (HE_Core) owns the pads and this layer
    // cannot see it, so the app installs a sink once at startup and the rows
    // below call through it. No sink → every call answers false, silently.
    struct RumbleSink
    {
        std::function<bool(float low, float high, uint32_t durationMs)>   rumble;
        std::function<bool(float left, float right, uint32_t durationMs)> rumbleTriggers;
        std::function<void()>                                             stop;
    };
    void setRumbleSink(RumbleSink sink);   // app hook; RumbleSink{} uninstalls
    // App hook, EVERY frame. Two different pauses, two different answers:
    //   allowed    — "is a game running at all" (the editor: playing and not
    //                halted at a breakpoint/pause button; the packaged game:
    //                always). Going false STOPS the pads and refuses further
    //                requests — a buzz started in PIE must not outlive Stop.
    //   gamePaused — time.isPaused(). Going true STOPS the pads, but requests
    //                made while paused still go through: a pause menu may
    //                want a click to be felt, the explosion before it may not
    //                keep shaking the hands of whoever is reading that menu.
    // Starts closed (allowed=false), so an app that never opens it — the
    // editor in edit mode — cannot be made to buzz by a graph preview.
    void setRumbleGate(bool allowed, bool gamePaused);
    // Script side. Intensities 0..1, `low` = heavy motor, `high` = light motor.
    // `duration` in SECONDS like camera.playShake; <= 0 runs until stopRumble
    // or the next call (at most ~65 s on a positive one). ONE effect per pad:
    // a call replaces the running one, it does not mix — no handle for that
    // reason. True if at least one pad took it. Trigger rumble answers false on
    // pads without trigger motors (anything but Xbox One/Series and DualSense).
    bool rumble(float low, float high, float duration);
    bool rumbleTriggers(float left, float right, float duration);
    void stopRumble();

    // ── Rebinding: the player's own bindings, over the project's ─────────────
    // The session's PlayerHost owns the bindings and the capture, so it installs
    // this for as long as it runs (begin → end); without one every row below
    // answers false / "" and does nothing — edit mode, a session with no host.
    // Plain functions rather than an interface so the host's header need not
    // pull this one in (same shape as RumbleSink).
    struct BindingService
    {
        // `player` is the local player's index (0 = player 1).
        std::function<bool(const std::string& action, const std::string& device, size_t player)> rebindBegin;
        std::function<void(size_t player)>                                        rebindCancel;
        std::function<bool(size_t player)>                                        isRebinding;
        std::function<std::string(size_t player)>                                 rebindConflict;
        std::function<std::string(const std::string& action, const std::string& device, size_t player)> bindingName;
        std::function<void(size_t player)>                                        resetBindings;
        std::function<bool(size_t player)>                                        saveBindings;
    };
    // The `player` of cancel, isRebinding and save that means every local player.
    inline constexpr size_t kAllPlayers = static_cast<size_t>(-1);
    void setBindingService(BindingService service);   // host hook; {} uninstalls
    // Script side. `device` is "keyboard" (keys AND mouse buttons — one class)
    // or "gamepad"; a rebind replaces that half of the action's bindings and
    // leaves the other half alone. Button actions only for now.
    //
    // rebindBegin: listen for the next press on that device and bind it to
    //   `action`. False for an unknown action, an axis, a bad device name, or
    //   no running session. The press that is already down when it is called
    //   (the menu click or South press that asked for it) never counts. Escape
    //   or the pad's Start button cancels. While it listens, every gameplay
    //   action is silent — even the ones marked to run while paused — and the
    //   menu does not react to keys, pad or clicks.
    // isRebinding: true from rebindBegin until the captured button is released
    //   again (or the capture was cancelled). Poll it to know when to refresh
    //   the labels.
    // rebindConflict: after a capture, the OTHER actions that input also
    //   triggers, comma-separated ("" = none). The binding is made anyway.
    // bindingName: what `action` is bound to on `device`, readable ("Space",
    //   "A (South)", "Left Mouse Button"); several joined with " / ", "" none.
    // resetBindings: drop every player binding (the project's again). Not saved
    //   until saveBindings.
    // saveBindings: persist every player's bindings in prefs (key
    //   "input.overrides.<player>"). Loaded again at the start of every session.
    // Cancel, isRebinding and save take one player, or kAllPlayers (the
    // default: Escape, the end of a session, the C ABI) for every one at once.
    bool        rebindBegin(const std::string& action, const std::string& device, size_t player = 0);
    void        rebindCancel(size_t player = kAllPlayers);
    bool        isRebinding(size_t player = kAllPlayers);
    std::string rebindConflict(size_t player = 0);
    std::string bindingName(const std::string& action, const std::string& device, size_t player = 0);
    void        resetBindings(size_t player = 0);
    bool        saveBindings(size_t player = kAllPlayers);

    // ── The player's stick deadzone (settings, see namespace settings) ───────
    // The radius around the rest position a stick has to leave before it
    // counts, 0..0.9 (clamped). Takes effect on the next frame and is saved
    // with settings.save. stickDeadzone() answers the player's value, else the
    // application's (0.15 in a packaged game; the editor's preference in PIE).
    void  setStickDeadzone(float deadzone);
    float stickDeadzone();

    // ── Input ACTIONS: the project's InputAction assets, by name ─────────────
    // What the mapping contexts resolved this frame, keyed by the logical
    // action name (the asset's stem, "Jump"). The events (Input.<Action>.* in
    // HorizonCode, onInputPressed/… in Lua and Python) are the primary way to
    // hear an action; these are the POLLING twin, for the script that would
    // rather ask "is Sprint held?" inside its update than keep a flag itself.
    //
    // Pushed by PlayerHost::tick, which is where the mapping is ticked, so the
    // snapshot is exactly what the events of the same frame were fired from —
    // including the pause/UI-only silence: an action that is silenced reads as
    // released, not as whatever the keyboard says. NOTE the frame order: both
    // apps run the text scripts' onUpdate BEFORE the player host ticks, so a
    // poll from onUpdate sees the PREVIOUS frame's actions; the events are
    // always current. Empty (every query false/zero) outside a play session.
    struct ActionState
    {
        std::string name;
        bool  down = false, pressed = false, released = false;
        float x = 0.0f, y = 0.0f;   // Axis: x; Axis2D: x and y; Button: 0
    };
    // One list per local player (`player` = its index, 0 = player 1).
    void setActions(std::vector<ActionState> states, size_t player = 0);
    void clearActions();   // every player's
    // Script queries. Unknown name or player → false / 0.
    bool      actionDown(const std::string& name, size_t player = 0);      // held this frame
    bool      actionPressed(const std::string& name, size_t player = 0);   // went down this frame
    bool      actionReleased(const std::string& name, size_t player = 0);  // went up this frame
    float     actionAxis(const std::string& name, size_t player = 0);
    glm::vec2 actionAxis2D(const std::string& name, size_t player = 0);

    // ── Input routing: whose input this frame is ─────────────────────────────
    // The switch a Player flips between "the game is being played"
    // and "a menu is up". Three states, the same three Unreal names:
    //
    //   GameOnly   the UI still DRAWS, but receives nothing: no hover, no
    //              click, no wheel, no focus navigation, no text entry.
    //              Gameplay gets every input unmasked.
    //   GameAndUI  both. A pointer over an interactive element belongs to the
    //              UI and is masked out of gameplay; everything else passes
    //              through. This is the default and it is exactly what the
    //              engine did before modes existed, so no project changes
    //              behaviour by upgrading.
    //   UIOnly     the UI has it all. Gameplay reads no keys, no mouse
    //              buttons, no gamepad. Mouse POSITION still reads true: a
    //              widget graph asking where the pointer is should get an
    //              answer, and position alone drives nothing.
    //
    // The ONE exception in UIOnly is an input action whose author ticked
    // "run while paused". Without it the key that opens a menu could not close
    // it, and that flag already means "this action still works when the game is
    // stopped" — the same question, so it gets the same answer rather than a
    // second flag that can disagree with the first.
    //
    // The cursor is deliberately not part of this. cursor.setVisible exists and
    // the two are separate decisions: a cutscene with no cursor is still
    // GameOnly, and a pause menu may want the cursor its game already showed.
    enum class Mode : std::uint8_t { GameOnly = 0, GameAndUI = 1, UIOnly = 2 };
    // The apps read mode() every frame to route; setMode is what
    // Engine::Input::Routing::setMode lands on, and what an app calls to put the
    // mode back to the default when a play session begins or ends.
    void setMode(Mode m);
    Mode mode();
}

// ── Machine-readable registry ─────────────────────────────────────────────────
// One ApiFn per function. The interpreter looks a function up by `id` and calls
// `invoke`; the editor builds its add-menu from `category`/`params`/`results`;
// codegen emits the generic `hc::callApi(ctx, "<id>", …)` thunk, which lands on
// the same `invoke`, or calls `cppCall` directly in the shape `cppForm` names
// (HorizonEngine/HorizonEngineApi.h). This is the single source of truth.

struct ApiParam
{
    const char* name;
    PinType     type;
    bool        isArray = false;
    // "Left at 0, this parameter means the caller itself." True for the leading
    // `entity` of every row that acts ON an entity — set in a post-pass when the
    // table is built (see registry()), never by hand at a row, so the rule cannot
    // be true for one character verb and forgotten at the next.
    //
    // Two readers besides the dispatcher: the graph editor draws such a pin as
    // "Self" instead of a zero, and the generated node reference says so in
    // words. Both ask this flag rather than keeping their own list.
    bool        selfDefault = false;
    // Enum pins: the registry key of the enum (HE::TypeRegistry, e.g.
    // "engine:Settings.Graphics.QualityLevel"). Empty for every other pin. A row's C++ signature
    // takes an `int` for it, and the Value carries the entry's number; the key is
    // what lets the graph editor draw the pin in the enum's name, offer its
    // entries on an unwired pin, and connect it to a Switch on Enum.
    const char* typeName = "";
    // What a fresh node's unwired Float pin starts at, when that is not 0 (Play
    // Sound's volume and pitch: a zero there is a silent sound). Set in the same
    // post-pass as selfDefault; the editor writes it into the node's pin default
    // when the pin is first shown, so the graph carries it from then on.
    float       def = 0.0f;
    // A handle of the public API (Thema 360): "Entity" for a pin that carries an
    // Engine::Entity. The pin stays an Int for HorizonCode; Lua and Python hand
    // the script an object with the handle's methods (entity.transform().forward())
    // and accept that object, or the bare id, as the argument.
    const char* handle = "";
};

// The typeName of a String pin that names an audio bus (Engine::Audio::AudioBus):
// the graph editor offers the project's buses there; a script passes the name.
inline constexpr const char* kAudioBusTypeName = "audiobus";

// The node pin an engine-row parameter becomes. One function for every place that
// mirrors a row's pins onto a node (the add menu, a pasted graph, the MCP tools,
// the node reference, the code generator), because a copy that forgets the
// enum's key draws the pin as a plain Int and silently breaks the Switch behind it.
inline HorizonCode::FuncParam toFuncParam(const ApiParam& p)
{
    HorizonCode::FuncParam f;
    f.name    = p.name ? p.name : "";
    f.type    = p.type;
    f.isArray = p.isArray;
    f.typeName = p.typeName ? p.typeName : "";
    // A handle pin stays an Int but says which handle it carries, so a
    // ParticleEmitter wire cannot land on an Entity pin (dataWireAllowed).
    if (f.typeName.empty() && p.handle && *p.handle) f.typeName = std::string("handle:") + p.handle;
    return f;
}

// How generated C++ reaches a row WITHOUT the registry (HorizonEngine/
// HorizonEngineApi.h). The registry's params/results say what the node carries;
// this says what `cppCall` looks like, which is the one fact an emitter cannot
// read off them:
//   Ctx   — cppCall(ctx, params…), the shape of nearly every row;
//   Free  — cppCall(params…): plain functions over process-wide state (math,
//           string, input, fs, save, time…), which take no Ctx at all;
//   Thunk — no direct call: `invoke` does more than forward (out-parameters,
//           parallel-array results, an argument list it unpacks, a Ctx member
//           it hands over), so generated code keeps hc::callApi for it.
// Set in a post-pass when the table is built (see registry()), never at a row.
// Kept honest by a compiled test: every non-Thunk row is called directly in a
// file generated from this table (hc_codegen --api-direct, test_engine_api_direct.cpp),
// so a wrong form does not build.
enum class CppForm : uint8_t { Ctx, Free, Thunk };

struct ApiFn
{
    const char* id;          // stable identifier, e.g. "transform.setPosition"
    const char* category;    // add-menu group, e.g. "Transform"
    bool        isExec;      // true = side-effecting (exec node); false = pure data node
    std::vector<ApiParam> params;    // typed inputs (in call order)
    std::vector<ApiParam> results;   // typed outputs (in return order)
    // Fully-qualified C++ callee this row stands for: what generated C++ calls
    // instead of routing through hc::callApi, in the shape `cppForm` names. Two
    // tests keep it correct: test_engine_api.cpp (one distinct callee per row)
    // and test_engine_api_direct.cpp, which calls it for every non-Thunk row
    // with `params` in order and compares the answer with `invoke`'s.
    const char* cppCall;
    // Marshalling thunk: HorizonCode Values in → typed C++ call → Values out.
    // Missing/extra args are tolerated (defaults fill in), mirroring the API's
    // null-Ctx forgiveness.
    std::function<std::vector<Value>(Ctx&, const std::vector<Value>&)> invoke;
    // Human-readable editor name ("Sine", "Set Position") — what menus and node
    // titles show; `id` stays the stable machine identifier. Assigned in a post-
    // pass when the table is built (trailing member so rows stay positional).
    const char* displayName = nullptr;
    // How a direct call looks (see CppForm). Post-pass, like displayName.
    CppForm     cppForm = CppForm::Ctx;
};

// The full table (built once). Order is stable and grouped by category.
const std::vector<ApiFn>& registry();
// Look up a single entry by id; nullptr if unknown.
const ApiFn* find(const std::string& id);

// "Left at 0, this parameter means the caller itself" (ApiParam::selfDefault),
// as a function: `e` unless it is 0, else the entity of the calling instance.
// `row` names the row in the warning when there is no caller to stand in, in
// which case `e` (0) comes back unchanged. This IS the rule the registry's
// thunks apply, not a copy of it, so a direct call from generated C++ that
// passes its pin through here answers exactly what the EngineCall node does.
Entity   entityOrSelf(Ctx& c, Entity e, const char* row);
// The same for the widget rows that default to the calling widget (a Ref).
uint32_t widgetOrSelf(Ctx& c, uint32_t widget, const char* row);
// A WIRED Widget pin (generated C++): 0 is no widget, never the caller. Warns
// (throttled per row) and hands the 0 on, so the row does nothing.
uint32_t widgetOrNone(Ctx& c, uint32_t widget, const char* row);

// True for a registry id's namespace ("math" of "math.clamp") that the text
// scripting frontends expose as horizon.<group>.<fn>. Lua (ScriptContext) and
// Python (PyScriptBackend) MUST agree on this, or the same script works in one
// language and not the other — hence one list, not one per backend. The flat
// gameplay functions keep their ergonomic hand-written bindings until ScriptApi
// is inverted onto HE::api. NB: a packed vec3 (Color) param spreads as 4 numbers
// (x, y, z, _) on this path. Widening the surface = adding a name to the list.
// True for a row of the public engine API (Thema 360): its id is the C++ path
// "Module.Submodule.fn", reached from Lua/Python as Engine.Module.Submodule.fn.
bool isEngineApiId(std::string_view id);
// The public API's handles (ApiParam::handle) and the submodule each belongs to:
// that submodule's rows are the handle's methods in Lua and Python
// (World.Entity.isValid → e:isValid()); the submodules in `views` are views
// (World.Transform → e:transform()). Listed, not inferred: Rendering.Camera.blendTo
// takes an Entity first and is still no method of it. One table, so a new
// handle (Sound → Audio.Playback, Connection → Storage.Database) is one line.
// In C++ a handle is the class ::Engine::<name>, as Engine::Entity is.
// A view entry may name its member ("Net.Replication:net"): several submodules
// then share one view (e:net() holds Net.Replication and Net.Rpc). `members` are
// rows of another submodule that are methods under a name of their own
// (Net.Session.playerName → player:name()).
struct EngineHandleMember { const char* rowId; const char* name; };
// A second door to a row that already has its role (World.md "Handles"): a member
// named `name` on the handle (`view` "") or on its view `view`, the handle passed
// as the row's argument `handleArg`. entity.submergedShare() (also in water()),
// spline.lake().setLevel(l) (setLakeLevel), body.wetCellCount(terrain) (the body
// is the SECOND argument). Lua, Python and the C++ member check read it.
struct EngineHandleAlias { const char* rowId; const char* view; const char* name; int handleArg = 0; };
struct EngineHandle
{
    const char* name;
    const char* ownPath;
    std::vector<const char*> views;
    std::vector<EngineHandleMember> members = {};
    std::vector<EngineHandleAlias> aliases = {};
};
// How a public row reaches a handle's object, the one answer Lua, Python and the
// C++ member check (EngineApiCpp.cpp) all read. Method: a member named after the
// row — the rows of the handle's own submodule, and an accessor elsewhere that
// returns another handle (Rendering.Effects.particleEmitter → e:particleEmitter()).
// View: a member of the view named after the row's submodule (e:transform():forward()),
// handle results included (e:water():bodyAt(p)): a view beats the accessor rule.
// None: a plain function that only takes the handle.
enum class HandleForm { None, Method, View };
// `name`: the member a Method is (the row's own name unless `members` renames
// it), or the view's member (e:transform → "transform"). In C++ a view is the
// class ::Engine::<Module>::<Handle><Name> (Engine::Net::EntityNet).
struct HandleRole
{
    const EngineHandle* handle = nullptr;
    HandleForm form = HandleForm::None;
    std::string name;
};
// For an id the registry no longer knows (a graph saved before Thema 360): what to
// use instead, as a sentence — "now Rendering.DLSS.Upscaling.setMode" or "removed
// without replacement". Empty when the id was never a row. Old projects are NOT
// migrated (owner decision); this only tells their author where a node went.
std::string replacementHint(std::string_view oldId);
const std::vector<EngineHandle>& engineHandles();
HandleRole handleRoleOf(const ApiFn& fn);
bool isScriptGroup(std::string_view group);

// Is `apiId`'s group ("player.character" → "player") in `allowed`? An EMPTY list
// means yes — no restriction, which is what every general-purpose caller wants
// and what the whole engine did before restrictions existed.
//
// It lives here rather than in the editor because it is a statement about the
// API, and because two different menus have to reach the same verdict: the
// add-node palette and the drag-off-a-pin menu. Filtering one and not the other
// gives a restriction you can simply drag around.
bool groupAllowed(std::string_view apiId, const std::vector<const char*>& allowed);

// ── Design time: what a graph may reach in the widget designer ───────────────
// (docs/widget-pre-construct-design.md §5.2.) The designer runs a widget's
// PreConstruct on every edit to draw what it does, so whatever the graph calls
// runs on the machine of somebody who is working: no files, no network, no
// saves, no sound, no world. An ALLOW-list by group, because "pure" is not
// "harmless" (fs, save and prefs have pure getters that read the disk) and a
// group added later must stay out until somebody lets it in on purpose.
//
// Allowed: the pure rows of math, string, json and datetime; UI.Widget.isDesignTime;
// UI.Widget.child (answered by the designer's own throwaway widgets).
bool designTimeAllows(const std::string& apiId);

// The Services::callApi a design-time runtime gets. Allowed rows run against a
// Ctx with designTime = true and nothing else bound — except UI.Widget.child,
// which is answered from `widgets` (the throwaway manager the run builds on,
// may be null). Every other id returns no results, so its outputs read as
// their defaults, and is appended once to `refused` (may be null) — the
// designer shows that list, which is how an author learns why a value is
// missing on the canvas.
std::function<std::vector<Value>(uint32_t self, const std::string& apiId,
                                 const std::vector<Value>& args)>
designTimeCallApi(WidgetManager* widgets, std::vector<std::string>* refused);

} // namespace HE::api
