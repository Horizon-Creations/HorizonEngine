#include "doctest.h"
#include <climits>   // INT_MIN: the bitwise rows' edge operand
#include <SDL3/SDL.h>   // the Key enum is checked against SDL's scancode names
#include <map>
#include <set>
#include <nlohmann/json.hpp>   // db.query hands its rows back as JSON text
#include <HorizonScene/EngineApi.h>
#include <Engine/Engine.h>   // the public Engine::Content::Assets beside its rows
#include <HorizonScene/AntiCheat/AntiCheatHost.h>   // the anticheat rows' service
#include <HorizonScene/Net/NetGameSession.h>        // the net rows' service
#include <HorizonScene/Components/NetworkComponent.h>   // net.ownerOf / isLocallyControlled
#include <Net/HttpsClient.h>   // http.available must answer what the backend says
#include <Types/TypeRegistry.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/NavigationSystem.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/Components/NavMeshComponent.h>
#include <HorizonScene/Components/NavAgentComponent.h>
#include <HorizonScene/Components/CharacterControllerComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/SaveStateComponent.h>
#include <HorizonScene/Components/ScriptComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/ScriptContext.h>   // Storage.Database's tables in Lua
#include <HorizonCode/HorizonCodeRuntime.h>
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/LightComponent.h>
#include <HorizonScene/Components/ParticleSystemComponent.h>
#include <HorizonScene/ParticleSystem.h>
#include <HorizonCode/HorizonCode.h>
#include <UIWidget/UIWidgetTree.h>
#include <DebugDraw/DebugDraw.h>
#include <Hpak/ProjectExporter.h>
#include <cstdio>
#include <cstring>
#include <ctime>   // the datetime rows are checked against localtime_r
#include <filesystem>
#include <fstream>
#include <glm/glm.hpp>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

using HE::impl::Ctx;
using HE::impl::Value;
using P  = HorizonCode::PinType;
using NT = HorizonCode::NodeType;

namespace
{
    // Spawn an entity that carries a TransformComponent (createEntity alone does
    // not add one), so the transform api has something to read/write.
    HE::impl::Entity spawnWithTransform(HorizonWorld& world, const glm::vec3& pos = glm::vec3(0.0f))
    {
        auto e = world.createEntity("ApiTest");
        TransformComponent tc;
        tc.position = pos;
        world.registry().emplace<TransformComponent>(e, tc);
        return static_cast<HE::impl::Entity>(e);
    }
}

// ═══ Registry shape ═══════════════════════════════════════════════════════════

TEST_CASE("EngineApi: registry is populated and well-formed")
{
    const auto& reg = HE::impl::registry();
    CHECK(reg.size() > 30);   // the promoted ScriptApi surface + the math library

    std::unordered_set<std::string> ids;
    for (const auto& fn : reg)
    {
        CHECK(fn.id != nullptr);
        CHECK(fn.category != nullptr);
        CHECK(fn.cppCall != nullptr);
        CHECK(fn.invoke != nullptr);
        CHECK(std::string(fn.id).length() > 0);
        // ids are unique
        CHECK(ids.insert(fn.id).second);
    }
}

// A row without a display name falls back to its id, and the palette then shows
// "widget.animateVec2" between "Play Animation" and "Set Theme" — which is what
// the animation rows did for as long as they existed. The fallback is right (a
// name is better missing than crashing); this is what stops it being used.
TEST_CASE("EngineApi: every row has an editor name, not a raw id")
{
    std::unordered_map<std::string, std::string> nameToId;   // display → first id
    for (const auto& fn : HE::impl::registry())
    {
        INFO("row: " << std::string(fn.id));
        REQUIRE(fn.displayName != nullptr);
        CHECK(std::string(fn.displayName) != fn.id);
        // Two rows under one name is the coin toss the flat drag-off menu makes
        // you lose: the suffixed names ("Get Velocity (Physics)") exist for this.
        const auto [it, fresh] = nameToId.emplace(fn.displayName, fn.id);
        INFO("also claimed by: " << it->second);
        CHECK(fresh);
    }
}

TEST_CASE("EngineApi: cppCall names one real, distinct callee per row")
{
    // cppCall is staged input for the planned direct-call codegen and nothing
    // emits it yet, so only this test keeps it honest. Two rules:
    //   * it names a function in the HE::impl tree, or for the public API's rows
    //     in the Engine:: tree (not a bare name, not a stale ScriptApi:: path), so
    //     a mechanical emitter can write it verbatim;
    //   * no two rows share a callee. Sharing means the shared function needs an
    //     argument that distinguishes the rows, and that argument is NOT in
    //     `params` — an emitter would generate a call with the wrong arity. That
    //     was real: scene.showZone/hideZone both named requestZoneVisible(int,
    //     bool) while declaring params {zone}, so both would have emitted
    //     requestZoneVisible(zone). They now name their own one-argument wrappers.
    std::unordered_map<std::string, std::string> calleeToId;   // cppCall → first id
    for (const auto& fn : HE::impl::registry())
    {
        const std::string callee = fn.cppCall;
        INFO("row: " << fn.id << " → " << callee);
        // The public API's rows (Thema 360) name their Engine:: function.
        const char* root = HE::impl::isEngineApiId(fn.id) ? "Engine::" : "HE::impl::";
        CHECK(callee.rfind(root, 0) == 0);
        CHECK(callee.length() > std::strlen(root));
        const auto [it, fresh] = calleeToId.emplace(callee, fn.id);
        INFO("also claimed by: " << it->second);
        // One exception: a C++ overload set, told apart by arity, is one callee
        // for two rows (World.Entity.spawnClass / spawnClassRotated).
        const HE::impl::ApiFn* first = HE::impl::find(it->second.c_str());
        CHECK((fresh || (first && first->params.size() != fn.params.size())));
    }
}

TEST_CASE("EngineApi: find() resolves ids, rejects unknown")
{
    CHECK(HE::impl::find("World.Transform.setPosition") != nullptr);
    CHECK(HE::impl::find("Core.Math.clamp") != nullptr);
    CHECK(HE::impl::find("does.not.exist") == nullptr);
    CHECK(HE::impl::find("") == nullptr);
}

TEST_CASE("EngineApi: the UI.Widget rows take the Ref a Create Widget node hands out")
{
    // The built-in Create Widget node hands its id out as a Ref, and Ref/Int do
    // not convert; the Widget handle is therefore a Ref pin, typed handle:Widget,
    // so the node and the rows wire together. The old widget.* rows are gone.
    for (const char* id : { "widget.setZOrder", "widget.isVisible", "widget.callFunction" })
    {
        INFO("id: " << id);
        CHECK(HE::impl::find(id) == nullptr);
    }
    CHECK(HE::impl::replacementHint("widget.childRef") == "now UI.Widget.child");

    const auto* z = HE::impl::find("UI.Widget.setZOrder");
    REQUIRE(z != nullptr);
    REQUIRE(z->params.size() == 2);
    CHECK(z->params[0].type == P::Ref);
    CHECK(std::string(z->params[0].handle) == "Widget");
    CHECK(z->params[1].type == P::Int);      // the z-order itself is a plain number

    const auto* create = HE::impl::find("UI.Widget.create");
    REQUIRE(create != nullptr);
    REQUIRE(create->results.size() == 1);
    CHECK(create->results[0].type == P::Ref);

    const auto* call = HE::impl::find("UI.Widget.callFunction");
    REQUIRE(call != nullptr);
    REQUIRE(call->params.size() == 2);
    CHECK(call->params[0].type == P::Ref);
    CHECK(std::string(call->params[1].name) == "name");
}

TEST_CASE("EngineApi: side-effect classification is correct")
{
    // Getters / queries / pure math are data nodes; setters / actions are exec.
    CHECK(HE::impl::find("World.Transform.position")->isExec == false);
    CHECK(HE::impl::find("World.Transform.setPosition")->isExec == true);
    CHECK(HE::impl::find("Physics.Query.raycast")->isExec == false);
    CHECK(HE::impl::find("Core.Math.clamp")->isExec == false);
    CHECK(HE::impl::find("World.Entity.spawn")->isExec == true);
    CHECK(HE::impl::find("Core.Log.info")->isExec == true);

    // Signatures carry typed params + results.
    const auto* setPos = HE::impl::find("World.Transform.setPosition");
    REQUIRE(setPos->params.size() == 2);
    CHECK(setPos->params[0].type == P::Int);      // entity
    CHECK(setPos->params[1].type == P::Vec3);     // position
    CHECK(setPos->results.empty());

    const auto* ray = HE::impl::find("Physics.Query.raycast");
    REQUIRE(ray->results.size() == 9);
    CHECK(ray->results[0].type == P::Bool);       // hit
    CHECK(ray->results[5].name == std::string("layer"));
    CHECK(ray->results[5].type == P::Int);
}

// ═══ Marshalling round-trips against a real world ═════════════════════════════

TEST_CASE("Transform: world position walks the parent chain, local does not")
{
    HorizonWorld world;
    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // A parent moved 10 along X and turned a quarter turn about Y, with a child
    // sitting 2 in FRONT of it. The rotation is what makes this test worth
    // having: a parent that is only translated would pass even if the code
    // simply added the two positions together.
    const auto parent = spawnWithTransform(world);
    const auto child  = spawnWithTransform(world);
    REQUIRE(world.reparentEntity(static_cast<entt::entity>(child),
                                 static_cast<entt::entity>(parent)));

    call("World.Transform.setPosition", { Value::ofInt((int)parent), Value::ofVec3({ 10.0f, 0.0f, 0.0f }) });
    call("World.Transform.setRotation", { Value::ofInt((int)parent), Value::ofVec3({ 0.0f, 90.0f, 0.0f }) });
    call("World.Transform.setPosition", { Value::ofInt((int)child),  Value::ofVec3({ 0.0f, 0.0f, 2.0f }) });

    // Local is unchanged by any of that — it is the offset inside the parent.
    const Value local = call("World.Transform.position", { Value::ofInt((int)child) })[0];
    CHECK(local.v3.z == doctest::Approx(2.0f));
    CHECK(local.v3.x == doctest::Approx(0.0f));

    // World: +Z rotated 90° about Y lands on +X, so the child stands 2 further
    // along X than its parent.
    const Value w = call("World.Transform.worldPosition", { Value::ofInt((int)child) })[0];
    CHECK(w.type == P::Vec3);
    CHECK(w.v3.x == doctest::Approx(12.0f).epsilon(0.001));
    CHECK(w.v3.y == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(w.v3.z == doctest::Approx(0.0f).epsilon(0.001));

    // NOT propagated first, on purpose: worldMatrix is stale until someone runs
    // propagateTransforms, and a graph asking mid-frame must still get the truth.
    CHECK(world.registry().get<TransformComponent>(static_cast<entt::entity>(child)).worldMatrix
          == glm::mat4(1.0f));

    // Writing a world position puts the entity there, whatever its parent does.
    call("World.Transform.setWorldPosition", { Value::ofInt((int)child), Value::ofVec3({ 0.0f, 5.0f, 0.0f }) });
    const Value back = call("World.Transform.worldPosition", { Value::ofInt((int)child) })[0];
    CHECK(back.v3.x == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(back.v3.y == doctest::Approx(5.0f).epsilon(0.001));
    CHECK(back.v3.z == doctest::Approx(0.0f).epsilon(0.001));

    // An unparented entity answers the same in both spaces — which is why the
    // distinction goes unnoticed until the first attached object.
    const auto lone = spawnWithTransform(world);
    call("World.Transform.setPosition", { Value::ofInt((int)lone), Value::ofVec3({ 3.0f, 4.0f, 5.0f }) });
    CHECK(call("World.Transform.worldPosition", { Value::ofInt((int)lone) })[0].v3
          == glm::vec3(3.0f, 4.0f, 5.0f));
}

// ═══ The local↔world boundary, with a real physics world behind it ════════════
//
// The four cases below are the ones nothing covered: every other transform test
// runs with a null-physics Ctx, and every physics test goes at PhysicsWorld
// directly. The boundary lives in between — HE::impl::transform speaks LOCAL
// (TransformComponent's space), PhysicsWorld speaks WORLD ("EVERY pose this
// class exchanges is a WORLD pose"), and EngineApi.cpp is the only place that
// knows both. Nothing converted there until now, so a PARENTED physics entity
// put its body at the local value and its transform at inv(parent) * value:
// two different wrong places from one call.
//
// A rotated parent is what makes these tests worth having. With a parent that is
// only translated, the composed position and the sum of the two positions agree,
// so broken math passes.

namespace
{
    // A child with a body of its own, parented to `parent`. Static rather than
    // dynamic on purpose: these tests are about WHERE a teleport puts the body,
    // and a body that also falls would blur the answer with gravity.
    HE::impl::Entity spawnParentedBody(HorizonWorld& world, HE::impl::Entity parent,
                                      const glm::vec3& localPos)
    {
        auto e = world.createEntity("ParentedBody");
        TransformComponent t;
        t.position = localPos;
        t.scale    = { 1.0f, 1.0f, 1.0f };
        world.addComponent(e, t);
        RigidBodyComponent rb;
        rb.type = RigidBodyType::Static;
        world.addComponent(e, rb);
        REQUIRE(world.reparentEntity(e, static_cast<entt::entity>(parent)));
        return static_cast<HE::impl::Entity>(e);
    }

    // A top-level dynamic box, the "no parent" half of each pair below.
    HE::impl::Entity spawnLoneDynamicBody(HorizonWorld& world, const glm::vec3& pos)
    {
        auto e = world.createEntity("LoneBody");
        TransformComponent t;
        t.position = pos;
        t.scale    = { 1.0f, 1.0f, 1.0f };
        world.addComponent(e, t);
        RigidBodyComponent rb;
        rb.type = RigidBodyType::Dynamic;
        rb.mass = 1.0f;
        world.addComponent(e, rb);
        return static_cast<HE::impl::Entity>(e);
    }
}

TEST_CASE("Transform: setPosition on a PARENTED physics entity places the body in world space")
{
    HorizonWorld world;

    // Parent 10 along X and turned a quarter turn about Y, exactly the shape the
    // hierarchy test above uses: a child sitting 2 in front of it (local +Z)
    // therefore stands 2 further along X (world +X), at (12, 0, 0).
    const auto parent = spawnWithTransform(world, { 10.0f, 0.0f, 0.0f });
    world.registry().get<TransformComponent>(static_cast<entt::entity>(parent)).rotation =
        { 0.0f, 90.0f, 0.0f };
    const auto child = spawnParentedBody(world, parent, { 0.0f, 0.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    REQUIRE(phys.hasPhysics(static_cast<uint32_t>(child)));

    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    call("World.Transform.setPosition", { Value::ofInt((int)child), Value::ofVec3({ 0.0f, 0.0f, 2.0f }) });

    const glm::vec3 down{ 0.0f, -1.0f, 0.0f };

    // Where the child is DRAWN — the composed world position — is where its
    // collider has to be.
    const auto atWorld = phys.raycast({ 12.0f, 50.0f, 0.0f }, down, 100.0f);
    REQUIRE(atWorld.hit);
    CHECK(atWorld.entityId == static_cast<uint32_t>(child));

    // And nothing is at the RAW LOCAL value. This is the half that fails without
    // the conversion: PhysicsWorld reads what it is handed as a world pose, so
    // an unconverted local (0,0,2) parked the body here, 12 m from its mesh.
    CHECK_FALSE(phys.raycast({ 0.0f, 50.0f, 2.0f }, down, 100.0f).hit);

    // Read back in the space it was written in. Exact rather than approximate on
    // purpose: teleportToLocalPose puts the caller's local values back after the
    // body move, so the round trip does not drift through a matrix and its
    // inverse. Asked BEFORE any step() — a body's own pose only overwrites the
    // transform when the simulation runs.
    const Value back = call("World.Transform.position", { Value::ofInt((int)child) })[0];
    CHECK(back.v3.x == doctest::Approx(0.0f));
    CHECK(back.v3.y == doctest::Approx(0.0f));
    CHECK(back.v3.z == doctest::Approx(2.0f));
}

TEST_CASE("Transform: setWorldPosition on a PARENTED physics entity lands both halves on the spot")
{
    // The regression this pins down. setWorldPosition converts world→local and
    // used to hand the result to transform::setPosition — which, once that one
    // started teleporting the body, read the already-converted value as a world
    // one again. The single function whose entire job is hierarchy-correct
    // placement was the one that misplaced parented entities, and it did so
    // WORSE than the committed tree does.
    HorizonWorld world;

    const auto parent = spawnWithTransform(world, { 10.0f, 0.0f, 0.0f });
    world.registry().get<TransformComponent>(static_cast<entt::entity>(parent)).rotation =
        { 0.0f, 90.0f, 0.0f };
    const auto child = spawnParentedBody(world, parent, { 0.0f, 0.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    REQUIRE(phys.hasPhysics(static_cast<uint32_t>(child)));

    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    const glm::vec3 target{ 5.0f, 0.0f, -7.0f };
    call("World.Transform.setWorldPosition", { Value::ofInt((int)child), Value::ofVec3(target) });

    const glm::vec3 down{ 0.0f, -1.0f, 0.0f };

    // The body is at the world position the caller named. Nothing else is
    // acceptable here — "world" is in the name.
    const auto atTarget = phys.raycast({ 5.0f, 50.0f, -7.0f }, down, 100.0f);
    REQUIRE(atTarget.hit);
    CHECK(atTarget.entityId == static_cast<uint32_t>(child));

    // And NOT at the double-converted place. inverse(parent) applied to the
    // target is (7, 0, -5) — the local position the transform legitimately gets,
    // and the exact spot the body used to be dumped at when that local value was
    // passed on to a setter that reads world.
    CHECK_FALSE(phys.raycast({ 7.0f, 50.0f, -5.0f }, down, 100.0f).hit);

    // Both spaces agree with the two questions asked of them: world is the
    // target, local is the target expressed inside the parent.
    const Value w = call("World.Transform.worldPosition", { Value::ofInt((int)child) })[0];
    CHECK(w.v3.x == doctest::Approx(5.0f).epsilon(0.001));
    CHECK(w.v3.z == doctest::Approx(-7.0f).epsilon(0.001));
    const Value l = call("World.Transform.position", { Value::ofInt((int)child) })[0];
    CHECK(l.v3.x == doctest::Approx(7.0f).epsilon(0.001));
    CHECK(l.v3.z == doctest::Approx(-5.0f).epsilon(0.001));
}

TEST_CASE("Transform: the setters take the bodies below an entity along, also when it has none itself")
{
    // A ship built from parts: the ship is only a transform, its deck is a static
    // collider. Moving the ship used to leave the deck's collider where it was built.
    HorizonWorld world;
    const auto ship = spawnWithTransform(world, { 10.0f, 0.0f, 0.0f });
    world.registry().emplace<SaveStateComponent>(static_cast<entt::entity>(ship));
    const auto deck = spawnParentedBody(world, ship, { 0.0f, 0.0f, 2.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    REQUIRE_FALSE(phys.hasPhysics(static_cast<uint32_t>(ship)));

    Ctx c{ &world, &phys, nullptr };
    const auto set = [&](const char* id, const glm::vec3& v) {
        HE::impl::find(id)->invoke(c, { Value::ofInt((int)ship), Value::ofVec3(v) });
    };
    const auto deckAt = [&](float x, float z) {
        const auto h = phys.raycast({ x, 50.0f, z }, { 0.0f, -1.0f, 0.0f }, 100.0f);
        return h.hit && h.entityId == static_cast<uint32_t>(deck);
    };
    REQUIRE(deckAt(10.0f, 2.0f));
    const std::string saved = HE::impl::entity::stateOf(c, ship);
    REQUIRE_FALSE(saved.empty());

    set("World.Transform.setPosition", { 20.0f, 0.0f, 0.0f });
    CHECK(deckAt(20.0f, 2.0f));
    CHECK_FALSE(deckAt(10.0f, 2.0f));
    set("World.Transform.setRotation", { 0.0f, 90.0f, 0.0f });
    CHECK(deckAt(22.0f, 0.0f));
    set("World.Transform.setWorldPosition", { -20.0f, 0.0f, 0.0f });
    CHECK(deckAt(-18.0f, 0.0f));
    set("World.Transform.setWorldRotation", { 0.0f, 0.0f, 0.0f });
    CHECK(deckAt(-20.0f, 2.0f));
    REQUIRE(HE::impl::entity::applyState(c, ship, saved));
    CHECK(deckAt(10.0f, 2.0f));

    // An empty Entity is the world root, which has no transform: the call does nothing,
    // rather than re-placing every collider in the level.
    world.registry().get<TransformComponent>(static_cast<entt::entity>(ship)).position.x = 30.0f;
    for (const char* id : { "World.Transform.setPosition", "World.Transform.setRotation", "World.Transform.setWorldPosition" })
        HE::impl::find(id)->invoke(c, { Value::ofInt(0), Value::ofVec3({ 1.0f, 0.0f, 0.0f }) });
    CHECK(deckAt(10.0f, 2.0f));
}

TEST_CASE("Transform: setPosition on an UNPARENTED physics entity is unchanged by the conversion")
{
    // The other side of the boundary, and the reason it can ship: with no parent
    // above it every conversion is the identity, so the overwhelming majority of
    // scenes behave exactly as they did.
    //
    // Not written as a pure "nothing changed" check, because that would pass
    // without any of this code existing. It asserts the thing that IS new for a
    // top-level entity too: the teleport reaches the body, so the move survives
    // the step instead of being overwritten by Jolt's own pose.
    HorizonWorld world;
    const auto box = spawnLoneDynamicBody(world, { 0.0f, 10.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // Fall a while first, so the body's own idea of where it is has drifted far
    // from where the teleport wants it.
    for (int i = 0; i < 120; ++i)
        phys.step(world, 1.0f / 60.0f);
    REQUIRE(world.registry().get<TransformComponent>(static_cast<entt::entity>(box)).position.y < 0.0f);

    call("World.Transform.setPosition", { Value::ofInt((int)box), Value::ofVec3({ 3.0f, 50.0f, -4.0f }) });

    // Immediately readable, in the spelling it was written in.
    const Value back = call("World.Transform.position", { Value::ofInt((int)box) })[0];
    CHECK(back.v3.x == doctest::Approx(3.0f));
    CHECK(back.v3.y == doctest::Approx(50.0f));
    CHECK(back.v3.z == doctest::Approx(-4.0f));

    // …and it is where the COLLIDER is, not just where the mesh is drawn.
    const auto hit = phys.raycast({ 3.0f, 60.0f, -4.0f }, { 0.0f, -1.0f, 0.0f }, 100.0f);
    REQUIRE(hit.hit);
    CHECK(hit.entityId == static_cast<uint32_t>(box));

    // The step is the judge: without the body move it writes the falling pose
    // back over the transform and the set means nothing.
    phys.step(world, 1.0f / 60.0f);
    const auto& tr = world.registry().get<TransformComponent>(static_cast<entt::entity>(box));
    CHECK(tr.position.y > 49.0f);
    CHECK(tr.position.x == doctest::Approx(3.0f).epsilon(0.02));
    CHECK(tr.position.z == doctest::Approx(-4.0f).epsilon(0.02));
}

TEST_CASE("Transform: setWorldPosition on an UNPARENTED physics entity is the same operation")
{
    // Top-level: local IS world, so this and the case above must agree. The
    // assertion that matters is again that the body followed — setWorldPosition
    // reaches physics on its own path rather than through setPosition, so its
    // teleport needs its own coverage.
    HorizonWorld world;
    const auto box = spawnLoneDynamicBody(world, { 0.0f, 10.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    for (int i = 0; i < 120; ++i)
        phys.step(world, 1.0f / 60.0f);
    REQUIRE(world.registry().get<TransformComponent>(static_cast<entt::entity>(box)).position.y < 0.0f);

    call("World.Transform.setWorldPosition", { Value::ofInt((int)box), Value::ofVec3({ -6.0f, 40.0f, 8.0f }) });

    const auto hit = phys.raycast({ -6.0f, 60.0f, 8.0f }, { 0.0f, -1.0f, 0.0f }, 100.0f);
    REQUIRE(hit.hit);
    CHECK(hit.entityId == static_cast<uint32_t>(box));

    phys.step(world, 1.0f / 60.0f);
    const auto& tr = world.registry().get<TransformComponent>(static_cast<entt::entity>(box));
    CHECK(tr.position.y > 39.0f);
    CHECK(tr.position.x == doctest::Approx(-6.0f).epsilon(0.02));
    CHECK(tr.position.z == doctest::Approx(8.0f).epsilon(0.02));

    // Both spaces answer the same for a top-level entity — the property that
    // lets a whole codebase confuse the two and never notice.
    const Value w = call("World.Transform.worldPosition", { Value::ofInt((int)box) })[0];
    const Value l = call("World.Transform.position", { Value::ofInt((int)box) })[0];
    CHECK(w.v3.x == doctest::Approx(l.v3.x));
    CHECK(w.v3.y == doctest::Approx(l.v3.y));
    CHECK(w.v3.z == doctest::Approx(l.v3.z));
}

TEST_CASE("Transform: setRotation on a dynamic body survives the next step")
{
    // The rotation axis of the same defect. The physics loop writes Jolt's
    // orientation back over TransformComponent every step, so turning a dynamic
    // body from a script was undone in the frame it happened — a door that
    // swings open and is shut again before anyone sees it.
    //
    // There is no rotation-only teleport, so this goes through setTransform with
    // the position the entity already has; the test therefore also checks the
    // entity did not move as a side effect of being turned.
    HorizonWorld world;
    const auto box = spawnLoneDynamicBody(world, { 0.0f, 20.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // In the air and awake — a sleeping body is not written back at all, which
    // would make this pass for a reason that has nothing to do with the fix.
    for (int i = 0; i < 10; ++i)
        phys.step(world, 1.0f / 60.0f);
    const float yBefore =
        world.registry().get<TransformComponent>(static_cast<entt::entity>(box)).position.y;
    REQUIRE(yBefore < 20.0f);

    call("World.Transform.setRotation", { Value::ofInt((int)box), Value::ofVec3({ 0.0f, 37.0f, 0.0f }) });

    // Nothing torques a free-falling box, so one step must leave the orientation
    // where it was put.
    phys.step(world, 1.0f / 60.0f);

    const Value r = call("World.Transform.rotation", { Value::ofInt((int)box) })[0];
    CHECK(r.v3.x == doctest::Approx(0.0f).epsilon(0.01));
    CHECK(r.v3.y == doctest::Approx(37.0f).epsilon(0.01));
    CHECK(r.v3.z == doctest::Approx(0.0f).epsilon(0.01));

    // Turned, not teleported: it is still falling from where it was.
    const auto& tr = world.registry().get<TransformComponent>(static_cast<entt::entity>(box));
    CHECK(tr.position.x == doctest::Approx(0.0f).epsilon(0.02));
    CHECK(tr.position.z == doctest::Approx(0.0f).epsilon(0.02));
    CHECK(tr.position.y < yBefore);
}

TEST_CASE("EngineApi: transform round-trips through the registry")
{
    HorizonWorld world;
    Ctx c{ &world, nullptr, nullptr };
    auto e = spawnWithTransform(world);

    // set via the registry thunk — deliberately handing over a COLOR value, the
    // way a graph authored before Vec3 existed still does. The argument readers
    // go by the value's own type, so the legacy shape has to keep working.
    HE::impl::find("World.Transform.setPosition")->invoke(c,
        { Value::ofInt((int)e), Value::ofColor(glm::vec4(1.0f, 2.0f, 3.0f, 0.0f)) });

    // read back via the registry thunk
    auto out = HE::impl::find("World.Transform.position")->invoke(c, { Value::ofInt((int)e) });
    REQUIRE(out.size() == 1);
    CHECK(out[0].type == P::Vec3);
    CHECK(out[0].v3.x == doctest::Approx(1.0f));
    CHECK(out[0].v3.y == doctest::Approx(2.0f));
    CHECK(out[0].v3.z == doctest::Approx(3.0f));

    // …and the current shape, a Vec3 value, lands in the same place.
    HE::impl::find("World.Transform.setPosition")->invoke(c,
        { Value::ofInt((int)e), Value::ofVec3({ 4.0f, 5.0f, 6.0f }) });
    out = HE::impl::find("World.Transform.position")->invoke(c, { Value::ofInt((int)e) });
    CHECK(out[0].v3 == glm::vec3(4.0f, 5.0f, 6.0f));

    HE::impl::find("World.Transform.setPosition")->invoke(c,
        { Value::ofInt((int)e), Value::ofVec3({ 1.0f, 2.0f, 3.0f }) });

    // and via the typed C++ api directly — same result
    const glm::vec3 p = HE::impl::transform::getPosition(c, e);
    CHECK(p.x == doctest::Approx(1.0f));
    CHECK(p.z == doctest::Approx(3.0f));
}

TEST_CASE("EngineApi: entity spawn + distance via the api")
{
    HorizonWorld world;
    Ctx c{ &world, nullptr, nullptr };

    auto a = spawnWithTransform(world, glm::vec3(0.0f));
    auto b = spawnWithTransform(world, glm::vec3(3.0f, 4.0f, 0.0f));
    CHECK(HE::impl::entity::distance(c, a, b) == doctest::Approx(5.0f));

    // spawn through the registry, then it should have a valid name
    auto out = HE::impl::find("World.Entity.spawn")->invoke(c, { Value::ofInt(0), Value::ofString("Fresh") });
    REQUIRE(out.size() == 1);
    const auto spawned = (HE::impl::Entity)out[0].i;
    CHECK(HE::impl::entity::getName(c, spawned) == "Fresh");
}

TEST_CASE("EngineApi: a spawned entity has the transform its help promises, and distance is between WORLD positions")
{
    HorizonWorld world;
    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const Value ship = Value::ofInt((int)spawnWithTransform(world, { 10.0f, 0.0f, 0.0f }));
    const Value part = call("World.Entity.spawn", { ship, Value::ofString("Part") })[0];
    call("World.Transform.setPosition", { part, Value::ofVec3({ 0.0f, 0.0f, 4.0f }) });
    CHECK(glm::length(call("World.Transform.worldPosition", { part })[0].v3 - glm::vec3(10.0f, 0.0f, 4.0f)) < 1e-4f);
    call("World.Transform.lookAt", { part, Value::ofVec3({ 20.0f, 0.0f, 4.0f }) });
    CHECK(glm::length(call("World.Transform.forward", { part })[0].v3 - glm::vec3(1.0f, 0.0f, 0.0f)) < 1e-4f);

    const Value other = Value::ofInt((int)spawnWithTransform(world, { 10.0f, 3.0f, 0.0f }));
    CHECK(call("World.Transform.distance", { part, other })[0].f == doctest::Approx(5.0f));
}

TEST_CASE("EngineApi: parent, children, world rotation and Look At by row; an empty parent is the top level")
{
    HorizonWorld world;
    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const Value ship = Value::ofInt((int)spawnWithTransform(world, { 10.0f, 0.0f, 0.0f }));
    const Value gun  = Value::ofInt((int)spawnWithTransform(world, { 10.0f, 0.0f, -5.0f }));
    const Value none = Value::ofInt(0);
    auto at = [&](const glm::vec3& want) {
        return glm::length(call("World.Transform.worldPosition", { gun })[0].v3 - want) < 1e-3f;
    };
    call("World.Transform.setRotation", { ship, Value::ofVec3({ 0.0f, 90.0f, 0.0f }) });

    // Only the first pin is Self when empty; the parent's 0 is the top level.
    const HE::impl::ApiFn* set = HE::impl::find("World.Entity.setParent");
    REQUIRE(set->params.size() == 3);
    CHECK(set->params[0].selfDefault);
    CHECK_FALSE(set->params[1].selfDefault);
    CHECK(set->params[2].def == 1.0f);
    CHECK(std::string(HE::impl::find("World.Entity.children")->results[0].handle) == "Entity");

    // keepWorld left off is true: the gun stays where it is.
    CHECK(call("World.Entity.setParent", { gun, ship })[0].b);
    CHECK(at({ 10.0f, 0.0f, -5.0f }));
    CHECK(call("World.Entity.parent", { gun })[0].i == ship.i);
    CHECK(call("World.Entity.parent", { ship })[0].i == 0);
    const Value kids = call("World.Entity.children", { ship })[0];
    CHECK(kids.isArray);
    REQUIRE(kids.items.size() == 1);
    CHECK(kids.items[0].i == gun.i);
    CHECK_FALSE(call("World.Entity.setParent", { ship, gun })[0].b);   // a cycle

    CHECK(call("World.Transform.worldRotation", { gun })[0].v3.y == doctest::Approx(0.0f).epsilon(1e-3));
    call("World.Transform.setWorldRotation", { gun, Value::ofVec3({ 0.0f, 30.0f, 0.0f }) });
    CHECK(call("World.Transform.worldRotation", { gun })[0].v3.y == doctest::Approx(30.0f));
    CHECK(call("World.Transform.rotation", { gun })[0].v3.y == doctest::Approx(-60.0f));
    call("World.Transform.lookAt", { gun, Value::ofVec3({ 20.0f, 0.0f, -5.0f }) });
    CHECK(call("World.Transform.forward", { gun })[0].v3.x == doctest::Approx(1.0f));

    CHECK(call("World.Entity.setParent", { gun, none })[0].b);
    CHECK(call("World.Entity.parent", { gun })[0].i == 0);
    CHECK(at({ 10.0f, 0.0f, -5.0f }));
    // Unticked it keeps the offset instead: (10, 0, -5) from the ship, turned with it.
    CHECK(call("World.Entity.setParent", { gun, ship, Value::ofBool(false) })[0].b);
    CHECK(at({ 5.0f, 0.0f, -10.0f }));
}

// ═══ Math library ═════════════════════════════════════════════════════════════

TEST_CASE("EngineApi: pure math thunks compute correctly")
{
    Ctx c{};   // math needs no world

    auto call1 = [&](const char* id, float x) {
        return HE::impl::find(id)->invoke(c, { Value::ofFloat(x) })[0].f; };
    auto call2 = [&](const char* id, float a, float b) {
        return HE::impl::find(id)->invoke(c, { Value::ofFloat(a), Value::ofFloat(b) })[0].f; };

    CHECK(call1("Core.Math.sqrt", 16.0f) == doctest::Approx(4.0f));
    CHECK(call1("Core.Math.abs", -3.0f) == doctest::Approx(3.0f));
    CHECK(call1("Core.Math.floor", 2.9f) == doctest::Approx(2.0f));
    CHECK(call1("Core.Math.sign", -7.0f) == doctest::Approx(-1.0f));
    CHECK(call2("Core.Math.pow", 2.0f, 10.0f) == doctest::Approx(1024.0f));
    CHECK(call2("Core.Math.max", 3.0f, 8.0f) == doctest::Approx(8.0f));
    CHECK(call2("Core.Math.mod", 7.0f, 0.0f) == doctest::Approx(0.0f));   // div-by-zero guard

    auto clamp = HE::impl::find("Core.Math.clamp")->invoke(c,
        { Value::ofFloat(5.0f), Value::ofFloat(0.0f), Value::ofFloat(3.0f) });
    CHECK(clamp[0].f == doctest::Approx(3.0f));

    auto lerp = HE::impl::find("Core.Math.lerp")->invoke(c,
        { Value::ofFloat(0.0f), Value::ofFloat(10.0f), Value::ofFloat(0.5f) });
    CHECK(lerp[0].f == doctest::Approx(5.0f));

    auto dist = HE::impl::find("Core.Math.distance")->invoke(c,
        { Value::ofVec2(glm::vec2(0.0f)), Value::ofVec2(glm::vec2(3.0f, 4.0f)) });
    CHECK(dist[0].f == doctest::Approx(5.0f));
}

TEST_CASE("EngineApi: bitwise math is exact on Int pins and defined for every shift count")
{
    // The six rows are typed Int end to end: an operand above 2^24 must come
    // back bit-exact (a Float pin would have rounded it), and the thunk reads
    // Value::i, not Value::f.
    Ctx c{};
    auto call2 = [&](const char* id, int a, int b) {
        return HE::impl::find(id)->invoke(c, { Value::ofInt(a), Value::ofInt(b) })[0]; };
    for (const char* id : { "Core.Math.bitAnd", "Core.Math.bitOr", "Core.Math.bitXor", "Core.Math.bitNot",
                            "Core.Math.shiftLeft", "Core.Math.shiftRight" })
    {
        INFO("row: " << id);
        const HE::impl::ApiFn* fn = HE::impl::find(id);
        REQUIRE(fn != nullptr);
        CHECK(fn->isExec == false);
        CHECK(std::string(fn->category) == "Core » Math");
        REQUIRE(fn->results.size() == 1);
        CHECK(fn->results[0].type == P::Int);
        for (const auto& p : fn->params) CHECK(p.type == P::Int);
    }
    CHECK(call2("Core.Math.bitAnd", 0x5A5A5A5A, 0x0FF00FF0).type == P::Int);
    CHECK(call2("Core.Math.bitAnd", 0x5A5A5A5A, 0x0FF00FF0).i == 0x0A500A50);
    CHECK(call2("Core.Math.bitOr",  0x12340000, 0x00005678).i == 0x12345678);
    CHECK(call2("Core.Math.bitXor", -1, 0x0F).i == -16);
    CHECK(HE::impl::find("Core.Math.bitNot")->invoke(c, { Value::ofInt(0) })[0].i == -1);
    CHECK(HE::impl::find("Core.Math.bitNot")->invoke(c, { Value::ofInt(0x7FFFFFFF) })[0].i == INT_MIN);

    // Shifts: what C++ leaves undefined (count < 0, count >= 32) has ONE answer
    // here, the same one the docs promise, and it never traps or reads a
    // garbage register.
    using HE::impl::math::shiftLeft;
    using HE::impl::math::shiftRight;
    CHECK(shiftLeft(1, 0) == 1);
    CHECK(shiftLeft(1, 31) == INT_MIN);           // into the sign bit, no overflow rule
    CHECK(shiftLeft(-1, 4) == -16);               // negative operand: defined here, UB before C++20
    CHECK(shiftLeft(1, 32) == 0);
    CHECK(shiftLeft(1, 1000) == 0);
    CHECK(shiftLeft(-8, -1) == -4);               // negative count = the other direction
    CHECK(shiftLeft(-8, INT_MIN) == -1);          // the count whose negation overflows
    CHECK(shiftLeft(8, INT_MIN) == 0);
    CHECK(shiftRight(0x7FFFFFFF, 31) == 0);
    CHECK(shiftRight(-8, 1) == -4);               // arithmetic
    CHECK(shiftRight(-1, 1) == -1);
    CHECK(shiftRight(INT_MIN, 31) == -1);
    CHECK(shiftRight(INT_MIN, 32) == -1);
    CHECK(shiftRight(0x7FFFFFFF, 32) == 0);
    CHECK(shiftRight(-7, 1) == -4);               // rounds toward minus infinity, like `>>`
    CHECK(shiftRight(3, -4) == 48);
    CHECK(shiftRight(3, INT_MIN) == 0);
}

// ═══ Null-Ctx tolerance ═══════════════════════════════════════════════════════

TEST_CASE("EngineApi: null handles return neutral defaults, never crash")
{
    Ctx c{};   // no world / physics / content

    CHECK(HE::impl::entity::getName(c, 1) == "");
    CHECK(HE::impl::transform::getPosition(c, 1) == glm::vec3(0.0f));
    CHECK(HE::impl::transform::getScale(c, 1) == glm::vec3(1.0f));   // scale default (1,1,1)
    CHECK(HE::impl::widget::create(c, "x") == 0);
    CHECK(HE::impl::physics::isGrounded(c, 1) == false);

    // through the registry: a setter on a null world is a no-op, a getter defaults
    CHECK_NOTHROW(HE::impl::find("World.Transform.setPosition")->invoke(c,
        { Value::ofInt(1), Value::ofColor(glm::vec4(9.0f)) }));
    auto name = HE::impl::find("World.Entity.name")->invoke(c, { Value::ofInt(1) });
    REQUIRE(name.size() == 1);
    CHECK(name[0].s == "");

    // log with a null ctx must be safe too
    CHECK_NOTHROW(HE::impl::find("Core.Log.info")->invoke(c, { Value::ofString("hello from a null ctx") }));
}

// ═══ Physics surface ══════════════════════════════════════════════════════════

TEST_CASE("Physics: Body, Query and Simulation are on the registry")
{
    using HE::impl::find;

    // Actions are exec nodes, questions are pure data nodes — a graph that got
    // this wrong would either re-roll a push per pin read or need an exec wire
    // to ask a question.
    for (const char* id : { "Physics.Body.addForce", "Physics.Body.addImpulse", "Physics.Body.addTorque",
                            "Physics.Body.setVelocity", "Physics.Body.teleport", "Physics.Simulation.setGravity" })
    {
        INFO("row: " << id);
        const auto* row = find(id);
        REQUIRE(row != nullptr);
        CHECK(row->isExec);
    }
    for (const char* id : { "Physics.Body.velocity", "Physics.Simulation.gravity",
                            "Physics.Query.overlapSphere", "Physics.Query.sphereCast" })
    {
        INFO("row: " << id);
        const auto* row = find(id);
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->isExec);
    }

    // Every Body setter answers whether there was a body (Physics.md).
    const auto* setVel = find("Physics.Body.setVelocity");
    REQUIRE(setVel->params.size() == 2);
    REQUIRE(setVel->results.size() == 1);
    CHECK(setVel->results[0].type == P::Bool);

    // Every query ends in layerMask and excluded (owner answer 26); the hit is
    // nine pins named like Engine::Physics::Query::RaycastHit's members.
    struct Row { const char* id; std::size_t params; std::size_t results; };
    for (const Row& r : { Row{ "Physics.Query.raycast", 5, 9 }, Row{ "Physics.Query.sphereCast", 6, 9 },
                          Row{ "Physics.Query.overlapSphere", 4, 1 }, Row{ "Physics.Query.boxCast", 7, 9 },
                          Row{ "Physics.Query.capsuleCast", 8, 9 }, Row{ "Physics.Query.overlapBox", 5, 1 },
                          Row{ "Physics.Query.overlapCapsule", 6, 1 }, Row{ "Physics.Query.raycastAll", 5, 6 } })
    {
        INFO("row: " << r.id);
        const auto* row = find(r.id);
        REQUIRE(row != nullptr);
        CHECK_FALSE(row->isExec);
        REQUIRE(row->params.size() == r.params);
        REQUIRE(row->results.size() == r.results);
        const auto& mask = row->params[r.params - 2];
        CHECK(mask.name == std::string("layerMask"));
        CHECK(mask.type == P::Int);
        CHECK(mask.def == 65535.0f);                  // a fresh node sees every channel
        const auto& excl = row->params.back();
        CHECK(excl.name == std::string("excluded"));
        CHECK(excl.isArray);
        CHECK(std::string(excl.handle) == "Entity");
    }
    const auto* ray = find("Physics.Query.raycast");
    // The order is part of every saved graph: its wires name a result by index.
    const char* hitNames[] = { "hit", "entity", "point", "normal", "distance", "layer", "contact", "depth", "surface" };
    for (std::size_t i = 0; i < 9; ++i) CHECK(ray->results[i].name == std::string(hitNames[i]));
    CHECK(ray->params[2].def == 1000.0f);

    // raycastAll is six PARALLEL arrays: a graph value is a list of one type.
    const auto* all = find("Physics.Query.raycastAll");
    for (const auto& res : all->results) CHECK(res.isArray);
    CHECK(all->results[1].type == P::Vec3);
}

TEST_CASE("Physics: the rows are neutral without a PhysicsWorld")
{
    Ctx c{};   // no world, no physics
    Engine::detail::CallerScope scope(c);

    CHECK_FALSE(Engine::Physics::Query::raycast(glm::vec3(0.0f), glm::vec3(0, 0, 1)).hit);
    CHECK(Engine::Physics::Query::overlapBox(glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(0.0f)).empty());
    CHECK(Engine::Physics::Query::raycastAll(glm::vec3(0.0f), glm::vec3(0, 0, 1), 10.0f).empty());
    CHECK_FALSE(Engine::Physics::Body::addForce(Engine::Entity(1), glm::vec3(1.0f)));
    CHECK_FALSE(Engine::Physics::Body::setVelocity(Engine::Entity(1), glm::vec3(1.0f)));
    CHECK(Engine::Physics::Body::angularVelocity(Engine::Entity(1)) == glm::vec3(0.0f));
    CHECK_FALSE(Engine::Physics::Body::teleport(Engine::Entity(1), glm::vec3(0.0f), true));
    CHECK(Engine::Physics::Simulation::gravity() == glm::vec3(0.0f));

    // Through the thunks: the array results come back as empty ARRAYS (a For
    // Each reads the element type off the array itself), and a script that left
    // the mask and the list off still gets an answer.
    auto out = HE::impl::find("Physics.Query.raycastAll")->invoke(c,
        { Value::ofVec3(glm::vec3(0.0f)), Value::ofVec3(glm::vec3(0, 0, 1)), Value::ofFloat(10.0f) });
    REQUIRE(out.size() == 6);
    for (const auto& v : out)
    {
        CHECK(v.isArray);
        CHECK(v.items.empty());
    }
    auto pushed = HE::impl::find("Physics.Body.addImpulse")->invoke(c,
        { Value::ofInt(1), Value::ofVec3(glm::vec3(0.0f, 1.0f, 0.0f)) });
    REQUIRE(pushed.size() == 1);
    CHECK(pushed[0].b == false);
}

// ═══ Quitting + the UI pointer verdict ════════════════════════════════════════

TEST_CASE("App: quit calls the host's handler, and only warns without one")
{
    const auto* row = HE::impl::find("Platform.App.quit");
    REQUIRE(row != nullptr);
    CHECK(row->isExec);
    CHECK(row->params.empty());
    CHECK(row->results.empty());

    // Nobody bound a handler (a test rig, an editor tool window): the call has
    // to stay a no-op, because the alternative is a graph that can kill a
    // process the host never offered to end.
    Ctx unbound{};
    CHECK_NOTHROW(row->invoke(unbound, {}));

    int quits = 0;
    Ctx c{};
    c.requestQuit = [&quits]{ ++quits; };
    row->invoke(c, {});
    CHECK(quits == 1);
    HE::impl::app::quit(c);   // and the direct C++ call is the same thing
    CHECK(quits == 2);
}

// The other two buttons a window that draws its own frame has to answer for
// (plan F3). Close was Quit Application from the start; these were the two that had
// nothing behind them.
TEST_CASE("App: minimize, maximize and isMaximized reach the host's window")
{
    const auto* mini = HE::impl::find("Platform.Window.minimize");
    const auto* maxi = HE::impl::find("Platform.Window.setMaximized");
    const auto* isMax = HE::impl::find("Platform.Window.isMaximized");
    REQUIRE(mini != nullptr);
    REQUIRE(maxi != nullptr);
    REQUIRE(isMax != nullptr);
    CHECK(mini->isExec);
    CHECK(mini->params.empty());
    CHECK(maxi->isExec);
    REQUIRE(maxi->params.size() == 1);
    CHECK(maxi->params[0].type == P::Bool);
    CHECK_FALSE(isMax->isExec);
    REQUIRE(isMax->results.size() == 1);
    CHECK(isMax->results[0].type == P::Bool);

    // Unbound is an ordinary state — an editor preview binds none of these, and
    // the getter answers false rather than warning once per frame.
    Ctx unbound{};
    CHECK_NOTHROW(mini->invoke(unbound, {}));
    CHECK_NOTHROW(maxi->invoke(unbound, { Value::ofBool(true) }));
    CHECK(isMax->invoke(unbound, {})[0].b == false);

    int  minimized = 0;
    bool maximized = false;
    Ctx c{};
    c.minimizeWindow     = [&minimized]{ ++minimized; };
    c.setWindowMaximized = [&maximized](bool on) { maximized = on; };
    c.windowMaximized    = [&maximized]{ return maximized; };

    mini->invoke(c, {});
    CHECK(minimized == 1);
    maxi->invoke(c, { Value::ofBool(true) });
    CHECK(maximized);
    CHECK(isMax->invoke(c, {})[0].b == true);
    // The same bool restores it — one call for both, because one button does
    // both, and a title bar wires it to the inverse of isMaximized.
    HE::impl::app::maximize(c, false);
    CHECK_FALSE(maximized);
    CHECK_FALSE(HE::impl::app::isMaximized(c));
}

TEST_CASE("App: a menu row can be greyed out and ticked by its own id")
{
    const auto* setEn = HE::impl::find("Platform.Menu.setItemEnabled");
    const auto* setCh = HE::impl::find("Platform.Menu.setItemChecked");
    const auto* getEn = HE::impl::find("Platform.Menu.isItemEnabled");
    const auto* getCh = HE::impl::find("Platform.Menu.isItemChecked");
    REQUIRE(setEn != nullptr);
    REQUIRE(setCh != nullptr);
    REQUIRE(getEn != nullptr);
    REQUIRE(getCh != nullptr);
    CHECK(setEn->isExec);
    REQUIRE(setEn->params.size() == 2);
    CHECK(setEn->params[0].type == P::String);
    CHECK(setEn->params[1].type == P::Bool);
    CHECK_FALSE(getCh->isExec);
    REQUIRE(getCh->params.size() == 1);
    REQUIRE(getCh->results.size() == 1);
    CHECK(getCh->results[0].type == P::Bool);

    Ctx unbound{};
    CHECK_NOTHROW(setEn->invoke(unbound, { Value::ofString("save"), Value::ofBool(false) }));
    CHECK(getEn->invoke(unbound, { Value::ofString("save") })[0].b == false);

    std::map<std::string, bool> enabled, checked;
    Ctx c{};
    c.setMenuItemEnabled = [&enabled](const std::string& id, bool on) { enabled[id] = on; };
    c.setMenuItemChecked = [&checked](const std::string& id, bool on) { checked[id] = on; };
    c.menuItemEnabled = [&enabled](const std::string& id) {
        const auto it = enabled.find(id); return it != enabled.end() ? it->second : true; };
    c.menuItemChecked = [&checked](const std::string& id) {
        const auto it = checked.find(id); return it != checked.end() ? it->second : false; };

    setEn->invoke(c, { Value::ofString("save"), Value::ofBool(false) });
    CHECK(getEn->invoke(c, { Value::ofString("save") })[0].b == false);
    CHECK(getEn->invoke(c, { Value::ofString("open") })[0].b == true);
    setCh->invoke(c, { Value::ofString("toolbar"), Value::ofBool(true) });
    CHECK(getCh->invoke(c, { Value::ofString("toolbar") })[0].b == true);

    // Which entry? is a question with no sensible default, so an empty id is
    // refused rather than aimed at whatever the first row happens to be.
    HE::impl::app::setMenuItemChecked(c, "", true);
    CHECK(checked.size() == 1);
}

TEST_CASE("UI: Cursor.isPointerOverUI answers the last widget hit test")
{
    ContentManager cm;
    {
        HE::UIWidgetTree tree;
        const int btn = tree.add(HE::UIWidgetType::Button);
        HE::uiSetAnchorPreset(*tree.find(btn), 0);   // top-left
        tree.find(btn)->pivotX = 0.0f; tree.find(btn)->pivotY = 0.0f;
        tree.find(btn)->posX   = 0.0f; tree.find(btn)->posY   = 0.0f;
        tree.find(btn)->sizeX  = 200.0f; tree.find(btn)->sizeY = 50.0f;
        UIWidgetAsset a;
        a.treeJson = HE::uiWidgetTreeToJson(tree);
        a.path     = "mem://api_pointer.hasset";
        cm.registerWidget(std::move(a));
    }

    HorizonWorld world;
    Ctx c{ &world, nullptr, &cm };
    // Create makes the instance; show puts it on screen. A hidden widget is not
    // hit-tested, so the pointer rows below need both halves.
    const int pointerWidget = HE::impl::widget::create(c, "mem://api_pointer.hasset");
    REQUIRE(pointerWidget != 0);
    HE::impl::widget::show(c, pointerWidget);

    const auto* row = HE::impl::find("UI.Cursor.isPointerOverUI");
    REQUIRE(row != nullptr);
    CHECK(row->isExec == false);        // a per-frame snapshot, like the input rows
    auto over = [&]{ return row->invoke(c, {})[0].b; };

    CHECK(over() == false);             // no pointer seen yet

    // The authored canvas is 1920x1080 and stretches onto the same viewport, so
    // canvas units and pixels line up: (100,25) is inside the button.
    world.widgets().processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true);
    CHECK(over() == true);
    world.widgets().processPointer(1920.0f, 1080.0f, 1900.0f, 1000.0f, false, true);
    CHECK(over() == false);

    // Captured mouse (FPS look) means no cursor at all, so nothing is over the UI.
    world.widgets().processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, false);
    CHECK(over() == false);

    // …and a torn-down world leaves no stale verdict behind.
    world.widgets().processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true);
    REQUIRE(over() == true);
    world.clear();
    CHECK(over() == false);

    Ctx none{};
    CHECK(HE::impl::ui::pointerOverUI(none) == false);
}

#include <HorizonScene/UIInputSystem.h>
#include <HorizonScene/Components/UICanvasComponent.h>
#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UIButtonComponent.h>
// Entity UI counts too (Cursor.h says so): a UI button entity under the pointer
// is a click on the UI as much as a widget button is. A plain element (an image,
// a full-canvas layout panel) is not, or no click would ever reach the game.
TEST_CASE("UI: Cursor.isPointerOverUI answers the entity UI's hit test as well")
{
    HorizonWorld world;
    const auto canvas = world.createEntity("Canvas");
    world.registry().emplace<UICanvasComponent>(canvas);            // 1920x1080, active
    const auto backdrop = world.createEntity("Backdrop");
    UIElementComponent full;
    full.size = { 1920.0f, 1080.0f }; full.pivot = { 0.0f, 0.0f };
    world.registry().emplace<UIElementComponent>(backdrop, full);    // not interactive
    const auto button = world.createEntity("Start");
    UIElementComponent el;
    el.size = { 200.0f, 50.0f }; el.pivot = { 0.0f, 0.0f };          // top-left, (0,0)-(200,50)
    world.registry().emplace<UIElementComponent>(button, el);
    world.registry().emplace<UIButtonComponent>(button);

    Ctx c{ &world, nullptr, nullptr };
    const auto* row = HE::impl::find("UI.Cursor.isPointerOverUI");
    REQUIRE(row != nullptr);
    auto over = [&]{ return row->invoke(c, {})[0].b; };
    UIInputSystem::InputState state;
    std::vector<UIInputSystem::PointerEvent> events;
    auto point = [&](float x, float y, bool valid = true) {
        UIInputSystem::update(world, state, 1920.0f, 1080.0f, x, y, false, valid, events);
    };

    CHECK(over() == false);              // no pointer seen yet
    point(100.0f, 25.0f);
    CHECK(over() == true);               // on the button
    {
        Engine::detail::CallerScope scope(c);
        CHECK(Engine::UI::Cursor::isPointerOverUI());   // the C++ path, the same answer
    }
    point(1000.0f, 600.0f);
    CHECK(over() == false);              // on the backdrop only
    point(100.0f, 25.0f, /*pointerValid*/ false);
    CHECK(over() == false);              // captured mouse: no cursor at all

    point(100.0f, 25.0f);
    REQUIRE(over() == true);
    world.clear();
    CHECK(over() == false);              // no stale verdict after the world is torn down
}

// ═══ EngineCall node: interpreter routes through the registry ═════════════════

namespace
{
    namespace HC = HorizonCode;

    // A Context whose callApi dispatches to the HE::impl registry against `api`,
    // with a local variable store for Get/SetVariable.
    HC::Context makeApiContext(HE::impl::Ctx& api, std::unordered_map<std::string, Value>& vars)
    {
        HC::Context ctx;
        ctx.getVariable = [&vars](const std::string& n){ auto it = vars.find(n); return it != vars.end() ? it->second : Value{}; };
        ctx.setVariable = [&vars](const std::string& n, const Value& v){ vars[n] = v; };
        ctx.callApi = [&api](const std::string& id, const std::vector<Value>& args) -> std::vector<Value> {
            const HE::impl::ApiFn* fn = HE::impl::find(id);
            return fn ? fn->invoke(api, args) : std::vector<Value>{};
        };
        return ctx;
    }
}

TEST_CASE("EngineCall: an exec engine call runs and feeds its result downstream")
{
    HorizonWorld world;
    HE::impl::Ctx api{ &world, nullptr, nullptr };

    HC::Graph g;
    // Event "Run" (exec out at pin 0)
    HC::Node ev; ev.type = NT::Event; ev.s = "Run";
    const int evId = g.addNode(ev);
    // ConstInt 0 (parent) + ConstString "Made" (name)
    HC::Node ci; ci.type = NT::ConstInt; ci.f[0] = 0.0f;   const int ciId = g.addNode(ci);
    HC::Node cs; cs.type = NT::ConstString; cs.s = "Made"; const int csId = g.addNode(cs);
    // EngineCall entity.spawn (exec): pins [execIn 0][execOut 1][parent 2][name 3][entity out 4]
    HC::Node ec; ec.type = NT::EngineCall; ec.s = "World.Entity.spawn"; ec.hasArg = true;
    ec.params  = { { "parent", P::Int }, { "name", P::String } };
    ec.results = { { "entity", P::Int } };
    const int ecId = g.addNode(ec);
    // SetVariable "spawned" (Int): pins [execIn 0][execOut 1][Value 2][Value out 3]
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "spawned"; sv.propType = P::Int;
    const int svId = g.addNode(sv);

    REQUIRE(g.connect(evId, 0, ecId, 0));   // event exec → spawn exec-in
    REQUIRE(g.connect(ciId, 0, ecId, 2));   // 0 → parent
    REQUIRE(g.connect(csId, 0, ecId, 3));   // "Made" → name
    REQUIRE(g.connect(ecId, 1, svId, 0));   // spawn exec-out → setVar exec-in
    REQUIRE(g.connect(ecId, 4, svId, 2));   // spawned entity → setVar value

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx = makeApiContext(api, vars);
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    // The variable holds the spawned entity id, and the world knows that entity.
    REQUIRE(vars.count("spawned") == 1);
    const auto spawned = (HE::impl::Entity)vars["spawned"].i;
    CHECK(spawned != 0);
    CHECK(HE::impl::entity::getName(api, spawned) == "Made");
}

TEST_CASE("EngineCall: a cast node saved with the hit's first six pins still answers through them")
{
    HorizonWorld world;
    const auto ground = world.createEntity("Ground");
    world.registry().emplace<TransformComponent>(ground);
    RigidBodyComponent rb; rb.type = RigidBodyType::Static; rb.collisionLayer = 4;
    world.registry().emplace<RigidBodyComponent>(ground, rb);
    ColliderComponent col; col.surface = "Metal";
    world.registry().emplace<ColliderComponent>(ground, col);
    PhysicsWorld phys;
    phys.initialize(world);
    HE::impl::Ctx api{ &world, &phys, nullptr };

    // `pins` results on the node: 6 is every graph saved before the hit had contact,
    // depth and surface. Wires the last pin to a variable and takes the JSON round trip.
    const HE::impl::ApiFn* ray = HE::impl::find("Physics.Query.raycast");
    const auto lastPin = [&](size_t pins) {
        HC::Graph g;
        HC::Node ev; ev.type = NT::Event; ev.s = "Run";
        const int evId = g.addNode(ev);
        HC::Node ec; ec.type = NT::EngineCall; ec.s = ray->id;
        for (const auto& p : ray->params)  ec.params.push_back(HE::impl::toFuncParam(p));
        for (const auto& r : ray->results) ec.results.push_back(HE::impl::toFuncParam(r));
        ec.results.resize(pins);
        ec.pinDefaults[0] = Value::ofVec3({ 0.0f, 5.0f, 0.0f });
        ec.pinDefaults[1] = Value::ofVec3({ 0.0f, -1.0f, 0.0f });
        ec.pinDefaults[2] = Value::ofFloat(10.0f);
        ec.pinDefaults[3] = Value::ofInt(65535);
        const int ecId = g.addNode(ec);
        HC::Node sv; sv.type = NT::SetVariable; sv.s = "got"; sv.propType = ec.results.back().type;
        const int svId = g.addNode(sv);
        REQUIRE(g.connect(evId, 0, svId, 0));
        REQUIRE(g.connect(ecId, static_cast<int>(ec.params.size() + pins) - 1, svId, 2));

        HC::Graph loaded;
        REQUIRE(HC::fromJson(HC::toJson(g), loaded));
        std::unordered_map<std::string, Value> vars;
        HC::Context ctx = makeApiContext(api, vars);
        HC::Runner(loaded, ctx).fireEvent("Run", 0);
        return vars["got"];
    };
    CHECK(lastPin(6).i == 4);          // layer
    CHECK(lastPin(9).s == "Metal");    // surface
}

// Backlog B item 30: only an UNWIRED Widget pin carries the "calling widget"
// mark (HorizonCode::kUnwiredSelf); a wired one, even holding 0, does not.
TEST_CASE("EngineCall: an unwired Widget pin is marked, a wired one is not")
{
    for (const bool wired : { false, true })
    {
        HC::Graph g;
        HC::Node ev; ev.type = NT::Event; ev.s = "Run";
        const int evId = g.addNode(ev);
        HC::Node ec; ec.type = NT::EngineCall; ec.s = "UI.Widget.hide"; ec.hasArg = true;
        HC::FuncParam wp; wp.name = "widget"; wp.type = P::Ref; wp.typeName = "handle:Widget";
        ec.params = { wp };
        const int ecId = g.addNode(ec);
        REQUIRE(g.connect(evId, 0, ecId, 0));
        if (wired)
        {
            HC::Node gv; gv.type = NT::GetVariable; gv.s = "w"; gv.propType = P::Ref;
            const int gvId = g.addNode(gv);
            REQUIRE(g.connect(gvId, 0, ecId, 2));
        }
        std::vector<Value> seen;
        HC::Context ctx;
        ctx.getVariable = [](const std::string&) { return Value::ofRef(0); };
        ctx.callApi = [&seen](const std::string&, const std::vector<Value>& args) { seen = args; return std::vector<Value>{}; };
        HC::Runner runner(g, ctx);
        runner.fireEvent("Run", 0);
        REQUIRE(seen.size() == 1);
        CHECK(seen[0].ref == 0u);
        CHECK((seen[0].typeName == HC::kUnwiredSelf) == !wired);
    }
}

TEST_CASE("EngineCall: a pure engine call evaluates on demand (no exec pin)")
{
    HE::impl::Ctx api{};   // math needs no world

    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    // Three constants feeding clamp(5, 0, 3)
    HC::Node x;  x.type  = NT::ConstFloat; x.f[0]  = 5.0f; const int xId  = g.addNode(x);
    HC::Node lo; lo.type = NT::ConstFloat; lo.f[0] = 0.0f; const int loId = g.addNode(lo);
    HC::Node hi; hi.type = NT::ConstFloat; hi.f[0] = 3.0f; const int hiId = g.addNode(hi);
    // Pure EngineCall math.clamp: no exec pins → dataIns [x 0][lo 1][hi 2], dataOut [result 3]
    HC::Node ec; ec.type = NT::EngineCall; ec.s = "Core.Math.clamp"; ec.hasArg = false;
    ec.params  = { { "x", P::Float }, { "lo", P::Float }, { "hi", P::Float } };
    ec.results = { { "result", P::Float } };
    const int ecId = g.addNode(ec);
    // SetVariable "r": pins [execIn 0][execOut 1][Value 2][Value out 3]
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "r"; sv.propType = P::Float;
    const int svId = g.addNode(sv);

    REQUIRE(g.connect(evId, 0, svId, 0));   // event exec → setVar exec-in
    REQUIRE(g.connect(xId,  0, ecId, 0));   // 5 → x
    REQUIRE(g.connect(loId, 0, ecId, 1));   // 0 → lo
    REQUIRE(g.connect(hiId, 0, ecId, 2));   // 3 → hi
    REQUIRE(g.connect(ecId, 3, svId, 2));   // clamp result → setVar value

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx = makeApiContext(api, vars);
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    REQUIRE(vars.count("r") == 1);
    CHECK(vars["r"].f == doctest::Approx(3.0f));
}

TEST_CASE("EngineCall: signatureOf reflects isExec + mirrored params/results")
{
    HC::Node exec; exec.type = NT::EngineCall; exec.hasArg = true;
    exec.params = { { "entity", P::Int }, { "position", P::Color } };
    const auto es = HC::signatureOf(exec);
    CHECK(es.execIns.size() == 1);          // exec node has flow pins
    CHECK(es.execOuts.size() == 1);
    CHECK(es.dataIns.size() == 2);

    HC::Node pure; pure.type = NT::EngineCall; pure.hasArg = false;
    pure.params  = { { "x", P::Float } };
    pure.results = { { "result", P::Float } };
    const auto ps = HC::signatureOf(pure);
    CHECK(ps.execIns.empty());              // pure node is a compact data chip
    CHECK(ps.execOuts.empty());
    CHECK(ps.dataIns.size() == 1);
    CHECK(ps.dataOuts.size() == 1);
}

TEST_CASE("EngineCall: round-trips through JSON (type by name + mirrored signature)")
{
    HC::Graph g;
    HC::Node ec; ec.type = NT::EngineCall; ec.s = "World.Transform.setPosition"; ec.hasArg = true;
    ec.params = { { "entity", P::Int }, { "position", P::Color } };
    g.addNode(ec);

    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.nodes.size() == 1);
    CHECK(loaded.nodes[0].type == NT::EngineCall);
    CHECK(loaded.nodes[0].s == "World.Transform.setPosition");
    CHECK(loaded.nodes[0].hasArg == true);            // isExec survives
    REQUIRE(loaded.nodes[0].params.size() == 2);
    CHECK(loaded.nodes[0].params[1].type == P::Color);
}

// ═══ Random library (seeded, bounded, reproducible) ══════════════════════════

TEST_CASE("Random: seeded → reproducible; ranges bounded; chance extremes")
{
    Ctx c{};   // no engine state needed
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // Same seed → same sequence.
    call("Core.Random.setSeed", { Value::ofInt(1234) });
    const float a0 = call("Core.Random.value", {})[0].f;
    const float a1 = call("Core.Random.value", {})[0].f;
    call("Core.Random.setSeed", { Value::ofInt(1234) });
    CHECK(call("Core.Random.value", {})[0].f == doctest::Approx(a0));
    CHECK(call("Core.Random.value", {})[0].f == doctest::Approx(a1));

    // value() ∈ [0, 1).
    for (int i = 0; i < 200; ++i)
    { const float v = call("Core.Random.value", {})[0].f; CHECK(v >= 0.0f); CHECK(v < 1.0f); }

    // Degenerate ranges collapse to the endpoint.
    CHECK(call("Core.Random.range",    { Value::ofFloat(5.0f), Value::ofFloat(5.0f) })[0].f == doctest::Approx(5.0f));
    CHECK(call("Core.Random.rangeInt", { Value::ofInt(7),      Value::ofInt(7) })[0].i == 7);

    // rangeInt is inclusive on both ends; swaps reversed bounds.
    for (int i = 0; i < 200; ++i)
    { const int v = call("Core.Random.rangeInt", { Value::ofInt(6), Value::ofInt(1) })[0].i; CHECK(v >= 1); CHECK(v <= 6); }

    // chance(1) always true, chance(0) always false.
    CHECK(call("Core.Random.chance", { Value::ofFloat(1.0f) })[0].b == true);
    CHECK(call("Core.Random.chance", { Value::ofFloat(0.0f) })[0].b == false);
}

// ═══ Time / frame clock ═══════════════════════════════════════════════════════

TEST_CASE("Time: advancing the clock reflects through the registry")
{
    Ctx c{};
    auto call = [&](const char* id){ return HE::impl::find(id)->invoke(c, {}); };

    HE::impl::time::reset();
    CHECK(call("Core.Time.frameCount")[0].i == 0);
    CHECK(call("Core.Time.elapsed")[0].d == doctest::Approx(0.0f));

    HE::impl::time::advance(0.5f);
    HE::impl::time::advance(0.25f);
    CHECK(call("Core.Time.deltaTime")[0].f  == doctest::Approx(0.25f)); // last dt
    CHECK(call("Core.Time.elapsed")[0].d    == doctest::Approx(0.75f)); // accumulated
    CHECK(call("Core.Time.frameCount")[0].i == 2);

    HE::impl::time::reset();
    CHECK(call("Core.Time.elapsed")[0].d    == doctest::Approx(0.0f));
    CHECK(call("Core.Time.frameCount")[0].i == 0);
}

TEST_CASE("Time: the time scale dilates delta and elapsed, never the raw frame time")
{
    Ctx c{};
    auto call    = [&](const char* id){ return HE::impl::find(id)->invoke(c, {}); };
    auto setScale = [&](float s){ HE::impl::find("Core.Time.setTimeScale")->invoke(c, { Value::ofFloat(s) }); };

    HE::impl::time::reset();
    CHECK(call("Core.Time.timeScale")[0].f == doctest::Approx(1.0f)); // play never starts scaled

    // Fast-forward: gameplay sees 2× the time, the app's own frame time is untouched.
    setScale(2.0f);
    HE::impl::time::advance(0.5f);
    CHECK(call("Core.Time.deltaTime")[0].f         == doctest::Approx(1.0f));
    CHECK(call("Core.Time.unscaledDeltaTime")[0].f == doctest::Approx(0.5f));
    CHECK(call("Core.Time.elapsed")[0].d           == doctest::Approx(1.0f)); // scaled, like deltaTime

    // Pause: the game clock stands still while frames keep coming.
    setScale(0.0f);
    HE::impl::time::advance(0.5f);
    CHECK(call("Core.Time.deltaTime")[0].f         == doctest::Approx(0.0f));
    CHECK(call("Core.Time.unscaledDeltaTime")[0].f == doctest::Approx(0.5f));
    CHECK(call("Core.Time.elapsed")[0].d           == doctest::Approx(1.0f)); // did not move
    CHECK(call("Core.Time.frameCount")[0].i        == 2);                     // frames still count

    // Clamped in the C++ setter, so every frontend inherits the same bounds.
    setScale(-3.0f);
    CHECK(call("Core.Time.timeScale")[0].f == doctest::Approx(0.0f));
    setScale(1000.0f);
    CHECK(call("Core.Time.timeScale")[0].f == doctest::Approx(HE::impl::time::kMaxTimeScale));

    // A play-start reset lifts a pause: nobody may inherit the last session's scale.
    HE::impl::time::reset();
    CHECK(call("Core.Time.timeScale")[0].f == doctest::Approx(1.0f));
    HE::impl::time::advance(0.25f);
    CHECK(call("Core.Time.deltaTime")[0].f == doctest::Approx(0.25f));
}

// ═══ Input snapshot ═══════════════════════════════════════════════════════════

namespace {
Value enumArg(int v) { Value e = Value::ofInt(v); e.type = P::Enum; return e; }
}

TEST_CASE("Input: the pushed snapshot reflects through the registry")
{
    using Engine::Input::Key;
    using Engine::Input::MouseButton;
    Ctx c{};
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    auto key = [](Key k) { return enumArg(static_cast<int>(k)); };
    auto btn = [](MouseButton b) { return enumArg(static_cast<int>(b)); };

    HE::impl::input::clear();
    CHECK(call("Input.Keyboard.isDown", { key(Key::W) })[0].b == false);

    // The snapshot is keyed by SDL's scancode names; Key names the same keys.
    HE::impl::input::setKeysDown({ "W", "Space", "Left Shift" });
    HE::impl::input::setMouse({ 12.0f, 34.0f }, { 1.0f, -2.0f }, (1u << 0) | (1u << 2) | (1u << 4),
                             { -1.0f, 3.0f });

    CHECK(call("Input.Keyboard.isDown", { key(Key::W) })[0].b         == true);
    CHECK(call("Input.Keyboard.isDown", { key(Key::Space) })[0].b     == true);
    CHECK(call("Input.Keyboard.isDown", { key(Key::LeftShift) })[0].b == true);
    CHECK(call("Input.Keyboard.isDown", { key(Key::A) })[0].b         == false);
    CHECK(call("Input.Mouse.isDown", { btn(MouseButton::Left) })[0].b   == true);
    CHECK(call("Input.Mouse.isDown", { btn(MouseButton::Right) })[0].b  == false);
    CHECK(call("Input.Mouse.isDown", { btn(MouseButton::Middle) })[0].b == true);
    CHECK(call("Input.Mouse.isDown", { btn(MouseButton::X1) })[0].b     == false);
    CHECK(call("Input.Mouse.isDown", { btn(MouseButton::X2) })[0].b     == true);

    const Value pos = call("Input.Mouse.position", {})[0];
    CHECK(pos.v2.x == doctest::Approx(12.0f));
    CHECK(pos.v2.y == doctest::Approx(34.0f));
    const Value d = call("Input.Mouse.delta", {})[0];
    CHECK(d.v2.x == doctest::Approx(1.0f));
    CHECK(d.v2.y == doctest::Approx(-2.0f));
    const Value sc = call("Input.Mouse.scrollDelta", {})[0];   // both wheel axes
    CHECK(sc.v2.x == doctest::Approx(-1.0f));
    CHECK(sc.v2.y == doctest::Approx(3.0f));

    CHECK(call("Input.Touch.count", {})[0].i == 0);
    HE::impl::input::setTouches({ { 7, { 0.25f, 0.5f } }, { 9, { 0.75f, 0.1f } } });
    CHECK(call("Input.Touch.count", {})[0].i == 2);
    CHECK(call("Input.Touch.id", { Value::ofInt(1) })[0].i == 9);
    const Value tp = call("Input.Touch.position", { Value::ofInt(0) })[0];
    CHECK(tp.v2.x == doctest::Approx(0.25f));
    CHECK(tp.v2.y == doctest::Approx(0.5f));
    // An index past the fingers is no finger, not a crash.
    CHECK(call("Input.Touch.id", { Value::ofInt(2) })[0].i == 0);
    CHECK(call("Input.Touch.position", { Value::ofInt(-1) })[0].v2.x == doctest::Approx(0.0f));

    HE::impl::input::clear();
}

TEST_CASE("Input: every Key is one SDL scancode with a name, none twice")
{
    using Engine::Input::Key;
    const auto& d = enumDesc(Key{});
    // Hold each named SDL scancode alone: every Key answers to one name, and no
    // two Keys to the same name. (SDL names a few scancodes alike — Return and
    // Return2 — and the snapshot is keyed by name, so those read as one key.)
    std::set<std::string> taken;
    for (size_t i = 0; i < d.entries.size(); ++i)
    {
        std::set<std::string> names;
        for (int sc = 0; sc < SDL_SCANCODE_COUNT; ++sc)
        {
            const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(sc));
            if (!n || !*n) continue;
            HE::impl::input::setKeysDown({ n });
            if (Engine::Input::Keyboard::isDown(static_cast<Key>(i))) names.insert(n);
        }
        CHECK_MESSAGE(names.size() == 1, d.entries[i]);
        if (!names.empty()) CHECK_MESSAGE(taken.insert(*names.begin()).second, d.entries[i]);
    }
    // The few the old string rows were written with, by their old SDL spelling.
    const std::pair<Key, const char*> spellings[] = {
        { Key::W, "W" }, { Key::Space, "Space" }, { Key::LeftShift, "Left Shift" }, { Key::Enter, "Return" },
        { Key::Num1, "1" }, { Key::Keypad5, "Keypad 5" }, { Key::Escape, "Escape" }, { Key::Up, "Up" },
    };
    for (const auto& [k, name] : spellings)
    {
        HE::impl::input::setKeysDown({ name });
        CHECK_MESSAGE(Engine::Input::Keyboard::isDown(k), name);
    }
    HE::impl::input::clear();
}

TEST_CASE("Input mode: one exec row with the enum, and GameAndUI by default")
{
    using Engine::Input::InputMode;
    Ctx c{};
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // The default matters more than it looks: it is what every project that
    // never touches the mode gets, and it has to be the behaviour that existed
    // before modes did, or upgrading changes a game nobody edited.
    HE::impl::input::setMode(HE::impl::input::Mode::GameAndUI);
    CHECK(call("Input.Routing.mode", {})[0].i == static_cast<int>(InputMode::GameAndUI));

    call("Input.Routing.setMode", { enumArg(static_cast<int>(InputMode::UIOnly)) });
    CHECK(HE::impl::input::mode() == HE::impl::input::Mode::UIOnly);
    CHECK(Engine::Input::Routing::mode() == InputMode::UIOnly);

    call("Input.Routing.setMode", { enumArg(static_cast<int>(InputMode::GameOnly)) });
    CHECK(HE::impl::input::mode() == HE::impl::input::Mode::GameOnly);
    CHECK(call("Input.Routing.mode", {})[0].type == P::Enum);

    // The mode is a decision, the snapshot is this frame's readings. Pushing a
    // frame must not undo the decision — the reason the mode does not live in
    // Snapshot, and the regression this check exists for.
    Engine::Input::Routing::setMode(InputMode::UIOnly);
    HE::impl::input::clear();
    CHECK(HE::impl::input::mode() == HE::impl::input::Mode::UIOnly);

    HE::impl::input::setMode(HE::impl::input::Mode::GameAndUI);
}

TEST_CASE("Input: the pushed gamepad state reflects through the registry")
{
    using Engine::Input::GamepadButton;
    using Engine::Input::GamepadAxis;
    Ctx c{};
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    auto btn = [](GamepadButton b) { return enumArg(static_cast<int>(b)); };
    auto ax  = [](GamepadAxis a) { return enumArg(static_cast<int>(a)); };

    HE::impl::input::clear();
    CHECK(call("Input.Gamepad.isConnected", {})[0].b == false);
    CHECK(call("Input.Gamepad.isDown", { btn(GamepadButton::South) })[0].b == false);
    CHECK(call("Input.Gamepad.axis", { ax(GamepadAxis::LeftX) })[0].f == doctest::Approx(0.0f));

    // SDL axis order: leftx, lefty, rightx, righty, lefttrigger, righttrigger.
    float axes[6] = { 0.5f, -0.25f, 0.0f, 0.0f, 1.0f, 0.0f };
    bool  buttons[16] = {};
    buttons[0]  = true; // south
    buttons[11] = true; // dpad up
    HE::impl::input::setGamepad(true, axes, 6, buttons, 16);

    CHECK(call("Input.Gamepad.isConnected", {})[0].b == true);
    CHECK(call("Input.Gamepad.isDown", { btn(GamepadButton::South) })[0].b  == true);
    CHECK(call("Input.Gamepad.isDown", { btn(GamepadButton::DPadUp) })[0].b == true);
    CHECK(call("Input.Gamepad.isDown", { btn(GamepadButton::East) })[0].b   == false);
    CHECK(call("Input.Gamepad.axis", { ax(GamepadAxis::LeftX) })[0].f       == doctest::Approx(0.5f));
    CHECK(call("Input.Gamepad.axis", { ax(GamepadAxis::LeftY) })[0].f       == doctest::Approx(-0.25f));
    CHECK(call("Input.Gamepad.axis", { ax(GamepadAxis::LeftTrigger) })[0].f == doctest::Approx(1.0f));

    // clear() wipes the pad too — a stale stick must not survive a session end.
    HE::impl::input::clear();
    CHECK(call("Input.Gamepad.isConnected", {})[0].b == false);
    CHECK(call("Input.Gamepad.axis", { ax(GamepadAxis::LeftX) })[0].f == doctest::Approx(0.0f));
}

TEST_CASE("Input: the pushed action states reflect through the registry, per player")
{
    Ctx c{};
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // Every polling row exists and is a pure getter, the player its last pin.
    for (const char* id : { "Input.Actions.isDown", "Input.Actions.wasPressed", "Input.Actions.wasReleased",
                            "Input.Actions.axis", "Input.Actions.axis2D" })
    {
        const HE::impl::ApiFn* fn = HE::impl::find(id);
        REQUIRE_MESSAGE(fn != nullptr, id);
        CHECK_FALSE(fn->isExec);
        CHECK(std::string(fn->params.back().handle) == "Player");
    }

    HE::impl::input::clearActions();
    CHECK(call("Input.Actions.isDown", { Value::ofString("Jump") })[0].b == false);
    CHECK(call("Input.Actions.axis", { Value::ofString("Move") })[0].f == doctest::Approx(0.0f));

    std::vector<HE::impl::input::ActionState> states(3);
    states[0].name = "Jump"; states[0].down = true; states[0].pressed = true;
    states[1].name = "Move"; states[1].x = -0.5f;
    states[2].name = "Look"; states[2].x = 0.25f; states[2].y = 1.0f;
    HE::impl::input::setActions(states);

    // The player left off is local player 1.
    CHECK(call("Input.Actions.isDown",      { Value::ofString("Jump") })[0].b == true);
    CHECK(call("Input.Actions.wasPressed",  { Value::ofString("Jump") })[0].b == true);
    CHECK(call("Input.Actions.wasReleased", { Value::ofString("Jump") })[0].b == false);
    CHECK(call("Input.Actions.axis",        { Value::ofString("Move") })[0].f == doctest::Approx(-0.5f));
    const glm::vec2 look = call("Input.Actions.axis2D", { Value::ofString("Look") })[0].v2;
    CHECK(look.x == doctest::Approx(0.25f));
    CHECK(look.y == doctest::Approx(1.0f));
    // An action the project does not have: false and zero, never an error.
    CHECK(call("Input.Actions.isDown", { Value::ofString("Nope") })[0].b == false);
    CHECK(call("Input.Actions.axis2D", { Value::ofString("Nope") })[0].v2.x == doctest::Approx(0.0f));

    // Player 2 has its own states; a player that is not local reads nothing.
    HE::impl::player::clear();
    HE::impl::player::setControllers({ 7, 8 });
    std::vector<HE::impl::input::ActionState> second(1);
    second[0].name = "Jump"; second[0].released = true;
    HE::impl::input::setActions(second, 1);
    CHECK(call("Input.Actions.wasReleased", { Value::ofString("Jump"), Value::ofRef(8) })[0].b == true);
    CHECK(call("Input.Actions.isDown",      { Value::ofString("Jump"), Value::ofRef(8) })[0].b == false);
    CHECK(call("Input.Actions.isDown",      { Value::ofString("Jump"), Value::ofRef(7) })[0].b == true);
    CHECK(call("Input.Actions.isDown",      { Value::ofString("Jump"), Value::ofRef(99) })[0].b == false);
    HE::impl::player::clear();

    // The per-frame snapshot clear must NOT wipe the actions (two writers, two
    // tables — see the implementation note), the session end does.
    HE::impl::input::clear();
    CHECK(call("Input.Actions.isDown", { Value::ofString("Jump") })[0].b == true);
    HE::impl::input::clearActions();
    CHECK(call("Input.Actions.isDown", { Value::ofString("Jump") })[0].b == false);
}

// ═══ Transform value type ═════════════════════════════════════════════════════

TEST_CASE("Transform: ConstTransform flows through Set as a Transform value")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    HC::Node ct; ct.type = NT::ConstTransform;
    ct.tpos = { 1.0f, 2.0f, 3.0f }; ct.trot = { 10.0f, 20.0f, 30.0f }; ct.tscl = { 4.0f, 5.0f, 6.0f };
    const int ctId = g.addNode(ct);
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "t"; sv.propType = P::Transform;
    const int svId = g.addNode(sv);
    REQUIRE(g.connect(evId, 0, svId, 0));   // exec
    REQUIRE(g.connect(ctId, 0, svId, 2));   // ConstTransform out → SetVariable value

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx;
    ctx.setVariable = [&vars](const std::string& n, const Value& v){ vars[n] = v; };
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    REQUIRE(vars.count("t") == 1);
    CHECK(vars["t"].type == P::Transform);
    CHECK(vars["t"].tpos.x == doctest::Approx(1.0f));
    CHECK(vars["t"].trot.y == doctest::Approx(20.0f));
    CHECK(vars["t"].tscl.z == doctest::Approx(6.0f));
}

TEST_CASE("Transform: ConstTransform round-trips through JSON")
{
    HC::Graph g;
    HC::Node ct; ct.type = NT::ConstTransform;
    ct.tpos = { 1.0f, 2.0f, 3.0f }; ct.trot = { 4.0f, 5.0f, 6.0f }; ct.tscl = { 7.0f, 8.0f, 9.0f };
    g.addNode(ct);

    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.nodes.size() == 1);
    CHECK(loaded.nodes[0].type == NT::ConstTransform);
    CHECK(loaded.nodes[0].tpos.y == doctest::Approx(2.0f));
    CHECK(loaded.nodes[0].trot.z == doctest::Approx(6.0f));
    CHECK(loaded.nodes[0].tscl.x == doctest::Approx(7.0f));
}

TEST_CASE("Transform: a Transform variable defaults to identity")
{
    HC::Variable v; v.name = "xf"; v.type = P::Transform;
    const Value d = HC::variableDefaultValue(v);
    CHECK(d.type == P::Transform);
    CHECK(d.tpos.x == doctest::Approx(0.0f));
    CHECK(d.trot.x == doctest::Approx(0.0f));
    CHECK(d.tscl.x == doctest::Approx(1.0f));
    CHECK(d.tscl.z == doctest::Approx(1.0f));
}

TEST_CASE("Transform: an edited variable default seeds the value + survives JSON")
{
    HC::Graph g;
    HC::Variable v; v.name = "spawnAt"; v.type = P::Transform;
    v.tpos = { 5.0f, 6.0f, 7.0f }; v.trot = { 0.0f, 90.0f, 0.0f }; v.tscl = { 2.0f, 2.0f, 2.0f };
    g.variables.push_back(v);

    const Value d = HC::variableDefaultValue(g.variables[0]);
    CHECK(d.tpos.x == doctest::Approx(5.0f));
    CHECK(d.trot.y == doctest::Approx(90.0f));
    CHECK(d.tscl.z == doctest::Approx(2.0f));

    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.variables.size() == 1);
    CHECK(loaded.variables[0].tpos.z == doctest::Approx(7.0f));
    CHECK(loaded.variables[0].trot.y == doctest::Approx(90.0f));
    CHECK(loaded.variables[0].tscl.x == doctest::Approx(2.0f));
}

// ═══ Array variables + array-op nodes ═════════════════════════════════════════

TEST_CASE("Array: an array variable defaults to empty; round-trips through JSON")
{
    HC::Graph g;
    HC::Variable v; v.name = "nums"; v.type = P::Int; v.isArray = true;
    g.variables.push_back(v);

    const Value d = HC::variableDefaultValue(v);
    CHECK(d.isArray == true);
    CHECK(d.type == P::Int);
    CHECK(d.items.empty());

    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.variables.size() == 1);
    CHECK(loaded.variables[0].isArray == true);
    CHECK(loaded.variables[0].type == P::Int);
}

TEST_CASE("Array: connect rejects an array pin joined to a scalar pin")
{
    HC::Graph g;
    HC::Node mk; mk.type = NT::ArrayMake; mk.propType = P::Int; const int mkId = g.addNode(mk);
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "n"; sv.propType = P::Int; /* isArray=false */
    const int svId = g.addNode(sv);
    // mk out (Int[]) → SetVariable value (Int scalar) must be rejected.
    CHECK(g.connect(mkId, 0, svId, 2) == false);
    // But an Int[] SetVariable accepts it.
    HC::Node sa; sa.type = NT::SetVariable; sa.s = "a"; sa.propType = P::Int; sa.isArray = true;
    const int saId = g.addNode(sa);
    CHECK(g.connect(mkId, 0, saId, 2) == true);
}

TEST_CASE("Array: Make → Add chain → Length + Get evaluate correctly")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    auto konst = [&](int val){ HC::Node c; c.type = NT::ConstInt; c.f[0] = (float)val; return g.addNode(c); };
    const int c10 = konst(10), c20 = konst(20), c30 = konst(30), ci1 = konst(1);
    auto arrNode = [&](NT t){ HC::Node n; n.type = t; n.propType = P::Int; return g.addNode(n); };
    const int mk  = arrNode(NT::ArrayMake);
    const int a1  = arrNode(NT::ArrayAdd);
    const int a2  = arrNode(NT::ArrayAdd);
    const int a3  = arrNode(NT::ArrayAdd);
    const int len = arrNode(NT::ArrayLength);
    const int get = arrNode(NT::ArrayGet);
    HC::Node sL; sL.type = NT::SetVariable; sL.s = "len"; sL.propType = P::Int; const int sLId = g.addNode(sL);
    HC::Node sE; sE.type = NT::SetVariable; sE.s = "el";  sE.propType = P::Int; const int sEId = g.addNode(sE);

    // Build the array: []→[10]→[10,20]→[10,20,30]. Add pins: array-in 0, value-in 1, array-out 2.
    REQUIRE(g.connect(mk, 0, a1, 0)); REQUIRE(g.connect(c10, 0, a1, 1));
    REQUIRE(g.connect(a1, 2, a2, 0)); REQUIRE(g.connect(c20, 0, a2, 1));
    REQUIRE(g.connect(a2, 2, a3, 0)); REQUIRE(g.connect(c30, 0, a3, 1));
    // Length (out pin 1) + Get index 1 (array-in 0, index-in 1, out pin 2).
    REQUIRE(g.connect(a3, 2, len, 0));
    REQUIRE(g.connect(a3, 2, get, 0)); REQUIRE(g.connect(ci1, 0, get, 1));
    // Drive via exec: Run → set len → set el.
    REQUIRE(g.connect(evId, 0, sLId, 0)); REQUIRE(g.connect(len, 1, sLId, 2));
    REQUIRE(g.connect(sLId, 1, sEId, 0)); REQUIRE(g.connect(get, 2, sEId, 2));

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx;
    ctx.setVariable = [&vars](const std::string& n, const Value& v){ vars[n] = v; };
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    REQUIRE(vars.count("len") == 1);
    REQUIRE(vars.count("el") == 1);
    CHECK(vars["len"].i == 3);   // three elements
    CHECK(vars["el"].i == 20);   // element at index 1
}

TEST_CASE("Array: Set / Insert / Remove / Contains / IndexOf evaluate correctly")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    auto konst = [&](int val){ HC::Node c; c.type = NT::ConstInt; c.f[0] = (float)val; return g.addNode(c); };
    auto arrNode = [&](NT t){ HC::Node n; n.type = t; n.propType = P::Int; return g.addNode(n); };
    auto setVar = [&](const char* name){ HC::Node s; s.type = NT::SetVariable; s.s = name; s.propType = P::Int; return g.addNode(s); };

    // Base array [10, 20, 30].
    const int mk = arrNode(NT::ArrayMake);
    const int a1 = arrNode(NT::ArrayAdd), a2 = arrNode(NT::ArrayAdd), a3 = arrNode(NT::ArrayAdd);
    const int c10 = konst(10), c20 = konst(20), c30 = konst(30);
    REQUIRE(g.connect(mk, 0, a1, 0)); REQUIRE(g.connect(c10, 0, a1, 1));
    REQUIRE(g.connect(a1, 2, a2, 0)); REQUIRE(g.connect(c20, 0, a2, 1));
    REQUIRE(g.connect(a2, 2, a3, 0)); REQUIRE(g.connect(c30, 0, a3, 1));

    // Set [1] = 99 → [10,99,30]; Insert 55 at 0 → [55,10,99,30]; Remove [3] → [55,10,99].
    const int st_ = arrNode(NT::ArraySet);    // pins: arr 0, idx 1, val 2, out 3
    const int ins = arrNode(NT::ArrayInsert); // pins: arr 0, idx 1, val 2, out 3
    const int rem = arrNode(NT::ArrayRemove); // pins: arr 0, idx 1, out 2
    const int c0 = konst(0), c1 = konst(1), c3 = konst(3), c55 = konst(55), c99 = konst(99);
    REQUIRE(g.connect(a3, 2, st_, 0)); REQUIRE(g.connect(c1, 0, st_, 1)); REQUIRE(g.connect(c99, 0, st_, 2));
    REQUIRE(g.connect(st_, 3, ins, 0)); REQUIRE(g.connect(c0, 0, ins, 1)); REQUIRE(g.connect(c55, 0, ins, 2));
    REQUIRE(g.connect(ins, 3, rem, 0)); REQUIRE(g.connect(c3, 0, rem, 1));

    // Probe the result: len, element 2 (=99), IndexOf 55 (=0), Contains 30 (removed → false).
    const int len = arrNode(NT::ArrayLength);   // arr 0, out 1
    const int get = arrNode(NT::ArrayGet);      // arr 0, idx 1, out 2
    const int idx = arrNode(NT::ArrayIndexOf);  // arr 0, val 1, out 2
    const int has = arrNode(NT::ArrayContains); // arr 0, val 1, out 2
    const int c2 = konst(2);
    REQUIRE(g.connect(rem, 2, len, 0));
    REQUIRE(g.connect(rem, 2, get, 0)); REQUIRE(g.connect(c2,  0, get, 1));
    REQUIRE(g.connect(rem, 2, idx, 0)); REQUIRE(g.connect(c55, 0, idx, 1));
    REQUIRE(g.connect(rem, 2, has, 0)); REQUIRE(g.connect(c30, 0, has, 1));

    const int sLen = setVar("len"), sEl = setVar("el"), sIdx = setVar("idx");
    HC::Node sb; sb.type = NT::SetVariable; sb.s = "has"; sb.propType = P::Bool; const int sHas = g.addNode(sb);
    REQUIRE(g.connect(evId, 0, sLen, 0)); REQUIRE(g.connect(len, 1, sLen, 2));
    REQUIRE(g.connect(sLen, 1, sEl, 0));  REQUIRE(g.connect(get, 2, sEl, 2));
    REQUIRE(g.connect(sEl, 1, sIdx, 0));  REQUIRE(g.connect(idx, 2, sIdx, 2));
    REQUIRE(g.connect(sIdx, 1, sHas, 0)); REQUIRE(g.connect(has, 2, sHas, 2));

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx;
    ctx.setVariable = [&vars](const std::string& n, const Value& v){ vars[n] = v; };
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    CHECK(vars["len"].i == 3);       // [55, 10, 99]
    CHECK(vars["el"].i  == 99);      // element 2
    CHECK(vars["idx"].i == 0);       // 55 is first
    CHECK(vars["has"].b == false);   // 30 was removed
}

TEST_CASE("Array: For Each runs the body per element and Done afterwards")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    auto konst = [&](int val){ HC::Node c; c.type = NT::ConstInt; c.f[0] = (float)val; return g.addNode(c); };
    auto arrNode = [&](NT t){ HC::Node n; n.type = t; n.propType = P::Int; return g.addNode(n); };

    // Array [5, 6, 7].
    const int mk = arrNode(NT::ArrayMake);
    const int a1 = arrNode(NT::ArrayAdd), a2 = arrNode(NT::ArrayAdd), a3 = arrNode(NT::ArrayAdd);
    const int c5 = konst(5), c6 = konst(6), c7 = konst(7);
    REQUIRE(g.connect(mk, 0, a1, 0)); REQUIRE(g.connect(c5, 0, a1, 1));
    REQUIRE(g.connect(a1, 2, a2, 0)); REQUIRE(g.connect(c6, 0, a2, 1));
    REQUIRE(g.connect(a2, 2, a3, 0)); REQUIRE(g.connect(c7, 0, a3, 1));

    // ForEach pins: execIn 0, Body 1, Done 2, Array-in 3, Element-out 4, Index-out 5.
    const int fe = arrNode(NT::ForEach);
    REQUIRE(g.connect(evId, 0, fe, 0));
    REQUIRE(g.connect(a3, 2, fe, 3));

    // Body: el = Element (Int), then sum = sum + el (Add is Float-typed; the Int
    // element coerces through the Float read of the variable).
    HC::Node se; se.type = NT::SetVariable; se.s = "el"; se.propType = P::Int; const int seId = g.addNode(se);
    HC::Node gv; gv.type = NT::GetVariable; gv.s = "sum"; gv.propType = P::Float; const int gvId = g.addNode(gv);
    HC::Node ge; ge.type = NT::GetVariable; ge.s = "el";  ge.propType = P::Float; const int geId = g.addNode(ge);
    HC::Node ad; ad.type = NT::Add; const int adId = g.addNode(ad);           // A 0, B 1, out 2
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "sum"; sv.propType = P::Float; const int svId = g.addNode(sv);
    REQUIRE(g.connect(fe, 1, seId, 0));       // Body exec → set el
    REQUIRE(g.connect(fe, 4, seId, 2));       // Element → el
    REQUIRE(g.connect(seId, 1, svId, 0));     // then → set sum
    REQUIRE(g.connect(gvId, 0, adId, 0));     // sum → A
    REQUIRE(g.connect(geId, 0, adId, 1));     // el → B
    REQUIRE(g.connect(adId, 2, svId, 2));     // sum + el → sum

    // Done: set "done" = index count sentinel 1.
    HC::Node sd; sd.type = NT::SetVariable; sd.s = "done"; sd.propType = P::Float; const int sdId = g.addNode(sd);
    HC::Node c1f; c1f.type = NT::ConstFloat; c1f.f[0] = 1.0f; const int c1fId = g.addNode(c1f);
    REQUIRE(g.connect(fe, 2, sdId, 0));
    REQUIRE(g.connect(c1fId, 0, sdId, 2));

    std::unordered_map<std::string, Value> vars;
    vars["sum"] = Value::ofFloat(0.0f);
    std::string history;
    HC::Context ctx;
    ctx.getVariable = [&vars](const std::string& n){ auto it = vars.find(n); return it != vars.end() ? it->second : Value{}; };
    ctx.setVariable = [&vars, &history](const std::string& n, const Value& v){
        vars[n] = v;
        history += n + "=" + std::to_string(v.type == HorizonCode::PinType::Int ? (float)v.i : v.f) + ";"; };
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);

    INFO("history: ", history);
    CHECK(vars["sum"].f == doctest::Approx(18.0f));   // 5 + 6 + 7
    CHECK(vars["done"].f == doctest::Approx(1.0f));   // Done fired after the loop
}

TEST_CASE("Array: default slots seed the variable and survive JSON")
{
    HC::Graph g;
    HC::Variable v; v.name = "nums"; v.type = P::Int; v.isArray = true;
    v.defaultItems.push_back(Value::ofInt(7));
    v.defaultItems.push_back(Value::ofInt(8));
    v.defaultItems.push_back(Value::ofInt(9));
    g.variables.push_back(v);

    // The default seeds a filled array (not an empty one anymore).
    const Value d = HC::variableDefaultValue(g.variables[0]);
    CHECK(d.isArray == true);
    REQUIRE(d.items.size() == 3);
    CHECK(d.items[0].i == 7);
    CHECK(d.items[2].i == 9);

    // Slots round-trip through JSON (typed per element).
    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.variables.size() == 1);
    REQUIRE(loaded.variables[0].defaultItems.size() == 3);
    CHECK(loaded.variables[0].defaultItems[1].i == 8);

    // A Transform-element array round-trips its 9 components per slot.
    HC::Graph g2;
    HC::Variable t; t.name = "xfs"; t.type = P::Transform; t.isArray = true;
    Value xf = Value::ofTransform({ 1, 2, 3 }, { 4, 5, 6 }, { 7, 8, 9 });
    t.defaultItems.push_back(xf);
    g2.variables.push_back(t);
    HC::Graph loaded2;
    REQUIRE(HC::fromJson(HC::toJson(g2), loaded2));
    REQUIRE(loaded2.variables[0].defaultItems.size() == 1);
    CHECK(loaded2.variables[0].defaultItems[0].trot.y == doctest::Approx(5.0f));
    CHECK(loaded2.variables[0].defaultItems[0].tscl.z == doctest::Approx(9.0f));
}

TEST_CASE("Array: For Each adopts the wired array's element type + class")
{
    HC::Graph g;
    // A String array source and a fresh (Float-default) ForEach.
    HC::Node mk; mk.type = NT::ArrayMake; mk.propType = P::String; const int mkId = g.addNode(mk);
    HC::Node fe; fe.type = NT::ForEach; /* propType defaults Float */ const int feId = g.addNode(fe);
    // Pre-wire the Element output (Float) somewhere — it must drop on retype.
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "x"; sv.propType = P::Float; const int svId = g.addNode(sv);
    REQUIRE(g.connect(feId, 4, svId, 2));   // Element (Float) → set x (Float)

    // Without adoption a String[] → Float[] connect is rejected.
    CHECK(g.connect(mkId, 0, feId, 3) == false);

    // With adoption the ForEach retypes to String, the stale Element link drops,
    // and the connect succeeds.
    HC::adoptForEachElementType(g, mkId, 0, feId, 3);
    CHECK(g.findNode(feId)->propType == P::String);
    CHECK(g.connect(mkId, 0, feId, 3) == true);
    bool elementLinkAlive = false;
    for (const auto& l : g.links) if (l.srcNode == feId && l.srcPin == 4) elementLinkAlive = true;
    CHECK(elementLinkAlive == false);

    // Object arrays carry the element class onto the ForEach (member menus).
    HC::Graph g2;
    HC::Variable ov; ov.name = "objs"; ov.type = P::Ref; ov.isArray = true;
    ov.className = "Classes/Enemy.hasset";
    g2.variables.push_back(ov);
    HC::Node gv; gv.type = NT::GetVariable; gv.s = "objs"; gv.propType = P::Ref; gv.isArray = true;
    const int gvId = g2.addNode(gv);
    HC::Node fe2; fe2.type = NT::ForEach; const int fe2Id = g2.addNode(fe2);
    HC::adoptForEachElementType(g2, gvId, 0, fe2Id, 3);   // GetVariable dataOut = pin 0
    CHECK(g2.findNode(fe2Id)->propType == P::Ref);
    CHECK(g2.findNode(fe2Id)->s == "Classes/Enemy.hasset");
    CHECK(g2.connect(gvId, 0, fe2Id, 3) == true);
}

// ═══ String / Camera / Environment / Entity-query / Audio groups ══════════════

TEST_CASE("String: the registry's string library evaluates correctly")
{
    Ctx c{};
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    auto S = [](const char* s){ return Value::ofString(s); };

    CHECK(call("Core.String.length",    { S("hello") })[0].i == 5);
    // Exact and case-sensitive, and — the whole reason it exists — it tells two
    // DIFFERENT texts apart, which the Equals operator node cannot: that one
    // compares floats, and every string coerces to 0 on the way in.
    CHECK(call("Core.String.equals",    { S("open"), S("open") })[0].b == true);
    CHECK(call("Core.String.equals",    { S("open"), S("quit") })[0].b == false);
    CHECK(call("Core.String.equals",    { S("Open"), S("open") })[0].b == false);
    CHECK(call("Core.String.equals",    { S(""),     S("") })[0].b == true);
    CHECK(call("Core.String.substring", { S("hello world"), Value::ofInt(6), Value::ofInt(5) })[0].s == "world");
    CHECK(call("Core.String.contains",  { S("hello"), S("ell") })[0].b == true);
    CHECK(call("Core.String.find",      { S("hello"), S("lo") })[0].i == 3);
    CHECK(call("Core.String.find",      { S("hello"), S("xyz") })[0].i == -1);
    CHECK(call("Core.String.replace",   { S("a-b-c"), S("-"), S("+") })[0].s == "a+b+c");
    CHECK(call("Core.String.toUpper",   { S("MiXeD") })[0].s == "MIXED");
    CHECK(call("Core.String.toLower",   { S("MiXeD") })[0].s == "mixed");
    CHECK(call("Core.String.trim",      { S("  pad  ") })[0].s == "pad");
    CHECK(call("Core.String.startsWith",{ S("hello"), S("he") })[0].b == true);
    CHECK(call("Core.String.endsWith",  { S("hello"), S("lo") })[0].b == true);
    CHECK(call("Core.String.toNumber",  { S("3.5") })[0].f == doctest::Approx(3.5f));
    CHECK(call("Core.String.toNumber",  { S("nope") })[0].f == doctest::Approx(0.0f));
}

TEST_CASE("Camera + Environment: registry knobs reach the world's components")
{
    HorizonWorld world;
    auto camE = world.createEntity("Cam");
    TransformComponent tc; tc.position = { 1, 2, 3 };
    world.registry().emplace<TransformComponent>(camE, tc);
    CameraComponent cc; cc.isMain = true; cc.fovDegrees = 60.0f;
    world.registry().emplace<CameraComponent>(camE, cc);
    auto envE = world.createEntity("Env");
    world.registry().emplace<EnvironmentComponent>(envE);

    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // Camera transform + fov round-trip through the registry. The setter is fed a
    // COLOR on purpose — that is the shape a pre-Vec3 graph still sends.
    CHECK(call("Rendering.Camera.position", {})[0].v3.y == doctest::Approx(2.0f));
    call("Rendering.Camera.setPosition", { Value::ofColor({ 9, 8, 7, 0 }) });
    CHECK(world.registry().get<TransformComponent>(camE).position.x == doctest::Approx(9.0f));
    call("Rendering.Camera.setFov", { Value::ofFloat(90.0f) });
    CHECK(call("Rendering.Camera.fov", {})[0].f == doctest::Approx(90.0f));

    // Environment knobs write into the EnvironmentComponent.
    call("World.Environment.setTimeOfDay",     { Value::ofFloat(0.25f) });
    call("World.Environment.setCloudCoverage", { Value::ofFloat(0.8f) });
    call("World.Environment.setFogDensity",    { Value::ofFloat(0.1f) });
    call("World.Weather.setWindSpeed",         { Value::ofFloat(4.0f) });
    const auto& env = world.registry().get<EnvironmentComponent>(envE);
    CHECK(env.timeOfDay == doctest::Approx(0.25f));
    CHECK(env.cloudCoverage == doctest::Approx(0.8f));
    CHECK(env.fogDensity == doctest::Approx(0.1f));
    CHECK(call("World.Weather.windSpeed", {})[0].f == doctest::Approx(4.0f));

    // The X-list generation covers EVERY component field and all four kinds:
    // float (above), bool, int and RGB colour. A colour stays a Color pin even
    // though it is three floats — it wants the editor's colour picker, not three
    // number fields — and it reads back OPAQUE.
    call("World.Environment.setNebulaCoverage", { Value::ofFloat(0.9f) });
    CHECK(env.nebulaCoverage == doctest::Approx(0.9f));
    CHECK(call("World.Environment.nebulaCoverage", {})[0].f == doctest::Approx(0.9f));
    call("World.Environment.setDayNightCycleEnabled", { Value::ofBool(true) });
    CHECK(env.dayNightCycle == true);
    CHECK(call("World.Environment.isDayNightCycleEnabled", {})[0].b == true);
    call("World.Environment.setNebulaQuality", { Value::ofInt(2) });
    CHECK(env.nebulaQuality == 2);
    CHECK(call("World.Environment.nebulaQuality", {})[0].i == 2);
    call("World.Environment.setNebulaColor2", { Value::ofColor({ 0.1f, 0.2f, 0.3f, 0.0f }) });
    CHECK(env.nebulaColor2.y == doctest::Approx(0.2f));
    CHECK(call("World.Environment.nebulaColor2", {})[0].col.z == doctest::Approx(0.3f));
    CHECK(call("World.Environment.nebulaColor2", {})[0].col.w == doctest::Approx(1.0f));
    // An int field is its enum now: out of range is clamped into it.
    call("World.Environment.setNebulaQuality", { Value::ofInt(7) });
    CHECK(env.nebulaQuality == 2);
    // The season: a field like the others, plus the one sky call that is not a field.
    call("World.Environment.setSeason", { Value::ofFloat(3.0f) });
    CHECK(call("World.Environment.season", {})[0].f == doctest::Approx(3.0f));
    call("World.Environment.fadeSeason", { Value::ofFloat(0.0f), Value::ofFloat(2.0f) });
    CHECK(env.seasonTarget == doctest::Approx(4.0f));   // winter to spring: forward
    CHECK(env.seasonFadeLeft == doctest::Approx(2.0f));
    call("World.Environment.fadeSeason", { Value::ofFloat(2.0f), Value::ofFloat(0.0f) });
    CHECK(env.season == doctest::Approx(2.0f));
    // Registry sanity: one getter + one setter row per field, the six weather
    // fields in World.Weather and the rest in World.Environment.
    int envRows = 0, weatherRows = 0;
    for (const auto& fn : HE::impl::registry())
    {
        if (std::string(fn.id).rfind("World.Environment.", 0) == 0) ++envRows;
        if (std::string(fn.id).rfind("World.Weather.", 0) == 0) ++weatherRows;
    }
    CHECK(envRows == 2 * (43 + 6 + 7 + 10) + 1);   // float + bool + int + colour fields, and fadeSeason
    CHECK(weatherRows == 2 * 6);
}

// ═══ Spawning a class: the host service contract ══════════════════════════════
// entity.spawnClass is the row that made "spawn something furnished" reachable
// from Lua, Python and generated C++ at all — before it, ScriptApi::spawn's bare
// entity was the only door. What it can NOT do is reach EntityHost itself: the
// hosts wrap that call in a service that resolves the class's engine base and
// registers a PlayerCharacter with the PlayerHost, and a row going round that
// would hand back the half-built object those steps exist to prevent. So the
// contract tested here is the one with the HOST — that the row asks the service,
// asks it the right thing, and survives every way the service can say no. The
// furnished entity itself is driven end to end in test_entity_host.cpp.

TEST_CASE("Spawn class: an unbound host service is a logged 0, never a crash")
{
    // The state a Ctx is in wherever no session is running: the editor outside
    // play mode, a tool, this test. Every field null is an ORDINARY state in this
    // API (see the tolerance note in EngineApi.h), so the answer has to be a 0
    // and a log line — calling straight through the empty std::function would
    // throw std::bad_function_call out of a script call instead.
    Ctx none{};
    CHECK(HE::impl::entity::spawnClass(none, "Classes/Bullet.hasset", 1.0f, 2.0f, 3.0f) == 0u);
    CHECK(HE::impl::entity::spawnClassRotated(none, "Classes/Bullet.hasset",
                                             1.0f, 2.0f, 3.0f, 0.0f, 90.0f, 0.0f) == 0u);
    CHECK_NOTHROW(HE::impl::entity::destroyObject(none, 7u));
    CHECK_NOTHROW(HE::impl::entity::destroyObject(none, 0u));

    // …and through the registry dispatch, which is the path a script takes.
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(none, a); };
    CHECK(call("World.Entity.spawnClass", { Value::ofString("Classes/Bullet.hasset"),
                                            Value::ofVec3({ 1.0f, 2.0f, 3.0f }) })[0].i == 0);
    CHECK_NOTHROW(call("World.Entity.destroyObject", { Value::ofRef(5u) }));
}

TEST_CASE("Spawn class: the position is always stated, the rotation only when asked")
{
    // The distinction the two rows exist for. "Leave the rotation the class
    // authored" and "face zero degrees" are different requests, and the only
    // thing carrying that difference to the host is a null pointer — a defaulted
    // 0,0,0 would silently re-aim every spawn that never asked for a facing.
    // Recorded here at the boundary, because by the time EntityHost has applied
    // it the two are indistinguishable.
    struct Seen { std::string path; bool hadPos = false, hadRot = false;
                  float pos[3]{}, rot[3]{}; int calls = 0; } seen;

    Ctx c{};
    c.createObject = [&](const std::string& p, const float* pos, const float* rot) -> uint32_t
    {
        ++seen.calls;
        seen.path   = p;
        seen.hadPos = pos != nullptr;
        seen.hadRot = rot != nullptr;
        if (pos) { seen.pos[0] = pos[0]; seen.pos[1] = pos[1]; seen.pos[2] = pos[2]; }
        if (rot) { seen.rot[0] = rot[0]; seen.rot[1] = rot[1]; seen.rot[2] = rot[2]; }
        return 0u;   // "unknown class" — the lookup is not what this test is about
    };

    HE::impl::entity::spawnClass(c, "Classes/Crate.hasset", 4.0f, 5.0f, 6.0f);
    CHECK(seen.calls == 1);
    CHECK(seen.path == "Classes/Crate.hasset");
    CHECK(seen.hadPos);
    CHECK(seen.pos[0] == doctest::Approx(4.0f));
    CHECK(seen.pos[1] == doctest::Approx(5.0f));
    CHECK(seen.pos[2] == doctest::Approx(6.0f));
    CHECK_FALSE(seen.hadRot);            // as authored, NOT (0,0,0)

    HE::impl::entity::spawnClassRotated(c, "Classes/Crate.hasset",
                                       4.0f, 5.0f, 6.0f, 0.0f, 0.0f, 0.0f);
    CHECK(seen.calls == 2);
    CHECK(seen.hadRot);                  // zero degrees, stated on purpose
    CHECK(seen.rot[1] == doctest::Approx(0.0f));

    HE::impl::entity::spawnClassRotated(c, "Classes/Crate.hasset",
                                       0.0f, 0.0f, 0.0f, 10.0f, 90.0f, -20.0f);
    CHECK(seen.rot[0] == doctest::Approx(10.0f));
    CHECK(seen.rot[1] == doctest::Approx(90.0f));
    CHECK(seen.rot[2] == doctest::Approx(-20.0f));
}

TEST_CASE("Spawn class: a class with no entity is undone, not left running")
{
    // A class that is not an Entity class HAS no entity, so the caller gets 0 —
    // but the object was created, and this row returns entities, so nothing the
    // caller holds could ever name it again. An instance nobody can name still
    // ticks, still answers a Cast and never ends. It is therefore destroyed
    // again, the way EntityHost::spawn undoes its entity when the binding fails.
    HorizonCode::Runtime rt;   // empty: ownedEntity() of anything is 0

    uint32_t destroyed = 0;
    int      destroyCalls = 0;
    Ctx c{};
    c.runtime       = &rt;
    c.createObject  = [](const std::string&, const float*, const float*) -> uint32_t { return 4242u; };
    c.destroyObject = [&](uint32_t ref){ destroyed = ref; ++destroyCalls; };

    CHECK(HE::impl::entity::spawnClass(c, "Classes/GameRules.hasset", 0.0f, 0.0f, 0.0f) == 0u);
    CHECK(destroyCalls == 1);
    CHECK(destroyed == 4242u);           // the SAME object, cleaned up

    // The other half of the pair: a ref the caller does hold goes through
    // untouched, and an empty one is refused before it reaches the host (both
    // applications drop a 0 silently, so this row is the only place it is seen).
    destroyed = 0; destroyCalls = 0;
    HE::impl::entity::destroyObject(c, 77u);
    CHECK(destroyCalls == 1);
    CHECK(destroyed == 77u);
    HE::impl::entity::destroyObject(c, 0u);
    CHECK(destroyCalls == 1);            // unchanged: nothing was forwarded
}

TEST_CASE("Spawn class: without a runtime the entity cannot be named, and the object stays")
{
    // The half-built Ctx, which is what this whole change is about. The object
    // is created and may well be ticking correctly; what is missing is the only
    // record of which entity it landed on. Throwing away a working spawn to tidy
    // that up would be the worse of the two failures, so it is left alive and
    // the caller is told 0 — loudly, in the log.
    int destroyCalls = 0;
    Ctx c{};                              // no runtime
    c.createObject  = [](const std::string&, const float*, const float*) -> uint32_t { return 9u; };
    c.destroyObject = [&](uint32_t){ ++destroyCalls; };

    CHECK(HE::impl::entity::spawnClass(c, "Classes/Bullet.hasset", 1.0f, 0.0f, 0.0f) == 0u);
    CHECK(destroyCalls == 0);
}

TEST_CASE("Entity query: findByName + exists through the registry")
{
    HorizonWorld world;
    auto hero = world.createEntity("Hero");
    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    CHECK((uint32_t)call("World.Entity.findByName", { Value::ofString("Hero") })[0].i == (uint32_t)hero);
    CHECK(call("World.Entity.findByName", { Value::ofString("Nobody") })[0].i == 0);
    CHECK(call("World.Entity.isValid", { Value::ofInt((int)(uint32_t)hero) })[0].b == true);
    CHECK(call("World.Entity.isValid", { Value::ofInt(123456) })[0].b == false);
}

TEST_CASE("Audio: null-tolerant without an engine; headless engine answers queries")
{
    // No engine bound → everything no-ops / returns neutral.
    Ctx none{};
    auto calln = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(none, a); };
    CHECK(calln("Audio.Playback.play", { Value::ofString("Sounds/x.hasset") })[0].i == 0);
    CHECK(calln("Audio.Playback.Sound.isPlaying", { Value::ofInt(1) })[0].b == false);
    CHECK_NOTHROW(calln("Audio.Playback.stopAll", {}));

    // Headless engine (no device): bus + query paths run without touching assets.
    AudioEngine engine;
    REQUIRE(engine.init(/*noDevice=*/true));
    Ctx c{}; c.audio = &engine;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    CHECK_NOTHROW(call("Audio.Mixer.setVolume", { Value::ofString("SFX"), Value::ofFloat(0.5f) }));
    CHECK(call("Audio.Playback.Sound.isPlaying", { Value::ofInt(42) })[0].b == false);
    CHECK_NOTHROW(call("Audio.Playback.stopAll", {}));
    engine.shutdown();
}

TEST_CASE("Audio: a held playback gate starts nothing; released, the same call plays")
{
    // The editor holds it while an application's live preview runs, so the
    // preview plays no sound (EditorApplication::OnRender). A real clip, so the
    // 0 can only come from the gate.
    ContentManager cm;
    cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
    AudioEngine engine;
    REQUIRE(engine.init(/*noDevice=*/true));
    Ctx c{}; c.audio = &engine; c.content = &cm;
    const std::string clip = "Engine/Audio/Weather/Thunder.hasset";
    REQUIRE(HE::impl::audio::play(c, clip, 1.0f, 1.0f, false) != 0);

    HE::impl::audio::setPlaybackHeld(true);
    CHECK(HE::impl::audio::play(c, clip, 1.0f, 1.0f, true) == 0);
    CHECK(HE::impl::audio::playAt(c, clip, glm::vec3(0.0f), 1.0f, 1.0f, true, 1.0f, 20.0f) == 0);
    HE::impl::audio::setPlaybackHeld(false);

    const int h = HE::impl::audio::play(c, clip, 1.0f, 1.0f, false);
    CHECK(h != 0);
    CHECK(HE::impl::audio::isPlaying(c, h));
    engine.shutdown();
}

TEST_CASE("Audio: per-instance transport rows drive a voice the engine started")
{
    // The rows take the handle play()/playAt() return; here the voice comes
    // straight from the engine (no ContentManager needed) and the rows are
    // exercised on it through the registry — the path Lua, Python and
    // HorizonCode all share.
    AudioEngine engine;
    REQUIRE(engine.init(/*noDevice=*/true));
    Ctx c{}; c.audio = &engine;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // 2 s of stereo silence at 48 kHz, volume 0.8, pitch 1.0.
    const std::vector<uint8_t> pcm(48000 * 2 * 2 * 2, 0);
    const int h = (int)engine.play(pcm, 48000, 2, 0.8f, 1.0f);
    REQUIRE(h != 0);

    // Length and playhead are seconds of the clip.
    CHECK(call("Audio.Playback.Sound.length", { Value::ofInt(h) })[0].f == doctest::Approx(2.0f));
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(0.0f));
    call("Audio.Playback.Sound.seek", { Value::ofInt(h), Value::ofFloat(0.5f) });
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(0.5f));
    // Seek is clamped, not rejected: past the end lands at the end, negative at 0.
    call("Audio.Playback.Sound.seek", { Value::ofInt(h), Value::ofFloat(99.0f) });
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(2.0f));
    call("Audio.Playback.Sound.seek", { Value::ofInt(h), Value::ofFloat(-3.0f) });
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(0.0f));

    // Pause keeps the voice: isPlaying false, isPaused true, cursor intact.
    call("Audio.Playback.Sound.seek", { Value::ofInt(h), Value::ofFloat(1.0f) });
    call("Audio.Playback.Sound.pause", { Value::ofInt(h) });
    CHECK(call("Audio.Playback.Sound.isPlaying", { Value::ofInt(h) })[0].b == false);
    CHECK(call("Audio.Playback.Sound.isPaused",  { Value::ofInt(h) })[0].b == true);
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(1.0f));
    call("Audio.Playback.Sound.resume", { Value::ofInt(h) });
    CHECK(call("Audio.Playback.Sound.isPlaying", { Value::ofInt(h) })[0].b == true);
    CHECK(call("Audio.Playback.Sound.isPaused",  { Value::ofInt(h) })[0].b == false);

    // Live parameters read back through their getters.
    CHECK(call("Audio.Playback.Sound.volume", { Value::ofInt(h) })[0].f == doctest::Approx(0.8f));
    call("Audio.Playback.Sound.setVolume", { Value::ofInt(h), Value::ofFloat(0.25f) });
    CHECK(call("Audio.Playback.Sound.volume", { Value::ofInt(h) })[0].f == doctest::Approx(0.25f));
    CHECK(call("Audio.Playback.Sound.pitch",  { Value::ofInt(h) })[0].f == doctest::Approx(1.0f));
    call("Audio.Playback.Sound.setPitch", { Value::ofInt(h), Value::ofFloat(1.5f) });
    CHECK(call("Audio.Playback.Sound.pitch",  { Value::ofInt(h) })[0].f == doctest::Approx(1.5f));
    CHECK(call("Audio.Playback.Sound.isLooping", { Value::ofInt(h) })[0].b == false);
    call("Audio.Playback.Sound.setLooping", { Value::ofInt(h), Value::ofBool(true) });
    CHECK(call("Audio.Playback.Sound.isLooping", { Value::ofInt(h) })[0].b == true);
    // A flat sound has no place in the world.
    CHECK(call("Audio.Playback.Sound.position", { Value::ofInt(h) })[0].v3 == glm::vec3(0.0f));

    // After stop the handle is gone: every row answers its neutral value.
    call("Audio.Playback.Sound.stop", { Value::ofInt(h) });
    CHECK(call("Audio.Playback.Sound.isPaused",  { Value::ofInt(h) })[0].b == false);
    CHECK(call("Audio.Playback.Sound.volume", { Value::ofInt(h) })[0].f == doctest::Approx(0.0f));
    CHECK(call("Audio.Playback.Sound.pitch",  { Value::ofInt(h) })[0].f == doctest::Approx(1.0f));
    CHECK(call("Audio.Playback.Sound.time",   { Value::ofInt(h) })[0].f == doctest::Approx(0.0f));
    CHECK(call("Audio.Playback.Sound.length", { Value::ofInt(h) })[0].f == doctest::Approx(0.0f));
    CHECK_NOTHROW(call("Audio.Playback.Sound.pause",  { Value::ofInt(h) }));
    CHECK_NOTHROW(call("Audio.Playback.Sound.resume", { Value::ofInt(h) }));
    CHECK_NOTHROW(call("Audio.Playback.Sound.seek",   { Value::ofInt(h), Value::ofFloat(1.0f) }));
    engine.shutdown();

    // And with no engine at all, the same neutral answers, no crash.
    Ctx none{};
    auto calln = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(none, a); };
    CHECK(calln("Audio.Playback.Sound.isPaused",  { Value::ofInt(1) })[0].b == false);
    CHECK(calln("Audio.Playback.Sound.pitch",  { Value::ofInt(1) })[0].f == doctest::Approx(1.0f));
    CHECK(calln("Audio.Playback.Sound.length", { Value::ofInt(1) })[0].f == doctest::Approx(0.0f));
    CHECK_NOTHROW(calln("Audio.Playback.Sound.pause",     { Value::ofInt(1) }));
    CHECK_NOTHROW(calln("Audio.Playback.Sound.setVolume", { Value::ofInt(1), Value::ofFloat(0.5f) }));
}

TEST_CASE("Audio: the layer, fade and bus rows; an argument left off is what a fresh node starts with")
{
    ContentManager cm;
    cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
    AudioEngine engine;
    REQUIRE(engine.init(/*noDevice=*/true));
    REQUIRE(engine.createBus("Music"));
    Ctx c{}; c.audio = &engine; c.content = &cm;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    auto volume  = [&](const Value& s){ return call("Audio.Playback.Sound.volume", { s })[0].f; };
    auto playing = [&](const Value& s){ return call("Audio.Playback.Sound.isPlaying", { s })[0].b; };
    auto mix = [&](float seconds) {
        std::vector<float> out(480 * 2);
        for (int n = static_cast<int>(seconds * 100.0f); n > 0; --n) engine.readMixedFrames(out.data(), 480);
    };

    // A list of assets in, a list of Sounds out; a layer that does not load keeps its place.
    const HE::impl::ApiFn* row = HE::impl::find("Audio.Playback.playLayers");
    REQUIRE(row != nullptr);
    CHECK(row->params[0].isArray);
    CHECK(std::string(row->params[0].typeName) == "asset:Audio");
    CHECK(row->results[0].isArray);
    CHECK(std::string(row->results[0].handle) == "Sound");
    const std::string clip = "Engine/Audio/Weather/Thunder.hasset";
    Value paths = Value::ofArray(P::String);
    for (const std::string& p : { clip, std::string("Sounds/NotThere.hasset"), clip })
        paths.items.push_back(Value::ofString(p));
    const Value once = call("Audio.Playback.playLayers", { paths })[0];
    REQUIRE(once.isArray);
    REQUIRE(once.items.size() == 3);
    CHECK(once.items[1].i == 0);
    CHECK(playing(once.items[2]));
    CHECK(volume(once.items[0]) == doctest::Approx(1.0f));
    CHECK_FALSE(call("Audio.Playback.Sound.isLooping", { once.items[0] })[0].b);

    const Value looped = call("Audio.Playback.playLayers", { paths, Value::ofFloat(0.25f), Value::ofBool(true) })[0];
    REQUIRE(looped.items.size() == 3);
    const Value music = looped.items[0], other = looped.items[2];
    CHECK(volume(music) == doctest::Approx(0.25f));
    CHECK(call("Audio.Playback.Sound.isLooping", { music })[0].b);

    // 0 seconds is at once; left off it is to full volume in one second.
    call("Audio.Playback.Sound.fadeTo", { music, Value::ofFloat(0.5f), Value::ofFloat(0.0f) });
    CHECK(volume(music) == doctest::Approx(0.5f));
    call("Audio.Playback.Sound.fadeTo", { music });
    mix(0.5f);
    CHECK(volume(music) > 0.55f);
    CHECK(volume(music) < 0.95f);
    mix(0.7f);
    CHECK(volume(music) == doctest::Approx(1.0f));

    call("Audio.Playback.Sound.fadeOut", { other, Value::ofFloat(0.0f) });
    CHECK_FALSE(playing(other));
    call("Audio.Playback.Sound.fadeOut", { music });
    mix(0.5f);
    CHECK(playing(music));
    mix(0.7f);
    CHECK_FALSE(playing(music));

    const Value moved = call("Audio.Playback.play", { Value::ofString(clip) })[0];
    call("Audio.Playback.Sound.setBus", { moved, Value::ofString("Music") });
    CHECK(engine.getSoundBus(moved.i) == "Music");
    call("Audio.Playback.Sound.setBus", { moved, Value::ofString("Nope") });   // warned, not moved
    CHECK(engine.getSoundBus(moved.i) == "Music");
    call("Audio.Playback.Sound.setBus", { moved, Value::ofString("Master") });
    CHECK(engine.getSoundBus(moved.i) == "");
    engine.shutdown();
}

// ═══ Debug draw queue ═════════════════════════════════════════════════════════

TEST_CASE("Debug draw: timed primitives live for their duration, then expire")
{
    HE::impl::debug::clear();
    HE::impl::debug::line({ 0, 0, 0 }, { 1, 0, 0 }, { 1, 0, 0 }, 0.0f);   // one frame
    HE::impl::debug::sphere({ 0, 0, 0 }, 1.0f, { 0, 1, 0 }, 0.5f);        // half a second
    std::vector<DebugLine> out;
    HE::impl::debug::collect(0.1f, out);
    const size_t firstFrame = out.size();
    CHECK(firstFrame > 1);                        // the line + the sphere's segments

    out.clear();
    HE::impl::debug::collect(0.1f, out);
    CHECK(out.size() == firstFrame - 1);          // the 0s line expired, sphere lives

    out.clear();
    HE::impl::debug::collect(1.0f, out);           // sphere still alive THIS collect
    CHECK(out.size() == firstFrame - 1);
    out.clear();
    HE::impl::debug::collect(0.0f, out);           // now everything has expired
    CHECK(out.empty());
}

// ═══ fs sandbox + save store ══════════════════════════════════════════════════

TEST_CASE("fs: sandboxed I/O works inside the root and rejects escapes")
{
    const auto root = std::filesystem::temp_directory_path() / "he_api_fs_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());

    CHECK(HE::impl::fs::writeText("notes/hello.txt", "hi there"));
    CHECK(HE::impl::fs::exists("notes/hello.txt"));
    CHECK(HE::impl::fs::readText("notes/hello.txt") == "hi there");
    CHECK(HE::impl::fs::makeDir("sub/dir"));
    CHECK(HE::impl::fs::remove("notes/hello.txt"));
    CHECK(!HE::impl::fs::exists("notes/hello.txt"));

    // Escapes are rejected outright.
    CHECK(!HE::impl::fs::writeText("../outside.txt", "nope"));
    CHECK(!HE::impl::fs::writeText("a/../../outside.txt", "nope"));
    CHECK(!HE::impl::fs::writeText("/tmp/abs.txt", "nope"));
    CHECK(HE::impl::fs::readText("../secret").empty());
    // A zero byte (Lua strings carry them, another player's name too): the system
    // stops reading there, so "..\0" is the parent and "x.bat\0.txt" is no text file.
    CHECK_FALSE(HE::impl::fs::isDir(std::string("..\0", 3)));
    CHECK(HE::impl::fs::list(std::string("..\0", 3)).empty());
    CHECK_FALSE(HE::impl::fs::writeText(std::string("x.bat\0.txt", 10), "nope"));
    CHECK_FALSE(HE::impl::fs::exists("x.bat"));

    std::filesystem::remove_all(root, ec);
}

// ─── Permissions, and the two routes out of the sandbox ──────────────────────
// The plan calls this a one-way street. The rule it settles on: the permission
// is about what a SCRIPT may name on its own, never about what a PERSON may
// choose. A path somebody picked in a dialog is granted either way.
//
// Every case here restores the shut default before it returns. These are
// process-wide statics, and a test that left file access on would silently
// license the escape assertions in the case above.

namespace
{
    struct PermReset
    {
        ~PermReset()
        {
            HE::impl::perm::set(HE::impl::perm::Grants{});
            HE::impl::fs::clearGrants();
            // Watches are process-wide statics for the same reason and with the
            // same hazard: one left standing would keep reporting into the next
            // case's queue, and a watch that outlived its grant would name a
            // path the sandbox no longer opens.
            HE::impl::fs::clearWatches();
        }
    };

    // Everything the poll queued, in order. The watcher hands out one path per
    // call, exactly as the frame loop drains it.
    std::vector<std::string> drainChanges()
    {
        std::vector<std::string> out;
        std::string p;
        while (HE::impl::fs::takeChange(p)) out.push_back(p);
        std::sort(out.begin(), out.end());
        return out;
    }
}

TEST_CASE("fs: an absolute path needs either a permission or somebody's choice")
{
    PermReset restore;
    const auto root    = std::filesystem::temp_directory_path() / "he_api_perm_root";
    const auto outside = std::filesystem::temp_directory_path() / "he_api_perm_out";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
    std::filesystem::create_directories(outside, ec);
    HE::impl::fs::setSandboxRoot(root.string());

    const std::string target = (outside / "doc.txt").string();

    // Shut by default, which is what every project written before permissions
    // existed means.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    HE::impl::fs::clearGrants();
    CHECK_FALSE(HE::impl::fs::writeText(target, "no"));
    CHECK_FALSE(std::filesystem::exists(target, ec));

    // Route one: the project says its scripts may name absolute paths.
    { HE::impl::perm::Grants g; g.files = true; HE::impl::perm::set(g); }
    CHECK(HE::impl::fs::writeText(target, "yes"));
    CHECK(HE::impl::fs::readText(target) == "yes");

    // Route two: nobody granted the blanket, but a person picked the folder.
    // This is the model the plan asks for — the choosing IS the permission.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    CHECK(HE::impl::fs::readText(target).empty());
    HE::impl::fs::grantPath(outside.string());
    CHECK(HE::impl::fs::readText(target) == "yes");

    // A grant is a PREFIX of path components, not of characters. A sibling
    // directory whose name merely starts the same way is a different folder, and
    // string-prefix matching is exactly how that kind of hole gets made.
    const auto sibling = std::filesystem::temp_directory_path() / "he_api_perm_out_private";
    std::filesystem::create_directories(sibling, ec);
    { std::ofstream f(sibling / "secret.txt"); f << "shh"; }
    CHECK(HE::impl::fs::readText((sibling / "secret.txt").string()).empty());

    // …and a ".." is spent before the comparison, not after it, so a granted
    // folder cannot be used as a doorway to its neighbour.
    CHECK(HE::impl::fs::readText(
        (outside / ".." / "he_api_perm_out_private" / "secret.txt").string()).empty());

    // The sandbox itself never depended on any of this.
    CHECK(HE::impl::fs::writeText("inside.txt", "hi"));
    CHECK(HE::impl::fs::readText("inside.txt") == "hi");

    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
    std::filesystem::remove_all(sibling, ec);
}

TEST_CASE("fs: listing, measuring, renaming and copying")
{
    PermReset restore;
    const auto root = std::filesystem::temp_directory_path() / "he_api_fs2_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());

    REQUIRE(HE::impl::fs::writeText("b.txt", "hello"));
    REQUIRE(HE::impl::fs::writeText("a.txt", "hi"));
    REQUIRE(HE::impl::fs::makeDir("sub"));

    // Sorted, and names only: a directory's own order is the filesystem's
    // business and differs between two machines showing "the same" folder.
    const std::vector<std::string> names = HE::impl::fs::list("");
    REQUIRE(names.size() == 3);
    CHECK(names[0] == "a.txt");
    CHECK(names[1] == "b.txt");
    CHECK(names[2] == "sub");

    CHECK(HE::impl::fs::isDir("sub"));
    CHECK_FALSE(HE::impl::fs::isDir("a.txt"));
    CHECK(HE::impl::fs::size("b.txt") == doctest::Approx(5.0));
    CHECK(HE::impl::fs::size("sub") == doctest::Approx(-1.0));        // not a file
    CHECK(HE::impl::fs::size("nope.txt") == doctest::Approx(-1.0));
    // The same clock `datetime` speaks, so a file's age is a subtraction.
    CHECK(HE::impl::fs::modified("a.txt") > 1.6e9);
    CHECK(HE::impl::fs::modified("nope.txt") == doctest::Approx(-1.0));

    CHECK(HE::impl::fs::rename("a.txt", "sub/renamed.txt"));
    CHECK_FALSE(HE::impl::fs::exists("a.txt"));
    CHECK(HE::impl::fs::readText("sub/renamed.txt") == "hi");

    CHECK(HE::impl::fs::copy("b.txt", "sub/copy.txt"));
    CHECK(HE::impl::fs::readText("sub/copy.txt") == "hello");
    // The one row here that could destroy a file the caller did not name. It
    // refuses instead, because a lost document costs more than a false.
    CHECK_FALSE(HE::impl::fs::copy("sub/renamed.txt", "sub/copy.txt"));
    CHECK(HE::impl::fs::readText("sub/copy.txt") == "hello");   // untouched

    // And none of the new rows found a way around the sandbox.
    CHECK(HE::impl::fs::list("..").empty());
    CHECK_FALSE(HE::impl::fs::rename("b.txt", "../escaped.txt"));
    CHECK_FALSE(HE::impl::fs::copy("b.txt", "/tmp/he_api_escaped.txt"));

    std::filesystem::remove_all(root, ec);
}

// ─── The watcher ─────────────────────────────────────────────────────────────
// The last open row of the plan's `fs` line. Everything here drives the poll by
// hand rather than sleeping: the interval is a second, and a test that waited
// one out would be the slowest and the flakiest in the file at the same time.
TEST_CASE("fs: a watch reports what moved, spelled the way it was asked")
{
    PermReset restore;
    const auto root = std::filesystem::temp_directory_path() / "he_api_watch_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    REQUIRE(HE::impl::fs::writeText("a.txt", "hello"));
    REQUIRE(HE::impl::fs::makeDir("sub"));

    const int hFile = HE::impl::fs::watch("a.txt");
    const int hDir  = HE::impl::fs::watch("sub");
    REQUIRE(hFile != 0);
    REQUIRE(hDir  != 0);
    REQUIRE(hFile != hDir);

    // Seeded at the watch, so the first poll is about what happened AFTER it and
    // not about the state the file was already in.
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges().empty());

    // A rewrite. The SIZE changes, deliberately: several filesystems carry the
    // timestamp at one-second resolution, which is the poll interval itself, so
    // a stamp that watched the clock alone could sleep through this.
    REQUIRE(HE::impl::fs::writeText("a.txt", "hello again"));
    // …but not before the interval is up. The scan costs a stat per watch, and
    // doing it every frame is the thing this accumulator exists to prevent.
    HE::impl::fs::pollWatches(0.1);
    CHECK(drainChanges().empty());
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "a.txt" });

    // A file appearing inside a watched directory is named with the directory's
    // own spelling in front — "sub/new.txt", never the absolute path, which is
    // exactly what the sandbox would refuse to open again.
    REQUIRE(HE::impl::fs::writeText("sub/new.txt", "x"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "sub/new.txt" });

    // Changing and removing a child are both "something moved here".
    REQUIRE(HE::impl::fs::writeText("sub/new.txt", "xxxxxx"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "sub/new.txt" });
    REQUIRE(HE::impl::fs::remove("sub/new.txt"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "sub/new.txt" });

    // A file that vanishes is reported, and so is one that comes back: the event
    // says WHICH path, and fs.exists answers which of the three happened.
    REQUIRE(HE::impl::fs::remove("a.txt"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "a.txt" });
    REQUIRE(HE::impl::fs::writeText("a.txt", "back"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "a.txt" });

    // Off again, by the handle the watch handed back.
    HE::impl::fs::unwatch(hFile);
    REQUIRE(HE::impl::fs::writeText("a.txt", "and nobody is listening"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges().empty());

    HE::impl::fs::unwatch(hDir);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("fs: a watch is the sandbox's business too")
{
    PermReset restore;
    const auto root    = std::filesystem::temp_directory_path() / "he_api_watch_perm";
    const auto outside = std::filesystem::temp_directory_path() / "he_api_watch_out";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
    std::filesystem::create_directories(outside, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    REQUIRE(HE::impl::fs::makeDir("here"));

    // The row resolves like every other one, so it cannot be the hole the others
    // are not: no escape, and no absolute path without a permission or a choice.
    CHECK(HE::impl::fs::watch("../elsewhere") == 0);
    CHECK(HE::impl::fs::watch(outside.string()) == 0);
    HE::impl::fs::grantPath(outside.string());
    const int granted = HE::impl::fs::watch(outside.string());
    CHECK(granted != 0);
    HE::impl::fs::unwatch(granted);

    // "" is the sandbox root, the one spelling `list` also allows and for the
    // same reason: "what is at the top of my sandbox" has no second wording.
    const int hRoot = HE::impl::fs::watch("");
    REQUIRE(hRoot != 0);
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges().empty());
    REQUIRE(HE::impl::fs::writeText("top.txt", "hi"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "top.txt" });
    // One level deep, on purpose: a watch on a home folder must not become a
    // full-disk walk every second.
    REQUIRE(HE::impl::fs::writeText("here/deep.txt", "hi"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges().empty());
    HE::impl::fs::unwatch(hRoot);

    // A ceiling, so a script cannot turn a one-line call into an unbounded
    // per-second cost. The row refuses rather than quietly scanning on.
    std::vector<int> many;
    for (int i = 0; i < HE::impl::fs::kMaxWatches; ++i)
    {
        const int h = HE::impl::fs::watch("here");
        CHECK(h != 0);
        many.push_back(h);
    }
    CHECK(HE::impl::fs::watch("here") == 0);
    // The same path twice is two watches: switching one off must not switch off
    // somebody else's. And one change is still ONE event, because the queue is
    // what dedupes, not the watch list.
    REQUIRE(HE::impl::fs::writeText("here/x.txt", "hi"));
    HE::impl::fs::pollWatches(2.0);
    CHECK(drainChanges() == std::vector<std::string>{ "here/x.txt" });
    for (const int h : many) HE::impl::fs::unwatch(h);

    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
}

// ── Printing ─────────────────────────────────────────────────────────────────
namespace
{
    std::string readWhole(const std::filesystem::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
}

TEST_CASE("print: it writes a PDF a reader can actually open")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_print";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());

    // Writing a PDF is writing a file, and the file rules are the file rules.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    CHECK_FALSE(HE::impl::print::toPdf(c, "out.pdf", "hello", ""));
    CHECK_FALSE(std::filesystem::exists(root / "out.pdf"));

    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);
    REQUIRE(HE::impl::print::toPdf(c, "sub/out.pdf", "hello\nworld", "A Title"));
    const std::string pdf = readWhole(root / "sub" / "out.pdf");
    REQUIRE(!pdf.empty());

    // The four things that make a file a PDF rather than a file with text in it.
    CHECK(pdf.rfind("%PDF-1.4", 0) == 0);
    CHECK(pdf.find("/Type /Catalog") != std::string::npos);
    CHECK(pdf.find("/BaseFont /Courier") != std::string::npos);
    CHECK(pdf.find("%%EOF") != std::string::npos);
    // The uncompressed stream is what lets a test read the words back — the
    // whole reason it is uncompressed.
    CHECK(pdf.find("(hello) Tj") != std::string::npos);
    CHECK(pdf.find("(world) Tj") != std::string::npos);
    CHECK(pdf.find("/Title (A Title)") != std::string::npos);

    // startxref points at the xref table, and the offsets in it point at real
    // objects. A PDF whose table is wrong opens in some readers and not others,
    // which is the worst way to be broken.
    const size_t sx = pdf.rfind("startxref");
    REQUIRE(sx != std::string::npos);
    const size_t at = std::stoul(pdf.substr(sx + 10));
    CHECK(pdf.compare(at, 4, "xref") == 0);
    // Object 1 is where its offset says it is.
    const size_t firstEntry = pdf.find(" 65535 f \n", at);
    REQUIRE(firstEntry != std::string::npos);
    const size_t obj1 = std::stoul(pdf.substr(firstEntry + 10, 10));
    CHECK(pdf.compare(obj1, 7, "1 0 obj") == 0);

    std::filesystem::remove_all(root, ec);
}

TEST_CASE("print: the two things that would come out wrong on paper")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_print2";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);

    // A bracket is a PDF delimiter. Unescaped, one of these ends the string and
    // the rest of the line becomes operators — a file no reader opens.
    REQUIRE(HE::impl::print::toPdf(c, "esc.pdf", "a (b) c \\ d", ""));
    const std::string esc = readWhole(root / "esc.pdf");
    CHECK(esc.find("(a \\(b\\) c \\\\ d) Tj") != std::string::npos);

    // A line wider than the page has to break, or it runs off the edge of the
    // paper where nobody can see that it happened. Courier is exactly 0.6 em, so
    // this is countable rather than approximate.
    std::string wide(500, 'x');
    REQUIRE(HE::impl::print::toPdf(c, "wide.pdf", wide, ""));
    const std::string w = readWhole(root / "wide.pdf");
    CHECK(w.find(std::string(81, 'x')) == std::string::npos);   // no row over 80
    CHECK(w.find("(" + std::string(80, 'x') + ") Tj") != std::string::npos);

    // Enough lines for a second page, and the catalogue has to say so.
    std::string many;
    for (int i = 0; i < 130; ++i) many += "line " + std::to_string(i) + "\n";
    REQUIRE(HE::impl::print::toPdf(c, "many.pdf", many, ""));
    const std::string m = readWhole(root / "many.pdf");
    CHECK(m.find("/Count 3") != std::string::npos);   // 130 rows at 60 per page

    // Non-ASCII survives as Latin-1 (an umlaut is a letter people's names are
    // made of); anything beyond it becomes '?' rather than quietly vanishing.
    REQUIRE(HE::impl::print::toPdf(c, "u.pdf", "Grüße \xE2\x98\x85", ""));
    const std::string u = readWhole(root / "u.pdf");
    CHECK(u.find("(Gr\\374\\337e ?) Tj") != std::string::npos);

    std::filesystem::remove_all(root, ec);
}

TEST_CASE("print: handing a file to the spooler is running a program")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_print3";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());

    // Asking whether there is a printer runs nothing, so it answers without a
    // permission — an application must be able to hide its Print button without
    // first being allowed to print.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    const bool avail = HE::impl::print::available(c);
#if defined(_WIN32)
    // Windows gets a false rather than a guess, the same answer notify gave.
    CHECK_FALSE(avail);
#else
    (void)avail;   // depends on whether lp is installed; either answer is honest
#endif

    // …but handing a file over is running another program, and that is shut by
    // default like every other row that does.
    HE::impl::perm::Grants files; files.files = true;
    HE::impl::perm::set(files);
    REQUIRE(HE::impl::print::toPdf(c, "doc.pdf", "hello", ""));
    CHECK_FALSE(HE::impl::print::file(c, "doc.pdf"));   // no `processes` permission

    // With the permission it still refuses a file that is not there — and it is
    // NOT actually printed here: a test that queues a job on the machine it runs
    // on is a test that costs somebody paper.
    HE::impl::perm::Grants both; both.files = true; both.processes = true;
    HE::impl::perm::set(both);
    CHECK_FALSE(HE::impl::print::file(c, "nosuchfile.pdf"));

    std::filesystem::remove_all(root, ec);
}

// ── SQLite ───────────────────────────────────────────────────────────────────

TEST_CASE("db: a database is a file, and the file rules are the file rules")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_db_perm";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    HE::impl::db::closeAll();

    // Shut by default, like every other row that touches the disk. A database
    // that opened without the permission would be the way around all of them.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    CHECK(HE::impl::db::open(c, "data.db") == 0);

    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);
    const int h = HE::impl::db::open(c, "data.db");
    REQUIRE(h != 0);
    CHECK(std::filesystem::exists(root / "data.db"));

    // An escape is refused the same way a readText escape is: it goes through
    // resolved(), which is the one place a script's string becomes a path.
    HE::impl::perm::set(HE::impl::perm::Grants{});   // relative still works, absolute does not
    CHECK(HE::impl::db::open(c, "../outside.db") == 0);

    HE::impl::db::closeAll();
    // …and closeAll really did close it: the handle is dead, not merely tidy.
    CHECK(HE::impl::db::changes(c, h) == 0);
    CHECK(HE::impl::db::lastError(c, h).empty());
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("db: SQL can name files too, and ATTACH is where that is stopped")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_db_attach";
    const auto outside = std::filesystem::temp_directory_path() / "he_api_db_outside";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
    std::filesystem::create_directories(outside, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);
    HE::impl::db::closeAll();

    const int h = HE::impl::db::open(c, "sandboxed.db");
    REQUIRE(h != 0);

    // The hole this closes: `open` goes through resolved(), but SQL names files
    // in a STRING that no resolved() ever sees. Without the authorizer this one
    // statement reaches anything on the disk.
    const std::string other = (outside / "elsewhere.db").string();
    CHECK_FALSE(HE::impl::db::exec(c, h, "ATTACH DATABASE '" + other + "' AS other", ""));
    CHECK_FALSE(HE::impl::db::lastError(c, h).empty());
    CHECK_FALSE(std::filesystem::exists(outside / "elsewhere.db"));
    CHECK_FALSE(HE::impl::db::exec(c, h, "DETACH DATABASE other", ""));

    // …and the SECOND door of the same kind, which is easy to miss because it
    // does not have ATTACH in its name: `VACUUM INTO` writes a copy of the whole
    // database to any path a string can spell.
    CHECK_FALSE(HE::impl::db::exec(
        c, h, "VACUUM INTO '" + (outside / "vacuumed.db").string() + "'", ""));
    CHECK_FALSE(std::filesystem::exists(outside / "vacuumed.db"));

    // Two pragmas name directories rather than settings, and would move where
    // SQLite writes its temporary files.
    CHECK_FALSE(HE::impl::db::exec(
        c, h, "PRAGMA temp_store_directory = '" + outside.string() + "'", ""));

    // Ordinary SQL is untouched by the authorizer — a lock that also refused
    // CREATE TABLE would be a lock on the whole group.
    CHECK(HE::impl::db::exec(c, h, "CREATE TABLE t(a INTEGER)", ""));

    HE::impl::db::closeAll();
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(outside, ec);
}

TEST_CASE("db: rows come back as JSON, and values go in as parameters")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_db_rows";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);
    HE::impl::db::closeAll();

    const int h = HE::impl::db::open(c, "sub/people.db");
    REQUIRE(h != 0);
    // The parent folder was made: SQLite answers "unable to open database file"
    // for a missing directory, which reads like a permission problem.
    CHECK(std::filesystem::exists(root / "sub" / "people.db"));

    REQUIRE(HE::impl::db::exec(
        c, h, "CREATE TABLE people(id INTEGER PRIMARY KEY, name TEXT, height REAL, note TEXT)", ""));
    REQUIRE(HE::impl::db::exec(c, h, "INSERT INTO people(name, height, note) VALUES(?, ?, ?)",
                              R"(["Ada", 1.7, null])"));
    CHECK(HE::impl::db::changes(c, h) == 1);
    CHECK(HE::impl::db::lastInsertId(c, h) == doctest::Approx(1.0));

    // The value that makes this matter: an apostrophe pasted into SQL is
    // somebody else's statement. Bound as a parameter it is a name.
    REQUIRE(HE::impl::db::exec(c, h, "INSERT INTO people(name, height) VALUES(?, ?)",
                              R"(["O'Brien; DROP TABLE people;--", 1.82])"));
    CHECK(HE::impl::db::changes(c, h) == 1);

    const std::string rows = HE::impl::db::query(c, h, "SELECT * FROM people ORDER BY id", "");
    const nlohmann::json j = nlohmann::json::parse(rows, nullptr, false);
    REQUIRE(j.is_array());
    REQUIRE(j.size() == 2);                 // the table is still there
    CHECK(j[0]["name"] == "Ada");
    CHECK(j[0]["height"].get<double>() == doctest::Approx(1.7));
    CHECK(j[0]["id"].get<int>() == 1);
    CHECK(j[0]["note"].is_null());          // SQL NULL is JSON null
    CHECK(j[1]["name"] == "O'Brien; DROP TABLE people;--");
    CHECK(HE::impl::db::lastError(c, h).empty());

    // A parameter in the WHERE, which is the other half of the same promise.
    const nlohmann::json one = nlohmann::json::parse(
        HE::impl::db::query(c, h, "SELECT name FROM people WHERE height > ?", "[1.75]"),
        nullptr, false);
    REQUIRE(one.is_array());
    REQUIRE(one.size() == 1);
    CHECK(one[0]["name"] == "O'Brien; DROP TABLE people;--");

    // Nothing matched and it failed are both "[]" — lastError is what tells
    // them apart, which is why an error is never put in the result.
    CHECK(HE::impl::db::query(c, h, "SELECT * FROM people WHERE id = 999", "") == "[]");
    CHECK(HE::impl::db::lastError(c, h).empty());
    CHECK(HE::impl::db::query(c, h, "SELECT * FROM nosuchtable", "") == "[]");
    CHECK_FALSE(HE::impl::db::lastError(c, h).empty());
    // …and the next successful call clears it, so nobody reads yesterday's.
    CHECK(HE::impl::db::exec(c, h, "DELETE FROM people WHERE id = 1", ""));
    CHECK(HE::impl::db::lastError(c, h).empty());
    CHECK(HE::impl::db::changes(c, h) == 1);

    // A blob has no honest JSON shape and comes back as null rather than as a
    // lie in the data.
    REQUIRE(HE::impl::db::exec(c, h, "CREATE TABLE b(x BLOB)", ""));
    REQUIRE(HE::impl::db::exec(c, h, "INSERT INTO b(x) VALUES(X'00FF00')", ""));
    const nlohmann::json bj = nlohmann::json::parse(
        HE::impl::db::query(c, h, "SELECT x FROM b", ""), nullptr, false);
    REQUIRE(bj.is_array());
    REQUIRE(bj.size() == 1);
    CHECK(bj[0]["x"].is_null());

    // An unknown handle answers like a closed one, everywhere.
    CHECK(HE::impl::db::query(c, 9999, "SELECT 1", "") == "[]");
    CHECK_FALSE(HE::impl::db::exec(c, 9999, "SELECT 1", ""));
    CHECK(HE::impl::db::changes(c, 9999) == 0);
    CHECK(HE::impl::db::lastError(c, 9999).empty());

    HE::impl::db::close(c, h);
    HE::impl::db::closeAll();
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("db: the rows are in the registry and reach every frontend")
{
    PermReset restore;
    HE::impl::Ctx c;
    const auto root = std::filesystem::temp_directory_path() / "he_api_db_rows2";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    HE::impl::perm::Grants g; g.files = true;
    HE::impl::perm::set(g);
    HE::impl::db::closeAll();

    const auto& reg = HE::impl::registry();
    auto row = [&](const char* id) -> const HE::impl::ApiFn*
    {
        for (const HE::impl::ApiFn& f : reg) if (std::string(f.id) == id) return &f;
        return nullptr;
    };
    for (const char* id : { "Storage.Database.open", "Storage.Database.Connection.isValid",
                            "Storage.Database.Connection.close", "Storage.Database.Connection.execute",
                            "Storage.Database.Connection.query", "Storage.Database.Connection.changes",
                            "Storage.Database.Connection.lastInsertId", "Storage.Database.Connection.lastError" })
        CHECK_MESSAGE(row(id) != nullptr, id);

    const auto opened = row("Storage.Database.open")->invoke(c, { HorizonCode::Value::ofString("r.db") });
    REQUIRE(opened.size() == 1);
    const int h = opened[0].i;
    REQUIRE(h != 0);
    CHECK(row("Storage.Database.Connection.isValid")->invoke(c, { HorizonCode::Value::ofInt(h) })[0].b);
    CHECK(row("Storage.Database.Connection.execute")->invoke(c, { HorizonCode::Value::ofInt(h),
                                      HorizonCode::Value::ofString("CREATE TABLE k(v TEXT)"),
                                      HorizonCode::Value::ofString("") })[0].b);
    CHECK(row("Storage.Database.Connection.execute")->invoke(c, { HorizonCode::Value::ofInt(h),
                                      HorizonCode::Value::ofString("INSERT INTO k VALUES(?)"),
                                      HorizonCode::Value::ofString(R"(["v"])") })[0].b);
    // A Double: a row id past 2^31 must not wrap (Storage.md).
    const auto id = row("Storage.Database.Connection.lastInsertId")->invoke(c, { HorizonCode::Value::ofInt(h) });
    CHECK(id[0].type == HorizonCode::PinType::Double);
    CHECK(id[0].d == doctest::Approx(1.0));
    const std::string out = row("Storage.Database.Connection.query")->invoke(
        c, { HorizonCode::Value::ofInt(h),
             HorizonCode::Value::ofString("SELECT v FROM k"),
             HorizonCode::Value::ofString("") })[0].s;
    CHECK(out == R"([{"v":"v"}])");
    // …and the json group reads it, which is the whole reason the result is text.
    CHECK(HE::impl::json::getString(c, out, "[0].v", "") == "v");
    row("Storage.Database.Connection.close")->invoke(c, { HorizonCode::Value::ofInt(h) });
    CHECK(row("Storage.Database.Connection.query")->invoke(
        c, { HorizonCode::Value::ofInt(h), HorizonCode::Value::ofString("SELECT v FROM k"),
             HorizonCode::Value::ofString("") })[0].s == "[]");

    // Lua takes and gives tables, not JSON text (Storage.md).
    {
        HorizonWorld world;
        ScriptContext lua(world);
        REQUIRE(lua.engine().exec(
            "local db = Engine.Storage.Database.open('l.db')\n"
            "_G._open = db:isValid() and 1 or 0\n"
            "db:execute('CREATE TABLE p(name TEXT, age INTEGER)')\n"
            "db:execute('INSERT INTO p VALUES(?, ?)', { 'Ada', 36 })\n"
            "local rows = db:query('SELECT name, age FROM p WHERE age > ?', { 30 })\n"
            "_G._n = #rows\n"
            "_G._name = rows[1].name\n"
            "_G._age = rows[1].age\n"
            "_G._none = #db:query('SELECT name FROM p WHERE age > 99')\n"
            "db:close()"));
        CHECK(lua.engine().getGlobalNumber("_open") == doctest::Approx(1.0));
        CHECK(lua.engine().getGlobalNumber("_n") == doctest::Approx(1.0));
        CHECK(lua.engine().getGlobalString("_name") == "Ada");
        CHECK(lua.engine().getGlobalNumber("_age") == doctest::Approx(36.0));
        CHECK(lua.engine().getGlobalNumber("_none") == doctest::Approx(0.0));
    }

    HE::impl::db::closeAll();
    std::filesystem::remove_all(root, ec);
}

// ── Timers ───────────────────────────────────────────────────────────────────
namespace
{
    // Everything the queue holds right now, in order. Timers are process-wide
    // statics like the watches, so every case here starts and ends empty.
    std::vector<int> drainTimers()
    {
        std::vector<int> out;
        int h = 0;
        while (HE::impl::timer::takeFired(h)) out.push_back(h);
        return out;
    }
}

TEST_CASE("timer: one shot goes off once and stops existing")
{
    HE::impl::timer::cancelAll();
    const int h = HE::impl::timer::after(0.5);
    REQUIRE(h != 0);
    CHECK(HE::impl::timer::active(h));

    // Not before it is due, and nothing is queued while it counts down.
    HE::impl::timer::poll(0.2);
    CHECK(drainTimers().empty());
    CHECK(HE::impl::timer::active(h));

    HE::impl::timer::poll(0.4);
    CHECK(drainTimers() == std::vector<int>{ h });
    // …and it is gone: a one-shot that stayed "running" after it fired would
    // make Timer Is Running a question nobody could use.
    CHECK_FALSE(HE::impl::timer::active(h));
    HE::impl::timer::poll(10.0);
    CHECK(drainTimers().empty());
    // Cancelling something that has already fired is not an error, it is just
    // false — a caller cannot act differently on "already gone" and "never was".
    CHECK_FALSE(HE::impl::timer::cancel(h));
    HE::impl::timer::cancelAll();
}

TEST_CASE("timer: a repeat that was away fires ONCE, not a burst")
{
    HE::impl::timer::cancelAll();
    const int h = HE::impl::timer::every(0.1);
    REQUIRE(h != 0);

    HE::impl::timer::poll(0.1);
    CHECK(drainTimers() == std::vector<int>{ h });
    CHECK(HE::impl::timer::active(h));   // it comes round again

    // Five seconds away — an alt-tab, a breakpoint, a laptop lid. Fifty ticks
    // arriving at once would do the same work fifty times over, which is never
    // what a repeating timer was asked for.
    HE::impl::timer::poll(5.0);
    CHECK(drainTimers() == std::vector<int>{ h });
    // …and it did not lose its interval either: the next one is a tenth away.
    CHECK(HE::impl::timer::nextDueSeconds() == doctest::Approx(0.1));

    CHECK(HE::impl::timer::cancel(h));
    CHECK_FALSE(HE::impl::timer::active(h));
    HE::impl::timer::poll(10.0);
    CHECK(drainTimers().empty());
    HE::impl::timer::cancelAll();
}

TEST_CASE("timer: what it refuses, and what it tells the loop")
{
    HE::impl::timer::cancelAll();
    // Nothing due: a negative answer, so the host leaves its heartbeat alone.
    CHECK(HE::impl::timer::nextDueSeconds() < 0.0);

    // Not a length of time. Zero and negative are a "timer" that is the frame
    // loop, and the graph already has that; a NaN would compare false against
    // everything and count down forever.
    CHECK(HE::impl::timer::after(0.0) == 0);
    CHECK(HE::impl::timer::every(-1.0) == 0);
    CHECK(HE::impl::timer::after(std::nan("")) == 0);
    CHECK(HE::impl::timer::nextDueSeconds() < 0.0);

    // The nearest one is what the loop is told about, not the first one made.
    const int slow = HE::impl::timer::after(2.0);
    const int fast = HE::impl::timer::after(0.25);
    REQUIRE(slow != 0);
    REQUIRE(fast != 0);
    REQUIRE(slow != fast);
    CHECK(HE::impl::timer::nextDueSeconds() == doctest::Approx(0.25));

    // …and cancelling it hands the answer back to the other one.
    CHECK(HE::impl::timer::cancel(fast));
    CHECK(HE::impl::timer::nextDueSeconds() == doctest::Approx(2.0));

    // A cap, so one line of script cannot turn into an unbounded per-frame cost.
    HE::impl::timer::cancelAll();
    for (int i = 0; i < HE::impl::timer::kMaxTimers; ++i)
        REQUIRE(HE::impl::timer::every(1.0) != 0);
    CHECK(HE::impl::timer::after(1.0) == 0);
    HE::impl::timer::cancelAll();
    CHECK(HE::impl::timer::nextDueSeconds() < 0.0);
    // …and cancelAll really did take them all with it.
    CHECK(HE::impl::timer::after(1.0) != 0);
    HE::impl::timer::cancelAll();
}

TEST_CASE("timer: cancelling in the same frame it fired takes the event with it")
{
    HE::impl::timer::cancelAll();
    const int a = HE::impl::timer::after(0.1);
    const int b = HE::impl::timer::after(0.1);
    REQUIRE(a != 0);
    REQUIRE(b != 0);
    HE::impl::timer::poll(0.2);
    // Both are due, but the host has not drained yet — and one of them is
    // cancelled in between. Delivering it anyway would be the one case where
    // cancel does not cancel.
    CHECK(HE::impl::timer::cancel(b) == false);   // a one-shot is already gone
    HE::impl::timer::cancelAll();
    CHECK(drainTimers().empty());

    // The same with a repeat, which IS still there to be cancelled.
    const int r = HE::impl::timer::every(0.1);
    HE::impl::timer::poll(0.2);
    CHECK(HE::impl::timer::cancel(r));
    CHECK(drainTimers().empty());
    HE::impl::timer::cancelAll();
}

TEST_CASE("timer: the rows are in the registry, unpermissioned, and reach every frontend")
{
    // Unpermissioned on purpose: a timer cannot read, start or reach anything.
    // Locked down completely, the rows still work — which is what says the gate
    // was never there rather than that it happened to be open.
    PermReset restore;
    HE::impl::perm::set(HE::impl::perm::Grants{});
    HE::impl::timer::cancelAll();

    const auto& reg = HE::impl::registry();
    auto row = [&](const char* id) -> const HE::impl::ApiFn*
    {
        for (const HE::impl::ApiFn& f : reg) if (std::string(f.id) == id) return &f;
        return nullptr;
    };
    for (const char* id : { "Core.Timer.after", "Core.Timer.every", "Core.Timer.cancel",
                            "Core.Timer.isActive", "Core.Timer.cancelAll" })
        CHECK_MESSAGE(row(id) != nullptr, id);

    HE::impl::Ctx c;
    const HE::impl::ApiFn* after = row("Core.Timer.after");
    REQUIRE(after);
    const auto made = after->invoke(c, { HorizonCode::Value::ofFloat(0.5f) });
    REQUIRE(made.size() == 1);
    const int h = made[0].i;
    CHECK(h != 0);

    const HE::impl::ApiFn* act = row("Core.Timer.isActive");
    REQUIRE(act);
    CHECK(act->invoke(c, { HorizonCode::Value::ofInt(h) })[0].b);
    const HE::impl::ApiFn* can = row("Core.Timer.cancel");
    REQUIRE(can);
    CHECK(can->invoke(c, { HorizonCode::Value::ofInt(h) })[0].b);
    CHECK_FALSE(act->invoke(c, { HorizonCode::Value::ofInt(h) })[0].b);

    // A public row, so a Lua or Python script reaches it too (Engine.Core.Timer)
    // — without that a text script can sleep a coroutine but never ask to be
    // called back.
    CHECK(HE::impl::isEngineApiId("Core.Timer.after"));
    HE::impl::timer::cancelAll();
}

TEST_CASE("process: shut by default, and asking is not running")
{
    PermReset restore;
    Ctx c;
    HE::impl::perm::set(HE::impl::perm::Grants{});

    // Without the permission it runs nothing and says so in the result rather
    // than by throwing: a graph has no way to catch anything.
    const auto denied = HE::impl::process::run(c, "echo", { "hello" }, 5.0);
    CHECK_FALSE(denied.ok);
    CHECK(denied.out.empty());
    CHECK_FALSE(HE::impl::process::openUrl(c, "https://example.invalid"));

    // which() is deliberately NOT gated: asking whether a tool exists runs
    // nothing, and "you need git for this" is exactly the message somebody needs
    // in order to decide whether to grant the permission.
    CHECK(HE::impl::process::which(c, "definitely-not-a-real-program").empty());

    { HE::impl::perm::Grants g; g.processes = true; HE::impl::perm::set(g); }
#ifndef _WIN32
    // A real subprocess, its output, and an honest exit code — the three things
    // popen could not give (see Platform/Process.h).
    const auto ran = HE::impl::process::run(c, "echo", { "hello" }, 10.0);
    CHECK(ran.ok);
    CHECK(ran.exitCode == 0);
    CHECK(ran.out.rfind("hello", 0) == 0);

    // A non-zero exit is an ANSWER, not an error: `false` succeeds at failing.
    const auto failed = HE::impl::process::run(c, "false", {}, 10.0);
    CHECK_FALSE(failed.ok);
    CHECK(failed.exitCode == 1);
#endif
    // A program that is not there does not start, and does not pretend to.
    const auto missing = HE::impl::process::run(c, "definitely-not-a-real-program", {}, 5.0);
    CHECK_FALSE(missing.ok);
}

TEST_CASE("notify: nothing bound means nothing shown, and it says so")
{
    // The banner itself belongs to the desktop, so what is checked here is the
    // half that does not: an unbound host answers false instead of pretending,
    // and a notification with nothing in it never reaches the host at all.
    Ctx c;   // no host callbacks — this is the editor's situation exactly
    CHECK_FALSE(HE::impl::app::notify(c, "Done", "The export finished"));
    CHECK_FALSE(HE::impl::app::notifyAvailable(c));

    // Bound, and now it goes through — with both halves of the text.
    std::string sawTitle, sawBody;
    int calls = 0;
    c.notify = [&](const std::string& t, const std::string& b)
    { sawTitle = t; sawBody = b; ++calls; return true; };
    c.notifyAvailable = [] { return true; };

    CHECK(HE::impl::app::notify(c, "Done", "The export finished"));
    CHECK(sawTitle == "Done");
    CHECK(sawBody == "The export finished");
    CHECK(HE::impl::app::notifyAvailable(c));

    // Empty on both sides is refused HERE rather than by each platform: an empty
    // banner is drawn differently everywhere and means nothing anywhere.
    CHECK_FALSE(HE::impl::app::notify(c, "", ""));
    CHECK(calls == 1);   // …and the host was never asked

    // One of the two is enough: a line with no headline is still something to
    // say, and the platform half decides how to draw it.
    CHECK(HE::impl::app::notify(c, "", "Just a line"));
    CHECK(calls == 2);
}

TEST_CASE("http: shut by default, and a ticket is the only way in")
{
    // Nothing here touches the network — a test that needs a server is a test
    // that fails on a train. What IS checkable without one: who may start a
    // request, what a ticket that never existed answers, and that the readers
    // are open to everybody.
    PermReset restore;
    Ctx c;
    HE::impl::perm::set(HE::impl::perm::Grants{});

    // Refused: 0, which is never a valid ticket, so "did it start" is one
    // question everywhere.
    CHECK(HE::impl::http::get(c, "https://example.invalid/") == 0);
    CHECK(HE::impl::http::post(c, "https://example.invalid/", "", "{}") == 0);

    { HE::impl::perm::Grants g; g.network = true; HE::impl::perm::set(g); }
    // Permitted, and STILL 0 — because there is no URL. The gate is not the
    // only reason a request does not start, and a caller that treats 0 as
    // "forbidden" would be wrong here.
    CHECK(HE::impl::http::get(c, "") == 0);

    // A ticket nobody was ever given: in flight, unknown, forgotten and evicted
    // all answer the same, because a caller cannot act differently on them.
    CHECK_FALSE(HE::impl::http::done(c, 4242));
    CHECK_FALSE(HE::impl::http::ok(c, 4242));
    CHECK(HE::impl::http::status(c, 4242) == 0);
    CHECK(HE::impl::http::body(c, 4242).empty());
    CHECK(HE::impl::http::error(c, 4242).empty());
    HE::impl::http::forget(c, 4242);           // forgetting a stranger is not an error

    // The readers are ungated on purpose: they answer about a request this
    // process already made, and hiding that from the code that was allowed to
    // ask would only make the failure harder to read.
    HE::impl::perm::set(HE::impl::perm::Grants{});
    CHECK_FALSE(HE::impl::http::done(c, 4242));

    // Whether this build can reach the network at all is its own question — on
    // a Linux built without libcurl every request fails, and an application
    // should be able to say so instead of discovering it per request.
    CHECK(HE::impl::http::available(c) == HE::Net::httpsAvailable());

    // Nothing was ever queued, so this has no worker to stop and must not hang.
    HE::impl::http::shutdown();
    int ticket = 0;
    CHECK_FALSE(HE::impl::http::takeFinished(ticket));
}

// ─── Anti-cheat (docs/anti-cheat-plan.md §4.3) ───────────────────────────────

TEST_CASE("Net.AntiCheat: the rows are in the registry, and a null host answers neutral")
{
    const auto& reg = HE::impl::registry();
    auto row = [&](const char* id) -> const HE::impl::ApiFn*
    {
        for (const HE::impl::ApiFn& f : reg) if (std::string(f.id) == id) return &f;
        return nullptr;
    };
    // The plan's table, one row each (check waits for the rule table, answer 70;
    // the kick is Net.Session.kick, answer 62), plus the report's reason: the
    // notice carries a reason code (§5.5) and a client has to read it back.
    for (const char* id : { "Net.AntiCheat.expectDisplacement", "Net.AntiCheat.report",
                            "Net.AntiCheat.setPlayerLabel", "Net.AntiCheat.AntiCheatReport.respond" })
    {
        const HE::impl::ApiFn* f = row(id);
        REQUIRE_MESSAGE(f != nullptr, id);
        CHECK_MESSAGE(f->isExec, id);
    }
    for (const char* id : { "Net.AntiCheat.AntiCheatReport.level", "Net.AntiCheat.AntiCheatReport.rule",
                            "Net.AntiCheat.AntiCheatReport.player", "Net.AntiCheat.AntiCheatReport.entity",
                            "Net.AntiCheat.AntiCheatReport.score", "Net.AntiCheat.AntiCheatReport.detail",
                            "Net.AntiCheat.AntiCheatReport.reason", "Net.AntiCheat.playerScore",
                            "Net.AntiCheat.isEnabled" })
    {
        const HE::impl::ApiFn* f = row(id);
        REQUIRE_MESSAGE(f != nullptr, id);
        CHECK_MESSAGE(!f->isExec, id);
    }
    CHECK(row("anticheat.check") == nullptr);
    CHECK(row("anticheat.kick") == nullptr);
    CHECK(HE::impl::replacementHint("anticheat.kick") == "now Net.Session.kick");
    // The report's Player is a Ref like every Player; its level the enum.
    CHECK(row("Net.AntiCheat.AntiCheatReport.player")->results[0].type == P::Ref);
    CHECK(std::string(row("Net.AntiCheat.AntiCheatReport.level")->results[0].typeName) ==
          "engine:Net.AntiCheat.AntiCheatLevel");

    // No host bound: anti-cheat OFF. Every reader is its type's zero, every
    // exec row does nothing.
    Ctx c;
    Value none = Value::ofRef(1u);
    CHECK_FALSE(row("Net.AntiCheat.isEnabled")->invoke(c, {})[0].b);
    CHECK(row("Net.AntiCheat.AntiCheatReport.level")->invoke(c, { Value::ofInt(1) })[0].i == 0);
    CHECK(row("Net.AntiCheat.AntiCheatReport.rule")->invoke(c, { Value::ofInt(1) })[0].s.empty());
    CHECK(row("Net.AntiCheat.AntiCheatReport.player")->invoke(c, { Value::ofInt(1) })[0].ref == 0u);
    CHECK(row("Net.AntiCheat.AntiCheatReport.entity")->invoke(c, { Value::ofInt(1) })[0].i == 0);
    CHECK(row("Net.AntiCheat.AntiCheatReport.score")->invoke(c, { Value::ofInt(1) })[0].f == 0.0f);
    CHECK(row("Net.AntiCheat.AntiCheatReport.detail")->invoke(c, { Value::ofInt(1) })[0].s.empty());
    CHECK(row("Net.AntiCheat.AntiCheatReport.reason")->invoke(c, { Value::ofInt(1) })[0].i == 0);
    CHECK(row("Net.AntiCheat.playerScore")->invoke(c, { none })[0].f == 0.0f);
    row("Net.AntiCheat.expectDisplacement")->invoke(c, { Value::ofInt(1), Value::ofFloat(5.0f) });
    row("Net.AntiCheat.report")->invoke(c, { none, Value::ofString("Sight"),
                                              Value::ofFloat(5.0f), Value::ofString("") });
    row("Net.AntiCheat.setPlayerLabel")->invoke(c, { none, Value::ofString("x") });
    row("Net.AntiCheat.AntiCheatReport.respond")->invoke(c, { Value::ofInt(1), Value::ofInt(16) });

    // The response set keeps the project policy's bits (Log 1 … Ban 32), so a
    // sum of them means the same in a graph, a script and C++.
    using R = ::Engine::Net::AntiCheat::AntiCheatResponse;
    CHECK(static_cast<int>(R::Flag | R::Kick) == 24);
    CHECK(static_cast<int>(R::Ban) == static_cast<int>(HE::AntiCheat::Ban));
    CHECK(::Engine::enumName(R::Telemetry) == "Telemetry");
}

TEST_CASE("Net.Session: the neutral answers are what makes one graph run online and offline")
{
    // The whole point of the group's defaults (docs/gameplay-replication-plan.md
    // §7.1): a graph written as "Is Authority? → apply the damage" has to run
    // unchanged with no session at all. If isAuthority answered false offline,
    // every such graph would go silent the moment somebody played alone.
    //
    // MUTATION: make net::isAuthority return `s && s->isAuthority()` in
    // EngineApi.cpp and this fails on the first CHECK below.
    const auto& reg = HE::impl::registry();
    auto row = [&](const char* id) -> const HE::impl::ApiFn*
    {
        for (const HE::impl::ApiFn& f : reg) if (std::string(f.id) == id) return &f;
        return nullptr;
    };
    for (const char* id : { "Net.Session.host", "Net.Session.joinDirect", "Net.Session.joinLan",
                            "Net.Session.setUseRelay", "Net.Session.leave", "Net.Session.refreshLan",
                            "Net.Session.kick" })
    {
        const HE::impl::ApiFn* f = row(id);
        REQUIRE_MESSAGE(f != nullptr, id);
        CHECK_MESSAGE(f->isExec, id);
    }
    for (const char* id : { "Net.Session.status", "Net.Session.lastError", "Net.Session.sessionId",
                            "Net.Session.joinCode", "Net.Session.lanSessions", "Net.Session.lanSessionCount",
                            "Net.Session.lanSessionName", "Net.Session.lanSessionPlayers",
                            "Net.Session.isAuthority", "Net.Session.isClient", "Net.Session.localPlayer",
                            "Net.Session.playerCount", "Net.Session.playerAt", "Net.Session.playerName",
                            "Net.Session.ping", "Net.Replication.owner", "Net.Replication.isLocallyControlled" })
    {
        const HE::impl::ApiFn* f = row(id);
        REQUIRE_MESSAGE(f != nullptr, id);
        CHECK_MESSAGE(!f->isExec, id);
    }
    // The old rows are gone (no compatibility layer).
    CHECK(row("net.isAuthority") == nullptr);
    CHECK(row("net.localCharacter") == nullptr);
    CHECK(row("http.get") == nullptr);

    SUBCASE("no session object at all")
    {
        Ctx c;
        CHECK(row("Net.Session.isAuthority")->invoke(c, {})[0].b);          // the inverted default
        CHECK_FALSE(row("Net.Session.isClient")->invoke(c, {})[0].b);
        // Offline you are player one: a valid Player, and the roster id behind it is 1.
        const uint32_t me = row("Net.Session.localPlayer")->invoke(c, {})[0].ref;
        CHECK(me != 0u);
        CHECK(HE::impl::net::rosterOf(c, me) == 1);
        CHECK(row("Net.Session.playerCount")->invoke(c, {})[0].i == 1);
        CHECK(row("Net.Session.playerAt")->invoke(c, { Value::ofInt(0) })[0].ref == me);
        CHECK(row("Net.Session.playerAt")->invoke(c, { Value::ofInt(1) })[0].ref == 0u);
        CHECK(row("Net.Session.status")->invoke(c, {})[0].i == 0);          // Idle
        CHECK(row("Net.Session.sessionId")->invoke(c, {})[0].s.empty());
        CHECK(row("Net.Session.joinCode")->invoke(c, {})[0].s.empty());
        CHECK(row("Net.Session.lanSessionCount")->invoke(c, {})[0].i == 0);
        CHECK(row("Net.Session.lanSessions")->invoke(c, {})[0].items.empty());
        CHECK(row("Net.Session.ping")->invoke(c, { Value::ofRef(me) })[0].f == 0.0f);
        // Exec rows without a session: no-ops, not crashes.
        row("Net.Session.leave")->invoke(c, {});
        row("Net.Session.kick")->invoke(c, { Value::ofRef(HE::impl::net::remotePlayerHandle(2)) });
        CHECK_FALSE(row("Net.Session.joinLan")->invoke(c, { Value::ofInt(0), Value::ofString("x"),
                                                            Value::ofString("P") })[0].b);
    }

    SUBCASE("a session object that exists but is IDLE reads exactly the same")
    {
        // THIS is the case a bare null check would get wrong, and it is the
        // normal one: both applications construct a session in OnInit and leave
        // it idle until somebody hosts or joins, so Ctx::net is non-null for
        // every single-player game ever shipped. (refreshLan is not called: it
        // binds a UDP port, and a test opens no sockets.)
        //
        // MUTATION: change net::live() in EngineApi.cpp to `return c.net;` and
        // the first two CHECKs below fail.
        NetGameSession idle;
        Ctx c;
        c.net = &idle;
        CHECK(row("Net.Session.isAuthority")->invoke(c, {})[0].b);
        CHECK(HE::impl::net::rosterOf(c, row("Net.Session.localPlayer")->invoke(c, {})[0].ref) == 1);
        CHECK(row("Net.Session.playerCount")->invoke(c, {})[0].i == 1);
        CHECK_FALSE(row("Net.Session.isClient")->invoke(c, {})[0].b);
        CHECK(row("Net.Session.status")->invoke(c, {})[0].i == 0);
        CHECK(row("Net.Session.joinCode")->invoke(c, {})[0].s.empty());
    }

    SUBCASE("host takes the join code as a third argument, and setUseRelay turns the relay off")
    {
        HorizonWorld   world;
        NetGameSession s;
        s.setWorld(&world);
        HE::ProjectMultiplayerSettings mp;
        mp.defaultPort  = 0;       // whatever the OS has free
        mp.discoverLan  = false;   // no broadcast from a test
        mp.relayAddress = "127.0.0.1:1";
        s.setProjectDefaults(mp);
        Ctx c;
        c.net = &s;
        const auto host = [&](std::vector<Value> args) { return row("Net.Session.host")->invoke(c, args)[0].b; };

        CHECK_FALSE(host({ Value::ofInt(0), Value::ofString("Anna"), Value::ofString("letmein") }));
        CHECK(row("Net.Session.lastError")->invoke(c, {})[0].s.find("too easy to guess") != std::string::npos);

        row("Net.Session.setUseRelay")->invoke(c, { Value::ofBool(false) });
        const std::string kept = "KEPTC0DE0123456789AB";
        if (!host({ Value::ofInt(0), Value::ofString("Anna"), Value::ofString(kept) }))
        {
            MESSAGE("no local UDP socket available: " << s.lastError());
            return;
        }
        CHECK_FALSE(s.viaRelay());
        CHECK(row("Net.Session.joinCode")->invoke(c, {})[0].s == kept);
        // A node or script from before the third argument: a generated code.
        REQUIRE(host({ Value::ofInt(0), Value::ofString("Anna") }));
        CHECK(row("Net.Session.joinCode")->invoke(c, {})[0].s != kept);
        s.leave();
    }

    SUBCASE("owner and isLocallyControlled read the component, not the session")
    {
        HorizonWorld world;
        const auto e = world.createEntity("Crate");
        Ctx c;
        c.world = &world;
        const Value ent = Value::ofInt(static_cast<int>(static_cast<uint32_t>(e)));

        // No NetworkComponent at all: unowned, and ours to drive — offline
        // everything is, and a purely local effect stays local in a session too.
        CHECK(row("Net.Replication.owner")->invoke(c, { ent })[0].ref == 0u);
        CHECK(row("Net.Replication.isLocallyControlled")->invoke(c, { ent })[0].b);

        auto& nc = world.registry().emplace<NetworkComponent>(e);
        nc.netId = 12;
        nc.owner = 3;
        // Roster player 3 is not this machine: a remote Player.
        CHECK(row("Net.Replication.owner")->invoke(c, { ent })[0].ref == HE::impl::net::remotePlayerHandle(3));
        // Still true: with no LIVE session there is nobody else to own it.
        CHECK(row("Net.Replication.isLocallyControlled")->invoke(c, { ent })[0].b);

        // A dead entity id is an ordinary state, not a crash.
        CHECK(row("Net.Replication.owner")->invoke(c, { Value::ofInt(999999) })[0].ref == 0u);
        CHECK_FALSE(row("Net.Replication.isLocallyControlled")->invoke(c, { Value::ofInt(0) })[0].b);
    }
}

TEST_CASE("Net: a Player and the roster id behind it round-trip")
{
    Ctx c;
    // No session, no Player object: this machine is roster 1, a tagged handle.
    CHECK(HE::impl::net::playerHandle(c, 0) == 0u);
    CHECK(HE::impl::net::rosterOf(c, 0u) == 0);
    for (int roster : { 1, 2, 77 })
        CHECK(HE::impl::net::rosterOf(c, HE::impl::net::playerHandle(c, roster)) == roster);
    // With a local Player object, roster 1 IS that object (Gameplay::Player::localPlayer(0)).
    HE::impl::player::setControllers({ 5u });
    CHECK(HE::impl::net::playerHandle(c, 1) == 5u);
    CHECK(HE::impl::net::rosterOf(c, 5u) == 1);
    CHECK(HE::impl::net::playerHandle(c, 2) == HE::impl::net::remotePlayerHandle(2));
    // An object that is no local Player is no roster player either.
    CHECK(HE::impl::net::rosterOf(c, 6u) == 0);
    HE::impl::player::clear();
}

TEST_CASE("Net.AntiCheat: with a host the report's rows read what an observation made")
{
    // A host with a service and no session: the readers answer, respond replaces
    // the policy. Without a roster the report names no Player (the session path
    // from Player to connection is test_net_rpc.cpp's).
    HE::AntiCheat::AntiCheatService svc;
    HE::AntiCheat::AntiCheatHost    host;
    host.attach(&svc, nullptr);
    Ctx c;
    c.antiCheat = &host;
    auto call = [&](const char* id, std::vector<Value> a)
    { return HE::impl::find(id)->invoke(c, a); };

    CHECK(call("Net.AntiCheat.isEnabled", {})[0].b);
    host.setPlayerLabel(7, "Mallory");
    // Weight above the Confirmed threshold: one observation, one report.
    host.report(7, "Sight", 25.0f, "through a wall");

    int fired = 0;
    host.setEventSink([&](int id, const HE::AntiCheat::Report&) { fired = id; });
    REQUIRE(host.pump() == 1);
    REQUIRE(fired != 0);
    const Value report = HorizonCode::antiCheatReportValue(fired);
    CHECK(call("Net.AntiCheat.AntiCheatReport.level",  { report })[0].i == 2);   // Confirmed
    CHECK(call("Net.AntiCheat.AntiCheatReport.rule",   { report })[0].s == "Sight");
    CHECK(call("Net.AntiCheat.AntiCheatReport.player", { report })[0].ref == 0u);
    CHECK(call("Net.AntiCheat.AntiCheatReport.entity", { report })[0].i == 0);
    CHECK(call("Net.AntiCheat.AntiCheatReport.score",  { report })[0].f == doctest::Approx(25.0f));
    CHECK(call("Net.AntiCheat.AntiCheatReport.detail", { report })[0].s.find("through a wall")
          != std::string::npos);
    CHECK(call("Net.AntiCheat.AntiCheatReport.reason", { report })[0].i == 0);
    {
        // The C++ form reads the same, in the caller's context.
        ::Engine::detail::CallerScope scope(c);
        const ::Engine::AntiCheatReport r(static_cast<uint32_t>(fired));
        CHECK(r.level() == ::Engine::Net::AntiCheat::AntiCheatLevel::Confirmed);
        CHECK(r.rule() == "Sight");
        CHECK(r.score() == doctest::Approx(25.0f));
        CHECK_FALSE(::Engine::AntiCheatReport().isValid());
    }

    // Flag only, replacing the Confirmed policy; executed at flush, visible
    // through the host's own reader.
    call("Net.AntiCheat.AntiCheatReport.respond", { report, Value::ofInt(8) });
    host.flush();
    CHECK(host.isFlagged(7));
    CHECK(host.stats().kicked == 0);
}


// A ContentManager holding one in-memory SaveGameTemplate ("mem://tpl") with
// hp (Float, 100), title (String, "Rookie"), hardcore (Bool), stats (Struct →
// a registered PlayerStats def). Shared by the save-v2 cases below.
namespace
{
struct SaveTestRig
{
    ContentManager cm;
    std::filesystem::path root;
    static constexpr const char* kStatsDef = "Content/T/SaveStats.hasset";

    SaveTestRig() : root(std::filesystem::temp_directory_path() / "he_api_save_test")
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        HE::impl::fs::setSandboxRoot(root.string());
        HE::impl::save::close();

        HE::StructDef stats;
        stats.name = "SaveStats"; stats.assetPath = kStatsDef;
        {
            HE::StructField lvl; lvl.name = "level"; lvl.type = HorizonCode::PinType::Int;
            lvl.defaultValue = HE::impl::Value::ofInt(1);
            stats.fields = { lvl };
        }
        HE::TypeRegistry::instance().registerStruct(stats);

        HE::StructDef tpl;
        {
            HE::StructField hp; hp.name = "hp"; hp.type = HorizonCode::PinType::Float;
            hp.defaultValue = HE::impl::Value::ofFloat(100.0f);
            HE::StructField title; title.name = "title"; title.type = HorizonCode::PinType::String;
            title.defaultValue = HE::impl::Value::ofString("Rookie");
            HE::StructField hc; hc.name = "hardcore"; hc.type = HorizonCode::PinType::Bool;
            HE::StructField st; st.name = "stats"; st.type = HorizonCode::PinType::Struct;
            st.typeName = kStatsDef;
            tpl.fields = { hp, title, hc, st };
        }
        SaveGameTemplateAsset a;
        a.name = "MainTemplate";
        a.path = "mem://save_template";
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        HE::impl::save::setDefaultTemplate("mem://save_template");
    }
    ~SaveTestRig()
    {
        HE::impl::save::close();
        HE::impl::save::setDefaultTemplate("");
        HE::TypeRegistry::instance().removeType(kStatsDef);
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};
} // namespace

TEST_CASE("save v2: create seeds template defaults; typed access validates loud")
{
    SaveTestRig rig;
    namespace save = HE::impl::save;

    // No active save → every accessor fails to its default.
    CHECK(save::activeId().empty());
    CHECK(!save::setNumber("hp", 1.0f));
    CHECK(save::getNumber("hp", -7.0f) == doctest::Approx(-7.0f));

    // Ids are filenames — reject anything outside [A-Za-z0-9_-].
    CHECK(!save::create("../evil", &rig.cm));
    CHECK(!save::create("has space", &rig.cm));
    CHECK(!save::create("", &rig.cm));

    REQUIRE(save::create("slot1", &rig.cm));
    CHECK(save::activeId() == "slot1");
    CHECK(save::fields() == std::vector<std::string>{ "hp", "title", "hardcore", "stats" });

    // Template defaults are live before any set.
    CHECK(save::getNumber("hp", 0) == doctest::Approx(100.0f));
    CHECK(save::getString("title", "") == "Rookie");
    CHECK(save::getBool("hardcore", true) == false);
    const HE::impl::Value stats = save::getStructV("stats");
    REQUIRE(stats.type == HorizonCode::PinType::Struct);
    REQUIRE(stats.items.size() == 1);
    CHECK(stats.items[0].i == 1);

    // Unknown fields and type mismatches fail loud, never write.
    CHECK(!save::setNumber("mana", 5.0f));
    CHECK(!save::setNumber("title", 5.0f));
    CHECK(!save::setString("hp", "nope"));

    // Struct writes validate the definition.
    HE::impl::Value wrong; wrong.type = HorizonCode::PinType::Struct;
    wrong.typeName = "Content/T/Other.hasset";
    CHECK(!save::setStructV("stats", wrong));
}

TEST_CASE("save v2: write/load round-trip through Saves/<id>.json, list/exists/delete")
{
    SaveTestRig rig;
    namespace save = HE::impl::save;

    REQUIRE(save::create("run-42", &rig.cm));
    CHECK(save::setNumber("hp", 37.5f));
    CHECK(save::setString("title", "Veteran"));
    CHECK(save::setBool("hardcore", true));
    HE::impl::Value stats = save::getStructV("stats");
    stats.items[0] = HE::impl::Value::ofInt(9);
    CHECK(save::setStructV("stats", stats));
    CHECK(save::setEntityState("uuid-1", "{\"x\":1.5}"));

    CHECK(!save::exists("run-42"));
    REQUIRE(save::write());
    CHECK(save::exists("run-42"));
    CHECK(save::list() == std::vector<std::string>{ "run-42" });

    // A fresh load restores fields, struct contents and entity state.
    save::close();
    CHECK(save::activeId().empty());
    REQUIRE(save::load("run-42", &rig.cm));
    CHECK(save::getNumber("hp", 0) == doctest::Approx(37.5f));
    CHECK(save::getString("title", "") == "Veteran");
    CHECK(save::getBool("hardcore", false) == true);
    CHECK(save::getStructV("stats").items[0].i == 9);
    CHECK(save::hasEntityState("uuid-1"));
    CHECK(!save::hasEntityState("uuid-2"));
    CHECK(save::entityState("uuid-1").find("1.5") != std::string::npos);

    // Loading a save that does not exist fails loud.
    CHECK(!save::load("nope", &rig.cm));

    CHECK(save::remove("run-42"));
    CHECK(!save::exists("run-42"));
    CHECK(save::list().empty());
}

TEST_CASE("save v2: Set and Map fields survive the disk round trip IN ORDER")
{
    // A save is a StructDef, so a container field goes through the same encoder
    // every struct field does. What is worth asserting is the ORDER: written as
    // a JSON object, a map's keys would come back alphabetised (nlohmann's
    // object is a sorted std::map) and the whole insertion-order contract would
    // be quietly broken by persistence alone.
    namespace save = HE::impl::save;
    using P = HorizonCode::PinType;
    using CK = HorizonCode::ContainerKind;
    const char* kBagDef = "Content/T/SaveBag.hasset";
    const auto root = std::filesystem::temp_directory_path() / "he_api_save_ctr_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    save::close();

    HE::StructDef bag;
    bag.name = "SaveBag"; bag.assetPath = kBagDef;
    {
        HE::StructField tags;
        tags.name = "tags"; tags.type = P::String;
        tags.isArray = true; tags.container = CK::Set;
        tags.defaultValue.isArray = true; tags.defaultValue.container = CK::Set;
        HE::StructField ammo;
        ammo.name = "ammo"; ammo.type = P::Int;
        ammo.isArray = true; ammo.container = CK::Map; ammo.keyType = P::String;
        ammo.defaultValue.isArray = true; ammo.defaultValue.container = CK::Map;
        bag.fields = { tags, ammo };
    }
    HE::TypeRegistry::instance().registerStruct(bag);

    ContentManager cm;
    {
        HE::StructDef tpl;
        HE::StructField b; b.name = "bag"; b.type = P::Struct; b.typeName = kBagDef;
        tpl.fields = { b };
        SaveGameTemplateAsset a;
        a.name = "BagTemplate";
        a.path = "mem://save_bag_template";
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        save::setDefaultTemplate("mem://save_bag_template");
    }

    REQUIRE(save::create("bagrun", &cm));
    {
        HE::impl::Value v = save::getStructV("bag");
        REQUIRE(v.items.size() == 2);
        v.items[0] = HorizonCode::Value::ofSet(P::String);
        v.items[0].items = { HorizonCode::Value::ofString("zeta"),
                             HorizonCode::Value::ofString("alpha"),
                             HorizonCode::Value::ofString("zeta") };   // a duplicate
        v.items[1] = HorizonCode::Value::ofMap(P::String, P::Int);
        v.items[1].keys  = { HorizonCode::Value::ofString("zeta"),
                             HorizonCode::Value::ofString("alpha") };
        v.items[1].items = { HorizonCode::Value::ofInt(9), HorizonCode::Value::ofInt(1) };
        REQUIRE(save::setStructV("bag", v));
    }
    REQUIRE(save::write());
    save::close();
    REQUIRE(save::load("bagrun", &cm));

    const HE::impl::Value back = save::getStructV("bag");
    REQUIRE(back.items.size() == 2);
    // The set kept its first-occurrence order and dropped the duplicate on the
    // way back in — a hand-edited save cannot smuggle one past the decoder.
    CHECK(back.items[0].kind() == CK::Set);
    REQUIRE(back.items[0].items.size() == 2);
    CHECK(back.items[0].items[0].s == "zeta");
    CHECK(back.items[0].items[1].s == "alpha");
    // The map came back in the order it was written, NOT alphabetised.
    CHECK(back.items[1].kind() == CK::Map);
    REQUIRE(back.items[1].keys.size() == 2);
    CHECK(back.items[1].keys[0].s == "zeta");
    CHECK(back.items[1].keys[1].s == "alpha");
    REQUIRE(back.items[1].items.size() == 2);
    CHECK(back.items[1].items[0].i == 9);
    CHECK(back.items[1].items[1].i == 1);

    save::close();
    save::setDefaultTemplate("");
    HE::TypeRegistry::instance().removeType(kBagDef);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("save v2: a save written before a field rename loads into the renamed field")
{
    // Saves are name-keyed and live with the PLAYER — nothing can rewrite them
    // when the developer renames a template field or a nested struct field. The
    // definitions carry the old names (formerNames) instead; the loader falls
    // back to them, and the next write stores the current name.
    namespace save = HE::impl::save;
    using P = HorizonCode::PinType;
    const char* kRankDef = "Content/T/SaveRank.hasset";
    const auto root = std::filesystem::temp_directory_path() / "he_api_save_rename_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    save::close();

    HE::StructDef rank;
    rank.name = "SaveRank"; rank.assetPath = kRankDef;
    {
        HE::StructField r; r.name = "rank"; r.type = P::Int;
        r.defaultValue = HE::impl::Value::ofInt(1);
        rank.fields = { r };                             // level → rank, alias added below
    }
    HE::TypeRegistry::instance().registerStruct(rank);

    ContentManager cm;
    auto registerTemplate = [&cm](const char* path, bool withAliases)
    {
        HE::StructDef tpl;
        HE::StructField health; health.name = "health"; health.type = P::Float;
        health.defaultValue = HE::impl::Value::ofFloat(100.0f);
        HE::StructField title; title.name = "title"; title.type = P::String;
        HE::StructField gold; gold.name = "gold"; gold.type = P::Float;
        HE::StructField coins; coins.name = "coins"; coins.type = P::Float;
        HE::StructField prog; prog.name = "progress"; prog.type = P::Struct;
        prog.typeName = "Content/T/SaveRank.hasset";
        if (withAliases)
        {
            health.formerNames = { "hp" };               // hp → health
            title.formerNames  = { "name", "label" };    // name → label → title
            coins.formerNames  = { "gold" };             // shadowed: "gold" is live
        }
        tpl.fields = { health, title, gold, coins, prog };
        SaveGameTemplateAsset a;
        a.name = "RenameTemplate";
        a.path = path;
        a.json = HE::TypeRegistry::structToJson(tpl);    // the aliases go through the codec
        cm.registerSaveGameTemplate(std::move(a));
    };
    registerTemplate("mem://save_rename_template", true);
    registerTemplate("mem://save_rename_template_noalias", false);

    // What a build from before the renames wrote: old keys everywhere.
    auto legacy = [](const char* tpl)
    {
        return std::string("{ \"template\": \"") + tpl + "\", \"fields\": {"
               " \"hp\": 37.5, \"label\": \"Veteran\", \"gold\": 5,"
               " \"progress\": { \"__type\": \"Content/T/SaveRank.hasset\", \"level\": 9 } },"
               " \"entities\": {} }";
    };
    REQUIRE(HE::impl::fs::writeText("Saves/legacy.json", legacy("mem://save_rename_template")));
    REQUIRE(HE::impl::fs::writeText("Saves/control.json", legacy("mem://save_rename_template_noalias")));

    // Negative control: the same file against a template WITHOUT the aliases
    // loses every renamed field to its default — the failure this closes.
    REQUIRE(save::load("control", &cm));
    CHECK(save::getNumber("health", -1.0f) == doctest::Approx(100.0f));
    CHECK(save::getString("title", "?").empty());
    CHECK(save::getStructV("progress").items[0].i == 1);
    save::close();

    rank.fields[0].formerNames = { "level" };
    HE::TypeRegistry::instance().registerStruct(rank);
    REQUIRE(save::load("legacy", &cm));
    CHECK(save::getNumber("health", -1.0f) == doctest::Approx(37.5f));   // via "hp"
    CHECK(save::getString("title", "?") == "Veteran");                  // via the NEWER alias
    CHECK(save::getNumber("gold", -1.0f) == doctest::Approx(5.0f));      // a live name wins…
    CHECK(save::getNumber("coins", -1.0f) == doctest::Approx(0.0f));     // …over an alias of it
    const HE::impl::Value prog = save::getStructV("progress");
    REQUIRE(prog.items.size() == 1);
    CHECK(prog.items[0].i == 9);                                         // nested, via "level"

    // Writing it back retargets the file onto the current names.
    REQUIRE(save::write());
    save::close();
    const nlohmann::json back = nlohmann::json::parse(HE::impl::fs::readText("Saves/legacy.json"));
    const nlohmann::json& f = back.at("fields");
    CHECK(f.contains("health"));
    CHECK(!f.contains("hp"));
    CHECK(f.contains("title"));
    CHECK(!f.contains("label"));
    CHECK(f.at("progress").contains("rank"));
    CHECK(!f.at("progress").contains("level"));
    CHECK(f.at("health").get<float>() == doctest::Approx(37.5f));
    CHECK(f.at("progress").at("rank").get<int>() == 9);

    // And the rewritten file loads again (now by the current names).
    REQUIRE(save::load("legacy", &cm));
    CHECK(save::getNumber("health", -1.0f) == doctest::Approx(37.5f));
    CHECK(save::getStructV("progress").items[0].i == 9);

    save::close();
    HE::TypeRegistry::instance().removeType(kRankDef);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("entity save-state: guarded round-trip through the active save")
{
    SaveTestRig rig;
    namespace save = HE::impl::save;

    HorizonWorld world;
    HE::impl::Ctx c{ &world, nullptr, &rig.cm };
    const auto e = world.createEntity("Hero");
    auto& reg = world.registry();
    {
        TransformComponent t;
        t.position = { 1.0f, 2.0f, 3.0f };
        t.rotation = { 0.0f, 90.0f, 0.0f };
        reg.emplace<TransformComponent>(e, t);
    }
    const HE::impl::Entity handle = (HE::impl::Entity)e;

    // Every guard fails LOUD before anything works: edit mode, then no active
    // save, then no component.
    save::setPlayMode(false);
    CHECK(!HE::impl::entity::saveState(c, handle));
    save::setPlayMode(true);
    CHECK(!HE::impl::entity::saveState(c, handle));          // no active save
    REQUIRE(save::create("run", &rig.cm));
    CHECK(!HE::impl::entity::saveState(c, handle));          // no SaveStateComponent
    reg.emplace<SaveStateComponent>(e);

    CHECK(!HE::impl::entity::hasSavedState(c, handle));
    REQUIRE(HE::impl::entity::saveState(c, handle));
    CHECK(HE::impl::entity::hasSavedState(c, handle));

    // Mutate, then re-apply — the saved state wins.
    reg.get<TransformComponent>(e).position = { 9.0f, 9.0f, 9.0f };
    REQUIRE(HE::impl::entity::applySavedState(c, handle));
    CHECK(reg.get<TransformComponent>(e).position.x == doctest::Approx(1.0f));
    CHECK(reg.get<TransformComponent>(e).rotation.y == doctest::Approx(90.0f));

    // The entity section survives the disk round-trip keyed by the stable UUID.
    REQUIRE(save::write());
    save::close();
    REQUIRE(save::load("run", &rig.cm));
    CHECK(HE::impl::entity::hasSavedState(c, handle));
    reg.get<TransformComponent>(e).position = { 5.0f, 5.0f, 5.0f };
    REQUIRE(HE::impl::entity::applySavedState(c, handle));
    CHECK(reg.get<TransformComponent>(e).position.z == doctest::Approx(3.0f));

    save::setPlayMode(false);
}

TEST_CASE("entity save-state: positions are saved absolute under a floating origin (Thema 153)")
{
    SaveTestRig rig;
    namespace save = HE::impl::save;

    HorizonWorld world;
    HE::impl::Ctx c{ &world, nullptr, &rig.cm };
    auto& reg = world.registry();
    const auto top = world.createEntity("Hero");
    reg.emplace<TransformComponent>(top).position = { 4000.5f, 2.0f, -3000.25f };
    reg.emplace<SaveStateComponent>(top);
    const auto child = world.createEntity("Sword");
    world.reparentEntity(child, top);
    reg.emplace<TransformComponent>(child).position = { 0.5f, 1.0f, 0.0f };
    reg.emplace<SaveStateComponent>(child);

    save::setPlayMode(true);
    REQUIRE(save::create("origin", &rig.cm));
    world.setOrigin({ 96000.0, 0.0, -48000.0 });   // the hero is at 100 000.5 / -51 000.25
    REQUIRE(HE::impl::entity::saveState(c, (HE::impl::Entity)top));
    REQUIRE(HE::impl::entity::saveState(c, (HE::impl::Entity)child));

    // Loaded where the origin has moved on: same absolute place, other local value.
    world.setOrigin({ 104000.0, 0.0, -56000.0 });
    REQUIRE(HE::impl::entity::applySavedState(c, (HE::impl::Entity)top));
    CHECK(reg.get<TransformComponent>(top).position.x == doctest::Approx(-3999.5f));
    CHECK(reg.get<TransformComponent>(top).position.z == doctest::Approx(4999.75f));
    // Below the top level the position is the parent's business: unchanged.
    REQUIRE(HE::impl::entity::applySavedState(c, (HE::impl::Entity)child));
    CHECK(reg.get<TransformComponent>(child).position.x == doctest::Approx(0.5f));

    // Without an origin the file says what it always said.
    world.setOrigin({ 0.0, 0.0, 0.0 });
    REQUIRE(HE::impl::entity::applySavedState(c, (HE::impl::Entity)top));
    CHECK(reg.get<TransformComponent>(top).position.x == doctest::Approx(100000.5f));

    save::setPlayMode(false);
}

TEST_CASE("entity save-state: a class's Save Game variables round-trip, the rest stay out")
{
    SaveTestRig rig;
    namespace save = HE::impl::save;
    using HorizonCode::Variable;
    const char* kStats = SaveTestRig::kStatsDef;

    // The class: four ticked variables covering a scalar, a Vec3 (the save
    // codec used to write those as null), a struct and an ARRAY of structs
    // (whose Value carries no element typeName), plus two that must never
    // travel — an unticked String and a ticked Ref, which the loader unticks.
    HorizonCode::Graph g;
    auto var = [&g](const char* name, P type, bool saveGame, const char* typeName = "",
                    bool isArray = false)
    {
        Variable v; v.name = name; v.type = type; v.saveGame = saveGame;
        v.typeName = typeName; v.isArray = isArray;
        g.variables.push_back(v);
    };
    var("gold",   P::Int,    true);
    var("home",   P::Vec3,   true);
    var("stats",  P::Struct, true, kStats);
    var("loot",   P::Struct, true, kStats, /*isArray=*/true);
    var("note",   P::String, false);
    var("target", P::Ref,    true);

    const auto dir = std::filesystem::temp_directory_path() / "he_api_save_vars_classes";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    ContentManager classes(dir.string());
    auto writeClass = [&classes](const char* name, const HorizonCode::Graph& graph)
    {
        HorizonCodeClassAsset a;
        a.type      = HE::AssetType::HorizonCodeClass;
        a.name      = name;
        a.path      = std::string(name) + ".hasset";
        a.baseClass = "Entity";
        a.graphJson = HorizonCode::toJson(graph);
        REQUIRE(classes.saveAsset(a));
        return a.path;
    };
    const std::string heroCls  = writeClass("Hero", g);
    HorizonCode::Graph plain;
    { Variable v; v.name = "hp"; v.type = P::Int; plain.variables.push_back(v); }
    const std::string crateCls = writeClass("Crate", plain);

    HorizonWorld world;
    auto& reg = world.registry();
    auto spawnWith = [&](const char* name, const std::string& cls)
    {
        const auto ent = world.createEntity(name);
        reg.emplace<TransformComponent>(ent);
        reg.emplace<SaveStateComponent>(ent);
        ScriptComponent sc;
        sc.scriptAssetId = classes.loadAsset(cls);
        reg.emplace<ScriptComponent>(ent, sc);
        return ent;
    };
    const auto hero  = spawnWith("Hero1", heroCls);
    const auto crate = spawnWith("Crate1", crateCls);

    HorizonCode::Runtime rt;
    EntityHost host;
    host.begin(rt, world, classes);
    const HorizonCode::InstanceId inst = host.instanceOf(hero);
    REQUIRE(inst != 0);

    // The runtime's answer is the whole declaration: the ticked non-Ref ones.
    CHECK(rt.savedVariablesOf(inst) ==
          std::vector<std::string>({ "gold", "home", "stats", "loot" }));
    CHECK(rt.savedVariablesOf(host.instanceOf(crate)).empty());

    auto statsOf = [&](int level)
    {
        Value s = HE::TypeRegistry::instance().makeDefaultValue(kStats);
        REQUIRE(s.items.size() == 1);
        s.items[0].i = level;
        return s;
    };
    rt.setVariable(inst, "gold",  Value::ofInt(42));
    rt.setVariable(inst, "home",  Value::ofVec3({ 1.5f, -2.0f, 3.25f }));
    rt.setVariable(inst, "stats", statsOf(7));
    {
        Value loot = rt.getVariable(inst, "loot");
        loot.items = { statsOf(3), statsOf(4) };
        rt.setVariable(inst, "loot", loot);
    }
    rt.setVariable(inst, "note",  Value::ofString("kept"));

    HE::impl::Ctx c{ &world, nullptr, &rig.cm };
    c.runtime  = &rt;
    c.entities = &host;
    const auto heroH  = (HE::impl::Entity)hero;
    const auto crateH = (HE::impl::Entity)crate;

    save::setPlayMode(true);
    REQUIRE(save::create("vars", &rig.cm));
    REQUIRE(HE::impl::entity::saveState(c, heroH));
    REQUIRE(HE::impl::entity::saveState(c, crateH));

    // Scramble everything, then apply: the ticked ones come back, the unticked
    // one keeps what it has now.
    auto scramble = [&]
    {
        rt.setVariable(inst, "gold",  Value::ofInt(-1));
        rt.setVariable(inst, "home",  Value::ofVec3({ 0.0f, 0.0f, 0.0f }));
        rt.setVariable(inst, "stats", statsOf(99));
        Value loot = rt.getVariable(inst, "loot");
        loot.items.clear();          // empty: the element type has to come from the save
        rt.setVariable(inst, "loot", loot);
        rt.setVariable(inst, "note",  Value::ofString("changed"));
    };
    auto checkRestored = [&]
    {
        CHECK(rt.getVariable(inst, "gold").i == 42);
        const glm::vec3 home = rt.getVariable(inst, "home").v3;
        CHECK(home.x == doctest::Approx(1.5f));
        CHECK(home.y == doctest::Approx(-2.0f));
        CHECK(home.z == doctest::Approx(3.25f));
        const Value stats = rt.getVariable(inst, "stats");
        REQUIRE(stats.items.size() == 1);
        CHECK(stats.items[0].i == 7);
        const Value loot = rt.getVariable(inst, "loot");
        REQUIRE(loot.items.size() == 2);
        REQUIRE(loot.items[0].items.size() == 1);
        CHECK(loot.items[0].items[0].i == 3);
        CHECK(loot.items[1].items[0].i == 4);
        CHECK(rt.getVariable(inst, "note").s == "changed");
    };
    scramble();
    REQUIRE(HE::impl::entity::applySavedState(c, heroH));
    checkRestored();

    // On disk: the ticked names under "vars", nothing else — and an entity
    // whose class ticks nothing writes no "vars" at all, so its state is what
    // it was before script variables were captured.
    REQUIRE(save::write());
    save::close();
    {
        const nlohmann::json file = nlohmann::json::parse(HE::impl::fs::readText("Saves/vars.json"));
        const nlohmann::json* heroState = nullptr;
        const nlohmann::json* crateState = nullptr;
        for (const auto& [uuid, st] : file.at("entities").items())
            (st.contains("vars") ? heroState : crateState) = &st;
        REQUIRE(heroState);
        REQUIRE(crateState);
        CHECK(crateState->contains("transform"));
        const nlohmann::json& vars = heroState->at("vars");
        CHECK(vars.size() == 4);
        CHECK(vars.at("gold").get<int>() == 42);
        CHECK(vars.at("home").size() == 3);                  // a Vec3, not null
        CHECK(vars.at("stats").at("level").get<int>() == 7);
        CHECK(!vars.contains("note"));
        CHECK(!vars.contains("target"));
    }

    // …and it comes back from disk.
    REQUIRE(save::load("vars", &rig.cm));
    scramble();
    REQUIRE(HE::impl::entity::applySavedState(c, heroH));
    checkRestored();

    // saveScriptVars off: the saved variables are left alone on apply (the
    // transform, which this component still restores, is not in question here).
    reg.get<SaveStateComponent>(hero).saveScriptVars = false;
    scramble();
    REQUIRE(HE::impl::entity::applySavedState(c, heroH));
    CHECK(rt.getVariable(inst, "gold").i == -1);
    // …and off on write, too: the entity's state loses its "vars".
    rt.setVariable(inst, "gold", Value::ofInt(5));
    REQUIRE(HE::impl::entity::saveState(c, heroH));
    reg.get<SaveStateComponent>(hero).saveScriptVars = true;
    REQUIRE(HE::impl::entity::applySavedState(c, heroH));
    CHECK(rt.getVariable(inst, "gold").i == 5);              // nothing to restore from

    save::close();
    save::setPlayMode(false);
    host.end();
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("scene: requests queue in order; zone ids are unique")
{
    (void)HE::impl::scene::takeRequests();   // drain leftovers
    HE::impl::scene::load("Scenes/B.hescene");
    const int z1 = HE::impl::scene::loadAdditive("Scenes/Zone1.hescene");
    const int z2 = HE::impl::scene::loadAdditive("Scenes/Zone2.hescene");
    HE::impl::scene::unloadZone(z1);
    CHECK(z1 != z2);

    const auto reqs = HE::impl::scene::takeRequests();
    REQUIRE(reqs.size() == 4);
    CHECK(reqs[0].kind == 0); CHECK(reqs[0].path == "Scenes/B.hescene");
    CHECK(reqs[1].kind == 1); CHECK(reqs[1].zone == z1);
    CHECK(reqs[2].kind == 1); CHECK(reqs[2].zone == z2);
    CHECK(reqs[3].kind == 2); CHECK(reqs[3].zone == z1);
    CHECK(HE::impl::scene::takeRequests().empty());   // drained
}

TEST_CASE("scene: zone table drives queries, visibility and position")
{
    HE::impl::scene::clearZones();
    HorizonWorld world;
    // A fake zone: a root + two mesh children.
    auto root = world.createEntity("ZoneRoot");
    auto m1 = world.createEntity("M1");
    auto m2 = world.createEntity("M2");
    world.registry().emplace<TransformComponent>(root);
    world.registry().emplace<MeshComponent>(m1);
    world.registry().emplace<MeshComponent>(m2);

    HE::impl::scene::ZoneInfo info;
    info.path = "Scenes/Zone.hescene";
    info.root = (uint32_t)root;
    info.entities = { (uint32_t)root, (uint32_t)m1, (uint32_t)m2 };
    HE::impl::scene::noteZoneLoaded(7, std::move(info));

    Ctx c{ &world, nullptr, nullptr };
    // Queries.
    const auto zones = HE::impl::scene::loadedZones();
    REQUIRE(zones.size() == 1);
    CHECK(zones[0] == 7);
    CHECK(HE::impl::scene::zoneScene(7) == "Scenes/Zone.hescene");
    CHECK(HE::impl::scene::zoneScene(99).empty());

    // Position: read + move the whole zone via its root.
    CHECK(HE::impl::scene::zonePosition(c, 7).x == doctest::Approx(0.0f));
    HE::impl::scene::setZonePosition(c, 7, { 100, 0, 50 });
    CHECK(world.registry().get<TransformComponent>(root).position.x == doctest::Approx(100.0f));
    CHECK(HE::impl::scene::zonePosition(c, 7).z == doctest::Approx(50.0f));

    // Visibility: hide flips every mesh in the zone, show restores.
    HE::impl::scene::setZoneVisible(c, 7, false);
    CHECK(world.registry().get<MeshComponent>(m1).visible == false);
    CHECK(world.registry().get<MeshComponent>(m2).visible == false);
    HE::impl::scene::setZoneVisible(c, 7, true);
    CHECK(world.registry().get<MeshComponent>(m1).visible == true);

    HE::impl::scene::noteZoneUnloaded(7);
    CHECK(HE::impl::scene::loadedZones().empty());
}

TEST_CASE("scene: hidden flag rides the requests; registry rows expose zones as arrays")
{
    (void)HE::impl::scene::takeRequests();
    HE::impl::scene::load("Scenes/Next.hescene", /*hidden=*/true);
    const int z = HE::impl::scene::loadAdditive("Scenes/Zone.hescene", /*hidden=*/true);
    HE::impl::scene::activate();
    const auto reqs = HE::impl::scene::takeRequests();
    REQUIRE(reqs.size() == 3);
    CHECK(reqs[0].kind == 0); CHECK(reqs[0].hidden == true);
    CHECK(reqs[1].kind == 1); CHECK(reqs[1].hidden == true); CHECK(reqs[1].zone == z);
    CHECK(reqs[2].kind == 3);

    // loadedZones through the REGISTRY returns an Int array Value.
    HE::impl::scene::clearZones();
    HE::impl::scene::noteZoneLoaded(3, { "A.hescene", 0, {} });
    HE::impl::scene::noteZoneLoaded(5, { "B.hescene", 0, {} });
    Ctx c{};
    const auto res = HE::impl::find("World.Level.loadedZones")->invoke(c, {});
    REQUIRE(res.size() == 1);
    CHECK(res[0].isArray == true);
    CHECK(res[0].type == P::Int);
    REQUIRE(res[0].items.size() == 2);
    CHECK(res[0].items[0].i == 3);
    CHECK(res[0].items[1].i == 5);
    // …and the descriptor marks the result pin as an array (editor pins follow).
    CHECK(HE::impl::find("World.Level.loadedZones")->results[0].isArray == true);
    HE::impl::scene::clearZones();
}

TEST_CASE("scene: queued show/move requests + additive placement ride the queue")
{
    (void)HE::impl::scene::takeRequests();
    const int z = HE::impl::scene::loadAdditive("Scenes/Z.hescene", /*hidden=*/true, { 100, 0, 50 });
    HE::impl::scene::requestZoneVisible(z, true);        // Show Zone (queued)
    HE::impl::scene::requestZonePosition(z, { 5, 6, 7 });// Set Zone Position (queued)
    const auto reqs = HE::impl::scene::takeRequests();
    REQUIRE(reqs.size() == 3);
    CHECK(reqs[0].kind == 1);
    CHECK(reqs[0].pos.x == doctest::Approx(100.0f));    // placement rides the load
    CHECK(reqs[1].kind == 4); CHECK(reqs[1].zone == z); CHECK(reqs[1].flag == true);
    CHECK(reqs[2].kind == 5); CHECK(reqs[2].pos.z == doctest::Approx(7.0f));
}

TEST_CASE("Visibility: zone hiding + entity.setVisible cover every renderable type")
{
    HE::impl::scene::clearZones();
    HorizonWorld world;
    auto e = world.createEntity("Multi");
    world.registry().emplace<MeshComponent>(e);
    world.registry().emplace<SkeletalMeshComponent>(e);
    world.registry().emplace<LightComponent>(e);
    world.registry().emplace<ParticleSystemComponent>(e);

    Ctx c{ &world, nullptr, nullptr };
    // Per-entity toggle through the registry flips all renderables at once.
    HE::impl::find("World.Entity.setVisible")->invoke(c, { Value::ofInt((int)(uint32_t)e), Value::ofBool(false) });
    CHECK(world.registry().get<MeshComponent>(e).visible == false);
    CHECK(world.registry().get<SkeletalMeshComponent>(e).visible == false);
    CHECK(world.registry().get<LightComponent>(e).visible == false);
    CHECK(world.registry().get<ParticleSystemComponent>(e).visible == false);
    CHECK(HE::impl::find("World.Entity.isVisible")->invoke(c, { Value::ofInt((int)(uint32_t)e) })[0].b == false);

    // Zone-level show restores them all.
    HE::impl::scene::ZoneInfo info;
    info.root = (uint32_t)e;
    info.entities = { (uint32_t)e };
    HE::impl::scene::noteZoneLoaded(11, std::move(info));
    HE::impl::scene::setZoneVisible(c, 11, true);
    CHECK(world.registry().get<SkeletalMeshComponent>(e).visible == true);
    CHECK(world.registry().get<LightComponent>(e).visible == true);
    CHECK(world.registry().get<ParticleSystemComponent>(e).visible == true);
    HE::impl::scene::clearZones();
}

TEST_CASE("EngineCall: array-typed result pins mirror onto the node signature")
{
    HC::Node n; n.type = NT::EngineCall; n.s = "World.Level.loadedZones"; n.hasArg = false;
    n.results.push_back({ "zones", P::Int, /*isArray=*/true });
    const auto sig = HC::signatureOf(n);
    REQUIRE(sig.dataOuts.size() == 1);
    CHECK(sig.dataOuts[0].isArray == true);   // wires straight into For Each / array ops

    // The flag survives the params/results JSON round-trip.
    HC::Graph g; g.addNode(n);
    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    REQUIRE(loaded.nodes.size() == 1);
    REQUIRE(loaded.nodes[0].results.size() == 1);
    CHECK(loaded.nodes[0].results[0].isArray == true);
}

TEST_CASE("sceneUuidForPath: deterministic, path-sensitive, separator-normalized")
{
    const HE::UUID a  = sceneUuidForPath("Scenes/Level1.hescene");
    const HE::UUID a2 = sceneUuidForPath("Scenes/Level1.hescene");
    const HE::UUID b  = sceneUuidForPath("Scenes/Level2.hescene");
    const HE::UUID w  = sceneUuidForPath("Scenes\\Level1.hescene");   // Windows separators
    CHECK(a.hi == a2.hi); CHECK(a.lo == a2.lo);
    CHECK((a.hi != b.hi || a.lo != b.lo));
    CHECK(a.hi == w.hi);  CHECK(a.lo == w.lo);
}

TEST_CASE("SceneSerializer: additive load reports the created entities")
{
    // Author a small scene and snapshot it.
    HorizonWorld src;
    src.createEntity("A");
    src.createEntity("B");
    SceneSerializer ser;
    std::vector<uint8_t> bytes;
    REQUIRE(ser.saveToMemory(src, bytes));

    // Merge it additively into a world that already has content.
    HorizonWorld dst;
    dst.createEntity("Existing");
    std::vector<Entity> created;
    REQUIRE(ser.loadAdditiveFromMemory(dst, bytes, &created));
    CHECK(created.size() >= 2);   // A + B (+ the merged scene's sub-root)
    for (Entity e : created) CHECK(dst.registry().valid(e));
}

// ═══ Real audio playback (guarded: passes silently where no device exists) ═════

TEST_CASE("Audio: real-device playback of a generated tone (skipped without a device)")
{
    AudioEngine engine;
    if (!engine.init(/*noDevice=*/false))
    {
        MESSAGE("no audio device — playback smoke skipped");
        return;
    }
    // 100ms 440Hz sine, mono int16 @ 44100.
    const int rate = 44100, samples = rate / 10;
    std::vector<uint8_t> pcm(samples * 2);
    for (int i = 0; i < samples; ++i)
    {
        const float s = std::sin(2.0f * 3.14159265f * 440.0f * (float)i / (float)rate);
        const int16_t v = (int16_t)(s * 12000.0f);
        std::memcpy(&pcm[i * 2], &v, 2);
    }
    const uint64_t h = engine.play(pcm, rate, 1, 0.3f);
    CHECK(h != 0);
    CHECK(engine.isPlaying(h));
    engine.stop(h);
    CHECK(!engine.isPlaying(h));
    engine.shutdown();
}

// ═══ Inline pin defaults (constants without literal nodes) ════════════════════

TEST_CASE("Pin defaults: unwired inputs use their inline default; wires win")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    // Add node (A + B, both unwired): A defaults to 4, B to 2.5 → 6.5.
    HC::Node ad; ad.type = NT::Add; const int adId = g.addNode(ad);
    g.findNode(adId)->pinDefaults[0] = Value::ofFloat(4.0f);
    g.findNode(adId)->pinDefaults[1] = Value::ofFloat(2.5f);
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "r"; sv.propType = P::Float; const int svId = g.addNode(sv);
    REQUIRE(g.connect(evId, 0, svId, 0));
    REQUIRE(g.connect(adId, 2, svId, 2));

    // Wire A from a literal — the wire must beat the default.
    HC::Node cf; cf.type = NT::ConstFloat; cf.f[0] = 10.0f; const int cfId = g.addNode(cf);
    REQUIRE(g.connect(cfId, 0, adId, 0));

    std::unordered_map<std::string, Value> vars;
    HC::Context ctx;
    ctx.setVariable = [&vars](const std::string& n, const Value& v){ vars[n] = v; };
    HC::Runner runner(g, ctx);
    runner.fireEvent("Run", 0);
    CHECK(vars["r"].f == doctest::Approx(12.5f));   // wired 10 + default 2.5

    // Defaults survive the JSON round-trip (typed per entry).
    HC::Graph loaded;
    REQUIRE(HC::fromJson(HC::toJson(g), loaded));
    const HC::Node* addLoaded = loaded.findNode(adId);
    REQUIRE(addLoaded);
    REQUIRE(addLoaded->pinDefaults.count(1) == 1);
    CHECK(addLoaded->pinDefaults.at(1).f == doctest::Approx(2.5f));
}

// ═══ Duplicate nodes (editor Duplicate command) ═══════════════════════════════

TEST_CASE("duplicateNodes clones the set + internal links, skips Event/FunctionEntry")
{
    HC::Graph g;
    HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
    HC::Node cf; cf.type = NT::ConstFloat; cf.f[0] = 5.0f; const int cfId = g.addNode(cf);
    HC::Node sv; sv.type = NT::SetVariable; sv.s = "x"; sv.propType = P::Float; const int svId = g.addNode(sv);
    REQUIRE(g.connect(evId, 0, svId, 0));   // external exec (event → set)
    REQUIRE(g.connect(cfId, 0, svId, 2));   // internal data (const → set), both cloned

    const size_t linksBefore = g.links.size();
    const std::vector<int> fresh = HC::duplicateNodes(g, { evId, cfId, svId });

    // Event skipped; two clones with fresh ids and offset positions.
    REQUIRE(fresh.size() == 2);
    CHECK(fresh[0] != cfId);
    const HC::Node* cfClone = g.findNode(fresh[0]);
    const HC::Node* svClone = g.findNode(fresh[1]);
    REQUIRE(cfClone); REQUIRE(svClone);
    CHECK(cfClone->type == NT::ConstFloat);
    CHECK(cfClone->f[0] == doctest::Approx(5.0f));       // payload rides along
    CHECK(cfClone->x == doctest::Approx(28.0f));          // offset from 0
    CHECK(svClone->s == "x");

    // Exactly ONE new link: the internal const→set. The event→set exec link is
    // NOT cloned (the event was skipped, and externals stay on the originals).
    CHECK(g.links.size() == linksBefore + 1);
    bool cloneLink = false;
    for (const auto& l : g.links)
        if (l.srcNode == fresh[0] && l.dstNode == fresh[1]) cloneLink = true;
    CHECK(cloneLink == true);
}

// ── The engine classes' inherited member surface ────────────────────────────

TEST_CASE("every engine base-class member names a real registry function")
{
    // The member table (HorizonCode.h engineClasses) spells its members as
    // HE::impl registry IDS, because the editor turns a picked member into an
    // Engine Call node pre-wired to the reference the menu was opened on — which
    // is what makes "inherited members" cost no dispatch machinery at all.
    //
    // Those ids are strings in a table one module away from the registry, so a
    // typo would be perfectly silent: the member would just never appear. This
    // is the test that makes it loud.
    for (const auto& c : HorizonCode::engineClasses())
    {
        for (const auto& m : c.members)
        {
            INFO("class ", c.name, " member ", m.label, " -> ", m.apiId);
            const HE::impl::ApiFn* fn = HE::impl::find(m.apiId);
            REQUIRE(fn != nullptr);
            // The target parameter has to exist AND be a reference — the editor
            // wires the object into it without asking.
            REQUIRE(m.targetParam >= 0);
            REQUIRE(m.targetParam < (int)fn->params.size());
            CHECK(fn->params[m.targetParam].type == HorizonCode::PinType::Ref);
        }
    }
}

TEST_CASE("possession is one controller per character, both ways round")
{
    using namespace HE::impl;
    player::clear();

    CHECK(player::possessed(1) == 0u);
    CHECK(player::controllerOf(2) == 0u);

    player::possess(1, 2);
    CHECK(player::possessed(1) == 2u);
    CHECK(player::controllerOf(2) == 1u);

    // A second controller taking the same character must take it AWAY from the
    // first — leaving both entries would make controllerOf answer with whichever
    // the map happened to hash first.
    player::possess(3, 2);
    CHECK(player::possessed(3) == 2u);
    CHECK(player::possessed(1) == 0u);
    CHECK(player::controllerOf(2) == 3u);

    player::unpossess(3);
    CHECK(player::possessed(3) == 0u);
    CHECK(player::controllerOf(2) == 0u);

    // controller()/character() are the "just give me the player" shorthands and
    // read from the session's registered controllers.
    player::setControllers({ 7 });
    player::possess(7, 8);
    CHECK(player::controller() == 7u);
    CHECK(player::character() == 8u);

    player::clear();
    CHECK(player::controller() == 0u);
    CHECK(player::character() == 0u);
}

// ─── JSON ─────────────────────────────────────────────────────────────────────
// The path walker is the whole risk here: dotted keys, [i] indices, and a
// refusal to invent values where a step is missing or the wrong kind.

TEST_CASE("json: reading by dotted path")
{
    Ctx c;
    const std::string doc =
        R"({"user":{"name":"Ada","age":36,"admin":true},)"
        R"("items":[{"id":10},{"id":20},{"id":30}],"empty":[]})";

    using namespace HE::impl;
    CHECK(json::getString(c, doc, "user.name", "?") == "Ada");
    CHECK(json::getNumber(c, doc, "user.age", -1.0) == doctest::Approx(36.0));
    CHECK(json::getBool(c, doc, "user.admin", false) == true);
    CHECK(json::getNumber(c, doc, "items[1].id", -1.0) == doctest::Approx(20.0));

    // Missing, wrong type, and unparsable text all take the fallback — none of
    // them are errors a graph should have to guard against.
    CHECK(json::getString(c, doc, "user.nope", "fallback") == "fallback");
    CHECK(json::getString(c, doc, "user.age", "fallback") == "fallback");   // wrong type
    CHECK(json::getNumber(c, "not json at all", "a.b", 5.0) == doctest::Approx(5.0));
    CHECK(json::getNumber(c, doc, "items[9].id", 5.0) == doctest::Approx(5.0)); // out of range

    // A non-numeric index must NOT quietly read element 0.
    CHECK(json::getNumber(c, doc, "items[x].id", -7.0) == doctest::Approx(-7.0));

    CHECK(json::has(c, doc, "user.name"));
    CHECK_FALSE(json::has(c, doc, "user.middleName"));
    CHECK(json::count(c, doc, "items") == 3);
    CHECK(json::count(c, doc, "empty") == 0);
    CHECK(json::count(c, doc, "user") == 0);   // not an array
}

TEST_CASE("json: writing returns the whole document")
{
    Ctx c;
    using namespace HE::impl;

    // Missing objects along the path are created.
    const std::string built = json::setString(c, "", "window.title", "Notes");
    CHECK(json::getString(c, built, "window.title", "?") == "Notes");

    const std::string withNum = json::setNumber(c, built, "window.width", 640.0);
    CHECK(json::getNumber(c, withNum, "window.width", -1.0) == doctest::Approx(640.0));
    CHECK(json::getString(c, withNum, "window.title", "?") == "Notes"); // untouched

    const std::string withBool = json::setBool(c, withNum, "window.maximized", true);
    CHECK(json::getBool(c, withBool, "window.maximized", false) == true);

    // Text that is neither empty nor valid JSON comes back unchanged: a setter
    // must not silently discard whatever the caller was holding.
    const std::string junk = "{ this is not json";
    CHECK(json::setString(c, junk, "a", "b") == junk);
}

// ─── DateTime ────────────────────────────────────────────────────────────────

TEST_CASE("datetime: fields and formatting agree with each other")
{
    Ctx c;
    using namespace HE::impl;

    const double t = datetime::now(c);
    CHECK(t > 1.6e9);   // any real clock is past 2020

    // The parts and the formatted string are two views of the same instant, so
    // they have to agree — which is what catches a UTC/local mix-up.
    const std::string ymd = datetime::format(c, t, "%Y-%m-%d");
    REQUIRE(ymd.size() == 10);
    CHECK(std::stoi(ymd.substr(0, 4)) == datetime::year(c, t));
    CHECK(std::stoi(ymd.substr(5, 2)) == datetime::month(c, t));
    CHECK(std::stoi(ymd.substr(8, 2)) == datetime::day(c, t));

    CHECK(datetime::month(c, t)   >= 1);
    CHECK(datetime::month(c, t)   <= 12);
    CHECK(datetime::hour(c, t)    <= 23);
    CHECK(datetime::minute(c, t)  <= 59);
    CHECK(datetime::weekday(c, t) <= 6);

    // An empty format is not a reason to guess.
    CHECK(datetime::format(c, t, "").empty());
}

// The case above calls datetime:: directly in C++, which is exactly why the bug
// lived: every script frontend goes through the REGISTRY, whose rows carried the
// seconds on Float pins — 128 s steps at today's epoch. These go through the rows.
TEST_CASE("datetime: the registry rows carry whole seconds (Double pins)")
{
    Ctx c;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // now() against the wall clock. BEFORE THE CHANGE: off by up to 64 s,
    // and 8 s in the probe that found it.
    const auto nowR = call("Core.DateTime.now", {});
    REQUIRE(nowR.size() == 1);
    CHECK(nowR[0].type == P::Double);
    const double wall = static_cast<double>(std::time(nullptr));
    CHECK(std::fabs(nowR[0].d - wall) <= 2.0);

    // A fixed instant a float cannot hold: (float)T is 1758800000, 7 s earlier.
    const double T = 1758800007.0;
    REQUIRE(static_cast<double>(static_cast<float>(T)) != T);
    const std::time_t tt = static_cast<std::time_t>(T);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &tt);
#else
    localtime_r(&tt, &parts);
#endif
    CHECK(call("Core.DateTime.second", { Value::ofDouble(T) })[0].i == parts.tm_sec);
    CHECK(call("Core.DateTime.minute", { Value::ofDouble(T) })[0].i == parts.tm_min);
    char two[4];
    std::snprintf(two, sizeof two, "%02d", parts.tm_sec);
    CHECK(call("Core.DateTime.format", { Value::ofDouble(T), Value::ofString("%S") })[0].s == two);
    // now() → second() through the pins agrees with the clock it came from.
    const double n = nowR[0].d;
    const std::time_t nt = static_cast<std::time_t>(n);
    std::tm nowParts{};
#ifdef _WIN32
    localtime_s(&nowParts, &nt);
#else
    localtime_r(&nt, &nowParts);
#endif
    CHECK(call("Core.DateTime.second", { nowR[0] })[0].i == nowParts.tm_sec);

    // Every parameter is Double, every seconds result is Double.
    for (const char* id : { "Core.DateTime.format", "Core.DateTime.year", "Core.DateTime.month", "Core.DateTime.day",
                            "Core.DateTime.hour", "Core.DateTime.minute", "Core.DateTime.second", "Core.DateTime.weekday" })
    {
        const HE::impl::ApiFn* fn = HE::impl::find(id);
        REQUIRE(fn);
        REQUIRE(!fn->params.empty());
        CHECK_MESSAGE(fn->params[0].type == P::Double, id);
    }
    CHECK(HE::impl::find("Storage.FileSystem.modifiedTime")->results[0].type == P::Double);
    CHECK(HE::impl::find("Storage.FileSystem.size")->results[0].type == P::Double);

    // A caller still handing over a Float or an Int means that number — the
    // reader goes by the value's own type rather than reading `.d` blind.
    // 1e9 is exact in a float (a multiple of 64): 2001-09-09 everywhere on Earth.
    CHECK(call("Core.DateTime.year", { Value::ofFloat(1.0e9f) })[0].i == 2001);
    CHECK(call("Core.DateTime.year", { Value::ofInt(1000000000) })[0].i == 2001);
}

// A graph saved BEFORE the Double pins still carries `results = [Float]` on its
// datetime.now node — EngineCall mirrors its pins into the asset, and the
// runtime does not re-mirror from the registry (only the codegen does). The row
// now answers a Double; that must narrow at the Float wire like it always did,
// not read an empty `.f` and put the clock at 1970.
TEST_CASE("datetime: a graph saved with Float pins still reads the clock")
{
    HE::impl::Ctx api{};
    auto build = [](P pinType)
    {
        HC::Graph g;
        HC::Node ev; ev.type = NT::Event; ev.s = "Run"; const int evId = g.addNode(ev);
        // Pure datetime.now: dataOut [epochSeconds 0]
        HC::Node now; now.type = NT::EngineCall; now.s = "Core.DateTime.now"; now.hasArg = false;
        now.results = { { "epochSeconds", pinType } };
        const int nowId = g.addNode(now);
        // Pure datetime.second: dataIn [epochSeconds 0], dataOut [value 1]
        HC::Node sec; sec.type = NT::EngineCall; sec.s = "Core.DateTime.second"; sec.hasArg = false;
        sec.params  = { { "epochSeconds", pinType } };
        sec.results = { { "value", P::Int } };
        const int secId = g.addNode(sec);
        // SetVariable "t" (of the pin's type) then "s" (Int)
        HC::Node st; st.type = NT::SetVariable; st.s = "t"; st.propType = pinType;
        const int stId = g.addNode(st);
        HC::Node ss; ss.type = NT::SetVariable; ss.s = "s"; ss.propType = P::Int;
        const int ssId = g.addNode(ss);
        REQUIRE(g.connect(evId, 0, stId, 0));
        REQUIRE(g.connect(nowId, 0, stId, 2));    // now → t
        REQUIRE(g.connect(stId, 1, ssId, 0));
        REQUIRE(g.connect(nowId, 0, secId, 0));   // now → second
        REQUIRE(g.connect(secId, 1, ssId, 2));    // second → s
        return g;
    };

    SUBCASE("old asset: Float pins narrow, they do not zero")
    {
        const HC::Graph g = build(P::Float);
        std::unordered_map<std::string, Value> vars;
        HC::Runner runner(g, makeApiContext(api, vars));
        runner.fireEvent("Run", 0);
        REQUIRE(vars.count("t") == 1);
        CHECK(vars["t"].type == P::Float);
        CHECK(vars["t"].f > 1.6e9f);   // not 0 — not 1970
        CHECK(std::fabs((double)vars["t"].f - (double)std::time(nullptr)) <= 130.0);   // a float's step, as before
        CHECK(vars["s"].i >= 0);
        CHECK(vars["s"].i <= 60);
    }
    SUBCASE("current mirror: Double pins keep the second")
    {
        const HC::Graph g = build(P::Double);
        std::unordered_map<std::string, Value> vars;
        HC::Runner runner(g, makeApiContext(api, vars));
        runner.fireEvent("Run", 0);
        REQUIRE(vars.count("t") == 1);
        CHECK(vars["t"].type == P::Double);
        CHECK(std::fabs(vars["t"].d - (double)std::time(nullptr)) <= 2.0);
        const std::time_t tt = static_cast<std::time_t>(vars["t"].d);
        std::tm parts{};
#ifdef _WIN32
        localtime_s(&parts, &tt);
#else
        localtime_r(&tt, &parts);
#endif
        // Two reads of a pure node are two dispatches (§3.4), so a tick of the
        // clock between them may move the second on by one — never by a minute.
        const int d = (vars["s"].i - parts.tm_sec + 60) % 60;
        CHECK(d <= 1);
    }
}

TEST_CASE("Double pin: converts like a number, and only like a number")
{
    using HorizonCode::canConvertPinType;
    CHECK(canConvertPinType(P::Double, P::Float));
    CHECK(canConvertPinType(P::Float,  P::Double));
    CHECK(canConvertPinType(P::Double, P::Int));
    CHECK(canConvertPinType(P::Int,    P::Double));
    CHECK_FALSE(canConvertPinType(P::Double, P::Bool));   // a Bool wants a comparison
    CHECK(canConvertPinType(P::Bool,   P::Double));
    CHECK(canConvertPinType(P::Double, P::Enum));
    CHECK(canConvertPinType(P::Enum,   P::Double));
    CHECK_FALSE(canConvertPinType(P::Double, P::String));
    CHECK_FALSE(canConvertPinType(P::Double, P::Vec3));

    // A graph that wired datetime.now into a Float variable before the change
    // keeps loading: the Double→Float wire is legal, it narrows where it always did.
    HorizonCode::NodeType conv{};
    CHECK_FALSE(HorizonCode::conversionNodeFor(P::Double, HorizonCode::ContainerKind::None,
                                               P::Float,  HorizonCode::ContainerKind::None, conv));
    // …and "show me the time as text" still offers To String.
    CHECK(HorizonCode::conversionNodeFor(P::Double, HorizonCode::ContainerKind::None,
                                         P::String, HorizonCode::ContainerKind::None, conv));
    CHECK(conv == NT::ToString);
}

// ─── Preferences ─────────────────────────────────────────────────────────────

TEST_CASE("prefs: typed round-trip inside the fs sandbox")
{
    Ctx c;
    using namespace HE::impl;

    const auto sandbox = std::filesystem::temp_directory_path() / "he_test_prefs";
    std::filesystem::remove_all(sandbox);
    fs::setSandboxRoot(sandbox.string());

    // Start from a known state: the store is a process-wide singleton, so a
    // previous test's keys would otherwise leak in.
    prefs::clear(c);

    CHECK_FALSE(prefs::has(c, "lastFolder"));
    CHECK(prefs::getString(c, "lastFolder", "~") == "~");

    prefs::setString(c, "lastFolder", "/tmp/work");
    prefs::setNumber(c, "windowWidth", 1024.0);
    prefs::setBool(c, "showTips", false);

    CHECK(prefs::has(c, "lastFolder"));
    CHECK(prefs::getString(c, "lastFolder", "~") == "/tmp/work");
    CHECK(prefs::getNumber(c, "windowWidth", -1.0) == doctest::Approx(1024.0));
    CHECK(prefs::getBool(c, "showTips", true) == false);

    // Wrong type asked for → the fallback, not a coerced value.
    CHECK(prefs::getNumber(c, "lastFolder", -1.0) == doctest::Approx(-1.0));

    // A set is memory only (owner answer 80); save() puts it on disk.
    CHECK_FALSE(std::filesystem::exists(sandbox / "Prefs.json"));
    CHECK(prefs::save(c));
    CHECK(std::filesystem::exists(sandbox / "Prefs.json"));

    CHECK(prefs::remove(c, "showTips"));
    CHECK_FALSE(prefs::remove(c, "showTips"));   // already gone
    CHECK(prefs::getBool(c, "showTips", true) == true);

    prefs::clear(c);
    CHECK_FALSE(prefs::has(c, "lastFolder"));
    prefs::save(c);   // nothing pending for the next root to inherit

    std::filesystem::remove_all(sandbox);
}

// ═══ Jumping and navigation, from a script's side of the wall ═════════════════

namespace
{
    // Flat 20×20 nav mesh floor at Y=0, matching the physics slab below it.
    NavMeshGeometry flatNavFloor(float half = 10.0f)
    {
        NavMeshGeometry geo;
        geo.verts = { -half, 0.0f,  half,   half, 0.0f,  half,
                       half, 0.0f, -half,  -half, 0.0f, -half };
        geo.tris  = { 0, 1, 2,  0, 2, 3 };
        return geo;
    }

    void addPhysicsFloor(HorizonWorld& world)
    {
        auto floor = world.createEntity("Floor");
        TransformComponent t;
        t.position = { 0.0f, -0.25f, 0.0f };   // half-extents are scale/2 → top at 0
        t.scale    = { 40.0f, 0.5f, 40.0f };
        world.registry().emplace<TransformComponent>(floor, t);
        RigidBodyComponent rb; rb.type = RigidBodyType::Static;
        world.registry().emplace<RigidBodyComponent>(floor, rb);
    }

    // A character standing on that floor: the controller that walks plus the
    // kinematic proxy everything else collides with.
    entt::entity addCharacter(HorizonWorld& world, const glm::vec3& pos)
    {
        auto e = world.createEntity("Character");
        TransformComponent t; t.position = pos; t.scale = glm::vec3(1.0f);
        world.registry().emplace<TransformComponent>(e, t);
        world.registry().emplace<CharacterControllerComponent>(e);
        RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic;
        world.registry().emplace<RigidBodyComponent>(e, rb);
        return e;
    }
}

TEST_CASE("EngineApi: the Navigation rows exist")
{
    // Before B4 there was no nav-, agent- or path-anything in the registry.
    for (const char* id : { "Gameplay.Navigation.moveTo", "Gameplay.Navigation.stop", "Gameplay.Navigation.isMoving",
                            "Gameplay.Navigation.hasPath", "Gameplay.Navigation.remainingDistance", "Gameplay.Navigation.setSpeed" })
    {
        INFO("row: " << id);
        CHECK(HE::impl::find(id) != nullptr);
    }
    CHECK(HE::impl::find("Gameplay.Locomotion.jump")     != nullptr);
    // One jump (answer 31): the speed is its optional second parameter.
    CHECK(HE::impl::find("Gameplay.Locomotion.jumpWith") == nullptr);

    // The two that answer a question rather than doing something are readable
    // from a pure-expression context; the four that act are not.
    CHECK(HE::impl::find("Gameplay.Navigation.isMoving")->isExec  == false);
    CHECK(HE::impl::find("Gameplay.Navigation.hasPath")->isExec   == false);
    CHECK(HE::impl::find("Gameplay.Navigation.remainingDistance")->isExec == false);
    CHECK(HE::impl::find("Gameplay.Navigation.moveTo")->isExec    == true);
    CHECK(HE::impl::find("Gameplay.Navigation.stop")->isExec      == true);

    // moveTo's answer is the reason it is a call and not a field write.
    REQUIRE(HE::impl::find("Gameplay.Navigation.moveTo")->results.size() == 1);
    CHECK(HE::impl::find("Gameplay.Navigation.moveTo")->results[0].type == P::Bool);
    REQUIRE(HE::impl::find("Gameplay.Locomotion.jump")->results.size() == 1);
    CHECK(HE::impl::find("Gameplay.Locomotion.jump")->results[0].type == P::Bool);
}

// MUTATION: in HE::impl::nav::moveTo, return `false` without delegating to
// NavigationSystem — the row reports failure and both the REQUIRE on the call
// and the movement check fail. (Delegating but dropping `agent->moving = true`
// inside NavigationSystem::moveTo shows the same test catching the silent
// variant: the call says yes and nothing walks.)
TEST_CASE("EngineApi: Navigation.moveTo walks an agent, Navigation.stop halts it")
{
    HorizonWorld world;
    addPhysicsFloor(world);

    auto navE = world.createEntity("NavMesh");
    {
        NavMeshComponent nmc;
        nmc.geometry = flatNavFloor();
        REQUIRE(NavigationSystem::bake(nmc));
        world.registry().emplace<NavMeshComponent>(navE, nmc);
    }

    const auto agent = addCharacter(world, { -6.0f, 1.0f, 0.0f });
    {
        NavAgentComponent na; na.speed = 3.0f; na.stoppingDist = 0.3f;
        world.registry().emplace<NavAgentComponent>(agent, na);
    }

    PhysicsWorld phys;
    phys.initialize(world);
    for (int i = 0; i < 90; ++i) phys.step(world, 1.0f / 60.0f);   // settle

    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto id = Value::ofInt(static_cast<int>(agent));
    auto flatX = [&]{ return HE::worldPositionOf(world, agent).x; };

    CHECK_FALSE(call("Gameplay.Navigation.isMoving", { id })[0].b);
    CHECK_FALSE(call("Gameplay.Navigation.hasPath",  { id })[0].b);
    CHECK(call("Gameplay.Navigation.remainingDistance", { id })[0].f == doctest::Approx(-1.0f));

    // The destination is a WORLD point — the named exception this group carries.
    CHECK(call("Gameplay.Navigation.moveTo", { id, Value::ofVec3({ 6.0f, 0.0f, 0.0f }) })[0].b);
    CHECK(call("Gameplay.Navigation.isMoving", { id })[0].b);
    CHECK(call("Gameplay.Navigation.hasPath",  { id })[0].b);

    const float startX = flatX();
    const float startRemaining = call("Gameplay.Navigation.remainingDistance", { id })[0].f;
    CHECK(startRemaining > 10.0f);

    for (int i = 0; i < 60; ++i)
    {
        NavigationSystem::update(world, 1.0f / 60.0f, &phys);
        phys.step(world, 1.0f / 60.0f);
    }

    CHECK(flatX() > startX + 2.0f);
    // Shrinking as it walks, which is what a "close enough to attack yet" check
    // is polling.
    const float midRemaining = call("Gameplay.Navigation.remainingDistance", { id })[0].f;
    CHECK(midRemaining < startRemaining - 2.0f);
    CHECK(midRemaining > 0.0f);

    // Halt. The order is dropped here; the zero velocity is written by the
    // system on its next tick, which is why the loop below is what proves it.
    call("Gameplay.Navigation.stop", { id });
    CHECK_FALSE(call("Gameplay.Navigation.isMoving", { id })[0].b);
    CHECK_FALSE(call("Gameplay.Navigation.hasPath",  { id })[0].b);

    const float stoppedX = flatX();
    for (int i = 0; i < 120; ++i)
    {
        NavigationSystem::update(world, 1.0f / 60.0f, &phys);
        phys.step(world, 1.0f / 60.0f);
    }
    // Two seconds of not being steered. Without the release write it would have
    // coasted six more metres on the last velocity Jolt was handed.
    CHECK(std::abs(flatX() - stoppedX) < 0.15f);

    // setSpeed reaches the component, and a negative pace is clamped rather than
    // walking the agent backwards past the waypoint it came from.
    call("Gameplay.Navigation.setSpeed", { id, Value::ofFloat(7.5f) });
    CHECK(world.registry().get<NavAgentComponent>(agent).speed == doctest::Approx(7.5f));
    call("Gameplay.Navigation.setSpeed", { id, Value::ofFloat(-4.0f) });
    CHECK(world.registry().get<NavAgentComponent>(agent).speed == doctest::Approx(0.0f));
}

// MUTATION: in PhysicsWorld::jumpCharacter, invert the ground gate to
// `if (cc->isGrounded && cc->airTime < kCoyoteWindow) return false;` — the
// grounded call returns false and the rise never happens.
TEST_CASE("EngineApi: Locomotion.jump lifts a grounded character and refuses an airborne one")
{
    HorizonWorld world;
    addPhysicsFloor(world);
    const auto character = addCharacter(world, { 0.0f, 4.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    for (int i = 0; i < 120; ++i) phys.step(world, 1.0f / 60.0f);   // land and settle

    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto id = Value::ofInt(static_cast<int>(character));

    REQUIRE(world.registry().get<CharacterControllerComponent>(character).isGrounded);
    const float restY = world.registry().get<TransformComponent>(character).position.y;

    // The bool is the row's whole point: a script writes `if jump() then …`.
    CHECK(call("Gameplay.Locomotion.jump", { id })[0].b);
    for (int i = 0; i < 15; ++i) phys.step(world, 1.0f / 60.0f);
    CHECK(world.registry().get<TransformComponent>(character).position.y > restY + 0.3f);

    // Mid-air the answer is a plain no — an ordinary answer, not an error.
    REQUIRE_FALSE(world.registry().get<CharacterControllerComponent>(character).isGrounded);
    CHECK_FALSE(call("Gameplay.Locomotion.jump",     { id })[0].b);
    CHECK_FALSE(call("Gameplay.Locomotion.jump",     { id, Value::ofFloat(9.0f) })[0].b);
}

// The group that did not exist: before it, an emitter could be turned off by an
// inspector checkbox and by nothing else, so no graph could fire an effect.
//
// MUTATION: in particle::burst, drop the ParticleSystem::burst call — the row
// answers 0 and no particle appears, which is what "there is no burst" looked
// like before this group existed.
TEST_CASE("EngineApi: the particle emitter rows fire, stop and restart an effect")
{
    ContentManager cm;
    HorizonWorld world;
    auto& reg = world.registry();

    const auto e = world.createEntity("smoke");
    TransformComponent t;
    t.position = { 5.0f, 0.0f, 0.0f };
    reg.emplace<TransformComponent>(e, t);
    reg.emplace<ParticleSystemComponent>(e, ParticleSystemComponent{});

    Ctx c{ &world, nullptr, &cm };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto id = Value::ofInt(static_cast<int>(e));

    // A burst is N at a moment, with no time passing at all — the thing the
    // rate-driven loop could never express.
    CHECK(call("Rendering.Effects.ParticleEmitter.burst", { id, Value::ofInt(12) })[0].i == 12);
    REQUIRE(reg.get<ParticleSystemComponent>(e).particles.size() == 12);
    // At the emitter, not at the origin: this emitter's worldMatrix has never
    // been propagated, exactly like an effect spawned this frame.
    CHECK(reg.get<ParticleSystemComponent>(e).particles[0].position.x == doctest::Approx(5.0f));

    // Max Particles is a real cap, and the answer says so rather than pretending.
    const int cap = reg.get<ParticleSystemComponent>(e).resolvedConfig.maxParticles;
    const int room = cap - 12;
    CHECK(call("Rendering.Effects.ParticleEmitter.burst", { id, Value::ofInt(room + 50) })[0].i == room);

    CHECK(call("Rendering.Effects.ParticleEmitter.isPlaying", { id })[0].b);

    // Stop is soft: nothing more is emitted, what is out stays out. The hard
    // alternative would freeze a cloud of smoke in mid-air.
    call("Rendering.Effects.ParticleEmitter.stop", { id });
    CHECK(reg.get<ParticleSystemComponent>(e).stopping);
    CHECK(reg.get<ParticleSystemComponent>(e).particles.size() == static_cast<size_t>(cap));
    ParticleSystem::update(world, cm, 0.1f);
    CHECK(reg.get<ParticleSystemComponent>(e).particles.size() == static_cast<size_t>(cap));

    // Play is a restart, which is the half a one-shot needs to fire twice.
    reg.get<ParticleSystemComponent>(e).emitted = 999;
    call("Rendering.Effects.ParticleEmitter.play", { id });
    CHECK(reg.get<ParticleSystemComponent>(e).emitted == 0);
    CHECK_FALSE(reg.get<ParticleSystemComponent>(e).stopping);
    CHECK(reg.get<ParticleSystemComponent>(e).playing);
}

TEST_CASE("EngineApi: a burst leaves the way a following emitter is turned; a factor left off is 1")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto e = world.createEntity("nozzle");
    TransformComponent t;
    t.rotation = { 0.0f, 90.0f, 0.0f };
    reg.emplace<TransformComponent>(e, t);
    ParticleSystemComponent init;
    init.configDirty = false;
    init.authoredConfig.initialVelocity[0] = init.authoredConfig.initialVelocity[1] = 0.0f;
    init.authoredConfig.initialVelocity[2] = 3.0f;
    init.authoredConfig.velocitySpread     = 0.0f;
    init.resolvedConfig = init.authoredConfig;
    reg.emplace<ParticleSystemComponent>(e, init);
    auto& ps = reg.get<ParticleSystemComponent>(e);

    Ctx c{ &world, nullptr, nullptr };   // no content: the config stays the one above
    const auto id = Value::ofInt(static_cast<int>(e));
    auto call = [&](const char* row, std::vector<Value> a){ return HE::impl::find(row)->invoke(c, a); };
    auto burst = [&] {
        ps.particles.clear();
        REQUIRE(call("Rendering.Effects.ParticleEmitter.burst", { id, Value::ofInt(1) })[0].i == 1);
        return ps.particles[0].velocity;
    };
    CHECK(glm::length(burst() - glm::vec3(0.0f, 0.0f, 3.0f)) < 1e-4f);   // off: the world's axes
    ps.followRotation = true;
    CHECK(glm::length(burst() - glm::vec3(3.0f, 0.0f, 0.0f)) < 1e-4f);

    const HE::ParticleEmitterConfig& now = ps.resolvedConfig;
    const HE::ParticleEmitterConfig& was = ps.authoredConfig;
    const struct { const char* row; const float& now; float was; } factors[] = {
        { "Rendering.Effects.ParticleEmitter.setRateScale",     now.emitRate,           was.emitRate },
        { "Rendering.Effects.ParticleEmitter.setSpeedScale",    now.initialVelocity[2], 3.0f },
        { "Rendering.Effects.ParticleEmitter.setSizeScale",     now.startSize,          was.startSize },
        { "Rendering.Effects.ParticleEmitter.setLifetimeScale", now.lifetimeMax,        was.lifetimeMax },
    };
    for (const auto& f : factors)
    {
        CAPTURE(std::string(f.row));
        REQUIRE(f.was > 0.0f);
        CHECK(HE::impl::find(f.row)->params[1].def == 1.0f);
        call(f.row, { id, Value::ofFloat(2.0f) });
        CHECK(f.now == doctest::Approx(2.0f * f.was));
        call(f.row, { id });
        CHECK(f.now == f.was);
    }
}

// The self-default convention reaches the new group too — which is the point of
// making it a rule instead of a list.
TEST_CASE("EngineApi: particle emitter rows are safe on an entity with no emitter")
{
    HorizonWorld world;
    const auto bare = world.createEntity("no emitter");
    world.registry().emplace<TransformComponent>(bare, TransformComponent{});

    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto id = Value::ofInt(static_cast<int>(bare));

    CHECK(call("Rendering.Effects.ParticleEmitter.burst", { id, Value::ofInt(5) })[0].i == 0);
    CHECK_FALSE(call("Rendering.Effects.ParticleEmitter.isPlaying", { id })[0].b);
    call("Rendering.Effects.ParticleEmitter.play", { id });   // must not crash
    call("Rendering.Effects.ParticleEmitter.stop", { id });   // must not crash

    // The self-default sits on the accessor (Get Particle Emitter of Self); the
    // emitter's own rows take the handle it answers, never "self".
    CHECK(HE::impl::find("Rendering.Effects.particleEmitter")->params[0].selfDefault);
    for (const char* row : { "Rendering.Effects.ParticleEmitter.play", "Rendering.Effects.ParticleEmitter.stop",
                             "Rendering.Effects.ParticleEmitter.burst", "Rendering.Effects.ParticleEmitter.isPlaying",
                             "Rendering.Effects.ParticleEmitter.setRateScale", "Rendering.Effects.ParticleEmitter.setSpeedScale",
                             "Rendering.Effects.ParticleEmitter.setSizeScale", "Rendering.Effects.ParticleEmitter.setLifetimeScale" })
        CHECK_FALSE(HE::impl::find(row)->params[0].selfDefault);
    call("Rendering.Effects.ParticleEmitter.setRateScale", { id, Value::ofFloat(2.0f) });   // must not crash
}

// The application groups (clipboard, process, print, window, app, hardware) are
// Engine.Platform.* public rows now (Platform.md), reached by path in Lua and
// Python; the old flat groups are gone from both.
TEST_CASE("EngineApi: the application groups are Engine.Platform's submodules")
{
    for (const char* g : { "Platform.App", "Platform.Window", "Platform.Tray", "Platform.Menu",
                           "Platform.Notification", "Platform.Clipboard", "Platform.Process",
                           "Platform.Permissions", "Platform.Printing", "Platform.Hardware" })
    {
        INFO(g);
        bool any = false;
        const std::string prefix = std::string(g) + ".";
        for (const HE::impl::ApiFn& fn : HE::impl::registry())
            if (std::string_view(fn.id).substr(0, prefix.size()) == prefix) { any = true; break; }
        CHECK(any);
    }
}

// MUTATION: drop the `if (!c.openWindow)` guard in EngineApi.cpp's
// window::open — a graph run in the editor (nothing bound) then calls through
// an empty std::function and the whole editor goes down on a bad_function_call.
TEST_CASE("EngineApi: the window group answers honestly when nothing is bound")
{
    HE::impl::Ctx c{};
    // No host: no window, and the id says so. 0 is the answer a graph can test.
    CHECK(HE::impl::window::open(c, "Tools", 400, 300) == 0);
    // …and none of the others reaches into an unbound callback.
    HE::impl::window::close(c, 3);
    HE::impl::window::setTitle(c, 3, "x");
    HE::impl::window::setSize(c, 3, 100, 100);

    // Bound: the title and the size arrive, and a size of nothing is refused
    // rather than passed on to the platform.
    std::string openedTitle;
    uint32_t    openedW = 0, openedH = 0;
    int         closed  = -1;
    std::string titleOf;
    uint32_t    sizeW = 0, sizeH = 0;
    c.openWindow = [&](const std::string& t, uint32_t w, uint32_t h) -> uint32_t
    { openedTitle = t; openedW = w; openedH = h; return 7; };
    c.closeWindow      = [&](uint32_t id) { closed = static_cast<int>(id); };
    c.setWindowTitleOf = [&](uint32_t, const std::string& t) { titleOf = t; };
    c.setWindowSizeOf  = [&](uint32_t, uint32_t w, uint32_t h) { sizeW = w; sizeH = h; };

    CHECK(HE::impl::window::open(c, "Tools", 400, 300) == 7);
    CHECK(openedTitle == "Tools");
    CHECK(openedW == 400u);
    CHECK(openedH == 300u);
    // A window of no size is a window nobody finds again — clamped, not
    // refused: the graph asked for a window.
    CHECK(HE::impl::window::open(c, "T", 0, -5) == 7);
    CHECK(openedW == 640u);
    CHECK(openedH == 480u);

    HE::impl::window::close(c, 7);
    CHECK(closed == 7);
    // 0 is the MAIN window, and closing that is app.quit — a different thing
    // with a different name. It must not reach the callback.
    closed = -1;
    HE::impl::window::close(c, 0);
    CHECK(closed == -1);

    HE::impl::window::setTitle(c, 7, "Palette");
    CHECK(titleOf == "Palette");
    HE::impl::window::setSize(c, 7, 800, 600);
    CHECK(sizeW == 800u);
    CHECK(sizeH == 600u);
    sizeW = sizeH = 0;
    HE::impl::window::setSize(c, 7, 0, 600);
    CHECK(sizeW == 0u);   // refused

    // Window 0 falls through to the main-window rows, so a graph that says
    // window.setTitle(0, …) lands where it expects.
    std::string mainTitle;
    c.setWindowTitle = [&](const std::string& t) { mainTitle = t; };
    HE::impl::window::setTitle(c, 0, "Main");
    CHECK(mainTitle == "Main");
}

// MUTATION: in EngineApi.cpp's self-default post-pass, delete the two lines that
// build `withSelf` and return `inner(c, a)` unchanged instead — the jump is then
// asked of the world root, the character never leaves the floor, and the row
// answers false.
TEST_CASE("EngineApi: an empty Entity means the object that made the call")
{
    HorizonWorld world;
    addPhysicsFloor(world);
    const auto character = addCharacter(world, { 0.0f, 4.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    for (int i = 0; i < 120; ++i) phys.step(world, 1.0f / 60.0f);   // land and settle

    // One instance owning the character: what a PlayerCharacter class IS at run
    // time. The graph itself is empty because nothing here runs graph code — the
    // rows are called directly, exactly as the interpreter calls them.
    HorizonCode::Runtime rt;
    const HorizonCode::InstanceId inst = rt.add(HorizonCode::Graph{});
    rt.setOwnedEntity(inst, static_cast<uint32_t>(character));

    Ctx c{ &world, &phys, nullptr };
    c.runtime = &rt;
    c.self    = inst;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto none = Value::ofInt(0);   // the pin an author never wired

    REQUIRE(world.registry().get<CharacterControllerComponent>(character).isGrounded);
    const float restY = world.registry().get<TransformComponent>(character).position.y;
    CHECK(call("Gameplay.Movement.ground", { none })[0].b);

    CHECK(call("Gameplay.Locomotion.jump", { none })[0].b);
    for (int i = 0; i < 15; ++i) phys.step(world, 1.0f / 60.0f);
    CHECK(world.registry().get<TransformComponent>(character).position.y > restY + 0.3f);

    // Readers answer about the same character, so a graph can ask how fast IT is
    // going without naming itself either.
    CHECK(call("Gameplay.Movement.verticalSpeed", { none })[0].f > 0.5f);

    // An explicitly wired entity is untouched by any of this: the pin still wins
    // over the caller, which is the half that would make the change a regression
    // if it broke.
    const auto other = addCharacter(world, { 6.0f, 4.0f, 0.0f });
    CHECK(call("World.Transform.position", { Value::ofInt(static_cast<int>(other)) })[0].v3.x
          == doctest::Approx(6.0f));
}

TEST_CASE("EngineApi: the ground rows tell a character's floor and what it carries it with, in Lua too")
{
    HorizonWorld world;
    const auto deck = world.createEntity("Deck");
    TransformComponent t; t.position = { 0.0f, -0.5f, 0.0f };
    world.registry().emplace<TransformComponent>(deck, t);
    RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic; rb.collisionLayer = 4;
    world.registry().emplace<RigidBodyComponent>(deck, rb);
    ColliderComponent col; col.halfExtents = { 20.0f, 0.5f, 20.0f }; col.surface = "Wood";
    world.registry().emplace<ColliderComponent>(deck, col);
    const auto figure = addCharacter(world, { 0.0f, 1.5f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);
    phys.setVelocity(static_cast<uint32_t>(deck), { 2.0f, 0.0f, 0.0f });
    Ctx c{ &world, &phys, nullptr };
    auto call = [&](const char* id) {
        return HE::impl::find(id)->invoke(c, { Value::ofInt(static_cast<int>(figure)) }); };

    CHECK_FALSE(call("Gameplay.Movement.ground")[0].b);   // not landed yet
    for (int i = 0; i < 60; ++i) phys.step(world, 1.0f / 60.0f);

    const HE::impl::ApiFn* row = HE::impl::find("Gameplay.Movement.ground");
    REQUIRE(row->results.size() == 7);
    CHECK(std::string(row->results[1].handle) == "Entity");
    CHECK_FALSE(row->isExec);
    const auto g = call("Gameplay.Movement.ground");
    REQUIRE(g.size() == 7);
    CHECK(g[0].b);
    CHECK(g[1].i == static_cast<int>(deck));
    CHECK(g[2].v3.y == doctest::Approx(0.0f).epsilon(0.01));
    CHECK(g[3].v3.y == doctest::Approx(1.0f));
    CHECK(g[4].f == 0.0f);
    CHECK(g[5].i == 4);
    CHECK(g[6].s == "Wood");
    CHECK(call("Gameplay.Movement.groundVelocity")[0].v3.x == doctest::Approx(2.0f));

    // Lua gets the row's seven values, not a RaycastHit table.
    ScriptContext ctx(world);
    ctx.setPhysicsWorld(&phys);
    const std::string script =
        "local m = Engine.Entity.new(" + std::to_string(static_cast<uint32_t>(figure)) + "):movement()\n"
        "local hit, on, at, up, dist, layer, surface = m:ground()\n"
        "_G._hit = hit and 1 or 0; _G._on = on.id; _G._up = up.y; _G._layer = layer\n"
        "_G._wood = surface == 'Wood' and 1 or 0\n"
        "_G._drift = m:groundVelocity().x\n";
    const bool ran = ctx.engine().exec(script.c_str());
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_hit") == 1.0);
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_on")) == static_cast<uint32_t>(deck));
    CHECK(ctx.engine().getGlobalNumber("_up") == doctest::Approx(1.0));
    CHECK(ctx.engine().getGlobalNumber("_layer") == 4.0);
    CHECK(ctx.engine().getGlobalNumber("_wood") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_drift") == doctest::Approx(2.0));
}

// The two halves of the same guarantee: without a caller nothing is invented,
// and the rows that must not self-resolve do not.
TEST_CASE("EngineApi: the Entity self-default is off where it would lie")
{
    HorizonWorld world;
    const auto e = world.createEntity("Crate");
    world.registry().emplace<TransformComponent>(e, TransformComponent{});

    // No runtime, no caller — a Lua or Python script, or an unbound class.
    Ctx c{ &world, nullptr, nullptr };
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };

    // Nothing is substituted, so the row behaves exactly as it did before: the
    // world root has no transform, so this reads as the neutral answer.
    CHECK(call("World.Transform.position", { Value::ofInt(0) })[0].f == doctest::Approx(0.0f));

    // Entity Exists must answer about the entity it was ASKED about. 0 is what
    // Find By Name returns when it finds nothing, and the root — always valid —
    // is what it used to be checked against, so the miss read as a hit.
    CHECK_FALSE(call("World.Entity.isValid", { Value::ofInt(0) })[0].b);
    CHECK(call("World.Entity.isValid", { Value::ofInt(static_cast<int>(e)) })[0].b);

    // Destroy Self stays something an author has to mean.
    CHECK_FALSE(HE::impl::find("World.Entity.destroy")->params[0].selfDefault);
    CHECK_FALSE(HE::impl::find("World.Entity.isValid")->params[0].selfDefault);
}

// The convention is only worth anything if it holds everywhere without being
// remembered per row — so it is asserted over the whole table, not over a list.
TEST_CASE("EngineApi: every row that acts on an entity carries the self-default")
{
    // The second family that has it: every UI.Widget row that leads with the
    // Widget (owner, backlog A item 4), where the empty pin means the widget
    // whose graph is calling — Show, Hide and Destroy included.
    size_t flagged = 0, widgets = 0;
    for (const HE::impl::ApiFn& fn : HE::impl::registry())
    {
        const bool leads = !fn.params.empty() && std::strcmp(fn.params[0].name, "entity") == 0;
        const bool excluded = std::strcmp(fn.id, "World.Entity.isValid")  == 0 ||
                              std::strcmp(fn.id, "World.Entity.destroy") == 0;
        const bool widgetRow = std::strncmp(fn.id, "UI.Widget.", 10) == 0 && !fn.params.empty() &&
                               fn.params[0].handle && std::strcmp(fn.params[0].handle, "Widget") == 0;
        if (leads && !excluded)
        {
            CHECK_MESSAGE(fn.params[0].selfDefault,
                          std::string("row without the self-default: ").append(fn.id).c_str());
            ++flagged;
        }
        if (widgetRow)
        {
            REQUIRE(!fn.params.empty());
            CHECK_MESSAGE(std::strcmp(fn.params[0].name, "widget") == 0,
                          std::string("widget row not leading with widget: ").append(fn.id).c_str());
            CHECK_MESSAGE(fn.params[0].selfDefault,
                          std::string("widget row without the self-default: ").append(fn.id).c_str());
            ++widgets;
        }
        // Never on anything else — not on a later parameter, not on a row whose
        // first argument happens to be an int meaning something quite different
        // (another widget, a zone handle, a parent).
        const bool firstMayHaveIt = (leads && !excluded) || widgetRow;
        for (size_t i = 0; i < fn.params.size(); ++i)
            if (i > 0 || !firstMayHaveIt)
                CHECK_MESSAGE(!fn.params[i].selfDefault,
                              std::string("unexpected self-default on ").append(fn.id).c_str());
    }
    CHECK(flagged > 40);   // it is a convention, not a handful of exceptions
    CHECK(widgets > 25);   // every Widget row, not a handful
    CHECK(HE::impl::find("UI.Widget.destroy")->params[0].selfDefault);
    CHECK_FALSE(HE::impl::find("UI.Widget.ofScript")->params[0].selfDefault);   // an object, not a Widget
}

// Would have been green before the change only in the sense that the rows did
// not exist to crash: this is the null-Ctx tolerance every group in this file is
// held to, extended to the two new ones.
TEST_CASE("EngineApi: nav and jump rows are safe with no world and no physics")
{
    Ctx c{};   // nothing wired up at all
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const auto id = Value::ofInt(1);

    CHECK_FALSE(call("Gameplay.Locomotion.jump",     { id })[0].b);
    CHECK_FALSE(call("Gameplay.Locomotion.jump",     { id, Value::ofFloat(5.0f) })[0].b);
    CHECK_FALSE(call("Gameplay.Navigation.moveTo", { id, Value::ofVec3({ 0.0f, 0.0f, 0.0f }) })[0].b);
    CHECK_FALSE(call("Gameplay.Navigation.isMoving", { id })[0].b);
    CHECK_FALSE(call("Gameplay.Navigation.hasPath",  { id })[0].b);
    CHECK(call("Gameplay.Navigation.remainingDistance", { id })[0].f == doctest::Approx(-1.0f));
    call("Gameplay.Navigation.stop",     { id });                        // must not crash
    call("Gameplay.Navigation.setSpeed", { id, Value::ofFloat(2.0f) });  // must not crash
}

// ═══ Content: residency, and the pointer that is never handed over ════════════

namespace {

// A content root with two real .hasset files on disk, so load() has something to
// read and the SECOND load has something to move (the trap this whole group is
// shaped around).
struct ContentTestRig
{
    std::filesystem::path root;
    ContentManager        cm;

    ContentTestRig()
        : root(std::filesystem::temp_directory_path() / "he_api_content_test" / "Content")
    {
        std::error_code ec;
        std::filesystem::remove_all(root.parent_path(), ec);
        std::filesystem::create_directories(root);
        cm.setContentRoot(root.string());

        writeTexture("Rock.hasset", "Rock");
        writeTexture("Moss.hasset", "Moss");
        StaticMeshAsset mesh;
        mesh.type = HE::AssetType::StaticMesh;
        mesh.name = "Cube"; mesh.path = "Cube.hasset";
        mesh.vertices = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
        mesh.indices  = { 0, 1, 2 };
        cm.saveAsset(mesh);
        // saveAsset registers what it writes; unload everything again so each
        // test starts from "on disk, not resident".
        for (const HE::UUID id : cm.enumerateIds()) cm.unloadAsset(id);
    }
    ~ContentTestRig()
    {
        std::error_code ec;
        std::filesystem::remove_all(root.parent_path(), ec);
    }

    void writeTexture(const std::string& path, const std::string& name)
    {
        TextureAsset t;
        t.type = HE::AssetType::Texture;
        t.name = name; t.path = path;
        t.width = 1; t.height = 1; t.channels = 4;
        t.data = { 255, 255, 255, 255 };
        cm.saveAsset(t);
    }
};

} // namespace

TEST_CASE("Content: load, type, unload — by path and by id")
{
    ContentTestRig rig;
    Ctx c{};
    c.content = &rig.cm;

    CHECK_FALSE(HE::impl::content::isLoaded(c, "Rock.hasset"));
    // typeName must not become a load: asking what something is is a question.
    CHECK(HE::impl::content::typeName(c, "Rock.hasset").empty());
    CHECK_FALSE(HE::impl::content::isLoaded(c, "Rock.hasset"));
    // …and neither must unload.
    CHECK_FALSE(HE::impl::content::unload(c, "Rock.hasset"));
    CHECK_FALSE(HE::impl::content::isLoaded(c, "Rock.hasset"));

    REQUIRE(HE::impl::content::load(c, "Rock.hasset"));
    CHECK(HE::impl::content::isLoaded(c, "Rock.hasset"));
    CHECK(HE::impl::content::typeName(c, "Rock.hasset") == "Texture");
    CHECK(HE::impl::content::typeName(c, "Cube.hasset").empty());   // not loaded yet
    REQUIRE(HE::impl::content::load(c, "Cube.hasset"));
    CHECK(HE::impl::content::typeName(c, "Cube.hasset") == "StaticMesh");

    CHECK(HE::impl::content::unload(c, "Rock.hasset"));
    CHECK_FALSE(HE::impl::content::isLoaded(c, "Rock.hasset"));
    CHECK_FALSE(HE::impl::content::unload(c, "Rock.hasset"));   // gone already

    // The id-keyed twins answer the same questions about the same asset.
    const HE::UUID id = HE::impl::content::loadId(c, "Rock.hasset");
    REQUIRE(id != HE::UUID{});
    CHECK(HE::impl::content::isLoadedId(c, id));
    CHECK(HE::impl::content::typeNameId(c, id) == "Texture");
    CHECK(HE::impl::content::unloadId(c, id));
    CHECK_FALSE(HE::impl::content::isLoadedId(c, id));
}

// The lifetime lesson, as an assertion: an id keeps answering across the loads
// that would have invalidated any pointer the manager handed out. This is the
// reason nothing in the content group returns one.
TEST_CASE("Content: an id survives the loads that move the asset pool")
{
    ContentTestRig rig;
    Ctx c{};
    c.content = &rig.cm;

    const HE::UUID rock = HE::impl::content::loadId(c, "Rock.hasset");
    REQUIRE(rock != HE::UUID{});
    // A pointer taken here would be dangling three lines down. Take the values
    // instead and compare them afterwards.
    const std::string typeBefore = HE::impl::content::typeNameId(c, rock);

    REQUIRE(HE::impl::content::loadId(c, "Moss.hasset") != HE::UUID{});
    REQUIRE(HE::impl::content::loadId(c, "Cube.hasset") != HE::UUID{});

    CHECK(HE::impl::content::isLoadedId(c, rock));
    CHECK(HE::impl::content::typeNameId(c, rock) == typeBefore);
    CHECK(typeBefore == "Texture");
    // Unloading a DIFFERENT asset swap-and-pops the pool; the id still holds.
    CHECK(HE::impl::content::unloadId(c, HE::impl::content::loadId(c, "Moss.hasset")));
    CHECK(HE::impl::content::isLoadedId(c, rock));
    CHECK(HE::impl::content::typeNameId(c, rock) == "Texture");
}

TEST_CASE("Content: no manager, unknown path and a zero id are states, not crashes")
{
    Ctx none{};   // no ContentManager at all
    CHECK_FALSE(HE::impl::content::load(none, "Rock.hasset"));
    CHECK_FALSE(HE::impl::content::unload(none, "Rock.hasset"));
    CHECK_FALSE(HE::impl::content::isLoaded(none, "Rock.hasset"));
    CHECK(HE::impl::content::typeName(none, "Rock.hasset").empty());
    CHECK(HE::impl::content::loadId(none, "Rock.hasset") == HE::UUID{});
    CHECK_FALSE(HE::impl::content::unloadId(none, HE::UUID{ 1, 2 }));
    CHECK_FALSE(HE::impl::content::isLoadedId(none, HE::UUID{ 1, 2 }));
    CHECK(HE::impl::content::typeNameId(none, HE::UUID{ 1, 2 }).empty());

    ContentTestRig rig;
    Ctx c{};
    c.content = &rig.cm;
    CHECK_FALSE(HE::impl::content::load(c, "NoSuchThing.hasset"));
    CHECK_FALSE(HE::impl::content::load(c, ""));
    CHECK_FALSE(HE::impl::content::isLoaded(c, ""));
    CHECK_FALSE(HE::impl::content::unloadId(c, HE::UUID{}));
    CHECK_FALSE(HE::impl::content::isLoadedId(c, HE::UUID{}));
    CHECK(HE::impl::content::typeNameId(c, HE::UUID{}).empty());
    // An id from nowhere is unknown, not a lookup into whatever sits in a slot.
    CHECK_FALSE(HE::impl::content::isLoadedId(c, HE::UUID{ 0xDEAD, 0xBEEF }));
    CHECK(HE::impl::content::typeNameId(c, HE::UUID{ 0xDEAD, 0xBEEF }).empty());
}

// The path-keyed four are the registry rows — what HorizonCode, Lua and Python
// actually call, since none of them has a UUID to hold.
TEST_CASE("Content: the registry rows are the path-keyed four")
{
    ContentTestRig rig;
    Ctx c{};
    c.content = &rig.cm;
    auto call = [&](const char* id, std::vector<Value> a){ return HE::impl::find(id)->invoke(c, a); };
    const Value rock = Value::ofString("Rock.hasset");
    using Engine::Content::Assets::AssetType;

    CHECK_FALSE(call("Content.Assets.isLoaded", { rock })[0].b);
    CHECK(call("Content.Assets.load",     { rock })[0].s == "Rock.hasset");   // the asset, by its path
    CHECK(call("Content.Assets.isLoaded", { rock })[0].b);
    CHECK(call("Content.Assets.type", { rock })[0].i == static_cast<int>(AssetType::Texture));
    CHECK(call("Content.Assets.unload",   { rock })[0].b);
    CHECK_FALSE(call("Content.Assets.isLoaded", { rock })[0].b);

    // C++: the same through an Asset<> handle and its members.
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Content::AnyAsset a = Engine::Content::Assets::load("Rock.hasset");
        REQUIRE(a.isValid());
        CHECK(a.isLoaded());
        CHECK(a.type() == AssetType::Texture);
        CHECK(Engine::Content::Assets::unload(a));
        CHECK_FALSE(Engine::Content::Assets::load("Nothing/Here.hasset").isValid());
    }

    Ctx empty{};
    auto neutral = [&](const char* id, std::vector<Value> a)
    { return HE::impl::find(id)->invoke(empty, a); };
    CHECK(neutral("Content.Assets.load",     { rock })[0].s.empty());
    CHECK_FALSE(neutral("Content.Assets.unload",   { rock })[0].b);
    CHECK_FALSE(neutral("Content.Assets.isLoaded", { rock })[0].b);
    CHECK(neutral("Content.Assets.type", { rock })[0].i == static_cast<int>(AssetType::Unknown));
}

TEST_CASE("Content: AssetType is HE::AssetType entry for entry, Level where the engine says Scene")
{
    using Engine::Content::Assets::AssetType;
    for (uint32_t i = 0; i <= static_cast<uint32_t>(HE::AssetType::CameraShake); ++i)
    {
        std::string engineName = HE::assetTypeName(static_cast<HE::AssetType>(i));
        if (engineName.empty()) engineName = "Unknown";   // the engine spells Unknown ""
        CAPTURE(engineName);
        CHECK(Engine::enumName(static_cast<AssetType>(i)) == (engineName == "Scene" ? "Level" : engineName));
    }
    CHECK(enumDesc(AssetType{}).entries.size() == static_cast<size_t>(HE::AssetType::CameraShake) + 1);
}

TEST_CASE("Physics: the joint rows carry every field the five types read")
{
    using HE::impl::find;

    // Between them the five joint types read all of these — Fixed none, Point
    // and Hinge the pivot, Slider the axis, Distance both anchors.
    const auto* add = find("Physics.Joint.add");
    REQUIRE(add != nullptr);
    CHECK(add->isExec);
    REQUIRE(add->params.size() == 8);
    CHECK(add->params[0].name == std::string("entityA"));
    CHECK(add->params[1].name == std::string("entityB"));
    CHECK(add->params[2].name == std::string("type"));
    CHECK(add->params[2].type == P::Enum);           // Engine::Physics::JointType
    CHECK(add->params[3].type == P::Vec3);
    CHECK(add->params[6].name == std::string("minLimit"));
    REQUIRE(add->results.size() == 1);
    CHECK(add->results[0].type == P::Bool);

    for (const char* id : { "Physics.Joint.remove", "Physics.Joint.setMotor", "Physics.Joint.setBreakForce",
                            "Physics.Joint.setCollideConnected" })
    {
        INFO("row: " << id);
        const auto* row = find(id);
        REQUIRE(row != nullptr);
        CHECK(row->isExec);
        CHECK(row->params[0].name == std::string("entity"));
    }
    CHECK_FALSE(find("Physics.Joint.has")->isExec);
    // Polling became the event OnJointBroken.
    CHECK(find("physics.pollJointBroken") == nullptr);
    CHECK(HorizonCode::findEngineEvent("OnJointBroken") != nullptr);
}

TEST_CASE("Physics: the joint rows are neutral without a PhysicsWorld")
{
    Ctx c{};   // no world, no physics
    Engine::detail::CallerScope scope(c);

    using Engine::Physics::JointType;
    CHECK_FALSE(Engine::Physics::Joint::add(Engine::Entity(1), Engine::Entity(2), JointType::Hinge, glm::vec3(0.0f),
                                            glm::vec3(0.0f), glm::vec3(0, 1, 0), 0.0f, 0.0f));
    CHECK_FALSE(Engine::Physics::Joint::remove(Engine::Entity(1)));
    CHECK_FALSE(Engine::Physics::Joint::has(Engine::Entity(1)));
    CHECK_FALSE(Engine::Physics::Joint::setMotor(Engine::Entity(1), 1.0f, 100.0f));

    // And through the thunk, which is the path a graph actually takes.
    auto out = HE::impl::find("Physics.Joint.add")->invoke(c,
        { Value::ofInt(1), Value::ofInt(2), Value::ofInt(2),
          Value::ofVec3(glm::vec3(0.0f)), Value::ofVec3(glm::vec3(0.0f)),
          Value::ofVec3(glm::vec3(0, 1, 0)), Value::ofFloat(0.0f), Value::ofFloat(0.0f) });
    REQUIRE(out.size() == 1);
    CHECK_FALSE(out[0].b);
}

// A fresh Play Sound node played at volume 0 and pitch 0: an unwired Float pin
// starts at its type's zero unless the row says otherwise (ApiParam::def).
TEST_CASE("Engine API: audio rows give volume and pitch a default of 1, everything else stays 0")
{
    auto def = [](const char* row, const char* param) {
        const HE::impl::ApiFn* fn = HE::impl::find(row);
        REQUIRE(fn != nullptr);
        for (const auto& p : fn->params)
            if (std::string(p.name) == param) return p.def;
        FAIL("no parameter " << param << " on " << row);
        return -1.0f;
    };
    CHECK(def("Audio.Playback.play", "volume") == 1.0f);
    CHECK(def("Audio.Playback.play", "pitch") == 1.0f);
    CHECK(def("Audio.Playback.playAt", "maxDistance") == 20.0f);
    CHECK(def("Audio.Playback.Sound.setPitch", "pitch") == 1.0f);
    CHECK(def("Audio.Playback.playLayers", "volume") == 1.0f);
    CHECK(def("Audio.Playback.Sound.fadeTo", "volume") == 1.0f);
    CHECK(def("Audio.Playback.Sound.fadeTo", "seconds") == 1.0f);
    CHECK(def("Audio.Playback.Sound.fadeOut", "seconds") == 1.0f);   // 0 is a hard stop
    CHECK(def("Audio.Playback.Sound.setLowPass", "hz") == 800.0f);
    CHECK(def("Audio.Mixer.setLowPass", "hz") == 800.0f);
    CHECK(def("Gameplay.Locomotion.look", "pitchDegrees") == 0.0f);   // a camera pitch, not a sound's
}
