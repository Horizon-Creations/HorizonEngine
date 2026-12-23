#include "doctest.h"
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/MovementSystem.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/EngineApi.h>
#include <Engine/Engine.h>
#include <Engine/Context.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MovementComponent.h>
#include <HorizonScene/Components/CharacterControllerComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>

namespace
{
	Entity makeMover(HorizonWorld& world)
	{
		const Entity e = world.createEntity("Mover");
		TransformComponent t; t.position = { 0.0f, 2.0f, 0.0f };
		world.addComponent(e, t);
		world.addComponent(e, CharacterControllerComponent{});
		ColliderComponent col;
		col.shape = ColliderShape::Capsule; col.radius = 0.35f; col.height = 1.8f;
		world.addComponent(e, col);
		world.addComponent(e, MovementComponent{});
		return e;
	}
}

TEST_CASE("MovementSystem: intent lasts exactly one frame")
{
	// move() reads like a verb, so one call must mean one frame of moving. If
	// the intent survived the tick, a single call would mean "walk forever" —
	// and the bug would look like a character that will not stop.
	HorizonWorld world;
	const Entity e = makeMover(world);

	HE::impl::Ctx c{ &world, nullptr, nullptr };
	HE::impl::locomotion::move(c, (HE::impl::Entity)e, { 1.0f, 0.0f, 0.0f });
	CHECK(world.registry().get<MovementComponent>(e).moveInput.x == doctest::Approx(1.0f));

	MovementSystem::update(world, nullptr, 0.016f);
	CHECK(world.registry().get<MovementComponent>(e).moveInput == glm::vec3(0.0f));
}

TEST_CASE("MovementSystem: two move calls in one frame add up")
{
	// A caller that adds "forward" and "strafe" separately means both, not the
	// last one — so the intent accumulates rather than being assigned.
	HorizonWorld world;
	const Entity e = makeMover(world);

	HE::impl::Ctx c{ &world, nullptr, nullptr };
	HE::impl::locomotion::move(c, (HE::impl::Entity)e, { 1.0f, 0.0f, 0.0f });
	HE::impl::locomotion::move(c, (HE::impl::Entity)e, { 0.0f, 0.0f, 1.0f });

	const auto& mv = world.registry().get<MovementComponent>(e);
	CHECK(mv.moveInput.x == doctest::Approx(1.0f));
	CHECK(mv.moveInput.z == doctest::Approx(1.0f));
}

TEST_CASE("MovementSystem: the vertical velocity is left to the physics")
{
	// The trap this exists for: writing a 0 into Y every frame does not stop a
	// character falling, it makes it sink at one gravity-step per tick. So the
	// system reads the controller's own Y back and preserves it — a character
	// walking off a ledge keeps accelerating downward.
	HorizonWorld world;
	// Ground, so the character has something to be supported by.
	{
		const Entity floor = world.createEntity("Floor");
		TransformComponent t; t.position = { 0.0f, -0.5f, 0.0f }; t.scale = { 20.0f, 1.0f, 20.0f };
		world.addComponent(floor, t);
		RigidBodyComponent rb; rb.type = RigidBodyType::Static;
		world.addComponent(floor, rb);
		ColliderComponent col;
		col.shape = ColliderShape::Box; col.halfExtents = { 10.0f, 0.5f, 10.0f };
		world.addComponent(floor, col);
	}
	const Entity e = makeMover(world);
	world.registry().get<TransformComponent>(e).position = { 0.0f, 12.0f, 0.0f };  // in the air

	PhysicsWorld phys;
	phys.initialize(world);

	HE::impl::Ctx c{ &world, &phys, nullptr };
	float lastFall = 0.0f;
	for (int i = 0; i < 20; ++i)
	{
		// Ask to walk sideways every frame — the horizontal request must not
		// touch the fall.
		HE::impl::locomotion::move(c, (HE::impl::Entity)e, { 1.0f, 0.0f, 0.0f });
		MovementSystem::update(world, &phys, PhysicsWorld::kFixedDt);
		phys.step(world, PhysicsWorld::kFixedDt);
		lastFall = world.registry().get<CharacterControllerComponent>(e).velocity.y;
	}
	// After a third of a second of falling, roughly -3 m/s. The number that
	// matters is that it ACCELERATED — a clobbered Y would sit near -0.16.
	CHECK(lastFall < -1.0f);
}

TEST_CASE("MovementSystem: a respawn that resets the velocity does not get the fall back")
{
	// The system reads the vertical speed back from the component, so a reset
	// that only reached Jolt was undone by the next tick.
	HorizonWorld world;
	const Entity e = makeMover(world);
	world.registry().get<TransformComponent>(e).position = { 0.0f, 100.0f, 0.0f };
	PhysicsWorld phys;
	phys.initialize(world);
	const auto id   = static_cast<uint32_t>(e);
	const auto tick = [&] {
		MovementSystem::update(world, &phys, PhysicsWorld::kFixedDt);
		phys.step(world, PhysicsWorld::kFixedDt);
	};
	const auto fall = [&] { return world.registry().get<CharacterControllerComponent>(e).velocity.y; };

	for (int i = 0; i < 60; ++i) tick();
	REQUIRE(fall() < -8.0f);
	REQUIRE(phys.setPosition(id, { 0.0f, 100.0f, 0.0f }, /*resetVelocity=*/true));
	tick();
	CHECK(fall() > -0.5f);

	for (int i = 0; i < 60; ++i) tick();
	REQUIRE(phys.setTransform(id, { 0.0f, 100.0f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), true));
	tick();
	CHECK(fall() > -0.5f);
}

TEST_CASE("Engine::Gameplay::Movement: the ground under a character, and a deck that carries it through the MovementSystem")
{
	HorizonWorld world;
	const Entity deck = world.createEntity("Deck");
	TransformComponent t; t.position = { 0.0f, -0.5f, 0.0f };
	world.addComponent(deck, t);
	RigidBodyComponent rb; rb.type = RigidBodyType::Kinematic; rb.collisionLayer = 4;
	world.addComponent(deck, rb);
	ColliderComponent col; col.halfExtents = { 10.0f, 0.5f, 10.0f }; col.surface = "Wood";
	world.addComponent(deck, col);
	const Entity e = makeMover(world);

	PhysicsWorld phys;
	phys.initialize(world);
	HE::impl::Ctx c{ &world, &phys, nullptr };
	const Engine::Entity figure(static_cast<uint32_t>(e));
	const auto sail = [&](int steps) {
		for (int i = 0; i < steps; ++i)
		{
			MovementSystem::update(world, &phys, PhysicsWorld::kFixedDt);
			phys.step(world, PhysicsWorld::kFixedDt);
		}
	};
	const auto apart = [&] {
		auto& reg = world.registry();
		return reg.get<TransformComponent>(e).position.x - reg.get<TransformComponent>(deck).position.x;
	};

	{
		Engine::detail::CallerScope scope(c);
		CHECK_FALSE(Engine::Gameplay::Movement::ground(figure).hit);   // still falling
		sail(60);
		const Engine::Physics::Query::RaycastHit g = figure.movement().ground();
		REQUIRE(g.hit);
		CHECK(g.entity.id() == static_cast<uint32_t>(deck));
		CHECK(g.normal.y == doctest::Approx(1.0f));
		CHECK(g.point.y == doctest::Approx(0.0f).epsilon(0.01));
		CHECK(g.layer == 4);
		CHECK(g.surface == "Wood");

		// The same three fields on a query, through every layer in between.
		const auto cast = Engine::Physics::Query::sphereCast({ 3.0f, 0.3f, 0.0f }, { 0.0f, -1.0f, 0.0f }, 0.5f, 5.0f);
		REQUIRE(cast.hit);
		CHECK(cast.depth == doctest::Approx(0.2f).epsilon(0.05));
		CHECK(cast.contact.y == doctest::Approx(0.0f).epsilon(0.01));
		CHECK(cast.surface == "Wood");

		phys.setVelocity(static_cast<uint32_t>(deck), { 4.0f, 0.0f, 0.0f });
		sail(1);
		const float offset = apart();
		sail(30);
		CHECK(apart() == doctest::Approx(offset).epsilon(0.01));
		CHECK(Engine::Gameplay::Movement::groundVelocity(figure).x == doctest::Approx(4.0f));
		CHECK(Engine::Gameplay::Movement::speed(figure) == doctest::Approx(0.0f));   // standing is not running
		REQUIRE(Engine::Gameplay::Locomotion::jump(figure));
		sail(30);
		CHECK_FALSE(Engine::Gameplay::Movement::isGrounded(figure));
		CHECK_FALSE(figure.movement().ground().hit);
		CHECK(figure.movement().groundVelocity().x == doctest::Approx(4.0f));
		CHECK(apart() == doctest::Approx(offset).epsilon(0.01));
	}

	// Without a caller there is no world and no physics: neutral answers.
	CHECK_FALSE(Engine::Gameplay::Movement::ground(figure).hit);
	CHECK(Engine::Gameplay::Movement::groundVelocity(figure) == Engine::Vec3(0.0f));
}

TEST_CASE("EngineApi movement.*: derived from the controller, not stored twice")
{
	// speed/grounded are computed on read. There is deliberately no second copy
	// on MovementComponent, so there is nothing that can go stale against the
	// character controller the physics writes back to.
	HorizonWorld world;
	const Entity e = makeMover(world);

	auto& cc = world.registry().get<CharacterControllerComponent>(e);
	cc.velocity   = { 3.0f, -9.0f, 4.0f };   // horizontal 5, falling
	cc.isGrounded = true;

	HE::impl::Ctx c{ &world, nullptr, nullptr };
	const auto id = (HE::impl::Entity)e;
	CHECK(HE::impl::movement::speed(c, id) == doctest::Approx(5.0f));          // ignores Y
	CHECK(HE::impl::movement::verticalSpeed(c, id) == doctest::Approx(-9.0f));
	CHECK(HE::impl::movement::isGrounded(c, id));
	CHECK(HE::impl::movement::velocity(c, id).y == doctest::Approx(-9.0f));

	// An entity with no character controller answers neutrally instead of
	// crashing — the same tolerance every other row has.
	const Entity bare = world.createEntity("Bare");
	world.addComponent(bare, TransformComponent{});
	CHECK(HE::impl::movement::speed(c, (HE::impl::Entity)bare) == doctest::Approx(0.0f));
	CHECK_FALSE(HE::impl::movement::isGrounded(c, (HE::impl::Entity)bare));
}

TEST_CASE("EngineApi movement.*: forward/right are in the character's own frame")
{
	// What a 2D blend space wants. Doing it here keeps the trigonometry out of
	// every animator graph that needs it.
	HorizonWorld world;
	const Entity e = makeMover(world);
	auto& reg = world.registry();

	reg.get<CharacterControllerComponent>(e).velocity = { 0.0f, 0.0f, -4.0f };  // due -Z

	HE::impl::Ctx c{ &world, nullptr, nullptr };
	const auto id = (HE::impl::Entity)e;

	// Facing default (-Z): travelling -Z is straight forward.
	CHECK(HE::impl::movement::forwardAmount(c, id) == doctest::Approx(4.0f));
	CHECK(HE::impl::movement::rightAmount(c, id)   == doctest::Approx(0.0f).epsilon(0.01));

	// Turned 90°: the same world velocity is now pure strafe.
	reg.get<TransformComponent>(e).rotation.y = 90.0f;
	CHECK(HE::impl::movement::forwardAmount(c, id) == doctest::Approx(0.0f).epsilon(0.01));
	CHECK(std::abs(HE::impl::movement::rightAmount(c, id)) == doctest::Approx(4.0f).epsilon(0.01));
}

TEST_CASE("EngineApi movement.*: forward/right use the WORLD facing under a rotated parent")
{
	// The child's own rotation is zero, but its parent is turned 90°: in the
	// world it faces sideways, so a -Z velocity is strafe, not forward.
	HorizonWorld world;
	const Entity e = makeMover(world);
	const Entity parent = world.createEntity("Parent");
	world.addComponent(parent, TransformComponent{});
	world.registry().get<TransformComponent>(parent).rotation.y = 90.0f;
	REQUIRE(world.reparentEntity(e, parent));
	world.registry().get<CharacterControllerComponent>(e).velocity = { 0.0f, 0.0f, -4.0f };

	HE::impl::Ctx c{ &world, nullptr, nullptr };
	const auto id = (HE::impl::Entity)e;
	CHECK(HE::impl::movement::forwardAmount(c, id) == doctest::Approx(0.0f).epsilon(0.01));
	CHECK(std::abs(HE::impl::movement::rightAmount(c, id)) == doctest::Approx(4.0f).epsilon(0.01));
}
