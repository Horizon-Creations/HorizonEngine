#include "doctest.h"
#include <Application/GameLogicLoader.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <HorizonCode/HorizonCodeCompiled.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <filesystem>

// HE_TEST_GAMELOGIC_LIB is defined by the test CMakeLists as the full path to
// the test_gamelogic fixture library (tests/fixtures/test_gamelogic.cpp): a
// game library of native classes, linked against the engine like a game's.
#ifndef HE_TEST_GAMELOGIC_LIB
#  define HE_TEST_GAMELOGIC_LIB ""
#endif

TEST_CASE("GameLogicLoader: a game library's native classes come and go with it")
{
    const std::filesystem::path libPath = HE_TEST_GAMELOGIC_LIB;
    REQUIRE(!libPath.empty());
    REQUIRE(std::filesystem::exists(libPath));

    HE::GameLogicLoader loader;
    CHECK(!loader.isLoaded());
    CHECK_FALSE(HorizonCode::compiledClasses().create("Mover.hasset"));

    REQUIRE(loader.load(libPath));
    CHECK(loader.isLoaded());
    {
        // The Game Instance's onBeginPlay calls one Engine:: function of each
        // area the removed C ABI served; without a host they answer neutrally.
        auto game = HorizonCode::compiledClasses().create("__game_instance__");
        REQUIRE(game);
        CHECK(std::string(game->baseClassKey()) == "GameInstance");
        game->onBeginPlay();

        auto mover = HorizonCode::compiledClasses().create("Mover.hasset");
        REQUIRE(mover);
        CHECK(std::string(mover->baseClassKey()) == "Entity");
    }   // before the library goes
    loader.unload();
    CHECK(!loader.isLoaded());
    CHECK_FALSE(HorizonCode::compiledClasses().create("Mover.hasset"));
}

TEST_CASE("GameLogicLoader: OnRep_ and remote calls reach a native class")
{
    const std::filesystem::path libPath = HE_TEST_GAMELOGIC_LIB;
    REQUIRE(std::filesystem::exists(libPath));

    HE::GameLogicLoader loader;
    REQUIRE(loader.load(libPath));
    {
        using HorizonCode::Value;
        auto mover = HorizonCode::compiledClasses().create("Mover.hasset");
        REQUIRE(mover);
        // NetEvents::dispatchRep and dispatchRpc call exactly this.
        CHECK(mover->callFunction("OnRep_Health", false, { Value::ofInt(3) }, nullptr));
        CHECK(mover->callFunction("LastRep", false, {}, nullptr));
        CHECK(mover->callFunction("Open", false, { Value::ofString("north") }, nullptr));
        CHECK_FALSE(mover->callFunction("Open", false, { Value::ofString("south") }, nullptr));
        CHECK_FALSE(mover->callFunction("Nope", false, {}, nullptr));
    }
    loader.unload();
}

TEST_CASE("GameLogicLoader: reload works and unique hot-copies do not collide")
{
    const std::filesystem::path libPath = HE_TEST_GAMELOGIC_LIB;
    REQUIRE(std::filesystem::exists(libPath));

    HE::GameLogicLoader loader;
    REQUIRE(loader.load(libPath));
    REQUIRE(loader.reload(libPath));
    REQUIRE(loader.isLoaded());
    CHECK(HorizonCode::compiledClasses().create("Mover.hasset"));

    // A failed reload still unloaded the old image: its code is what was replaced.
    CHECK_FALSE(loader.reload("/nonexistent/NoSuchGameLogic.dylib"));
    CHECK_FALSE(loader.isLoaded());
    CHECK_FALSE(HorizonCode::compiledClasses().create("Mover.hasset"));
}

TEST_CASE("GameLogicLoader: a reload with live instances swaps their objects to the new library")
{
    const std::filesystem::path libPath = HE_TEST_GAMELOGIC_LIB;
    REQUIRE(std::filesystem::exists(libPath));

    using namespace HorizonCode;
    HE::GameLogicLoader loader;   // outlives the runtime: its objects go first
    REQUIRE(loader.load(libPath));
    Runtime rt;
    const InstanceId gi = rt.setGameInstanceCompiled(compiledClasses().create("__game_instance__"));
    REQUIRE(gi != 0);
    const InstanceId mover = rt.addCompiled(compiledClasses().create("Mover.hasset"), {}, { "Mover.hasset", "Entity" });
    REQUIRE(mover != 0);
    REQUIRE(rt.compiledOf(mover)->callFunction("OnRep_Health", false, { Value::ofInt(3) }, nullptr));
    CHECK(rt.compiledOf(mover)->callFunction("LastRep", false, {}, nullptr));   // the old object's state

    // What EditorApplication::reloadGameLogic calls.
    REQUIRE(loader.reload(libPath, &rt));
    // Same ids; each object still has a row in the new library's table. Compared
    // as text: Debug builds do not pool equal string literals.
    for (const InstanceId id : { gi, mover })
    {
        REQUIRE(rt.alive(id));
        CompiledInstance* ci = rt.compiledOf(id);
        REQUIRE(ci);
        const CompiledClassEntry* row = compiledClasses().find(ci->classKey());
        REQUIRE(row);
        CHECK(std::string(ci->classKey()) == row->key);
    }
    CHECK(rt.gameInstance() == gi);
    CHECK_FALSE(rt.compiledOf(mover)->callFunction("LastRep", false, {}, nullptr));   // a fresh object
    CHECK(rt.compiledOf(mover)->callFunction("Open", false, { Value::ofString("north") }, nullptr));
    rt.fireTick(mover, 0.016f);
    rt.fireFixedTickAll(1.0f / 60.0f);

    // A failed reload: the old objects are gone with their library, the instances
    // stay (bare), and the events after it reach nothing that was unmapped.
    CHECK_FALSE(loader.reload("/nonexistent/NoSuchGameLogic.dylib", &rt));
    CHECK(rt.alive(mover));
    CHECK(rt.compiledOf(mover) == nullptr);
    CHECK(rt.compiledOf(gi) == nullptr);
    rt.fireTick(mover, 0.016f);
    rt.fireFixedTickAll(1.0f / 60.0f);
    rt.fireOnShutdown(gi);
}

TEST_CASE("GameLogicLoader: missing file and double-load are rejected")
{
    HE::GameLogicLoader loader;
    CHECK(!loader.load("/nonexistent/NoSuchGameLogic.dylib"));
    CHECK(!loader.isLoaded());

    const std::filesystem::path libPath = HE_TEST_GAMELOGIC_LIB;
    REQUIRE(loader.load(libPath));
    CHECK(!loader.load(libPath));   // second load while loaded → rejected
    loader.unload();
}
