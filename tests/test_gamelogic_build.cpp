// The editor's "Build and Reload" all the way through, with a real compiler.
//
// Every other test in this area loads a library CMake built as part of the test
// suite. This one starts from what a user actually has — a project folder with
// the scaffold's own Source/ tree in it — runs the SAME build the menu row runs
// (HE::hccg::gameLogicSpec + buildDylib, no reimplementation), and then loads the
// result through the loader. What it pins is the wiring nothing else can: that
// the scaffold's CMakeLists finds the engine's headers and libraries, that the
// artifact really is called GameLogic.<ext> in the directory the loader then
// looks in, and that the classes compiled that way are created from the table.
//
// Skipped rather than failed without a toolchain: a machine with no cmake or no
// C++ compiler cannot answer this question, and the answer it would give is
// about the machine, not about the engine.
#include <HorizonCode/HcCompiledLoader.h>
#include "doctest.h"
#include "TestFsUtil.h"
#include <Application/GameLogicLoader.h>
#include <CppScaffoldTemplates.h>
#include <ProjectManager.h>   // writeNativeClass, scaffoldCppProject
#include <Hpak/ProjectExporter.h>   // levelScriptKeyForUuid
#include <HorizonScene/HcCodegen.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/NameComponent.h>
#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <string>

// The engine checkout this test binary was built from — the HORIZON_ENGINE_DIR a
// deployed editor recovers from its SDK config (engineRootFromSdk).
#ifndef HE_TEST_ENGINE_ROOT
#  define HE_TEST_ENGINE_ROOT ""
#endif

namespace {

void writeFile(const std::filesystem::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
}

} // namespace

// Native classes (Thema 360), all the way: a class written by "New C++ Class"
// (writeNativeClass), its registration generated from its class asset by the
// build (gameLogicSpec), compiled against the engine with the editor's own build,
// loaded by the loader into the compiled-class table, and created from it the
// way every host creates a class.
TEST_CASE("Game logic build: a native class builds, loads and is created by its class asset")
{
#if defined(HE_TEST_GLM_DIR) && defined(HE_TEST_CORE_LIB_DIR) && defined(HE_TEST_SCENE_LIB_DIR)
    const std::filesystem::path engineRoot = HE_TEST_ENGINE_ROOT;
    REQUIRE(!engineRoot.empty());
    const HE::hccg::ToolchainProbe probe = HE::hccg::probeToolchain();
    if (!probe.cmakeFound || !probe.compilerFound)
    {
        MESSAGE("no C++ toolchain on this machine — the native-class build cannot be exercised here");
        return;
    }
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "he_native_class_build";
    he_test::removeAllQuiet(root);
    const std::filesystem::path projectFile = root / "Native.heproj";
    const std::filesystem::path source      = root / "Source";
    std::filesystem::create_directories(source);
    writeFile(projectFile, "{}");
    writeFile(source / "CMakeLists.txt", CppScaffold::cmakeLists("Native"));
    REQUIRE(writeNativeClass(root.string(), "Hero", "PlayerCharacter"));
    // A class body that calls the engine: linking it is the point.
    writeFile(source / "Hero.cpp",
              "#include \"Hero.h\"\n"
              "void Hero::onBeginPlay() { (void)transform().forward(); }\n"
              "void Hero::onTick(float) {}\n"
              "void Hero::onCollisionEnter(Engine::Entity, const Engine::Physics::Contact&) {}\n");

    HE::hccg::SdkInfo sdk;
    sdk.includeDirs  = { engineRoot / "src" / "HE_Core" / "include", engineRoot / "src" / "HE_Scene" / "include",
                         HE_TEST_GLM_DIR };
    sdk.libDir       = HE_TEST_CORE_LIB_DIR;
    sdk.extraLibDirs = { HE_TEST_SCENE_LIB_DIR };
    const HE::hccg::DylibBuildSpec spec = HE::hccg::gameLogicSpec(projectFile, engineRoot, &sdk);
    CHECK(std::filesystem::exists(spec.buildDir / "HorizonNativeClasses.gen.cpp"));
    CHECK(spec.sourceDir == source);
    CHECK(HE::hccg::builtGameLogic(projectFile).empty());

    std::string lastError;
    const HE::hccg::BuildOutcome out = HE::hccg::buildDylib(spec,
        [&lastError](const std::string& line) { if (line.find("rror") != std::string::npos) lastError = line; });
    INFO("build message: " << out.message << "  |  last error line: " << lastError);
    REQUIRE(out.ok);
    // The artifact is GameLogic.<ext> where the loader then looks for it.
    CHECK(out.artifact.filename().stem() == "GameLogic");
    CHECK(HE::hccg::builtGameLogic(projectFile) == out.artifact);

    {
        HE::GameLogicLoader loader;
        REQUIRE(loader.load(out.artifact));
        auto hero = HorizonCode::compiledClasses().create("Hero.hasset");
        REQUIRE(hero);
        CHECK(std::string(hero->baseClassKey()) == "PlayerCharacter");
        hero.reset();   // before the library goes
        loader.unload();
        CHECK_FALSE(HorizonCode::compiledClasses().create("Hero.hasset"));
    }
    // A second build of unchanged sources succeeds and lands in the same place.
    const HE::hccg::BuildOutcome again = HE::hccg::buildDylib(spec);
    CHECK(again.ok);
    CHECK(again.artifact == out.artifact);
    he_test::removeAllQuiet(root);
#else
    MESSAGE("built without the SDK paths this test needs");
#endif
}

// A whole new C++ project, as the Project Hub creates it: its scaffold (a native
// game instance and the startup level's script) builds against the engine and
// registers both under the keys the hosts ask for.
TEST_CASE("Game logic build: a freshly scaffolded C++ project builds and registers its classes")
{
#if defined(HE_TEST_GLM_DIR) && defined(HE_TEST_CORE_LIB_DIR) && defined(HE_TEST_SCENE_LIB_DIR)
    const std::filesystem::path engineRoot = HE_TEST_ENGINE_ROOT;
    const HE::hccg::ToolchainProbe probe = HE::hccg::probeToolchain();
    if (!probe.cmakeFound || !probe.compilerFound)
    {
        MESSAGE("no C++ toolchain on this machine — the scaffold build cannot be exercised here");
        return;
    }
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "he_scaffold_build";
    he_test::removeAllQuiet(root);
    std::filesystem::create_directories(root);
    const std::filesystem::path projectFile = root / "Arena.heproj";
    writeFile(projectFile, "{}");
    REQUIRE(scaffoldCppProject(root.string(), "Arena", "StartupScene"));
    // A widget and a player too, so every base class the scaffold offers compiles.
    REQUIRE(writeNativeClass(root.string(), "Hud", "Widget", nullptr, "UI/Hud.hasset"));
    REQUIRE(writeNativeClass(root.string(), "Me", "Player"));

    HE::hccg::SdkInfo sdk;
    sdk.includeDirs  = { engineRoot / "src" / "HE_Core" / "include", engineRoot / "src" / "HE_Scene" / "include",
                         HE_TEST_GLM_DIR };
    sdk.libDir       = HE_TEST_CORE_LIB_DIR;
    sdk.extraLibDirs = { HE_TEST_SCENE_LIB_DIR };
    const HE::hccg::DylibBuildSpec spec = HE::hccg::gameLogicSpec(projectFile, engineRoot, &sdk);
    std::string lastError;
    const HE::hccg::BuildOutcome out = HE::hccg::buildDylib(spec,
        [&lastError](const std::string& line) { if (line.find("rror") != std::string::npos) lastError = line; });
    INFO("build message: " << out.message << "  |  last error line: " << lastError);
    REQUIRE(out.ok);

    HE::GameLogicLoader loader;
    REQUIRE(loader.load(out.artifact));
    CHECK(HorizonCode::compiledClasses().create("__game_instance__"));
    CHECK(HorizonCode::compiledClasses().create(levelScriptKeyForUuid(sceneUuidForPath("Content/StartupScene.hescene"))));
    CHECK(HorizonCode::compiledClasses().create("UI/Hud.hasset"));
    CHECK(HorizonCode::compiledClasses().create("Me.hasset"));
    loader.unload();
    he_test::removeAllQuiet(root);
#else
    MESSAGE("built without the SDK paths this test needs");
#endif
}

// The codegen SDK a deployed editor ships (src/HE_Editor/CMakeLists.txt stages
// it into <editor>/SDK). Before that staging existed, a deployed editor had none
// of resolveSdk's three sources, and every "Compile HorizonCode" export shipped
// interpreted. Pinned here: the staged layout resolves, carries BOTH include
// dirs the generated code needs (engine headers + glm), and doubles as the
// HORIZON_ENGINE_DIR the GameLogic build recovers through engineRootFromSdk.
TEST_CASE("Codegen SDK: a staged <editor>/SDK resolves and names the engine root")
{
    namespace fs = std::filesystem;
    // The env override is stage 1 and would shadow everything below.
    std::string savedEnv;
    const bool hadEnv = std::getenv("HE_HCGEN_SDK") != nullptr;
    if (hadEnv) savedEnv = std::getenv("HE_HCGEN_SDK");
#if defined(_WIN32)
    _putenv_s("HE_HCGEN_SDK", "");
#else
    unsetenv("HE_HCGEN_SDK");
#endif

    const fs::path base = fs::temp_directory_path() / "he_codegen_sdk_probe";
    he_test::removeAllQuiet(base);
    fs::create_directories(base);

    // Nothing beside the editor: no SDK, and the failure has to say so.
    CHECK_FALSE(HE::hccg::resolveSdk(base).valid());

    const fs::path sdk = base / "SDK";
    fs::create_directories(sdk / "src" / "HE_Core" / "include");
    fs::create_directories(sdk / "include" / "glm");
    fs::create_directories(sdk / "lib");

    const HE::hccg::SdkInfo info = HE::hccg::resolveSdk(base);
    REQUIRE(info.valid());
    REQUIRE(info.includeDirs.size() == 2);
    CHECK(info.includeDirs[0] == sdk / "src" / "HE_Core" / "include");
    CHECK(info.includeDirs[1] == sdk / "include");
    CHECK(info.libDir == sdk / "lib");
    CHECK(HE::hccg::engineRootFromSdk(info) == sdk);

    // A dev config beside it loses: the staged SDK came out of the same build
    // as the DLLs beside the editor, the JSON may point into another tree.
    writeFile(base / "he_sdk_config.json",
              R"({"includeDirs": ["/elsewhere/src/HE_Core/include"], "libDir": "/elsewhere"})");
    CHECK(HE::hccg::resolveSdk(base).libDir == sdk / "lib");

    // The flat form (HE_HCGEN_SDK, hand-assembled SDKs) still resolves for the
    // codegen, it just names no engine root — the GameLogic build refuses then.
    const fs::path flat = base / "flat";
    fs::create_directories(flat / "include");
#if defined(_WIN32)
    _putenv_s("HE_HCGEN_SDK", flat.string().c_str());
#else
    setenv("HE_HCGEN_SDK", flat.string().c_str(), 1);
#endif
    const HE::hccg::SdkInfo flatInfo = HE::hccg::resolveSdk(base);
    REQUIRE(flatInfo.valid());
    REQUIRE(flatInfo.includeDirs.size() == 1);
    CHECK(flatInfo.includeDirs[0] == flat / "include");
    CHECK(HE::hccg::engineRootFromSdk(flatInfo).empty());

#if defined(_WIN32)
    _putenv_s("HE_HCGEN_SDK", hadEnv ? savedEnv.c_str() : "");
#else
    if (hadEnv) setenv("HE_HCGEN_SDK", savedEnv.c_str(), 1); else unsetenv("HE_HCGEN_SDK");
#endif
    he_test::removeAllQuiet(base);
}
