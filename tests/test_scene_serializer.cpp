#include "doctest.h"
#include "TestFsUtil.h"
#include <chrono>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/SceneJsonParse.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/MovementComponent.h>
#include <HorizonScene/Components/NetworkComponent.h>
#include <HorizonScene/Components/LightComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/JointComponent.h>
#include <HorizonScene/Components/ScriptComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/EnvironmentLightComponent.h>
#include <HorizonScene/EnvironmentPush.h>   // HE::makeEnvironmentSettings
#include <HorizonScene/EngineApi.h>         // HE_ENV_FIELDS_* — the Environment field list
#include <HorizonScene/Components/AnimatorStateMachineComponent.h>
#include <HorizonScene/Components/AnimatorComponent.h>
#include <HorizonScene/Components/AnimatorBlendComponent.h>
#include <HorizonScene/Components/RootMotionComponent.h>
#include <HorizonScene/Components/AnimationLayerComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/Components/PropertyAnimatorComponent.h>
#include <HorizonScene/Components/NavMeshComponent.h>
#include <HorizonScene/Components/WaterObstacleComponent.h>
#include <HorizonScene/Components/NavAgentComponent.h>
// The remaining component types, for the every-component round-trip below.
#include <HorizonScene/Components/Transform2DComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/CharacterControllerComponent.h>
#include <HorizonScene/Components/WeatherComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/AudioSourceComponent.h>
#include <HorizonScene/Components/AudioListenerComponent.h>
#include <HorizonScene/Components/ParticleSystemComponent.h>
#include <HorizonScene/Components/LODComponent.h>
#include <HorizonScene/Components/PrefabInstanceComponent.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/UICanvasComponent.h>
#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UITextComponent.h>
#include <HorizonScene/Components/UIImageComponent.h>
#include <HorizonScene/Components/UIButtonComponent.h>
#include <HorizonScene/Components/WorldWidgetComponent.h>
#include <HorizonScene/Components/InactiveComponent.h>
#include <HorizonScene/EntityActive.h>
#include <UIWidget/UIWidgetTree.h>           // UICanvasScaleMode
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace
{
	// Builds a small scene with every serialised component type.
	HE::UUID populate(HorizonWorld& world)
	{
		Entity cube = world.createEntity("Cube");
		TransformComponent t;
		t.position = { 1.0f, 2.0f, 3.0f };
		t.rotation = { 0.0f, 45.0f, 0.0f };
		t.scale    = { 2.0f, 2.0f, 2.0f };
		world.addComponent(cube, t);

		MeshComponent m;
		m.meshAssetId = HE::UUID::generate();
		m.castsShadow = false;
		world.addComponent(cube, m);

		Entity cam = world.createEntity("Camera");
		world.addComponent(cam, TransformComponent{});
		CameraComponent c;
		c.fovDegrees = 75.0f;
		c.isMain     = true;
		world.addComponent(cam, c);

		Entity sun = world.createEntity("Sun");
		world.addComponent(sun, TransformComponent{});
		LightComponent l;
		l.type        = LightType::Directional;
		l.intensity   = 3.5f;
		l.castsShadow = true;
		world.addComponent(sun, l);

		RigidBodyComponent rb;
		rb.type = RigidBodyType::Dynamic;
		rb.mass = 12.5f;
		world.addComponent(cube, rb);

		ScriptComponent sc;
		sc.scriptAssetId = HE::UUID::generate();
		sc.moduleName    = "spinner";
		ScriptPropValue spd; spd.type = ScriptPropType::Float; spd.f = 3.5f;
		ScriptPropValue lv;  lv.type  = ScriptPropType::Int;   lv.i  = 5;
		ScriptPropValue vis; vis.type = ScriptPropType::Bool;   vis.b = true;
		ScriptPropValue tag; tag.type = ScriptPropType::String; tag.s = "hero";
		sc.properties["speed"]   = spd;
		sc.properties["lives"]   = lv;
		sc.properties["visible"] = vis;
		sc.properties["tag"]     = tag;
		world.addComponent(cube, sc);

		return m.meshAssetId;
	}

	void verify(HorizonWorld& world, const HE::UUID& meshId)
	{
		auto& reg = world.registry();

		int cubes = 0, cams = 0, lights = 0;
		for (auto [e, t, m] : reg.view<TransformComponent, MeshComponent>().each())
		{
			++cubes;
			CHECK(t.position.x == doctest::Approx(1.0f));
			CHECK(t.rotation.y == doctest::Approx(45.0f));
			CHECK(t.scale.z    == doctest::Approx(2.0f));
			CHECK(m.meshAssetId == meshId);
			CHECK_FALSE(m.castsShadow);

			auto* rb = reg.try_get<RigidBodyComponent>(e);
			REQUIRE(rb != nullptr);
			CHECK(rb->type == RigidBodyType::Dynamic);
			CHECK(rb->mass == doctest::Approx(12.5f));

			auto* sc = reg.try_get<ScriptComponent>(e);
			REQUIRE(sc != nullptr);
			CHECK(sc->moduleName == "spinner");
			REQUIRE(sc->properties.count("speed"));
			CHECK(sc->properties.at("speed").type == ScriptPropType::Float);
			CHECK(sc->properties.at("speed").f == doctest::Approx(3.5f));
			REQUIRE(sc->properties.count("lives"));
			CHECK(sc->properties.at("lives").type == ScriptPropType::Int);
			CHECK(sc->properties.at("lives").i == 5);
			REQUIRE(sc->properties.count("visible"));
			CHECK(sc->properties.at("visible").type == ScriptPropType::Bool);
			CHECK(sc->properties.at("visible").b == true);
			REQUIRE(sc->properties.count("tag"));
			CHECK(sc->properties.at("tag").type == ScriptPropType::String);
			CHECK(sc->properties.at("tag").s == "hero");
		}
		for (auto [e, c] : reg.view<CameraComponent>().each())
		{
			++cams;
			CHECK(c.fovDegrees == doctest::Approx(75.0f));
			CHECK(c.isMain);
		}
		for (auto [e, l] : reg.view<LightComponent>().each())
		{
			if (reg.all_of<EnvironmentLightComponent>(e)) continue; // skip built-in sun/moon
			++lights;
			CHECK(l.type == LightType::Directional);
			CHECK(l.intensity == doctest::Approx(3.5f));
			CHECK(l.castsShadow);
		}
		CHECK(cubes  == 1);
		CHECK(cams   == 1);
		CHECK(lights == 1);
	}
}

TEST_CASE("SceneSerializer JSON round-trip with components")
{
	const fs::path file = fs::temp_directory_path() / "he_test_scene.hescene";

	HorizonWorld world;
	const HE::UUID meshId = populate(world);

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	verify(loaded, meshId);

	he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer binary round-trip with components")
{
	const fs::path file = fs::temp_directory_path() / "he_test_scene.hescene_bin";

	HorizonWorld world;
	const HE::UUID meshId = populate(world);

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::Binary));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::Binary));
	verify(loaded, meshId);

	he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer round-trips per-entity material param overrides")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_paramov.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Overridden");
		MaterialComponent mc;
		mc.materialAssetId = HE::UUID::generate();
		MaterialParamOverride a; a.name = "K";    a.value[0] = 0.42f;
		MaterialParamOverride b; b.name = "Tint"; b.value[0] = 0.1f; b.value[1] = 0.2f; b.value[2] = 0.3f; b.value[3] = 1.0f;
		mc.paramOverrides = { a, b };
		world.registry().emplace<MaterialComponent>(e, mc);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		// Find the sole entity with a MaterialComponent and check its overrides.
		bool found = false;
		for (auto [le, lm] : loaded.registry().view<MaterialComponent>().each())
		{
			found = true;
			REQUIRE(lm.paramOverrides.size() == 2);
			CHECK(lm.paramOverrides[0].name == "K");
			CHECK(lm.paramOverrides[0].value[0] == doctest::Approx(0.42f));
			CHECK(lm.paramOverrides[1].name == "Tint");
			CHECK(lm.paramOverrides[1].value[3] == doctest::Approx(1.0f));
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips per-slot material overrides and writes none when none is set")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_slotov.hescene";
		HorizonWorld world;
		const HE::UUID slot2 = HE::UUID::generate();
		{
			auto e = world.createEntity("SlotOverridden");
			MaterialComponent mc;
			mc.materialAssetId = HE::UUID::generate();
			// Slot 0 untouched, slot 2 overridden, trailing nulls get trimmed.
			mc.slotOverrides = { HE::UUID{}, HE::UUID{}, slot2, HE::UUID{} };
			world.registry().emplace<MaterialComponent>(e, mc);
		}
		{
			auto e = world.createEntity("Plain");
			MaterialComponent mc;
			mc.materialAssetId = HE::UUID::generate();
			mc.slotOverrides   = { HE::UUID{}, HE::UUID{} }; // all null = nothing to write
			world.registry().emplace<MaterialComponent>(e, mc);
		}

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		int seen = 0;
		for (auto [le, lm] : loaded.registry().view<MaterialComponent>().each())
		{
			++seen;
			const auto* name = loaded.registry().try_get<NameComponent>(le);
			REQUIRE(name != nullptr);
			if (name->name == "SlotOverridden")
			{
				REQUIRE(lm.slotOverrides.size() == 3);   // trimmed to the last set slot
				CHECK(lm.slotOverrides[0] == HE::UUID{});
				CHECK(lm.slotOverrides[2] == slot2);
				CHECK(lm.slotOverride(2) == slot2);
				CHECK(lm.slotOverride(7) == HE::UUID{}); // off the end = not overridden
				CHECK(lm.slotOverride(-1) == HE::UUID{});
				CHECK(lm.hasSlotOverride());
			}
			else
			{
				CHECK(lm.slotOverrides.empty());          // a list of nulls is not written
				CHECK_FALSE(lm.hasSlotOverride());
			}
		}
		CHECK(seen == 2);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips AnimatorStateMachineComponent (asset reference + per-entity runtime state)")
{
	// The graph itself (states/transitions/default params) lives in the
	// referenced AnimatorStateMachineAsset (see ContentManager tests for that
	// round-trip) — SceneSerializer only owns the per-entity runtime slice:
	// which asset, which state it's currently in, and live param overrides.
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_animsm.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Character");

		AnimatorStateMachineComponent sm;
		sm.stateMachineAssetId = HE::UUID::generate();
		sm.params["speed"] = 1.5f;
		sm.currentStateName = "Idle";
		world.registry().emplace<AnimatorStateMachineComponent>(e, sm);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lsm] : loaded.registry().view<AnimatorStateMachineComponent>().each())
		{
			found = true;
			CHECK(lsm.stateMachineAssetId == sm.stateMachineAssetId);
			REQUIRE(lsm.params.count("speed"));
			CHECK(lsm.params.at("speed") == doctest::Approx(1.5f));
			CHECK(lsm.currentStateName == "Idle");
			CHECK_FALSE(lsm.legacy.hasData);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer stages a legacy inline state machine (pre-asset format) for migration, auto-assigning ids")
{
	// Scenes saved before Forts. 71 (this asset conversion) had the whole graph
	// INLINE on the component, no "stateMachineAsset" key, states with no id/x/y
	// at all. There's no code path left that WRITES that shape any more (the
	// component doesn't have states/transitions fields to write), so build it by
	// hand-rewriting a freshly saved file's "animstatemachine" block — same
	// technique as testing any other hand-edited/ancient save file.
	const fs::path file = fs::temp_directory_path() / "he_test_animsm_legacy.hescene";
	{
		HorizonWorld world;
		auto e = world.createEntity("Character");
		world.registry().emplace<AnimatorStateMachineComponent>(e);
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		REQUIRE(scene.contains("entities"));
		REQUIRE(!scene["entities"].empty());

		nlohmann::json legacyStates = nlohmann::json::array();
		for (const char* name : { "Idle", "Walk", "Run", "Jump", "Fall" }) // no "id"/"x"/"y" at all
			legacyStates.push_back({ { "name", name }, { "looping", true } });
		nlohmann::json legacyTransitions = nlohmann::json::array();
		legacyTransitions.push_back({ { "fromState", "Idle" }, { "toState", "Walk" },
		                              { "paramName", "speed" }, { "op", 0 },
		                              { "threshold", 0.1f }, { "duration", 0.25f } });

		scene["entities"][0]["components"]["animstatemachine"] = {
			{ "states",           legacyStates },
			{ "transitions",      legacyTransitions },
			{ "params",           { { "speed", 1.5f } } },
			{ "currentStateName", "Idle" },
		};
		std::ofstream out(file);
		out << scene.dump();
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	bool found = false;
	for (auto [le, lsm] : loaded.registry().view<AnimatorStateMachineComponent>().each())
	{
		found = true;
		CHECK(lsm.stateMachineAssetId == HE::UUID{}); // not migrated yet — needs
		                                               // AnimationStateMachineSystem::update + a ContentManager
		REQUIRE(lsm.legacy.hasData);
		REQUIRE(lsm.legacy.states.size() == 5);
		// Every id must now be non-zero and unique.
		std::vector<int> ids;
		for (const auto& s : lsm.legacy.states) { CHECK(s.id != 0); ids.push_back(s.id); }
		std::sort(ids.begin(), ids.end());
		CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end()); // no duplicates
		// Simple grid auto-layout: 4 columns, 200/150-unit spacing, first 4 in row 0.
		CHECK(lsm.legacy.states[0].x == doctest::Approx(0.0f));
		CHECK(lsm.legacy.states[0].y == doctest::Approx(0.0f));
		CHECK(lsm.legacy.states[3].x == doctest::Approx(600.0f));
		CHECK(lsm.legacy.states[3].y == doctest::Approx(0.0f));
		CHECK(lsm.legacy.states[4].x == doctest::Approx(0.0f));
		CHECK(lsm.legacy.states[4].y == doctest::Approx(150.0f));

		REQUIRE(lsm.legacy.transitions.size() == 1);
		CHECK(lsm.legacy.transitions[0].fromState == "Idle");
		CHECK(lsm.legacy.transitions[0].toState   == "Walk");
		CHECK(lsm.legacy.transitions[0].paramName == "speed");
		CHECK(lsm.legacy.transitions[0].op == HE::TransitionOp::Greater);
		CHECK(lsm.legacy.transitions[0].threshold == doctest::Approx(0.1f));
		CHECK(lsm.legacy.transitions[0].duration  == doctest::Approx(0.25f));

		REQUIRE(lsm.legacy.params.count("speed"));
		CHECK(lsm.legacy.params.at("speed") == doctest::Approx(1.5f));
		CHECK(lsm.legacy.currentStateName == "Idle");
	}
	CHECK(found);
	he_test::removeQuiet(file);
}

TEST_CASE("A legacy transition with an out-of-range op loads as a valid enumerator")
{
	// Regression: the legacy inline-component path cast `op` straight to
	// TransitionOp. A scene from a newer editor — or a hand-edit — could therefore
	// put a value with NO enumerator into the component, which
	// AnimationStateMachineSystem then switch()es on. Both readers now go through
	// HE::transitionOpFromInt (AnimatorStateMachineGraph.h), which clamps unknown
	// ops to the field's default (Greater), the same value an absent key yields.
	const fs::path file = fs::temp_directory_path() / "he_test_animsm_badop.hescene";
	{
		HorizonWorld world;
		auto e = world.createEntity("Character");
		world.registry().emplace<AnimatorStateMachineComponent>(e);
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		REQUIRE(scene.contains("entities"));
		REQUIRE(!scene["entities"].empty());

		nlohmann::json transitions = nlohmann::json::array();
		// 3 is one past Equal; 99 and -1 are the hand-edit / corruption cases.
		for (int badOp : { 3, 99, -1 })
			transitions.push_back({ { "fromState", "Idle" }, { "toState", "Walk" },
			                        { "paramName", "speed" }, { "op", badOp },
			                        { "threshold", 0.1f }, { "duration", 0.25f } });
		// One valid op alongside them, so the guard is shown to pass those through.
		transitions.push_back({ { "fromState", "Walk" }, { "toState", "Idle" },
		                        { "paramName", "speed" }, { "op", (int)HE::TransitionOp::Equal },
		                        { "threshold", 0.0f }, { "duration", 0.1f } });

		scene["entities"][0]["components"]["animstatemachine"] = {
			{ "states",      nlohmann::json::array({ { { "name", "Idle" } }, { { "name", "Walk" } } }) },
			{ "transitions", transitions },
		};
		std::ofstream out(file);
		out << scene.dump();
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	bool found = false;
	for (auto [le, lsm] : loaded.registry().view<AnimatorStateMachineComponent>().each())
	{
		found = true;
		REQUIRE(lsm.legacy.transitions.size() == 4);
		for (size_t i = 0; i < 3; ++i)
		{
			// Not merely "some value" — every op must be a real enumerator, and the
			// out-of-range ones specifically fall back to the default.
			const HE::TransitionOp op = lsm.legacy.transitions[i].op;
			CHECK((op == HE::TransitionOp::Greater || op == HE::TransitionOp::Less ||
			       op == HE::TransitionOp::Equal));
			CHECK(op == HE::TransitionOp::Greater);
		}
		CHECK(lsm.legacy.transitions[3].op == HE::TransitionOp::Equal); // valid op survives
	}
	CHECK(found);
	he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer round-trips SkeletalMeshComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_skeletalmesh.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Character");

		SkeletalMeshComponent sk;
		sk.meshAssetId     = HE::UUID::generate();
		sk.visible         = false;
		sk.castsShadow     = false;
		sk.receivesShadow  = false;
		world.registry().emplace<SkeletalMeshComponent>(e, sk);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lsk] : loaded.registry().view<SkeletalMeshComponent>().each())
		{
			found = true;
			CHECK(lsk.meshAssetId == sk.meshAssetId);
			CHECK(lsk.visible        == false);
			CHECK(lsk.castsShadow    == false);
			CHECK(lsk.receivesShadow == false);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips AnimatorComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_animator.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Character");

		AnimatorComponent an;
		an.clipAssetId   = HE::UUID::generate();
		an.playbackTime  = 1.25f;
		an.playbackSpeed = 2.0f;
		an.looping       = false;
		an.playing       = false;
		world.registry().emplace<AnimatorComponent>(e, an);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lan] : loaded.registry().view<AnimatorComponent>().each())
		{
			found = true;
			CHECK(lan.clipAssetId == an.clipAssetId);
			CHECK(lan.playbackTime  == doctest::Approx(1.25f));
			CHECK(lan.playbackSpeed == doctest::Approx(2.0f));
			CHECK(lan.looping == false);
			CHECK(lan.playing == false);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips AnimatorBlendComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_animatorblend.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Character");

		AnimatorBlendComponent ab;
		ab.clipAId       = HE::UUID::generate();
		ab.clipBId       = HE::UUID::generate();
		ab.blendAlpha    = 0.75f;
		ab.playbackTime  = 3.5f;
		ab.playbackSpeed = 0.5f;
		ab.looping       = false;
		ab.playing       = false;
		world.registry().emplace<AnimatorBlendComponent>(e, ab);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lab] : loaded.registry().view<AnimatorBlendComponent>().each())
		{
			found = true;
			CHECK(lab.clipAId == ab.clipAId);
			CHECK(lab.clipBId == ab.clipBId);
			CHECK(lab.blendAlpha    == doctest::Approx(0.75f));
			CHECK(lab.playbackTime  == doctest::Approx(3.5f));
			CHECK(lab.playbackSpeed == doctest::Approx(0.5f));
			CHECK(lab.looping == false);
			CHECK(lab.playing == false);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips RootMotionComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_rootmotion.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Character");

		RootMotionComponent rm;
		// Every field away from its default, so a mistyped JSON key shows up as a
		// value that fell back rather than as a value that happened to match.
		rm.mode = RootMotionComponent::Mode::CharacterController;
		rm.options.rootJointName        = "Hips";
		rm.options.extractTranslationXZ = false;
		rm.options.extractTranslationY  = true;
		rm.options.extractYaw           = false;
		rm.options.lock                 = HE::RootMotionLock::TranslationOnly;
		world.registry().emplace<RootMotionComponent>(e, rm);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lrm] : loaded.registry().view<RootMotionComponent>().each())
		{
			found = true;
			CHECK(lrm.mode == RootMotionComponent::Mode::CharacterController);
			CHECK(lrm.options.rootJointName        == "Hips");
			CHECK(lrm.options.extractTranslationXZ == false);
			CHECK(lrm.options.extractTranslationY  == true);
			CHECK(lrm.options.extractYaw           == false);
			CHECK(lrm.options.lock == HE::RootMotionLock::TranslationOnly);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer: an out-of-range root motion mode loads as Off, not as a mode")
{
	// A file from a newer editor, or a hand-edit. Casting the int blind gives an
	// enum with no enumerator, which passes `!= Off` and then fails
	// `== Transform` — landing in the character-controller branch by accident.
	const fs::path file = fs::temp_directory_path() / "he_test_rootmotion_bad.hescene";
	{
		HorizonWorld world;
		auto e = world.createEntity("Character");
		RootMotionComponent rm; rm.mode = RootMotionComponent::Mode::Transform;
		world.registry().emplace<RootMotionComponent>(e, rm);
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}

	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		REQUIRE(scene.contains("entities"));
		bool patched = false;
		for (auto& ent : scene["entities"])
		{
			if (!ent.contains("components") || !ent["components"].contains("rootmotion")) continue;
			ent["components"]["rootmotion"]["mode"] = 99;
			patched = true;
		}
		REQUIRE(patched);
		std::ofstream out(file); out << scene.dump(4);
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	bool found = false;
	for (auto [le, lrm] : loaded.registry().view<RootMotionComponent>().each())
	{
		found = true;
		CHECK(lrm.mode == RootMotionComponent::Mode::Off);
	}
	CHECK(found);
	he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer round-trips PropertyAnimatorComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_propertyanimator.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Door");

		PropertyAnimatorComponent pa;
		pa.clipId        = HE::UUID::generate();
		pa.playbackTime  = 0.4f;
		pa.playbackSpeed = 1.5f;
		pa.looping       = false;
		pa.playing       = false;
		world.registry().emplace<PropertyAnimatorComponent>(e, pa);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lpa] : loaded.registry().view<PropertyAnimatorComponent>().each())
		{
			found = true;
			CHECK(lpa.clipId == pa.clipId);
			CHECK(lpa.playbackTime  == doctest::Approx(0.4f));
			CHECK(lpa.playbackSpeed == doctest::Approx(1.5f));
			CHECK(lpa.looping == false);
			CHECK(lpa.playing == false);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips NavMeshComponent (config + geometry, re-bakes on load)")
{
	// Flat 10x10 floor in the XZ plane — same shape used by test_navigation.cpp's
	// makeFlatFloor, small enough to bake instantly and exercise a real re-bake.
	NavMeshGeometry geo;
	geo.verts = {
		-5.0f, 0.0f,  5.0f,
		 5.0f, 0.0f,  5.0f,
		 5.0f, 0.0f, -5.0f,
		-5.0f, 0.0f, -5.0f,
	};
	geo.tris = { 0, 1, 2, 0, 2, 3 };

	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_navmesh.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Ground");

		NavMeshComponent nm;
		nm.config.cellSize          = 0.5f;
		nm.config.cellHeight        = 0.25f;
		nm.config.walkableHeight    = 1.8f;
		nm.config.walkableClimb     = 0.5f;
		nm.config.walkableRadius    = 0.4f;
		nm.config.maxSlope          = 30.0f;
		nm.config.maxEdgeLen        = 10.0f;
		nm.config.maxSimplification = 1.0f;
		nm.config.minRegionArea     = 6.0f;
		nm.config.mergeRegionArea   = 15.0f;
		nm.config.detailSampleDist  = 5.0f;
		nm.config.detailMaxError    = 0.8f;
		nm.geometry = geo;
		world.registry().emplace<NavMeshComponent>(e, nm);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lnm] : loaded.registry().view<NavMeshComponent>().each())
		{
			found = true;
			CHECK(lnm.config.cellSize          == doctest::Approx(0.5f));
			CHECK(lnm.config.cellHeight        == doctest::Approx(0.25f));
			CHECK(lnm.config.walkableHeight    == doctest::Approx(1.8f));
			CHECK(lnm.config.walkableClimb     == doctest::Approx(0.5f));
			CHECK(lnm.config.walkableRadius    == doctest::Approx(0.4f));
			CHECK(lnm.config.maxSlope          == doctest::Approx(30.0f));
			CHECK(lnm.config.maxEdgeLen        == doctest::Approx(10.0f));
			CHECK(lnm.config.maxSimplification == doctest::Approx(1.0f));
			CHECK(lnm.config.minRegionArea     == doctest::Approx(6.0f));
			CHECK(lnm.config.mergeRegionArea   == doctest::Approx(15.0f));
			CHECK(lnm.config.detailSampleDist  == doctest::Approx(5.0f));
			CHECK(lnm.config.detailMaxError    == doctest::Approx(0.8f));

			REQUIRE(lnm.geometry.verts.size() == geo.verts.size());
			for (size_t i = 0; i < geo.verts.size(); ++i)
				CHECK(lnm.geometry.verts[i] == doctest::Approx(geo.verts[i]));
			REQUIRE(lnm.geometry.tris == geo.tris);

			// navMesh/navQuery aren't persisted — SceneSerializer re-bakes from the
			// restored geometry on load, so a loaded scene has a working NavMesh.
			CHECK((bool)lnm.navMesh);
			CHECK(!lnm.isDirty);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("SceneSerializer round-trips NavAgentComponent")
{
	for (SerializeFormat fmt : { SerializeFormat::JSON, SerializeFormat::Binary })
	{
		const fs::path file = fs::temp_directory_path() / "he_test_navagent.hescene";
		HorizonWorld world;
		auto e = world.createEntity("Enemy");

		NavAgentComponent na;
		na.targetPos    = { 4.0f, 0.0f, -2.0f };
		na.speed        = 6.0f;
		na.stoppingDist = 0.5f;
		world.registry().emplace<NavAgentComponent>(e, na);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, fmt));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, fmt));

		bool found = false;
		for (auto [le, lna] : loaded.registry().view<NavAgentComponent>().each())
		{
			found = true;
			CHECK(lna.targetPos.x == doctest::Approx(4.0f));
			CHECK(lna.targetPos.y == doctest::Approx(0.0f));
			CHECK(lna.targetPos.z == doctest::Approx(-2.0f));
			CHECK(lna.speed        == doctest::Approx(6.0f));
			CHECK(lna.stoppingDist == doctest::Approx(0.5f));
			// Runtime path state is not persisted — always reset on load.
			CHECK(lna.path.empty());
			CHECK(!lna.hasPath);
			CHECK(!lna.moving);
		}
		CHECK(found);
		he_test::removeQuiet(file);
	}
}

TEST_CASE("World root identity survives round-trip with children")
{
	// Regression: entt's view iterates in reverse-creation order, so the root is
	// serialised LAST. The loader must map the root by parent==null, not by
	// position — otherwise it renamed the root to the first child and shredded the
	// hierarchy on every save/load and undo.
	const fs::path file = fs::temp_directory_path() / "he_test_root.hescene";

	HorizonWorld world;
	world.createEntity("Alpha");
	world.createEntity("Beta");
	world.createEntity("Gamma"); // root ("World", id 0) is now created first → serialised last

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	auto& lreg = loaded.registry();
	Entity root = loaded.rootEntity();
	CHECK(lreg.get<NameComponent>(root).name == "World"); // not renamed to a child
	auto& rHier = lreg.get<HierarchyComponent>(root);
	int sceneChildren = 0;
	for (Entity c : rHier.children)
	{
		CHECK(lreg.get<HierarchyComponent>(c).parent == root);
		if (!lreg.all_of<EnvironmentLightComponent>(c)) ++sceneChildren; // exclude built-in sun/moon
	}
	CHECK(sceneChildren == 3); // Alpha/Beta/Gamma reparented to root

	he_test::removeQuiet(file);
}

TEST_CASE("EnvironmentComponent round-trips on a dedicated Sky entity")
{
	const fs::path file = fs::temp_directory_path() / "he_test_env.hescene";

	HorizonWorld world;
	world.createEntity("Decoy"); // ensure the root is not the only/first entity
	const Entity sky = world.addSky(); // Sky is its own entity now, not a root component
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	env.dayNightCycle  = true;
	env.timeOfDay      = 0.73f;
	env.autoAdvance    = true;
	env.cycleSeconds   = 42.0f;
	env.sunIntensity   = 3.5f;
	env.cloudCoverage  = 0.8f;
	env.fogDensity     = 0.05f;
	env.auroraIntensity = 0.6f;
	env.nebulaColor    = glm::vec3(0.1f, 0.2f, 0.3f);

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const Entity lsky = loaded.environmentEntity();
	REQUIRE((lsky != entt::null));
	CHECK(lsky != loaded.rootEntity()); // dedicated entity, not the World root
	const auto& le = loaded.registry().get<EnvironmentComponent>(lsky);
	CHECK(le.dayNightCycle  == true);
	CHECK(le.timeOfDay      == doctest::Approx(0.73f));
	CHECK(le.autoAdvance    == true);
	CHECK(le.cycleSeconds   == doctest::Approx(42.0f));
	CHECK(le.sunIntensity   == doctest::Approx(3.5f));
	CHECK(le.cloudCoverage  == doctest::Approx(0.8f));
	CHECK(le.fogDensity     == doctest::Approx(0.05f));
	CHECK(le.auroraIntensity == doctest::Approx(0.6f));
	CHECK(le.nebulaColor.b  == doctest::Approx(0.3f));

	he_test::removeQuiet(file);
}

namespace
{
	// Entities named `name` carrying a directional LightComponent, split by whether
	// they are the engine's built-in environment lights or ordinary scene lights.
	struct LightCensus { int builtin = 0; int ordinary = 0; };

	LightCensus censusOf(HorizonWorld& world, const char* name)
	{
		LightCensus c;
		auto& reg = world.registry();
		for (auto [e, n, l] : reg.view<NameComponent, LightComponent>().each())
		{
			if (n.name != name || l.type != LightType::Directional) continue;
			if (reg.all_of<EnvironmentLightComponent>(e)) ++c.builtin;
			else                                          ++c.ordinary;
		}
		return c;
	}
}

// A "Save as Prefab" or a collaboration create-publish on the Sky (or a Landscape)
// used to walk its children unfiltered. Neither marker component is serialised, so
// the copy came back as an ORDINARY entity nothing owns: a "Sun" at full intensity
// that the day-night pass never dims — the night-time white-out — and frozen
// duplicates of the terrain. Worse, that copy IS serialisable, so it multiplied on
// every further save/load round-trip.
TEST_CASE("Subtree serialisation skips the engine's own generated entities")
{
	HorizonWorld world;
	const Entity sky = world.addSky(); // creates the built-in Sun + Moon children
	REQUIRE(censusOf(world, "Sun").builtin == 1);

	SceneSerializer ser;
	const std::vector<uint8_t> blob = ser.serializeSubtree(world, sky);

	// Instantiating the blob must not smuggle a second sun/moon into the world.
	HorizonWorld target;
	target.addSky();
	ser.instantiatePrefab(target, blob);
	CHECK(censusOf(target, "Sun").ordinary  == 0);
	CHECK(censusOf(target, "Moon").ordinary == 0);
	CHECK(censusOf(target, "Sun").builtin   == 1);
	CHECK(censusOf(target, "Moon").builtin  == 1);
}

// Scenes damaged before that fix are on disk already. Loading one adopts the copy
// as the role's single built-in light instead of leaving it as a second, undimmed
// directional light.
TEST_CASE("Loading a scene with duplicated Sun/Moon copies heals it")
{
	const fs::path file = fs::temp_directory_path() / "he_test_dup_sun.hescene";

	// Build the damaged shape by hand: a Sky whose children are ORDINARY lights
	// named Sun/Moon (exactly what such a scene file deserialises into).
	{
		HorizonWorld world;
		const Entity sky = world.addSky();
		for (const char* name : { "Sun", "Moon", "Sun" })
		{
			Entity ghost = world.createEntity(name);
			world.addComponent(ghost, TransformComponent{});
			LightComponent l; l.type = LightType::Directional; l.intensity = 1.0f;
			world.addComponent(ghost, l);
			world.reparentEntity(ghost, sky);
		}
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	CHECK(censusOf(loaded, "Sun").ordinary  == 0); // no undimmed leftovers
	CHECK(censusOf(loaded, "Moon").ordinary == 0);
	CHECK(censusOf(loaded, "Sun").builtin   == 1); // exactly one of each, tagged
	CHECK(censusOf(loaded, "Moon").builtin  == 1);

	he_test::removeQuiet(file);
}

// The built-in lights' LightComponent must read what the Sky panel authored, not
// the flat 1.0 default it was constructed with.
TEST_CASE("Built-in sun/moon lights mirror the Sky's authored colour and brightness")
{
	HorizonWorld world;
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	env.sunIntensity  = 4.25f;
	env.sunColor      = glm::vec3(1.0f, 0.5f, 0.25f);
	env.moonIntensity = 0.33f;
	env.moonColor     = glm::vec3(0.2f, 0.3f, 0.9f);
	world.syncEnvironmentLights();

	auto& reg = world.registry();
	for (auto [e, elc, lc] : reg.view<EnvironmentLightComponent, LightComponent>().each())
	{
		const bool isSun = (elc.role == EnvironmentLightComponent::Role::Sun);
		CHECK(lc.intensity == doctest::Approx(isSun ? 4.25f : 0.33f));
		CHECK(lc.color     == (isSun ? env.sunColor : env.moonColor));
	}
}

// Terrain chunks an old scene wrote out: without their marker component a
// serialised one is a frozen second landscape nothing will ever update or delete.
TEST_CASE("Loading a scene with serialised terrain chunks drops them")
{
	const fs::path file = fs::temp_directory_path() / "he_test_ghost_chunks.hescene";

	{
		HorizonWorld world;
		Entity terrain = world.createEntity("Terrain");
		world.addComponent(terrain, TransformComponent{});
		world.addComponent(terrain, TerrainComponent{});
		for (int i = 0; i < 3; ++i)
		{
			Entity chunk = world.createEntity("TerrainChunk");
			world.addComponent(chunk, TransformComponent{});
			world.addComponent(chunk, MeshComponent{});
			world.reparentEntity(chunk, terrain);
		}
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	int chunks = 0;
	for (auto [e, n] : loaded.registry().view<NameComponent>().each())
		if (n.name == "TerrainChunk") ++chunks;
	CHECK(chunks == 0);

	he_test::removeQuiet(file);
}

TEST_CASE("A camera rig saved before lag existed loads as the camera its author saw")
{
	// Every knob lag and smoothed following added is absent from every scene
	// saved before them, and those scenes have to keep looking the way they
	// looked: lag off, the coupling hard. The keys are stripped back out of a
	// freshly saved scene rather than hand-written, so this stays a test about
	// the missing keys and not about the rest of the format drifting.
	const fs::path file = fs::temp_directory_path() / "he_test_rig_legacy.hescene";

	{
		HorizonWorld world;
		Entity cam = world.createEntity("Camera");
		world.addComponent(cam, TransformComponent{});
		world.addComponent(cam, CameraComponent{});
		CameraRigComponent rig;
		rig.armLength           = 6.5f;              // a knob that DID exist
		rig.targetYaw           = CameraRigComponent::TargetYaw::Follow;
		rig.targetTurnRate      = 90.0f;
		rig.lag.enabled         = true;
		rig.lag.positionSpeed   = 2.0f;
		world.addComponent(cam, rig);
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		REQUIRE(scene.contains("entities"));
		bool stripped = false;
		for (auto& e : scene["entities"])
		{
			if (!e.contains("components") || !e["components"].contains("cameraRig")) continue;
			nlohmann::json& c = e["components"]["cameraRig"];
			for (const char* key : { "targetTurnRate", "lagEnabled", "lagPositionSpeed",
			                         "lagRotationSpeed", "lagMaxDistance", "lagSnapDistance" })
			{
				REQUIRE(c.contains(key));   // the save path really writes them
				c.erase(key);
			}
			stripped = true;
		}
		REQUIRE(stripped);
		std::ofstream out(file);
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	const CameraRigComponent* rig = nullptr;
	for (auto [e, r] : loaded.registry().view<CameraRigComponent>().each()) rig = &r;
	REQUIRE(rig != nullptr);

	const CameraRigComponent fresh;
	CHECK(rig->armLength      == doctest::Approx(6.5f));   // what was there is still there
	CHECK(rig->targetYaw      == CameraRigComponent::TargetYaw::Follow);
	CHECK(rig->targetTurnRate == doctest::Approx(fresh.targetTurnRate));
	CHECK(rig->lag.enabled    == fresh.lag.enabled);
	CHECK_FALSE(rig->lag.enabled);
	CHECK(rig->lag.positionSpeed == doctest::Approx(fresh.lag.positionSpeed));
	CHECK(rig->lag.rotationSpeed == doctest::Approx(fresh.lag.rotationSpeed));
	CHECK(rig->lag.maxDistance   == doctest::Approx(fresh.lag.maxDistance));
	CHECK(rig->lag.snapDistance  == doctest::Approx(fresh.lag.snapDistance));

	he_test::removeQuiet(file);
}

namespace
{
	// Every field HE::makeEnvironmentSettings maps, compared one by one. Used to assert
	// that what a saved scene pushes to the renderer is what the reloaded scene pushes:
	// a sky knob added to the component + the push but forgotten in the SceneSerializer
	// shows up here instead of as "the sky looks different after reopening the level".
	void checkSameEnvironmentSettings(const IRenderer::EnvironmentSettings& a,
	                                  const IRenderer::EnvironmentSettings& b)
	{
		CHECK(a.skyEnabled          == b.skyEnabled);
		CHECK(a.dayNightCycle       == b.dayNightCycle);
		CHECK(a.timeOfDay           == doctest::Approx(b.timeOfDay));
		CHECK(a.sunColor            == b.sunColor);
		CHECK(a.sunIntensity        == doctest::Approx(b.sunIntensity));
		CHECK(a.moonColor           == b.moonColor);
		CHECK(a.moonIntensity       == doctest::Approx(b.moonIntensity));
		CHECK(a.moonPhase           == doctest::Approx(b.moonPhase));
		CHECK(a.cloudCoverage       == doctest::Approx(b.cloudCoverage));
		CHECK(a.fogDensity          == doctest::Approx(b.fogDensity));
		CHECK(a.fogHeightFalloff    == doctest::Approx(b.fogHeightFalloff));
		CHECK(a.auroraIntensity     == doctest::Approx(b.auroraIntensity));
		CHECK(a.milkyWayIntensity   == doctest::Approx(b.milkyWayIntensity));
		CHECK(a.nebulaIntensity     == doctest::Approx(b.nebulaIntensity));
		CHECK(a.nebulaColor         == b.nebulaColor);
		CHECK(a.nebulaColor2        == b.nebulaColor2);
		CHECK(a.nebulaColor3        == b.nebulaColor3);
		CHECK(a.nebulaSeed          == doctest::Approx(b.nebulaSeed));
		CHECK(a.nebulaCoverage      == doctest::Approx(b.nebulaCoverage));
		CHECK(a.nebulaQuality       == b.nebulaQuality);
		CHECK(a.auroraColor         == b.auroraColor);
		CHECK(a.auroraColorTop      == b.auroraColorTop);
		CHECK(a.auroraHeight        == doctest::Approx(b.auroraHeight));
		CHECK(a.auroraFragmentation == doctest::Approx(b.auroraFragmentation));
		CHECK(a.windDirection       == doctest::Approx(b.windDirection));
		CHECK(a.windSpeed           == doctest::Approx(b.windSpeed));
		CHECK(a.wetness             == doctest::Approx(b.wetness));
		CHECK(a.snowAmount          == doctest::Approx(b.snowAmount));
		CHECK(a.rainAmount          == doctest::Approx(b.rainAmount));
		CHECK(a.cloudMode           == b.cloudMode);
		CHECK(a.cloudHeight         == doctest::Approx(b.cloudHeight));
		CHECK(a.cloudDomeHeight     == doctest::Approx(b.cloudDomeHeight));
		CHECK(a.cloudQuality        == b.cloudQuality);
		CHECK(a.cloudType           == b.cloudType);
		CHECK(a.lowResClouds        == b.lowResClouds);
		CHECK(a.cloudDensity        == doctest::Approx(b.cloudDensity));
		CHECK(a.cloudFluffiness     == doctest::Approx(b.cloudFluffiness));
		CHECK(a.cloudTint           == b.cloudTint);
		CHECK(a.contrailAmount      == doctest::Approx(b.contrailAmount));
		CHECK(a.cirrusAmount        == doctest::Approx(b.cirrusAmount));
		CHECK(a.cirrusSeed          == doctest::Approx(b.cirrusSeed));
		CHECK(a.godRays             == doctest::Approx(b.godRays));
		CHECK(a.shootingStars       == doctest::Approx(b.shootingStars));
		CHECK(a.lensFlare           == doctest::Approx(b.lensFlare));
		CHECK(a.starBrightness      == doctest::Approx(b.starBrightness));
		CHECK(a.starColor           == b.starColor);
		CHECK(a.starSize            == doctest::Approx(b.starSize));
		CHECK(a.starSizeVariation   == doctest::Approx(b.starSizeVariation));
		CHECK(a.starGlow            == doctest::Approx(b.starGlow));
		CHECK(a.starTwinkle         == doctest::Approx(b.starTwinkle));
		CHECK(a.starDensity         == doctest::Approx(b.starDensity));
		CHECK(a.fogMode              == b.fogMode);
		CHECK(a.fogQuality           == b.fogQuality);
		CHECK(a.fogVolumeDistance    == doctest::Approx(b.fogVolumeDistance));
		CHECK(a.fogAlbedo            == b.fogAlbedo);
		CHECK(a.fogAnisotropy        == doctest::Approx(b.fogAnisotropy));
		CHECK(a.fogNoiseAmount       == doctest::Approx(b.fogNoiseAmount));
		CHECK(a.fogNoiseScale        == doctest::Approx(b.fogNoiseScale));
		CHECK(a.fogBankDensity       == doctest::Approx(b.fogBankDensity));
		CHECK(a.fogBankBaseY         == doctest::Approx(b.fogBankBaseY));
		CHECK(a.fogBankThickness     == doctest::Approx(b.fogBankThickness));
		CHECK(a.fogLocalLightScatter == doctest::Approx(b.fogLocalLightScatter));
	}
}

TEST_CASE("A round-tripped Sky pushes identical EnvironmentSettings to the renderer")
{
	const fs::path file = fs::temp_directory_path() / "he_test_env_push.hescene";

	HorizonWorld world;
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	// Non-default in every persisted field, so a dropped one changes the pushed value.
	env.dayNightCycle = true;  env.timeOfDay = 0.37f;
	env.autoAdvance = false;   env.cycleSeconds = 55.0f;      // no auto-advance: pure mapping
	env.sunColor = glm::vec3(0.11f, 0.12f, 0.13f);   env.sunIntensity  = 3.1f;
	env.moonColor = glm::vec3(0.21f, 0.22f, 0.23f);  env.moonIntensity = 0.42f;
	env.moonPhase = 0.23f;     env.moonPhaseAuto = false;     env.moonCycleDays = 12.5f;
	env.cloudCoverage = 0.71f; env.windDirection = 210.0f;    env.windSpeed = 2.2f;
	env.cloudMode = 1;         env.cloudHeight = 275.0f;      env.cloudQuality = 2;   env.cloudDomeHeight = 2.4f;   env.cloudType = 3;
	env.lowResClouds = true;   env.cloudDensity = 1.6f;       env.cloudFluffiness = 0.34f;
	env.cloudTint = glm::vec3(0.31f, 0.32f, 0.33f);
	env.contrailAmount = 0.18f; env.cirrusAmount = 0.29f;     env.cirrusSeed = 7.0f;
	env.godRays = 0.41f;       env.shootingStars = 0.52f;     env.lensFlare = 0.63f;
	env.fogDensity = 0.045f;   env.fogHeightFalloff = 0.22f;
	env.rainAmount = 0.64f;    env.snowAmount = 0.15f;        env.wetness = 0.72f;
	env.auroraIntensity = 0.81f; env.milkyWayIntensity = 0.44f; env.nebulaIntensity = 0.55f;
	env.nebulaColor  = glm::vec3(0.41f, 0.42f, 0.43f);
	env.nebulaColor2 = glm::vec3(0.51f, 0.52f, 0.53f);
	env.nebulaColor3 = glm::vec3(0.61f, 0.62f, 0.63f);
	env.nebulaSeed = 13.0f;    env.nebulaCoverage = 0.66f;    env.nebulaQuality = 2;
	env.auroraColor    = glm::vec3(0.71f, 0.72f, 0.73f);
	env.auroraColorTop = glm::vec3(0.81f, 0.82f, 0.83f);
	env.auroraHeight = 0.27f;  env.auroraFragmentation = 0.38f;
	env.starBrightness = 1.25f; env.starColor = glm::vec3(0.91f, 0.92f, 0.93f);
	env.starSize = 1.45f;      env.starSizeVariation = 0.26f;
	env.starGlow = 1.65f;      env.starTwinkle = 0.47f;       env.starDensity = 0.58f;
	env.fogMode = 1;           env.fogQuality = 2;            env.fogVolumeDistance = 123.0f;
	env.fogAlbedo = glm::vec3(0.81f, 0.82f, 0.83f);
	env.fogAnisotropy = 0.37f; env.fogNoiseAmount = 0.48f;    env.fogNoiseScale = 59.0f;
	env.fogBankDensity = 0.19f; env.fogBankBaseY = 2.5f;      env.fogBankThickness = 7.0f;
	env.fogLocalLightScatter = 1.3f;

	const IRenderer::EnvironmentSettings before = HE::makeEnvironmentSettings(env, 0.0f);

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const Entity lsky = loaded.environmentEntity();
	REQUIRE((lsky != entt::null));
	auto& lenv = loaded.registry().get<EnvironmentComponent>(lsky);
	const IRenderer::EnvironmentSettings after = HE::makeEnvironmentSettings(lenv, 0.0f);

	checkSameEnvironmentSettings(before, after);

	he_test::removeQuiet(file);
}

TEST_CASE("Lightning flash is deliberately runtime-only and is not persisted")
{
	const fs::path file = fs::temp_directory_path() / "he_test_env_flash.hescene";

	HorizonWorld world;
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	env.flash = 0.9f;   // set by the WeatherSystem during a strike, never serialized

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	auto& lenv = loaded.registry().get<EnvironmentComponent>(loaded.environmentEntity());
	CHECK(lenv.flash == doctest::Approx(0.0f));
	// …so a reloaded scene starts un-flashed rather than frozen mid-strike.
	CHECK(HE::makeEnvironmentSettings(lenv, 0.0f).flash == doctest::Approx(0.0f));

	he_test::removeQuiet(file);
}

namespace
{
	// Fill EVERY field in the HE_ENV_FIELDS_* lists with a distinct non-default
	// value. Driven by the same X-lists the serializer is, so a field added to the
	// component is covered here the moment it is added there — no hand-kept copy of
	// the field list to forget (which is exactly the drift this test guards).
	// `n` walks upward so no two floats share a value: a swapped pair of keys in the
	// serializer would otherwise round-trip cleanly.
	void fillEveryEnvironmentField(EnvironmentComponent& e)
	{
		int n = 0;
#define HE_TEST_ENV_FLOAT(m, Name, disp, ...) e.m = 1.0f + 0.125f * static_cast<float>(++n);
#define HE_TEST_ENV_BOOL(m, Name, disp, ...)  e.m = !e.m;
		// Every int knob accepts 0/1 (cloudMode has only those two), so flipping
		// inside that range gives a non-default value that is still legal.
#define HE_TEST_ENV_INT(m, Name, disp, ...)   e.m = (e.m > 0) ? 0 : 1;
#define HE_TEST_ENV_COLOR(m, Name, disp) ++n; e.m = glm::vec3(0.01f * static_cast<float>(n), \
                                                              0.02f * static_cast<float>(n), \
                                                              0.03f * static_cast<float>(n));
		HE_ENV_FIELDS_FLOAT(HE_TEST_ENV_FLOAT)
		HE_ENV_FIELDS_BOOL (HE_TEST_ENV_BOOL)
		HE_ENV_FIELDS_INT  (HE_TEST_ENV_INT)
		HE_ENV_FIELDS_COLOR(HE_TEST_ENV_COLOR)
#undef HE_TEST_ENV_FLOAT
#undef HE_TEST_ENV_BOOL
#undef HE_TEST_ENV_INT
#undef HE_TEST_ENV_COLOR
	}

	// Compare every field EXCEPT flash (runtime-only, asserted separately above).
	void checkSameEnvironmentComponent(const EnvironmentComponent& a,
	                                   const EnvironmentComponent& b)
	{
#define HE_TEST_ENV_CMP_FLOAT(m, Name, disp, ...) if (std::string_view(#m) != "flash") \
		CHECK(a.m == doctest::Approx(b.m));
#define HE_TEST_ENV_CMP_EQ(m, Name, disp, ...)    CHECK(a.m == b.m);
#define HE_TEST_ENV_CMP_COLOR(m, Name, disp) CHECK(a.m.x == doctest::Approx(b.m.x)); \
		CHECK(a.m.y == doctest::Approx(b.m.y)); CHECK(a.m.z == doctest::Approx(b.m.z));
		HE_ENV_FIELDS_FLOAT(HE_TEST_ENV_CMP_FLOAT)
		HE_ENV_FIELDS_BOOL (HE_TEST_ENV_CMP_EQ)
		HE_ENV_FIELDS_INT  (HE_TEST_ENV_CMP_EQ)
		HE_ENV_FIELDS_COLOR(HE_TEST_ENV_CMP_COLOR)
#undef HE_TEST_ENV_CMP_FLOAT
#undef HE_TEST_ENV_CMP_EQ
#undef HE_TEST_ENV_CMP_COLOR
	}
}

TEST_CASE("A fully-populated Environment component round-trips field for field (JSON + binary)")
{
	HorizonWorld world;
	world.createEntity("Decoy");
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	fillEveryEnvironmentField(env);
	const EnvironmentComponent authored = env;

	SceneSerializer ser;

	SUBCASE("JSON")
	{
		const fs::path file = fs::temp_directory_path() / "he_test_env_full.hescene";
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));

		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
		const Entity lsky = loaded.environmentEntity();
		REQUIRE((lsky != entt::null));
		checkSameEnvironmentComponent(loaded.registry().get<EnvironmentComponent>(lsky), authored);

		he_test::removeQuiet(file);
	}

	SUBCASE("binary / CBOR")
	{
		std::vector<uint8_t> blob;
		REQUIRE(ser.saveToMemory(world, blob));

		HorizonWorld loaded;
		REQUIRE(ser.loadFromMemory(loaded, blob));
		const Entity lsky = loaded.environmentEntity();
		REQUIRE((lsky != entt::null));
		checkSameEnvironmentComponent(loaded.registry().get<EnvironmentComponent>(lsky), authored);
	}
}

TEST_CASE("The Environment component's on-disk keys are exactly the persisted field list")
{
	// Scene files are user data: the key set is the format. Pinning it here means a
	// change to how the serializer is written (e.g. generating the two halves from
	// the HE_ENV_FIELDS_* X-lists instead of typing them twice) cannot silently add,
	// drop or rename a key on disk.
	const fs::path file = fs::temp_directory_path() / "he_test_env_keys.hescene";

	HorizonWorld world;
	const Entity sky = world.addSky();
	fillEveryEnvironmentField(world.registry().get<EnvironmentComponent>(sky));

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	std::ifstream in(file);
	REQUIRE(in.is_open());
	nlohmann::json scene = nlohmann::json::parse(in, nullptr, false);
	REQUIRE(!scene.is_discarded());

	const nlohmann::json* envJson = nullptr;
	for (const auto& e : scene["entities"])
		if (e.contains("components") && e["components"].contains("environment"))
			envJson = &e["components"]["environment"];
	REQUIRE(envJson != nullptr);

	std::vector<std::string> expected;
#define HE_TEST_ENV_KEY(m, Name, disp, ...) if (std::string_view(#m) != "flash") expected.push_back(#m);
	HE_ENV_FIELDS_FLOAT(HE_TEST_ENV_KEY)
	HE_ENV_FIELDS_BOOL (HE_TEST_ENV_KEY)
	HE_ENV_FIELDS_INT  (HE_TEST_ENV_KEY)
	HE_ENV_FIELDS_COLOR(HE_TEST_ENV_KEY)
#undef HE_TEST_ENV_KEY
	expected.push_back("seasonSky");   // the four seasons' table, the one key that is not a field row
	std::sort(expected.begin(), expected.end());

	std::vector<std::string> actual;
	for (auto it = envJson->begin(); it != envJson->end(); ++it) actual.push_back(it.key());
	std::sort(actual.begin(), actual.end());

	CHECK(actual == expected);
	CHECK(envJson->count("flash") == 0);   // runtime-only, must never reach the file

	he_test::removeQuiet(file);
}

TEST_CASE("Volumetric fog (fogMode=1) round-trips all eleven fields")
{
	// The generic "fully-populated Environment component" test above already
	// covers these through the X-lists; this one is the explicit, readable
	// version plan step 2 asks for — real-looking values, not the generic filler.
	const fs::path file = fs::temp_directory_path() / "he_test_fogvol.hescene";

	HorizonWorld world;
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	env.fogMode              = 1;
	env.fogQuality           = 2;
	env.fogVolumeDistance    = 150.0f;
	env.fogAlbedo            = glm::vec3(0.9f, 0.85f, 0.8f);
	env.fogAnisotropy        = 0.62f;
	env.fogNoiseAmount       = 0.73f;
	env.fogNoiseScale        = 65.0f;
	env.fogBankDensity       = 0.31f;
	env.fogBankBaseY         = 4.0f;
	env.fogBankThickness     = 9.0f;
	env.fogLocalLightScatter = 1.4f;

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const Entity lsky = loaded.environmentEntity();
	REQUIRE((lsky != entt::null));
	auto& le = loaded.registry().get<EnvironmentComponent>(lsky);

	CHECK(le.fogMode              == 1);
	CHECK(le.fogQuality           == 2);
	CHECK(le.fogVolumeDistance    == doctest::Approx(150.0f));
	CHECK(le.fogAlbedo.x          == doctest::Approx(0.9f));
	CHECK(le.fogAlbedo.y          == doctest::Approx(0.85f));
	CHECK(le.fogAlbedo.z          == doctest::Approx(0.8f));
	CHECK(le.fogAnisotropy        == doctest::Approx(0.62f));
	CHECK(le.fogNoiseAmount       == doctest::Approx(0.73f));
	CHECK(le.fogNoiseScale        == doctest::Approx(65.0f));
	CHECK(le.fogBankDensity       == doctest::Approx(0.31f));
	CHECK(le.fogBankBaseY         == doctest::Approx(4.0f));
	CHECK(le.fogBankThickness     == doctest::Approx(9.0f));
	CHECK(le.fogLocalLightScatter == doctest::Approx(1.4f));

	he_test::removeQuiet(file);
}

TEST_CASE("A scene saved before volumetric fog existed loads as fogMode 0 with its defaults")
{
	// Same recipe as "A camera rig saved before lag existed..." above: strip the
	// keys back OUT of a freshly saved scene instead of hand-writing old JSON, so
	// this stays a test about the missing keys and not about the rest of the
	// format drifting.
	const fs::path file = fs::temp_directory_path() / "he_test_fogvol_legacy.hescene";
	constexpr const char* kNewKeys[] = {
		"fogMode", "fogQuality", "fogVolumeDistance", "fogAlbedo", "fogAnisotropy",
		"fogNoiseAmount", "fogNoiseScale", "fogBankDensity", "fogBankBaseY",
		"fogBankThickness", "fogLocalLightScatter",
	};

	{
		HorizonWorld world;
		const Entity sky = world.addSky();
		auto& env = world.registry().get<EnvironmentComponent>(sky);
		env.fogDensity = 0.08f;   // a pre-existing field: must survive untouched
		env.fogMode = 1;          // would prove the strip failed if it survived
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		REQUIRE(scene.contains("entities"));
		bool stripped = false;
		for (auto& e : scene["entities"])
		{
			if (!e.contains("components") || !e["components"].contains("environment")) continue;
			nlohmann::json& c = e["components"]["environment"];
			for (const char* key : kNewKeys)
			{
				REQUIRE(c.contains(key));   // the save path really writes them
				c.erase(key);
			}
			stripped = true;
		}
		REQUIRE(stripped);
		std::ofstream out(file);
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const Entity lsky = loaded.environmentEntity();
	REQUIRE((lsky != entt::null));
	auto& le = loaded.registry().get<EnvironmentComponent>(lsky);

	const EnvironmentComponent fresh;
	CHECK(le.fogDensity           == doctest::Approx(0.08f));   // what WAS there survives
	CHECK(le.fogMode              == 0);                         // the whole point: never 1 from a missing key
	CHECK(le.fogQuality           == fresh.fogQuality);
	CHECK(le.fogVolumeDistance    == doctest::Approx(fresh.fogVolumeDistance));
	CHECK(le.fogAlbedo            == fresh.fogAlbedo);
	CHECK(le.fogAnisotropy        == doctest::Approx(fresh.fogAnisotropy));
	CHECK(le.fogNoiseAmount       == doctest::Approx(fresh.fogNoiseAmount));
	CHECK(le.fogNoiseScale        == doctest::Approx(fresh.fogNoiseScale));
	CHECK(le.fogBankDensity       == doctest::Approx(fresh.fogBankDensity));
	CHECK(le.fogBankBaseY         == doctest::Approx(fresh.fogBankBaseY));
	CHECK(le.fogBankThickness     == doctest::Approx(fresh.fogBankThickness));
	CHECK(le.fogLocalLightScatter == doctest::Approx(fresh.fogLocalLightScatter));

	he_test::removeQuiet(file);
}

// ── Seasons (Thema 330, docs/seasons-plan-2026-12-04.md) ─────────────────────
TEST_CASE("Seasons: the season and the four seasons' sky table round-trip (JSON + binary)")
{
	HorizonWorld world;
	const Entity sky = world.addSky();
	auto& env = world.registry().get<EnvironmentComponent>(sky);
	env.season = 2.75f;
	for (int i = 0; i < kSeasonCount; ++i)
	{
		const float f = static_cast<float>(i);
		env.seasonSky[i] = { 0.3f + 0.2f * f, 0.3f + 0.1f * f, glm::vec3(0.5f + 0.1f * f, 0.6f, 0.7f),
		                     glm::vec3(0.9f, 0.8f - 0.1f * f, 0.7f), -0.2f + 0.1f * f };
	}
	env.seasonFadeLeft = 5.0f;   // a fade in flight is runtime state and must not survive
	env.seasonTarget   = 3.5f;

	const auto check = [&](const EnvironmentComponent& le)
	{
		CHECK(le.season == doctest::Approx(2.75f));
		CHECK(le.seasonFadeLeft == 0.0f);
		CHECK(le.seasonTarget == doctest::Approx(2.75f));
		for (int i = 0; i < kSeasonCount; ++i)
		{
			CHECK(le.seasonSky[i].sunTilt     == doctest::Approx(env.seasonSky[i].sunTilt));
			CHECK(le.seasonSky[i].daylight    == doctest::Approx(env.seasonSky[i].daylight));
			CHECK(le.seasonSky[i].lightColor.x == doctest::Approx(env.seasonSky[i].lightColor.x));
			CHECK(le.seasonSky[i].skyTint.y    == doctest::Approx(env.seasonSky[i].skyTint.y));
			CHECK(le.seasonSky[i].cloudOffset == doctest::Approx(env.seasonSky[i].cloudOffset));
		}
	};

	SceneSerializer ser;
	SUBCASE("JSON")
	{
		const fs::path file = fs::temp_directory_path() / "he_test_seasons.hescene";
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
		check(loaded.registry().get<EnvironmentComponent>(loaded.environmentEntity()));
		he_test::removeQuiet(file);
	}
	SUBCASE("binary / CBOR")
	{
		std::vector<uint8_t> blob;
		REQUIRE(ser.saveToMemory(world, blob));
		HorizonWorld loaded;
		REQUIRE(ser.loadFromMemory(loaded, blob));
		check(loaded.registry().get<EnvironmentComponent>(loaded.environmentEntity()));
	}
}

TEST_CASE("Seasons: a scene saved before seasons loads as summer, and summer changes nothing")
{
	const fs::path file = fs::temp_directory_path() / "he_test_seasons_legacy.hescene";
	{
		HorizonWorld world;
		auto& env = world.registry().get<EnvironmentComponent>(world.addSky());
		env.season = 3.0f;                       // would prove the strip failed if it survived
		env.seasonSky[kSeasonSummer].daylight = 0.3f;
		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
	}
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		bool stripped = false;
		for (auto& e : scene["entities"])
		{
			if (!e.contains("components") || !e["components"].contains("environment")) continue;
			nlohmann::json& c = e["components"]["environment"];
			for (const char* key : { "season", "seasonSky" })
			{
				REQUIRE(c.contains(key));
				c.erase(key);
			}
			stripped = true;
		}
		REQUIRE(stripped);
		std::ofstream out(file);
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	SceneSerializer ser;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const auto& le = loaded.registry().get<EnvironmentComponent>(loaded.environmentEntity());
	CHECK(le.season == 1.0f);

	// The summer entry is the identity: the sun arc's old constants, factors of one,
	// nothing added. That is what keeps an old scene's picture bit for bit.
	const SeasonSky summer = HE::seasonSkyAt(le, le.season);
	CHECK(summer.sunTilt == 0.45f);
	CHECK(summer.daylight == 0.5f);
	CHECK(summer.lightColor == glm::vec3(1.0f));
	CHECK(summer.skyTint == glm::vec3(1.0f));
	CHECK(summer.cloudOffset == 0.0f);

	// A broken table keeps the default of what is missing and holds the rest in range.
	{
		std::ifstream in(file);
		nlohmann::json scene; in >> scene; in.close();
		for (auto& e : scene["entities"])
			if (e.contains("components") && e["components"].contains("environment"))
			{
				e["components"]["environment"]["season"] = -0.5;
				e["components"]["environment"]["seasonSky"] = nlohmann::json::array(
					{ { { "daylight", 7.0 } }, "nonsense" });
			}
		std::ofstream out(file);
		out << scene.dump(2);
	}
	HorizonWorld broken;
	REQUIRE(ser.load(broken, file, SerializeFormat::JSON));
	const auto& be = broken.registry().get<EnvironmentComponent>(broken.environmentEntity());
	CHECK(be.season == doctest::Approx(3.5f));
	CHECK(be.seasonSky[kSeasonSpring].daylight == kSeasonDaylightMax);
	CHECK(be.seasonSky[kSeasonSpring].sunTilt == defaultSeasonSky(kSeasonSpring).sunTilt);
	CHECK(be.seasonSky[kSeasonSummer].daylight == 0.5f);
	CHECK(be.seasonSky[kSeasonWinter].sunTilt == defaultSeasonSky(kSeasonWinter).sunTilt);

	he_test::removeQuiet(file);
}

TEST_CASE("Seasons: the table acts on the renderer's settings, summer bit for bit not at all, the component never")
{
	EnvironmentComponent env;
	env.timeOfDay     = 0.3f;
	env.cloudCoverage = 0.4f;
	const IRenderer::EnvironmentSettings summer = HE::makeEnvironmentSettings(env, 0.0f);
	CHECK(summer.timeOfDay == env.timeOfDay);
	CHECK(summer.sunColor == env.sunColor);
	CHECK(summer.cloudCoverage == env.cloudCoverage);
	CHECK(summer.sunTilt == 0.45f);
	CHECK(summer.seasonLight == glm::vec3(1.0f));
	CHECK(summer.skyTint == glm::vec3(1.0f));

	env.season = 3.0f;
	const SeasonSky w = env.seasonSky[kSeasonWinter];
	const IRenderer::EnvironmentSettings winter = HE::makeEnvironmentSettings(env, 0.0f);
	CHECK(winter.sunTilt == w.sunTilt);
	CHECK(winter.skyTint == w.skyTint);
	CHECK(winter.seasonLight == w.lightColor);
	CHECK(winter.sunColor.r == doctest::Approx(env.sunColor.r * w.lightColor.r));
	CHECK(winter.cloudCoverage == doctest::Approx(0.4f + w.cloudOffset));
	CHECK(winter.timeOfDay < 0.3f);          // a short day: 0.3 is still before sunrise
	CHECK(env.timeOfDay == 0.3f);            // the component keeps what was authored
	CHECK(env.cloudCoverage == 0.4f);
	env.cloudCoverage = 0.95f;
	CHECK(HE::makeEnvironmentSettings(env, 0.0f).cloudCoverage == 1.0f);

	// The sun's clock: noon and midnight stay, sunrise and sunset sit daylight/2 from noon.
	for (float d : { kSeasonDaylightMin, 0.36f, 0.5f, 0.7f, kSeasonDaylightMax })
	{
		CAPTURE(d);
		CHECK(HE::seasonDayTime(0.0f, d) == doctest::Approx(0.0f));
		CHECK(HE::seasonDayTime(0.5f, d) == doctest::Approx(0.5f));
		CHECK(HE::seasonDayTime(1.0f, d) == doctest::Approx(1.0f));
		CHECK(HE::seasonDayTime(0.5f - 0.5f * d, d) == doctest::Approx(0.25f));
		CHECK(HE::seasonDayTime(0.5f + 0.5f * d, d) == doctest::Approx(0.75f));
		float last = -1.0f;
		for (int i = 0; i <= 100; ++i)       // never runs backwards
		{
			const float t = HE::seasonDayTime(static_cast<float>(i) / 100.0f, d);
			CHECK(t >= last);
			last = t;
		}
	}
	CHECK(HE::seasonDayTime(0.123f, 0.5f) == 0.123f);
}

TEST_CASE("Seasons: the year is a circle, for the value, the sky table and a fade")
{
	CHECK(wrapSeason(4.0f) == 0.0f);
	CHECK(wrapSeason(4.2f) == doctest::Approx(0.2f));
	CHECK(wrapSeason(-0.5f) == doctest::Approx(3.5f));
	CHECK(wrapSeason(-1e-9f) < 4.0f);
	CHECK(wrapSeason(std::numeric_limits<float>::quiet_NaN()) == 1.0f);
	CHECK(wrapSeason(std::numeric_limits<float>::infinity()) == 1.0f);

	EnvironmentComponent env;
	// Winter blends back into spring, not into nothing.
	const SeasonSky late = HE::seasonSkyAt(env, 3.5f);
	CHECK(late.sunTilt == doctest::Approx(0.5f * (env.seasonSky[kSeasonWinter].sunTilt + env.seasonSky[kSeasonSpring].sunTilt)));
	CHECK(HE::seasonSkyAt(env, 7.0f).daylight == env.seasonSky[kSeasonWinter].daylight);
	CHECK(HE::seasonSkyAt(env, -3.0f).daylight == env.seasonSky[kSeasonSummer].daylight);

	// A fade from late winter to early spring runs FORWARD through 4, one season long.
	env.season = env.seasonLast = 3.5f;
	HE::fadeSeason(env, 0.5f, 10.0f);
	float last = 3.5f;
	bool wentBack = false, crossed = false;
	for (int i = 0; i < 100; ++i)
	{
		HE::tickSeason(env, 0.1f);
		CHECK(env.season >= 0.0f);
		CHECK(env.season < 4.0f);
		if (env.season < last) { if (last - env.season > 2.0f) crossed = true; else wentBack = true; }
		last = env.season;
	}
	CHECK(crossed);
	CHECK_FALSE(wentBack);
	CHECK(env.season == doctest::Approx(0.5f));
	CHECK(env.seasonFadeLeft == 0.0f);
	HE::tickSeason(env, 1.0f);
	CHECK(env.season == doctest::Approx(0.5f));   // done means done

	// The other way round: 0.5 to 3.5 runs backward, not through summer and autumn.
	HE::fadeSeason(env, 3.5f, 1.0f);
	HE::tickSeason(env, 0.5f);
	CHECK((env.season < 0.1f || env.season > 3.9f));

	// A season set while a fade runs ends the fade: the newer wish wins.
	env.season = 2.0f;
	HE::tickSeason(env, 0.25f);
	CHECK(env.season == 2.0f);
	HE::tickSeason(env, 5.0f);
	CHECK(env.season == 2.0f);

	// No time is no fade, and a setter's out-of-range value is folded by the next tick.
	HE::fadeSeason(env, 3.0f, 0.0f);
	CHECK(env.season == 3.0f);
	env.season = 9.0f;
	HE::tickSeason(env, 0.016f);
	CHECK(env.season == doctest::Approx(1.0f));
}

TEST_CASE("Play-mode cycle: snapshot, clear, restore")
{
	const fs::path file = fs::temp_directory_path() / "he_test_playmode.hescene_bin";

	HorizonWorld world;
	const HE::UUID meshId = populate(world);

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::Binary));

	// "Play" mutates the world, "Stop" clears and restores
	world.createEntity("SpawnedDuringPlay");
	world.clear();

	// Only the root survives the clear; no authored scene entity may remain. (A
	// cleared world is bare — no Sky/Weather and hence no built-in env lights.)
	auto& creg = world.registry();
	int sceneEntities = 0;
	for (auto e : creg.view<entt::entity>())
		if (e != world.rootEntity() && !creg.all_of<EnvironmentLightComponent>(e))
			++sceneEntities;
	CHECK(sceneEntities == 0);

	REQUIRE(ser.load(world, file, SerializeFormat::Binary));
	verify(world, meshId);

	// The play-time entity must be gone
	for (auto [e, name] : world.registry().view<NameComponent>().each())
		CHECK(name.name != "SpawnedDuringPlay");

	he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer hierarchy survives round-trip")
{
	const fs::path file = fs::temp_directory_path() / "he_test_hier.hescene";

	HorizonWorld world;
	Entity parent = world.createEntity("Parent");
	Entity child  = world.createEntity("Child");
	auto& reg = world.registry();

	// Reparent child under parent
	auto& pHier = reg.get<HierarchyComponent>(parent);
	auto& cHier = reg.get<HierarchyComponent>(child);
	auto& rHier = reg.get<HierarchyComponent>(world.rootEntity());
	std::erase(rHier.children, child);
	pHier.children.push_back(child);
	cHier.parent = parent;

	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));

	auto& lreg = loaded.registry();
	Entity lParent = entt::null;
	for (auto [e, name] : lreg.view<NameComponent>().each())
		if (name.name == "Parent") lParent = e;
	REQUIRE((lParent != entt::null));

	auto* lHier = lreg.try_get<HierarchyComponent>(lParent);
	REQUIRE(lHier != nullptr);
	REQUIRE(lHier->children.size() == 1);
	CHECK(lreg.get<NameComponent>(lHier->children[0]).name == "Child");

	he_test::removeQuiet(file);
}

// ─────────────────────────────────────────────────────────────────────────────
//  loadAdditive: merges entities without clearing
// ─────────────────────────────────────────────────────────────────────────────
TEST_CASE("SceneSerializer loadAdditive preserves existing entities")
{
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "he_test_additive.hescene";

    // Save a small scene to disk
    {
        HorizonWorld src;
        Entity child = src.createEntity("AdditiveChild");
        src.addComponent(child, TransformComponent{ .position = {5.0f, 0.0f, 0.0f},
                                                     .rotation = {},
                                                     .scale    = glm::vec3(1.0f) });
        SceneSerializer ser;
        REQUIRE(ser.save(src, file, SerializeFormat::JSON));
    }

    // Load additively into a world that already has an entity
    HorizonWorld world;
    Entity existing = world.createEntity("Existing");
    world.addComponent(existing, TransformComponent{ .position = {}, .rotation = {}, .scale = glm::vec3(1.0f) });

    SceneSerializer ser;
    REQUIRE(ser.loadAdditive(world, file, SerializeFormat::JSON));

    // Both existing and loaded entities must be present
    auto& reg = world.registry();
    bool foundExisting = false, foundAdditive = false;
    for (auto [e, name] : reg.view<NameComponent>().each())
    {
        if (name.name == "Existing")      foundExisting = true;
        if (name.name == "AdditiveChild") foundAdditive = true;
    }
    CHECK(foundExisting);
    CHECK(foundAdditive);

    he_test::removeQuiet(file);
}

TEST_CASE("SceneSerializer loadAdditive does not clear the world")
{
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "he_test_additive2.hescene";

    // Scene to merge: single entity with a known component value
    {
        HorizonWorld src;
        Entity e = src.createEntity("MergedEntity");
        src.addComponent(e, TransformComponent{ .position = {3.0f, 0.0f, 0.0f},
                                                 .rotation = {},
                                                 .scale    = glm::vec3(1.0f) });
        SceneSerializer ser;
        REQUIRE(ser.save(src, file, SerializeFormat::JSON));
    }

    HorizonWorld world;
    // Add 3 entities to the base world
    world.createEntity("A");
    world.createEntity("B");
    world.createEntity("C");

    size_t before = 0;
    for (auto [e, n] : world.registry().view<NameComponent>().each()) ++before;

    SceneSerializer ser;
    REQUIRE(ser.loadAdditive(world, file, SerializeFormat::JSON));

    size_t after = 0;
    for (auto [e, n] : world.registry().view<NameComponent>().each()) ++after;

    // After additive load there must be more entities than before
    CHECK(after > before);

    // Verify the merged entity's transform
    const auto& reg = world.registry();
    Entity merged = entt::null;
    for (auto [e, n] : reg.view<NameComponent>().each())
        if (n.name == "MergedEntity") { merged = e; break; }
    REQUIRE((merged != entt::null));

    const auto* tc = reg.try_get<TransformComponent>(merged);
    REQUIRE(tc != nullptr);
    CHECK(tc->position.x == doctest::Approx(3.0f));

    he_test::removeQuiet(file);
}

// ── Every-component round-trip ───────────────────────────────────────────────
// WHY this exists: `environment` and `navmesh.config` generate both halves of
// their (de)serialisation from one X-macro field list, so a field cannot be added
// to the writer and forgotten in the reader. The other 28 component blocks in
// SceneSerializer.cpp still type every field out TWICE, by hand — and converting
// all 28 was judged out of proportion (see docs/rework-2026-07-deferrals.md).
// This fixture is the substitute protection: it authors a non-default value in
// every persisted field of all 28, round-trips the scene through both formats and
// compares. A field serialised but not applied (or applied but not serialised)
// turns from silent data loss on the user's next save into a red test here.
//
// NOT covered here, on purpose: `environment` and `navmesh` (own field-for-field
// test cases above), and fields the components document as runtime-only — those
// are asserted to be absent/reset by their own dedicated tests.
namespace
{
	// The authored values, kept so the verification compares against what was
	// written rather than against a second copy of the same literals (UUIDs are
	// generated per run, so they have to be carried anyway).
	struct AuthoredComponents
	{
		TransformComponent             transform;
		Transform2DComponent           transform2d;
		MeshComponent                  mesh;
		MaterialComponent              material;
		CameraComponent                camera;
		CameraRigComponent             cameraRig;
		MovementComponent              movement;
		NetworkComponent               network;
		LightComponent                 light;
		RigidBodyComponent             rigidbody;
		ColliderComponent              collider;
		CharacterControllerComponent   characterController;
		ScriptComponent                script;
		AnimatorComponent              animator;
		AnimatorBlendComponent         animatorBlend;
		AnimatorStateMachineComponent  stateMachine;
		PropertyAnimatorComponent      propertyAnimator;
		SkeletalMeshComponent          skeletalMesh;
		AudioSourceComponent           audioSource;
		AudioListenerComponent         audioListener;
		ParticleSystemComponent        particleSystem;
		LODComponent                   lod;
		PrefabInstanceComponent            prefabLink;
		NavAgentComponent              navAgent;
		TerrainComponent               terrain;
		FoliageComponent               foliage;
		WeatherComponent               weather;
		UICanvasComponent              uiCanvas;
		UIElementComponent             uiElement;
		UITextComponent                uiText;
		UIImageComponent               uiImage;
		UIButtonComponent              uiButton;
	};

	void checkVec2(const glm::vec2& a, const glm::vec2& b)
	{
		CHECK(a.x == doctest::Approx(b.x));
		CHECK(a.y == doctest::Approx(b.y));
	}
	void checkVec3(const glm::vec3& a, const glm::vec3& b)
	{
		CHECK(a.x == doctest::Approx(b.x));
		CHECK(a.y == doctest::Approx(b.y));
		CHECK(a.z == doctest::Approx(b.z));
	}
	void checkVec4(const glm::vec4& a, const glm::vec4& b)
	{
		CHECK(a.x == doctest::Approx(b.x));
		CHECK(a.y == doctest::Approx(b.y));
		CHECK(a.z == doctest::Approx(b.z));
		CHECK(a.w == doctest::Approx(b.w));
	}

	Entity findEntityByName(HorizonWorld& world, std::string_view name)
	{
		for (auto [e, n] : world.registry().view<NameComponent>().each())
			if (n.name == name) return e;
		return entt::null;
	}

	AuthoredComponents populateEveryComponent(HorizonWorld& world)
	{
		AuthoredComponents a;
		auto& reg = world.registry();

		// ── "Actor": everything that can legally share one entity ────────────
		const Entity actor = world.createEntity("Actor");

		a.transform.position = { 1.5f, -2.25f, 3.75f };
		a.transform.rotation = { 11.0f, 22.0f, 33.0f };
		a.transform.scale    = { 2.0f, 3.0f, 4.0f };
		reg.emplace<TransformComponent>(actor, a.transform);

		a.transform2d.position = { 5.5f, 6.5f };
		a.transform2d.rotation = 47.0f;
		a.transform2d.scale    = { 7.5f, 8.5f };
		reg.emplace<Transform2DComponent>(actor, a.transform2d);

		a.mesh.meshAssetId    = HE::UUID::generate();
		a.mesh.lodBias        = 3;
		a.mesh.visible        = false;
		a.mesh.castsShadow    = false;
		a.mesh.receivesShadow = false;
		reg.emplace<MeshComponent>(actor, a.mesh);

		a.material.materialAssetId = HE::UUID::generate();
		{
			MaterialParamOverride ov; ov.name = "Roughness";
			ov.value[0] = 0.25f; ov.value[1] = 0.5f; ov.value[2] = 0.75f; ov.value[3] = 1.0f;
			a.material.paramOverrides = { ov };
		}
		reg.emplace<MaterialComponent>(actor, a.material);

		a.camera.fovDegrees   = 75.0f;
		a.camera.nearPlane    = 0.05f;
		a.camera.farPlane     = 2500.0f;
		a.camera.isMain       = true;
		a.camera.orthographic = true;
		reg.emplace<CameraComponent>(actor, a.camera);

		a.cameraRig.mode           = CameraRigComponent::Mode::FirstPerson;
		a.cameraRig.target         = HE::UUID{ 0x1234ull, 0x5678ull };
		a.cameraRig.pivotOffset    = { 0.1f, 1.75f, -0.2f };
		a.cameraRig.armOffset      = { 0.55f, 0.15f, -0.05f };
		a.cameraRig.armLength      = 3.25f;
		a.cameraRig.yaw            = 123.5f;
		a.cameraRig.pitch          = -22.25f;
		a.cameraRig.roll           = 12.5f;
		a.cameraRig.sensitivity    = 0.085f;
		a.cameraRig.pitchMin       = -70.0f;
		a.cameraRig.pitchMax       = 65.0f;
		a.cameraRig.targetYaw      = CameraRigComponent::TargetYaw::Follow;
		a.cameraRig.hideTargetMesh  = false;
		a.cameraRig.collision       = false;
		a.cameraRig.collisionRadius = 0.45f;
		a.cameraRig.lag.enabled       = true;
		a.cameraRig.lag.positionSpeed = 7.5f;
		a.cameraRig.lag.rotationSpeed = 11.25f;
		a.cameraRig.lag.maxDistance   = 1.5f;
		a.cameraRig.lag.snapDistance  = 3.75f;
		a.cameraRig.targetTurnRate = 240.0f;
		// Runtime lag state, deliberately dirtied here: it must NOT come back,
		// or a PIE stop snapshot would turn wherever a play session parked the
		// camera into authored content.
		a.cameraRig.hasLagState = true;
		a.cameraRig.pivotLagged = { 9.0f, 9.0f, 9.0f };
		a.cameraRig.armYaw      = 77.0f;
		a.cameraRig.armPitch    = -33.0f;
		// The rest of the play-session state, dirtied for the same reason: a
		// scene that came back mid-shake, mid-kick or mid-blend would be a
		// level that plays differently the second time it is opened.
		{
			HE::ShakeInstance s;
			s.duration = 10.0f;              // long enough that it cannot be over
			a.cameraRig.playShake(s);
		}
		a.cameraRig.kickFov(12.0f, 0.05f, 0.1f, 0.4f);
		a.cameraRig.blend.remaining = 0.5f;
		a.cameraRig.blend.duration  = 1.0f;
		a.cameraRig.blend.curve     = HE::BlendCurve::EaseOut;
		a.cameraRig.lastWritten.position = { 5.0f, 5.0f, 5.0f };
		a.cameraRig.hasLastWritten       = true;
		reg.emplace<CameraRigComponent>(actor, a.cameraRig);

		a.movement.maxSpeed         = 7.25f;
		a.movement.turnRate         = 540.0f;
		a.movement.orientToMovement = true;
		// The intent fields are set here on purpose and asserted GONE below:
		// they are one frame's worth of "was told to move", and restoring them
		// would resume a character mid-step on load.
		a.movement.moveInput = { 1.0f, 0.0f, 1.0f };
		a.movement.lookYaw   = 33.0f;
		reg.emplace<MovementComponent>(actor, a.movement);

		// Off, against the struct's default of on: a round trip that only ever
		// saw the default value would pass whether or not the key is written.
		a.network.replicates         = false;
		a.network.relevanceRadius    = 42.5f;
		a.network.replicateTransform = false;
		a.network.maxSpeed           = 9.5f;
		a.network.maxVerticalSpeed   = 4.25f;
		// Session state, set here and asserted GONE below: the server hands
		// these out per session, and a saved id would come back as a stale
		// claim on a slot the next session gives to someone else.
		a.network.netId = 77u;
		a.network.owner = 3u;
		reg.emplace<NetworkComponent>(actor, a.network);

		a.light.type         = LightType::Spot;
		a.light.color        = { 0.15f, 0.25f, 0.35f };
		a.light.intensity    = 7.5f;
		a.light.range        = 25.0f;
		a.light.spotAngle    = 33.0f;
		a.light.cullDistance = 90.0f;
		a.light.castsShadow  = true;
		a.light.visible      = false;
		reg.emplace<LightComponent>(actor, a.light);

		a.rigidbody.type        = RigidBodyType::Kinematic;
		a.rigidbody.mass        = 12.5f;
		a.rigidbody.friction    = 0.9f;
		a.rigidbody.restitution = 0.15f;
		a.rigidbody.is2D        = true;
		a.rigidbody.collisionLayer = 7;
		reg.emplace<RigidBodyComponent>(actor, a.rigidbody);

		a.collider.shape       = ColliderShape::Capsule;
		a.collider.halfExtents = { 1.5f, 2.5f, 3.5f };
		a.collider.radius      = 0.75f;
		a.collider.height      = 3.25f;
		a.collider.isTrigger   = true;
		a.collider.surface     = "Wet Metal";
		reg.emplace<ColliderComponent>(actor, a.collider);

		a.characterController.slopeLimit = 55.0f;
		a.characterController.stepHeight = 0.6f;
		a.characterController.skinWidth  = 0.05f;
		a.characterController.mass       = 82.0f;
		a.characterController.gravity    = 12.5f;
		a.characterController.collisionLayer = 11;
		reg.emplace<CharacterControllerComponent>(actor, a.characterController);

		a.script.scriptAssetId = HE::UUID::generate();
		a.script.moduleName    = "combat";
		a.script.enabled       = false;
		{
			ScriptPropValue f; f.type = ScriptPropType::Float;  f.f = 2.75f;
			ScriptPropValue i; i.type = ScriptPropType::Int;    i.i = 9;
			ScriptPropValue b; b.type = ScriptPropType::Bool;   b.b = true;
			ScriptPropValue s; s.type = ScriptPropType::String; s.s = "boss";
			a.script.properties["damage"]  = f;
			a.script.properties["ammo"]    = i;
			a.script.properties["hostile"] = b;
			a.script.properties["archetype"] = s;
		}
		reg.emplace<ScriptComponent>(actor, a.script);

		a.animator.clipAssetId   = HE::UUID::generate();
		a.animator.playbackTime  = 1.25f;
		a.animator.playbackSpeed = 2.5f;
		a.animator.looping       = false;
		a.animator.playing       = false;
		reg.emplace<AnimatorComponent>(actor, a.animator);

		a.animatorBlend.clipAId        = HE::UUID::generate();
		a.animatorBlend.clipBId        = HE::UUID::generate();
		a.animatorBlend.blendAlpha     = 0.35f;
		a.animatorBlend.playbackTime   = 0.75f;
		a.animatorBlend.playbackSpeed  = 1.75f;
		a.animatorBlend.looping        = false;
		a.animatorBlend.playing        = false;
		reg.emplace<AnimatorBlendComponent>(actor, a.animatorBlend);

		a.stateMachine.stateMachineAssetId = HE::UUID::generate();
		a.stateMachine.params["speed"]  = 2.25f;
		a.stateMachine.params["health"] = 0.5f;
		a.stateMachine.currentStateName = "Run";
		reg.emplace<AnimatorStateMachineComponent>(actor, a.stateMachine);

		a.propertyAnimator.clipId        = HE::UUID::generate();
		a.propertyAnimator.playbackTime  = 3.5f;
		a.propertyAnimator.playbackSpeed = 0.25f;
		a.propertyAnimator.looping       = false;
		a.propertyAnimator.playing       = false;
		reg.emplace<PropertyAnimatorComponent>(actor, a.propertyAnimator);

		a.skeletalMesh.meshAssetId    = HE::UUID::generate();
		a.skeletalMesh.visible        = false;
		a.skeletalMesh.castsShadow    = false;
		a.skeletalMesh.receivesShadow = false;
		reg.emplace<SkeletalMeshComponent>(actor, a.skeletalMesh);

		a.audioSource.assetId       = HE::UUID::generate();
		a.audioSource.busName       = "sfx";
		a.audioSource.volume        = 0.65f;
		a.audioSource.pitch         = 1.4f;
		a.audioSource.range         = 45.0f;
		a.audioSource.innerRange    = 2.5f;
		a.audioSource.rolloffFactor = 0.35f;
		a.audioSource.loop          = true;
		a.audioSource.playOnStart   = true;
		a.audioSource.spatial       = true;
		reg.emplace<AudioSourceComponent>(actor, a.audioSource);

		a.audioListener.masterVolume = 0.42f;
		reg.emplace<AudioListenerComponent>(actor, a.audioListener);

		a.particleSystem.particleAssetId = HE::UUID::generate();
		a.particleSystem.visible = false;
		a.particleSystem.playing = false;
		a.particleSystem.followRotation = true;
		reg.emplace<ParticleSystemComponent>(actor, a.particleSystem);

		{
			// Not named near/far: those are macros in the Windows headers this
			// test also builds under.
			LODLevel lodNear; lodNear.meshId = HE::UUID::generate(); lodNear.maxDistance = 15.0f;
			LODLevel lodFar;  lodFar.meshId  = HE::UUID::generate(); lodFar.maxDistance  = 120.0f;
			a.lod.levels = { lodNear, lodFar };
		}
		reg.emplace<LODComponent>(actor, a.lod);

		// Which prefab this entity was placed from. A scene stores asset
		// references by uuid, so this one field is the whole component — and it
		// is the field whose loss would be invisible: everything renders and
		// moves exactly the same, only nothing can tell any more that the lamp
		// post came out of Prefabs/Lamp.hasset.
		// Bindings and overrides go with it: which entity of the placement is
		// which record of the template, and which properties were edited here.
		// Losing either is as invisible as losing the link — until the asset
		// changes and propagation either overwrites a human's edit or cannot
		// find the entity it is meant for.
		a.prefabLink.asset = HE::UUID::generate();
		a.prefabLink.bindings.push_back({ HE::UUID::generate(), HE::UUID::generate() });
		a.prefabLink.bindings.push_back({ HE::UUID::generate(), HE::UUID::generate() });
		a.prefabLink.overrides.push_back({ a.prefabLink.bindings[1].templateEntity, "light", "intensity" });
		a.prefabLink.overrides.push_back({ a.prefabLink.bindings[0].templateEntity, "mesh", "" });
		reg.emplace<PrefabInstanceComponent>(actor, a.prefabLink);

		a.navAgent.targetPos    = { 4.0f, 1.0f, -2.0f };
		a.navAgent.speed        = 6.0f;
		a.navAgent.stoppingDist = 0.5f;
		reg.emplace<NavAgentComponent>(actor, a.navAgent);

		// ── "Land": terrain + foliage. MeshComponent is deliberately NOT here —
		// the serializer skips it on terrain entities (regenerated on load).
		const Entity land = world.createEntity("Land");

		a.terrain.sizeX            = 250.0f;
		a.terrain.sizeZ            = 175.0f;
		a.terrain.resolution       = 4;
		a.terrain.heightScale      = 35.0f;
		a.terrain.seed             = 4711;
		a.terrain.lodDistanceScale = 2.5f;
		a.terrain.octaves          = 6;
		a.terrain.frequency        = 1.75f;
		a.terrain.lacunarity       = 2.25f;
		a.terrain.gain             = 0.65f;
		a.terrain.uvTiling         = 12.0f;
		// Was "declared, collected as a reference, never serialised" until the
		// heightmap import gave the editor a way to set it.
		a.terrain.heightmapTexture = HE::UUID::generate();
		a.terrain.sculptHeights.resize(a.terrain.resolution * a.terrain.resolution);
		for (size_t i = 0; i < a.terrain.sculptHeights.size(); ++i)
			a.terrain.sculptHeights[i] = 0.5f * static_cast<float>(i);
		// weightRes² × 4 bytes, or the loader drops the blob as truncated.
		a.terrain.weightRes = 2;
		a.terrain.layerWeights.resize(a.terrain.weightRes * a.terrain.weightRes * 4);
		for (size_t i = 0; i < a.terrain.layerWeights.size(); ++i)
			a.terrain.layerWeights[i] = static_cast<uint8_t>(i * 7 + 1);
		// Water (WaterField.h): a lake from a spline and a brush pond, at a
		// resolution of their own, so every key of the water block is written.
		a.terrain.water.res = 16;
		{
			const uint16_t lake = a.terrain.water.createBody(3.5f, HE::UUID::generate());
			const uint16_t pond = a.terrain.water.createBody(-0.75f);
			HE::water::addCircle(a.terrain, lake, -40.0f, 10.0f, 30.0f, 10.0f);
			HE::water::addCircle(a.terrain, pond, 80.0f, -30.0f, 20.0f, 15.0f, 0.7f);
		}
		reg.emplace<TerrainComponent>(land, a.terrain);

		a.foliage.visible         = false;
		a.foliage.layers[0].meshAssetId     = HE::UUID::generate();
		a.foliage.layers[0].materialAssetId = HE::UUID::generate();
		a.foliage.layers[0].density         = 0.45f;
		a.foliage.layers[0].seed            = 1234;
		a.foliage.layers[0].minScale        = 0.55f;
		a.foliage.layers[0].maxScale        = 1.85f;
		a.foliage.layers[0].drawDistance    = 140.0f;
		reg.emplace<FoliageComponent>(land, a.foliage);

		// ── "Weather": its own entity since Forts. (addWeather), like Sky ─────
		const Entity weather = world.addWeather();
		a.weather.currentKind        = WeatherKind::Rain;
		a.weather.targetKind         = WeatherKind::Storm;
		a.weather.intensity          = 0.85f;
		a.weather.puddleAmount       = 0.27f;
		a.weather.snowCover          = 0.58f;
		a.weather.puddleSize         = 37.5f;
		a.weather.thunder            = 0.42f;
		a.weather.transitionDuration = 14.0f;
		a.weather.autoCycle          = true;
		a.weather.cycleSeconds       = 95.0f;
		a.weather.thunderSound       = HE::UUID::generate();
		a.weather.rainSound          = HE::UUID::generate();
		a.weather.windSound          = HE::UUID::generate();
		a.weather.snowSound          = HE::UUID::generate();
		a.weather.stormSound         = HE::UUID::generate();
		a.weather.soundEnabled       = false;
		a.weather.soundVolume        = 0.35f;
		a.weather.soundBus           = "Ambience";
		a.weather.maxRainParticles   = 1500;
		a.weather.maxSnowParticles   = 900;
		a.weather.groundLevel        = -3.5f;
		reg.get<WeatherComponent>(weather) = a.weather;

		// ── "Panel": the UI component family ─────────────────────────────────
		const Entity panel = world.createEntity("Panel");

		a.uiCanvas.width      = 1280.0f;
		a.uiCanvas.height     = 720.0f;
		a.uiCanvas.renderMode = UIRenderMode::WorldSpace;
		a.uiCanvas.active     = false;
		a.uiCanvas.scaleMode  = HE::UICanvasScaleMode::ConstantPixel;
		reg.emplace<UICanvasComponent>(panel, a.uiCanvas);

		a.uiElement.position = { 12.0f, 34.0f };
		a.uiElement.size     = { 240.0f, 60.0f };
		a.uiElement.pivot    = { 0.25f, 0.75f };
		a.uiElement.rotation = 15.0f;
		a.uiElement.anchor   = UIAnchor::BottomRight;
		a.uiElement.layer    = 7;
		a.uiElement.active   = false;
		reg.emplace<UIElementComponent>(panel, a.uiElement);

		a.uiText.text     = "Press Start";
		a.uiText.fontSize = 28.0f;
		a.uiText.color    = { 0.1f, 0.2f, 0.3f, 0.4f };
		a.uiText.font     = "Fonts/Orbitron-Bold.hasset";
		// Transient: set to prove it is NOT written (must read back 0).
		a.uiText.fontAtlasKey = 0xABCDu;
		a.uiText.alignH       = 2;
		a.uiText.alignV       = 0;
		a.uiText.shadow       = true;
		a.uiText.shadowOffset = { -3.0f, 4.5f };
		a.uiText.shadowColor  = { 0.15f, 0.25f, 0.35f, 0.45f };
		a.uiText.outlineWidth = 1.5f;
		a.uiText.outlineColor = { 0.55f, 0.65f, 0.75f, 0.85f };
		reg.emplace<UITextComponent>(panel, a.uiText);

		a.uiImage.materialAssetId = HE::UUID::generate();
		a.uiImage.tint            = { 0.5f, 0.6f, 0.7f, 0.8f };
		a.uiImage.textureAssetId  = HE::UUID::generate();
		a.uiImage.uvMin           = { 0.25f, 0.5f };
		a.uiImage.uvMax           = { 0.75f, 0.875f };
		a.uiImage.slice           = { 8.0f, 9.0f, 10.0f, 11.0f };
		a.uiImage.pixelated       = true;
		reg.emplace<UIImageComponent>(panel, a.uiImage);

		a.uiButton.normalColor     = { 0.11f, 0.12f, 0.13f, 0.14f };
		a.uiButton.hoveredColor    = { 0.21f, 0.22f, 0.23f, 0.24f };
		a.uiButton.pressedColor    = { 0.31f, 0.32f, 0.33f, 0.34f };
		a.uiButton.onClickFunction = "OnStartClicked";
		reg.emplace<UIButtonComponent>(panel, a.uiButton);

		// The panel is switched off: the one component that is a tag rather
		// than values, so the round trip has to bring back its presence.
		HE::setEntityActive(reg, panel, false);

		// A rock the landscape water foams around (Thema 232).
		{
			const Entity rock = world.createEntity("Rock");
			reg.emplace<TransformComponent>(rock, TransformComponent{});
			WaterObstacleComponent wo;
			wo.enabled = false; wo.foam = 2.5f; wo.margin = 1.25f; wo.wake = 7.5f;
			reg.emplace<WaterObstacleComponent>(rock, wo);
			// …with a name plate hanging over it (WorldWidgetComponent).
			WorldWidgetComponent plate;
			plate.widgetAsset = "UI/NamePlate.hasset";
			plate.offset = { 0.5f, 3.0f, 0.0f }; plate.maxDistance = 12.0f; plate.visible = false;
			plate.pixelsPerMetre = 128.0f; plate.faceCamera = false; plate.lit = true;
			reg.emplace<WorldWidgetComponent>(rock, plate);
		}

		return a;
	}

	void verifyEveryComponent(HorizonWorld& world, const AuthoredComponents& a)
	{
		auto& reg = world.registry();

		const Entity actor = findEntityByName(world, "Actor");
		REQUIRE((actor != entt::null));

		{
			const auto* t = reg.try_get<TransformComponent>(actor);
			REQUIRE(t != nullptr);
			checkVec3(t->position, a.transform.position);
			checkVec3(t->rotation, a.transform.rotation);
			checkVec3(t->scale,    a.transform.scale);
		}
		{
			const auto* t = reg.try_get<Transform2DComponent>(actor);
			REQUIRE(t != nullptr);
			checkVec2(t->position, a.transform2d.position);
			CHECK(t->rotation == doctest::Approx(a.transform2d.rotation));
			checkVec2(t->scale, a.transform2d.scale);
		}
		{
			const auto* m = reg.try_get<MeshComponent>(actor);
			REQUIRE(m != nullptr);
			CHECK(m->meshAssetId    == a.mesh.meshAssetId);
			CHECK(m->lodBias        == a.mesh.lodBias);
			CHECK(m->visible        == a.mesh.visible);
			CHECK(m->castsShadow    == a.mesh.castsShadow);
			CHECK(m->receivesShadow == a.mesh.receivesShadow);
		}
		{
			const auto* m = reg.try_get<MaterialComponent>(actor);
			REQUIRE(m != nullptr);
			CHECK(m->materialAssetId == a.material.materialAssetId);
			REQUIRE(m->paramOverrides.size() == a.material.paramOverrides.size());
			CHECK(m->paramOverrides[0].name == a.material.paramOverrides[0].name);
			for (int k = 0; k < 4; ++k)
				CHECK(m->paramOverrides[0].value[k] ==
				      doctest::Approx(a.material.paramOverrides[0].value[k]));
		}
		{
			const auto* c = reg.try_get<CameraComponent>(actor);
			REQUIRE(c != nullptr);
			CHECK(c->fovDegrees   == doctest::Approx(a.camera.fovDegrees));
			CHECK(c->nearPlane    == doctest::Approx(a.camera.nearPlane));
			CHECK(c->farPlane     == doctest::Approx(a.camera.farPlane));
			CHECK(c->isMain       == a.camera.isMain);
			CHECK(c->orthographic == a.camera.orthographic);
		}
		{
			const auto* rig = reg.try_get<CameraRigComponent>(actor);
			REQUIRE(rig != nullptr);
			CHECK(rig->mode == a.cameraRig.mode);
			CHECK(rig->target == a.cameraRig.target);
			checkVec3(rig->pivotOffset, a.cameraRig.pivotOffset);
			checkVec3(rig->armOffset,   a.cameraRig.armOffset);
			CHECK(rig->armLength      == doctest::Approx(a.cameraRig.armLength));
			CHECK(rig->yaw            == doctest::Approx(a.cameraRig.yaw));
			CHECK(rig->pitch          == doctest::Approx(a.cameraRig.pitch));
			CHECK(rig->roll           == doctest::Approx(a.cameraRig.roll));
			CHECK(rig->sensitivity    == doctest::Approx(a.cameraRig.sensitivity));
			CHECK(rig->pitchMin       == doctest::Approx(a.cameraRig.pitchMin));
			CHECK(rig->pitchMax       == doctest::Approx(a.cameraRig.pitchMax));
			CHECK(rig->targetYaw      == a.cameraRig.targetYaw);
			CHECK(rig->targetTurnRate == doctest::Approx(a.cameraRig.targetTurnRate));
			CHECK(rig->hideTargetMesh  == a.cameraRig.hideTargetMesh);
			CHECK(rig->collision       == a.cameraRig.collision);
			CHECK(rig->collisionRadius == doctest::Approx(a.cameraRig.collisionRadius));
			CHECK(rig->lag.enabled       == a.cameraRig.lag.enabled);
			CHECK(rig->lag.positionSpeed == doctest::Approx(a.cameraRig.lag.positionSpeed));
			CHECK(rig->lag.rotationSpeed == doctest::Approx(a.cameraRig.lag.rotationSpeed));
			CHECK(rig->lag.maxDistance   == doctest::Approx(a.cameraRig.lag.maxDistance));
			CHECK(rig->lag.snapDistance  == doctest::Approx(a.cameraRig.lag.snapDistance));
			// The smoothed pose is not scene data — it comes back at its default.
			CHECK_FALSE(rig->hasLagState);
			CHECK(rig->armYaw   == doctest::Approx(0.0f));
			CHECK(rig->armPitch == doctest::Approx(0.0f));
			// Neither is the rest of the play session: no shake carries over,
			// no kick, no half-finished blend.
			for (const auto& s : rig->shakes) CHECK(s.id == 0u);
			CHECK_FALSE(rig->fovKick.active);
			CHECK(rig->blend.duration  == doctest::Approx(0.0f));
			CHECK(rig->blend.remaining == doctest::Approx(0.0f));
			CHECK_FALSE(rig->isBlending());
			CHECK_FALSE(rig->hasLastWritten);
			// Runtime-only: a fresh session has hidden nothing yet.
			CHECK((rig->meshHiddenEntity == entt::null));
		}
		{
			const auto* mv = reg.try_get<MovementComponent>(actor);
			REQUIRE(mv != nullptr);
			CHECK(mv->maxSpeed         == doctest::Approx(a.movement.maxSpeed));
			CHECK(mv->turnRate         == doctest::Approx(a.movement.turnRate));
			CHECK(mv->orientToMovement == a.movement.orientToMovement);
			// This frame's intent is NOT persisted — a saved character resumes
			// standing still, not mid-stride.
			CHECK(mv->moveInput == glm::vec3(0.0f));
			CHECK(mv->lookYaw   == doctest::Approx(0.0f));
		}
		{
			const auto* nc = reg.try_get<NetworkComponent>(actor);
			REQUIRE(nc != nullptr);
			CHECK(nc->replicates         == a.network.replicates);
			CHECK(nc->relevanceRadius    == doctest::Approx(a.network.relevanceRadius));
			CHECK(nc->replicateTransform == a.network.replicateTransform);
			CHECK(nc->maxSpeed           == doctest::Approx(a.network.maxSpeed));
			CHECK(nc->maxVerticalSpeed   == doctest::Approx(a.network.maxVerticalSpeed));
			// Not persisted: a loaded entity is "not registered yet", owned by
			// the server, until a session says otherwise.
			CHECK(nc->netId == 0u);
			CHECK(nc->owner == 0u);
		}
		{
			const auto* l = reg.try_get<LightComponent>(actor);
			REQUIRE(l != nullptr);
			CHECK(l->type == a.light.type);
			checkVec3(l->color, a.light.color);
			CHECK(l->intensity    == doctest::Approx(a.light.intensity));
			CHECK(l->range        == doctest::Approx(a.light.range));
			CHECK(l->spotAngle    == doctest::Approx(a.light.spotAngle));
			CHECK(l->cullDistance == doctest::Approx(a.light.cullDistance));
			CHECK(l->castsShadow  == a.light.castsShadow);
			CHECK(l->visible      == a.light.visible);
		}
		{
			const auto* r = reg.try_get<RigidBodyComponent>(actor);
			REQUIRE(r != nullptr);
			CHECK(r->type        == a.rigidbody.type);
			CHECK(r->mass        == doctest::Approx(a.rigidbody.mass));
			CHECK(r->friction    == doctest::Approx(a.rigidbody.friction));
			CHECK(r->restitution == doctest::Approx(a.rigidbody.restitution));
			CHECK(r->is2D        == a.rigidbody.is2D);
			CHECK(r->collisionLayer == a.rigidbody.collisionLayer);
		}
		{
			const auto* col = reg.try_get<ColliderComponent>(actor);
			REQUIRE(col != nullptr);
			CHECK(col->shape == a.collider.shape);
			checkVec3(col->halfExtents, a.collider.halfExtents);
			CHECK(col->radius    == doctest::Approx(a.collider.radius));
			CHECK(col->height    == doctest::Approx(a.collider.height));
			CHECK(col->isTrigger == a.collider.isTrigger);
			CHECK(col->surface   == a.collider.surface);
		}
		{
			const auto* cc = reg.try_get<CharacterControllerComponent>(actor);
			REQUIRE(cc != nullptr);
			CHECK(cc->slopeLimit == doctest::Approx(a.characterController.slopeLimit));
			CHECK(cc->stepHeight == doctest::Approx(a.characterController.stepHeight));
			CHECK(cc->skinWidth  == doctest::Approx(a.characterController.skinWidth));
			CHECK(cc->mass       == doctest::Approx(a.characterController.mass));
			CHECK(cc->gravity    == doctest::Approx(a.characterController.gravity));
			CHECK(cc->collisionLayer == a.characterController.collisionLayer);
		}
		{
			const auto* s = reg.try_get<ScriptComponent>(actor);
			REQUIRE(s != nullptr);
			CHECK(s->scriptAssetId == a.script.scriptAssetId);
			CHECK(s->moduleName    == a.script.moduleName);
			CHECK(s->enabled       == a.script.enabled);
			REQUIRE(s->properties.size() == a.script.properties.size());
			for (const auto& [key, want] : a.script.properties)
			{
				REQUIRE(s->properties.count(key));
				const ScriptPropValue& got = s->properties.at(key);
				CHECK(got.type == want.type);
				switch (want.type)
				{
				case ScriptPropType::Float:  CHECK(got.f == doctest::Approx(want.f)); break;
				case ScriptPropType::Int:    CHECK(got.i == want.i);                  break;
				case ScriptPropType::Bool:   CHECK(got.b == want.b);                  break;
				case ScriptPropType::String: CHECK(got.s == want.s);                  break;
				}
			}
		}
		{
			const auto* an = reg.try_get<AnimatorComponent>(actor);
			REQUIRE(an != nullptr);
			CHECK(an->clipAssetId   == a.animator.clipAssetId);
			CHECK(an->playbackTime  == doctest::Approx(a.animator.playbackTime));
			CHECK(an->playbackSpeed == doctest::Approx(a.animator.playbackSpeed));
			CHECK(an->looping       == a.animator.looping);
			CHECK(an->playing       == a.animator.playing);
		}
		{
			const auto* ab = reg.try_get<AnimatorBlendComponent>(actor);
			REQUIRE(ab != nullptr);
			CHECK(ab->clipAId       == a.animatorBlend.clipAId);
			CHECK(ab->clipBId       == a.animatorBlend.clipBId);
			CHECK(ab->blendAlpha    == doctest::Approx(a.animatorBlend.blendAlpha));
			CHECK(ab->playbackTime  == doctest::Approx(a.animatorBlend.playbackTime));
			CHECK(ab->playbackSpeed == doctest::Approx(a.animatorBlend.playbackSpeed));
			CHECK(ab->looping       == a.animatorBlend.looping);
			CHECK(ab->playing       == a.animatorBlend.playing);
		}
		{
			const auto* sm = reg.try_get<AnimatorStateMachineComponent>(actor);
			REQUIRE(sm != nullptr);
			CHECK(sm->stateMachineAssetId == a.stateMachine.stateMachineAssetId);
			CHECK(sm->currentStateName    == a.stateMachine.currentStateName);
			REQUIRE(sm->params.size() == a.stateMachine.params.size());
			for (const auto& [key, want] : a.stateMachine.params)
			{
				REQUIRE(sm->params.count(key));
				CHECK(sm->params.at(key) == doctest::Approx(want));
			}
			CHECK_FALSE(sm->legacy.hasData); // current format, no migration staging
		}
		{
			const auto* pa = reg.try_get<PropertyAnimatorComponent>(actor);
			REQUIRE(pa != nullptr);
			CHECK(pa->clipId        == a.propertyAnimator.clipId);
			CHECK(pa->playbackTime  == doctest::Approx(a.propertyAnimator.playbackTime));
			CHECK(pa->playbackSpeed == doctest::Approx(a.propertyAnimator.playbackSpeed));
			CHECK(pa->looping       == a.propertyAnimator.looping);
			CHECK(pa->playing       == a.propertyAnimator.playing);
		}
		{
			const auto* sk = reg.try_get<SkeletalMeshComponent>(actor);
			REQUIRE(sk != nullptr);
			CHECK(sk->meshAssetId    == a.skeletalMesh.meshAssetId);
			CHECK(sk->visible        == a.skeletalMesh.visible);
			CHECK(sk->castsShadow    == a.skeletalMesh.castsShadow);
			CHECK(sk->receivesShadow == a.skeletalMesh.receivesShadow);
		}
		{
			const auto* as = reg.try_get<AudioSourceComponent>(actor);
			REQUIRE(as != nullptr);
			CHECK(as->assetId       == a.audioSource.assetId);
			CHECK(as->busName       == a.audioSource.busName);
			CHECK(as->volume        == doctest::Approx(a.audioSource.volume));
			CHECK(as->pitch         == doctest::Approx(a.audioSource.pitch));
			CHECK(as->range         == doctest::Approx(a.audioSource.range));
			CHECK(as->innerRange    == doctest::Approx(a.audioSource.innerRange));
			CHECK(as->rolloffFactor == doctest::Approx(a.audioSource.rolloffFactor));
			CHECK(as->loop          == a.audioSource.loop);
			CHECK(as->playOnStart   == a.audioSource.playOnStart);
			CHECK(as->spatial       == a.audioSource.spatial);
		}
		{
			const auto* al = reg.try_get<AudioListenerComponent>(actor);
			REQUIRE(al != nullptr);
			CHECK(al->masterVolume == doctest::Approx(a.audioListener.masterVolume));
		}
		{
			const auto* ps = reg.try_get<ParticleSystemComponent>(actor);
			REQUIRE(ps != nullptr);
			CHECK(ps->particleAssetId == a.particleSystem.particleAssetId);
			CHECK(ps->visible         == a.particleSystem.visible);
			CHECK(ps->playing         == a.particleSystem.playing);
			CHECK(ps->followRotation  == a.particleSystem.followRotation);
			CHECK_FALSE(ps->legacy.hasData); // current format, no migration staging
		}
		{
			const auto* lod = reg.try_get<LODComponent>(actor);
			REQUIRE(lod != nullptr);
			REQUIRE(lod->levels.size() == a.lod.levels.size());
			for (size_t i = 0; i < a.lod.levels.size(); ++i)
			{
				CHECK(lod->levels[i].meshId == a.lod.levels[i].meshId);
				CHECK(lod->levels[i].maxDistance ==
				      doctest::Approx(a.lod.levels[i].maxDistance));
			}
		}
		{
			const auto* pl = reg.try_get<PrefabInstanceComponent>(actor);
			REQUIRE(pl != nullptr);
			CHECK(pl->asset == a.prefabLink.asset);
			CHECK(pl->bindings  == a.prefabLink.bindings);
			CHECK(pl->overrides == a.prefabLink.overrides);
		}
		{
			const auto* na = reg.try_get<NavAgentComponent>(actor);
			REQUIRE(na != nullptr);
			checkVec3(na->targetPos, a.navAgent.targetPos);
			CHECK(na->speed        == doctest::Approx(a.navAgent.speed));
			CHECK(na->stoppingDist == doctest::Approx(a.navAgent.stoppingDist));
		}

		const Entity land = findEntityByName(world, "Land");
		REQUIRE((land != entt::null));
		{
			const auto* t = reg.try_get<TerrainComponent>(land);
			REQUIRE(t != nullptr);
			CHECK(t->sizeX            == doctest::Approx(a.terrain.sizeX));
			CHECK(t->sizeZ            == doctest::Approx(a.terrain.sizeZ));
			CHECK(t->resolution       == a.terrain.resolution);
			CHECK(t->heightScale      == doctest::Approx(a.terrain.heightScale));
			CHECK(t->seed             == a.terrain.seed);
			CHECK(t->lodDistanceScale == doctest::Approx(a.terrain.lodDistanceScale));
			CHECK(t->octaves          == a.terrain.octaves);
			CHECK(t->frequency        == doctest::Approx(a.terrain.frequency));
			CHECK(t->lacunarity       == doctest::Approx(a.terrain.lacunarity));
			CHECK(t->gain             == doctest::Approx(a.terrain.gain));
			CHECK(t->uvTiling         == doctest::Approx(a.terrain.uvTiling));
			CHECK(t->heightmapTexture == a.terrain.heightmapTexture);
			CHECK(t->weightRes        == a.terrain.weightRes);
			// The blobs matter most: a wrong size makes the loader drop them silently.
			REQUIRE(t->layerWeights.size() == a.terrain.layerWeights.size());
			CHECK(t->layerWeights == a.terrain.layerWeights);
			REQUIRE(t->sculptHeights.size() == a.terrain.sculptHeights.size());
			for (size_t i = 0; i < a.terrain.sculptHeights.size(); ++i)
				CHECK(t->sculptHeights[i] == doctest::Approx(a.terrain.sculptHeights[i]));
			// The water: bodies (level, source), counter and every cell.
			REQUIRE(a.terrain.water.wetCells() > 0);
			CHECK(HE::water::sameContent(t->water, a.terrain.water));
			CHECK(t->water.bodies.size() == 2);
			CHECK(t->water.bodies[0].fromSpline());
		}
		{
			const auto* f = reg.try_get<FoliageComponent>(land);
			REQUIRE(f != nullptr);
			CHECK(f->visible         == a.foliage.visible);
			CHECK(f->layers[0].meshAssetId     == a.foliage.layers[0].meshAssetId);
			CHECK(f->layers[0].materialAssetId == a.foliage.layers[0].materialAssetId);
			CHECK(f->layers[0].density         == doctest::Approx(a.foliage.layers[0].density));
			CHECK(f->layers[0].seed            == a.foliage.layers[0].seed);
			CHECK(f->layers[0].minScale        == doctest::Approx(a.foliage.layers[0].minScale));
			CHECK(f->layers[0].maxScale        == doctest::Approx(a.foliage.layers[0].maxScale));
			CHECK(f->layers[0].drawDistance    == doctest::Approx(a.foliage.layers[0].drawDistance));
		}

		const Entity weather = world.weatherEntity();
		REQUIRE((weather != entt::null));
		{
			const auto* w = reg.try_get<WeatherComponent>(weather);
			REQUIRE(w != nullptr);
			CHECK(w->currentKind        == a.weather.currentKind);
			CHECK(w->targetKind         == a.weather.targetKind);
			CHECK(w->intensity          == doctest::Approx(a.weather.intensity));
			CHECK(w->puddleAmount       == doctest::Approx(a.weather.puddleAmount));
			CHECK(w->snowCover          == doctest::Approx(a.weather.snowCover));
			CHECK(w->puddleSize         == doctest::Approx(a.weather.puddleSize));
			CHECK(w->thunder            == doctest::Approx(a.weather.thunder));
			CHECK(w->transitionDuration == doctest::Approx(a.weather.transitionDuration));
			CHECK(w->autoCycle          == a.weather.autoCycle);
			CHECK(w->cycleSeconds       == doctest::Approx(a.weather.cycleSeconds));
			CHECK(w->thunderSound       == a.weather.thunderSound);
			CHECK(w->rainSound          == a.weather.rainSound);
			CHECK(w->windSound          == a.weather.windSound);
			CHECK(w->snowSound          == a.weather.snowSound);
			CHECK(w->stormSound         == a.weather.stormSound);
			CHECK(w->soundEnabled       == a.weather.soundEnabled);
			CHECK(w->soundVolume        == doctest::Approx(a.weather.soundVolume));
			CHECK(w->soundBus           == a.weather.soundBus);
			CHECK(w->maxRainParticles   == a.weather.maxRainParticles);
			CHECK(w->maxSnowParticles   == a.weather.maxSnowParticles);
			CHECK(w->groundLevel        == doctest::Approx(a.weather.groundLevel));
			// Deliberately reset on load so a reloaded scene doesn't reclaim the
			// authored env values (see the `prevTarget` line in SceneSerializer).
			CHECK(w->prevTarget == a.weather.targetKind);
		}

		const Entity panel = findEntityByName(world, "Panel");
		REQUIRE((panel != entt::null));
		{
			const auto* c = reg.try_get<UICanvasComponent>(panel);
			REQUIRE(c != nullptr);
			CHECK(c->width      == doctest::Approx(a.uiCanvas.width));
			CHECK(c->height     == doctest::Approx(a.uiCanvas.height));
			CHECK(c->renderMode == a.uiCanvas.renderMode);
			CHECK(c->active     == a.uiCanvas.active);
			CHECK(c->scaleMode  == a.uiCanvas.scaleMode);
		}
		{
			const auto* e = reg.try_get<UIElementComponent>(panel);
			REQUIRE(e != nullptr);
			checkVec2(e->position, a.uiElement.position);
			checkVec2(e->size,     a.uiElement.size);
			checkVec2(e->pivot,    a.uiElement.pivot);
			CHECK(e->rotation == doctest::Approx(a.uiElement.rotation));
			CHECK(e->anchor   == a.uiElement.anchor);
			CHECK(e->layer    == a.uiElement.layer);
			CHECK(e->active   == a.uiElement.active);
		}
		{
			const auto* t = reg.try_get<UITextComponent>(panel);
			REQUIRE(t != nullptr);
			CHECK(t->text     == a.uiText.text);
			CHECK(t->fontSize == doctest::Approx(a.uiText.fontSize));
			checkVec4(t->color, a.uiText.color);
			CHECK(t->font == a.uiText.font);
			CHECK(t->fontAtlasKey == 0u);   // baked key is per-session, re-resolved at extract
			CHECK(t->alignH == a.uiText.alignH);
			CHECK(t->alignV == a.uiText.alignV);
			CHECK(t->shadow == a.uiText.shadow);
			checkVec2(t->shadowOffset, a.uiText.shadowOffset);
			checkVec4(t->shadowColor,  a.uiText.shadowColor);
			CHECK(t->outlineWidth == doctest::Approx(a.uiText.outlineWidth));
			checkVec4(t->outlineColor, a.uiText.outlineColor);
		}
		{
			const auto* img = reg.try_get<UIImageComponent>(panel);
			REQUIRE(img != nullptr);
			CHECK(img->materialAssetId == a.uiImage.materialAssetId);
			checkVec4(img->tint, a.uiImage.tint);
			CHECK(img->textureAssetId == a.uiImage.textureAssetId);
			checkVec2(img->uvMin, a.uiImage.uvMin);
			checkVec2(img->uvMax, a.uiImage.uvMax);
			checkVec4(img->slice, a.uiImage.slice);
			CHECK(img->pixelated == a.uiImage.pixelated);
		}
		{
			const auto* b = reg.try_get<UIButtonComponent>(panel);
			REQUIRE(b != nullptr);
			checkVec4(b->normalColor,  a.uiButton.normalColor);
			checkVec4(b->hoveredColor, a.uiButton.hoveredColor);
			checkVec4(b->pressedColor, a.uiButton.pressedColor);
			CHECK(b->onClickFunction == a.uiButton.onClickFunction);
		}
		// The "Active" switch: the panel was off, the actor never touched.
		CHECK(reg.all_of<InactiveComponent>(panel));
		CHECK_FALSE(HE::isEntityActiveSelf(reg, panel));
		CHECK(HE::isEntityActiveSelf(reg, actor));
		{
			const Entity rock = findEntityByName(world, "Rock");
			REQUIRE((rock != entt::null));
			const auto* p = reg.try_get<WorldWidgetComponent>(rock);
			REQUIRE(p != nullptr);
			CHECK(p->widgetAsset == "UI/NamePlate.hasset");
			checkVec3(p->offset, { 0.5f, 3.0f, 0.0f });
			CHECK(p->pixelsPerMetre == doctest::Approx(128.0f));
			CHECK_FALSE(p->faceCamera);
			CHECK(p->lit);
			CHECK(p->maxDistance == doctest::Approx(12.0f));
			CHECK_FALSE(p->visible);
		}
	}
}

TEST_CASE("Every component the save path writes is a key the loader admits to knowing")
{
	// The drift this catches: a component wired into BOTH save and load still
	// counts as "unknown" until its key is added to isKnownComponentKey by hand,
	// and loading then warns that it is being DROPPED when it is not. That is
	// worse than a missing warning — it is a false alarm on the one message whose
	// job is to flag real data loss, and people stop reading those.
	//
	// Reproduced live: a Camera Rig on a cube warned on every PIE start while
	// loading perfectly. saveState and __name had the same gap, unnoticed.
	HorizonWorld world;
	populateEveryComponent(world);

	// Two components the shared fixture does not carry, added HERE rather than
	// to it: this test only needs them WRITTEN, and joining the fixture would
	// also enlist them in the field-by-field round-trip below, which is a wider
	// change than the gap being closed. The gap is real — "rootmotion" was
	// written and read for months without ever being a known key, so every scene
	// with root motion logged that it was being dropped while loading fine, and
	// the guard that exists to catch exactly that never saw the component.
	{
		auto& reg = world.registry();
		const Entity animated = world.createEntity("Animated");
		reg.emplace<TransformComponent>(animated, TransformComponent{});
		RootMotionComponent rm; rm.mode = RootMotionComponent::Mode::Transform;
		reg.emplace<RootMotionComponent>(animated, rm);
		AnimationLayerComponent lc;
		lc.layers.push_back(AnimationLayerComponent::Layer{});
		reg.emplace<AnimationLayerComponent>(animated, std::move(lc));
	}

	const fs::path file = fs::temp_directory_path() / "he_test_known_keys.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	std::ifstream in(file);
	REQUIRE(in.good());
	nlohmann::json scene;
	in >> scene;
	in.close();
	he_test::removeQuiet(file);

	size_t checked = 0;
	for (const auto& e : scene.value("entities", nlohmann::json::array()))
	{
		const auto comps = e.find("components");
		if (comps == e.end() || !comps->is_object()) continue;
		for (auto it = comps->begin(); it != comps->end(); ++it)
		{
			INFO("component key '", it.key(), "' is written by save() but the "
			     "loader does not list it as known");
			CHECK(SceneSerializer::isKnownComponentKey(it.key()));
			++checked;
		}
	}
	// Guard against the test passing because it looked at nothing.
	CHECK(checked > 20);

	// The single-entity (collaboration) blob carries the display name alongside
	// the components, so that key has to be admitted too.
	CHECK(SceneSerializer::isKnownComponentKey("__name"));
}

TEST_CASE("Every component the save path writes can be removed again by its key")
{
	// removeComponentByKey is the third hand-maintained table beside save and
	// load (prefab propagation uses it to take away what an asset dropped). A
	// key it does not know would leave a component standing that the asset no
	// longer has — so, like the known-key list, it is checked against what the
	// save path actually writes: after removal by key, the block is gone.
	HorizonWorld world;
	populateEveryComponent(world);
	{
		auto& reg = world.registry();
		const Entity animated = world.createEntity("Animated");
		reg.emplace<TransformComponent>(animated, TransformComponent{});
		RootMotionComponent rm; rm.mode = RootMotionComponent::Mode::Transform;
		reg.emplace<RootMotionComponent>(animated, rm);
		AnimationLayerComponent lc;
		lc.layers.push_back(AnimationLayerComponent::Layer{});
		reg.emplace<AnimationLayerComponent>(animated, std::move(lc));
	}

	SceneSerializer ser;
	size_t checked = 0;
	for (Entity e : world.registry().view<NameComponent>())
	{
		if (e == world.rootEntity()) continue;
		const auto before = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
		for (const auto& [key, block] : before.items())
		{
			(void)block;
			if (key == "__name") { CHECK_FALSE(SceneSerializer::removeComponentByKey(world, e, key)); continue; }
			INFO("component key '", key, "' is written by the save path but "
			     "removeComponentByKey does not know it");
			CHECK(SceneSerializer::removeComponentByKey(world, e, key));
			const auto after = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
			CHECK_FALSE(after.contains(key));
			// Gone means gone: a second removal has nothing to remove.
			CHECK_FALSE(SceneSerializer::removeComponentByKey(world, e, key));
			++checked;
		}
	}
	CHECK(checked > 20);
	CHECK_FALSE(SceneSerializer::removeComponentByKey(world, world.rootEntity(), "no-such-component"));
}

TEST_CASE("Every component the save path writes can be reset to its defaults by its key")
{
	// The mirror of the removal test for the Details panel's "Reset to
	// Default". The two share one X-macro list in the serializer, so this
	// mostly proves the list is complete against the save path; what it checks
	// beyond that is the contract: a reset component is what a freshly
	// constructed one serialises to, a missing one is refused rather than
	// added, and the two keys that are not values (the prefab link, the
	// inactive tag) are refused.
	HorizonWorld world;
	populateEveryComponent(world);
	{
		auto& reg = world.registry();
		const Entity animated = world.createEntity("Animated");
		reg.emplace<TransformComponent>(animated, TransformComponent{});
		RootMotionComponent rm; rm.mode = RootMotionComponent::Mode::Transform;
		reg.emplace<RootMotionComponent>(animated, rm);
		AnimationLayerComponent lc;
		lc.layers.push_back(AnimationLayerComponent::Layer{});
		reg.emplace<AnimationLayerComponent>(animated, std::move(lc));
	}

	SceneSerializer ser;
	size_t checked = 0, changed = 0;
	for (Entity e : world.registry().view<NameComponent>())
	{
		if (e == world.rootEntity()) continue;
		const auto before = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
		for (const auto& [key, block] : before.items())
		{
			if (key == "__name" || key == "prefab" || key == "inactive")
			{
				CHECK_FALSE(SceneSerializer::resetComponentByKey(world, e, key));
				// Refused means untouched.
				const auto still = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
				CHECK(still[key] == block);
				continue;
			}
			INFO("component key '", key, "' is written by the save path but "
			     "resetComponentByKey does not know it");
			CHECK(SceneSerializer::resetComponentByKey(world, e, key));
			const auto after = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
			// Still there — a reset is not a removal ...
			REQUIRE(after.contains(key));
			// ... and the populate helper authored non-default values into
			// (nearly) every component, so most blocks have to differ now.
			if (after[key] != block) ++changed;
			// Idempotent: resetting a default component changes nothing.
			CHECK(SceneSerializer::resetComponentByKey(world, e, key));
			const auto again = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
			CHECK(again[key] == after[key]);
			++checked;
		}
	}
	CHECK(checked > 20);
	CHECK(changed > 15);
	// Never an add: an entity without the component is left without it.
	const Entity bare = world.createEntity("Bare");
	CHECK_FALSE(SceneSerializer::resetComponentByKey(world, bare, "light"));
	CHECK_FALSE(world.registry().all_of<LightComponent>(bare));
	CHECK_FALSE(SceneSerializer::resetComponentByKey(world, bare, "no-such-component"));
}

TEST_CASE("A component travels through the clipboard as text and lands as a scene load would")
{
	// The Details panel's Copy/Paste. The envelope names its key so the paste
	// menu can say what it holds; the block inside is the scene format's, so a
	// pasted component is exactly what a saved-and-reloaded one would be.
	HorizonWorld world;
	auto& reg = world.registry();
	SceneSerializer ser;

	const Entity src = world.createEntity("Lamp");
	LightComponent authored;
	authored.color       = { 0.2f, 0.4f, 0.9f };
	authored.intensity   = 7.5f;
	authored.range       = 42.0f;
	authored.castsShadow = true;
	reg.emplace<LightComponent>(src, authored);

	const std::string text = ser.exportComponentText(world, src, "light");
	REQUIRE_FALSE(text.empty());
	CHECK(SceneSerializer::componentKeyOfText(text) == "light");

	SUBCASE("onto an entity that lacks the component: added")
	{
		const Entity dst = world.createEntity("Other");
		REQUIRE_FALSE(reg.all_of<LightComponent>(dst));
		CHECK(ser.importComponentText(world, dst, text));
		const auto* l = reg.try_get<LightComponent>(dst);
		REQUIRE(l != nullptr);
		checkVec3(l->color, authored.color);
		CHECK(l->intensity   == doctest::Approx(authored.intensity));
		CHECK(l->range       == doctest::Approx(authored.range));
		CHECK(l->castsShadow == authored.castsShadow);
		// The source is untouched by its own copy.
		CHECK(reg.get<LightComponent>(src).intensity == doctest::Approx(authored.intensity));
	}
	SUBCASE("onto an entity that has it: values overwritten, nothing else touched")
	{
		const Entity dst = world.createEntity("Other");
		LightComponent theirs; theirs.intensity = 1.0f;
		reg.emplace<LightComponent>(dst, theirs);
		reg.emplace<TransformComponent>(dst, TransformComponent{});
		CHECK(ser.importComponentText(world, dst, text));
		CHECK(reg.get<LightComponent>(dst).intensity == doctest::Approx(authored.intensity));
		CHECK(reg.all_of<TransformComponent>(dst));
		// One component per envelope: the paste did not smuggle a name along.
		CHECK(reg.get<NameComponent>(dst).name == "Other");
	}
	SUBCASE("what is not a component clip is refused, quietly")
	{
		const Entity dst = world.createEntity("Other");
		CHECK(SceneSerializer::componentKeyOfText("").empty());
		CHECK(SceneSerializer::componentKeyOfText("some/path/to/asset.hasset").empty());
		CHECK(SceneSerializer::componentKeyOfText("{\"horizonComponent\": 3}").empty());
		CHECK(SceneSerializer::componentKeyOfText(
			"{\"horizonComponent\": \"no-such-component\", \"values\": {}}").empty());
		CHECK(SceneSerializer::componentKeyOfText(
			"{\"horizonComponent\": \"light\", \"values\": 5}").empty());
		CHECK_FALSE(ser.importComponentText(world, dst, "not json at all"));
		CHECK_FALSE(reg.all_of<LightComponent>(dst));
		// A component the entity does not carry cannot be copied ...
		CHECK(ser.exportComponentText(world, dst, "light").empty());
		// ... and the two non-values never can: the name is not a component,
		// the prefab link is identity.
		CHECK(ser.exportComponentText(world, src, "__name").empty());
		reg.emplace<PrefabInstanceComponent>(src);
		CHECK(ser.exportComponentText(world, src, "prefab").empty());
		CHECK(SceneSerializer::componentKeyOfText(
			"{\"horizonComponent\": \"prefab\", \"values\": {}}").empty());
	}
	SUBCASE("the inactive tag travels too")
	{
		HE::setEntityActive(reg, src, false);
		const std::string off = ser.exportComponentText(world, src, "inactive");
		REQUIRE_FALSE(off.empty());
		CHECK(SceneSerializer::componentKeyOfText(off) == "inactive");
		const Entity dst = world.createEntity("Other");
		CHECK(HE::isEntityActiveSelf(reg, dst));
		CHECK(ser.importComponentText(world, dst, off));
		CHECK_FALSE(HE::isEntityActiveSelf(reg, dst));
	}
}

TEST_CASE("Switched off is inherited down the hierarchy and cheap to ask when nothing is off")
{
	HorizonWorld world;
	auto& reg = world.registry();
	const Entity room  = world.createEntity("Room");
	const Entity chair = world.createEntity("Chair");
	const Entity leg   = world.createEntity("Leg");
	world.reparentEntity(chair, room);
	world.reparentEntity(leg, chair);

	// A fresh world has the pool (reserved up front) and nothing in it.
	CHECK_FALSE(HE::anyEntityInactive(reg));
	CHECK(HE::isEntityActive(reg, leg));

	HE::setEntityActive(reg, room, false);
	CHECK(HE::anyEntityInactive(reg));
	CHECK_FALSE(HE::isEntityActiveSelf(reg, room));
	// The chair's own box is still ticked — it is the room that is off.
	CHECK(HE::isEntityActiveSelf(reg, chair));
	CHECK_FALSE(HE::isEntityActive(reg, chair));
	CHECK_FALSE(HE::isEntityActive(reg, leg));

	HE::setEntityActive(reg, room, true);
	CHECK_FALSE(HE::anyEntityInactive(reg));
	CHECK(HE::isEntityActive(reg, leg));
	// Toggling twice is not an error and leaves one tag at most.
	HE::setEntityActive(reg, leg, false);
	HE::setEntityActive(reg, leg, false);
	CHECK(reg.view<InactiveComponent>().size() == 1);
	CHECK(HE::isEntityActive(reg, chair));
	CHECK_FALSE(HE::isEntityActive(reg, leg));
	// An invalid entity is not active, and asking does not blow up.
	CHECK_FALSE(HE::isEntityActive(reg, entt::null));
}

TEST_CASE("Every component survives a round-trip with non-default values in every persisted field")
{
	SUBCASE("JSON")
	{
		const fs::path file = fs::temp_directory_path() / "he_test_all_components.hescene";
		HorizonWorld world;
		const AuthoredComponents authored = populateEveryComponent(world);

		SceneSerializer ser;
		REQUIRE(ser.save(world, file, SerializeFormat::JSON));
		HorizonWorld loaded;
		REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
		verifyEveryComponent(loaded, authored);

		he_test::removeQuiet(file);
	}

	SUBCASE("binary / CBOR")
	{
		// The undo snapshot path (saveToMemory/loadFromMemory) shares buildSceneJson
		// with the file path, so this mainly guards the CBOR encoding of the base64
		// blobs and the numeric types.
		HorizonWorld world;
		const AuthoredComponents authored = populateEveryComponent(world);

		SceneSerializer ser;
		std::vector<uint8_t> blob;
		REQUIRE(ser.saveToMemory(world, blob));
		HorizonWorld loaded;
		REQUIRE(ser.loadFromMemory(loaded, blob));
		verifyEveryComponent(loaded, authored);
	}
}

TEST_CASE("World Widget: a scene saved before the plate had a size and a facing still loads")
{
	HorizonWorld world;
	const Entity e = world.createEntity("Sign");
	WorldWidgetComponent ww;
	ww.widgetAsset = "UI/Sign.hasset"; ww.pixelsPerMetre = 64.0f; ww.faceCamera = false; ww.lit = true;
	world.registry().emplace<WorldWidgetComponent>(e, ww);
	const fs::path file = fs::temp_directory_path() / "he_test_old_world_widget.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	// The old form: the block without the two keys, wherever the scene keeps it.
	nlohmann::json scene;
	{ std::ifstream in(file); in >> scene; }
	int stripped = 0;
	const std::function<void(nlohmann::json&)> strip = [&](nlohmann::json& j)
	{
		if (j.is_object() && j.contains("worldwidget"))
			stripped += static_cast<int>(j["worldwidget"].erase("pixelsPerMetre") + j["worldwidget"].erase("faceCamera")
			                             + j["worldwidget"].erase("lit"));
		if (j.is_structured()) for (auto& child : j) strip(child);
	};
	strip(scene);
	REQUIRE(stripped == 3);
	{ std::ofstream out(file); out << scene; }

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	const Entity sign = findEntityByName(loaded, "Sign");
	REQUIRE((sign != entt::null));
	const auto* p = loaded.registry().try_get<WorldWidgetComponent>(sign);
	REQUIRE(p != nullptr);
	CHECK(p->widgetAsset == "UI/Sign.hasset");
	CHECK(p->pixelsPerMetre == doctest::Approx(WorldWidgetComponent{}.pixelsPerMetre));
	CHECK(p->faceCamera);
	CHECK_FALSE(p->lit);
	he_test::removeQuiet(file);
}

TEST_CASE("NetworkComponent: the scene carries the authored levers and limits, never the session's ids")
{
	// The all-components fixture above proves the round trip; this pins the
	// SHAPE of the block, because two of the component's fields must not be in
	// it at all — and a scene saved before the anti-cheat limits existed has to
	// come back with them at 0, which is "unchecked".
	const fs::path file = fs::temp_directory_path() / "he_test_network_component.hescene";
	{
		HorizonWorld world;
		auto& reg = world.registry();
		const Entity player = world.createEntity("Player");
		reg.emplace<TransformComponent>(player, TransformComponent{});
		NetworkComponent nc;
		nc.netId = 12u; nc.owner = 2u;          // a session's doing, not the scene's
		// The switch OFF, against its default of on: the entity keeps the
		// component and its tuning, which is what a second click restores.
		nc.replicates         = false;
		nc.relevanceRadius    = 80.0f;
		nc.replicateTransform = true;
		nc.maxSpeed           = 6.5f;
		nc.maxVerticalSpeed   = 12.0f;
		reg.emplace<NetworkComponent>(player, nc);
		REQUIRE(SceneSerializer{}.save(world, file, SerializeFormat::JSON));
	}
	nlohmann::json doc;
	{
		std::ifstream in(file);
		REQUIRE(in.good());
		in >> doc;
	}
	nlohmann::json* block = nullptr;
	for (auto& e : doc["entities"])
		if (e.contains("components") && e["components"].contains("network")) block = &e["components"]["network"];
	REQUIRE(block != nullptr);
	CHECK((*block)["replicates"].get<bool>()        == false);
	CHECK((*block)["relevanceRadius"].get<float>()  == doctest::Approx(80.0f));
	CHECK((*block)["replicateTransform"].get<bool>() == true);
	CHECK((*block)["maxSpeed"].get<float>()         == doctest::Approx(6.5f));
	CHECK((*block)["maxVerticalSpeed"].get<float>() == doctest::Approx(12.0f));
	CHECK_FALSE(block->contains("netId"));
	CHECK_FALSE(block->contains("owner"));

	// An older scene: the block without the two limits and without the switch.
	// The limits come back as 0 ("unchecked"), the switch as ON — a scene saved
	// before it existed replicated everything with the component, and it must
	// keep doing so.
	block->erase("maxSpeed");
	block->erase("maxVerticalSpeed");
	block->erase("replicates");
	{
		std::ofstream out(file);
		out << doc.dump(2);
	}
	HorizonWorld loaded;
	REQUIRE(SceneSerializer{}.load(loaded, file, SerializeFormat::JSON));
	const Entity player = findEntityByName(loaded, "Player");
	REQUIRE((player != entt::null));
	const auto* nc = loaded.registry().try_get<NetworkComponent>(player);
	REQUIRE(nc != nullptr);
	CHECK(nc->replicates       == true);
	CHECK(nc->relevanceRadius  == doctest::Approx(80.0f));
	CHECK(nc->maxSpeed         == doctest::Approx(0.0f));
	CHECK(nc->maxVerticalSpeed == doctest::Approx(0.0f));
	CHECK(nc->netId == 0u);
	CHECK(nc->owner == 0u);
	he_test::removeQuiet(file);
}

TEST_CASE("A joint survives a save and a load, target and all")
{
	// The joint is the first component whose interesting field is a reference to
	// ANOTHER ENTITY, so the round trip has to carry a UUID that still resolves
	// on the other side — the reason the component names its partner that way
	// rather than by entt handle in the first place.
	HorizonWorld world;
	const Entity anchor = world.createEntity("Anchor");
	const Entity door   = world.createEntity("Door");
	world.addComponent(anchor, TransformComponent{});
	world.addComponent(door,   TransformComponent{});

	JointComponent j;
	j.type     = JointType::Hinge;
	j.target   = world.entityId(anchor);
	j.anchorA  = { -0.5f, 0.0f, 0.25f };
	j.anchorB  = {  1.5f, 2.0f, -3.0f };
	j.axis     = {  0.0f, 0.0f, 1.0f };
	j.minLimit = -95.0f;
	j.maxLimit =  12.5f;
	j.motorTarget      = 2.5f;
	j.motorMaxForce    = 400.0f;
	j.breakForce       = 1500.0f;
	j.collideConnected = true;
	world.registry().emplace<JointComponent>(door, j);

	SceneSerializer ser;
	std::vector<uint8_t> blob;
	REQUIRE(ser.saveToMemory(world, blob));
	HorizonWorld loaded;
	REQUIRE(ser.loadFromMemory(loaded, blob));

	Entity loadedDoor = entt::null, loadedAnchor = entt::null;
	for (auto [e, n] : loaded.registry().view<NameComponent>().each())
	{
		if (n.name == "Door")   loadedDoor   = e;
		if (n.name == "Anchor") loadedAnchor = e;
	}
	REQUIRE(loadedDoor   != Entity{ entt::null });
	REQUIRE(loadedAnchor != Entity{ entt::null });

	const auto* out = loaded.registry().try_get<JointComponent>(loadedDoor);
	REQUIRE(out != nullptr);
	CHECK(out->type == JointType::Hinge);
	CHECK(out->anchorA.x == doctest::Approx(-0.5f));
	CHECK(out->anchorA.z == doctest::Approx(0.25f));
	CHECK(out->anchorB.y == doctest::Approx(2.0f));
	CHECK(out->axis.z    == doctest::Approx(1.0f));
	CHECK(out->minLimit  == doctest::Approx(-95.0f));
	CHECK(out->maxLimit  == doctest::Approx(12.5f));
	// The four Step 6 added. A motor that did not survive the save would be a
	// door that opens in the editor and stands still in the packaged build.
	CHECK(out->motorTarget   == doctest::Approx(2.5f));
	CHECK(out->motorMaxForce == doctest::Approx(400.0f));
	CHECK(out->breakForce    == doctest::Approx(1500.0f));
	CHECK(out->collideConnected);

	// And the reference still points at the same entity in the loaded world.
	CHECK(out->target == loaded.entityId(loadedAnchor));
	CHECK(loaded.findByEntityId(out->target) == loadedAnchor);

	// A key the save path writes and the loader does not admit to knowing warns
	// that it is being DROPPED while it loads perfectly — the false alarm on the
	// one message whose job is to flag real data loss.
	CHECK(SceneSerializer::isKnownComponentKey("joint"));
}

TEST_CASE("A joint type from a newer build loads as Fixed rather than as itself")
{
	// The same protection the collider shape got: an out-of-range raw value
	// silently became type 0 and nothing said so. Fixed is still the answer —
	// there is nothing better to fall back to — but it is now the DELIBERATE
	// answer, and the loader says it out loud.
	HorizonWorld world;
	const Entity a = world.createEntity("A");
	const Entity b = world.createEntity("B");
	world.addComponent(a, TransformComponent{});
	world.addComponent(b, TransformComponent{});
	JointComponent j;
	j.type   = JointType::Slider;
	j.target = world.entityId(b);
	world.registry().emplace<JointComponent>(a, j);

	const fs::path file = fs::temp_directory_path() / "he_test_joint_future_type.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	nlohmann::json scene;
	{
		std::ifstream in(file);
		REQUIRE(in.good());
		in >> scene;
	}
	bool patched = false;
	for (auto& e : scene["entities"])
	{
		auto comps = e.find("components");
		if (comps == e.end() || !comps->contains("joint")) continue;
		(*comps)["joint"]["type"] = 200;   // a type this build has never heard of
		patched = true;
	}
	REQUIRE(patched);
	{
		std::ofstream out(file);
		REQUIRE(out.good());
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	he_test::removeQuiet(file);
	int seen = 0;
	for (auto [e, jc] : loaded.registry().view<JointComponent>().each())
	{
		CHECK(jc.type == JointType::Fixed);
		++seen;
	}
	CHECK(seen == 1);
}

TEST_CASE("A joint saved before the motor existed loads with no motor and no break force")
{
	// A scene from Step 5 has none of the four keys Step 6 added, and what it
	// meant is exactly what the defaults say: nothing drives it, nothing breaks
	// it, and the two bodies do not collide. Written by hand rather than by the
	// save path, because the save path cannot produce an old file any more.
	HorizonWorld world;
	const Entity anchor = world.createEntity("Anchor");
	const Entity door   = world.createEntity("Door");
	world.addComponent(anchor, TransformComponent{});
	world.addComponent(door,   TransformComponent{});
	{
		JointComponent j;
		j.type   = JointType::Slider;
		j.target = world.entityId(anchor);
		world.registry().emplace<JointComponent>(door, j);
	}

	const fs::path file = fs::temp_directory_path() / "he_test_joint_pre_motor.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	nlohmann::json scene;
	{
		std::ifstream in(file);
		REQUIRE(in.good());
		in >> scene;
	}
	bool stripped = false;
	for (auto& e : scene["entities"])
	{
		auto comps = e.find("components");
		if (comps == e.end() || !comps->contains("joint")) continue;
		for (const char* key : { "motorTarget", "motorMaxForce", "breakForce",
		                         "collideConnected" })
			(*comps)["joint"].erase(key);
		stripped = true;
	}
	REQUIRE(stripped);
	{
		std::ofstream out(file);
		REQUIRE(out.good());
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	he_test::removeQuiet(file);
	Entity loadedDoor = entt::null;
	for (auto [e, n] : loaded.registry().view<NameComponent>().each())
		if (n.name == "Door") loadedDoor = e;
	REQUIRE(loadedDoor != Entity{ entt::null });

	const auto* out = loaded.registry().try_get<JointComponent>(loadedDoor);
	REQUIRE(out != nullptr);
	CHECK(out->type == JointType::Slider);   // everything it DID say still arrives
	CHECK(out->motorTarget   == doctest::Approx(0.0f));
	CHECK(out->motorMaxForce == doctest::Approx(0.0f));
	CHECK(out->breakForce    == doctest::Approx(0.0f));
	CHECK_FALSE(out->collideConnected);
}

TEST_CASE("A UI text saved before it had a Font asset loads with the default font and keeps its text")
{
	// The "font" key was added to "uitext" after scenes already existed. Absent
	// means the shared default UI font, which is what those scenes always showed.
	// Written by hand-stripping the key, because the save path now writes it.
	HorizonWorld world;
	const Entity label = world.createEntity("Label");
	world.addComponent(label, TransformComponent{});
	{
		UITextComponent t;
		t.text     = "Score";
		t.fontSize = 22.0f;
		t.color    = { 0.9f, 0.8f, 0.7f, 1.0f };
		t.font     = "Fonts/Orbitron-Bold.hasset";
		world.registry().emplace<UITextComponent>(label, t);
	}

	const fs::path file = fs::temp_directory_path() / "he_test_uitext_pre_font.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, file, SerializeFormat::JSON));

	nlohmann::json scene;
	{
		std::ifstream in(file);
		REQUIRE(in.good());
		in >> scene;
	}
	bool sawFont  = false;
	bool stripped = false;
	for (auto& e : scene["entities"])
	{
		auto comps = e.find("components");
		if (comps == e.end() || !comps->contains("uitext")) continue;
		sawFont  = (*comps)["uitext"].contains("font");
		(*comps)["uitext"].erase("font");
		stripped = true;
	}
	REQUIRE(stripped);
	CHECK(sawFont);   // the new form does write it
	{
		std::ofstream out(file);
		REQUIRE(out.good());
		out << scene.dump(2);
	}

	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, file, SerializeFormat::JSON));
	he_test::removeQuiet(file);
	const Entity loadedLabel = findEntityByName(loaded, "Label");
	REQUIRE(loadedLabel != Entity{ entt::null });

	const auto* t = loaded.registry().try_get<UITextComponent>(loadedLabel);
	REQUIRE(t != nullptr);
	CHECK(t->font.empty());
	CHECK(t->fontAtlasKey == 0u);
	CHECK(t->text == "Score");
	CHECK(t->fontSize == doctest::Approx(22.0f));
	checkVec4(t->color, { 0.9f, 0.8f, 0.7f, 1.0f });
}

TEST_CASE("A camera rig without a roll and an emitter without Follow Rotation, as every older scene has them, load level and off")
{
	HorizonWorld world;
	auto& reg = world.registry();
	const Entity e = world.createEntity("Thruster");
	reg.emplace<CameraRigComponent>(e).roll = 30.0f;
	reg.emplace<ParticleSystemComponent>(e).followRotation = true;

	SceneSerializer ser;
	nlohmann::json comps = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, e));
	REQUIRE(comps["cameraRig"].erase("roll") == 1);
	REQUIRE(comps["particlesystem"].erase("followRotation") == 1);
	REQUIRE(ser.applyEntityComponents(world, e, nlohmann::json::to_cbor(comps)));
	CHECK(reg.get<CameraRigComponent>(e).roll == 0.0f);
	CHECK_FALSE(reg.get<ParticleSystemComponent>(e).followRotation);
}

TEST_CASE("A collider without a surface saves as it did before the field, and loads from that")
{
	HorizonWorld world;
	auto& reg = world.registry();
	const Entity e = world.createEntity("Floor");
	reg.emplace<ColliderComponent>(e);

	SceneSerializer ser;
	const auto old = ser.serializeEntityComponents(world, e);
	CHECK_FALSE(nlohmann::json::from_cbor(old).at("collider").contains("surface"));
	reg.get<ColliderComponent>(e).surface = "Metal";
	REQUIRE(ser.applyEntityComponents(world, e, old));
	CHECK(reg.get<ColliderComponent>(e).surface.empty());
}

TEST_CASE("HUD components at their defaults save as they did before the picture, text and scale fields, and load from that")
{
	HorizonWorld world;
	auto& reg = world.registry();
	const Entity hud = world.createEntity("Hud");
	reg.emplace<UICanvasComponent>(hud);
	reg.emplace<UITextComponent>(hud);
	reg.emplace<UIImageComponent>(hud);

	SceneSerializer ser;
	const nlohmann::json comps = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, hud));
	auto keys = [&](const char* comp) {
		std::string all;
		for (const auto& item : comps.at(comp).items()) all += item.key() + " ";
		return all;
	};
	CHECK(keys("uicanvas") == "active height renderMode width ");
	CHECK(keys("uitext")   == "color fontSize text ");
	CHECK(keys("uiimage")  == "material tint ");

	// That is what an old scene holds. Loading it over changed values gives the defaults.
	reg.get<UICanvasComponent>(hud).scaleMode = HE::UICanvasScaleMode::FitInside;
	UITextComponent&  t   = reg.get<UITextComponent>(hud);
	t.alignH = 1; t.alignV = 2; t.shadow = true; t.shadowOffset = { 9.0f, 9.0f };
	t.shadowColor = glm::vec4(1.0f); t.outlineWidth = 3.0f; t.outlineColor = glm::vec4(1.0f);
	UIImageComponent& img = reg.get<UIImageComponent>(hud);
	img.textureAssetId = HE::UUID::generate(); img.uvMin = { 0.5f, 0.5f }; img.uvMax = { 0.6f, 0.6f };
	img.slice = glm::vec4(4.0f); img.pixelated = true;
	REQUIRE(ser.applyEntityComponents(world, hud, nlohmann::json::to_cbor(comps)));

	const UITextComponent  dt;
	const UIImageComponent di;
	CHECK(reg.get<UICanvasComponent>(hud).scaleMode == HE::UICanvasScaleMode::Stretch);
	const auto& lt = reg.get<UITextComponent>(hud);
	CHECK(lt.alignH == dt.alignH);
	CHECK(lt.alignV == dt.alignV);
	CHECK(lt.shadow == dt.shadow);
	CHECK(lt.shadowOffset == dt.shadowOffset);
	CHECK(lt.shadowColor == dt.shadowColor);
	CHECK(lt.outlineWidth == dt.outlineWidth);
	CHECK(lt.outlineColor == dt.outlineColor);
	const auto& li = reg.get<UIImageComponent>(hud);
	CHECK(li.textureAssetId == di.textureAssetId);
	CHECK(li.uvMin == di.uvMin);
	CHECK(li.uvMax == di.uvMax);
	CHECK(li.slice == di.slice);
	CHECK(li.pixelated == di.pixelated);

	// A number no mode has must not reach the enum or an array index.
	nlohmann::json bad = comps;
	bad["uicanvas"]["scaleMode"] = 6;
	bad["uitext"]["alignH"] = 7;
	bad["uitext"]["alignV"] = -4;
	REQUIRE(ser.applyEntityComponents(world, hud, nlohmann::json::to_cbor(bad)));
	CHECK(reg.get<UICanvasComponent>(hud).scaleMode == HE::UICanvasScaleMode::Stretch);
	CHECK(reg.get<UITextComponent>(hud).alignH == 2);
	CHECK(reg.get<UITextComponent>(hud).alignV == 0);
}

// ─── Parallel scene parse (Thema 153, Schritt 3) ─────────────────────────────
// parseSceneText cuts the entities array at its element boundaries with its own
// scanner. Whatever the scanner gets wrong must either still give exactly
// json::parse's result or fall back to it, so these feed it the strings that
// trip a naive bracket counter.

TEST_CASE("parseSceneText: split parse equals json::parse, tricky strings included")
{
    using nlohmann::json;
    // Escaped quotes and a trailing escaped backslash right before a closing
    // quote, brackets inside strings, an entity literally named "entities" and a
    // nested "entities" key below the top level.
    std::string text = R"({"version": 3, "levelScript": {"a": [1, 2, {"entities": [7]}]}, "entities": [)";
    for (int i = 0; i < 40; ++i)
    {
        if (i) text += ",\n  ";
        text += R"({"name": "e)" + std::to_string(i);
        text += R"( \"q\" ] [x} {y \\", "components": {"t": [1.5, -2e3, null, true, "]"]}, "children": []})";
    }
    text += R"(, {"name": "entities", "nested": {"entities": [{"x": "]"}]}}], "zz": "after"})";
    const json whole = json::parse(text, nullptr, false);
    REQUIRE_FALSE(whole.is_discarded());
    REQUIRE(whole["entities"].size() == 41);
    for (size_t piece : { size_t(1), size_t(16), size_t(200), size_t(1) << 20 })
    {
        CAPTURE(piece);
        size_t pieces = 0;
        CHECK(HE::parseSceneText(text, piece, &pieces) == whole);
        // Really split (a scanner that always fell back would pass the line
        // above too), except where the text is smaller than two pieces.
        if (piece <= 200) CHECK(pieces > 1);
        else              CHECK(pieces == 1);
    }
}

TEST_CASE("parseSceneText: shapes it does not split, and broken text, read as json::parse does")
{
    using nlohmann::json;
    const char* cases[] = {
        R"({"entities": [{"a": 1}, 2, {"b": 2}]})",                          // a scalar element
        R"({"entities": "none", "x": [{"a": 1}, {"b": 2}]})",                 // not an array
        R"({"entities": [{"a": 1}, {"b": 2}], "entities": [{"c": 3}, {"d": 4}]})", // the key twice
        R"({"entit\u0069es": [{"a": 1}, {"b": 2}]})",                    // an escaped key
        R"([{"a": 1}, {"b": 2}])",                                            // not an object
        R"({"entities": [{"a": 1}, {"b": 2]})",                               // mismatched bracket
        R"({"entities": [{"a": 1}, {"b": 2}] )",                              // truncated
        R"({"entities": [{"a": 1}, {"b": "unterminated}]})",                  // open string
        R"({"entities": [{"a": 1}, {"b": 2}]} trailing)",                     // junk after the object
    };
    for (const char* c : cases)
    {
        const std::string s = c;
        CAPTURE(s);
        const json whole = json::parse(s, nullptr, false);
        size_t pieces = 0;
        const json split = HE::parseSceneText(s, 1, &pieces);
        CHECK(pieces == 1);   // every one of them takes the plain parse
        CHECK(split.is_discarded() == whole.is_discarded());
        if (!whole.is_discarded()) CHECK(split == whole);
    }
}

TEST_CASE("SceneSerializer::load takes the split parse for a large scene and builds it whole")
{
    // Big enough (> 2 MiB of pretty-printed JSON) for the default piece size, so
    // this is the path a large level really takes.
    const auto path = std::filesystem::temp_directory_path() / "he_split_parse.hescene";
    constexpr int kCount = 8000;
    {
        HorizonWorld src;
        for (int i = 0; i < kCount; ++i)
        {
            auto e = src.createEntity("split \"" + std::to_string(i) + "\" ]");
            MeshComponent mc; mc.meshAssetId = HE::UUID{ 0x5E11, static_cast<uint64_t>(i + 1) };
            src.addComponent(e, mc);
        }
        SceneSerializer ser;
        REQUIRE(ser.save(src, path, SerializeFormat::JSON));
    }
    REQUIRE(std::filesystem::file_size(path) > (size_t(2) << 20));
    {
        // What the saver writes is a shape the splitter takes, at the default size.
        std::ifstream in(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        size_t pieces = 0;
        CHECK_FALSE(HE::parseSceneText(text, size_t(1) << 20, &pieces).is_discarded());
        CHECK(pieces > 1);
    }

    HorizonWorld dst;
    SceneSerializer ser;
    REQUIRE(ser.load(dst, path, SerializeFormat::JSON));
    size_t meshes = 0;
    bool   allNamed = true;
    for (auto [e, mc] : dst.registry().view<MeshComponent>().each())
    {
        ++meshes;
        const uint64_t i = mc.meshAssetId.lo - 1;
        const auto* nc = dst.registry().try_get<NameComponent>(e);
        allNamed = allNamed && nc && nc->name == "split \"" + std::to_string(i) + "\" ]";
    }
    CHECK(meshes == kCount);
    CHECK(allNamed);
    he_test::removeQuiet(path);
}

// ─── Parallel CBOR scene parse (Thema 153, Schritt 5) ────────────────────────
// parseSceneCbor walks the CBOR item heads to find the elements. It must give
// exactly json::from_cbor's result or fall back to it.

TEST_CASE("parseSceneCbor: split decode equals json::from_cbor")
{
    using nlohmann::json;
    // Every kind of item an entity can carry: strings with brackets, a nested
    // "entities" key, negative and large integers, floats, null, booleans, a
    // byte string, empty containers, and keys long enough for a 1-byte length.
    json scene = { { "version", 3 }, { "levelScript", { { "entities", json::array({ 7 }) } } } };
    json& ents = scene["entities"];
    ents = json::array();
    for (int i = 0; i < 40; ++i)
        ents.push_back({ { "name", "e" + std::to_string(i) + " ] [x} {y" },
                         { "components", { { "t", { 1.5, -2e3, nullptr, true, "]", -70000, 5000000000LL,
                                                    json::binary({ 1, 2, 3 }) } },
                                           { "a key well over twenty-three bytes long", json::object() } } },
                         { "children", json::array() } });
    scene["zz"] = "after";
    const std::vector<uint8_t> cbor = json::to_cbor(scene);
    const json whole = json::from_cbor(cbor, true, false);
    REQUIRE_FALSE(whole.is_discarded());
    for (size_t piece : { size_t(1), size_t(16), size_t(200), size_t(1) << 20 })
    {
        CAPTURE(piece);
        size_t pieces = 0;
        CHECK(HE::parseSceneCbor(cbor, piece, &pieces) == whole);
        if (piece <= 200) CHECK(pieces > 1);   // really split, not a fallback
        else              CHECK(pieces == 1);
    }
}

TEST_CASE("parseSceneCbor: shapes it does not split, and broken bytes, read as json::from_cbor does")
{
    using nlohmann::json;
    const std::vector<uint8_t> good =
        json::to_cbor(json{ { "entities", json::array({ json{ { "a", 1 } }, json{ { "b", 2 } } }) } });
    std::vector<std::vector<uint8_t>> cases = {
        json::to_cbor(json{ { "entities", json::array({ json{ { "a", 1 } }, 2, json{ { "b", 2 } } }) } }),
        json::to_cbor(json{ { "entities", "none" }, { "x", json::array({ json::object(), json::object() }) } }),
        json::to_cbor(json::array({ json{ { "a", 1 } }, json{ { "b", 2 } } })),
    };
    // "entities" twice in one map (to_cbor cannot write that, so by hand).
    cases.push_back({ 0xA2, 0x68, 'e', 'n', 't', 'i', 't', 'i', 'e', 's', 0x82, 0xA0, 0xA0,
                            0x68, 'e', 'n', 't', 'i', 't', 'i', 'e', 's', 0x82, 0xA0, 0xA0 });
    // An indefinite-length entities array (0x9F ... 0xFF).
    cases.push_back({ 0xA1, 0x68, 'e', 'n', 't', 'i', 't', 'i', 'e', 's', 0x9F, 0xA0, 0xA0, 0xFF });
    // A tagged element.
    cases.push_back({ 0xA1, 0x68, 'e', 'n', 't', 'i', 't', 'i', 'e', 's', 0x82, 0xA0, 0xC1, 0xA0 });
    {
        std::vector<uint8_t> truncated(good.begin(), good.end() - 1);
        cases.push_back(truncated);
        std::vector<uint8_t> trailing = good;
        trailing.push_back(0x00);
        cases.push_back(trailing);
        std::vector<uint8_t> overlong = good;
        overlong[1] = 0x7B;   // the key claims 2^64-ish bytes
        cases.push_back(overlong);
    }
    for (size_t i = 0; i < cases.size(); ++i)
    {
        CAPTURE(i);
        const json whole = json::from_cbor(cases[i], true, false);
        size_t pieces = 0;
        const json split = HE::parseSceneCbor(cases[i], 1, &pieces);
        CHECK(pieces == 1);   // every one of them takes the plain decode
        CHECK(split.is_discarded() == whole.is_discarded());
        if (!whole.is_discarded()) CHECK(split == whole);
    }
    // Positive control: the well-formed scene does split at the same piece size.
    size_t pieces = 0;
    CHECK(HE::parseSceneCbor(good, 1, &pieces) == json::from_cbor(good, true, false));
    CHECK(pieces == 2);
}

TEST_CASE("SceneSerializer binary load and snapshot restore take the split decode for a large scene")
{
    const auto path = std::filesystem::temp_directory_path() / "he_split_parse.hescene.bin";
    constexpr int kCount = 30000;
    HorizonWorld src;
    for (int i = 0; i < kCount; ++i)
    {
        auto e = src.createEntity("cbor \"" + std::to_string(i) + "\" ]");
        MeshComponent mc; mc.meshAssetId = HE::UUID{ 0xCB0, static_cast<uint64_t>(i + 1) };
        src.addComponent(e, mc);
    }
    SceneSerializer ser;
    REQUIRE(ser.save(src, path, SerializeFormat::Binary));
    std::vector<uint8_t> bytes;
    REQUIRE(ser.saveToMemory(src, bytes));
    REQUIRE(bytes.size() > (size_t(2) << 20));
    {
        // What the saver writes is a shape the splitter takes, at the default size.
        size_t pieces = 0;
        CHECK_FALSE(HE::parseSceneCbor(bytes, size_t(1) << 20, &pieces).is_discarded());
        CHECK(pieces > 1);
    }

    auto check = [&](HorizonWorld& dst)
    {
        size_t meshes   = 0;
        bool   allNamed = true;
        for (auto [e, mc] : dst.registry().view<MeshComponent>().each())
        {
            ++meshes;
            const uint64_t i = mc.meshAssetId.lo - 1;
            const auto* nc = dst.registry().try_get<NameComponent>(e);
            allNamed = allNamed && nc && nc->name == "cbor \"" + std::to_string(i) + "\" ]";
        }
        CHECK(meshes == kCount);
        CHECK(allNamed);
    };
    HorizonWorld fromFile;
    REQUIRE(ser.load(fromFile, path, SerializeFormat::Binary));
    check(fromFile);
    HorizonWorld fromMemory;
    REQUIRE(ser.loadFromMemory(fromMemory, bytes));
    check(fromMemory);
    he_test::removeQuiet(path);
}

// Not a check, a measurement (does not run in CI): the CBOR decode of a
// 200 000-entity scene, sequential against split. Release build:
//   out/build/release/tests/he_tests --no-skip --test-case='Scene CBOR bench*'
TEST_CASE("Scene CBOR bench: sequential against split decode, 200k entities" * doctest::skip())
{
    using Clock = std::chrono::steady_clock;
    HorizonWorld src;
    for (int i = 0; i < 200000; ++i)
    {
        auto e = src.createEntity("Mesh_" + std::to_string(i));
        auto& tc = src.registry().emplace_or_replace<TransformComponent>(e);
        tc.position = { float(i % 1000) * 8.0f, 0.0f, float(i / 1000) * 8.0f };
        tc.rotation = { 0.0f, float(i % 360), 0.0f };
        MeshComponent mc; mc.meshAssetId = HE::UUID{ 0xB, static_cast<uint64_t>(i % 2 + 1) };
        src.addComponent(e, mc);
    }
    std::vector<uint8_t> bytes;
    SceneSerializer ser;
    REQUIRE(ser.saveToMemory(src, bytes));
    const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    for (int run = 0; run < 3; ++run)
    {
        const Clock::time_point t0 = Clock::now();
        const nlohmann::json a = nlohmann::json::from_cbor(bytes, true, false);
        const Clock::time_point t1 = Clock::now();
        size_t pieces = 0;
        const nlohmann::json b = HE::parseSceneCbor(bytes, size_t(1) << 20, &pieces);
        const Clock::time_point t2 = Clock::now();
        CHECK(a == b);
        MESSAGE("CBOR " << bytes.size() / (1024 * 1024) << " MiB: sequential " << ms(t1 - t0)
                << " ms, split " << ms(t2 - t1) << " ms in " << pieces << " pieces");
    }
}

// Backlog B item 15: an entity's tags (TagComponent) are the scene key "tags", a
// sorted list. A scene saved before tags existed (no key) loads with none, and
// a hand-written list is sorted and de-duplicated on the way in.
#include <HorizonScene/Components/TagComponent.h>
TEST_CASE("SceneSerializer: tags round-trip, and a scene without them loads with none")
{
	SceneSerializer ser;
	HorizonWorld world;
	const Entity coin = world.createEntity("Coin");
	world.registry().emplace<TagComponent>(coin, TagComponent{ { "Coin", "Pickup" } });
	const Entity plain = world.createEntity("Plain");
	std::vector<uint8_t> blob;
	REQUIRE(ser.saveToMemory(world, blob));

	HorizonWorld loaded;
	REQUIRE(ser.loadFromMemory(loaded, blob));
	bool sawCoin = false;
	for (auto [e, n] : loaded.registry().view<NameComponent>().each())
	{
		if (n.name == "Coin")
		{
			sawCoin = true;
			REQUIRE(loaded.registry().all_of<TagComponent>(e));
			CHECK(loaded.registry().get<TagComponent>(e).tags == std::vector<std::string>{ "Coin", "Pickup" });
		}
		if (n.name == "Plain") CHECK_FALSE(loaded.registry().all_of<TagComponent>(e));
	}
	CHECK(sawCoin);
	CHECK(SceneSerializer::isKnownComponentKey("tags"));

	// The old form: the entity's components with no "tags" key at all.
	nlohmann::json old = nlohmann::json::from_cbor(ser.serializeEntityComponents(world, plain));
	CHECK_FALSE(old.contains("tags"));
	REQUIRE(ser.applyEntityComponents(world, plain, nlohmann::json::to_cbor(old)));
	CHECK_FALSE(world.registry().all_of<TagComponent>(plain));
	// A hand-written list: sorted, unique, empty names dropped.
	old["tags"] = { "b", "a", "b", "" };
	REQUIRE(ser.applyEntityComponents(world, plain, nlohmann::json::to_cbor(old)));
	REQUIRE(world.registry().all_of<TagComponent>(plain));
	CHECK(world.registry().get<TagComponent>(plain).tags == std::vector<std::string>{ "a", "b" });
}
