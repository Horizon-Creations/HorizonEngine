#include "doctest.h"
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/CameraRigController.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/CameraShake.h>
#include <HorizonScene/EngineApi.h>   // the script rows, exercised as scripts reach them
#include <HorizonScene/EntityActive.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/RenderWorld.h>
#include <Engine/Context.h>
#include <Engine/Rendering/Camera.h>
#include <Application/Input.h>
#include <ContentManager/ContentManager.h>   // the CameraShake asset round trip
#include <ContentManager/Assets.h>
#include "AssetStubWriter.h"                 // …and what the Content Browser makes
#include <filesystem>

// ─── Helpers ──────────────────────────────────────────────────────────────────

namespace {

struct Rig {
    HorizonWorld world;
    Entity target = entt::null;
    Entity camera = entt::null;

    CameraRigComponent& rig()      { return world.registry().get<CameraRigComponent>(camera); }
    TransformComponent& camXform() { return world.registry().get<TransformComponent>(camera); }
    TransformComponent& tgtXform() { return world.registry().get<TransformComponent>(target); }

    // The context a script call arrives with. Going through HE::impl rather than
    // straight at the component is deliberate for a handful of cases below: the
    // registry rows are what Lua, Python and HorizonCode actually reach, and
    // glue that nothing exercises is glue that rots. It lives here rather than
    // in a helper because impl::Ctx is taken by non-const reference.
    HE::impl::Ctx ctx;
    HE::impl::Ctx& api() { ctx.world = &world; return ctx; }
};

// A target at the origin and a rig camera pointed straight ahead. pitch is zeroed
// (the component defaults to a slight downward tilt) so the expected positions
// below are plain axis arithmetic rather than trigonometry.
std::unique_ptr<Rig> makeRig(CameraRigComponent::Mode mode = CameraRigComponent::Mode::ThirdPerson)
{
    auto r = std::make_unique<Rig>();

    r->target = r->world.createEntity("Target");
    r->world.addComponent(r->target, TransformComponent{});

    r->camera = r->world.createEntity("Camera");
    r->world.addComponent(r->camera, TransformComponent{});
    CameraComponent cam; cam.isMain = true;
    r->world.addComponent(r->camera, cam);

    CameraRigComponent rig;
    rig.mode   = mode;
    rig.target = r->world.entityId(r->target);
    rig.yaw    = 0.0f;
    rig.pitch  = 0.0f;
    r->world.addComponent(r->camera, rig);

    return r;
}

constexpr MouseFrame kNoMouse{};

} // namespace

// ─── Placement ────────────────────────────────────────────────────────────────

TEST_CASE("CameraRig: third person puts the camera on a boom behind the pivot")
{
    auto r = makeRig(CameraRigComponent::Mode::ThirdPerson);
    r->rig().pivotOffset = { 0.0f, 1.6f, 0.0f };
    r->rig().armOffset   = { 0.4f, 0.0f, 0.0f };
    r->rig().armLength   = 4.0f;

    const auto f = HE::CameraRigController::update(r->world, kNoMouse);
    REQUIRE(f.driven);

    // Looking down -Z, so the boom trails on +Z.
    CHECK(r->camXform().position.x == doctest::Approx(0.4f));
    CHECK(r->camXform().position.y == doctest::Approx(1.6f));
    CHECK(r->camXform().position.z == doctest::Approx(4.0f));
}

TEST_CASE("CameraRig: first person puts the camera at the pivot")
{
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    r->rig().pivotOffset = { 0.0f, 1.7f, 0.0f };
    // Arm settings must be ignored in first person, not merely defaulted away.
    r->rig().armOffset = { 5.0f, 5.0f, 5.0f };
    r->rig().armLength = 9.0f;

    HE::CameraRigController::update(r->world, kNoMouse);

    CHECK(r->camXform().position.x == doctest::Approx(0.0f));
    CHECK(r->camXform().position.y == doctest::Approx(1.7f));
    CHECK(r->camXform().position.z == doctest::Approx(0.0f));
}

TEST_CASE("CameraRig: the camera follows the target when it moves")
{
    auto r = makeRig();
    r->rig().armLength   = 4.0f;
    r->rig().armOffset   = {};
    r->rig().pivotOffset = {};

    r->tgtXform().position = { 10.0f, 0.0f, -5.0f };
    HE::CameraRigController::update(r->world, kNoMouse);

    CHECK(r->camXform().position.x == doctest::Approx(10.0f));
    CHECK(r->camXform().position.z == doctest::Approx(-1.0f));
}

// ─── Look ─────────────────────────────────────────────────────────────────────

TEST_CASE("CameraRig: mouse motion turns the rig and the pitch clamps")
{
    auto r = makeRig();
    r->rig().sensitivity = 0.1f;

    MouseFrame m; m.dx = 10.0f; m.dy = 0.0f;
    HE::CameraRigController::update(r->world, m);
    CHECK(r->rig().yaw == doctest::Approx(-1.0f));

    // Far past the limit in one frame — a fast flick must clamp, not wrap.
    MouseFrame down; down.dy = 10000.0f;
    HE::CameraRigController::update(r->world, down);
    CHECK(r->rig().pitch == doctest::Approx(r->rig().pitchMin));

    MouseFrame up; up.dy = -10000.0f;
    HE::CameraRigController::update(r->world, up);
    CHECK(r->rig().pitch == doctest::Approx(r->rig().pitchMax));
}

TEST_CASE("CameraRig: stick look is a rate — dt-scaled, unlike the mouse")
{
    auto r = makeRig();
    r->rig().stickSensitivity = 90.0f;   // quarter turn per second at full tilt

    HE::CameraLookInput look;
    look.stickX = 1.0f;
    look.dt     = 0.5f;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().yaw == doctest::Approx(-45.0f)); // 90°/s * 0.5s, mouse sign convention

    // Same deflection, half the dt → half the turn. THE property that
    // separates a rate from a displacement.
    auto r2 = makeRig();
    r2->rig().stickSensitivity = 90.0f;
    look.dt = 0.25f;
    HE::CameraRigController::update(r2->world, look);
    CHECK(r2->rig().yaw == doctest::Approx(-22.5f));
}

TEST_CASE("CameraRig: stick pitch follows mouse convention and invert flips it")
{
    auto r = makeRig();
    r->rig().stickSensitivity = 90.0f;
    r->rig().pitch = 0.0f;

    HE::CameraLookInput look;
    look.stickY = 1.0f;   // SDL: stick pushed DOWN
    look.dt     = 0.1f;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().pitch == doctest::Approx(-9.0f)); // looks down, like mouse dy+

    r->rig().pitch = 0.0f;
    r->rig().stickInvertY = true;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().pitch == doctest::Approx(9.0f));
}

TEST_CASE("CameraRig: the player's stick settings sit on top of the rig's")
{
    // Process-wide store: start clean and leave clean, or a later case turns at
    // somebody else's speed.
    HE::impl::settings::resetToDefaults();

    auto r = makeRig();
    r->rig().stickSensitivity = 90.0f;
    HE::CameraLookInput look;
    look.stickX = 1.0f;
    look.stickY = 1.0f;
    look.dt     = 0.1f;

    // A SCALE on the rig's own speed, through the row a settings menu calls.
    const HE::impl::ApiFn* scale = HE::impl::find("Settings.Controls.setStickLookSensitivity");
    REQUIRE(scale != nullptr);
    scale->invoke(r->api(), { HorizonCode::Value::ofFloat(2.0f) });
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().yaw   == doctest::Approx(-18.0f));   // 90°/s × 2 × 0.1 s
    CHECK(r->rig().pitch == doctest::Approx(-18.0f));
    CHECK(r->rig().stickSensitivity == doctest::Approx(90.0f));   // the design untouched

    // Invert REPLACES the rig's choice once made — both ways.
    r->rig().yaw = r->rig().pitch = 0.0f;
    HE::impl::camera::setStickInvertY(true);
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().pitch == doctest::Approx(18.0f));

    r->rig().pitch = 0.0f;
    r->rig().stickInvertY = true;            // the project inverts…
    HE::impl::camera::setStickInvertY(false); // …the player does not
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().pitch == doctest::Approx(-18.0f));

    // The mouse is not the stick's business.
    r->rig().yaw = 0.0f;
    r->rig().sensitivity = 0.1f;
    HE::CameraLookInput mouse;
    mouse.mouse.dx = 10.0f;
    HE::CameraRigController::update(r->world, mouse);
    CHECK(r->rig().yaw == doctest::Approx(-1.0f));

    // The mouse has its own two settings: a scale on the rig's mouse sensitivity, and invert.
    const HE::impl::ApiFn* mouseScale = HE::impl::find("Settings.Controls.setMouseLookSensitivity");
    REQUIRE(mouseScale != nullptr);
    mouseScale->invoke(r->api(), { HorizonCode::Value::ofFloat(3.0f) });
    HE::impl::settings::setMouseInvertY(true);
    r->rig().yaw = r->rig().pitch = 0.0f;
    mouse.mouse.dy = 10.0f;
    HE::CameraRigController::update(r->world, mouse);
    CHECK(r->rig().yaw   == doctest::Approx(-3.0f));
    CHECK(r->rig().pitch == doctest::Approx(3.0f));
    mouse.mouse.dy = 0.0f;

    // Reset: back to the rig's own speed and invert.
    HE::impl::settings::resetToDefaults();
    r->rig().yaw = r->rig().pitch = 0.0f;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().yaw   == doctest::Approx(-9.0f));
    CHECK(r->rig().pitch == doctest::Approx(9.0f));    // the rig's stickInvertY again
}

TEST_CASE("CameraRig: mouse and stick combine in one update")
{
    auto r = makeRig();
    r->rig().sensitivity      = 0.1f;
    r->rig().stickSensitivity = 90.0f;

    HE::CameraLookInput look;
    look.mouse.dx = 10.0f;   // -1° via mouse
    look.stickX   = 1.0f;    // -9° via stick
    look.dt       = 0.1f;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->rig().yaw == doctest::Approx(-10.0f));
}

TEST_CASE("CameraRig: yaw stays in (-180, 180] instead of winding up")
{
    auto r = makeRig();
    r->rig().sensitivity = 1.0f;

    MouseFrame m; m.dx = -100.0f;   // +100 degrees per call
    for (int i = 0; i < 20; ++i)
        HE::CameraRigController::update(r->world, m);

    CHECK(r->rig().yaw <= 180.0f);
    CHECK(r->rig().yaw >  -180.0f);
}

// ─── Rotation coupling ────────────────────────────────────────────────────────

TEST_CASE("CameraRig: Free leaves the target's rotation alone")
{
    auto r = makeRig();
    r->rig().targetYaw = CameraRigComponent::TargetYaw::Free;
    r->tgtXform().rotation = { 0.0f, 33.0f, 0.0f };

    MouseFrame m; m.dx = 100.0f;
    HE::CameraRigController::update(r->world, m);

    CHECK(r->tgtXform().rotation.y == doctest::Approx(33.0f));
}

TEST_CASE("CameraRig: Follow turns the target with the camera")
{
    auto r = makeRig();
    r->rig().targetYaw   = CameraRigComponent::TargetYaw::Follow;
    r->rig().sensitivity = 0.5f;

    MouseFrame m; m.dx = -60.0f;   // +30 degrees
    HE::CameraRigController::update(r->world, m);

    CHECK(r->rig().yaw             == doctest::Approx(30.0f));
    CHECK(r->tgtXform().rotation.y == doctest::Approx(30.0f));
}

TEST_CASE("CameraRig: Follow writes yaw only, never pitch or roll")
{
    // The target's pitch/roll must survive byte-for-byte. Re-expressing them
    // through a quaternion round trip would pick an equivalent-but-different
    // representation near ±90° and flip the character while the player looks up.
    auto r = makeRig();
    r->rig().targetYaw = CameraRigComponent::TargetYaw::Follow;
    r->tgtXform().rotation = { 87.5f, 0.0f, -12.25f };

    MouseFrame m; m.dy = -10000.0f;   // drive pitch hard into its limit
    HE::CameraRigController::update(r->world, m);

    CHECK(r->tgtXform().rotation.x == 87.5f);
    CHECK(r->tgtXform().rotation.z == -12.25f);
}

TEST_CASE("CameraRig: Follow Smoothed swings the target after the camera at its rate")
{
    auto r = makeRig();
    r->rig().targetYaw      = CameraRigComponent::TargetYaw::FollowSmoothed;
    r->rig().targetTurnRate = 90.0f;          // 9 degrees per 0.1 s frame
    r->rig().yaw            = 90.0f;
    r->tgtXform().rotation  = { 4.5f, 0.0f, -7.25f };

    // dt has to be real: the MouseFrame overload sets look.dt = 0, and a rate
    // times zero is a test that measures nothing.
    HE::CameraLookInput look; look.dt = 0.1f;
    HE::CameraRigController::update(r->world, look);
    CHECK(r->tgtXform().rotation.y == doctest::Approx(9.0f));

    // The camera's own yaw is the raw input and is never smoothed with it.
    CHECK(r->rig().yaw == doctest::Approx(90.0f));
    // One float, still: pitch and roll survive byte for byte.
    CHECK(r->tgtXform().rotation.x == 4.5f);
    CHECK(r->tgtXform().rotation.z == -7.25f);

    // It arrives exactly and stops there — a clamped step converges, where an
    // exponential approach would leave the body a fraction of a degree short
    // for good.
    for (int i = 0; i < 20; ++i) HE::CameraRigController::update(r->world, look);
    CHECK(r->tgtXform().rotation.y == doctest::Approx(90.0f));
}

TEST_CASE("CameraRig: Follow Smoothed crosses ±180 the short way")
{
    auto r = makeRig();
    r->rig().targetYaw      = CameraRigComponent::TargetYaw::FollowSmoothed;
    r->rig().targetTurnRate = 10.0f;          // 1 degree per frame: it cannot arrive
    r->rig().yaw            = -179.0f;
    r->tgtXform().rotation  = { 0.0f, 179.0f, 0.0f };

    HE::CameraLookInput look; look.dt = 0.1f;
    HE::CameraRigController::update(r->world, look);

    // Two degrees apart across the seam, not 358: it goes up past 180, not the
    // long way down through zero.
    CHECK(r->tgtXform().rotation.y == doctest::Approx(180.0f));
}

TEST_CASE("CameraRig: Follow Smoothed at a high rate is Follow")
{
    // The knob's own upper end: fast enough to cover any gap in one frame is
    // the hard coupling, which is what makes it a knob and not a mode switch.
    auto r = makeRig();
    r->rig().targetYaw      = CameraRigComponent::TargetYaw::FollowSmoothed;
    r->rig().targetTurnRate = 3600.0f;
    r->rig().yaw            = 30.0f;

    HE::CameraLookInput look; look.dt = 1.0f / 60.0f;
    HE::CameraRigController::update(r->world, look);

    CHECK(r->tgtXform().rotation.y == doctest::Approx(30.0f));
}

// ─── Target resolution ────────────────────────────────────────────────────────

TEST_CASE("CameraRig: an empty target id falls back to the possessed player")
{
    auto r = makeRig();
    r->rig().target = HE::UUID{};        // "follow whoever the player is"
    r->rig().armLength = 4.0f;
    r->rig().armOffset = {};
    r->rig().pivotOffset = {};
    r->tgtXform().position = { 0.0f, 0.0f, 7.0f };

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, r->target);
    REQUIRE(f.driven);
    CHECK(f.target == r->target);
    CHECK(r->camXform().position.z == doctest::Approx(11.0f));
}

TEST_CASE("CameraRig: no target means not driven, so the caller can fall back")
{
    auto r = makeRig();
    r->rig().target = HE::UUID{};

    const auto f = HE::CameraRigController::update(r->world, kNoMouse);  // no fallback
    CHECK_FALSE(f.driven);
    CHECK(f.camera == r->camera);
    CHECK((f.target == entt::null));
}

TEST_CASE("CameraRig: a scene without a rig camera is not driven")
{
    HorizonWorld world;
    Entity cam = world.createEntity("PlainCamera");
    world.addComponent(cam, TransformComponent{});
    world.addComponent(cam, CameraComponent{});

    const auto f = HE::CameraRigController::update(world, kNoMouse);
    CHECK_FALSE(f.driven);
    CHECK((f.camera == entt::null));
}

TEST_CASE("CameraRig: isMain decides between two rig cameras")
{
    auto r = makeRig();
    // The first-created camera is not main; this one is.
    Entity second = r->world.createEntity("SecondCamera");
    r->world.addComponent(second, TransformComponent{});
    CameraComponent cam; cam.isMain = true;
    r->world.addComponent(second, cam);
    r->world.addComponent(second, CameraRigComponent{});

    r->world.registry().get<CameraComponent>(r->camera).isMain = false;

    CHECK(HE::CameraRigController::findRigCamera(r->world.registry()) == second);
}

// ─── Parented cameras ─────────────────────────────────────────────────────────

TEST_CASE("CameraRig: a camera parented to its own target still lands in the right place")
{
    // This is the shape a PlayerCharacter class ships: the camera is a CHILD of
    // the character it follows. The rig computes a world pose and stores it in
    // the camera's PARENT space, so a non-identity parent has to be divided back
    // out — and here the parent is the very thing that moved.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;

    REQUIRE(r->world.reparentEntity(r->camera, r->target));
    r->tgtXform().position = { 10.0f, 0.0f, -5.0f };

    const auto f = HE::CameraRigController::update(r->world, kNoMouse);
    REQUIRE(f.driven);

    // What matters is where the camera ends up in the WORLD; the local transform
    // is just how it is stored.
    const glm::vec3 worldPos = glm::vec3(r->camXform().worldMatrix[3]);
    CHECK(worldPos.x == doctest::Approx(10.0f));
    CHECK(worldPos.z == doctest::Approx(-1.0f));   // 4 behind the target on +Z
}

TEST_CASE("CameraRig: a rotated parent does not drag the camera with it")
{
    // The failure this guards: forgetting the parent-space conversion puts the
    // world pose into a local slot, and the parent's rotation then applies on
    // top — the boom swings out by the character's yaw. With coupling on, the
    // parent's yaw IS the camera's yaw, so the error doubles the rotation.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;
    r->rig().targetYaw   = CameraRigComponent::TargetYaw::Follow;
    r->rig().sensitivity = 1.0f;

    REQUIRE(r->world.reparentEntity(r->camera, r->target));

    MouseFrame m; m.dx = -90.0f;             // yaw 90° — target follows
    HE::CameraRigController::update(r->world, m);

    REQUIRE(r->tgtXform().rotation.y == doctest::Approx(90.0f));
    // yaw 90° looks down -X, so the boom trails on +X, not on +Z.
    const glm::vec3 worldPos = glm::vec3(r->camXform().worldMatrix[3]);
    CHECK(worldPos.x == doctest::Approx(4.0f).epsilon(0.01));
    CHECK(worldPos.z == doctest::Approx(0.0f).epsilon(0.01));
}

// ─── Boom collision ───────────────────────────────────────────────────────────

namespace {

// A static box, for putting walls in a rig's way.
Entity addWall(HorizonWorld& world, glm::vec3 centre, glm::vec3 half, bool isTrigger = false)
{
    Entity e = world.createEntity("Wall");
    TransformComponent t; t.position = centre;
    world.addComponent(e, t);
    RigidBodyComponent rb; rb.type = RigidBodyType::Static;
    world.addComponent(e, rb);
    ColliderComponent col;
    col.shape       = ColliderShape::Box;
    col.halfExtents = half;
    col.isTrigger   = isTrigger;
    world.addComponent(e, col);
    return e;
}

} // namespace

TEST_CASE("CameraRig: the boom stops at a wall instead of going through it")
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 8.0f;
    r->rig().collisionRadius = 0.25f;

    // The boom trails on +Z; put a wall across it at z = 3.5.
    addWall(r->world, { 0.0f, 0.0f, 4.0f }, { 4.0f, 4.0f, 0.5f });

    PhysicsWorld phys;
    phys.initialize(r->world);

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, entt::null, &phys);
    REQUIRE(f.driven);
    CHECK(f.occluded);
    CHECK(r->camXform().position.z == doctest::Approx(3.5f - 0.25f).epsilon(0.05f));
}

TEST_CASE("CameraRig: no physics world means the boom keeps its full length")
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 8.0f;
    addWall(r->world, { 0.0f, 0.0f, 4.0f }, { 4.0f, 4.0f, 0.5f });

    const auto f = HE::CameraRigController::update(r->world, kNoMouse);   // physics = nullptr
    REQUIRE(f.driven);
    CHECK_FALSE(f.occluded);
    CHECK(r->camXform().position.z == doctest::Approx(8.0f));
}

TEST_CASE("CameraRig: collision off keeps the boom's full length")
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 8.0f;
    r->rig().collision   = false;
    addWall(r->world, { 0.0f, 0.0f, 4.0f }, { 4.0f, 4.0f, 0.5f });

    PhysicsWorld phys;
    phys.initialize(r->world);

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, entt::null, &phys);
    CHECK_FALSE(f.occluded);
    CHECK(r->camXform().position.z == doctest::Approx(8.0f));
}

TEST_CASE("CameraRig: the boom ignores the target's own collider")
{
    // Otherwise the very first sweep hits the character it is following and the
    // camera collapses into its head — and with the frozen kinematic proxy, it
    // would do that again whenever the player walks past their spawn point.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 6.0f;

    // Give the target a body sitting right where the sweep starts.
    RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic;
    r->world.addComponent(r->target, rb);
    ColliderComponent col;
    col.shape = ColliderShape::Capsule; col.radius = 0.35f; col.height = 1.8f;
    r->world.addComponent(r->target, col);

    PhysicsWorld phys;
    phys.initialize(r->world);

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, entt::null, &phys);
    REQUIRE(f.driven);
    CHECK_FALSE(f.occluded);
    CHECK(r->camXform().position.z == doctest::Approx(6.0f));
}

TEST_CASE("CameraRig: a trigger volume does not pull the camera in")
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 8.0f;
    addWall(r->world, { 0.0f, 0.0f, 4.0f }, { 4.0f, 4.0f, 0.5f }, /*isTrigger=*/true);

    PhysicsWorld phys;
    phys.initialize(r->world);

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, entt::null, &phys);
    CHECK_FALSE(f.occluded);
    CHECK(r->camXform().position.z == doctest::Approx(8.0f));
}

TEST_CASE("CameraRig: first person never sweeps")
{
    // The camera is at the pivot, so there is nothing to sweep — and a wall the
    // player is standing against must not shove the view somewhere else.
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    r->rig().pivotOffset = { 0.0f, 1.7f, 0.0f };
    addWall(r->world, { 0.0f, 0.0f, 0.0f }, { 4.0f, 4.0f, 4.0f });   // pivot is inside it

    PhysicsWorld phys;
    phys.initialize(r->world);

    const auto f = HE::CameraRigController::update(r->world, kNoMouse, entt::null, &phys);
    REQUIRE(f.driven);
    CHECK_FALSE(f.occluded);
    CHECK(r->camXform().position.y == doctest::Approx(1.7f));
}

// ─── First-person mesh hiding ─────────────────────────────────────────────────

TEST_CASE("CameraRig: first person hides the target mesh and gives it back")
{
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    MeshComponent mesh;                      // visible + castsShadow by default
    r->world.addComponent(r->target, mesh);

    HE::CameraRigController::update(r->world, kNoMouse);
    const auto& m = r->world.registry().get<MeshComponent>(r->target);
    CHECK_FALSE(m.visible);
    CHECK(m.castsShadow);                    // still casts a shadow, just not drawn

    // Switching to third person must give the mesh back — otherwise the player
    // is left invisible with nothing to point at.
    r->rig().mode = CameraRigComponent::Mode::ThirdPerson;
    HE::CameraRigController::update(r->world, kNoMouse);
    CHECK(m.visible);
}

TEST_CASE("CameraRig: retargeting in first person gives the old mesh back")
{
    // The rig remembers WHICH entity it hid, not merely that it hid something.
    // With a flag, retargeting would look like "already hiding" — the old target
    // would stay invisible for good and the new one would be drawn straight
    // through the camera.
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    r->world.addComponent(r->target, MeshComponent{});

    Entity other = r->world.createEntity("Other");
    r->world.addComponent(other, TransformComponent{});
    r->world.addComponent(other, MeshComponent{});

    HE::CameraRigController::update(r->world, kNoMouse);
    CHECK_FALSE(r->world.registry().get<MeshComponent>(r->target).visible);

    r->rig().target = r->world.entityId(other);
    HE::CameraRigController::update(r->world, kNoMouse);

    CHECK(r->world.registry().get<MeshComponent>(r->target).visible);
    CHECK_FALSE(r->world.registry().get<MeshComponent>(other).visible);
}

TEST_CASE("CameraRig: a target that goes away gets its mesh back")
{
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    r->world.addComponent(r->target, MeshComponent{});

    HE::CameraRigController::update(r->world, kNoMouse);
    CHECK_FALSE(r->world.registry().get<MeshComponent>(r->target).visible);

    // Point the rig at an id nothing owns — the target is gone as far as it knows.
    r->rig().target = HE::UUID{ 0xDEADull, 0xBEEFull };
    const auto f = HE::CameraRigController::update(r->world, kNoMouse);

    CHECK_FALSE(f.driven);
    CHECK(r->world.registry().get<MeshComponent>(r->target).visible);
}

TEST_CASE("CameraRig: hideTargetMesh off leaves the mesh alone")
{
    auto r = makeRig(CameraRigComponent::Mode::FirstPerson);
    r->world.addComponent(r->target, MeshComponent{});
    r->rig().hideTargetMesh = false;

    HE::CameraRigController::update(r->world, kNoMouse);
    CHECK(r->world.registry().get<MeshComponent>(r->target).visible);
}

// ─── Lag ──────────────────────────────────────────────────────────────────────

namespace {

// A rig whose camera sits exactly ON the pivot — no boom, no shoulder offset —
// so the camera's position IS the lagged pivot and the assertions below are
// about the smoother rather than about trigonometry.
std::unique_ptr<Rig> makeLagRig()
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 0.0f;
    r->rig().lag.enabled = true;
    return r;
}

// n frames of nothing but time passing.
void stepTime(Rig& r, float dt, int n)
{
    HE::CameraLookInput look;
    look.dt = dt;
    for (int i = 0; i < n; ++i)
        HE::CameraRigController::update(r.world, look);
}

} // namespace

TEST_CASE("CameraRig: lag is framerate-independent")
{
    // THE property. `lerp(a, b, speed * dt)` is tuned at one refresh rate and is
    // a different camera at another; `1 - exp(-speed * dt)` leaves exactly
    // exp(-speed * T) of the gap after T seconds however that second was cut up.
    //
    // Sampled MID-transition, at 0.1 s, on purpose: run it out to a full second
    // and both formulations have converged to within a hair of the target, and
    // the test passes for the broken one too.
    auto run = [](int steps, float dt) {
        auto r = makeLagRig();
        r->rig().lag.positionSpeed = 10.0f;
        r->rig().lag.maxDistance   = 100.0f;   // out of the way of the clamp
        r->rig().lag.snapDistance  = 100.0f;   // out of the way of the snap

        stepTime(*r, dt, 1);                   // first frame sets, at the origin
        r->tgtXform().position = { 1.0f, 0.0f, 0.0f };
        stepTime(*r, dt, steps);
        return r->camXform().position.x;
    };

    const float at60  = run(6,  1.0f / 60.0f);    // 0.1 s
    const float at120 = run(12, 1.0f / 120.0f);   // the same 0.1 s

    // 1 - exp(-10 * 0.1) = 1 - e^-1
    CHECK(at60  == doctest::Approx(0.63212f).epsilon(0.002));
    CHECK(at120 == doctest::Approx(0.63212f).epsilon(0.002));
    CHECK(at60  == doctest::Approx(at120).epsilon(0.002));

    // And it really was mid-flight, not a hard set dressed up as smoothing.
    CHECK(at60 > 0.1f);
    CHECK(at60 < 0.9f);
}

TEST_CASE("CameraRig: the first frame of a rig sets, it does not ease in")
{
    // Otherwise every level start opens with the camera flying in from the world
    // origin.
    auto r = makeLagRig();
    r->rig().armLength = 4.0f;
    r->tgtXform().position = { 0.0f, 0.0f, 10.0f };

    stepTime(*r, 1.0f / 60.0f, 1);

    CHECK(r->camXform().position.z == doctest::Approx(14.0f));
}

TEST_CASE("CameraRig: a jump past snapDistance sets, one just under it smooths")
{
    auto r = makeLagRig();
    r->rig().lag.positionSpeed = 10.0f;
    r->rig().lag.snapDistance  = 5.0f;
    r->rig().lag.maxDistance   = 100.0f;
    stepTime(*r, 1.0f / 60.0f, 1);

    // A respawn six metres away — the camera must be there, not travelling.
    r->tgtXform().position = { 0.0f, 0.0f, 6.0f };
    stepTime(*r, 1.0f / 60.0f, 1);
    CHECK(r->camXform().position.z == doctest::Approx(6.0f));

    // Four metres is a fast run, not a teleport, and is smoothed.
    auto s = makeLagRig();
    s->rig().lag.positionSpeed = 10.0f;
    s->rig().lag.snapDistance  = 5.0f;
    s->rig().lag.maxDistance   = 100.0f;
    stepTime(*s, 1.0f / 60.0f, 1);

    s->tgtXform().position = { 0.0f, 0.0f, 4.0f };
    stepTime(*s, 1.0f / 60.0f, 1);
    CHECK(s->camXform().position.z > 0.1f);
    CHECK(s->camXform().position.z < 3.9f);
}

TEST_CASE("CameraRig: maxDistance caps how far the camera can be left behind")
{
    auto r = makeLagRig();
    r->rig().lag.positionSpeed = 2.0f;      // deliberately sluggish
    r->rig().lag.maxDistance   = 2.0f;
    r->rig().lag.snapDistance  = 1000.0f;   // the cap must hold on its own
    stepTime(*r, 1.0f / 60.0f, 1);

    // A target moving far faster than the smoother could ever follow.
    for (int i = 1; i <= 30; ++i)
    {
        r->tgtXform().position = { 0.0f, 0.0f, static_cast<float>(i) * 5.0f };
        stepTime(*r, 1.0f / 60.0f, 1);
        const float trail = r->tgtXform().position.z - r->camXform().position.z;
        CHECK(trail <= doctest::Approx(2.0f).epsilon(0.001));
    }
}

TEST_CASE("CameraRig: yaw lag crosses ±180 the short way")
{
    auto r = makeLagRig();
    r->rig().lag.rotationSpeed = 10.0f;
    r->rig().yaw = 179.0f;
    stepTime(*r, 1.0f / 60.0f, 1);           // sets armYaw to 179
    REQUIRE(r->rig().armYaw == doctest::Approx(179.0f));

    // Two degrees across the seam. Folding the difference into (-180, 180] makes
    // that a two-degree move; not folding it sends the boom 358° the other way.
    r->rig().yaw = -179.0f;
    stepTime(*r, 1.0f / 60.0f, 1);

    CHECK(r->rig().armYaw > 179.0f);
    CHECK(r->rig().armYaw < 181.0f);

    // And the LOOK direction is not smoothed at all — that is the whole point of
    // keeping armYaw separate from yaw. With lag off the two are equal, so this
    // is the one assertion that can tell them apart.
    CHECK(r->camXform().rotation.y == doctest::Approx(-179.0f));
    CHECK(r->rig().yaw             == doctest::Approx(-179.0f));
}

TEST_CASE("CameraRig: snap() sets on the next frame instead of easing")
{
    // The third hard-set case: a script that teleports its character knows
    // before the rig could possibly work it out.
    auto r = makeLagRig();
    r->rig().lag.positionSpeed = 10.0f;
    r->rig().lag.snapDistance  = 1000.0f;   // would smooth all the way
    r->rig().lag.maxDistance   = 1000.0f;
    stepTime(*r, 1.0f / 60.0f, 1);

    r->tgtXform().position = { 0.0f, 0.0f, 50.0f };
    r->rig().snap();
    stepTime(*r, 1.0f / 60.0f, 1);

    CHECK(r->camXform().position.z == doctest::Approx(50.0f));
}

TEST_CASE("CameraRig: lag is off by default and off means today's pose exactly")
{
    // The guarantee under which the solved-pose rebuild was allowed to happen:
    // at default settings the rig is bit-for-bit what it was before lag existed.
    auto r = makeRig();
    CHECK_FALSE(r->rig().lag.enabled);

    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;
    r->rig().sensitivity = 1.0f;
    stepTime(*r, 1.0f / 60.0f, 1);

    // A teleport is followed in the very same frame, with no easing anywhere.
    r->tgtXform().position = { 7.0f, 0.0f, -3.0f };
    stepTime(*r, 1.0f / 60.0f, 1);
    CHECK(r->camXform().position.x == doctest::Approx(7.0f));
    CHECK(r->camXform().position.z == doctest::Approx(1.0f));

    // And the boom direction is the look direction, not a smoothed copy of it.
    MouseFrame m; m.dx = -45.0f;             // yaw +45°
    HE::CameraRigController::update(r->world, m);
    CHECK(r->rig().armYaw   == doctest::Approx(r->rig().yaw));
    CHECK(r->rig().armPitch == doctest::Approx(r->rig().pitch));
}

// ─── Camera shake ─────────────────────────────────────────────────────────────

namespace {

// A rig sitting on its own pivot, so the camera's position IS the shake offset
// and every assertion below is about the shake rather than about a boom.
std::unique_ptr<Rig> makeShakeRig()
{
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 0.0f;
    return r;
}

// A shake with everything spelled out, so a test that cares about one number
// does not silently inherit a default for the other five.
HE::ShakeInstance shakeOf(float pos, float rot, float frequency, float duration)
{
    HE::ShakeInstance s;
    s.posAmplitude = glm::vec3(pos);
    s.rotAmplitude = glm::vec3(rot);
    s.frequency    = frequency;
    s.duration     = duration;
    s.blendIn      = 0.0f;   // no fade, so an amplitude means that amplitude
    s.blendOut     = 0.0f;
    return s;
}

} // namespace

TEST_CASE("CameraShake: the same shake at the same elapsed gives the same offset")
{
    // The property that makes a shake testable at all, and the reason it is
    // value noise off an integer hash rather than a random number generator:
    // no state travels between the two runs below except `elapsed`.
    std::array<HE::ShakeInstance, HE::kMaxCameraShakes> a{};
    std::array<HE::ShakeInstance, HE::kMaxCameraShakes> b{};
    HE::ShakeInstance s = shakeOf(0.5f, 3.0f, 11.0f, 10.0f);
    s.id   = 1;
    s.seed = 4242u;
    a[0] = s;
    b[0] = s;

    HE::ShakeOffset last;
    for (int i = 0; i < 20; ++i)
        last = HE::evaluateShakes(a, 1.0f / 60.0f);

    // The other one is put straight at that elapsed and evaluated once, with
    // dt = 0 so nothing advances. Twenty frames of history and none at all agree
    // exactly — which is the claim: the offset is a function of `elapsed`, and
    // no state accumulates along the way.
    b[0].elapsed = a[0].elapsed;
    const HE::ShakeOffset again = HE::evaluateShakes(b, 0.0f);

    CHECK(again.position.x == last.position.x);
    CHECK(again.position.y == last.position.y);
    CHECK(again.position.z == last.position.z);
    CHECK(again.rotationDegrees.x == last.rotationDegrees.x);
    CHECK(again.rotationDegrees.z == last.rotationDegrees.z);

    // And it was actually shaking, not sitting at zero and agreeing about that.
    CHECK(glm::length(last.position) > 1e-4f);

    // Same elapsed, different seed: a different offset. Otherwise the seed is
    // decoration and every shake in a scene moves in lockstep.
    CHECK(HE::shakeNoise(1u, 3.25f) != HE::shakeNoise(2u, 3.25f));
}

TEST_CASE("CameraShake: a finished shake contributes exactly zero and frees its slot")
{
    // "Exactly", not "almost": the slot is freed BEFORE the sum, so the last
    // frame of a shake is 0.0f and not the final epsilon of its fade-out. An
    // epsilon left standing is a camera permanently a hair off centre.
    auto r = makeShakeRig();
    const uint32_t h = r->rig().playShake(shakeOf(0.5f, 5.0f, 12.0f, 0.25f));
    REQUIRE(h != 0);

    stepTime(*r, 1.0f / 60.0f, 5);            // 0.083 s — well inside
    CHECK(glm::length(r->camXform().position) > 1e-4f);

    // Generously past the end: float steps do not land on 0.25 exactly, and the
    // assertion is about what happens AFTER the end, not about the last frame.
    stepTime(*r, 1.0f / 60.0f, 30);

    CHECK(r->camXform().position.x == 0.0f);
    CHECK(r->camXform().position.y == 0.0f);
    CHECK(r->camXform().position.z == 0.0f);
    CHECK(r->camXform().rotation.z == 0.0f);
    for (const auto& s : r->rig().shakes)
        CHECK(s.id == 0);
}

TEST_CASE("CameraShake: an endless shake runs until it is stopped")
{
    // duration <= 0 is the "engine rumble while the vehicle is running" case,
    // and it is the whole reason playShake hands back a handle.
    auto r = makeShakeRig();
    const int h = HE::impl::camera::playShake(r->api(), 0.5f, 5.0f, 12.0f, 0.0f);
    REQUIRE(h > 0);

    stepTime(*r, 1.0f / 60.0f, 600);          // ten seconds
    CHECK(glm::length(r->camXform().position) > 1e-4f);

    HE::impl::camera::stopShake(r->api(), h);
    stepTime(*r, 1.0f / 60.0f, 1);
    CHECK(r->camXform().position.x == 0.0f);
    CHECK(r->camXform().position.z == 0.0f);

    // A handle that has already been spent is a no-op, not a crash — a script
    // that keeps one across a level load needs it to be.
    HE::impl::camera::stopShake(r->api(), h);
    HE::impl::camera::stopShake(r->api(), 9999);

    // And Stop All takes the ones nobody kept a handle for.
    HE::impl::camera::playShake(r->api(), 0.5f, 5.0f, 12.0f, 0.0f);
    HE::impl::camera::playShake(r->api(), 0.5f, 5.0f, 12.0f, 0.0f);
    stepTime(*r, 1.0f / 60.0f, 5);
    CHECK(glm::length(r->camXform().position) > 1e-4f);
    HE::impl::camera::stopAllShakes(r->api());
    stepTime(*r, 1.0f / 60.0f, 1);
    CHECK(r->camXform().position.x == 0.0f);
    CHECK(r->camXform().position.z == 0.0f);
}

TEST_CASE("CameraShake: in a shortened frame the shake spends the clearance and no more")
{
    // The sweep stops the boom one collision radius short of the wall, and that
    // radius is the only room the shake has to spend before it pushes the near
    // plane through the surface.
    const float kRadius = 0.25f;
    const float kWallZ  = 4.0f, kWallHalf = 0.5f;
    const glm::vec3 stopped{ 0.0f, 0.0f, kWallZ - kWallHalf - kRadius };

    auto walled = makeRig();
    walled->rig().pivotOffset     = {};
    walled->rig().armOffset       = {};
    walled->rig().armLength       = 8.0f;
    walled->rig().collisionRadius = kRadius;
    addWall(walled->world, { 0.0f, 0.0f, kWallZ }, { 4.0f, 4.0f, kWallHalf });
    PhysicsWorld phys;
    phys.initialize(walled->world);

    // The twin: the same rig and the same shake with no wall in front of it, to
    // prove the amplitude really was big enough to break the clamp if nothing
    // held it. Without this the test passes on a shake that never moved.
    auto open = makeRig();
    open->rig().pivotOffset     = {};
    open->rig().armOffset       = {};
    open->rig().armLength       = 8.0f;
    open->rig().collisionRadius = kRadius;

    // Amplitude far larger than the clearance, so the clamp has real work.
    const HE::ShakeInstance s = shakeOf(2.0f, 0.0f, 15.0f, 0.0f);
    REQUIRE(walled->rig().playShake(s) == open->rig().playShake(s));  // same handle → same seed

    bool openBrokeOut = false;
    for (int i = 0; i < 120; ++i)
    {
        HE::CameraLookInput look; look.dt = 1.0f / 60.0f;
        HE::CameraRigController::update(walled->world, look, entt::null, &phys);
        HE::CameraRigController::update(open->world,   look);

        // A hair of tolerance for the sweep's own precision, not for the clamp.
        CHECK(glm::distance(walled->camXform().position, stopped) <= kRadius + 0.02f);

        if (glm::distance(open->camXform().position, glm::vec3(0.0f, 0.0f, 8.0f)) > kRadius)
            openBrokeOut = true;
    }
    CHECK(openBrokeOut);
}

TEST_CASE("CameraShake: a shake moves the camera without touching the rig's input state")
{
    // yaw and pitch are the LOOK direction and the value the Follow coupling
    // writes to the character. A shake that leaked into them would turn the
    // player's aim, and — being additive — would wind them up frame after frame.
    auto r = makeShakeRig();
    r->rig().yaw   = 30.0f;
    r->rig().pitch = -12.0f;
    r->rig().playShake(shakeOf(0.4f, 8.0f, 14.0f, 0.0f));

    stepTime(*r, 1.0f / 60.0f, 300);

    CHECK(r->rig().yaw   == doctest::Approx(30.0f));
    CHECK(r->rig().pitch == doctest::Approx(-12.0f));

    // But the camera itself did move and did roll — roll being the axis the rig
    // never otherwise uses, so a non-zero one can only have come from the shake.
    CHECK(glm::length(r->camXform().position) > 1e-4f);
    CHECK(r->camXform().rotation.z != doctest::Approx(0.0f));
}

// ─── Blending between rigs ────────────────────────────────────────────────────

namespace {

struct SecondCamera {
    Entity camera = entt::null;
    Entity target = entt::null;
};

// A second rig camera in the same world, on a target of its own, so the two
// poses a blend runs between are far apart and no assertion below can be
// satisfied by accident. It is NOT main — blendTo is what hands it the picture.
SecondCamera addRigCamera(HorizonWorld& world, glm::vec3 targetPos,
                          float armLength, float yaw = 0.0f, float fov = 60.0f)
{
    SecondCamera s;

    s.target = world.createEntity("Target B");
    TransformComponent tt; tt.position = targetPos;
    world.addComponent(s.target, tt);

    s.camera = world.createEntity("Camera B");
    world.addComponent(s.camera, TransformComponent{});
    CameraComponent cam; cam.isMain = false; cam.fovDegrees = fov;
    world.addComponent(s.camera, cam);

    CameraRigComponent rig;
    rig.target      = world.entityId(s.target);
    rig.yaw         = yaw;
    rig.pitch       = 0.0f;
    rig.pivotOffset = {};
    rig.armOffset   = {};
    rig.armLength   = armLength;
    world.addComponent(s.camera, rig);
    return s;
}

int mainCameraCount(HorizonWorld& world)
{
    int n = 0;
    for (auto [e, cam] : world.registry().view<CameraComponent>().each())
        if (cam.isMain) ++n;
    return n;
}

} // namespace

TEST_CASE("CameraBlend: t=0 is the source pose and t=1 the target pose, exactly")
{
    // "Exactly" at both ends is what makes a blend invisible where it starts and
    // where it stops: slerp at a == 0 or 1 is the same pose only up to rounding,
    // so both ends are written verbatim rather than interpolated.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;                      // camera A at (0, 0, 4)
    r->world.registry().get<CameraComponent>(r->camera).fovDegrees = 60.0f;
    const SecondCamera b = addRigCamera(r->world, { 100.0f, 0.0f, 0.0f }, 2.0f,
                                        0.0f, 90.0f); // camera B at (100, 0, 2)

    stepTime(*r, 1.0f / 60.0f, 1);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 1.0f));

    // dt = 0: time has not moved, so the blend is at its very start.
    HE::CameraLookInput look;                          // dt = 0
    HE::CameraRigController::update(r->world, look);
    const auto& bx = r->world.registry().get<TransformComponent>(b.camera);
    CHECK(bx.position.x == doctest::Approx(0.0f));
    CHECK(bx.position.z == doctest::Approx(4.0f));
    // FOV rides along: the picture is still the 60° camera's, expressed as an
    // offset against the 90° camera that now owns it.
    CHECK(r->world.registry().get<CameraComponent>(b.camera).fovOffset
              == doctest::Approx(-30.0f));
    CHECK(HE::CameraRigController::isBlending(r->world.registry()));

    // And out the far end.
    stepTime(*r, 1.0f, 1);
    CHECK(bx.position.x == doctest::Approx(100.0f));
    CHECK(bx.position.z == doctest::Approx(2.0f));
    CHECK(r->world.registry().get<CameraComponent>(b.camera).fovOffset == 0.0f);
    CHECK_FALSE(HE::CameraRigController::isBlending(r->world.registry()));
}

TEST_CASE("CameraBlend: blendTo leaves exactly one main camera")
{
    // Not decoration. findRigCamera and the render extractor both take the FIRST
    // isMain they meet in entt view order, and that order shifts as pools grow —
    // two main cameras during a blend is the picture flicking between two poses
    // in irregular frames.
    auto r = makeRig();
    const SecondCamera b = addRigCamera(r->world, { 10.0f, 0.0f, 0.0f }, 2.0f);

    // A third camera that someone left flagged main by hand, and a fourth with
    // no rig at all — blendTo has to clear both.
    Entity stray = r->world.createEntity("Stray");
    r->world.addComponent(stray, TransformComponent{});
    CameraComponent strayCam; strayCam.isMain = true;
    r->world.addComponent(stray, strayCam);

    REQUIRE(mainCameraCount(r->world) == 2);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 0.5f));

    CHECK(mainCameraCount(r->world) == 1);
    CHECK(r->world.registry().get<CameraComponent>(b.camera).isMain);

    // A camera that is not one is refused rather than half-applied.
    CHECK_FALSE(HE::CameraRigController::blendTo(r->world, r->target, 0.5f));
    CHECK(mainCameraCount(r->world) == 1);
}

TEST_CASE("CameraBlend: a blend across ±180 yaw takes the short way")
{
    // The reason rotation is slerped as a quaternion rather than lerped as three
    // numbers: 170 to −170 read as numbers is 340 degrees the wrong way round,
    // and the camera spins a full turn where it should have crossed 20 degrees.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 0.0f;
    r->rig().yaw         = 170.0f;
    const SecondCamera b = addRigCamera(r->world, { 0.0f, 0.0f, 0.0f }, 0.0f, -170.0f);

    stepTime(*r, 1.0f / 60.0f, 1);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 1.0f));
    stepTime(*r, 0.5f, 1);                    // smoothstep(0.5) = 0.5, the midpoint

    // The forward vector, not the euler angles: mid-blend the transform carries
    // whatever triple glm::eulerAngles recovered, which near yaw 180 is a
    // different — equivalent — set of numbers. The direction is unambiguous.
    const auto& rigB = r->world.registry().get<CameraRigComponent>(b.camera);
    const glm::vec3 fwd = rigB.lastWritten.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
    CHECK(fwd.z == doctest::Approx(1.0f).epsilon(0.01));   // through 180
    CHECK(fwd.z > 0.9f);                                   // and NOT through 0
}

TEST_CASE("CameraBlend: a source camera destroyed mid-blend ends it cleanly")
{
    // Not "carry on from the last known source pose": that pose is a frame old
    // and the world has moved on, so it would blend from somewhere nothing is.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;
    const SecondCamera b = addRigCamera(r->world, { 50.0f, 0.0f, 0.0f }, 2.0f);

    stepTime(*r, 1.0f / 60.0f, 1);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 1.0f));
    stepTime(*r, 0.25f, 1);
    REQUIRE(HE::CameraRigController::isBlending(r->world.registry()));

    r->world.destroyEntity(r->camera);        // the source, mid-flight
    stepTime(*r, 1.0f / 60.0f, 1);

    CHECK_FALSE(HE::CameraRigController::isBlending(r->world.registry()));
    const auto& bx = r->world.registry().get<TransformComponent>(b.camera);
    CHECK(bx.position.x == doctest::Approx(50.0f));
    CHECK(bx.position.z == doctest::Approx(2.0f));
}

TEST_CASE("CameraBlend: a second blend starts at the pose on screen, not at its rig")
{
    // The interpolated pose belongs to no entity, so it has to be frozen at the
    // moment of the call — and it is the OUTGOING rig that holds it, because the
    // camera that has been showing the picture is the one that wrote it. Read
    // the incoming rig instead and the picture snaps to the source camera's full
    // pose before easing back, which is the jump this whole mechanism exists to
    // prevent.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;                       // A at (0, 0, 4)
    const SecondCamera b = addRigCamera(r->world, { 100.0f, 0.0f, 0.0f }, 2.0f);  // B at (100, 0, 2)

    stepTime(*r, 1.0f / 60.0f, 1);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 1.0f));
    stepTime(*r, 0.5f, 1);                             // halfway across

    const glm::vec3 onScreen =
        r->world.registry().get<CameraRigComponent>(b.camera).lastWritten.position;
    REQUIRE(onScreen.x > 1.0f);                        // genuinely between the two
    REQUIRE(onScreen.x < 99.0f);

    // Turn around and go back to A. dt = 0, so the new blend is at its start and
    // what lands in the transform is its source pose verbatim.
    REQUIRE(HE::CameraRigController::blendTo(r->world, r->camera, 1.0f));
    HE::CameraLookInput look;                          // dt = 0
    HE::CameraRigController::update(r->world, look);

    CHECK(r->camXform().position.x == onScreen.x);
    CHECK(r->camXform().position.y == onScreen.y);
    CHECK(r->camXform().position.z == onScreen.z);
}

TEST_CASE("CameraBlend: a rig that loses the picture mid-blend does not resume it")
{
    // Its `remaining` would otherwise sit frozen for as long as it is off
    // screen, and handing isMain back to it by hand would pick the blend up
    // again from a source that has long moved on. Setting isMain by hand is a
    // cut, always.
    auto r = makeRig();
    r->rig().pivotOffset = {};
    r->rig().armOffset   = {};
    r->rig().armLength   = 4.0f;
    const SecondCamera b = addRigCamera(r->world, { 100.0f, 0.0f, 0.0f }, 2.0f);

    stepTime(*r, 1.0f / 60.0f, 1);
    REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 1.0f));
    stepTime(*r, 0.25f, 1);
    REQUIRE(r->world.registry().get<CameraRigComponent>(b.camera).isBlending());

    // Hand it straight back, the crude way.
    r->world.registry().get<CameraComponent>(b.camera).isMain = false;
    r->world.registry().get<CameraComponent>(r->camera).isMain = true;
    stepTime(*r, 1.0f / 60.0f, 1);

    CHECK_FALSE(r->world.registry().get<CameraRigComponent>(b.camera).isBlending());
    CHECK(r->camXform().position.z == doctest::Approx(4.0f));   // a cut, not an ease
}

// ─── FOV kick ─────────────────────────────────────────────────────────────────

TEST_CASE("CameraFov: a kick never writes the camera's own FOV")
{
    // fovDegrees is what the author set: the inspector shows it, the serialiser
    // saves it, Get/Set Camera FOV mean it. A kick computed INTO it would be the
    // shake-in-the-transform mistake with a saved scene on the end of it.
    auto r = makeShakeRig();
    auto& cam = r->world.registry().get<CameraComponent>(r->camera);
    cam.fovDegrees = 72.0f;

    HE::impl::camera::kickFov(r->api(), 15.0f, 0.05f, 0.1f, 0.3f);
    for (int i = 0; i < 100; ++i)
    {
        stepTime(*r, 1.0f / 60.0f, 1);
        REQUIRE(cam.fovDegrees == 72.0f);
    }
    // And the value the script surface reports is still the authored one.
    CHECK(HE::impl::camera::getFov(r->api()) == doctest::Approx(72.0f));
}

TEST_CASE("CameraFov: the kick peaks, comes back and leaves fovOffset at exactly zero")
{
    auto r = makeShakeRig();
    auto& cam = r->world.registry().get<CameraComponent>(r->camera);
    cam.fovDegrees = 60.0f;

    HE::impl::camera::kickFov(r->api(), 20.0f, 0.1f, 0.1f, 0.2f);   // 0.4 s in all

    stepTime(*r, 1.0f / 60.0f, 9);        // 0.15 s — inside the hold, at full
    CHECK(cam.fovOffset == doctest::Approx(20.0f).epsilon(0.05));

    // Past the end, generously: float steps do not land on 0.4 exactly, and the
    // claim is about what stands there afterwards. Exactly 0.0f, not an epsilon
    // of tail — an epsilon left standing is a permanently slightly wrong FOV
    // with nothing running to work it off.
    stepTime(*r, 1.0f / 60.0f, 60);
    CHECK(cam.fovOffset == 0.0f);

    // Negative amplitude zooms IN, and lands back on zero the same way.
    HE::impl::camera::kickFov(r->api(), -12.0f, 0.05f, 0.0f, 0.1f);
    stepTime(*r, 1.0f / 60.0f, 4);
    CHECK(cam.fovOffset < 0.0f);
    stepTime(*r, 1.0f / 60.0f, 30);
    CHECK(cam.fovOffset == 0.0f);
}

TEST_CASE("CameraFov: a rig that stops driving hands the FOV back")
{
    // Two ways to stop driving, and both have to give it back — otherwise the
    // camera keeps a few degrees of somebody else's kick for good.
    SUBCASE("its target goes away")
    {
        auto r = makeShakeRig();
        auto& cam = r->world.registry().get<CameraComponent>(r->camera);
        cam.fovDegrees = 60.0f;

        HE::impl::camera::kickFov(r->api(), 25.0f, 0.05f, 5.0f, 0.2f);  // a long hold
        stepTime(*r, 1.0f / 60.0f, 6);
        REQUIRE(cam.fovOffset > 1.0f);

        r->world.destroyEntity(r->target);
        const auto f = HE::CameraRigController::update(r->world, kNoMouse);
        CHECK_FALSE(f.driven);
        CHECK(cam.fovOffset == 0.0f);
    }

    SUBCASE("another camera takes the picture")
    {
        auto r = makeShakeRig();
        // The second camera first: taking the reference before growing the pool
        // it lives in is how a test starts reading a moved component.
        const SecondCamera b = addRigCamera(r->world, { 20.0f, 0.0f, 0.0f }, 0.0f);
        auto& cam = r->world.registry().get<CameraComponent>(r->camera);
        cam.fovDegrees = 60.0f;

        HE::impl::camera::kickFov(r->api(), 25.0f, 0.05f, 5.0f, 0.2f);
        stepTime(*r, 1.0f / 60.0f, 6);
        REQUIRE(cam.fovOffset > 1.0f);

        // A cut, so there is no blend left holding the old FOV in the picture.
        REQUIRE(HE::CameraRigController::blendTo(r->world, b.camera, 0.0f));
        stepTime(*r, 1.0f / 60.0f, 1);
        CHECK(cam.fovOffset == 0.0f);
    }
}

// ─── Shoulder, pivot and roll from scripts ────────────────────────────────────

TEST_CASE("CameraRig: scripts move the shoulder and the pivot")
{
    auto r = makeRig();
    Engine::detail::CallerScope scope(r->api());
    namespace Cam = Engine::Rendering::Camera;
    r->rig().armLength = 4.0f;
    Cam::setArmOffset({ -0.7f, 0.2f, 0.0f });
    Cam::setPivotOffset({ 0.0f, 2.0f, 0.0f });
    CHECK(Cam::armOffset() == glm::vec3(-0.7f, 0.2f, 0.0f));
    CHECK(Cam::pivotOffset() == glm::vec3(0.0f, 2.0f, 0.0f));

    HE::CameraRigController::update(r->world, kNoMouse);
    CHECK(r->camXform().position.x == doctest::Approx(-0.7f));
    CHECK(r->camXform().position.y == doctest::Approx(2.2f));
    CHECK(r->camXform().position.z == doctest::Approx(4.0f));

    // No rig: zero getters, silent setters, like the arm length's.
    r->world.registry().remove<CameraRigComponent>(r->camera);
    Cam::setArmOffset({ 1, 1, 1 });
    Cam::setPivotOffset({ 1, 1, 1 });
    Cam::setRigRoll(10.0f);
    CHECK(Cam::armOffset() == glm::vec3(0.0f));
    CHECK(Cam::pivotOffset() == glm::vec3(0.0f));
    CHECK(Cam::rigRoll() == 0.0f);
}

TEST_CASE("CameraRig: roll tilts the view about its line of sight and nothing else")
{
    // Every yaw on purpose: roll added to the Euler triple instead is right at yaw 0
    // and a pitch at yaw 90. Under a parent too, where the pose takes the other way
    // into the transform (130 is 90 in the parent's space).
    for (const bool parented : { false, true })
        for (const float yaw : { 0.0f, 45.0f, 90.0f, 130.0f, -90.0f, 170.0f })
        {
            CAPTURE(parented); CAPTURE(yaw);
            auto r = makeRig();
            Engine::detail::CallerScope scope(r->api());
            if (parented)
            {
                const Entity p = r->world.createEntity("Deck");
                TransformComponent t; t.position = { 3, 1, 2 }; t.rotation = { 0, 40, 0 };
                r->world.addComponent(p, t);
                r->world.reparentEntity(r->camera, p);
            }
            r->rig().yaw       = yaw;
            r->rig().pitch     = -20.0f;
            r->rig().targetYaw = CameraRigComponent::TargetYaw::Follow;
            HE::CameraRigController::update(r->world, kNoMouse);
            const glm::mat4 level = HE::worldMatrixOf(r->world, r->camera);

            Engine::Rendering::Camera::setRigRoll(30.0f);
            CHECK(Engine::Rendering::Camera::rigRoll() == 30.0f);
            HE::CameraRigController::update(r->world, kNoMouse);
            const glm::mat4 tilted = HE::worldMatrixOf(r->world, r->camera);

            CHECK(glm::length(tilted[3] - level[3]) < 1e-4f);   // same place
            CHECK(glm::length(tilted[2] - level[2]) < 1e-3f);   // same line of sight
            // Positive: the top goes to the left.
            const glm::vec3 up = std::cos(glm::radians(30.0f)) * glm::vec3(level[1])
                               - std::sin(glm::radians(30.0f)) * glm::vec3(level[0]);
            CHECK(glm::length(glm::vec3(tilted[1]) - up) < 1e-3f);
            // The input and the coupling do not see it.
            CHECK(r->rig().yaw == yaw);
            CHECK(r->rig().pitch == -20.0f);
            CHECK(r->tgtXform().rotation == glm::vec3(0.0f, yaw, 0.0f));
        }
}

// ─── World to screen and back ─────────────────────────────────────────────────

TEST_CASE("Camera: worldToScreen and screenToRay are the renderer's own projection")
{
    HorizonWorld world;
    HE::impl::Ctx ctx; ctx.world = &world;
    Engine::detail::CallerScope scope(ctx);
    namespace Cam = Engine::Rendering::Camera;

    // Without a camera: nothing is on screen.
    CHECK_FALSE(Cam::worldToScreen({ 0, 0, -5 }).isInFront);
    CHECK_FALSE(Cam::worldToScreen({ 0, 0, -5 }).isOnScreen);
    CHECK(Cam::screenToRay({ 0.5f, 0.5f }).direction == glm::vec3(0.0f));

    const Entity mount = world.createEntity("Mount");
    TransformComponent mt; mt.position = { 4, 2, -1 }; mt.rotation = { 10, 60, 5 };
    world.addComponent(mount, mt);
    // The first camera is not the shown one, and the main one of the second round is off.
    const Entity other = world.createEntity("Other");
    TransformComponent ot; ot.position = { -8, 0, 0 };
    world.addComponent(other, ot);
    world.addComponent(other, CameraComponent{});
    const Entity eye = world.createEntity("Eye");
    TransformComponent et; et.position = { 0, 1, 2 }; et.rotation = { -15, 100, 20 };
    world.addComponent(eye, et);
    CameraComponent ec; ec.isMain = true; ec.fovDegrees = 70.0f; ec.fovOffset = 12.0f;
    world.addComponent(eye, ec);
    world.reparentEntity(eye, mount);

    RenderExtractor extractor;
    RenderWorld     rw;
    const auto compare = [&](float w, float h) {
        extractor.extractUI(world, w, h, rw);              // what a frame tells the widgets
        extractor.extractCameraOnly(world, rw, w / h);
        const glm::mat4 viewProj = rw.camera.projection * rw.camera.view;
        int seen = 0, front = 0;
        for (float x = -30.0f; x <= 30.0f; x += 7.5f)
            for (float y = -9.0f; y <= 9.0f; y += 4.5f)
                for (float z = -30.0f; z <= 30.0f; z += 7.5f)
                {
                    const glm::vec3 p(x, y, z);
                    const glm::vec4 clip = viewProj * glm::vec4(p, 1.0f);
                    const float     depth = -(rw.camera.view * glm::vec4(p, 1.0f)).z;
                    const auto      s = Cam::worldToScreen(p);
                    CAPTURE(x); CAPTURE(y); CAPTURE(z);
                    CHECK(s.isInFront == (depth > 0.0f));
                    if (depth < 0.01f) { CHECK_FALSE(s.isOnScreen); continue; }
                    ++front;
                    const glm::vec2 want(0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w);
                    CHECK(glm::length(s.position - want) < 1e-3f * std::max(1.0f, glm::length(want)));
                    if (!s.isOnScreen) continue;
                    ++seen;
                    CHECK((want.x > -0.001f && want.x < 1.001f && want.y > -0.001f && want.y < 1.001f));
                    // And back: the ray through that place passes the point.
                    const auto ray = Cam::screenToRay(s.position);
                    CHECK(glm::length(ray.direction) == doctest::Approx(1.0f));
                    const glm::vec3 to = p - ray.origin;
                    CHECK(glm::length(to - ray.direction * glm::dot(to, ray.direction)) < 1e-2f);
                    CHECK(glm::dot(to, ray.direction) > 0.0f);
                }
        CHECK(front > seen);
        CHECK(seen > 3);
    };
    compare(1920.0f, 1080.0f);
    compare(600.0f, 900.0f);          // a panel of its own shape
    world.registry().get<CameraComponent>(eye).orthographic = true;
    compare(1000.0f, 1000.0f);
    world.registry().get<CameraComponent>(eye).orthographic = false;
    HE::setEntityActive(world.registry(), eye, false);     // the picture is the other one's now
    compare(1280.0f, 720.0f);

    // The corners are where a HUD puts them, and behind keeps its side.
    HE::setEntityActive(world.registry(), eye, true);
    world.registry().get<CameraComponent>(eye).isMain = false;
    world.registry().get<CameraComponent>(other).isMain = true;   // at (-8, 0, 0), looking down -Z
    CHECK(Cam::worldToScreen({ -8, 0, -10 }).position.x == doctest::Approx(0.5f));
    CHECK(Cam::worldToScreen({ -8, 0, -10 }).position.y == doctest::Approx(0.5f));
    CHECK(Cam::worldToScreen({ -11, 2, -10 }).position.x < 0.5f);   // left
    CHECK(Cam::worldToScreen({ -11, 2, -10 }).position.y < 0.5f);   // and up
    CHECK(Cam::worldToScreen({ -11, 2, 10 }).position.x < 0.5f);    // still left from behind
    CHECK(Cam::worldToScreen({ -11, 2, 10 }).position.y < 0.5f);
    CHECK_FALSE(Cam::worldToScreen({ -11, 2, 10 }).isOnScreen);
}

// ─── The CameraShake asset ────────────────────────────────────────────────────

TEST_CASE("CameraShake asset: the authored fields survive JSON and a .hasset round trip; a stub is the default shake")
{
    HE::ShakeInstance s;
    s.posAmplitude = glm::vec3(0.25f, 0.5f, 0.125f);
    s.rotAmplitude = glm::vec3(1.0f, 2.0f, 3.5f);
    s.frequency = 9.0f; s.duration = 1.25f; s.blendIn = 0.0625f; s.blendOut = 0.375f; s.seed = 7;
    s.id = 99; s.elapsed = 3.0f;   // the rig's, never written

    HE::ShakeInstance back;
    REQUIRE(HE::shakeFromJson(HE::shakeToJson(s), back));
    CHECK(back.posAmplitude == s.posAmplitude);
    CHECK(back.rotAmplitude == s.rotAmplitude);
    CHECK(back.frequency == 9.0f); CHECK(back.duration == 1.25f);
    CHECK(back.blendIn == 0.0625f); CHECK(back.blendOut == 0.375f);
    CHECK(back.seed == 7u);
    CHECK(back.id == 0u); CHECK(back.elapsed == 0.0f);

    // A missing key keeps the default; text that is not an object is refused.
    HE::ShakeInstance partial;
    REQUIRE(HE::shakeFromJson("{\"frequency\":3}", partial));
    CHECK(partial.frequency == 3.0f);
    CHECK(partial.duration == HE::ShakeInstance{}.duration);
    HE::ShakeInstance untouched; untouched.frequency = 5.0f;
    CHECK_FALSE(HE::shakeFromJson("not json", untouched));
    CHECK(untouched.frequency == 5.0f);

    const auto dir = std::filesystem::temp_directory_path() / "he_camera_shake_asset";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    {
        ContentManager cm(dir.string());
        CameraShakeAsset a;
        a.type = HE::AssetType::CameraShake; a.name = "Hit"; a.path = "Hit.hasset";
        a.json = HE::shakeToJson(s);
        REQUIRE(cm.saveAsset(a));
        REQUIRE(HE::Ed::writeAssetStub((dir / "Stub.hasset").string(), "Stub.hasset", "Stub",
                                       HE::AssetType::CameraShake));
    }
    {
        ContentManager cm(dir.string());   // a fresh one: read from disk
        const HE::UUID id = cm.loadAsset("Hit.hasset");
        CHECK(cm.assetType(id) == HE::AssetType::CameraShake);
        const CameraShakeAsset* a = cm.getCameraShake(id);
        REQUIRE(a != nullptr);
        HE::ShakeInstance loaded;
        REQUIRE(HE::shakeFromJson(a->json, loaded));
        CHECK(loaded.rotAmplitude == s.rotAmplitude);
        CHECK(loaded.blendOut == 0.375f);
        CHECK(loaded.seed == 7u);

        const CameraShakeAsset* stub = cm.getCameraShake(cm.loadAsset("Stub.hasset"));
        REQUIRE(stub != nullptr);
        CHECK(stub->json.empty());   // META only: the runtime plays ShakeInstance's defaults
    }
    CHECK(HE::Ed::isCreatableAssetType(HE::AssetType::CameraShake));
    CHECK(HE::Ed::assetTypeFromName("CameraShake") == HE::AssetType::CameraShake);
    CHECK(static_cast<int>(HE::AssetType::CameraShake)
          == static_cast<int>(HE::AssetType::LandscapeFoliageLayer) + 1);   // appended, never inserted
    std::filesystem::remove_all(dir, ec);
}
