#include "doctest.h"
#include "TestFsUtil.h"
#include "CppScaffoldTemplates.h"
#include "ProjectManager.h"
#include <HorizonScene/HcCodegen.h>
#include <Hpak/ProjectExporter.h>   // levelScriptKeyForUuid

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
std::string readFile(const fs::path& p)
{
	std::ifstream in(p, std::ios::binary);
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
} // namespace

TEST_CASE("cppIdentifier: sanitises names into valid C++ identifiers")
{
	CHECK(HE::tools::cppIdentifier("StartupScene") == "StartupScene");
	CHECK(HE::tools::cppIdentifier("My Level")     == "My_Level");   // space → underscore
	CHECK(HE::tools::cppIdentifier("level-2.a")    == "level_2_a");  // punctuation → underscore
	CHECK(HE::tools::cppIdentifier("3rd")          == "_3rd");        // leading digit gets a prefix
	CHECK(HE::tools::cppIdentifier("")             == "Unnamed");     // empty → placeholder
	CHECK(HE::tools::cppIdentifier("_ok_")         == "_ok_");        // underscores preserved
}

TEST_CASE("scaffoldCppProject: a native game instance and the startup level's script")
{
	const auto root = fs::temp_directory_path() / "he_cpp_scaffold";
	he_test::removeAllQuiet(root);
	fs::create_directories(root);

	REQUIRE(scaffoldCppProject(root.string(), "My Game", "StartupScene"));

	const auto src = root / "Source";
	CHECK(fs::exists(src / "CMakeLists.txt"));
	CHECK(fs::exists(src / "README.md"));
	// The two classes every project starts with, each with its class asset.
	CHECK(fs::exists(src / "My_GameGameInstance.h"));
	CHECK(fs::exists(src / "My_GameGameInstance.cpp"));
	CHECK(fs::exists(root / "Content" / "My_GameGameInstance.hasset"));
	CHECK(fs::exists(src / "StartupSceneLevelScript.h"));
	CHECK(fs::exists(root / "Content" / "StartupSceneLevelScript.hasset"));
	// Nothing of the old IGameLogic tree.
	CHECK_FALSE(fs::exists(src / "GameLogic.cpp"));
	CHECK_FALSE(fs::exists(src / "GameLogicRuntime.h"));

	CHECK(readFile(src / "My_GameGameInstance.h").find("public Engine::Scripting::GameInstance") != std::string::npos);
	CHECK(readFile(src / "StartupSceneLevelScript.h").find("public Engine::World::LevelScript") != std::string::npos);
	CHECK(readFile(src / "CMakeLists.txt") == CppScaffold::cmakeLists("My_Game"));
	CHECK(readFile(src / "README.md")      == CppScaffold::readme("My Game"));

	// The library builds under the fixed name the engine loads (no lib prefix),
	// with the engine-generated registration compiled in.
	const std::string cm = readFile(src / "CMakeLists.txt");
	CHECK(cm.find("add_library(GameLogic SHARED") != std::string::npos);
	CHECK(cm.find("PREFIX \"\"") != std::string::npos);
	CHECK(cm.find("HORIZON_NATIVE_CLASSES_SOURCE") != std::string::npos);

	// The registration the build will generate: the game instance under its own
	// key, the level script under its level's.
	const std::string gen = HE::hccg::nativeClassesSource(HE::hccg::findNativeClasses(root));
	CHECK(gen.find("\"__game_instance__\"") != std::string::npos);
	// …keyed as the game and the editor key a scene: by its project-relative path.
	CHECK(gen.find('"' + levelScriptKeyForUuid(sceneUuidForPath("Content/StartupScene.hescene")) + '"') != std::string::npos);

	// Scaffolding again leaves what is there (the level script is idempotent).
	CHECK(scaffoldCppProject(root.string(), "My Game", "StartupScene"));
	CHECK_FALSE(fs::exists(src / "StartupSceneLevelScript1.h"));

	he_test::removeAllQuiet(root);
}

TEST_CASE("CppScaffold: each engine base class starts with its own events, and they compile-shaped")
{
	CHECK(CppScaffold::nativeClassHeader("Menu", "Widget").find("onClicked(Engine::WidgetElement element) override") != std::string::npos);
	CHECK(CppScaffold::nativeClassHeader("Me", "PlayerController").find("public Engine::Gameplay::Player") != std::string::npos);
	CHECK(CppScaffold::nativeClassHeader("L", "LevelScript").find("onLevelLoaded() override") != std::string::npos);
	const std::string src = CppScaffold::nativeClassSource("Hero", "PlayerCharacter");
	CHECK(src.find("void Hero::onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& contact)") != std::string::npos);
	CHECK(src.find("(void)other; (void)contact;") != std::string::npos);
	CHECK(src.find("(void)deltaTime;") != std::string::npos);
}

// ── Native classes (Thema 360) ───────────────────────────────────────────────

TEST_CASE("writeNativeClass: Source files, the class asset, and the generated registration")
{
	const fs::path root = fs::temp_directory_path() / "he_native_class_scaffold";
	he_test::removeAllQuiet(root);
	fs::create_directories(root);

	std::string header;
	REQUIRE(writeNativeClass(root.string(), "Hero", "PlayerCharacter", &header));
	REQUIRE(writeNativeClass(root.string(), "MyGame", "GameInstance"));
	CHECK(fs::path(header) == root / "Source" / "Hero.h");
	CHECK(fs::exists(root / "Source" / "Hero.cpp"));
	CHECK(fs::exists(root / "Content" / "Hero.hasset"));
	const std::string h = readFile(root / "Source" / "Hero.h");
	CHECK(h.find("class Hero : public Engine::Gameplay::PlayerCharacter") != std::string::npos);
	CHECK(h.find("onCollisionEnter(Engine::Entity other") != std::string::npos);
	CHECK(h.find("HE_ENGINE_CLASS") == std::string::npos);   // nothing to maintain by hand

	// The engine's side: the class assets are the list, the registration is generated.
	const auto classes = HE::hccg::findNativeClasses(root);
	REQUIRE(classes.size() == 2);
	CHECK(classes[0].assetKey == "Hero.hasset");
	CHECK(classes[0].className == "Hero");
	CHECK(classes[0].header == "Hero.h");
	CHECK(classes[0].baseClass == "PlayerCharacter");
	const std::string gen = HE::hccg::nativeClassesSource(classes);
	CHECK(gen.find("#include \"Hero.h\"") != std::string::npos);
	CHECK(gen.find("HE_ENGINE_CLASS(Hero, \"Hero.hasset\")") != std::string::npos);
	CHECK(gen.find("HE_ENGINE_CLASS_AS(MyGame, GameInstance_, \"__game_instance__\")") != std::string::npos);
	CHECK(gen.find("HE_IMPLEMENT_NATIVE_CLASSES()") != std::string::npos);

	// A name that is taken gets a fresh one, files and asset alike.
	REQUIRE(writeNativeClass(root.string(), "Hero", "Entity", &header));
	CHECK(fs::path(header).filename() == "Hero1.h");
	CHECK(fs::exists(root / "Content" / "Hero1.hasset"));

	he_test::removeAllQuiet(root);
}
