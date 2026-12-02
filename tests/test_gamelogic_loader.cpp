#include "doctest.h"
#include <Application/GameLogicLoader.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <HorizonCode/HorizonCodeCompiled.h>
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
