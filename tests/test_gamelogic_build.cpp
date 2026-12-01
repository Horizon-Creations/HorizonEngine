// The editor's "Build and Reload" all the way through, with a real compiler.
//
// Every other test in this area loads a library CMake built as part of the test
// suite. This one starts from what a user actually has — a project folder with
// the scaffold's own Source/ tree in it — runs the SAME build the menu row runs
// (HE::hccg::gameLogicSpec + buildDylib, no reimplementation), and then loads the
// result through the loader with the service tables attached. What it pins is the
// wiring nothing else can: that HORIZON_ENGINE_DIR is enough for the scaffold's
// CMakeLists to find <IGameLogic.h>, that the artifact really is called
// GameLogic.<ext> in the directory the loader then looks in, and that a module
// compiled that way runs.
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

// A GameLogic.cpp on the scaffold's diet: one include directory, no link
// libraries, no glm. Not the scaffold's own entry point — that one drives a
// GameInstance and a level-script registry, and none of that is what this test
// asks about. What it does exercise is the diet itself: <IGameLogic.h> and
// <HorizonGameServices.h> have to be reachable and self-sufficient under nothing
// but HORIZON_ENGINE_DIR, and the he::* calls have to be a safe no-op with no
// tables injected.
const char* kProbeSource = R"(#include <IGameLogic.h>
#include <HorizonGameServices.h>

HE_IMPLEMENT_ENGINE_SERVICES()

namespace {
class ProbeLogic final : public IGameLogic
{
public:
    void onStart(HorizonWorld&) override
    {
        // Through the injected table, never through HorizonWorld — this module
        // cannot see that type, which is exactly the constraint being tested.
        he::entity::findByName("Marker");
    }
    void onUpdate(HorizonWorld&, float) override { he::physics::available(); }
    void onStop(HorizonWorld&) override {}
};
}

extern "C" HE_GAME_API IGameLogic* HE_CreateGameLogic()               { return new ProbeLogic(); }
extern "C" HE_GAME_API void        HE_DestroyGameLogic(IGameLogic* p) { delete p; }
)";

} // namespace

TEST_CASE("Game logic build: the editor's build path compiles and loads a real module")
{
    const std::filesystem::path engineRoot = HE_TEST_ENGINE_ROOT;
    REQUIRE(!engineRoot.empty());
    REQUIRE(std::filesystem::exists(engineRoot / "src" / "HE_Core" / "include" / "IGameLogic.h"));

    // probeToolchain, not toolchainAvailable: the latter only asks whether cmake
    // answers --version, and then a broken build path and a machine without a
    // compiler would look the same — the test would print a line and pass. The
    // probe runs a real throwaway configure, so once it says yes, a failed build
    // below is OUR failure and is required to be red.
    const HE::hccg::ToolchainProbe probe = HE::hccg::probeToolchain();
    if (!probe.cmakeFound || !probe.compilerFound)
    {
        MESSAGE("no C++ toolchain on this machine (cmake: " << probe.cmakeFound
                << ", compiler: " << probe.compilerFound
                << ") — the compile half cannot be exercised here");
        return;
    }

    // A project folder, the way the editor has one: a .heproj file with a
    // Source/ folder beside it. The CMakeLists is the scaffold's OWN, verbatim,
    // because the point is whether that file builds under these defines.
    const std::filesystem::path root = std::filesystem::temp_directory_path()
                                     / "he_gamelogic_build_probe";
    he_test::removeAllQuiet(root);
    const std::filesystem::path projectFile = root / "Probe.heproj";
    const std::filesystem::path source      = root / "Source";
    std::filesystem::create_directories(source);
    writeFile(projectFile, "{}");
    writeFile(source / "CMakeLists.txt", CppScaffold::cmakeLists("Probe"));
    writeFile(source / "GameLogic.cpp",  kProbeSource);

    // Nothing built yet — and the editor asks exactly this before play mode.
    CHECK(HE::hccg::builtGameLogic(projectFile).empty());

    const HE::hccg::DylibBuildSpec spec = HE::hccg::gameLogicSpec(projectFile, engineRoot);
    CHECK(spec.sourceDir == source);
    CHECK(spec.buildDir  == source / "build");

    std::string lastError;
    const HE::hccg::BuildOutcome out = HE::hccg::buildDylib(spec,
        [&lastError](const std::string& line)
        {
            if (line.find("rror") != std::string::npos) lastError = line;
        });
    INFO("build message: " << out.message << "  |  last error line: " << lastError);
    // Required, not tolerated: the probe above already established that this
    // machine can configure and compile, so anything that fails here fails
    // because the engine handed the project the wrong thing.
    REQUIRE(out.ok);

    // The name and the place the loader will look in — this is the pairing that
    // the HorizonCodeGen artifact list would have got wrong (no `lib` prefix).
    REQUIRE(out.artifact.filename().stem() == "GameLogic");
    CHECK(HE::hccg::builtGameLogic(projectFile) == out.artifact);
    CHECK(std::filesystem::exists(spec.logFile));

    // …and it runs. loadAndStart is the whole sequence the button drives, so a
    // module that comes up here is one the editor can hot-swap.
    {
        HorizonWorld world;
        HE::GameLogicLoader loader;
        REQUIRE(loader.loadAndStart(out.artifact, world, nullptr));
        CHECK(loader.isLoaded());
        loader.logic()->onUpdate(world, 1.0f / 60.0f);
        loader.unload(world);
        CHECK(!loader.isLoaded());
    }

    // A second build over the same cache, which is what pressing the button
    // twice in a session is. It must land on the same artifact, not a second one.
    const HE::hccg::BuildOutcome again = HE::hccg::buildDylib(spec);
    CHECK(again.ok);
    CHECK(again.artifact == out.artifact);

    he_test::removeAllQuiet(root);
}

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

    std::string lastError;
    const HE::hccg::BuildOutcome out = HE::hccg::buildDylib(spec,
        [&lastError](const std::string& line) { if (line.find("rror") != std::string::npos) lastError = line; });
    INFO("build message: " << out.message << "  |  last error line: " << lastError);
    REQUIRE(out.ok);

    {
        HorizonWorld world;
        HE::GameLogicLoader loader;
        REQUIRE(loader.loadAndStart(out.artifact, world, nullptr));
        auto hero = HorizonCode::compiledClasses().create("Hero.hasset");
        REQUIRE(hero);
        CHECK(std::string(hero->baseClassKey()) == "PlayerCharacter");
        hero.reset();   // before the library goes
        loader.unload(world);
        CHECK_FALSE(HorizonCode::compiledClasses().create("Hero.hasset"));
    }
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
    REQUIRE(writeNativeClass(root.string(), "Me", "PlayerController"));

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

    HorizonWorld world;
    HE::GameLogicLoader loader;
    REQUIRE(loader.loadAndStart(out.artifact, world, nullptr));
    CHECK(HorizonCode::compiledClasses().create("__game_instance__"));
    CHECK(HorizonCode::compiledClasses().create(levelScriptKeyForUuid(sceneUuidForPath("StartupScene.hescene"))));
    CHECK(HorizonCode::compiledClasses().create("UI/Hud.hasset"));
    CHECK(HorizonCode::compiledClasses().create("Me.hasset"));
    loader.unload(world);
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
