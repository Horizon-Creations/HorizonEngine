#include "doctest.h"
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/CharacterControllerComponent.h>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>

// ─── Helpers ──────────────────────────────────────────────────────────────────

static Entity buildFloor(HorizonWorld& world)
{
    Entity floor = world.createEntity("Floor");
    TransformComponent t; t.position = { 0.0f, -0.5f, 0.0f }; t.scale = { 20.0f, 1.0f, 20.0f };
    world.addComponent(floor, t);
    RigidBodyComponent rb; rb.type = RigidBodyType::Static;
    world.addComponent(floor, rb);
    ColliderComponent col; col.shape = ColliderShape::Box; col.halfExtents = { 10.0f, 0.5f, 10.0f };
    world.addComponent(floor, col);
    return floor;
}

static Entity buildCharacter(HorizonWorld& world, glm::vec3 pos = { 0.0f, 2.0f, 0.0f })
{
    Entity e = world.createEntity("Player");
    TransformComponent t; t.position = pos;
    world.addComponent(e, t);
    CharacterControllerComponent cc;
    world.addComponent(e, cc);
    return e;
}

// ─── Tests ────────────────────────────────────────────────────────────────────

TEST_CASE("CharacterController: initialize does not crash")
{
    HorizonWorld world;
    buildFloor(world);
    buildCharacter(world);

    PhysicsWorld phys;
    CHECK_NOTHROW(phys.initialize(world));
}

TEST_CASE("CharacterController: entity registered after initialize")
{
    HorizonWorld world;
    buildFloor(world);
    Entity player = buildCharacter(world);

    PhysicsWorld phys;
    phys.initialize(world);

    // isCharacterGrounded returns false/true — either way should not crash
    uint32_t id = static_cast<uint32_t>(player);
    CHECK_NOTHROW(phys.isCharacterGrounded(id));
}

TEST_CASE("CharacterController: falls and lands on floor")
{
    HorizonWorld world;
    buildFloor(world);
    Entity player = buildCharacter(world, { 0.0f, 3.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);

    // Simulate ~0.5 s at fixed 1/60 steps
    constexpr float dt = 1.0f / 60.0f;
    for (int i = 0; i < 30; ++i)
        phys.step(world, dt);

    auto& reg = world.registry();
    auto* t = reg.try_get<TransformComponent>(player);
    REQUIRE(t != nullptr);
    // Character should have fallen (y < 3.0)
    CHECK(t->position.y < 3.0f);
}

TEST_CASE("CharacterController: lands on floor and isGrounded becomes true")
{
    HorizonWorld world;
    buildFloor(world);
    Entity player = buildCharacter(world, { 0.0f, 3.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);

    constexpr float dt = 1.0f / 60.0f;
    for (int i = 0; i < 120; ++i)
        phys.step(world, dt);

    uint32_t id = static_cast<uint32_t>(player);
    CHECK(phys.isCharacterGrounded(id));
}

TEST_CASE("CharacterController: setCharacterVelocity moves character horizontally")
{
    HorizonWorld world;
    buildFloor(world);
    Entity player = buildCharacter(world, { 0.0f, 1.0f, 0.0f });

    PhysicsWorld phys;
    phys.initialize(world);

    // First let it land
    constexpr float dt = 1.0f / 60.0f;
    for (int i = 0; i < 60; ++i)
        phys.step(world, dt);

    auto& reg = world.registry();
    auto* t = reg.try_get<TransformComponent>(player);
    REQUIRE(t != nullptr);
    float startX = t->position.x;

    // Move right at 5 m/s for 0.5 s
    uint32_t id = static_cast<uint32_t>(player);
    phys.setCharacterVelocity(id, { 5.0f, 0.0f, 0.0f });
    for (int i = 0; i < 30; ++i)
        phys.step(world, dt);

    CHECK(t->position.x > startX + 0.5f);
}

TEST_CASE("CharacterController: unknown entity returns false for isGrounded")
{
    HorizonWorld world;
    PhysicsWorld phys;
    phys.initialize(world);

    CHECK_FALSE(phys.isCharacterGrounded(99999));
}

TEST_CASE("CharacterController: setCharacterVelocity on unknown entity is safe")
{
    HorizonWorld world;
    PhysicsWorld phys;
    phys.initialize(world);

    CHECK_NOTHROW(phys.setCharacterVelocity(99999, { 1.0f, 0.0f, 0.0f }));
}

TEST_CASE("CharacterController: CharacterControllerComponent defaults are sane")
{
    CharacterControllerComponent cc;
    CHECK(cc.slopeLimit  == doctest::Approx(45.0f));
    CHECK(cc.stepHeight  == doctest::Approx(0.4f));
    CHECK(cc.mass        == doctest::Approx(70.0f));
    CHECK(cc.gravity     == doctest::Approx(9.81f));
    CHECK_FALSE(cc.isGrounded);
    CHECK(cc.velocity.x  == doctest::Approx(0.0f));
}

// A player as EntityHost::defaultComponents actually builds one: character
// controller AND a kinematic rigid body, on the same entity.
static Entity buildDefaultPlayer(HorizonWorld& world, glm::vec3 pos = { 0.0f, 2.0f, 0.0f })
{
    Entity e = world.createEntity("PlayerCharacter");
    TransformComponent t; t.position = pos;
    world.addComponent(e, t);
    world.addComponent(e, CharacterControllerComponent{});
    ColliderComponent col; col.shape = ColliderShape::Capsule; col.radius = 0.35f; col.height = 1.8f;
    world.addComponent(e, col);
    RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic;
    world.addComponent(e, rb);
    return e;
}

TEST_CASE("CharacterController: game code can rotate a character with a kinematic body")
{
    // The character's kinematic body is a collision proxy that nothing ever moves,
    // so it keeps reporting its spawn pose. If the rigid-body write-back claimed
    // this entity, that stale pose would overwrite every rotation game code writes
    // — which is what kept scripts (and, later, the camera rig) from turning a
    // player. The character loop owns this transform; the body loop must skip it.
    HorizonWorld world;
    buildFloor(world);
    Entity player = buildDefaultPlayer(world);

    PhysicsWorld phys;
    phys.initialize(world);

    auto& t = world.registry().get<TransformComponent>(player);
    t.rotation = { 0.0f, 90.0f, 0.0f };

    phys.step(world, PhysicsWorld::kFixedDt);

    CHECK(t.rotation.y == doctest::Approx(90.0f));

    // And it must keep surviving — a single step could pass by luck of ordering.
    for (int i = 0; i < 10; ++i)
    {
        t.rotation.y = 90.0f + static_cast<float>(i);
        phys.step(world, PhysicsWorld::kFixedDt);
        CHECK(t.rotation.y == doctest::Approx(90.0f + static_cast<float>(i)));
    }
}

TEST_CASE("CharacterController: an entity with a rigid body still GETS a character")
{
	// The root cause behind "a default player cannot move". The character loop
	// skipped every entity that also had a RigidBodyComponent — the comment said
	// "skip as body", but this is the character loop, so what it skipped was the
	// character. And that combination is what EntityHost::defaultComponents
	// hands every PlayerCharacter, so a stock player was a bare kinematic body:
	// no walking, never grounded, movement.* reading zeros forever.
	HorizonWorld world;
	buildFloor(world);
	Entity player = buildDefaultPlayer(world, { 0.0f, 3.0f, 0.0f });

	PhysicsWorld phys;
	phys.initialize(world);

	const uint32_t id = static_cast<uint32_t>(player);
	for (int i = 0; i < 90; ++i) phys.step(world, PhysicsWorld::kFixedDt);

	// It fell and it landed — both only possible if a character exists at all.
	const auto& p = world.registry().get<TransformComponent>(player).position;
	INFO("landed at y=", p.y);
	CHECK(p.y < 2.0f);
	CHECK(phys.isCharacterGrounded(id));
}

TEST_CASE("CharacterController: the collision proxy follows the character")
{
	// A character carries BOTH a CharacterVirtual (what moves) and a kinematic
	// rigid body (what everything else collides with). Nothing used to move the
	// body: it was placed at initialize() and stayed. The character walked off
	// and left a ghost of itself at its spawn point — something other bodies
	// bumped into, and something a camera boom read as a wall.
	//
	// Measured through a RAYCAST rather than the transform, because the
	// transform is the character's and always right; the question is where the
	// BODY is, and only a query can answer that.
	HorizonWorld world;
	buildFloor(world);
	Entity player = buildDefaultPlayer(world, { 0.0f, 1.0f, 0.0f });

	PhysicsWorld phys;
	phys.initialize(world);

	// Before anything moves, the proxy is findable where the character spawned.
	// Cast along -Z→+Z so the floor (a wide, flat box below) is never in the way.
	REQUIRE(phys.raycast({ 0.0f, 1.0f, -5.0f }, { 0.0f, 0.0f, 1.0f }, 10.0f).hit);

	// Walk the character well clear of where it started.
	for (int i = 0; i < 60; ++i)
	{
		phys.setCharacterVelocity(static_cast<uint32_t>(player), { 6.0f, 0.0f, 0.0f });
		phys.step(world, PhysicsWorld::kFixedDt);
	}
	const auto& pt = world.registry().get<TransformComponent>(player).position;
	INFO("character ended at (", pt.x, ", ", pt.y, ", ", pt.z, ")");
	const float movedTo = pt.x;
	REQUIRE(movedTo > 2.0f);   // it really did leave

	// Nothing left behind at the spawn point…
	const auto ghost = phys.raycast({ 0.0f, 1.0f, -5.0f }, { 0.0f, 0.0f, 1.0f }, 3.0f);
	CHECK_FALSE(ghost.hit);

	// …and the proxy is where the character now is.
	const auto here = phys.raycast({ movedTo, 1.0f, -5.0f }, { 0.0f, 0.0f, 1.0f }, 10.0f);
	REQUIRE(here.hit);
	CHECK(here.entityId == static_cast<uint32_t>(player));
}

TEST_CASE("CharacterController: a plain kinematic body still gets its transform written back")
{
    // The guard above keys on CharacterControllerComponent, not on "kinematic" —
    // a kinematic body WITHOUT a controller must keep its existing write-back.
    HorizonWorld world;
    buildFloor(world);

    Entity platform = world.createEntity("Platform");
    TransformComponent t; t.position = { 0.0f, 5.0f, 0.0f };
    world.addComponent(platform, t);
    ColliderComponent col; col.shape = ColliderShape::Box; col.halfExtents = { 1.0f, 0.1f, 1.0f };
    world.addComponent(platform, col);
    RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic;
    world.addComponent(platform, rb);

    PhysicsWorld phys;
    phys.initialize(world);

    auto& tr = world.registry().get<TransformComponent>(platform);
    tr.rotation = { 0.0f, 90.0f, 0.0f };
    phys.step(world, PhysicsWorld::kFixedDt);

    // Nothing pushed that rotation into the body, so the body's spawn pose wins.
    CHECK(tr.rotation.y == doctest::Approx(0.0f));
}

TEST_CASE("CharacterController: clear() removes all characters safely")
{
    HorizonWorld world;
    buildFloor(world);
    buildCharacter(world);

    PhysicsWorld phys;
    phys.initialize(world);
    CHECK_NOTHROW(phys.clear());
    CHECK_NOTHROW(phys.clear()); // double-clear is safe
}

// ─── The vertical velocity ────────────────────────────────────────────────────
// Every case below drives the character the way MovementSystem does: a planar
// speed each step, and the vertical one read back from the component. That
// round trip is what kept a landed character at its fall speed for good.

namespace
{
constexpr float kStep = PhysicsWorld::kFixedDt;

Entity addBlock(HorizonWorld& world, glm::vec3 pos, glm::vec3 half, float tiltZ = 0.0f,
                RigidBodyType type = RigidBodyType::Static, bool trigger = false)
{
    Entity e = world.createEntity("Block");
    TransformComponent t; t.position = pos; t.rotation = { 0.0f, 0.0f, tiltZ };
    world.addComponent(e, t);
    RigidBodyComponent rb; rb.type = type;
    world.addComponent(e, rb);
    ColliderComponent col; col.halfExtents = half; col.isTrigger = trigger;
    world.addComponent(e, col);
    return e;
}

struct Figure
{
    HorizonWorld& world;
    PhysicsWorld& phys;
    Entity        e;
    uint32_t      id = static_cast<uint32_t>(e);

    const CharacterControllerComponent& cc() const
    { return world.registry().get<CharacterControllerComponent>(e); }
    glm::vec3 at() const { return world.registry().get<TransformComponent>(e).position; }

    void walk(float x, int steps = 1, float z = 0.0f)
    {
        for (int i = 0; i < steps; ++i)
        {
            phys.setCharacterVelocity(id, { x, cc().velocity.y, z });
            phys.step(world, kStep);
        }
    }
    // Steps until the feet are down; how many that took.
    int fallToGround(int most = 300)
    {
        for (int i = 1; i <= most; ++i)
        {
            walk(0.0f);
            if (cc().isGrounded) return i;
        }
        return most + 1;
    }
};
} // namespace

TEST_CASE("CharacterController: the fall speed is gone after landing")
{
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 8.0f, 0.0f }) };
    phys.initialize(world);

    REQUIRE(f.fallToGround() < 120);
    INFO("vertical speed on the landing step: ", f.cc().velocity.y);
    CHECK(std::abs(f.cc().velocity.y) < 0.01f);
    f.walk(0.0f, 10);
    CHECK(std::abs(f.cc().velocity.y) < 0.01f);
    CHECK(f.cc().isGrounded);

    // A teleport into the air starts a fresh fall, not the rest of the old one.
    REQUIRE(phys.setPosition(f.id, { 0.0f, 8.0f, 0.0f }));
    f.walk(0.0f, 2);
    CHECK(f.cc().velocity.y > -1.0f);
}

TEST_CASE("CharacterController: the second fall in a row starts from zero like the first")
{
    // A ledge at y = 6 over a floor at y = 0: drop onto the ledge, walk off it.
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 40.0f, 0.5f, 40.0f });
    addBlock(world, { 0.0f, 5.5f, 0.0f }, { 2.0f, 0.5f, 2.0f });
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 13.0f, 0.0f }) };
    phys.initialize(world);

    REQUIRE(f.fallToGround() < 120);
    int guard = 0;
    while (f.cc().isGrounded && ++guard < 200) f.walk(3.0f);
    REQUIRE(guard < 200);
    f.walk(3.0f);
    INFO("vertical speed one step off the ledge: ", f.cc().velocity.y);
    CHECK(f.cc().velocity.y > -0.5f);

    // Six metres take 1.1 s from standing. Started at the first fall's speed it
    // would be about half of that.
    const int steps = f.fallToGround();
    INFO("steps of the second fall: ", steps);
    CHECK(steps > 60);
    CHECK(steps < 75);
    CHECK(std::abs(f.cc().velocity.y) < 0.01f);
}

TEST_CASE("CharacterController: a jump on the landing frame is a full jump")
{
    for (const bool raw : { false, true })
    {
        CAPTURE(raw);
        HorizonWorld world;
        addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 8.0f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 120);

        const float groundY = f.at().y;
        if (raw) phys.setCharacterVelocity(f.id, { 0.0f, 5.0f, 0.0f });   // game code writing the speed itself
        else     REQUIRE(phys.jumpCharacter(f.id));
        phys.step(world, kStep);
        float peak = f.at().y;
        for (int i = 0; i < 60; ++i) { f.walk(0.0f); peak = std::max(peak, f.at().y); }
        // jumpSpeed² / 2g = 1.27 m, and the first step at the full speed.
        INFO("peak ", peak - groundY);
        CHECK(peak - groundY > 1.2f);
        CHECK(peak - groundY < 1.4f);
    }
}

TEST_CASE("CharacterController: standing on a walkable slope does not creep")
{
    HorizonWorld world;
    addBlock(world, { 0.0f, 0.0f, 0.0f }, { 20.0f, 0.5f, 20.0f }, 30.0f);
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 6.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 120);
    f.walk(0.0f, 5);

    const glm::vec3 from = f.at();
    f.walk(0.0f, 120);
    INFO("crept ", glm::length(f.at() - from), " m in two seconds");
    CHECK(glm::length(f.at() - from) < 0.01f);
    CHECK(f.cc().isGrounded);
}

TEST_CASE("CharacterController: a slope that is too steep is slid down, faster and faster")
{
    HorizonWorld world;
    addBlock(world, { 0.0f, 0.0f, 0.0f }, { 40.0f, 0.5f, 20.0f }, 60.0f);   // rises towards +x
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 3.2f, 0.0f }) };
    phys.initialize(world);
    f.walk(0.0f, 30);   // onto the slope

    float slid[3] = {};
    for (float& s : slid)
    {
        const glm::vec3 from = f.at();
        f.walk(0.0f, 20);
        CHECK_FALSE(f.cc().isGrounded);
        s = glm::length(f.at() - from);
    }
    INFO("metres per third of a second: ", slid[0], ", ", slid[1], ", ", slid[2]);
    CHECK(f.at().x < -1.0f);
    // g·sin(60°) = 8.5 m/s² adds 0.94 m to every further third of a second.
    CHECK(slid[1] - slid[0] == doctest::Approx(0.94f).epsilon(0.1));
    CHECK(slid[2] - slid[1] == doctest::Approx(0.94f).epsilon(0.1));

    // And arriving somewhere level ends it: the slide's speed is not kept either.
    REQUIRE(phys.addEntity(world, static_cast<uint32_t>(
        addBlock(world, { f.at().x, f.at().y - 6.0f, 0.0f }, { 20.0f, 0.5f, 20.0f }))));
    REQUIRE(f.fallToGround(120) < 120);
    CHECK(std::abs(f.cc().velocity.y) < 0.01f);
}

TEST_CASE("CharacterController: wedged between two steep slopes is standing, not falling on the spot")
{
    // No floor, only a V: gravity pulls every step and nothing gives way, which
    // is where a fall speed would add up unseen.
    HorizonWorld world;
    addBlock(world, {  10.0f, 0.0f, 0.0f }, { 20.0f, 0.5f, 20.0f },  60.0f);
    addBlock(world, { -10.0f, 0.0f, 0.0f }, { 20.0f, 0.5f, 20.0f }, -60.0f);
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, -10.0f, 0.0f }) };
    phys.initialize(world);
    f.walk(0.0f, 180);
    const float y = f.at().y;
    f.walk(0.0f, 120);
    INFO("y ", y, " then ", f.at().y, ", vertical speed ", f.cc().velocity.y);
    CHECK(std::abs(f.at().y - y) < 0.01f);
    CHECK(f.cc().isGrounded);
    CHECK(std::abs(f.cc().velocity.y) < 0.01f);
}

TEST_CASE("CharacterController: stairs are still climbed and descended")
{
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 30.0f, 0.5f, 5.0f });
    for (int i = 0; i < 4; ++i)   // 0.3 m high, 0.5 m deep, the last one a landing
        addBlock(world, { 6.0f + 0.5f * static_cast<float>(i), 0.15f + 0.3f * static_cast<float>(i), 0.0f },
                 { 4.0f, 0.15f, 5.0f });
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 4.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 120);
    f.walk(0.0f, 5);

    const float floorY = f.at().y;
    f.walk(3.0f, 120);
    INFO("after the climb x ", f.at().x, " y ", f.at().y - floorY);
    CHECK(f.at().x > 5.0f);
    CHECK(f.at().y - floorY == doctest::Approx(1.2f).epsilon(0.05));
    CHECK(f.cc().isGrounded);

    float longest = 0.0f;
    for (int i = 0; i < 150; ++i) { f.walk(-3.0f); longest = std::max(longest, f.cc().airTime); }
    INFO("after the descent x ", f.at().x, " y ", f.at().y - floorY, ", longest off the ground ", longest);
    CHECK(f.at().x < -1.0f);
    CHECK(f.at().y - floorY == doctest::Approx(0.0f).epsilon(0.03));
    // Not a fall per step: the round underside passes an edge at more than the
    // slope limit for two physics steps, then stick-to-floor has the next tread.
    CHECK(longest < 0.05f);
}

TEST_CASE("CharacterController: walking on the flat, up and down a slope is what it was")
{
    // A second at 3 m/s from standing. The expected ends were measured on the
    // code before the fall speed was cleared, with a vertical speed of zero
    // handed in every step: the walk nobody had fallen into.
    struct Case { float tilt, walk; glm::vec3 moved; };
    for (const Case& c : { Case{  0.0f,  3.0f, {  3.0f,      0.0f,     0.0f } },
                           Case{ 30.0f,  3.0f, {  2.25f,     1.29904f, 0.0f } },
                           Case{ 30.0f, -3.0f, { -3.0f,     -1.73195f, 0.0f } },
                           Case{ 40.0f,  3.0f, {  1.76047f,  1.47721f, 0.0f } } })
    {
        CAPTURE(c.tilt);
        CAPTURE(c.walk);
        HorizonWorld world;
        addBlock(world, { 0.0f, 0.0f, 0.0f }, { 40.0f, 0.5f, 20.0f }, c.tilt);
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 2.5f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 120);
        f.walk(0.0f, 10);

        const glm::vec3 from = f.at();
        f.walk(c.walk, 60);
        const glm::vec3 moved = f.at() - from;
        INFO("moved ", moved.x, ", ", moved.y, ", ", moved.z);
        CHECK(glm::length(moved - c.moved) < 1.0e-3f);
        CHECK(f.cc().isGrounded);
    }
}

TEST_CASE("CharacterController: a head bump ends the rise")
{
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
    addBlock(world, { 0.0f, 2.6f, 0.0f }, { 20.0f, 0.5f, 20.0f });   // underside at 2.1, the figure is 1.8 tall
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 1.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 60);

    REQUIRE(phys.jumpCharacter(f.id));
    int over = 0;
    for (int i = 0; i < 5; ++i)   // 0.28 m of air at 5 m/s: through after four steps
    {
        f.walk(0.0f);
        over += phys.characterGround(f.id).hit ? 1 : 0;
    }
    INFO("vertical speed under the ceiling: ", f.cc().velocity.y);
    CHECK(f.cc().velocity.y <= 0.0f);
    CHECK(over == 0);   // the ceiling is not what it stands on
    const int steps = f.fallToGround();
    INFO("steps back to the floor: ", steps);
    CHECK(steps < 20);   // a fall of 0.28 m, not the whole arc of the jump …
    CHECK(steps > 8);    // … and a fall, not a snap to the floor
}

TEST_CASE("CharacterController: a trigger volume is no floor")
{
    // A character has no contact listener, so a sensor can only get in its way.
    // Teleporting looks for contacts afresh, so it is asked with and without.
    auto fall = [](bool trigger, bool teleport) {
        HorizonWorld world;
        if (trigger) addBlock(world, { 0.0f, 10.0f, 0.0f }, { 3.0f, 2.0f, 3.0f }, 0.0f, RigidBodyType::Static, true);
        PhysicsWorld phys;
        Figure f{ world, phys, buildCharacter(world, { 0.0f, 14.0f, 0.0f }) };
        phys.initialize(world);
        bool grounded = false;
        for (int i = 0; i < 70; ++i)
        {
            if (teleport) phys.setPosition(f.id, f.at() + glm::vec3(0.01f, 0.0f, 0.0f));
            f.walk(0.0f);
            grounded |= f.cc().isGrounded;
        }
        CHECK_FALSE(grounded);
        return f.at().y;
    };
    CHECK(fall(true, false) == doctest::Approx(fall(false, false)));
    CHECK(fall(true, true)  == doctest::Approx(fall(false, true)));
}

// ─── Turning ──────────────────────────────────────────────────────────────────

TEST_CASE("CharacterController: turning keeps the coyote credit and does not hold a fall up")
{
    HorizonWorld world;
    const Entity floor = addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 3.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 120);

    const auto turn = [&](float yaw) {
        return phys.setTransform(f.id, f.at(), glm::quat(glm::radians(glm::vec3(0.0f, yaw, 0.0f))));
    };

    // The ledge, taken away: airborne without a jump, inside the grace window.
    phys.removeEntity(static_cast<uint32_t>(floor));
    REQUIRE(turn(10.0f));
    f.walk(0.0f, 2);
    REQUIRE_FALSE(f.cc().isGrounded);
    REQUIRE(turn(20.0f));
    INFO("air time ", f.cc().airTime);
    CHECK(phys.jumpCharacter(f.id));

    // A turn per frame on the way down, against a fall without one. The figure's
    // own collision proxy stands in the same place and must not count as ground.
    REQUIRE(phys.setPosition(f.id, { 0.0f, 100.0f, 0.0f }, true));
    phys.setCharacterVelocity(f.id, {});
    phys.step(world, kStep);
    for (int i = 0; i < 60; ++i) { turn(static_cast<float>(i)); phys.step(world, kStep); }
    const float turned = 100.0f - f.at().y;
    CHECK(turned == doctest::Approx(0.5f * 9.81f * (61.0f / 60.0f) * (61.0f / 60.0f)).epsilon(0.03));

    // The same with small position writes, which do look for contacts again.
    REQUIRE(phys.setPosition(f.id, { 0.0f, 100.0f, 0.0f }, true));
    phys.setCharacterVelocity(f.id, {});
    phys.step(world, kStep);
    for (int i = 0; i < 60; ++i)
    {
        phys.setPosition(f.id, f.at() + glm::vec3(0.01f, 0.0f, 0.0f));
        phys.step(world, kStep);
    }
    CHECK(100.0f - f.at().y == doctest::Approx(turned).epsilon(0.01));

    // A real teleport still spends the credit.
    REQUIRE(phys.setPosition(f.id, { 5.0f, 50.0f, 0.0f }));
    CHECK_FALSE(phys.jumpCharacter(f.id));
}

// ─── Moving ground ────────────────────────────────────────────────────────────

TEST_CASE("CharacterController: a moving platform carries the character, and a jump keeps its speed")
{
    for (const RigidBodyType type : { RigidBodyType::Kinematic, RigidBodyType::Dynamic })
    {
        CAPTURE(static_cast<int>(type));
        HorizonWorld world;
        addBlock(world, { 0.0f, -0.5f, 0.0f }, { 60.0f, 0.5f, 20.0f });
        const Entity   raft   = addBlock(world, { 0.0f, 0.3f, 0.0f }, { 4.0f, 0.25f, 4.0f }, 0.0f, type);
        const uint32_t raftId = static_cast<uint32_t>(raft);
        world.registry().get<RigidBodyComponent>(raft).mass = 1000.0f;
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 2.5f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 60);

        const auto raftX = [&] { return world.registry().get<TransformComponent>(raft).position.x; };
        const auto sail  = [&](float walkX, int steps) {
            for (int i = 0; i < steps; ++i)
            {
                phys.setVelocity(raftId, { 3.0f, type == RigidBodyType::Dynamic ? phys.getVelocity(raftId).y : 0.0f, 0.0f });
                f.walk(walkX);
            }
        };

        // Standing: along with it, and the figure's own speed reads zero.
        sail(0.0f, 1);
        float offset = f.at().x - raftX();
        sail(0.0f, 60);
        INFO("raft at ", raftX(), ", figure at ", f.at().x);
        CHECK(raftX() > 2.5f);
        CHECK(f.at().x - raftX() == doctest::Approx(offset).epsilon(0.05));
        CHECK(f.cc().isGrounded);
        CHECK(std::abs(f.cc().velocity.x) < 0.05f);

        // Walking is relative to the deck: 1 m/s for a second is a metre on it.
        offset = f.at().x - raftX();
        sail(1.0f, 60);
        CHECK(f.at().x - raftX() - offset == doctest::Approx(1.0f).epsilon(0.1));

        // Straight up, with a planar speed of zero written every step: it comes
        // down where it left, on a deck that sailed on for a second.
        offset = f.at().x - raftX();
        REQUIRE(phys.jumpCharacter(f.id));
        sail(0.0f, 30);
        CHECK_FALSE(f.cc().isGrounded);
        CHECK(f.at().x - raftX() == doctest::Approx(offset).epsilon(0.05));
        sail(0.0f, 60);
        CHECK(f.cc().isGrounded);
        CHECK(f.at().x - raftX() == doctest::Approx(offset).epsilon(0.05));
    }
}

TEST_CASE("CharacterController: a character knows what it stands on")
{
    HorizonWorld world;
    const Entity   ramp   = addBlock(world, { 0.0f, 0.0f, 0.0f }, { 20.0f, 0.5f, 20.0f }, 30.0f, RigidBodyType::Kinematic);
    const uint32_t rampId = static_cast<uint32_t>(ramp);
    world.registry().get<RigidBodyComponent>(ramp).collisionLayer = 5;
    world.registry().get<ColliderComponent>(ramp).surface = "Grass";
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 6.0f, 0.0f }) };
    phys.initialize(world);

    phys.step(world, kStep);
    CHECK_FALSE(phys.characterGround(f.id).hit);          // in the air
    CHECK(phys.characterGround(f.id).surface.empty());
    CHECK_FALSE(phys.characterGround(rampId).hit);        // no character
    CHECK_FALSE(phys.characterGround(99999u).hit);
    REQUIRE(f.fallToGround() < 120);
    f.walk(0.0f, 5);

    PhysicsWorld::RaycastHit g = phys.characterGround(f.id);
    REQUIRE(g.hit);
    CHECK(g.entityId == rampId);
    CHECK(g.layer == 5);
    CHECK(g.surface == "Grass");
    CHECK(glm::length(g.normal - glm::vec3(-0.5f, 0.8660254f, 0.0f)) < 0.01f);
    CHECK(glm::dot(g.point, glm::vec3(-0.5f, 0.8660254f, 0.0f)) == doctest::Approx(0.5f).epsilon(0.02));   // on the ramp's top
    CHECK(g.contact == g.point);
    CHECK(g.distance == 0.0f);
    CHECK(g.depth == 0.0f);
    CHECK(f.cc().groundVelocity == glm::vec3(0.0f));

    // Read live: a change of the text needs no rebuild.
    world.registry().get<ColliderComponent>(ramp).surface = "Ice";
    CHECK(phys.characterGround(f.id).surface == "Ice");

    // Moving ground tells its velocity, a jump off it keeps the level part.
    phys.setVelocity(rampId, { 2.0f, 1.0f, 0.0f });
    f.walk(0.0f, 3);
    CHECK(glm::length(f.cc().groundVelocity - glm::vec3(2.0f, 1.0f, 0.0f)) < 0.01f);
    REQUIRE(phys.jumpCharacter(f.id));
    f.walk(0.0f, 3);
    CHECK_FALSE(phys.characterGround(f.id).hit);
    CHECK(glm::length(f.cc().groundVelocity - glm::vec3(2.0f, 0.0f, 0.0f)) < 0.01f);

    // Deleted under the feet: no ground, and no dead entity named.
    phys.setVelocity(rampId, {});
    REQUIRE(f.fallToGround() < 120);
    phys.removeEntity(rampId);
    CHECK_FALSE(phys.characterGround(f.id).hit);

    // Too steep to stand on: not grounded, and still told which way it leans.
    HorizonWorld steepWorld;
    addBlock(steepWorld, { 0.0f, 0.0f, 0.0f }, { 40.0f, 0.5f, 20.0f }, 60.0f);
    PhysicsWorld steepPhys;
    Figure s{ steepWorld, steepPhys, buildDefaultPlayer(steepWorld, { 0.0f, 3.2f, 0.0f }) };
    steepPhys.initialize(steepWorld);
    s.walk(0.0f, 40);
    CHECK_FALSE(s.cc().isGrounded);
    g = steepPhys.characterGround(s.id);
    REQUIRE(g.hit);
    CHECK(g.normal.y == doctest::Approx(0.5f).epsilon(0.02));
}

TEST_CASE("CharacterController: a jump that runs into a slope is worn down, not kept for later")
{
    // Up a 40 degree slope at 8 m/s a 5 m/s jump does not clear it, so the
    // character stays on the ground with an upward speed. Kept, it would lift off
    // the moment the player lets go.
    HorizonWorld world;
    addBlock(world, { 0.0f, 0.0f, 0.0f }, { 40.0f, 0.5f, 20.0f }, 40.0f);
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 3.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 120);
    f.walk(8.0f, 10);
    REQUIRE(phys.jumpCharacter(f.id));
    f.walk(8.0f, 45);
    REQUIRE(f.cc().isGrounded);
    CHECK(f.cc().velocity.y == doctest::Approx(0.0f));
    const float y = f.at().y;
    f.walk(0.0f, 5);
    CHECK(f.at().y - y < 0.01f);
}

TEST_CASE("CharacterController: a wall touched in the air is no ground")
{
    // Jolt calls any contact that does not carry the character "steep ground",
    // a wall and a ceiling included.
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 60.0f, 0.5f, 60.0f });
    const Entity hull = addBlock(world, { 0.0f, 50.0f, 1.5f }, { 40.0f, 60.0f, 1.0f }, 0.0f, RigidBodyType::Kinematic);
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 30.0f, 0.0f }) };
    phys.initialize(world);
    phys.setVelocity(static_cast<uint32_t>(hull), { 3.0f, 0.0f, 0.0f });

    // Falling, pressed against a hull that sails past: neither carried by it nor held up.
    for (int i = 0; i < 60; ++i)
    {
        f.walk(0.0f, 1, 2.0f);
        CHECK_FALSE(phys.characterGround(f.id).hit);
        CHECK(f.cc().groundVelocity == glm::vec3(0.0f));
    }
    INFO("fell ", 30.0f - f.at().y, ", carried ", f.at().x);
    CHECK(std::abs(f.at().x) < 0.01f);
    CHECK(30.0f - f.at().y == doctest::Approx(0.5f * 9.81f).epsilon(0.05));

    // Off a moving deck and along a wall that stands still: the deck's speed stays.
    HorizonWorld harbour;
    const Entity raft = addBlock(harbour, { 0.0f, -0.5f, 0.0f }, { 60.0f, 0.5f, 3.0f }, 0.0f, RigidBodyType::Kinematic);
    addBlock(harbour, { 0.0f, 5.0f, 4.2f }, { 60.0f, 4.5f, 1.0f });   // begins 0.5 m above the deck
    PhysicsWorld sea;
    Figure g{ harbour, sea, buildDefaultPlayer(harbour, { 0.0f, 1.5f, 2.0f }) };
    sea.initialize(harbour);
    REQUIRE(g.fallToGround() < 60);
    sea.setVelocity(static_cast<uint32_t>(raft), { 3.0f, 0.0f, 0.0f });
    g.walk(0.0f, 5);
    REQUIRE(sea.jumpCharacter(g.id));
    const float from = g.at().x;
    g.walk(0.0f, 40, 5.0f);
    CHECK_FALSE(g.cc().isGrounded);
    CHECK(g.at().z == doctest::Approx(2.85f).epsilon(0.02));   // up against the wall
    CHECK(g.at().x - from == doctest::Approx(2.0f).epsilon(0.03));
}

TEST_CASE("CharacterController: a solid part on the character does not push it about")
{
    // A shield or a sword with a collider of its own, inside the capsule's reach,
    // brought along by every turn.
    const auto run = [](bool part, RigidBodyType type) {
        HorizonWorld world;
        addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 0.95f, 0.0f }) };
        if (part)
            REQUIRE(world.reparentEntity(addBlock(world, { 0.3f, 0.2f, 0.0f }, { 0.2f, 0.2f, 0.2f }, 0.0f, type), f.e));
        phys.initialize(world);
        for (int i = 0; i < 60; ++i)
        {
            f.walk(1.0f);
            phys.setTransform(f.id, f.at(), glm::quat(glm::radians(glm::vec3(0.0f, 6.0f * static_cast<float>(i), 0.0f))));
        }
        CHECK(f.cc().isGrounded);
        return f.at();
    };
    const glm::vec3 bare = run(false, RigidBodyType::Static);
    for (const RigidBodyType type : { RigidBodyType::Static, RigidBodyType::Kinematic })
    {
        const glm::vec3 with = run(true, type);
        INFO("with the part ", with.x, ", ", with.y, ", ", with.z, "; without ", bare.x, ", ", bare.y, ", ", bare.z);
        CHECK(glm::length(with - bare) < 0.01f);
    }
}

TEST_CASE("CharacterController: a velocity set once does not pick the platform's speed up every step")
{
    HorizonWorld world;
    const Entity raft = addBlock(world, { 0.0f, -0.5f, 0.0f }, { 40.0f, 0.5f, 20.0f }, 0.0f, RigidBodyType::Kinematic);
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 2.0f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 60);

    phys.setVelocity(static_cast<uint32_t>(raft), { 2.0f, 0.0f, 0.0f });
    phys.setCharacterVelocity(f.id, { 1.0f, 0.0f, 0.0f });
    const float from = f.at().x;
    for (int i = 0; i < 60; ++i) phys.step(world, kStep);
    CHECK(f.at().x - from == doctest::Approx(3.0f).epsilon(0.05));
    CHECK(phys.getVelocity(f.id).x == doctest::Approx(1.0f).epsilon(0.02));
}

TEST_CASE("CharacterController: a lift is ridden up and down, and jumped from")
{
    for (const float speed : { 3.0f, -3.0f, -8.0f })
    {
        CAPTURE(speed);
        HorizonWorld world;
        const Entity   lift   = addBlock(world, { 0.0f, -0.5f, 0.0f }, { 4.0f, 0.5f, 4.0f }, 0.0f, RigidBodyType::Kinematic);
        const uint32_t liftId = static_cast<uint32_t>(lift);
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 2.0f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 60);
        f.walk(0.0f, 5);

        const auto above = [&] { return f.at().y - world.registry().get<TransformComponent>(lift).position.y; };
        const float rest = above();
        phys.setVelocity(liftId, { 0.0f, speed, 0.0f });
        int   airborne = 0;
        float gap      = 0.0f;
        for (int i = 0; i < 60; ++i)
        {
            f.walk(0.0f);
            airborne += f.cc().isGrounded ? 0 : 1;
            gap = std::max(gap, std::abs(above() - rest));
        }
        INFO("largest gap ", gap, ", vertical speed ", f.cc().velocity.y);
        CHECK(airborne == 0);
        // Bodies have moved already when the characters are, so a rising deck
        // pushes the figure one step's rise ahead of itself.
        CHECK(gap < std::max(speed, 0.0f) * kStep + 0.01f);
        CHECK(std::abs(f.cc().velocity.y) < 0.01f);   // its own: standing is standing

        // It stops, and the figure stops with it instead of being thrown up.
        phys.setVelocity(liftId, {});
        for (int i = 0; i < 10; ++i) { f.walk(0.0f); airborne += f.cc().isGrounded ? 0 : 1; }
        CHECK(airborne == 0);

        // A jump is as high above the deck as on solid ground, whatever the lift does.
        phys.setVelocity(liftId, { 0.0f, speed, 0.0f });
        f.walk(0.0f);
        REQUIRE(phys.jumpCharacter(f.id));
        float peak = 0.0f;
        for (int i = 0; i < 40; ++i) { f.walk(0.0f); peak = std::max(peak, above() - rest); }
        INFO("jumped ", peak, " above the deck");
        CHECK(peak == doctest::Approx(1.3f).epsilon(0.1));
    }
}

// ─── Loose bodies ─────────────────────────────────────────────────────────────

TEST_CASE("CharacterController: a loose body lighter than the character neither carries nor throws it")
{
    // The character's own weight kicks such a body about. Riding that kick is a
    // feedback loop: off a 1 kg box it went metres high and through the floor.
    for (const float mass : { 1.0f, 5.0f, 20.0f })
    {
        CAPTURE(mass);
        HorizonWorld world;
        addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
        const Entity box = addBlock(world, { 0.0f, 0.25f, 0.0f }, { 0.6f, 0.25f, 0.6f }, 0.0f, RigidBodyType::Dynamic);
        world.registry().get<RigidBodyComponent>(box).mass = mass;
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.2f, 1.42f, 0.1f }) };   // set down on it
        phys.initialize(world);
        float highest = 0.0f, lowest = 10.0f, carried = 0.0f;
        for (int i = 0; i < 300; ++i)
        {
            f.walk(0.0f);
            highest = std::max(highest, f.at().y);
            lowest  = std::min(lowest,  f.at().y);
            carried = std::max(carried, glm::length(f.cc().groundVelocity));
        }
        INFO("y between ", lowest, " and ", highest, ", carried at up to ", carried, " m/s");
        CHECK(highest < 1.7f);   // the 1 kg box tips up as it is squeezed out: 1.67 before anything was carried, too
        CHECK(lowest > 0.85f);   // on the box or, when it slid away, on the floor
        CHECK(carried == 0.0f);
    }

    // A small ball kicked along: it touches the round underside, and was taken
    // for a share of the ground.
    HorizonWorld world;
    addBlock(world, { 0.0f, -0.5f, 0.0f }, { 60.0f, 0.5f, 20.0f });
    const Entity ball = addBlock(world, { 1.2f, 0.15f, 0.0f }, {}, 0.0f, RigidBodyType::Dynamic);
    world.registry().get<ColliderComponent>(ball).shape  = ColliderShape::Sphere;
    world.registry().get<ColliderComponent>(ball).radius = 0.15f;
    PhysicsWorld phys;
    Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 0.95f, 0.0f }) };
    phys.initialize(world);
    REQUIRE(f.fallToGround() < 60);
    float highest = 0.0f, carried = 0.0f;
    for (int i = 0; i < 180; ++i)
    {
        f.walk(3.0f);
        highest = std::max(highest, f.at().y);
        carried = std::max(carried, glm::length(f.cc().groundVelocity));
    }
    INFO("walked to ", f.at().x, ", up to y ", highest, ", carried at up to ", carried, " m/s");
    CHECK(highest < 0.9f + 0.4f);   // over the ball at most
    CHECK(carried == 0.0f);
    CHECK(f.at().x == doctest::Approx(9.0f).epsilon(0.1));
}

TEST_CASE("CharacterController: what falls on a jump stops it by its weight")
{
    const auto jump = [](float mass) {
        HorizonWorld world;
        addBlock(world, { 0.0f, -0.5f, 0.0f }, { 20.0f, 0.5f, 20.0f });
        const Entity ball = addBlock(world, { 0.02f, 4.5f, 0.0f }, {}, 0.0f, RigidBodyType::Dynamic);
        world.registry().get<RigidBodyComponent>(ball).mass  = mass;
        world.registry().get<ColliderComponent>(ball).shape  = ColliderShape::Sphere;
        world.registry().get<ColliderComponent>(ball).radius = 0.15f;
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 0.95f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 20);
        phys.setPosition(static_cast<uint32_t>(ball), { 0.02f, 4.5f, 0.0f });
        phys.setVelocity(static_cast<uint32_t>(ball), { 0.0f, -10.0f, 0.0f });
        REQUIRE(phys.jumpCharacter(f.id));
        const float from = f.at().y;
        glm::vec2 peakAndSpeed(from, 0.0f);
        for (int i = 0; i < 90; ++i)
        {
            f.walk(0.0f);
            peakAndSpeed.x = std::max(peakAndSpeed.x, f.at().y);
            peakAndSpeed.y = std::min(peakAndSpeed.y, f.cc().velocity.y);
        }
        return glm::vec2(peakAndSpeed.x - from, peakAndSpeed.y);
    };
    const glm::vec2 light = jump(0.4f), heavy = jump(700.0f);
    INFO("0.4 kg: ", light.x, " m high, fastest fall ", light.y, "; 700 kg: ", heavy.x, " m, ", heavy.y);
    CHECK(light.x > 0.8f);    // 1.3 m without the ball, which is in the way for a few steps
    CHECK(light.y > -6.0f);   // the fall from there, not the ball's 11 m/s
    CHECK(heavy.x < 0.8f);
}

TEST_CASE("CharacterController: a wall stops the ride off a moving deck, and nobody walks backwards")
{
    // With the planar speed written every step (MovementSystem), and set once.
    for (const bool written : { true, false })
    {
        CAPTURE(written);
        HorizonWorld world;
        addBlock(world, { 0.0f, -2.5f, 0.0f }, { 60.0f, 0.5f, 20.0f });
        const Entity deck = addBlock(world, { 0.0f, -0.5f, 0.0f }, { 3.0f, 0.5f, 3.0f }, 0.0f, RigidBodyType::Kinematic);
        addBlock(world, { 8.0f, 5.0f, 0.0f }, { 1.0f, 5.0f, 20.0f });   // the deck passes below it
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 2.5f, 1.0f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 60);
        const auto run = [&](int steps) {
            float slowest = 0.0f;
            for (int i = 0; i < steps; ++i)
            {
                if (written) f.walk(0.0f); else phys.step(world, kStep);
                slowest = std::min(slowest, f.cc().velocity.x);
            }
            return slowest;
        };
        phys.setVelocity(static_cast<uint32_t>(deck), { 5.0f, 0.0f, 0.0f });
        run(20);
        REQUIRE(phys.jumpCharacter(f.id));
        const float slowest = run(40);
        REQUIRE(f.at().x == doctest::Approx(6.65f).epsilon(0.02));   // up against the wall …
        REQUIRE_FALSE(f.cc().isGrounded);                            // … and in the air
        INFO("own speed at the wall ", slowest);
        CHECK(slowest == doctest::Approx(0.0f));
        CHECK(f.cc().groundVelocity.x == doctest::Approx(0.0f));

        phys.setVelocity(static_cast<uint32_t>(deck), {});
        phys.setPosition(static_cast<uint32_t>(deck), { -40.0f, -0.5f, 0.0f });
        run(90);
        REQUIRE(f.cc().isGrounded);
        const float x = f.at().x;
        run(60);
        CHECK(f.at().x == doctest::Approx(x));
    }
}

TEST_CASE("CharacterController: a crate on a moving deck is jumped onto as on a deck that lies still")
{
    // Its side is a wall touched in the air, but one that sails along: it stops
    // the character's own speed and leaves the ride.
    for (const float speed : { 0.0f, 5.0f, -5.0f })
    {
        CAPTURE(speed);
        HorizonWorld world;
        const Entity deck  = addBlock(world, { 0.0f, -0.5f, 0.0f }, { 10.0f, 0.5f, 3.0f }, 0.0f, RigidBodyType::Kinematic);
        const Entity crate = addBlock(world, { 3.0f, 0.5f, 0.0f }, { 1.0f, 0.5f, 1.0f }, 0.0f, RigidBodyType::Kinematic);
        PhysicsWorld phys;
        Figure f{ world, phys, buildDefaultPlayer(world, { 0.0f, 1.0f, 0.0f }) };
        phys.initialize(world);
        REQUIRE(f.fallToGround() < 60);
        for (const Entity e : { deck, crate }) phys.setVelocity(static_cast<uint32_t>(e), { speed, 0.0f, 0.0f });
        f.walk(3.0f, 60);   // up against it
        REQUIRE(phys.jumpCharacter(f.id));
        float slowest = speed;
        for (int i = 0; i < 90 && !f.cc().isGrounded; ++i)   // until it lands
        {
            f.walk(3.0f);
            slowest = std::abs(f.cc().groundVelocity.x) < std::abs(slowest) ? f.cc().groundVelocity.x : slowest;
        }
        INFO("least ride ", slowest, ", figure ", f.at().x - world.registry().get<TransformComponent>(crate).position.x,
             " from the crate's middle, y ", f.at().y);
        CHECK(slowest == doctest::Approx(speed));
        CHECK(phys.characterGround(f.id).entityId == static_cast<uint32_t>(crate));
    }
}
