// The Third Person project template — the one preset that claims a new project
// is PLAYABLE, not merely laid out.
//
// So the tests here are deliberately not "the files exist". Files existing was
// never the problem: every other preset already produced a folder tree, and the
// engine still needed a scavenger hunt across five assets in four places before
// anything moved. What is asserted instead is the claim itself, taken apart into
// the four things that have to hold for it:
//
//   1. the scene has ground with COLLISION, or the character falls through it
//   2. the controller is discoverable AS a Player, or PlayerHost never
//      instantiates it and nothing responds to input
//   3. the controller's graph really spawns and possesses a character
//   4. the character it spawns arrives with a body — controller, movement,
//      camera — which it inherits rather than carries
//
// Each of those has failed in this engine at some point, silently.
#include "doctest.h"
#include <Engine/Engine.h>
#include "TestFsUtil.h"
#include "ProjectManager.h"
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/Enums.h>
#include <Application/Input.h>
#include <Application/InputMapping.h>
#include <Application/InputAssets.h>
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HcClassResolve.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <UIWidget/WidgetManager.h>
#include <UIWidget/UIWidgetTree.h>

#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/MovementSystem.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/CharacterControllerComponent.h>
#include <HorizonScene/Components/MovementComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using json   = nlohmann::json;

namespace
{
	fs::path makeProject(const char* folder, const char* name,
	                     ProjectScriptLanguage lang = ProjectScriptLanguage::HorizonCode)
	{
		const auto root = fs::temp_directory_path() / folder;
		he_test::removeAllQuiet(root);
		ProjectManager pm;
		REQUIRE(pm.createNewProject(root.string(), name,
		                            ProjectPreset::ThirdPerson, lang));
		return root;
	}
}

TEST_CASE("third person: the six assets a player is made of are all on disk")
{
	const auto root = makeProject("he_tps_files", "Starter");
	const fs::path content = root / "Content";

	CHECK(fs::is_directory(content / "Gameplay"));
	CHECK(fs::is_directory(content / "Input"));
	CHECK(fs::exists(content / "Gameplay" / "Player.hasset"));
	CHECK(fs::exists(content / "Gameplay" / "PlayerCharacter.hasset"));
	CHECK(fs::exists(content / "Input" / "Move.hasset"));
	CHECK(fs::exists(content / "Input" / "Look.hasset"));
	CHECK(fs::exists(content / "Input" / "Jump.hasset"));
	CHECK(fs::exists(content / "Input" / "DefaultMappings.hasset"));
	// …and the settings menu with the action that opens it (Thema 85, Schritt 5).
	CHECK(fs::exists(content / "Input" / "Menu.hasset"));
	CHECK(fs::exists(content / "UI" / "SettingsMenu.hasset"));

	// The preset survives in the manifest, so a reopened project still knows
	// which template it came from.
	std::ifstream in(root / "Starter.heproj");
	const json manifest = json::parse(in, nullptr, false);
	REQUIRE_FALSE(manifest.is_discarded());
	CHECK(manifest.value("preset", -1) == static_cast<int>(ProjectPreset::ThirdPerson));
}

// MUTATION: in ProjectManager.cpp's `playable` block, drop the "rigidbody" and
// "collider" entries from Ground — the scene still loads, still looks right, and
// the character falls through the floor on the first press of Play.
TEST_CASE("third person: the ground is solid, through the real scene loader")
{
	const auto root = makeProject("he_tps_scene", "Starter");

	std::ifstream in(root / "Content" / "StartupScene.hescene");
	const json sceneJson = json::parse(in, nullptr, false);
	REQUIRE_FALSE(sceneJson.is_discarded());

	// Not by reading the JSON back — by loading it the way the game does. A key
	// the serializer does not recognise is dropped with one warn line, so a
	// misspelling here would pass a JSON-shape assertion and fail in the editor.
	HorizonWorld world;
	SceneSerializer ser;
	REQUIRE(ser.load(world, root / "Content" / "StartupScene.hescene",
	                 HE::SerializeFormat::JSON));

	auto& reg = world.registry();
	Entity ground = entt::null;
	for (auto [e, nc] : reg.view<NameComponent>().each())
		if (nc.name == "Ground") { ground = e; break; }
	REQUIRE((ground != entt::null));

	REQUIRE(reg.all_of<RigidBodyComponent>(ground));
	CHECK(reg.get<RigidBodyComponent>(ground).type == RigidBodyType::Static);
	CHECK(reg.all_of<MeshComponent>(ground));
	// And explicitly NO ColliderComponent. An authored Box uses its own half
	// extents and ignores the entity's scale, so one here would be a 1 m cube in
	// the middle of a 60 m floor. Without one the fallback builds the box from
	// the world scale, which is the visible geometry exactly.
	CHECK_FALSE(reg.all_of<ColliderComponent>(ground));

	// Something at a fixed place to move relative to, and it is solid too — a
	// block you walk through is worse than no block.
	Entity block = entt::null;
	for (auto [e, nc] : reg.view<NameComponent>().each())
		if (nc.name == "Block") { block = e; break; }
	REQUIRE((block != entt::null));
	CHECK(reg.all_of<RigidBodyComponent>(block));

	// The sky is seeded with the cycle ON: without it timeOfDay does nothing and
	// the frame is flat and shadowless.
	bool hasSky = false;
	for (auto [e, nc] : reg.view<NameComponent>().each())
		if (nc.name == "Sky") { hasSky = true; break; }
	CHECK(hasSky);
	// A new project's Sky starts on the volumetric fog (Thema 225 step 7); the key is
	// loaded for real, so a misspelt one in the template would read back as the old 0.
	REQUIRE((world.environmentEntity() != entt::null));
	CHECK(reg.get<EnvironmentComponent>(world.environmentEntity()).fogMode == 1);

	// And no camera entity in the scene: the character brings its own, and a
	// second main camera would win or lose on iteration order.
	CHECK(reg.view<CameraComponent>().size() == 0);
}

// The assertion that the whole template stands on. PlayerHost finds a controller
// by RESOLVING each HorizonCode class asset and asking whether its engine base
// is a Player — so a template whose base-class chunk is wrong produces
// a project that opens, looks complete, and never responds to a key.
//
// MUTATION: in scaffoldThirdPersonProject, write "Entity" instead of
// "Player" as the base class — everything below still loads, and
// nothing is ever a player.
TEST_CASE("third person: the controller and character resolve as what they claim to be")
{
	const auto root = makeProject("he_tps_classes", "Starter");
	ContentManager cm((root / "Content").string());

	// COPIED out of the asset, never held across another load. ContentManager
	// hands out pointers into a dense vector, so the very next loadAsset of
	// something not yet registered moves every one of them — reading `controller`
	// after loading the character is a use-after-free, and this test found one by
	// crashing on it.
	std::string controllerBase, controllerPath;
	bool controllerHasBlob = true;
	{
		const HorizonCodeClassAsset* a =
			cm.getHorizonCodeClass(cm.loadAsset("Gameplay/Player.hasset"));
		REQUIRE(a != nullptr);
		controllerBase    = a->baseClass;
		controllerPath    = a->path;
		controllerHasBlob = !a->componentBlob.empty();
	}
	std::string characterBase, characterPath;
	bool characterHasBlob = true;
	{
		const HorizonCodeClassAsset* a =
			cm.getHorizonCodeClass(cm.loadAsset("Gameplay/PlayerCharacter.hasset"));
		REQUIRE(a != nullptr);
		characterBase    = a->baseClass;
		characterPath    = a->path;
		characterHasBlob = !a->componentBlob.empty();
	}
	CHECK(controllerBase == "Player");
	CHECK(characterBase  == "PlayerCharacter");

	// Resolved the way PlayerHost resolves them, not by string comparison: a
	// class deriving from one of these is one too, and that is the test the host
	// actually runs.
	CHECK(HorizonCode::engineClassIsA(
		HorizonCode::resolveClassAsset(cm, controllerPath).engineBase, "Player"));
	CHECK(HorizonCode::engineClassIsA(
		HorizonCode::resolveClassAsset(cm, characterPath).engineBase, "PlayerCharacter"));

	// Neither ships a component list, on purpose: they inherit today's engine
	// defaults rather than freezing the set that existed when this was written.
	CHECK_FALSE(controllerHasBlob);
	CHECK_FALSE(characterHasBlob);
}

// The graphs are hand-written JSON in a C++ string literal, and every way of
// getting that wrong is silent: a misspelled node type drops the node AND its
// links, a missing "hasArg" shifts every pin by two, and a wrong pin index in a
// link connects nothing. So they are parsed and inspected rather than trusted.
//
// MUTATION: change "Create Object" to "Spawn Object" in kControllerGraph — the
// graph still loads, with one node and three links fewer, and no error anywhere.
TEST_CASE("third person: the controller graph really spawns and possesses")
{
	const auto root = makeProject("he_tps_graph", "Starter");
	ContentManager cm((root / "Content").string());

	const HorizonCodeClassAsset* a =
		cm.getHorizonCodeClass(cm.loadAsset("Gameplay/Player.hasset"));
	REQUIRE(a != nullptr);

	HorizonCode::Graph g;
	REQUIRE(HorizonCode::fromJson(a->graphJson, g));

	// Every node survived the round trip. fromJson drops an unrecognised type
	// silently, so the count IS the assertion. 5 + 5 are the spawn-and-possess
	// literal; 9 nodes and 10 links more are the settings menu (created after
	// Possess, shown by the Menu action — see the settings-menu case below).
	CHECK(g.nodes.size() == 5 + 9);   // the UI Only mode is a constant wired in
	CHECK(g.links.size() == 5 + 10);

	const HorizonCode::Node* spawn = nullptr;
	const HorizonCode::Node* possess = nullptr;
	bool hasBeginPlay = false;
	for (const HorizonCode::Node& n : g.nodes)
	{
		if (n.type == HorizonCode::NodeType::Event && n.s == "BeginPlay") hasBeginPlay = true;
		if (n.type == HorizonCode::NodeType::CreateObject) spawn = &n;
		if (n.type == HorizonCode::NodeType::EngineCall && n.s == "Gameplay.Player.possess") possess = &n;
	}
	CHECK(hasBeginPlay);
	REQUIRE(spawn != nullptr);
	REQUIRE(possess != nullptr);

	// It spawns the character this template ships, by the path the content
	// manager speaks — relative to Content, with no "Content/" prefix.
	CHECK(spawn->s == "Gameplay/PlayerCharacter.hasset");
	// An exec engine call, or the exec chain stops dead at it.
	CHECK(possess->hasArg);
	// Possess takes object references, and its leading parameter is NOT named
	// "entity", so it gets no self-default — the controller has to be wired in.
	REQUIRE(possess->params.size() == 2);
	CHECK(possess->params[0].name == "player");
	bool controllerWired = false;
	for (const auto& l : g.links)
		if (l.dstNode == possess->id && l.dstPin == 2) controllerWired = true;
	CHECK(controllerWired);
}

// MUTATION: in kCharacterGraph, wire the Vec2 axis straight into Move's
// direction pin and delete the Break/Make pair — the graph loads without a
// complaint (fromJson does not re-check pin types) and the character never moves.
TEST_CASE("third person: the character graph drives Move and Jump from the input actions")
{
	const auto root = makeProject("he_tps_charactergraph", "Starter");
	ContentManager cm((root / "Content").string());

	const HorizonCodeClassAsset* a =
		cm.getHorizonCodeClass(cm.loadAsset("Gameplay/PlayerCharacter.hasset"));
	REQUIRE(a != nullptr);

	HorizonCode::Graph g;
	REQUIRE(HorizonCode::fromJson(a->graphJson, g));
	CHECK(g.nodes.size() == 6);
	CHECK(g.links.size() == 6);

	const HorizonCode::Node* move = nullptr;
	const HorizonCode::Node* jump = nullptr;
	const HorizonCode::Node* moveAction = nullptr;
	bool hasBreak = false, hasMake = false, hasJumpAction = false;
	for (const HorizonCode::Node& n : g.nodes)
	{
		if (n.type == HorizonCode::NodeType::EngineCall && n.s == "Gameplay.Locomotion.move") move = &n;
		if (n.type == HorizonCode::NodeType::EngineCall && n.s == "Gameplay.Locomotion.jump") jump = &n;
		if (n.type == HorizonCode::NodeType::InputAction && n.s == "Move") moveAction = &n;
		if (n.type == HorizonCode::NodeType::InputAction && n.s == "Jump") hasJumpAction = true;
		if (n.type == HorizonCode::NodeType::BreakVector2) hasBreak = true;
		if (n.type == HorizonCode::NodeType::MakeVector3)  hasMake  = true;
	}
	REQUIRE(move != nullptr);
	REQUIRE(jump != nullptr);
	REQUIRE(moveAction != nullptr);
	CHECK(hasJumpAction);

	// The action node has to declare itself a 2D axis, or it has no value output
	// at all and the pin the bridge reads does not exist.
	CHECK(moveAction->hasArg);
	CHECK(moveAction->propType == HorizonCode::PinType::Vec2);

	// The Vec2 → Vec3 bridge. The graph refuses to convert between them, so
	// without this pair the direction arrives as zero and nothing moves.
	CHECK(hasBreak);
	CHECK(hasMake);

	// The Entity pins stay UNWIRED: empty means "the character this graph
	// belongs to", which is what these verbs are for. A template that wired them
	// anyway would teach the noisier shape.
	for (const HorizonCode::Node* n : { move, jump })
		for (const auto& l : g.links)
			CHECK_FALSE((l.dstNode == n->id && l.dstPin == 2));

	// ── The sign chain, end to end ──────────────────────────────────────────
	// The axis is wired straight through to a world direction, so its sign IS
	// the direction. Forward is -Z in this engine (the camera rig's own forward,
	// and orientToMovement's atan2 agree), which makes forward NEGATIVE on the
	// axis — and W bound as positive walked backwards until it was not.
	//
	// MUTATION: set the Key binding's scale back to 1.0 in ProjectManager.cpp.
	CHECK_MESSAGE([&]{
		for (const auto& l : g.links)
			if (l.srcNode == 2 && l.srcPin == 2 && l.dstNode == 3 && l.dstPin == 2)
				return true;   // Break Vector 2's Y → Make Vector 3's Z
		return false;
	}(), "the axis' Y no longer feeds the world Z it is signed for");

	std::ifstream mapIn(root / "Content" / "Input" / "DefaultMappings.hasset", std::ios::binary);
	const std::string raw((std::istreambuf_iterator<char>(mapIn)),
	                       std::istreambuf_iterator<char>());
	const std::size_t at = raw.find("\"positive\":\"W\"");
	REQUIRE(at != std::string::npos);
	// The scale that follows the W binding has to be negative, or forward is not.
	const std::size_t neg = raw.find("\"scale\":-1.0", at);
	const bool wIsForward = (neg != std::string::npos) && (neg < at + 64);
	CHECK_MESSAGE(wIsForward,
	              "W is not bound to the negative (forward) end of the Move axis");
}

// The mapping asset has to survive the REAL loader, not just contain the right-
// looking text: a source name the loader does not know falls back to Key, and a
// Key row without keys is dropped without a word. That is how the template
// shipped "GamepadAxis"/"MouseDeltaX" rows for three weeks — Jump worked on a
// pad, the stick moved nothing, and Look had no binding at all.
//
// MUTATION: spell a stick row's source "GamepadAxis" again in ProjectManager.cpp.
TEST_CASE("third person: the default mappings bind stick and mouse through the real loader")
{
	const auto root = makeProject("he_tps_mappings", "Starter");
	ContentManager cm((root / "Content").string());
	const InputMappingContextAsset* ctx =
		cm.getInputMappingContext(cm.loadAsset("Input/DefaultMappings.hasset"));
	REQUIRE(ctx != nullptr);
	const std::string mappingJson = ctx->json;   // the pool may move on the next load

	InputMapping m;
	// Move, Look, Jump and Menu. Before the fix Look lost every row and was not bound.
	CHECK(HE::applyInputMappingContext(m, mappingJson) == 4);

	// Left stick right and up: Move follows, with up as NEGATIVE Y — the same
	// forward the W key is signed for (see the sign-chain test above).
	GamepadFrame pad;
	pad.connected = true;
	pad.axes[SDL_GAMEPAD_AXIS_LEFTX] = 1.0f;
	pad.axes[SDL_GAMEPAD_AXIS_LEFTY] = -1.0f;
	pad.axes[SDL_GAMEPAD_AXIS_RIGHTX] = 1.0f;
	Input input;
	input.SetGamepadFrame(pad);
	m.tick(input);
	float x = 0.0f, y = 0.0f;
	m.axis2DValue("Move", x, y);
	CHECK(x > 0.5f);
	CHECK(y < -0.5f);
	m.axis2DValue("Look", x, y);
	CHECK(x > 0.5f);

	// The mouse half of Look, with the pad at rest.
	Input idle;
	MouseFrame mouse;
	mouse.dx = 12.0f;
	mouse.dy = -3.0f;
	m.tick(idle, mouse);
	m.axis2DValue("Look", x, y);
	CHECK(x > 0.0f);
	CHECK(y < 0.0f);
}

// End to end, in a real world: spawn the character the controller's graph names
// and check it arrives able to be moved, hit and looked through. This is the one
// that would have caught the whole class of failure the template exists to end —
// the character used to arrive as a bare transform.
//
// MUTATION: in EntityHost::spawn, read a->componentBlob instead of
// inheritedComponents — the template's character loses its entire body.
TEST_CASE("third person: the shipped character spawns with a body it can be played with")
{
	const auto root = makeProject("he_tps_spawn", "Starter");
	ContentManager cm((root / "Content").string());

	HorizonWorld world;
	HorizonCode::Runtime rt;
	EntityHost host;
	host.begin(rt, world, cm);

	const EntityHost::Spawned s = host.spawn("Gameplay/PlayerCharacter.hasset");
	REQUIRE(s.instance != 0);
	REQUIRE((s.entity != entt::null));

	auto& reg = world.registry();
	CHECK(reg.all_of<TransformComponent>(s.entity));
	CHECK(reg.all_of<CharacterControllerComponent>(s.entity));  // Jump asks this
	CHECK(reg.all_of<MovementComponent>(s.entity));             // Move writes here
	CHECK(reg.all_of<ColliderComponent>(s.entity));

	// The camera child, which is the difference between a playable template and
	// a black screen.
	REQUIRE(reg.all_of<HierarchyComponent>(s.entity));
	bool hasCamera = false;
	for (Entity child : reg.get<HierarchyComponent>(s.entity).children)
		if (reg.all_of<CameraComponent>(child) && reg.get<CameraComponent>(child).isMain)
			hasCamera = true;
	CHECK(hasCamera);
}

// The assertion the first version of this file did not make, and the one the
// user's first play session made for me: the character has to STOP falling.
//
// Everything around it was already checked — the scene loads, the ground carries
// a static body, the character spawns with a controller — and the player still
// went through the floor, because the ground's collider was a 1 m cube in the
// middle of a 60 m floor. Checking the components is not checking the physics.
//
// MUTATION: give Ground an explicit Box ColliderComponent again in
// ProjectManager.cpp's `playable` block — the character falls forever.
TEST_CASE("third person: the character lands on the template's ground and stays there")
{
	const auto root = makeProject("he_tps_stand", "Starter");
	ContentManager cm((root / "Content").string());

	HorizonWorld world;
	SceneSerializer ser;
	REQUIRE(ser.load(world, root / "Content" / "StartupScene.hescene",
	                 HE::SerializeFormat::JSON));

	// The character the controller's Begin Play would create, at the same height
	// that graph spawns it from.
	HorizonCode::Runtime rt;
	EntityHost host;
	host.begin(rt, world, cm);
	const float spawn[3] = { 0.0f, 1.2f, 0.0f };
	const EntityHost::Spawned s = host.spawn("Gameplay/PlayerCharacter.hasset",
	                                         entt::null, spawn, nullptr);
	REQUIRE((s.entity != entt::null));

	PhysicsWorld phys;
	phys.initialize(world);
	for (int i = 0; i < 180; ++i) phys.step(world, 1.0f / 60.0f);   // three seconds

	auto& reg = world.registry();
	const float y = reg.get<TransformComponent>(s.entity).position.y;
	// Standing on a floor whose top face is at y = 0. Falling through shows up as
	// a large negative number rather than a near miss, so the window is generous
	// on purpose — this is a "did it stop at all" test, not a precision one.
	CHECK_MESSAGE(y > -1.0f, ("character fell through the floor, y = " +
	                          std::to_string(y)).c_str());
	CHECK(y < 2.0f);
	// And physics agrees it is standing, which is what Jump and the animator ask.
	REQUIRE(reg.all_of<CharacterControllerComponent>(s.entity));
	CHECK(reg.get<CharacterControllerComponent>(s.entity).isGrounded);

	// The far corner of the floor is solid too — the whole 60 m, not a patch in
	// the middle. This is the half that the 1 m collider passed.
	const float corner[3] = { 25.0f, 1.2f, 25.0f };
	const EntityHost::Spawned far = host.spawn("Gameplay/PlayerCharacter.hasset",
	                                           entt::null, corner, nullptr);
	REQUIRE((far.entity != entt::null));
	phys.addEntityTree(world, static_cast<uint32_t>(far.entity));
	for (int i = 0; i < 180; ++i) phys.step(world, 1.0f / 60.0f);
	CHECK(reg.get<TransformComponent>(far.entity).position.y > -1.0f);
}

// Standing still was never the hard part, and the first version of this file
// only ever checked standing still. The report that followed said it exactly:
// "it falls through the floor WHEN MOVING, not while it stands after the spawn."
// So this one walks.
//
// MUTATION: give Ground an explicit Box ColliderComponent in ProjectManager.cpp's
// `playable` block — the character walks off the 1 m cube in the middle and the
// y check below goes deeply negative.
TEST_CASE("third person: the character can walk across the ground without falling out of it")
{
	const auto root = makeProject("he_tps_walk", "Starter");
	ContentManager cm((root / "Content").string());

	HorizonWorld world;
	SceneSerializer ser;
	REQUIRE(ser.load(world, root / "Content" / "StartupScene.hescene",
	                 HE::SerializeFormat::JSON));

	HorizonCode::Runtime rt;
	EntityHost host;
	host.begin(rt, world, cm);
	const float spawn[3] = { 0.0f, 1.2f, 0.0f };
	const EntityHost::Spawned s = host.spawn("Gameplay/PlayerCharacter.hasset",
	                                         entt::null, spawn, nullptr);
	REQUIRE((s.entity != entt::null));

	PhysicsWorld phys;
	phys.initialize(world);
	auto& reg = world.registry();

	for (int i = 0; i < 60; ++i) phys.step(world, 1.0f / 60.0f);   // land first
	REQUIRE(reg.get<CharacterControllerComponent>(s.entity).isGrounded);

	// Walk for six seconds, the way the shipped character graph does it: a
	// direction pushed into Move every frame, then the movement system and
	// physics ticked in the order the game ticks them.
	HE::impl::Ctx c{ &world, &phys, &cm };
	const HE::impl::ApiFn* move = HE::impl::find("Gameplay.Locomotion.move");
	REQUIRE(move != nullptr);
	const auto entityArg = HE::impl::Value::ofInt(static_cast<int>(s.entity));

	float lowestY = reg.get<TransformComponent>(s.entity).position.y;
	for (int i = 0; i < 360; ++i)
	{
		std::vector<HE::impl::Value> args{ entityArg, HE::impl::Value::ofVec3({ 1.0f, 0.0f, 0.0f }) };
		move->invoke(c, args);
		MovementSystem::update(world, &phys, 1.0f / 60.0f);
		phys.step(world, 1.0f / 60.0f);
		lowestY = std::min(lowestY, reg.get<TransformComponent>(s.entity).position.y);
	}

	const auto& t = reg.get<TransformComponent>(s.entity);
	// It went somewhere — a character that never moved would pass the height
	// check for the wrong reason.
	CHECK_MESSAGE(t.position.x > 2.0f,
	              ("the character did not walk at all, x = " + std::to_string(t.position.x)).c_str());
	// …and never left the floor on the way, not just at the end. A single frame
	// through the ground is the failure, and a character that falls and is pushed
	// back would pass an end-state check.
	CHECK_MESSAGE(lowestY > -1.0f,
	              ("the character dropped through the floor while walking, lowest y = " +
	               std::to_string(lowestY)).c_str());
	CHECK(reg.get<CharacterControllerComponent>(s.entity).isGrounded);
}

// "Forward" has to mean where the CAMERA looks, not where the world's Z axis
// points. Without it, turning the camera and pushing forward walks the character
// off in the direction it was already walking, which reads as the controls being
// broken — and no setting, node or trick produced it.
//
// MUTATION: in EntityHost::defaultComponents, drop `mvc.moveSpace = Camera` (or
// in MovementSystem, skip the rotation) — the character walks the same way
// whatever the camera does, and the two directions below come out identical.
TEST_CASE("third person: forward is where the camera looks")
{
	const auto root = makeProject("he_tps_camrel", "Starter");
	ContentManager cm((root / "Content").string());

	HorizonWorld world;
	SceneSerializer ser;
	REQUIRE(ser.load(world, root / "Content" / "StartupScene.hescene",
	                 HE::SerializeFormat::JSON));

	HorizonCode::Runtime rt;
	EntityHost host;
	host.begin(rt, world, cm);
	const float spawn[3] = { 0.0f, 1.2f, 0.0f };
	const EntityHost::Spawned s = host.spawn("Gameplay/PlayerCharacter.hasset",
	                                         entt::null, spawn, nullptr);
	REQUIRE((s.entity != entt::null));
	auto& reg = world.registry();

	// The character the template ships is camera-relative and turns to face
	// where it walks. Both are the PlayerCharacter default, not the plain
	// component's — a bare MovementComponent stays in world space.
	REQUIRE(reg.all_of<MovementComponent>(s.entity));
	CHECK(reg.get<MovementComponent>(s.entity).moveSpace == MovementComponent::Space::Camera);
	CHECK(reg.get<MovementComponent>(s.entity).orientToMovement);

	// The camera the character brought with it, which is the rig the movement
	// system asks.
	Entity cameraEntity = entt::null;
	for (Entity child : reg.get<HierarchyComponent>(s.entity).children)
		if (reg.all_of<CameraRigComponent>(child)) cameraEntity = child;
	REQUIRE((cameraEntity != entt::null));

	PhysicsWorld phys;
	phys.initialize(world);
	for (int i = 0; i < 60; ++i) phys.step(world, 1.0f / 60.0f);

	HE::impl::Ctx c{ &world, &phys, &cm };
	const HE::impl::ApiFn* move = HE::impl::find("Gameplay.Locomotion.move");
	REQUIRE(move != nullptr);
	const auto entityArg = HE::impl::Value::ofInt(static_cast<int>(s.entity));

	// "Push forward" is -Z in the input frame, the same convention the rig uses
	// for its own forward vector.
	auto walkForwardFrom = [&](float cameraYaw) {
		auto& tc = reg.get<TransformComponent>(s.entity);
		tc.position = { 0.0f, tc.position.y, 0.0f };
		tc.dirty = true;
		phys.setPosition(static_cast<uint32_t>(s.entity), tc.position);
		reg.get<CameraRigComponent>(cameraEntity).yaw = cameraYaw;
		for (int i = 0; i < 120; ++i)
		{
			std::vector<HE::impl::Value> args{ entityArg,
			                                  HE::impl::Value::ofVec3({ 0.0f, 0.0f, -1.0f }) };
			move->invoke(c, args);
			MovementSystem::update(world, &phys, 1.0f / 60.0f);
			phys.step(world, 1.0f / 60.0f);
		}
		const auto& out = reg.get<TransformComponent>(s.entity);
		return glm::vec2(out.position.x, out.position.z);
	};

	// Camera looking along -Z: forward is -Z.
	const glm::vec2 north = walkForwardFrom(0.0f);
	CHECK_MESSAGE(north.y < -2.0f,
	              ("expected to walk towards -Z, ended at z = " + std::to_string(north.y)).c_str());
	CHECK(std::abs(north.x) < 1.5f);

	// Camera turned a quarter turn: the SAME input has to walk a quarter turn
	// round with it. At yaw 90 the rig's own forward is -X.
	const glm::vec2 west = walkForwardFrom(90.0f);
	CHECK_MESSAGE(west.x < -2.0f,
	              ("expected to walk towards -X, ended at x = " + std::to_string(west.x)).c_str());
	CHECK(std::abs(west.y) < 1.5f);

	// And behind: yaw 180 walks back up +Z.
	const glm::vec2 south = walkForwardFrom(180.0f);
	CHECK(south.y > 2.0f);
}

// The template IS two HorizonCode classes, and PlayerHost only scans HorizonCode
// class assets for a controller. Offered with another language it would produce
// a project that says "playable" and has no player — so the language follows the
// template rather than the picker.
//
// MUTATION: delete the language override in createNewProject — the manifest then
// says Lua, and the Content Browser hides the very entries the project is built
// out of.
TEST_CASE("third person: picking another language does not produce a project without a player")
{
	const auto root = makeProject("he_tps_lang", "Starter", ProjectScriptLanguage::Lua);

	std::ifstream in(root / "Starter.heproj");
	const json manifest = json::parse(in, nullptr, false);
	REQUIRE_FALSE(manifest.is_discarded());
	CHECK(manifest.value("scriptLanguage", std::string()) == "HorizonCode");
}

// ── The settings menu (Thema 85, Schritt 5) ─────────────────────────────────
// Every Engine Call node in the template's graphs carries its params BY HAND
// (HE_Tools does not link the registry), and a param list that disagrees with
// the row shifts pins or drops values without a word. So each one is held
// against the registry here.
//
// MUTATION: in ProjectManager.cpp, declare Settings.Controls.setStickDeadzone's param as
// Int — the menu still loads and the slider moves nothing.
TEST_CASE("third person: every engine call in the template matches its registry row")
{
	const auto root = makeProject("he_tps_rows", "Starter");
	ContentManager cm((root / "Content").string());

	std::vector<std::string> graphs;
	if (const auto* a = cm.getHorizonCodeClass(cm.loadAsset("Gameplay/Player.hasset")))
		graphs.push_back(a->graphJson);
	if (const auto* a = cm.getHorizonCodeClass(cm.loadAsset("Gameplay/PlayerCharacter.hasset")))
		graphs.push_back(a->graphJson);
	if (const auto* w = cm.getWidget(cm.loadAsset("UI/SettingsMenu.hasset")))
		graphs.push_back(w->graphJson);
	REQUIRE(graphs.size() == 3);

	int checked = 0;
	for (const std::string& json : graphs)
	{
		HorizonCode::Graph g;
		REQUIRE(HorizonCode::fromJson(json, g));
		for (const HorizonCode::Node& n : g.nodes)
		{
			if (n.type != HorizonCode::NodeType::EngineCall) continue;
			INFO("row: " << n.s);
			const HE::impl::ApiFn* fn = HE::impl::find(n.s);
			REQUIRE(fn != nullptr);
			CHECK(n.hasArg == fn->isExec);
			REQUIRE(n.params.size() == fn->params.size());
			for (size_t i = 0; i < n.params.size(); ++i)
			{
				CHECK(n.params[i].name == fn->params[i].name);
				CHECK(n.params[i].type == fn->params[i].type);
			}
			REQUIRE(n.results.size() == fn->results.size());
			for (size_t i = 0; i < n.results.size(); ++i)
				CHECK(n.results[i].type == fn->results[i].type);
			++checked;
		}
	}
	CHECK(checked > 25);   // the menu's rows are all there, not just the character's
}

// The menu end to end: the real widget asset, created through the real
// WidgetManager, its graph run by a runtime wired to the engine API the way the
// game wires it. Events are fired the way pointer input fires them.
//
// MUTATION: in settingsMenuGraphJson, wire the deadzone slider's event to
// Settings.Controls.setStickLookSensitivity — every check on the deadzone goes red.
TEST_CASE("third person: the settings menu drives the player settings and the bindings")
{
	namespace api = HE::impl;
	const auto root = makeProject("he_tps_settings", "Starter");
	ContentManager cm((root / "Content").string());
	HorizonWorld world;

	HorizonCode::Runtime runtime;
	{
		HorizonCode::Runtime::Services svc;
		svc.callApi = [&](HorizonCode::InstanceId, const std::string& id,
		                  const std::vector<HorizonCode::Value>& args)
			-> std::vector<HorizonCode::Value>
		{
			const api::ApiFn* fn = api::find(id);
			if (!fn) return {};
			api::Ctx c{ &world, nullptr, &cm };
			return fn->invoke(c, args);
		};
		// The widget lifecycle nodes, as the game wires them — Back hides the
		// menu through Hide Widget, not through a row.
		svc.showWidget = [&](int id) { world.widgets().showWidget(id); };
		svc.hideWidget = [&](int id) { world.widgets().hideWidget(id); };
		runtime.setServices(std::move(svc));
	}
	world.widgets().setRuntime(&runtime);

	// A clean store, a sandbox for save, and a binding service standing in for
	// the session's PlayerHost.
	api::settings::uninstall();
	api::settings::resetToDefaults();
	const auto sandbox = fs::temp_directory_path() / "he_tps_settings_prefs";
	he_test::removeAllQuiet(sandbox);
	api::fs::setSandboxRoot(sandbox.string());
	api::Ctx ctx;
	api::prefs::remove(ctx, api::settings::kPrefsKey);

	std::vector<std::string> bindCalls;
	bool listening = false;
	std::string kbName = "Space";
	api::input::setBindingService({
		[&](const std::string& a, const std::string& d, size_t)
		{ bindCalls.push_back("begin " + a + " " + d); listening = true; return true; },
		[&](size_t) { listening = false; },
		[&](size_t) { return listening; },
		[&](size_t) { return std::string(); },
		[&](const std::string& a, const std::string& d, size_t)
		{ return a == "Jump" ? (d == "keyboard" ? kbName : std::string("A (South)")) : std::string(); },
		[&](size_t) { bindCalls.push_back("reset"); },
		[&](size_t) { bindCalls.push_back("save"); return true; } });

	WidgetManager& wm = world.widgets();
	const int menu = wm.createWidget(cm, "UI/SettingsMenu.hasset");
	REQUIRE(menu != 0);
	wm.showWidget(menu);
	const HE::UIWidgetTree* tree = wm.tree(menu);
	REQUIRE(tree != nullptr);
	auto byName = [&](const char* name)
	{
		for (const auto& e : tree->elements)
			if (e && e->name == name) return e->id;
		FAIL("no element " << name);
		return 0;
	};
	auto labelOf = [&](int button)
	{
		for (const auto& e : tree->elements)
			if (e && e->parentId == button) return e->id;
		return 0;
	};
	auto prop = [&](int elem, const char* name) { return tree->find(elem)->getPropAny(name); };
	const int deadzone = byName("DeadzoneSlider"), sens = byName("SensitivitySlider");
	const int invert = byName("InvertCheck"), vsync = byName("VSyncCheck");
	const int full = byName("FullscreenCheck"), volume = byName("VolumeSlider");
	const int reset = byName("Reset"), back = byName("Back");
	const int kb = byName("JumpKeyboardButton"), pad = byName("JumpGamepadButton");

	// Construct filled the controls from the API — and choosing nothing: a
	// property set fires no event, so no value became the player's.
	CHECK(prop(deadzone, "Value").f == doctest::Approx(0.15f));
	CHECK(prop(sens, "Value").f == doctest::Approx(1.0f));
	CHECK(prop(vsync, "Checked").b);
	CHECK_FALSE(api::settings::values().stickDeadzone.has_value());
	CHECK_FALSE(api::settings::values().vsync.has_value());
	CHECK(api::settings::values().volumes.empty());
	CHECK(prop(labelOf(kb), "Text").s == "Space");

	// Each control reaches its row.
	runtime.fireOnValueChanged(menu, deadzone, 0.3f);
	CHECK(api::input::stickDeadzone() == doctest::Approx(0.3f));
	runtime.fireOnValueChanged(menu, sens, 2.0f);
	CHECK(api::camera::stickSensitivityScale() == doctest::Approx(2.0f));
	runtime.fireOnCheckChanged(menu, invert, true);
	CHECK(api::camera::stickInvertY());
	runtime.fireOnCheckChanged(menu, vsync, false);
	CHECK_FALSE(api::app::vsync());
	CHECK_FALSE(prop(full, "Checked").b);
	runtime.fireOnCheckChanged(menu, full, false);
	CHECK(api::settings::windowMode() == HE::WindowMode::Windowed);
	runtime.fireOnCheckChanged(menu, full, true);
	CHECK(api::settings::windowMode() == HE::WindowMode::Fullscreen);
	runtime.fireOnValueChanged(menu, volume, 0.4f);
	CHECK(api::settings::volume("Master") == doctest::Approx(0.4f));

	// Rebinding: the button starts the capture on its device and says so; the
	// label follows the binding again once the capture is over (Tick).
	runtime.fireOnClicked(menu, kb);
	REQUIRE(!bindCalls.empty());
	CHECK(bindCalls.back() == "begin Jump keyboard");
	CHECK(prop(labelOf(kb), "Text").s == "Press a key...");
	wm.tick(0.016f);
	CHECK(prop(labelOf(kb), "Text").s == "Press a key...");   // still listening
	listening = false;
	kbName = "C";
	wm.tick(0.016f);
	CHECK(prop(labelOf(kb), "Text").s == "C");
	runtime.fireOnClicked(menu, pad);
	CHECK(bindCalls.back() == "begin Jump gamepad");
	listening = false;

	// Back: settings and bindings saved, the game's input back, the menu gone.
	api::input::setMode(api::input::Mode::UIOnly);
	runtime.fireOnClicked(menu, back);
	CHECK(api::prefs::has(ctx, api::settings::kPrefsKey));
	CHECK(bindCalls.back() == "save");
	CHECK(api::input::mode() == api::input::Mode::GameOnly);
	CHECK_FALSE(wm.isVisible(menu));

	// Reopening: the controller calls Refresh through UI.Widget.callFunction, and
	// the controls then show the player's values. Firing an event moves no
	// control, so without this the reset checks below would pass on their own.
	wm.showWidget(menu);
	{
		const api::ApiFn* callFn = api::find("UI.Widget.callFunction");
		REQUIRE(callFn != nullptr);
		api::Ctx c{ &world, nullptr, &cm };
		const auto r = callFn->invoke(c, { HorizonCode::Value::ofRef((uint32_t)menu),
		                                   HorizonCode::Value::ofString("Refresh") });
		REQUIRE(!r.empty());
		CHECK(r[0].b);
	}
	CHECK(prop(deadzone, "Value").f == doctest::Approx(0.3f));
	CHECK(prop(sens, "Value").f == doctest::Approx(2.0f));
	CHECK(prop(invert, "Checked").b);
	CHECK(prop(full, "Checked").b);
	CHECK(prop(volume, "Value").f == doctest::Approx(0.4f));

	// Reset: the project's values again, and the controls show them.
	runtime.fireOnClicked(menu, reset);
	CHECK_FALSE(api::settings::values().stickDeadzone.has_value());
	CHECK(api::input::stickDeadzone() == doctest::Approx(0.15f));
	CHECK(std::find(bindCalls.begin(), bindCalls.end(), "reset") != bindCalls.end());
	CHECK(prop(deadzone, "Value").f == doctest::Approx(0.15f));
	CHECK(prop(sens, "Value").f == doctest::Approx(1.0f));
	CHECK_FALSE(prop(invert, "Checked").b);
	CHECK_FALSE(prop(full, "Checked").b);

	api::input::setBindingService({});
	api::input::setMode(api::input::Mode::GameAndUI);
	api::prefs::remove(ctx, api::settings::kPrefsKey);
	api::settings::resetToDefaults();
	api::fs::setSandboxRoot("");
	he_test::removeAllQuiet(sandbox);
}

// The graphics rows (upscaler, quality, frame generation, low latency) on a
// machine with FSR + DLSS + DLSS-G + Reflex. The combos' indices are the
// Engine::Rendering enums, and a pick the machine cannot run must snap back.
//
// MUTATION: in ProjectManager.cpp swap "DLSS" and "XeSS" in kTechs — the DLSS
// pick goes red.
TEST_CASE("third person: the settings menu's graphics rows follow what the machine runs")
{
	namespace api = HE::impl;
	const auto root = makeProject("he_tps_gfx", "Starter");
	ContentManager cm((root / "Content").string());
	HorizonWorld world;

	HorizonCode::Runtime runtime;
	{
		HorizonCode::Runtime::Services svc;
		svc.callApi = [&](HorizonCode::InstanceId, const std::string& id,
		                  const std::vector<HorizonCode::Value>& args) -> std::vector<HorizonCode::Value>
		{
			const api::ApiFn* fn = api::find(id);
			if (!fn) return {};
			api::Ctx c{ &world, nullptr, &cm };
			return fn->invoke(c, args);
		};
		runtime.setServices(std::move(svc));
	}
	world.widgets().setRuntime(&runtime);

	api::settings::Host host;
	host.graphicsSupport = []
	{
		api::settings::GraphicsSupport g;
		g.fsr = g.dlss = g.renderScale = g.reflex = true;
		g.maxFrameGeneration = 2; g.maxFrameGenerationDLSS = 2;
		return g;
	};
	api::settings::install(host);
	api::settings::resetToDefaults();

	// The menu's combos ARE the public API's enums, index for index (Thema 360):
	// the upscaler combo is Rendering.Upscaler, the quality combo a technology's
	// mode minus Off, the low-latency combo Reflex's modes. If an enum changes
	// order, the menu picks the wrong entry, so the orders are pinned here.
	{
		using V = std::vector<std::string>;
		CHECK(enumDesc(Engine::Rendering::Upscaler{}).entries == V{ "Off", "FSR", "DLSS", "XeSS", "MetalFX" });
		for (const auto* d : { &enumDesc(Engine::Rendering::FSR::FSRUpscalingMode{}),
		                       &enumDesc(Engine::Rendering::XeSS::XeSSUpscalingMode{}),
		                       &enumDesc(Engine::Rendering::MetalFX::MetalFXUpscalingMode{}) })
			CHECK(d->entries == V{ "Off", "NativeAA", "Quality", "Balanced", "Performance", "UltraPerformance" });
		CHECK(enumDesc(Engine::Rendering::DLSS::DLSSUpscalingMode{}).entries ==
		      V{ "Off", "DLAA", "Quality", "Balanced", "Performance", "UltraPerformance" });
		CHECK(enumDesc(Engine::Rendering::DLSS::DLSSLowLatencyMode{}).entries == V{ "Off", "On", "OnBoost" });
		CHECK(enumDesc(Engine::Rendering::XeSS::XeSSLowLatencyMode{}).entries == V{ "Off", "On" });
	}

	WidgetManager& wm = world.widgets();
	const int menu = wm.createWidget(cm, "UI/SettingsMenu.hasset");
	REQUIRE(menu != 0);
	wm.showWidget(menu);
	const HE::UIWidgetTree* tree = wm.tree(menu);
	REQUIRE(tree != nullptr);
	auto byName = [&](const char* name)
	{
		for (const auto& e : tree->elements)
			if (e && e->name == name) return e->id;
		FAIL("no element " << name);
		return 0;
	};
	auto prop = [&](int elem, const char* name) { return tree->find(elem)->getPropAny(name); };
	const int up = byName("UpscalerCombo"), mode = byName("UpscalerModeCombo");
	const int fg = byName("FrameGenerationCheck"), ll = byName("LowLatencyCombo");

	// Layout: the card (now two option columns wide) stays on the 1280x720
	// canvas, and every control is inside it with a usable width.
	{
		const HE::UIWidgetRect card = HE::uiElementRect(*tree, *tree->find(byName("Card")));
		CHECK(card.x >= 0.0f);
		CHECK(card.y >= 0.0f);
		CHECK(card.x + card.w <= 1280.0f);
		CHECK(card.y + card.h <= 720.0f);
		if (std::getenv("HE_TPS_LAYOUT_DUMP"))
			for (const auto& e : tree->elements)
				if (e)
				{
					const HE::UIWidgetRect r = HE::uiElementRect(*tree, *e);
					MESSAGE(e->name << " parent " << e->parentId << ": " << r.x << "," << r.y << " " << r.w << "x" << r.h);
				}
		for (const char* n : { "DeadzoneSlider", "UpscalerCombo", "UpscalerModeCombo", "FrameGenerationCheck",
		                       "LowLatencyCombo", "VolumeSlider", "JumpGamepadButton", "Reset", "Back" })
		{
			const HE::UIWidgetRect r = HE::uiElementRect(*tree, *tree->find(byName(n)));
			INFO(std::string(n) << " at " << r.x << "," << r.y << " " << r.w << "x" << r.h << " in card " << card.x << ","
			       << card.y << " " << card.w << "x" << card.h);
			CHECK(r.w >= 20.0f);
			CHECK(r.x >= card.x);
			CHECK(r.y >= card.y);
			CHECK(r.x + r.w <= card.x + card.w + 0.5f);
			CHECK(r.y + r.h <= card.y + card.h + 0.5f);
		}
	}

	// Construct: the project's upscaler (Off), Reflex on by default, no frame
	// generation without an upscaler that makes it — greyed out.
	CHECK(prop(up, "Selected Index").i == 0);
	CHECK(prop(ll, "Selected Index").i == 1);
	CHECK_FALSE(prop(fg, "Checked").b);
	CHECK_FALSE(prop(fg, "Enabled").b);
	CHECK(prop(ll, "Enabled").b);

	runtime.fireOnSelectionChanged(menu, up, 2);   // NVIDIA DLSS
	CHECK(api::settings::upscaler() == "DLSS");
	CHECK(prop(up, "Selected Index").i == 2);
	CHECK(prop(fg, "Enabled").b);                  // DLSS-G comes with it
	runtime.fireOnCheckChanged(menu, fg, true);
	CHECK(api::settings::frameGeneration() == 2);
	CHECK(prop(fg, "Checked").b);
	runtime.fireOnSelectionChanged(menu, up, 3);   // Intel XeSS: not on this machine
	CHECK(api::settings::upscaler() == "DLSS");
	CHECK(prop(up, "Selected Index").i == 2);      // back on what is in force
	runtime.fireOnSelectionChanged(menu, mode, 3);
	CHECK(api::settings::upscalerMode() == "Performance");
	CHECK(prop(mode, "Selected Index").i == 3);
	runtime.fireOnSelectionChanged(menu, ll, 2);
	CHECK(api::settings::lowLatency() == "OnBoost");
	runtime.fireOnCheckChanged(menu, fg, false);
	CHECK(api::settings::frameGeneration() == 1);

	api::settings::uninstall();
	api::settings::resetToDefaults();
}

// The controller opens it: made once after Possess, shown by the Menu action,
// refreshed, with the game's input off and the mouse free.
TEST_CASE("third person: the Menu action opens the settings menu")
{
	const auto root = makeProject("he_tps_menu", "Starter");
	ContentManager cm((root / "Content").string());
	std::string graphJson;
	{
		const HorizonCodeClassAsset* a =
			cm.getHorizonCodeClass(cm.loadAsset("Gameplay/Player.hasset"));
		REQUIRE(a != nullptr);
		graphJson = a->graphJson;
	}
	HorizonCode::Graph g;
	REQUIRE(HorizonCode::fromJson(graphJson, g));

	const HorizonCode::Node *create = nullptr, *menu = nullptr, *show = nullptr;
	for (const HorizonCode::Node& n : g.nodes)
	{
		if (n.type == HorizonCode::NodeType::CreateWidget) create = &n;
		if (n.type == HorizonCode::NodeType::InputAction && n.s == "Menu") menu = &n;
		if (n.type == HorizonCode::NodeType::ShowWidget) show = &n;
	}
	REQUIRE(create != nullptr);
	REQUIRE(menu != nullptr);
	REQUIRE(show != nullptr);
	CHECK(create->s == "UI/SettingsMenu.hasset");
	CHECK_FALSE(menu->hasArg);   // a button action: Pressed/Released
	auto linked = [&](int from, int fromPin, int to)
	{
		for (const auto& l : g.links)
			if (l.srcNode == from && l.srcPin == fromPin && l.dstNode == to) return true;
		return false;
	};
	CHECK(linked(menu->id, 0, show->id));   // Pressed → Show Widget
	// Possess's exec-out (pin 1) → Create Widget: made once the player exists.
	int possess = 0;
	for (const HorizonCode::Node& n : g.nodes)
		if (n.type == HorizonCode::NodeType::EngineCall && n.s == "Gameplay.Player.possess") possess = n.id;
	CHECK(linked(possess, 1, create->id));
	// Opening the menu routes input to the UI: Set Input Mode fed UI Only (2).
	bool uiOnly = false;
	for (const HorizonCode::Node& n : g.nodes)
		if (n.type == HorizonCode::NodeType::EngineCall && n.s == "Input.Routing.setMode")
			for (const HorizonCode::Node& c : g.nodes)
				if (c.type == HorizonCode::NodeType::ConstEnum && c.typeName == "engine:Input.InputMode" &&
				    c.f[0] == 2.0f && linked(c.id, 0, n.id))
					uiOnly = true;
	CHECK(uiOnly);

	// …and the action is bound, on both devices, through the real loader.
	const InputMappingContextAsset* ctx =
		cm.getInputMappingContext(cm.loadAsset("Input/DefaultMappings.hasset"));
	REQUIRE(ctx != nullptr);
	const std::string mappingJson = ctx->json;
	InputMapping m;
	HE::applyInputMappingContext(m, mappingJson);
	GamepadFrame padFrame;
	padFrame.connected = true;
	padFrame.buttons[SDL_GAMEPAD_BUTTON_START] = true;
	Input input;
	input.SetGamepadFrame(padFrame);
	m.tick(input);
	CHECK(m.isPressed("Menu"));
}

// The regression guard the Tutorial preset got when it was added, and for the
// same reason: a new template must not change what the old ones produce.
TEST_CASE("third person: the other presets are untouched by it")
{
	const auto root = fs::temp_directory_path() / "he_tps_others";
	he_test::removeAllQuiet(root);

	ProjectManager pm;
	REQUIRE(pm.createNewProject((root / "plain").string(), "Plain",
	                            ProjectPreset::Game, ProjectScriptLanguage::Lua));
	// No gameplay assets, and the language the user actually picked.
	CHECK_FALSE(fs::exists(root / "plain" / "Content" / "Gameplay" / "Player.hasset"));
	CHECK_FALSE(fs::is_directory(root / "plain" / "Content" / "Input"));
	{
		std::ifstream in(root / "plain" / "Plain.heproj");
		const json manifest = json::parse(in, nullptr, false);
		REQUIRE_FALSE(manifest.is_discarded());
		CHECK(manifest.value("scriptLanguage", std::string()) == "Lua");
	}

	REQUIRE(pm.createNewProject((root / "bare").string(), "Bare",
	                            ProjectPreset::Empty, ProjectScriptLanguage::HorizonCode));
	CHECK_FALSE(fs::is_directory(root / "bare" / "Content" / "Gameplay"));
}
