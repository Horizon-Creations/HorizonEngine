#include "doctest.h"
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/AntiCheat/AntiCheatHost.h>   // OnCheatDetected + Engine.Net.AntiCheat
#include <HorizonScene/AntiCheat/AntiCheatEvents.h>
#include <Types/TypeRegistry.h>
#include <Diagnostics/HardwareInfo.h>
#include <memory>
#include <cstdint>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
// The host services a text script cannot reach on its own: what they are
// pointers TO, and what a spawn from Lua has to arrive carrying.
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/EntityHost.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/SplineComponent.h>      // the water group's lake outline
#include <HorizonScene/Components/TerrainComponent.h>     // … and the landscape it lies on
#include <cmath>
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Diagnostics/Log.h>   // addSink — the error-report tests read what reached the log
#include <filesystem>   // the save-backed container round trips need a sandbox root
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <system_error>

// ─── Helpers ──────────────────────────────────────────────────────────────────

// Script that reads its own position and stores it in self.x/y/z
static const char* kPositionReader = R"lua(
local M = {}
function M.onBeginPlay(self)
    local _v = Engine.World.Transform.position(self.entity); local x, y, z = _v.x, _v.y, _v.z
    self.x = x
    self.y = y
    self.z = z
end
return M
)lua";

// Script that moves the entity by (1,0,0) per onStart
static const char* kMover = R"lua(
local M = {}
function M.onBeginPlay(self)
    local _v = Engine.World.Transform.position(self.entity); local x, y, z = _v.x, _v.y, _v.z
    Engine.World.Transform.setPosition(self.entity, Engine.Vec3(x + 1, y, z))
end
return M
)lua";

// Script that accumulates dt into self.total each update
static const char* kDtAccum = R"lua(
local M = {}
function M.onBeginPlay(self)
    self.total = 0.0
end
function M.onTick(self, dt)
    self.total = self.total + dt
    Engine.World.Transform.setPosition(self.entity, Engine.Vec3(self.total, 0, 0))
end
return M
)lua";

// Script that spawns a child entity and records its id
static const char* kSpawner = R"lua(
local M = {}
function M.onBeginPlay(self)
    self.childId = Engine.World.Entity.spawn(self.entity, "SpawnedChild").id
end
return M
)lua";

// Script that reads entity name
static const char* kNameReader = R"lua(
local M = {}
function M.onBeginPlay(self)
    self.readName = Engine.World.Entity.name(self.entity)
    if getmetatable(self.entity) == Engine.Entity then _G._heNameViaHandle = self.entity:name() end
end
return M
)lua";

// ─── Basic construction ───────────────────────────────────────────────────────

TEST_CASE("ScriptContext: constructs with a world")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    CHECK(ctx.loadedScriptCount() == 0);
    CHECK(ctx.instanceCount() == 0);
}

TEST_CASE("ScriptContext: loadScript delegates to engine")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    CHECK(ctx.loadScript("mover", kMover));
    CHECK(ctx.isScriptLoaded("mover"));
    CHECK(ctx.loadedScriptCount() == 1);
}

// ─── Entity binding ───────────────────────────────────────────────────────────

TEST_CASE("ScriptContext: createInstance stores the entity in self (an Engine.Entity)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    // Use a simple script that reads self.entity back via Engine.World.Entity.name
    ctx.loadScript("nr", kNameReader);
    auto entity = world.createEntity("TestEntity");
    auto id = ctx.createInstance("nr", entity);
    CHECK(id != ScriptEngine::kInvalidInstance);
    CHECK(ctx.callOnStart(id)); // onBeginPlay reads name via Engine.World.Entity.name(self.entity)
    CHECK(ctx.lastError().empty());
    // self.entity is the handle object, with its methods (kNameReader).
    CHECK(ctx.engine().getGlobalString("_heNameViaHandle") == "TestEntity");
}

// ─── Transform read/write ─────────────────────────────────────────────────────

TEST_CASE("ScriptContext: getPosition reads entity transform")
{
    HorizonWorld world;
    ScriptContext ctx(world);

    auto entity = world.createEntity("MovingEntity");
    TransformComponent tc;
    tc.position = {5.0f, 3.0f, 1.0f};
    world.registry().emplace<TransformComponent>(entity, tc);

    ctx.loadScript("reader", kPositionReader);
    auto id = ctx.createInstance("reader", entity);
    CHECK(ctx.callOnStart(id));
    CHECK(ctx.lastError().empty());

    // The script stored read values into self — verify no error = values were read
    // Additional verification via engine->exec:
    // Use the engine's exec to check what getPosition returns for the entity
    auto& engine = ctx.engine();
    std::string code = "function checkPos(eid)"
                       "  local _v = Engine.World.Transform.position(eid); local x, y, z = _v.x, _v.y, _v.z"
                       "  _G._px = x; _G._py = y; _G._pz = z"
                       " end";
    CHECK(engine.exec(code));
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    engine.exec("checkPos(" + std::to_string(eId) + ")");
    CHECK(engine.getGlobalNumber("_px") == doctest::Approx(5.0));
    CHECK(engine.getGlobalNumber("_py") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_pz") == doctest::Approx(1.0));
}

TEST_CASE("ScriptContext: registry-driven Engine.Core.Math (Lua)")
{
    // The Math library reaches Lua through the HE::impl registry (no per-function
    // C shim) — proves the registry drives the Lua frontend.
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "_G._c = Engine.Core.Math.clamp(5, 0, 3)\n"
        "_G._l = Engine.Core.Math.lerp(0, 10, 0.5)\n"
        "_G._m = Engine.Core.Math.max(2, 9)\n"
        "_G._s = Engine.Core.Math.sqrt(16)\n"
        "_G._d = Engine.Core.Math.distance(0, 0, 3, 4)\n"));   // vec2 spread: (0,0)-(3,4)=5
    CHECK(engine.getGlobalNumber("_c") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_l") == doctest::Approx(5.0));
    CHECK(engine.getGlobalNumber("_m") == doctest::Approx(9.0));
    CHECK(engine.getGlobalNumber("_s") == doctest::Approx(4.0));
    CHECK(engine.getGlobalNumber("_d") == doctest::Approx(5.0));
}

TEST_CASE("ScriptContext: Engine.Settings reaches the player's settings store (Lua)")
{
    // A graphics menu written in Lua: pick a level, nudge one value, read both
    // back; the controls and the display struct (a table) on the way.
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
    HE::ProjectGraphics seen;
    HE::impl::settings::Host host;
    host.applyQuality = [&](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings&) { seen = g; };
    host.displayModes = [] { return std::vector<HE::impl::settings::DisplayMode>{ { 1920, 1080, 60.0f } }; };
    HE::impl::settings::install(std::move(host));

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local G, D, C = Engine.Settings.Graphics, Engine.Settings.Display, Engine.Settings.Controls\n"
        "_G._ok  = G.setLevel(G.QualitySetting.Overall, G.QualityLevel.High) and 1 or 0\n"
        "_G._ok2 = G.setValue(G.QualityField.textureQuality, 0) and 1 or 0\n"
        "_G._tex = G.value(G.QualityField.textureQuality)\n"
        "_G._is_custom = (G.level(G.QualitySetting.Overall) == G.QualityLevel.Custom) and 1 or 0\n"
        "_G._texLow = (G.level(G.QualitySetting.Textures) == G.QualityLevel.Low) and 1 or 0\n"
        "_G._vfx = G.setLevel(G.QualitySetting.VFX, G.QualityLevel.Medium) and 1 or 0\n"
        "_G._density = G.value(G.QualityField.particleDensity)\n"
        "C.setStickDeadzone(0.3)\n"
        "_G._dz = C.stickDeadzone()\n"
        "D.setWindowMode(D.WindowMode.Fullscreen)\n"
        "D.setResolution({ width = 1920, height = 1080, refreshRate = 60 })\n"
        "_G._w = D.resolution().width\n"
        "_G._n = #D.availableResolutions()\n"));
    CHECK(engine.getGlobalNumber("_ok") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_ok2") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_tex") == doctest::Approx(0.0));
    CHECK(engine.getGlobalNumber("_is_custom") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_texLow") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_dz") == doctest::Approx(0.3));
    CHECK(engine.getGlobalNumber("_w") == doctest::Approx(1920.0));
    CHECK(engine.getGlobalNumber("_n") == doctest::Approx(1.0));
    CHECK(seen.textureQuality == 0);
    CHECK(seen.ssrEnabled);   // the rest is High's
    CHECK(engine.getGlobalNumber("_vfx") == doctest::Approx(1.0));       // backlog C item 25
    CHECK(engine.getGlobalNumber("_density") == doctest::Approx(0.5));
    CHECK(seen.particleDensity == doctest::Approx(0.5f));
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
}

TEST_CASE("ScriptContext: Engine.Settings.Audio lists the buses and moves their volumes (Lua)")
{
    // The sound page of a settings menu: one slider per name in buses(), Master first.
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
    std::map<std::string, float> applied;
    HE::impl::settings::Host host;
    host.buses       = [] { return std::vector<std::string>{ "Music", "SFX" }; };
    host.applyVolume = [&](const std::string& bus, std::optional<float> v) { applied[bus] = v.value_or(-1.0f); };
    HE::impl::settings::install(std::move(host));

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local A = Engine.Settings.Audio\n"
        "_G._list   = table.concat(A.buses(), ',')\n"
        "_G._before = A.volume('Music')\n"
        "A.setVolume('Music', 0.25)\n"
        "A.setVolume('Master', 5)\n"        // clamped to the slider's end
        "A.setVolume('Nope', 0.5)\n"        // not a bus of the project: ignored
        "_G._music  = A.volume('Music')\n"
        "_G._master = A.volume('Master')\n"
        "_G._sfx    = A.volume('SFX')\n"));
    CHECK(engine.getGlobalString("_list") == "Master,Music,SFX");
    CHECK(engine.getGlobalNumber("_before") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_music")  == doctest::Approx(0.25));
    CHECK(engine.getGlobalNumber("_master") == doctest::Approx(2.0));
    CHECK(engine.getGlobalNumber("_sfx")    == doctest::Approx(1.0));
    CHECK(applied == std::map<std::string, float>{ { "Master", 2.0f }, { "Music", 0.25f } });
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
}

TEST_CASE("ScriptContext: bitwise — Lua 5.4's native operators AND the registry rows (Lua)")
{
    // Two halves of one audit. First: the embedded Lua is 5.4 (not 5.1/5.2),
    // so `& | ~ << >>` are language features and no bit32 bridge is needed —
    // if the vendored Lua ever went back to 5.2, this exec fails to PARSE.
    // Second: the same six operations the HorizonCode nodes use reach Lua as
    // Engine.Core.Math.* through the registry, Int-typed, so a script can share
    // flag constants with a graph and get bit-identical answers. Values are
    // read back as numbers: Lua's 64-bit integers cross lua_pushinteger /
    // lua_tointeger exactly, nothing rounds through a float on the way.
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "_G._nAnd = 0x5A5A5A5A & 0x0FF00FF0\n"
        "_G._nOr  = 0x12340000 | 0x5678\n"
        "_G._nXor = 6 ~ 3\n"
        "_G._nNot = ~0\n"
        "_G._nShl = 1 << 4\n"
        "_G._nShr = 256 >> 4\n"));
    CHECK(engine.getGlobalNumber("_nAnd") == 173017680.0);
    CHECK(engine.getGlobalNumber("_nOr")  == 305419896.0);
    CHECK(engine.getGlobalNumber("_nXor") == 5.0);
    CHECK(engine.getGlobalNumber("_nNot") == -1.0);
    CHECK(engine.getGlobalNumber("_nShl") == 16.0);
    CHECK(engine.getGlobalNumber("_nShr") == 16.0);

    REQUIRE(engine.exec(
        "_G._rAnd = Engine.Core.Math.bitAnd(0x5A5A5A5A, 0x0FF00FF0)\n"
        "_G._rOr  = Engine.Core.Math.bitOr(0x12340000, 0x5678)\n"
        "_G._rXor = Engine.Core.Math.bitXor(-1, 0x0F)\n"
        "_G._rNot = Engine.Core.Math.bitNot(5)\n"
        "_G._rShl = Engine.Core.Math.shiftLeft(3, 4)\n"
        "_G._rShr = Engine.Core.Math.shiftRight(-8, 1)\n"      // arithmetic on the engine's 32-bit Int
        "_G._rBig = Engine.Core.Math.shiftRight(-1, 40)\n"));  // the guarded count, -1 not garbage
    CHECK(engine.getGlobalNumber("_rAnd") == 173017680.0);   // bit-exact above 2^24
    CHECK(engine.getGlobalNumber("_rOr")  == 305419896.0);
    CHECK(engine.getGlobalNumber("_rXor") == -16.0);
    CHECK(engine.getGlobalNumber("_rNot") == -6.0);
    CHECK(engine.getGlobalNumber("_rShl") == 48.0);
    CHECK(engine.getGlobalNumber("_rShr") == -4.0);
    CHECK(engine.getGlobalNumber("_rBig") == -1.0);
}

TEST_CASE("ScriptContext: registry-driven Engine.Core.Random (Lua)")
{
    // The Random group reaches Lua through the same registry-driven dispatcher.
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "Engine.Core.Random.setSeed(99)\n"
        "_G._rr = Engine.Core.Random.range(3, 3)\n"       // degenerate → 3
        "_G._ri = Engine.Core.Random.rangeInt(4, 4)\n"    // degenerate → 4
        "_G._ct = Engine.Core.Random.chance(1.0) and 1 or 0\n"
        "_G._cf = Engine.Core.Random.chance(0.0) and 1 or 0\n"
        "_G._v  = Engine.Core.Random.value()\n"));
    CHECK(engine.getGlobalNumber("_rr") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_ri") == doctest::Approx(4.0));
    CHECK(engine.getGlobalNumber("_ct") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_cf") == doctest::Approx(0.0));
    const double v = engine.getGlobalNumber("_v");
    CHECK(v >= 0.0);
    CHECK(v < 1.0);
}

TEST_CASE("ScriptContext: registry-driven Engine.Core.Time and Engine.Input (Lua)")
{
    // Push a frame's timing + input snapshot, then read it back through Lua.
    HE::impl::time::reset();
    HE::impl::time::advance(0.5f);
    HE::impl::input::setKeysDown({ "Space" });
    HE::impl::input::setMouse({ 7.0f, 8.0f }, { 0.0f, 0.0f }, (1u << 1), { 0.0f, 0.0f }); // right button

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "_G._dt = Engine.Core.Time.deltaTime()\n"
        "_G._sp = Engine.Input.Keyboard.isDown(Engine.Input.Key.Space) and 1 or 0\n"
        "_G._rb = Engine.Input.Mouse.isDown(Engine.Input.MouseButton.Right) and 1 or 0\n"
        "local m = Engine.Input.Mouse.position()\n"           // one Engine.Vec2 (backlog B)
        "_G._mx, _G._my = m.x, m[2]\n"));
    CHECK(engine.getGlobalNumber("_dt") == doctest::Approx(0.5));
    CHECK(engine.getGlobalNumber("_sp") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_rb") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_mx") == doctest::Approx(7.0));
    CHECK(engine.getGlobalNumber("_my") == doctest::Approx(8.0));
    HE::impl::input::clear();
}

TEST_CASE("ScriptContext: Engine.Core.Time.setTimeScale drives the game clock (Lua)")
{
    // The registry-driven binding is the whole point: nothing was hand-written
    // for these three, so this is what proves a new Time row reaches scripts.
    HE::impl::time::reset();

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();

    REQUIRE(engine.exec("Engine.Core.Time.setTimeScale(0.25)\n"
                        "_G._s = Engine.Core.Time.timeScale()\n"));
    CHECK(engine.getGlobalNumber("_s") == doctest::Approx(0.25));

    HE::impl::time::advance(0.4f);
    REQUIRE(engine.exec("_G._dt = Engine.Core.Time.deltaTime()\n"
                        "_G._raw = Engine.Core.Time.unscaledDeltaTime()\n"));
    CHECK(engine.getGlobalNumber("_dt")  == doctest::Approx(0.1));  // slow motion
    CHECK(engine.getGlobalNumber("_raw") == doctest::Approx(0.4));  // real frame

    // The clamp lives in C++, so a script cannot fast-forward past the cap.
    REQUIRE(engine.exec("Engine.Core.Time.setTimeScale(99)\n"
                        "_G._s = Engine.Core.Time.timeScale()\n"));
    CHECK(engine.getGlobalNumber("_s") == doctest::Approx(HE::impl::time::kMaxTimeScale));

    HE::impl::time::reset();
}

TEST_CASE("ScriptContext: setPosition modifies entity transform")
{
    HorizonWorld world;
    ScriptContext ctx(world);

    auto entity = world.createEntity("Player");
    TransformComponent tc;
    tc.position = {0.0f, 0.0f, 0.0f};
    world.registry().emplace<TransformComponent>(entity, tc);

    ctx.loadScript("mover", kMover);
    auto id = ctx.createInstance("mover", entity);
    CHECK(ctx.callOnStart(id)); // onStart: setPosition(entity, 0+1, 0, 0)

    const auto& transform = world.registry().get<TransformComponent>(entity);
    CHECK(transform.position.x == doctest::Approx(1.0f));
    CHECK(transform.position.y == doctest::Approx(0.0f));
    CHECK(transform.position.z == doctest::Approx(0.0f));
}

TEST_CASE("ScriptContext: onUpdate accumulates position via dt")
{
    HorizonWorld world;
    ScriptContext ctx(world);

    auto entity = world.createEntity("Accum");
    world.registry().emplace<TransformComponent>(entity);

    ctx.loadScript("accum", kDtAccum);
    auto id = ctx.createInstance("accum", entity);
    CHECK(ctx.callOnStart(id));
    CHECK(ctx.callOnUpdate(id, 0.1f));
    CHECK(ctx.callOnUpdate(id, 0.1f));
    CHECK(ctx.callOnUpdate(id, 0.1f));

    const auto& t = world.registry().get<TransformComponent>(entity);
    CHECK(t.position.x == doctest::Approx(0.3f).epsilon(0.001f));
}

TEST_CASE("ScriptContext: setRotation and getRotation round-trip")
{
    HorizonWorld world;
    ScriptContext ctx(world);

    auto entity = world.createEntity("Rotator");
    world.registry().emplace<TransformComponent>(entity);

    auto& engine = ctx.engine();
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    // Set rotation via Lua, then read it back
    engine.exec("Engine.World.Transform.setRotation(" + std::to_string(eId) + ", Engine.Vec3(45, 90, 180))");
    engine.exec("local _v = Engine.World.Transform.rotation(" + std::to_string(eId) + "); _rx, _ry, _rz = _v.x, _v.y, _v.z");

    CHECK(engine.getGlobalNumber("_rx") == doctest::Approx(45.0));
    CHECK(engine.getGlobalNumber("_ry") == doctest::Approx(90.0));
    CHECK(engine.getGlobalNumber("_rz") == doctest::Approx(180.0));

    const auto& t = world.registry().get<TransformComponent>(entity);
    CHECK(t.rotation.x == doctest::Approx(45.0f));
    CHECK(t.rotation.y == doctest::Approx(90.0f));
    CHECK(t.rotation.z == doctest::Approx(180.0f));
}

TEST_CASE("ScriptContext: setScale and getScale round-trip")
{
    HorizonWorld world;
    ScriptContext ctx(world);

    auto entity = world.createEntity("Scaler");
    world.registry().emplace<TransformComponent>(entity);

    auto& engine = ctx.engine();
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    engine.exec("Engine.World.Transform.setScale(" + std::to_string(eId) + ", Engine.Vec3(2, 3, 4))");
    engine.exec("local _v = Engine.World.Transform.scale(" + std::to_string(eId) + "); _sx, _sy, _sz = _v.x, _v.y, _v.z");

    CHECK(engine.getGlobalNumber("_sx") == doctest::Approx(2.0));
    CHECK(engine.getGlobalNumber("_sy") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_sz") == doctest::Approx(4.0));
}

// ─── Spawn / destroy ──────────────────────────────────────────────────────────

TEST_CASE("ScriptContext: spawn creates a new entity")
{
    HorizonWorld world;
    size_t before = 0;
    {
        auto view = world.registry().view<NameComponent>();
        before = std::distance(view.begin(), view.end());
    }

    ScriptContext ctx(world);
    auto entity = world.createEntity("Spawner");
    ctx.loadScript("spawner", kSpawner);
    auto id = ctx.createInstance("spawner", entity);
    CHECK(ctx.callOnStart(id)); // spawns "SpawnedChild"

    auto view = world.registry().view<NameComponent>();
    size_t after = std::distance(view.begin(), view.end());
    CHECK(after > before); // at least one new entity was created
}

TEST_CASE("ScriptContext: destroy removes entity from world")
{
    HorizonWorld world;
    auto entity = world.createEntity("ToDestroy");
    CHECK(world.registry().valid(entity));

    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    engine.exec("Engine.World.Entity.destroy(" + std::to_string(eId) + ")");

    CHECK(!world.registry().valid(entity));
}

// ─── getName ─────────────────────────────────────────────────────────────────

TEST_CASE("ScriptContext: getName returns entity name")
{
    HorizonWorld world;
    auto entity = world.createEntity("Protagonist");

    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    engine.exec("_nm = Engine.World.Entity.name(" + std::to_string(eId) + ")");
    CHECK(engine.getGlobalString("_nm") == "Protagonist");
}

// ─── Multiple contexts ────────────────────────────────────────────────────────

TEST_CASE("ScriptContext: invalid entity operations are safe (no crash)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    // 99999 is almost certainly not a valid entity
    engine.exec("Engine.World.Transform.setPosition(99999, Engine.Vec3(1, 2, 3))");
    engine.exec("Engine.World.Entity.destroy(99999)");
    engine.exec("_n = Engine.World.Entity.name(99999)");
    CHECK(engine.getGlobalString("_n") == ""); // safe default
}

// ─── Handler argument shapes (backlog C item 28) ───────────────────────────────
// What steps 7a..backlog C changed silently for Lua handlers, in one place: each
// event's arguments as the hosts build them (typed Values through callRpc), and
// the shape the handler sees. The module docs list them ("Lua/Python handler
// arguments" in Input/UI/World/Physics/Core.md).
static const char* kShapes = R"lua(
local M = {}
local function is(o, cls) return type(o) == 'table' and getmetatable(o) == cls end
function M.onInputPressed(self, player, action)  _G._in = (is(player, Engine.Player) and action == 'Jump') and 1 or 0 end
function M.onInputAxis2D(self, player, action, x, y) _G._ax = (is(player, Engine.Player) and x == 0.5 and y == 0.25) and 1 or 0 end
function M.onCollisionEnter(self, other, contact)
  _G._col = (is(other, Engine.Entity) and other.id == 7 and type(contact) == 'table' and contact.impulse == 3) and 1 or 0
end
function M.onEnterWater(self, entity, speed, position)
  _G._wat = (is(entity, Engine.Entity) and is(position, Engine.Vec3) and position.y == 2 and position[2] == 2) and 1 or 0
end
function M.onDragMoved(self, element, at) _G._drag = (is(element, Engine.WidgetElement) and is(at, Engine.Vec2) and at.x == 4) and 1 or 0 end
function M.onClipFinished(self, widget, clip) _G._clip = (is(widget, Engine.Widget) and clip == 'Intro') and 1 or 0 end
function M.onTimer(self, timer) _G._tim = (is(timer, Engine.Timer) and timer == Engine.Timer.new(9)) and 1 or 0 end
return M
)lua";

TEST_CASE("ScriptContext: the handler argument shapes of steps 7a..backlog C (Lua)")
{
    using HorizonCode::Value;
    auto typed = [](Value v, const char* tn) { v.typeName = tn; return v; };
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("shapes", kShapes));
    const auto id = ctx.createInstance("shapes", world.createEntity("Ears"));
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const Value player = typed(Value::ofRef(1), "handle:Player");
    Value contact = HE::TypeRegistry::instance().makeDefaultValue(HE::kPhysicsContactStruct);
    REQUIRE(contact.items.size() == 4);
    contact.items[3] = Value::ofFloat(3.0f);
    CHECK(ctx.callRpc(id, "onInputPressed", { player, Value::ofString("Jump") }));
    CHECK(ctx.callRpc(id, "onInputAxis2D", { player, Value::ofString("Look"), Value::ofFloat(0.5f), Value::ofFloat(0.25f) }));
    CHECK(ctx.callRpc(id, "onCollisionEnter", { typed(Value::ofInt(7), "handle:Entity"), contact }));
    CHECK(ctx.callRpc(id, "onEnterWater", { typed(Value::ofInt(7), "handle:Entity"), Value::ofFloat(1.0f),
                                            Value::ofVec3({ 1.0f, 2.0f, 3.0f }) }));
    CHECK(ctx.callRpc(id, "onDragMoved", { typed(Value::ofInt(5), "handle:WidgetElement"), Value::ofVec2({ 4.0f, 0.0f }) }));
    CHECK(ctx.callRpc(id, "onClipFinished", { typed(Value::ofRef(3), "handle:Widget"), Value::ofString("Intro") }));
    CHECK(ctx.callRpc(id, "onTimer", { HorizonCode::timerValue(9) }));
    INFO("lua said: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    auto& e = ctx.engine();
    for (const char* g : { "_in", "_ax", "_col", "_wat", "_drag", "_clip", "_tim" })
    {
        INFO("handler " << g);
        CHECK(e.getGlobalNumber(g) == 1.0);
    }
}

// ─── Material parameters from scripts ──────────────────────────────────────────

TEST_CASE("ScriptContext: Engine.Rendering.Material.setParam drives the entity's material")
{
    // A node-graph material with two exposed params, referenced by an entity.
    ContentManager cm;
    MaterialAsset mat;
    mat.type = HE::AssetType::Material; mat.name = "scripted";
    mat.graphParamNames = { "K", "Tint" };
    mat.shaderParamData = { 0,0,0,0,  0,0,0,0 };
    const HE::UUID matId = cm.registerMaterial(std::move(mat));

    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&cm); // enable Engine.Rendering.Material.setParam / param

    auto entity = world.createEntity("Painted");
    world.registry().emplace<MaterialComponent>(entity, MaterialComponent{ matId });

    // onStart sets the scalar 'K'; onUpdate writes the vec4 'Tint' (module-table
    // style, matching the other binding tests — self.entity is injected).
    const char* kPainter = R"lua(
local M = {}
function M.onBeginPlay(self) Engine.Rendering.Material.setParam(self.entity, 'K', 0.7) end
function M.onTick(self, dt) self.entity:material():setParam('Tint', 0.1, 0.9, 0.2, 1.0) end
return M
)lua";
    REQUIRE(ctx.loadScript("painter", kPainter));
    auto id = ctx.createInstance("painter", entity);
    REQUIRE(id != ScriptEngine::kInvalidInstance);

    CHECK(ctx.callOnStart(id));
    CHECK(cm.getMaterial(matId)->shaderParamData[0] == doctest::Approx(0.7f)); // 'K' slot 0

    CHECK(ctx.callOnUpdate(id, 0.016f));
    float tint[4] = { 0, 0, 0, 0 };
    REQUIRE(cm.getMaterialParam(matId, "Tint", tint));
    CHECK(tint[1] == doctest::Approx(0.9f)); // 'Tint' green
    CHECK(tint[3] == doctest::Approx(1.0f));

    // Material.param round-trips back into the script.
    auto& engine = ctx.engine();
    auto eId = static_cast<int64_t>(static_cast<uint32_t>(entity));
    engine.exec("_k = ({Engine.Rendering.Material.param(" + std::to_string(eId) + ", 'K')})[1]");
    CHECK(engine.getGlobalNumber("_k") == doctest::Approx(0.7));

    // Backlog C item 24: the short forms. Three numbers (the rest 0) and a table.
    REQUIRE(engine.exec("Engine.Rendering.Material.setParam(" + std::to_string(eId) + ", 'Tint', 0.3, 0.4, 0.5)"));
    REQUIRE(cm.getMaterialParam(matId, "Tint", tint));
    CHECK(tint[0] == doctest::Approx(0.3f));
    CHECK(tint[2] == doctest::Approx(0.5f));
    CHECK(tint[3] == doctest::Approx(0.0f));
    REQUIRE(engine.exec("Engine.Entity.new(" + std::to_string(eId) + "):material():setParam('Tint', { r = 0.6, a = 1 })"));
    REQUIRE(cm.getMaterialParam(matId, "Tint", tint));
    CHECK(tint[0] == doctest::Approx(0.6f));
    CHECK(tint[1] == doctest::Approx(0.0f));
    CHECK(tint[3] == doctest::Approx(1.0f));
}

TEST_CASE("ScriptContext: Material.setParam is safe without a ContentManager")
{
    HorizonWorld world;
    ScriptContext ctx(world); // no setContentManager → calls must no-op, not crash
    auto& engine = ctx.engine();
    engine.exec("_ok = Engine.Rendering.Material.setParam(1, 'K', 0.5, 0, 0, 0) and 1 or 0");
    CHECK(engine.getGlobalNumber("_ok") == doctest::Approx(0.0)); // false, no crash
}

TEST_CASE("ScriptContext: Engine.Scripting.HorizonCode enums constants + structs constructors (Lua)")
{
    // User-defined types bootstrap from the TypeRegistry at context creation:
    // enum entries become plain int constants, struct constructors return the
    // boundary-table form (named fields + __type) seeded with the defaults.
    auto& reg = HE::TypeRegistry::instance();
    HE::EnumDef weapon;
    weapon.name = "Weapon"; weapon.assetPath = "Content/T/Weapon.hasset";
    weapon.entries = { { "Sword", 0 }, { "Bow", 7 } };
    reg.registerEnum(weapon);
    HE::StructDef stats;
    stats.name = "PlayerStats"; stats.assetPath = "Content/T/PlayerStats.hasset";
    {
        HE::StructField hp; hp.name = "hp"; hp.type = HorizonCode::PinType::Float;
        hp.defaultValue = HorizonCode::Value::ofFloat(100.0f);
        HE::StructField w; w.name = "weapon"; w.type = HorizonCode::PinType::Enum;
        w.typeName = weapon.assetPath; w.defaultValue.s = "Bow";
        // An array field with AUTHORED slots — they must reach the constructor.
        HE::StructField tags; tags.name = "tags"; tags.type = HorizonCode::PinType::String;
        tags.isArray = true;
        tags.defaultValue.isArray = true;
        tags.defaultValue.type = HorizonCode::PinType::String;
        tags.defaultValue.items = { HorizonCode::Value::ofString("starter"),
                                    HorizonCode::Value::ofString("melee") };
        stats.fields = { hp, w, tags };
    }
    reg.registerStruct(stats);

    {
        HorizonWorld world;
        ScriptContext ctx(world);
        auto& engine = ctx.engine();
        REQUIRE(engine.exec(
            "local HC = Engine.Scripting.HorizonCode\n"
            "_G._bow = HC.enums.Weapon.Bow\n"
            "local s = HC.structs.PlayerStats()\n"
            "_G._hp = s.hp\n"
            "_G._w  = s.weapon\n"
            "_G._t  = s.__type == \"Content/T/PlayerStats.hasset\" and 1 or 0\n"
            // Array fields arrive with their authored slots, as a 1-based list.
            "_G._n    = #s.tags\n"
            "_G._tag1 = s.tags[1] == \"starter\" and 1 or 0\n"
            "_G._tag2 = s.tags[2] == \"melee\" and 1 or 0\n"
            // …and the list is not fixed-length: it grows like any Lua table.
            "table.insert(s.tags, \"extra\")\n"
            "_G._grown = #s.tags\n"
            // A second construction is a FRESH table (no shared default state).
            "local s2 = HC.structs.PlayerStats()\n"
            "s2.hp = 1\n"
            "_G._fresh = HC.structs.PlayerStats().hp\n"
            "_G._freshN = #HC.structs.PlayerStats().tags\n"));
        CHECK(engine.getGlobalNumber("_bow") == doctest::Approx(7.0));
        CHECK(engine.getGlobalNumber("_hp") == doctest::Approx(100.0));
        CHECK(engine.getGlobalNumber("_w") == doctest::Approx(7.0));
        CHECK(engine.getGlobalNumber("_t") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_fresh") == doctest::Approx(100.0));
        CHECK(engine.getGlobalNumber("_n") == doctest::Approx(2.0));
        CHECK(engine.getGlobalNumber("_tag1") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_tag2") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_grown") == doctest::Approx(3.0));
        CHECK(engine.getGlobalNumber("_freshN") == doctest::Approx(2.0));   // untouched by the grow
    }

    reg.removeType(weapon.assetPath);
    reg.removeType(stats.assetPath);
}

TEST_CASE("ScriptContext: Set and Map fields cross into Lua and back, in order")
{
    // Lua tables have no order of their own, so a HorizonCode map crosses as the
    // pairs PLUS a `__keys` array carrying the iteration order. This drives both
    // directions through the real boundary: the engine seeds a save field, Lua
    // reads it, rewrites it, and the engine reads what came back.
    namespace save = HE::impl::save;
    using P = HorizonCode::PinType;
    using CK = HorizonCode::ContainerKind;
    using V = HorizonCode::Value;
    auto& reg = HE::TypeRegistry::instance();
    const char* kBag = "Content/T/LuaBag.hasset";
    const auto root = std::filesystem::temp_directory_path() / "he_lua_ctr_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    save::close();

    HE::StructDef bag;
    bag.name = "LuaBag"; bag.assetPath = kBag;
    {
        HE::StructField tags; tags.name = "tags"; tags.type = P::String;
        tags.isArray = true; tags.container = CK::Set;
        tags.defaultValue.isArray = true; tags.defaultValue.container = CK::Set;
        HE::StructField ammo; ammo.name = "ammo"; ammo.type = P::Int;
        ammo.isArray = true; ammo.container = CK::Map; ammo.keyType = P::String;
        ammo.defaultValue.isArray = true; ammo.defaultValue.container = CK::Map;
        bag.fields = { tags, ammo };
    }
    reg.registerStruct(bag);

    ContentManager cm;
    {
        HE::StructDef tpl;
        HE::StructField b; b.name = "bag"; b.type = P::Struct; b.typeName = kBag;
        tpl.fields = { b };
        SaveGameTemplateAsset a;
        a.name = "LuaBagTemplate"; a.path = "mem://lua_bag_tpl";
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        save::setDefaultTemplate("mem://lua_bag_tpl");
    }
    REQUIRE(save::create("luabag", &cm));
    {
        V v = save::getStructV("bag");
        REQUIRE(v.items.size() == 2);
        v.items[0] = V::ofSet(P::String);
        v.items[0].items = { V::ofString("zeta"), V::ofString("alpha") };
        v.items[1] = V::ofMap(P::String, P::Int);
        v.items[1].keys  = { V::ofString("zeta"), V::ofString("alpha") };
        v.items[1].items = { V::ofInt(9), V::ofInt(1) };
        REQUIRE(save::setStructV("bag", v));
    }

    {
        HorizonWorld world;
        ScriptContext ctx(world);
        auto& engine = ctx.engine();
        REQUIRE(engine.exec(
            "local b = Engine.Storage.SaveGame.structValue(\"bag\")\n"
            // A set arrives as an ordered 1-based list.
            "_G._t1 = b.tags[1] == \"zeta\" and 1 or 0\n"
            "_G._t2 = b.tags[2] == \"alpha\" and 1 or 0\n"
            // A map arrives keyed, AND carries its order in __keys.
            "_G._byKey = b.ammo[\"zeta\"]\n"
            "_G._k1 = b.ammo.__keys[1] == \"zeta\" and 1 or 0\n"
            "_G._k2 = b.ammo.__keys[2] == \"alpha\" and 1 or 0\n"
            // Write back: append to both, and keep __keys in step.
            "table.insert(b.tags, \"zeta\")\n"        // a duplicate — the set drops it
            "table.insert(b.tags, \"mid\")\n"
            "b.ammo[\"omega\"] = 5\n"
            "table.insert(b.ammo.__keys, \"omega\")\n"
            "Engine.Storage.SaveGame.setStruct(\"bag\", b)\n"));
        CHECK(engine.getGlobalNumber("_t1") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_t2") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_byKey") == doctest::Approx(9.0));
        CHECK(engine.getGlobalNumber("_k1") == doctest::Approx(1.0));
        CHECK(engine.getGlobalNumber("_k2") == doctest::Approx(1.0));
    }

    const V back = save::getStructV("bag");
    REQUIRE(back.items.size() == 2);
    CHECK(back.items[0].kind() == CK::Set);
    REQUIRE(back.items[0].items.size() == 3);          // the repeated "zeta" collapsed
    CHECK(back.items[0].items[0].s == "zeta");
    CHECK(back.items[0].items[1].s == "alpha");
    CHECK(back.items[0].items[2].s == "mid");
    CHECK(back.items[1].kind() == CK::Map);
    REQUIRE(back.items[1].keys.size() == 3);
    CHECK(back.items[1].keys[0].s == "zeta");          // __keys decided the order,
    CHECK(back.items[1].keys[1].s == "alpha");         // not Lua's hash order and
    CHECK(back.items[1].keys[2].s == "omega");         // not the alphabet
    REQUIRE(back.items[1].items.size() == 3);
    CHECK(back.items[1].items[0].i == 9);
    CHECK(back.items[1].items[2].i == 5);

    save::close();
    save::setDefaultTemplate("");
    reg.removeType(kBag);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("ScriptContext: a Lua map table with no __keys still crosses deterministically")
{
    // A table a script built by hand carries no order. `pairs` order is a hash
    // artefact, so the boundary SORTS the keys instead — arbitrary, but the same
    // on every run, which is the property a map actually needs.
    namespace save = HE::impl::save;
    using P = HorizonCode::PinType;
    using CK = HorizonCode::ContainerKind;
    auto& reg = HE::TypeRegistry::instance();
    const char* kBag = "Content/T/LuaBag2.hasset";
    const auto root = std::filesystem::temp_directory_path() / "he_lua_ctr_test2";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    save::close();

    HE::StructDef bag;
    bag.name = "LuaBag2"; bag.assetPath = kBag;
    HE::StructField ammo; ammo.name = "ammo"; ammo.type = P::Int;
    ammo.isArray = true; ammo.container = CK::Map; ammo.keyType = P::String;
    ammo.defaultValue.isArray = true; ammo.defaultValue.container = CK::Map;
    bag.fields = { ammo };
    reg.registerStruct(bag);

    ContentManager cm;
    {
        HE::StructDef tpl;
        HE::StructField b; b.name = "bag"; b.type = P::Struct; b.typeName = kBag;
        tpl.fields = { b };
        SaveGameTemplateAsset a;
        a.name = "LuaBag2Template"; a.path = "mem://lua_bag2_tpl";
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        save::setDefaultTemplate("mem://lua_bag2_tpl");
    }
    REQUIRE(save::create("luabag2", &cm));

    {
        HorizonWorld world;
        ScriptContext ctx(world);
        REQUIRE(ctx.engine().exec(
            "Engine.Storage.SaveGame.setStruct(\"bag\", { __type = \"Content/T/LuaBag2.hasset\",\n"
            "  ammo = { zeta = 9, alpha = 1, mid = 5 } })\n"));
    }

    const HorizonCode::Value back = save::getStructV("bag");
    REQUIRE(back.items.size() == 1);
    REQUIRE(back.items[0].keys.size() == 3);
    CHECK(back.items[0].keys[0].s == "alpha");
    CHECK(back.items[0].keys[1].s == "mid");
    CHECK(back.items[0].keys[2].s == "zeta");
    CHECK(back.items[0].items[0].i == 1);   // values follow their own keys
    CHECK(back.items[0].items[2].i == 9);

    save::close();
    save::setDefaultTemplate("");
    reg.removeType(kBag);
    std::filesystem::remove_all(root, ec);
}

// ═══ The host half of the Lua Ctx ═════════════════════════════════════════════
// A Lua call lands in HE::impl through a Ctx, and this backend used to build that
// Ctx out of the only three handles it holds itself — world, physics, content.
// Every row reading Ctx::audio, ::entities or ::runtime therefore got a nullptr
// and returned its neutral default: eleven audio rows were dead in Lua and in
// Python, and nobody noticed, because a no-op and a silent sound are the same
// thing to look at. The tests below are the ones that would have noticed.

TEST_CASE("ScriptContext: an audio call from Lua reaches the host's engine")
{
    // Audio.Mixer.setVolume is the audio row that can be checked without a
    // sound card: the engine answers the bus's runtime layer from its own table.
    // Headless mode (init(true)) is required, not incidental — the row early-outs
    // on !isInitialized(), so a default-constructed engine would answer 1.0
    // whether the Ctx carried it or not, and the test would prove nothing.
    HorizonWorld world;
    AudioEngine  audio;
    REQUIRE(audio.init(/*noDevice=*/true));
    REQUIRE(audio.createBus("SFX"));
    CHECK(audio.getBusRuntimeGain("SFX") == doctest::Approx(1.0f));   // nothing set yet

    {
        ScriptContext ctx(world);
        ScriptContext::HostServices hs;
        hs.audio = &audio;
        ctx.setHostServices(std::move(hs));

        REQUIRE(ctx.engine().exec("Engine.Audio.Mixer.setVolume('SFX', 0.25)\n"
                                  "Engine.Audio.Playback.stopAll()\n"));
        // BEFORE THE CHANGE: the Lua dispatcher's Ctx had audio == nullptr, the
        // row returned without touching anything, and this was still 1.0.
        CHECK(audio.getBusRuntimeGain("SFX") == doctest::Approx(0.25f));
        CHECK(audio.getBusVolume("SFX") == doctest::Approx(1.0f));   // the project's fader untouched
    }
    // The publication is process-wide (the CPython plugin reads it across a
    // module boundary), so the context withdraws it on the way out — otherwise
    // the next session, or the editor after play stops, would hold a pointer
    // into a destroyed host.
    CHECK(ScriptContext::hostServices().audio == nullptr);
    audio.shutdown();
}

TEST_CASE("ScriptContext: Lua drives one sound's transport through its handle")
{
    // The per-instance rows (pause/resume/volume/pitch/seek) are what a Lua
    // script uses to fade or pause a sound it started. The voice comes from the
    // engine directly — the test is about the handle crossing the boundary as
    // an int and the rows reaching this engine, not about asset loading.
    HorizonWorld world;
    AudioEngine  audio;
    REQUIRE(audio.init(/*noDevice=*/true));
    const std::vector<uint8_t> pcm(48000 * 2 * 2, 0);          // 1 s stereo silence
    const uint64_t h = audio.play(pcm, 48000, 2, 1.0f, 1.0f);
    REQUIRE(h != 0);

    {
        ScriptContext ctx(world);
        ScriptContext::HostServices hs;
        hs.audio = &audio;
        ctx.setHostServices(std::move(hs));

        const std::string script =
            "local h = Engine.Sound.new(" + std::to_string(h) + ")\n"
            "h:setVolume(0.25)\n"
            "h:setPitch(2.0)\n"
            "h:seek(0.5)\n"
            "h:pause()\n"
            "assert(h:isPaused())\n"
            "assert(not Engine.Audio.Playback.Sound.isPlaying(h))\n"
            "assert(math.abs(h:time() - 0.5) < 0.001)\n"
            "assert(math.abs(h:length() - 1.0) < 0.001)\n"
            "assert(math.abs(h:volume() - 0.25) < 0.001)\n"
            "assert(math.abs(h:pitch() - 2.0) < 0.001)\n"
            "h:resume()\n"
            "assert(not h:isPaused())\n";
        REQUIRE(ctx.engine().exec(script));
        CHECK(audio.isPlaying(h));
        CHECK(audio.getSoundVolume(h) == doctest::Approx(0.25f));
        CHECK(audio.getSoundPitch(h)  == doctest::Approx(2.0f));
        CHECK(audio.getSoundCursorFrames(h) == 24000);
    }
    audio.stop(h);
    audio.shutdown();
}

TEST_CASE("ScriptContext: Engine.World.Entity.spawnClass spawns a furnished entity (Lua)")
{
    // B3 itself, from the language it was missing in. Engine.World.Entity.spawn is
    // ScriptApi::spawn — a name and a transform, nothing else. This is the row
    // that gives a Lua script what the Create Object node always had.
    const auto root = std::filesystem::temp_directory_path() / "he_lua_spawnclass";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root);
    ContentManager cm(root.string());

    // A class an author furnished with a collider — the one component whose
    // presence separates "a bullet" from "an empty entity called Bullet".
    std::vector<uint8_t> blob;
    {
        HorizonWorld scratch;
        const Entity e = scratch.createEntity("Bullet");
        TransformComponent t; t.scale = { 1.0f, 1.0f, 1.0f };
        scratch.addComponent(e, t);
        ColliderComponent col; col.radius = 3.5f;
        scratch.addComponent(e, col);
        SceneSerializer ser;
        blob = ser.serializeSubtree(scratch, e);
    }
    REQUIRE_FALSE(blob.empty());

    HorizonCodeClassAsset a;
    a.type          = HE::AssetType::HorizonCodeClass;
    a.name          = "Bullet";
    a.path          = "Bullet.hasset";
    a.baseClass     = "Entity";
    a.graphJson     = HorizonCode::toJson(HorizonCode::Graph{});
    a.componentBlob = blob;
    REQUIRE(cm.saveAsset(a));

    HorizonWorld         world;
    HorizonCode::Runtime rt;
    EntityHost           host;
    host.begin(rt, world, cm);

    ScriptContext ctx(world);
    ScriptContext::HostServices hs;
    hs.entities = &host;
    hs.runtime  = &rt;      // without it spawnClass cannot name the entity it made
    // The host service, in the shape both applications publish it.
    hs.createObject = [&](const std::string& p, const float* pos, const float* rot) -> uint32_t
    { return host.spawn(p, entt::null, pos, rot).instance; };
    ctx.setHostServices(std::move(hs));

    REQUIRE(ctx.engine().exec("_G._e = Engine.World.Entity.spawnClass('Bullet.hasset', Engine.Vec3(5, 0, -8)).id\n"));
    const auto spawned = static_cast<uint32_t>(ctx.engine().getGlobalNumber("_e"));
    // BEFORE THE CHANGE: no such row existed, and once it did the Lua Ctx had no
    // createObject in it, so this was 0.
    REQUIRE(spawned != 0u);
    const Entity ent = static_cast<Entity>(spawned);
    REQUIRE(world.registry().valid(ent));
    REQUIRE(world.registry().all_of<ColliderComponent>(ent));
    CHECK(world.registry().get<ColliderComponent>(ent).radius == doctest::Approx(3.5f));
    CHECK(world.registry().get<TransformComponent>(ent).position.x == doctest::Approx(5.0f));
    CHECK(world.registry().get<TransformComponent>(ent).position.z == doctest::Approx(-8.0f));
    CHECK(host.instanceOf(ent) != 0);   // …and its logic is bound and running

    host.end();
    std::filesystem::remove_all(root, ec);
}

// The eleven groups the application work added (widget/theme/dialog/clipboard/
// process/json/prefs/datetime, and then timer/db/print). They lived in
// HorizonCode only until isScriptGroup learned them; this is the test that says
// both text languages reach them, one function per group. Presence, not effect:
// dialog.confirm and process.which want a host and a machine, db.open wants a
// permission, and this test wants none of the three. json, datetime and timer
// have moved to Engine.Core (Thema 360); the last line reaches one of them.
static const char* kLuaAppGroups = R"lua(
-- (widget, theme and dialog are Engine.UI.* now, prefs and db Engine.Storage.*,
-- reached by path.)
-- clipboard, process, print and window are Engine.Platform.* now.
local names = { { 'Clipboard', 'hasText' },
                { 'Process', 'which' },
                { 'Printing', 'isAvailable' }, { 'Window', 'open' } }
local found = 0
for _, n in ipairs(names) do
    local t = Engine.Platform[n[1]]
    if type(t) == 'table' and type(t[n[2]]) == 'function' then found = found + 1 end
end
if type(Engine.Storage.Prefs.has) == 'function' then found = found + 1 end
if type(Engine.Storage.Database.Connection.lastError) == 'function' then found = found + 1 end
_G._found = found
_G._json  = Engine.Core.Json.number('{"a":42}', 'a', 0)
)lua";

// Engine.Core.DateTime against Lua's own clock. The rows carried epoch seconds on
// Float pins, and a float steps in 128 s at today's epoch: now() came back up
// to a minute off and second(t) was the second of a different instant.
// 1758800007 is such an instant — (float) of it is 1758800000.
static const char* kLuaDatetimePrecision = R"lua(
local T = 1758800007
_G._sec     = Engine.Core.DateTime.second(T)
_G._wantSec = os.date('*t', T).sec
_G._fmtOk   = (Engine.Core.DateTime.format(T, '%S') == string.format('%02d', _G._wantSec)) and 1 or 0
_G._drift   = math.abs(Engine.Core.DateTime.now() - os.time())
_G._nowType = math.type(Engine.Core.DateTime.now()) == 'float' and 1 or 0
)lua";

TEST_CASE("ScriptContext: Engine.Core.DateTime keeps whole seconds in Lua")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(kLuaDatetimePrecision));
    // BEFORE THE CHANGE: 20 against 27, and a drift of up to 64.
    CHECK(engine.getGlobalNumber("_sec") == engine.getGlobalNumber("_wantSec"));
    CHECK(engine.getGlobalNumber("_fmtOk") == 1.0);
    CHECK(engine.getGlobalNumber("_drift") <= 2.0);
    CHECK(engine.getGlobalNumber("_nowType") == 1.0);   // a Lua number, not truncated to int
}

TEST_CASE("ScriptContext: the application groups reach Lua")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(kLuaAppGroups));
    // BEFORE THE CHANGE: 0 — isScriptGroup knew none of them, so
    // registerEngineApiGroups skipped every one of their rows.
    CHECK(engine.getGlobalNumber("_found") == doctest::Approx(6.0));
    // …and one of them actually dispatches, not just exists.
    CHECK(engine.getGlobalNumber("_json") == doctest::Approx(42.0));
}

// ─── Anti-cheat: the event and Engine.Net.AntiCheat reach Lua ────────────────
// The plan's own Lua example (docs/anti-cheat-plan.md §4.3) in the public form:
// onCheatDetected gets an Engine.AntiCheatReport, its members read it, respond
// overrules the policy from inside the handler. The host has a service and no
// session, so the observation is reported on its connection directly (a Player
// needs a roster: test_net_rpc.cpp has that path).
// The pre-Thema-360 root is gone; touching it says where the engine went
// instead of failing later on an unexplained nil.
TEST_CASE("ScriptContext: horizon names Engine in Lua")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    for (const char* code : { "local x = horizon.Behavior", "horizon.log = 1", "horizon()" })
    {
        INFO(code);
        CHECK_FALSE(engine.exec(code));
        CHECK(engine.lastError().find("'horizon' is gone") != std::string::npos);
        CHECK(engine.lastError().find("Engine") != std::string::npos);
    }
    CHECK(engine.exec("_G._ok = type(Engine.Core.Log.info) == 'function' and 1 or 0"));
    CHECK(engine.getGlobalNumber("_ok") == 1.0);
}

static const char* kLuaCheatHandler = R"lua(
local M = {}
function M.onCheatDetected(self, report)
    _G._isHandle = getmetatable(report) == Engine.AntiCheatReport and 1 or 0
    _G._level  = report:level()
    _G._rule   = report:rule()
    _G._detail = report:detail()
    _G._player = report:player().id
    if _G._level >= Engine.Net.AntiCheat.AntiCheatLevel.Confirmed then
        report:respond(Engine.Net.AntiCheat.AntiCheatResponse.Flag)   -- instead of the policy
    end
end
return M
)lua";

TEST_CASE("ScriptContext: OnCheatDetected reaches a Lua instance as an AntiCheatReport")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    HE::AntiCheat::AntiCheatService svc;
    HE::AntiCheat::AntiCheatHost    host;
    host.attach(&svc, nullptr);
    {
        ScriptContext::HostServices hs;
        hs.antiCheat = &host;
        ctx.setHostServices(std::move(hs));
    }
    auto& engine = ctx.engine();
    REQUIRE(engine.exec("_G._enabled = Engine.Net.AntiCheat.isEnabled() and 1 or 0\n"
                        "_G._flag = Engine.Net.AntiCheat.AntiCheatResponse.Flag"));
    CHECK(engine.getGlobalNumber("_enabled") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_flag") == doctest::Approx(8.0));   // the bit, not an index

    REQUIRE(ctx.loadScript("cheat", kLuaCheatHandler));
    auto e  = world.createEntity("Ears");
    auto id = ctx.createInstance("cheat", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.loadScript("deaf", kNameReader));
    auto d = ctx.createInstance("deaf", world.createEntity("Deaf"));
    const AntiCheatEvents::InstanceMap instances{ { static_cast<uint32_t>(e), id },
                                                  { static_cast<uint32_t>(world.createEntity("Deaf2")), d } };

    // A game observation heavy enough for Confirmed.
    host.setPlayerLabel(3, "Mallory");
    host.report(3, "Sight", 25.0f, "through a wall");
    int fired = 0;
    host.setEventSink([&](int reportId, const HE::AntiCheat::Report& r) {
        fired = reportId;
        // The application's dispatch: a script without the handler is a no-op.
        AntiCheatEvents::dispatch(reportId, r, nullptr, &world, nullptr, nullptr, &ctx, &instances);
    });
    REQUIRE(host.pump() == 1);
    REQUIRE(fired != 0);
    CHECK(engine.getGlobalNumber("_isHandle") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_level") == doctest::Approx(2.0));
    CHECK(engine.getGlobalNumber("_player") == doctest::Approx(0.0));   // no roster, no Player
    CHECK(engine.getGlobalString("_rule") == "Sight");
    CHECK(engine.getGlobalString("_detail").find("through a wall") != std::string::npos);
    // The handler's respond replaced the policy: flagged, nobody kicked.
    host.flush();
    CHECK(host.isFlagged(3));
    CHECK(host.stats().kicked == 0);

    ctx.setHostServices({});
}

// ─── The session's lifecycle reaches Lua ─────────────────────────────────────
// docs/gameplay-replication-plan.md §7.4. Six events, ONE backend method with a
// kind (NetScriptEvent) — which means the six method NAMES live in a hand-written
// table in ScriptEngine.cpp, and a typo in one of them is silent: the hook simply
// never fires and nothing says so. This is the test that says so.
static const char* kLuaNetHandler = R"lua(
local M = {}
function M.onBeginPlay(self) self.n = 0 end
function M.onPlayerJoined(self, player)   _G._joined = player.id end   -- an Engine.Player
function M.onPlayerLeft(self, player)     _G._left = player.id end
function M.onConnected(self)              _G._connected = (_G._connected or 0) + 1 end
function M.onDisconnected(self, reason)   _G._reason = reason end
function M.onSessionStarted(self)         _G._started = (_G._started or 0) + 1 end
function M.onSessionEnded(self)           _G._ended = (_G._ended or 0) + 1 end
return M
)lua";

TEST_CASE("ScriptContext: the session's six events reach a Lua instance under their own names")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec("_G._joined = -1 _G._left = -1 _G._reason = -1 "
                        "_G._connected = 0 _G._started = 0 _G._ended = 0"));

    REQUIRE(ctx.loadScript("netears", kLuaNetHandler));
    auto id = ctx.createInstance("netears", world.createEntity("Ears"));
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    // The two that carry a PlayerId, the one that carries a reason code, and
    // the three that carry nothing. A wrong name in the table, or the argument
    // pushed for a no-arg event, shows up here and nowhere else.
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::PlayerJoined,   7));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::PlayerLeft,     7));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::Connected,      0));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::Disconnected,   2));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::SessionStarted, 0));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::SessionEnded,   0));

    CHECK(engine.getGlobalNumber("_joined")    == doctest::Approx(7.0));
    CHECK(engine.getGlobalNumber("_left")      == doctest::Approx(7.0));
    CHECK(engine.getGlobalNumber("_reason")    == doctest::Approx(2.0));   // Kicked
    CHECK(engine.getGlobalNumber("_connected") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_started")   == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_ended")     == doctest::Approx(1.0));

    // A script without the handlers is a no-op success, like every other
    // optional callback — which is what lets the dispatcher fire at EVERY
    // instance of the session without asking first.
    REQUIRE(ctx.loadScript("netdeaf", kNameReader));
    auto d = ctx.createInstance("netdeaf", world.createEntity("Deaf"));
    CHECK(ctx.callOnNetEvent(d, NetScriptEvent::PlayerJoined, 1));
}

// ─── OnRep reaches Lua, with the old value ───────────────────────────────────
// docs/gameplay-replication-plan.md §6.4. Unlike the six above, the handler's
// NAME is composed from the variable's (onRep_<name>) and its argument is a
// HorizonCode::Value — which may be a struct or a map, so the value is pushed by
// the marshaller this file's own boundary tests already cover, rather than by a
// second one written for this path.
static const char* kLuaRepHandler = R"lua(
local M = {}
function M.onBeginPlay(self) self.n = 0 end
function M.onRep_health(self, old)  _G._oldHealth = old end
function M.onRep_name(self, old)    _G._oldName = old end
function M.onRep_Loadout(self, old) _G._oldSlot = old.slot _G._oldTag = old.tag end
return M
)lua";

TEST_CASE("ScriptContext: OnRep reaches a Lua instance under onRep_<name>, with the old value")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec("_G._oldHealth = -1 _G._oldName = '' _G._oldSlot = -1 _G._oldTag = ''"));

    REQUIRE(ctx.loadScript("repears", kLuaRepHandler));
    auto id = ctx.createInstance("repears", world.createEntity("Ears"));
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    CHECK(ctx.callOnRep(id, "health", HorizonCode::Value::ofInt(42)));
    CHECK(ctx.callOnRep(id, "name",   HorizonCode::Value::ofString("before")));

    // A struct crosses as the same NAMED table any other Struct-typed value
    // does at this boundary — which is the whole reason the push is not
    // reimplemented for this path, and why the field names have to come from a
    // registered definition rather than from anything this call knows.
    auto& reg = HE::TypeRegistry::instance();
    HE::StructDef def;
    def.name = "RepLoadout"; def.assetPath = "Content/T/RepLoadout.hasset";
    {
        HE::StructField slot; slot.name = "slot"; slot.type = HorizonCode::PinType::Int;
        HE::StructField tag;  tag.name  = "tag";  tag.type  = HorizonCode::PinType::String;
        def.fields = { slot, tag };
    }
    reg.registerStruct(def);

    HorizonCode::Value loadout;
    loadout.type     = HorizonCode::PinType::Struct;
    loadout.typeName = def.assetPath;
    loadout.items    = { HorizonCode::Value::ofInt(3), HorizonCode::Value::ofString("rifle") };
    CHECK(ctx.callOnRep(id, "Loadout", loadout));
    CHECK(engine.getGlobalNumber("_oldSlot") == doctest::Approx(3.0));
    CHECK(engine.getGlobalString("_oldTag") == "rifle");

    CHECK(engine.getGlobalNumber("_oldHealth") == doctest::Approx(42.0));
    CHECK(engine.getGlobalString("_oldName") == "before");

    // The name is used VERBATIM after the prefix: a handler that only differs
    // in case must not be called, or two declarations would collide on one.
    REQUIRE(engine.exec("_G._wrongCase = 0"));
    CHECK(ctx.callOnRep(id, "Health", HorizonCode::Value::ofInt(99)));
    CHECK(engine.getGlobalNumber("_oldHealth") == doctest::Approx(42.0));   // unchanged

    // A script with no handler for this variable is an ordinary no-op success,
    // like every other optional callback.
    REQUIRE(ctx.loadScript("repdeaf", kNameReader));
    auto d = ctx.createInstance("repdeaf", world.createEntity("Deaf"));
    CHECK(ctx.callOnRep(d, "health", HorizonCode::Value::ofInt(1)));
}

// ─── Every failing instance is reported, not just the first one per callback ──
// ScriptContext throttles the runtime-error report of a callback so a broken
// onUpdate does not write sixty lines a second. Keyed on the CALLBACK alone,
// the throttle let the instance that happens to be ticked first take the one
// slot of every window, and a second instance failing in the same callback was
// never reported at all — not delayed, never: a bug in the second script looked
// exactly like a script that does nothing. The report is keyed per instance.
namespace
{
	struct SeenScriptErrors
	{
		static std::vector<std::string> s_lines;
		int sink = 0;
		SeenScriptErrors()
		{
			s_lines.clear();
			sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
			{
				if (r.category != HE::Log::Cat::Script || r.level < HE::LogLevel::Error) return;
				s_lines.emplace_back(r.message ? r.message : "");
			}, nullptr);
		}
		~SeenScriptErrors() { HE::Log::removeSink(sink); }
		int count(const char* needle) const
		{
			int n = 0;
			for (const std::string& l : s_lines) if (l.find(needle) != std::string::npos) ++n;
			return n;
		}
	};
	std::vector<std::string> SeenScriptErrors::s_lines;
}

TEST_CASE("ScriptContext: two instances failing in the same callback are BOTH reported")
{
	static const char* kFirst = R"lua(
local M = {}
function M.onTick(self, dt) error("first script broke") end
return M
)lua";
	static const char* kSecond = R"lua(
local M = {}
function M.onTick(self, dt) error("second script broke") end
return M
)lua";
	HorizonWorld world;
	ScriptContext ctx(world);
	REQUIRE(ctx.loadScript("first",  kFirst));
	REQUIRE(ctx.loadScript("second", kSecond));
	const auto a = ctx.createInstance("first",  world.registry().create());
	const auto b = ctx.createInstance("second", world.registry().create());
	REQUIRE(a != ScriptEngine::kInvalidInstance);
	REQUIRE(b != ScriptEngine::kInvalidInstance);

	SeenScriptErrors seen;
	// A few frames, first instance always ticked first — the order a host
	// walks its instance map in.
	for (int frame = 0; frame < 5; ++frame)
	{
		CHECK_FALSE(ctx.callOnUpdate(a, 0.016f));
		CHECK_FALSE(ctx.callOnUpdate(b, 0.016f));
	}
	// Both scripts are named — and each exactly once: the per-instance
	// cooldown still holds the repeats back.
	CHECK(seen.count("first script broke")  == 1);
	CHECK(seen.count("second script broke") == 1);
	// The report says which instance and which callback, like before.
	CHECK(seen.count("failed in onTick()") == 2);
}

TEST_CASE("ScriptContext: Engine.World.Water makes a lake over a landscape and reads it back (Lua)")
{
	// The only door a Lua script has to lakes and the brush: the free functions
	// and the terrain's water() view. A landscape at (100, 20, -50) with its ground at world
	// y = 30, a closed round spline over its middle.
	HorizonWorld world;
	const Entity land = world.createEntity("Landscape");
	{
		TransformComponent t; t.position = { 100.0f, 20.0f, -50.0f }; t.dirty = true;
		world.registry().emplace<TransformComponent>(land, t);
		TerrainComponent tc;
		tc.sizeX = tc.sizeZ = 64.0f; tc.resolution = 65; tc.dirty = false; tc.water.res = 64;
		tc.sculptHeights.assign(65u * 65u, 10.0f);
		world.registry().emplace<TerrainComponent>(land, tc);
	}
	const Entity spline = world.createEntity("Shore");
	{
		TransformComponent t; t.position = { 100.0f, 20.0f, -50.0f }; t.dirty = true;
		world.registry().emplace<TransformComponent>(spline, t);
		SplineComponent s; s.closed = true;
		for (int i = 0; i < 16; ++i)
		{
			const float a = 6.2831853f * static_cast<float>(i) / 16.0f;
			s.controlPoints.emplace_back(10.0f * std::cos(a), 10.0f, 10.0f * std::sin(a));
		}
		world.registry().emplace<SplineComponent>(spline, std::move(s));
	}

	ScriptContext ctx(world);
	const std::string script =
		"_G._land = " + std::to_string(static_cast<uint32_t>(land)) + "\n"
		"_G._spl  = " + std::to_string(static_cast<uint32_t>(spline)) + "\n"
		// Surface at world 31, a 3 m bed with a 3 m bank.
		"local W = Engine.World.Water\n"
		"local land = Engine.Entity.new(_G._land)\n"
		"local body = W.createLake(_G._land, _G._spl, 31, true, 3, 3)\n"
		"_G._body = body.id\n"
		"_G._valid = body:isValid() and 1 or 0\n"
		// A position is two numbers (world X, Z); the view takes the terrain as self.
		"_G._at   = land:water():bodyAt(100, -50).id\n"
		"_G._dry  = W.bodyAt(_G._land, 100, -5).id\n"
		"local wet, level = W.levelAt(_G._land, 100, -50)\n"
		"_G._wet = wet and 1 or 0\n"
		"_G._level = level\n"
		"_G._lake = W.lakeBody(_G._spl).id\n"
		"_G._cells = W.wetCellCount(_G._land, body)\n"
		// One brush dab on dry ground makes a pond of its own.
		"_G._painted = land:water():paint(125, -30, 4, 0)\n";
	REQUIRE(ctx.engine().exec(script.c_str()));
	const auto body = static_cast<int>(ctx.engine().getGlobalNumber("_body"));
	CHECK(body > 0);
	CHECK(ctx.engine().getGlobalNumber("_valid") == 1.0);
	CHECK(static_cast<int>(ctx.engine().getGlobalNumber("_at")) == body);
	CHECK(static_cast<int>(ctx.engine().getGlobalNumber("_dry")) == 0);
	CHECK(ctx.engine().getGlobalNumber("_wet") == 1.0);
	CHECK(ctx.engine().getGlobalNumber("_level") == doctest::Approx(31.0));    // WORLD height, as given
	CHECK(static_cast<int>(ctx.engine().getGlobalNumber("_lake")) == body);
	CHECK(ctx.engine().getGlobalNumber("_cells") > 250.0);
	CHECK(ctx.engine().getGlobalNumber("_painted") > 0.0);
	CHECK(world.registry().get<TerrainComponent>(land).water.bodies.size() == 2u);
}

TEST_CASE("ScriptContext: Engine.Platform.Hardware reads the machine's facts (Lua)")
{
    // An about box written in Lua: the typed values, the enums, the summary and info by enum.
    struct Restore { ~Restore() { HE::setHardwareProvider(nullptr); } } restore;
    struct Fake final : HE::HardwareProvider
    {
        HE::HardwareInfo detect() override
        {
            HE::HardwareInfo h;
            h.cpuName = "Lua CPU"; h.cpuCores = 4; h.cpuThreads = 8; h.ramTotalMB = 16384;
            h.osName = "Test OS"; h.osVersion = "Test OS 1.0"; h.platform = "Windows";
            return h;
        }
        uint64_t freeMemoryMB() override { return 4096; }
        bool     onBattery() override    { return false; }
    };
    HE::setHardwareProvider(std::make_shared<Fake>());
    HE::GpuInfo gpu; gpu.name = "Lua GPU"; gpu.vendor = "NVIDIA"; gpu.vramMB = 8192; gpu.api = "Vulkan";
    HE::setGpuInfo(gpu);
    HE::DisplayInfo disp; disp.width = 1920; disp.height = 1080; disp.refreshHz = 60.0f; disp.scale = 1.0f;
    HE::setDisplayInfo(disp);

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local H = Engine.Platform.Hardware\n"
        "_G._cpu   = H.cpuName()\n"
        "_G._cores = H.cpuCores()\n"
        "_G._ram   = H.ramTotalMB()\n"
        "_G._gpu   = H.gpuName()\n"
        "_G._vram  = H.gpuVramMB()\n"
        "_G._api   = (H.graphicsApi() == H.GraphicsApi.Vulkan) and 1 or 0\n"
        "_G._ven   = (H.gpuVendor() == H.GpuVendor.Nvidia) and 1 or 0\n"
        "_G._val   = H.info(H.HardwareProperty.GpuVendor)\n"
        "_G._w     = H.displaySize().x\n"
        "_G._sum   = H.summary()\n"));
    CHECK(engine.getGlobalString("_cpu") == "Lua CPU");
    CHECK(engine.getGlobalNumber("_cores") == doctest::Approx(4.0));
    CHECK(engine.getGlobalNumber("_ram") == doctest::Approx(16384.0));
    CHECK(engine.getGlobalString("_gpu") == "Lua GPU");
    CHECK(engine.getGlobalNumber("_vram") == doctest::Approx(8192.0));
    CHECK(engine.getGlobalNumber("_api") == 1.0);
    CHECK(engine.getGlobalNumber("_ven") == 1.0);
    CHECK(engine.getGlobalString("_val") == "NVIDIA");
    CHECK(engine.getGlobalNumber("_w") == doctest::Approx(1920.0));
    CHECK(engine.getGlobalString("_sum").find("CPU: Lua CPU (4 cores, 8 threads)") != std::string::npos);
}
