#include "doctest.h"

// These tests only compile when the engine was built with CPython embedding.
// Nothing here includes <Python.h>, and since the backend became the
// runtime-loaded HorizonPython plugin, nothing here can name its class either:
// the tests reach it through exactly the ABI the engine uses (see PyBackend
// below), so they now cover the plugin contract as well as the interpreter.
#ifdef HE_HAVE_PYTHON

#include <Scripting/PythonPluginAbi.h>
#include <Platform/DynLib.h>
#include <Types/TypeRegistry.h>
#include <Diagnostics/HardwareInfo.h>
#include <memory>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/HcWatchEvents.h>             // onChanged_<Var> delivery, as the hosts run it
#include <HorizonScene/AntiCheat/AntiCheatHost.h>   // onCheatDetected + Engine.Net.AntiCheat
#include <HorizonScene/AntiCheat/AntiCheatEvents.h>
#include <HorizonScene/AntiCheat/AntiCheatService.h>   // the allowance a script announced
#include <HorizonScene/StorageEvents.h>                  // onFileChanged, as the hosts run it
#include <HorizonScene/PlatformEvents.h>                 // tray, menu, window and focus
#include "platform_host_recorder.h"                      // … and the host the functions reach
#include <HorizonScene/Components/NetworkComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/CollisionSystem.h>               // delivers onEnterWater
#include <HorizonScene/WidgetScriptEvents.h>            // a widget's events, for Python
#include <Diagnostics/Log.h>                            // a raising handler is logged
#include <HorizonScene/AudioEngine.h>  // a host service the plugin can only read across the module boundary
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/TagComponent.h>
#include <HorizonScene/Components/MovementComponent.h>
#include <HorizonScene/Components/ParticleSystemComponent.h>   // the emitter handle
#include <HorizonScene/Components/CameraComponent.h>           // the CameraShake asset
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>   // the water group's landscape
#include <HorizonScene/Components/RigidBodyComponent.h> // … and a body that floats on its lake
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/WaterField.h>                    // … and the lake on it
#include <HorizonScene/WaterRipples.h>                  // … and the rings a script raises
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <HorizonScene/Components/MaterialComponent.h>   // Material.setParam short forms
#include <filesystem>   // the save-backed container round trip needs a sandbox root
#include <limits>
#include <memory>
#include <system_error>

// The plugin under test, at the path CMake built it to (HE_PYTHON_PLUGIN_PATH).
// The engine finds it next to HorizonScene; a test executable lives elsewhere,
// so it is told rather than made to guess.
namespace {

// One handle for the whole test run, never unloaded — the same rule the engine
// follows, and for the same reason: CPython holds pointers into this module and
// the interpreter is never finalised. Giving each test its own handle made the
// second one abort with "PyImport_AppendInittab() may not be called after
// Py_Initialize()", which is exactly the bug this arrangement prevents.
HE::DynLib& pluginLib()
{
    static HE::DynLib lib;
    return lib;
}

struct PyBackend
{
    IScriptBackend*   be      = nullptr;
    HePythonDestroyFn destroy = nullptr;

    explicit PyBackend(HorizonWorld& world)
    {
        HE::DynLib& lib = pluginLib();
        if (!lib.isLoaded())
            REQUIRE_MESSAGE(lib.load(HE_PYTHON_PLUGIN_PATH),
                            "could not load the HorizonPython plugin");
        auto create = reinterpret_cast<HePythonCreateFn>(
            lib.getSymbol(HE::PythonPlugin::kCreateSymbol));
        destroy = reinterpret_cast<HePythonDestroyFn>(
            lib.getSymbol(HE::PythonPlugin::kDestroySymbol));
        REQUIRE(create);
        REQUIRE(destroy);
        be = create(&world);
        REQUIRE(be);
    }
    ~PyBackend() { reset(); }

    PyBackend(const PyBackend&)            = delete;
    PyBackend& operator=(const PyBackend&) = delete;

    // Destroy the backend early, while the library is still mapped — the
    // teardown-order test below depends on being able to do exactly that.
    void reset()
    {
        if (be && destroy) destroy(be);
        be = nullptr;
    }

    IScriptBackend* operator->() const { return be; }
};

} // namespace

// ─── Test scripts ───────────────────────────────────────────────────────────

// Writes a fixed position on start, integrates dt on update — exercises the
// Engine module, self.entity injection, and ScriptApi delegation.
static const char* kMover = R"py(
import Engine

class Mover(Engine.Scripting.Behavior):
    speed  = 2.5
    active = True
    label  = "hero"
    count  = 3

    def onBeginPlay(self):
        Engine.World.Transform.setPosition(self.entity, 7.0, 8.0, 9.0)

    def onTick(self, dt):
        x, y, z = Engine.World.Transform.position(self.entity)
        Engine.World.Transform.setPosition(self.entity, x + dt, y, z)
)py";

// on_start echoes the (possibly injected) speed into the entity's X position.
static const char* kSpeedEcho = R"py(
import Engine

class Echo(Engine.Scripting.Behavior):
    speed = 1.0
    def onBeginPlay(self):
        Engine.World.Transform.setPosition(self.entity, self.speed, 0.0, 0.0)
)py";

static const char* kBadSyntax = "class Broken(:\n    pass\n";
static const char* kNoBehavior = "import Engine\nclass Plain:\n    pass\n";
static const char* kRaises     = R"py(
import Engine
class Boom(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        raise ValueError("kaboom")
)py";

// Helper: an entity with a zeroed transform.
static entt::entity makeEntity(HorizonWorld& world, const char* name)
{
    auto e = world.createEntity(name);
    TransformComponent tc;
    tc.position = {0.0f, 0.0f, 0.0f};
    world.registry().emplace<TransformComponent>(e, tc);
    return e;
}

// ─── Boot / availability ────────────────────────────────────────────────────

// Constructing PyBackend already REQUIREs that the plugin loads, that both
// entry points resolve and that the factory returns a backend — which is the
// whole availability contract, asserted on every one of these tests rather than
// once in a boolean.
TEST_CASE("PyScriptBackend: available and constructs")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK(py->loadedScriptCount() == 0);
    CHECK(py->instanceCount() == 0);
}

TEST_CASE("PyScriptBackend: loads a Behavior subclass")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK(py->loadScript("mover", kMover));
    CHECK(py->isScriptLoaded("mover"));
    CHECK(py->loadedScriptCount() == 1);
    CHECK(py->lastError().empty());
}

TEST_CASE("PyScriptBackend: rejects a syntax error")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK_FALSE(py->loadScript("bad", kBadSyntax));
    CHECK_FALSE(py->isScriptLoaded("bad"));
    CHECK_FALSE(py->lastError().empty());
}

TEST_CASE("PyScriptBackend: rejects source with no Behavior subclass")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK_FALSE(py->loadScript("plain", kNoBehavior));
    CHECK_FALSE(py->lastError().empty());
}

// The pre-Thema-360 root is gone; a script that still imports it is told where
// the engine went instead of getting a bare ModuleNotFoundError.
TEST_CASE("PyScriptBackend: importing horizon names Engine")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK_FALSE(py->loadScript("old", "import horizon\nclass Old(horizon.Behavior):\n    pass\n"));
    CHECK(py->lastError().find("'horizon' is gone") != std::string::npos);
    CHECK(py->lastError().find("import Engine") != std::string::npos);
    CHECK_FALSE(py->loadScript("old2", "from horizon import Behavior\n"));
    CHECK(py->lastError().find("Engine") != std::string::npos);
}

// ─── Lifecycle + Engine API round-trip ─────────────────────────────────────

TEST_CASE("PyScriptBackend: on_start runs and reaches the world")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("mover", kMover));

    auto e  = makeEntity(world, "Hero");
    auto id = py->createInstance("mover", static_cast<uint32_t>(e));
    REQUIRE(id != IScriptBackend::kInvalidInstance);
    CHECK(py->instanceCount() == 1);

    CHECK(py->callOnStart(id));
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(7.0f));
    CHECK(t.position.y == doctest::Approx(8.0f));
    CHECK(t.position.z == doctest::Approx(9.0f));
}

TEST_CASE("PyScriptBackend: on_update integrates dt")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("mover", kMover));

    auto e  = makeEntity(world, "Hero");
    auto id = py->createInstance("mover", static_cast<uint32_t>(e));
    REQUIRE(py->callOnStart(id));           // → x = 7
    CHECK(py->callOnUpdate(id, 0.5f));      // → x = 7.5
    CHECK(py->callOnUpdate(id, 0.25f));     // → x = 7.75

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(7.75f));
}

TEST_CASE("PyScriptBackend: missing handler is a no-op success")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("echo", kSpeedEcho)); // no on_update defined
    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("echo", static_cast<uint32_t>(e));
    CHECK(py->callOnUpdate(id, 0.1f));       // no on_update → true, no error
    CHECK(py->lastError().empty());
}

TEST_CASE("PyScriptBackend: a raising handler reports the error")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("boom", kRaises));
    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("boom", static_cast<uint32_t>(e));
    CHECK_FALSE(py->callOnStart(id));
    CHECK(py->lastError().find("kaboom") != std::string::npos);
}

// ─── Error → line ───────────────────────────────────────────────────────────
// The source is compiled under the script's name, and the error text leads
// with the innermost script frame as `name:line:` — the same spelling Lua
// uses, so one parser (HE::parseScriptErrorLocation) serves the console.

TEST_CASE("PyScriptBackend: a raising handler names the script and its line")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("boom", kRaises));
    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("boom", static_cast<uint32_t>(e));
    CHECK_FALSE(py->callOnStart(id));
    // kRaises starts with a newline, so `raise` is on line 5.
    const std::string& err = py->lastError();
    CHECK(err.rfind("boom:5: ValueError: kaboom", 0) == 0);
    HE::ScriptErrorLocation loc;
    REQUIRE(HE::parseScriptErrorLocation(err, loc));
    CHECK(loc.script == "boom");
    CHECK(loc.line == 5);
}

TEST_CASE("PyScriptBackend: a syntax error names the script and its line, once")
{
    HorizonWorld world;
    PyBackend py(world);
    CHECK_FALSE(py->loadScript("bad", kBadSyntax));
    const std::string& err = py->lastError();
    CHECK(err.rfind("bad:1: SyntaxError:", 0) == 0);
    // Python's own text repeats the position as "(bad, line 1)"; that is
    // dropped so the line is said once.
    CHECK(err.find(", line 1)") == std::string::npos);
    HE::ScriptErrorLocation loc;
    REQUIRE(HE::parseScriptErrorLocation(err, loc));
    CHECK(loc.script == "bad");
    CHECK(loc.line == 1);
}

TEST_CASE("PyScriptBackend: an error raised below a helper still points at the script's line")
{
    HorizonWorld world;
    PyBackend py(world);
    // The frame that raises is the helper's (line 4); the innermost frame is
    // what the site names, and it is still a script line.
    REQUIRE(py->loadScript("deep",
        "import Engine\n"
        "class Deep(Engine.Scripting.Behavior):\n"
        "    def helper(self):\n"
        "        return {}['missing']\n"
        "    def onBeginPlay(self):\n"
        "        self.helper()\n"));
    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("deep", static_cast<uint32_t>(e));
    CHECK_FALSE(py->callOnStart(id));
    CHECK(py->lastError().rfind("deep:4: KeyError:", 0) == 0);
}

// ─── Properties ─────────────────────────────────────────────────────────────

TEST_CASE("PyScriptBackend: getScriptProperties reads typed class attributes")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("mover", kMover));

    auto defs = py->getScriptProperties("mover");
    auto find = [&](const char* n) -> const ScriptPropDef* {
        for (auto& d : defs) if (d.name == n) return &d;
        return nullptr;
    };
    CHECK(defs.size() == 4);                 // speed, active, label, count (not methods/entity_id)

    REQUIRE(find("speed"));
    CHECK(find("speed")->defaultVal.type == ScriptPropType::Float);
    CHECK(find("speed")->defaultVal.f == doctest::Approx(2.5f));

    REQUIRE(find("active"));
    CHECK(find("active")->defaultVal.type == ScriptPropType::Bool);
    CHECK(find("active")->defaultVal.b == true);

    REQUIRE(find("count"));
    CHECK(find("count")->defaultVal.type == ScriptPropType::Int);
    CHECK(find("count")->defaultVal.i == 3);

    REQUIRE(find("label"));
    CHECK(find("label")->defaultVal.type == ScriptPropType::String);
    CHECK(find("label")->defaultVal.s == "hero");
}

TEST_CASE("PyScriptBackend: injectProperties overrides before on_start")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("echo", kSpeedEcho));

    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("echo", static_cast<uint32_t>(e));

    ScriptPropValue v; v.type = ScriptPropType::Float; v.f = 42.0f;
    py->injectProperties(id, {{"speed", v}});
    REQUIRE(py->callOnStart(id));            // echoes self.speed into x

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(42.0f));
}

// ─── Hot reload ─────────────────────────────────────────────────────────────

TEST_CASE("PyScriptBackend: hotReload swaps behavior, preserves instance data")
{
    HorizonWorld world;
    PyBackend py(world);

    static const char* v1 = R"py(
import Engine
class S(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.hp = 100
    def onTick(self, dt):
        Engine.World.Transform.setPosition(self.entity, self.hp, 0.0, 0.0)
)py";
    static const char* v2 = R"py(
import Engine
class S(Engine.Scripting.Behavior):
    def onTick(self, dt):
        Engine.World.Transform.setPosition(self.entity, self.hp + 1, 0.0, 0.0)
)py";

    REQUIRE(py->loadScript("s", v1));
    auto e  = makeEntity(world, "E");
    auto id = py->createInstance("s", static_cast<uint32_t>(e));
    REQUIRE(py->callOnStart(id));            // self.hp = 100 (data)

    CHECK(py->hotReloadScript("s", v2));     // new class, keep __dict__
    CHECK(py->callOnUpdate(id, 0.0f));       // v2: x = hp + 1

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(101.0f)); // 100 preserved + v2 code ran
}

// ─── Teardown ───────────────────────────────────────────────────────────────

TEST_CASE("PyScriptBackend: unload destroys instances")
{
    HorizonWorld world;
    PyBackend py(world);
    REQUIRE(py->loadScript("mover", kMover));
    auto e = makeEntity(world, "E");
    py->createInstance("mover", static_cast<uint32_t>(e));
    CHECK(py->instanceCount() == 1);
    py->unloadScript("mover");
    CHECK_FALSE(py->isScriptLoaded("mover"));
    CHECK(py->instanceCount() == 0);
}

// ─── Routing through ScriptContext (tag → route → untag) ─────────────────────
// These exercise the language-tag path that the backend-direct tests above do
// NOT: a missing untag decode would pass every Lua test yet break only Python.

// Lua counterpart of kMover's on_start: sets X to 3.
static const char* kLuaSetX = R"lua(
local M = {}
function M.onBeginPlay(self)
    Engine.World.Transform.setPosition(self.entity, 3, 0, 0)
end
return M
)lua";

TEST_CASE("ScriptContext: Python script routes and reaches the world")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pym", kMover, HE::ScriptLanguage::Python));
    CHECK(ctx.isScriptLoaded("pym"));

    auto e  = makeEntity(world, "Hero");
    auto id = ctx.createInstance("pym", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);

    REQUIRE(ctx.callOnStart(id));              // → (7,8,9)
    CHECK(ctx.callOnUpdate(id, 0.5f));         // → x 7.5 : proves the id untagged back to the Python instance
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(7.5f));
    CHECK(t.position.z == doctest::Approx(9.0f));
}

// Behavior that writes math-library results into its entity's position.
static const char* kPyMath = R"py(
import Engine

class MathUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        c  = Engine.Core.Math.clamp(5, 0, 3)
        l  = Engine.Core.Math.lerp(0, 10, 0.5)
        mx = Engine.Core.Math.max(2, 9)
        Engine.World.Transform.setPosition(self.entity, c, l, mx)
)py";

TEST_CASE("ScriptContext: registry-driven Engine.Core.Math (Python)")
{
    // The Math library reaches Python through the HE::impl registry (via the
    // generic _engineCall dispatcher) — proves the registry drives the Python
    // frontend, matching the Lua Engine.Core.Math exposure.
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pymath", kPyMath, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "MathHero");
    auto id = ctx.createInstance("pymath", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(3.0f));   // clamp(5, 0, 3)
    CHECK(t.position.y == doctest::Approx(5.0f));   // lerp(0, 10, 0.5)
    CHECK(t.position.z == doctest::Approx(9.0f));   // max(2, 9)
}

// Engine.Settings from a Python menu: asserted inside the script. The resolution
// is a struct, a dict here; the list's entries go back in as they came out, and a
// plain dict will do too.
static const char* kPyQuality = R"py(
import Engine
from Engine import Settings
from Engine.Settings import Graphics, Display, Audio

class QualityUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Level, Area, Field = Graphics.QualityLevel, Graphics.QualitySetting, Graphics.QualityField
        assert Graphics.setLevel(Area.Overall, Level.Ultra) is True
        assert Graphics.level(Area.Overall) == Level.Ultra
        assert Graphics.setValue(Field.shadowResolution, 1024) is True
        assert Graphics.level(Area.Overall) == Level.Custom
        assert Graphics.value(Field.shadowResolution) == 1024
        assert Audio.buses() == ["Master", "Music"]
        Audio.setVolume("Music", 0.5)
        assert abs(Audio.volume("Music") - 0.5) < 1e-6
        Display.setWindowMode(Display.WindowMode.Fullscreen)
        modes = Display.availableResolutions()
        assert len(modes) == 2 and modes[1]["width"] == 1920
        Display.setResolution(modes[1])
        assert Display.resolution()["height"] == 1080
        Display.setResolution({"width": 2560, "height": 1440, "refreshRate": 144.0})
        assert Display.resolution()["width"] == 2560
        Settings.reset()
        assert Display.windowMode() == Display.WindowMode.Windowed
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Engine.Settings reaches the player's settings store (Python)")
{
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
    HE::impl::settings::Host host;
    host.applyQuality = [](const HE::ProjectGraphics&, const HE::ProjectShadowSettings&) {};
    host.displayModes = [] { return std::vector<HE::impl::settings::DisplayMode>{ { 2560, 1440, 144.0f }, { 1920, 1080, 60.0f } }; };
    host.buses        = [] { return std::vector<std::string>{ "Music" }; };
    HE::impl::settings::install(std::move(host));

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyquality", kPyQuality, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "QualityHero");
    auto id = ctx.createInstance("pyquality", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    // The script's asserts ran: the position is its last statement.
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.z == doctest::Approx(3.0f));

    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
}

// The public engine API (Thema 360) from Python: `import Engine`, spelled like C++.
static const char* kPyEngineApi = R"py(
import Engine
import Engine
from Engine.Rendering import DLSS

class EngineApiUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Mode = DLSS.DLSSUpscalingMode
        assert Mode.Off == 0 and Mode.DLAA == 1 and Mode.UltraPerformance == 5
        assert DLSS.Upscaling.isAvailable() is True
        assert len(DLSS.Upscaling.availableModes()) == 6
        Engine.Rendering.DLSS.Upscaling.setMode(Mode.Quality)
        assert DLSS.Upscaling.mode() == Mode.Quality
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: the public API is `import Engine`, spelled like C++ (Python)")
{
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
    HE::impl::settings::GraphicsSupport g;
    g.dlss = true;
    g.renderScale = true;
    HE::impl::settings::Host host;
    host.upscaler = "Off";
    host.renderScale = 1.0f;
    host.graphicsSupport = [g] { return g; };
    HE::impl::settings::install(std::move(host));

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyengineapi", kPyEngineApi, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "EngineApiHero");
    auto id = ctx.createInstance("pyengineapi", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.z == doctest::Approx(3.0f));   // the asserts ran
    CHECK(HE::impl::settings::upscaler() == "DLSS");

    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
}

// Handles from Python: Engine.Entity is an int with the handle's methods.
static const char* kPyEngineHandles = R"py(
import Engine
import Engine

class HandleUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        e = Engine.World.Entity.findByName("HandleHero")
        assert isinstance(e, Engine.Entity)
        assert e == self.entity
        assert e.isValid() is True
        f = e.transform().forward()
        assert isinstance(f, Engine.Vec3)
        assert abs(f[2] + 1.0) < 1e-5 and abs(f.z + 1.0) < 1e-5
        ahead = f * 2 + Engine.Vec3(1, 0, 0)
        assert ahead == Engine.Vec3(1, 0, -2)
        assert abs((f * 3).length() - 3.0) < 1e-5
        assert Engine.World.Entity.findByName("Nobody").isValid() is False
        assert e.name() == "HandleHero"
        e.transform().setScale(Engine.Vec3(2, 2, 2))
        assert e.transform().scale() == Engine.Vec3(2, 2, 2)
        kid = Engine.World.Entity.findByName("HandleKid")
        assert kid.setParent(e) is True
        assert kid.parent() == e and e.children() == [kid]
        assert Engine.Entity(e.children()[0]).name() == "HandleKid"   # a list of ids
        assert e.setParent(kid) is False
        assert kid.setParent(0) is True and not kid.parent().isValid()
        assert kid.setParent(e, False) is True and kid.parent() == e
        e.transform().setRotation(Engine.Vec3(0, 90, 0))
        assert abs(kid.transform().worldRotation().y - 90) < 1e-3
        kid.transform().setWorldRotation(Engine.Vec3(0, 30, 0))
        assert abs(kid.transform().rotation().y + 60) < 1e-3
        kid.transform().lookAt(kid.transform().worldPosition() + Engine.Vec3(4, 0, 0))
        assert abs(kid.transform().forward().x - 1) < 1e-4
        C = Engine.Rendering.Camera
        at, front, on = C.worldToScreen(Engine.Vec3(0, 0, -5))   # no camera here
        assert isinstance(at, Engine.Vec2) and front is False and on is False
        origin, direction = C.screenToRay(Engine.Vec2(0.5, 0.5))
        assert isinstance(direction, Engine.Vec3) and direction.length() == 0
        C.setArmOffset(Engine.Vec3(1, 0, 0)); C.setPivotOffset(1, 0, 0); C.setRigRoll(5)
        assert C.rigRoll() == 0 and C.armOffset() == C.pivotOffset() == Engine.Vec3(0, 0, 0)
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Engine.Entity handles carry their methods (Python)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyhandles", kPyEngineHandles, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "HandleHero");
    makeEntity(world, "HandleKid");
    auto id = ctx.createInstance("pyhandles", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
}

// Gameplay from Python: Player / PlayerCharacter handles ride Ref pins.
static const char* kPyGameplay = R"py(
import Engine
import Engine

class PlayerUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        p = Engine.Gameplay.Player.localPlayer(0)
        assert isinstance(p, Engine.Player) and p == 7
        p.possess(Engine.PlayerCharacter(8))
        assert p.possessed() == 8
        assert Engine.Gameplay.Player.localCharacter().controllerOf() == 7
        assert p.index() == 0 and p.isLocal() is True
        e = Engine.World.Entity.findByName("GpHero")
        assert e.movement().isGrounded() is False
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Gameplay Player handles and entity views (Python)")
{
    HE::impl::player::clear();
    HE::impl::player::setControllers({ 7 });
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pygameplay", kPyGameplay, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "GpHero");
    auto id = ctx.createInstance("pygameplay", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
    CHECK(HE::impl::player::possessed(7) == 8u);
    HE::impl::player::clear();
}

// A handle that answers another handle (entity.particleEmitter()), and a Color
// travelling both ways (entity.material()).
static const char* kPyEngineEffects = R"py(
import Engine
import Engine

class FxUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        e = Engine.World.Entity.findByName("FxHero")
        em = e.particleEmitter()
        assert isinstance(em, Engine.ParticleEmitter)
        assert em == e
        assert em.burst(3) == 3
        assert em.isPlaying() is True
        assert Engine.Rendering.Effects.ParticleEmitter.burst(em, 2) == 2
        em.setRateScale(0.5); em.setSpeedScale(2); em.setSizeScale(3); em.setLifetimeScale(4)
        em.setRateScale()   # left off = as authored
        assert e.material().setParam("Tint", 1.0, 0.0, 0.0, 1.0) is False   # no material
        assert tuple(e.material().param("Tint")) == (0.0, 0.0, 0.0, 0.0)
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: a ParticleEmitter handle from an Entity, and Material colours (Python)")
{
    ContentManager cm;
    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    REQUIRE(ctx.loadScript("pyfx", kPyEngineEffects, HE::ScriptLanguage::Python));
    auto e = makeEntity(world, "FxHero");
    world.registry().emplace<ParticleSystemComponent>(e, ParticleSystemComponent{});
    auto id = ctx.createInstance("pyfx", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
    const auto& m = world.registry().get<ParticleSystemComponent>(e).modifiers;
    CHECK(m.rateScale == 1.0f);
    CHECK(m.velocityScale == glm::vec3(2.0f));
    CHECK(m.sizeScale == 3.0f);
    CHECK(m.lifetimeScale == 4.0f);
}

// Backlog C item 24: a Color from Python takes the short forms the flat
// setMaterialParam had: 1..3 numbers (the rest 0) or a sequence.
static const char* kPyMaterialShort = R"py(
import Engine
import Engine

class Painter(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        e = Engine.World.Entity.findByName("Painted")
        M = Engine.Rendering.Material
        assert M.setParam(e, "K", 0.7) is True
        assert abs(M.param(e, "K")[0] - 0.7) < 1e-5 and M.param(e, "K")[3] == 0.0
        assert e.material().setParam("Tint", 0.3, 0.4, 0.5) is True
        assert tuple(round(c, 3) for c in M.param(e, "Tint")) == (0.3, 0.4, 0.5, 0.0)
        assert e.material().setParam("Tint", (0.6, 0.0, 0.1, 1.0)) is True
        assert tuple(round(c, 3) for c in M.param(e, "Tint")) == (0.6, 0.0, 0.1, 1.0)
        # Backlog C item 25: the VFX area has its field.
        G = Engine.Settings.Graphics
        assert G.setLevel(G.QualitySetting.VFX, G.QualityLevel.Low) is True
        assert G.level(G.QualitySetting.VFX) == G.QualityLevel.Low
        assert abs(G.value(G.QualityField.particleDensity) - 0.25) < 1e-5
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Material.setParam's Color short forms, and the VFX level (Python)")
{
    HE::impl::settings::uninstall();
    HE::impl::settings::resetToDefaults();
    ContentManager cm;
    MaterialAsset mat;
    mat.type = HE::AssetType::Material; mat.name = "scripted";
    mat.graphParamNames = { "K", "Tint" };
    mat.shaderParamData = { 0,0,0,0,  0,0,0,0 };
    const HE::UUID matId = cm.registerMaterial(std::move(mat));
    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    auto painted = makeEntity(world, "Painted");
    world.registry().emplace<MaterialComponent>(painted, MaterialComponent{ matId });
    REQUIRE(ctx.loadScript("pypaint", kPyMaterialShort, HE::ScriptLanguage::Python));
    auto e = makeEntity(world, "Painter");
    auto id = ctx.createInstance("pypaint", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    INFO("python said: " << ctx.lastError());
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
    HE::impl::settings::resetToDefaults();
}

// Backlog C item 28: the handler argument shapes of steps 7a..backlog C, as the
// hosts send them (typed Values through callRpc). Lua twin: test_scripting_binding.cpp.
static const char* kPyShapes = R"py(
import Engine

class Shapes(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.ok = set()
    def onInputPressed(self, player, action):
        if isinstance(player, Engine.Player) and action == "Jump": self.ok.add("in")
    def onInputAxis2D(self, player, action, x, y):
        if isinstance(player, Engine.Player) and x == 0.5 and y == 0.25: self.ok.add("ax")
    def onCollisionEnter(self, other, contact):
        if isinstance(other, Engine.Entity) and other == 7 and contact["impulse"] == 3.0: self.ok.add("col")
    def onEnterWater(self, entity, speed, position):
        if isinstance(entity, Engine.Entity) and isinstance(position, Engine.Vec3) and position.y == 2: self.ok.add("wat")
    def onDragMoved(self, element, at):
        if isinstance(element, Engine.WidgetElement) and isinstance(at, Engine.Vec2) and at.x == 4: self.ok.add("drag")
    def onClipFinished(self, widget, clip):
        if isinstance(widget, Engine.Widget) and clip == "Intro": self.ok.add("clip")
    def onTimer(self, timer):
        if isinstance(timer, Engine.Timer) and timer == 9: self.ok.add("tim")
    def onTick(self, dt):
        Engine.World.Transform.setPosition(self.entity, float(len(self.ok)), 0, 0)
)py";

TEST_CASE("ScriptContext: the handler argument shapes of steps 7a..backlog C (Python)")
{
    using HorizonCode::Value;
    auto typed = [](Value v, const char* tn) { v.typeName = tn; return v; };
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyshapes", kPyShapes, HE::ScriptLanguage::Python));
    auto e = makeEntity(world, "Ears");
    const auto id = ctx.createInstance("pyshapes", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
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
    INFO("python said: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    REQUIRE(ctx.callOnUpdate(id, 0.0f));
    CHECK(world.registry().get<TransformComponent>(e).position.x == doctest::Approx(7.0f));
}

// An asset pin from Python: the path in, an Engine.CameraShake handle out.
static const char* kPyCameraShakeAsset = R"py(
import Engine
import Engine

class ShakeUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        s = Engine.Rendering.Camera.playShakeAsset("Shakes/Boom.hasset")
        assert isinstance(s, Engine.CameraShake)
        assert s.isPlaying() is True
        s.stop()
        assert s.isPlaying() is False
        assert Engine.Rendering.Camera.playShakeAsset("Shakes/Nope.hasset") == 0
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: a CameraShake asset played by path (Python)")
{
    const auto dir = std::filesystem::temp_directory_path() / "he_py_camera_shake";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "Shakes");
    ContentManager cm(dir.string());
    CameraShakeAsset a;
    a.type = HE::AssetType::CameraShake; a.name = "Boom"; a.path = "Shakes/Boom.hasset";
    a.json = "{\"duration\":0}";   // endless, so it is still playing when asked
    REQUIRE(cm.saveAsset(a));

    HorizonWorld world;
    const auto cam = world.createEntity("Cam");
    world.addComponent(cam, TransformComponent{});
    CameraComponent cc;
    cc.isMain = true;
    world.registry().emplace<CameraComponent>(cam, cc);
    world.registry().emplace<CameraRigComponent>(cam);

    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    REQUIRE(ctx.loadScript("pyshake", kPyCameraShakeAsset, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "ShakeHero");
    auto id = ctx.createInstance("pyshake", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
    std::filesystem::remove_all(dir, ec);
}

// Bitwise, both ways: Python's own operators (a language feature, nothing the
// engine adds) and the six registry rows. Asserted INSIDE the script, so the
// values never leave Python's exact ints — the position detour the math case
// above takes would round anything past 2^24 through a float.
static const char* kPyBitwise = R"py(
import Engine

class BitUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        assert (0x5A5A5A5A & 0x0FF00FF0) == 173017680
        assert (0x12340000 | 0x5678) == 305419896
        assert (6 ^ 3) == 5 and ~0 == -1 and (1 << 4) == 16 and (256 >> 4) == 16
        # The registry rows: Int in, Int out, bit-exact above 2^24, and the
        # engine's 32-bit semantics (arithmetic shift, guarded counts).
        assert Engine.Core.Math.bitAnd(0x5A5A5A5A, 0x0FF00FF0) == 173017680
        assert Engine.Core.Math.bitOr(0x12340000, 0x5678) == 305419896
        assert Engine.Core.Math.bitXor(-1, 0x0F) == -16
        assert Engine.Core.Math.bitNot(5) == -6
        assert Engine.Core.Math.shiftLeft(3, 4) == 48
        assert Engine.Core.Math.shiftRight(-8, 1) == -4
        assert Engine.Core.Math.shiftRight(-1, 40) == -1
        assert type(Engine.Core.Math.bitAnd(1, 1)) is int
        Engine.World.Transform.setPosition(self.entity, 1.0, 0.0, 0.0)
)py";

TEST_CASE("ScriptContext: bitwise — Python's native operators AND the registry rows (Python)")
{
    // The bindings hand an Int across as PyLong (PyLong_AsLong / PyLong_FromLong,
    // no wrapper that could truncate or float it), so the operators and the
    // rows agree. A failed assert would surface as AssertionError in lastError
    // and fail on_start — the position write at the end is the "all passed".
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pybits", kPyBitwise, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "BitHero");
    auto id = ctx.createInstance("pybits", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const bool ok = ctx.callOnStart(id);
    INFO("lastError: " << ctx.lastError());
    REQUIRE(ok);
    CHECK(ctx.lastError().empty());
    CHECK(world.registry().get<TransformComponent>(e).position.x == doctest::Approx(1.0f));

    // Negative control: an assert that must fail DOES reach lastError, so the
    // green run above was the asserts passing, not the asserts being ignored.
    static const char* kPyBitwiseWrong = R"py(
import Engine
class Wrong(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        assert Engine.Core.Math.shiftRight(-8, 1) == 2147483644, "logical shift"
)py";
    REQUIRE(ctx.loadScript("pybitswrong", kPyBitwiseWrong, HE::ScriptLanguage::Python));
    auto e2  = makeEntity(world, "BitVillain");
    auto id2 = ctx.createInstance("pybitswrong", e2);
    REQUIRE(id2 != ScriptEngine::kInvalidInstance);
    CHECK_FALSE(ctx.callOnStart(id2));
    CHECK(ctx.lastError().find("AssertionError") != std::string::npos);
    CHECK(ctx.lastError().find("logical shift") != std::string::npos);
}

// Behavior that writes random-library results into its entity's position.
static const char* kPyRandom = R"py(
import Engine

class RandUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Engine.Core.Random.setSeed(5)
        x = 1.0 if Engine.Core.Random.chance(1.0) else 0.0   # always true
        y = Engine.Core.Random.range(2, 2)                   # degenerate → 2
        z = float(Engine.Core.Random.rangeInt(7, 7))         # degenerate → 7
        Engine.World.Transform.setPosition(self.entity, x, y, z)
)py";

TEST_CASE("ScriptContext: registry-driven Engine.Core.Random (Python)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyrand", kPyRandom, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "RandHero");
    auto id = ctx.createInstance("pyrand", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(1.0f));   // chance(1.0)
    CHECK(t.position.y == doctest::Approx(2.0f));   // range(2, 2)
    CHECK(t.position.z == doctest::Approx(7.0f));   // rangeInt(7, 7)
}

// Behavior that turns a mixer bus down. Nothing about it is observable from
// inside Python — the point is entirely on the C++ side of the boundary.
static const char* kPyAudio = R"py(
import Engine
import Engine

class BusUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Engine.Audio.Mixer.setVolume("SFX", 0.25)
        assert Engine.Audio.Mixer.volume("SFX") == 0.25
        # The Sound's rows are bound from the same registry; a missing one is an
        # AttributeError here, which fails on_start. Sound 0 is nobody, so the
        # answers are the neutral ones and nothing is touched.
        s = Engine.Sound(0)
        assert s.isPaused() is False
        assert s.pitch() == 1.0
        assert s.length() == 0.0
        s.pause()
        s.resume()
        s.setVolume(0.5)
        s.seek(1.0)
        # Two results: the Sound and whether it started (a path that is no asset).
        sound, ok = Engine.Audio.Playback.play("Sounds/missing.hasset")
        assert ok is False and int(sound) == 0
        # Layers: a list of paths in, a list of ids out, each made a Sound by hand.
        layers = Engine.Audio.Playback.playLayers(
            ["Engine/Audio/Weather/Thunder.hasset", "Sounds/missing.hasset"], 0, True)
        assert len(layers) == 2 and layers[0] != 0 and layers[1] == 0
        music = Engine.Sound(layers[0])
        assert music.isLooping() and music.volume() == 0
        music.fadeTo(0.5, 0)
        assert music.volume() == 0.5
        music.setLowPass(500)
        music.setBus("SFX")
        Engine.Audio.AudioBus("SFX").setLowPass(500)
        s.fadeOut(0)
)py";

TEST_CASE("PyScriptBackend: an audio call from Python reaches the host's engine")
{
    // The audio rows read Ctx::audio, and this plugin's Ctx used to be built out
    // of the three file-statics the backend is handed (world, physics, content) —
    // so every one of them was a no-op in Python, silently. It now reads the
    // host's services from the engine module, which is what makes this test
    // worth more than its Lua twin: ScriptContext::hostServices() is resolved
    // ACROSS THE MODULE BOUNDARY, out of a dylib loaded at run time, exactly as
    // hostQuitHandler() already was. A missing export would not fail the build.
    //
    // Headless mode is required, not incidental: Mixer.setVolume early-outs on
    // !isInitialized(), so an uninitialised engine answers 1.0 either way.
    HorizonWorld world;
    AudioEngine  audio;
    REQUIRE(audio.init(/*noDevice=*/true));
    REQUIRE(audio.createBus("SFX"));
    ContentManager cm;
    cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

    {
        ScriptContext ctx(world);
        ctx.setContentManager(&cm);
        ScriptContext::HostServices hs;
        hs.audio = &audio;
        ctx.setHostServices(std::move(hs));

        REQUIRE(ctx.loadScript("pyaudio", kPyAudio, HE::ScriptLanguage::Python));
        auto e  = makeEntity(world, "BusHero");
        auto id = ctx.createInstance("pyaudio", e);
        REQUIRE(id != ScriptEngine::kInvalidInstance);
        REQUIRE(ctx.callOnStart(id));

        // BEFORE THE CHANGE: the plugin's Ctx had audio == nullptr and this was
        // still 1.0 — a Python game with a full soundtrack and no sound.
        CHECK(audio.getBusRuntimeGain("SFX") == doctest::Approx(0.25f));
        CHECK(audio.getBusVolume("SFX") == doctest::Approx(1.0f));   // the project's fader untouched
        CHECK(audio.busVoiceCount("SFX") == 1);                      // the layer, moved there
    }
    CHECK(ScriptContext::hostServices().audio == nullptr);   // withdrawn with the context
    audio.shutdown();
}

// Behavior that reads the time + input snapshot into its entity's position.
static const char* kPyTimeInput = R"py(
import Engine

class TimeInputUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        dt = Engine.Core.Time.deltaTime()
        sp = 1.0 if Engine.Input.Keyboard.isDown(Engine.Input.Key.Space) else 0.0
        mx, my = Engine.Input.Mouse.position()
        Engine.World.Transform.setPosition(self.entity, dt, sp, mx)
)py";

TEST_CASE("ScriptContext: registry-driven Engine.Core.Time and Engine.Input (Python)")
{
    HE::impl::time::reset();
    HE::impl::time::advance(0.5f);
    HE::impl::input::setKeysDown({ "Space" });
    HE::impl::input::setMouse({ 7.0f, 8.0f }, { 0.0f, 0.0f }, 0u, { 0.0f, 0.0f });

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyti", kPyTimeInput, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "TimeInputHero");
    auto id = ctx.createInstance("pyti", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(0.5f));   // time.deltaTime()
    CHECK(t.position.y == doctest::Approx(1.0f));   // input.keyDown("Space")
    CHECK(t.position.z == doctest::Approx(7.0f));   // input.mousePosition().x
    HE::impl::input::clear();
}

TEST_CASE("ScriptContext: Lua and Python coexist without id collision")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pym", kMover,   HE::ScriptLanguage::Python));
    REQUIRE(ctx.loadScript("lm",  kLuaSetX, HE::ScriptLanguage::Lua));
    CHECK(ctx.loadedScriptCount() == 2);

    auto ePy  = makeEntity(world, "Py");
    auto eLua = makeEntity(world, "Lua");
    auto idPy  = ctx.createInstance("pym", ePy);
    auto idLua = ctx.createInstance("lm",  eLua);
    REQUIRE(idPy  != ScriptEngine::kInvalidInstance);
    REQUIRE(idLua != ScriptEngine::kInvalidInstance);
    CHECK(idPy != idLua);
    CHECK(ctx.instanceCount() == 2);

    REQUIRE(ctx.callOnStart(idPy));   // Python → (7,8,9)
    REQUIRE(ctx.callOnStart(idLua));  // Lua    → (3,0,0)
    CHECK(ctx.callOnUpdate(idPy, 0.5f)); // Python instance advances, Lua untouched

    CHECK(world.registry().get<TransformComponent>(ePy).position.x  == doctest::Approx(7.5f));
    CHECK(world.registry().get<TransformComponent>(eLua).position.x == doctest::Approx(3.0f));
}

TEST_CASE("ScriptContext: Python runtime error surfaces via lastError")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("boom", kRaises, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "E");
    auto id = ctx.createInstance("boom", e);
    CHECK_FALSE(ctx.callOnStart(id));
    CHECK(ctx.lastError().find("kaboom") != std::string::npos);
}

TEST_CASE("ScriptContext: a Python division by zero is a runtime error with type and line, not a silent inf")
{
	// Python raises ZeroDivisionError on its own; what is checked here is that
	// it arrives like any other handler error — `script:line: Type: text` in
	// lastError, which ScriptContext's HE_SCRIPT_CALL then logs and the
	// console maps back to the line (Thema 47, Schritte 4+5).
	static const char* kDivZero = R"py(
import Engine
class Div(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.q = 1.0 / 0.0
)py";
	HorizonWorld world;
	ScriptContext ctx(world);
	REQUIRE(ctx.loadScript("divzero", kDivZero, HE::ScriptLanguage::Python));
	auto e  = makeEntity(world, "E");
	auto id = ctx.createInstance("divzero", e);
	CHECK_FALSE(ctx.callOnStart(id));
	const std::string err = ctx.lastError();
	CHECK(err.find("ZeroDivisionError") != std::string::npos);
	CHECK(err.find("divzero:5:") != std::string::npos);   // the `1.0 / 0.0` line
}

TEST_CASE("ScriptContext: unloaded Python name falls back safely")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    // Nothing loaded: neither backend owns the name; must not crash.
    CHECK_FALSE(ctx.isScriptLoaded("ghost"));
    auto e  = makeEntity(world, "E");
    auto id = ctx.createInstance("ghost", e); // routes to Lua (default), fails cleanly
    CHECK(id == ScriptEngine::kInvalidInstance);
}

// ─── Regression tests for adversarial-review findings ────────────────────────

// #1: a valid str that fails strict UTF-8 (lone surrogate) must not crash the
// property scan (PyUnicode_AsUTF8 → NULL → std::string(NULL) was a strlen crash).
TEST_CASE("PyScriptBackend: non-UTF8 string property is skipped, not a crash")
{
    HorizonWorld world;
    PyBackend py(world);
    static const char* kSurrogate = R"py(
import Engine
class P(Engine.Scripting.Behavior):
    good = 5
    tag  = '\udce9'
)py";
    REQUIRE(py->loadScript("p", kSurrogate));
    auto defs = py->getScriptProperties("p");   // must return, not segfault
    bool hasGood = false, hasTag = false;
    for (auto& d : defs) { if (d.name == "good") hasGood = true; if (d.name == "tag") hasTag = true; }
    CHECK(hasGood);       // the encodable property survives
    CHECK_FALSE(hasTag);  // the un-encodable one is dropped
}

// #2: int class attributes outside int32 must clamp (not wrap to -1 via C cast)
// and must not leave a pending Python error.
TEST_CASE("PyScriptBackend: out-of-range int properties clamp instead of wrapping")
{
    HorizonWorld world;
    PyBackend py(world);
    static const char* kBigInts = R"py(
import Engine
class Q(Engine.Scripting.Behavior):
    big   = 10**40
    col   = 0xFFFFFFFF
    small = 7
)py";
    REQUIRE(py->loadScript("q", kBigInts));
    auto defs = py->getScriptProperties("q");
    auto find = [&](const char* n) -> const ScriptPropDef* {
        for (auto& d : defs) if (d.name == n) return &d; return nullptr;
    };
    REQUIRE(find("small")); CHECK(find("small")->defaultVal.i == 7);
    REQUIRE(find("col"));   CHECK(find("col")->defaultVal.i == std::numeric_limits<int>::max());
    REQUIRE(find("big"));   CHECK(find("big")->defaultVal.i == 0); // overflowed long long → 0, no wrap
    // A follow-up call proves no stale error leaked from the overflow.
    CHECK(py->getScriptProperties("q").size() == defs.size());
}

// #4: two entities sharing a moduleName across languages each route to their own
// backend when the caller passes the language (createInstance/isScriptLoaded 3-arg).
TEST_CASE("ScriptContext: same moduleName in two languages routes by language")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("shared", kLuaSetX, HE::ScriptLanguage::Lua));
    REQUIRE(ctx.loadScript("shared", kMover,   HE::ScriptLanguage::Python));
    CHECK(ctx.isScriptLoaded("shared", HE::ScriptLanguage::Lua));
    CHECK(ctx.isScriptLoaded("shared", HE::ScriptLanguage::Python));

    auto eL = makeEntity(world, "L");
    auto eP = makeEntity(world, "P");
    auto idL = ctx.createInstance("shared", eL, HE::ScriptLanguage::Lua);
    auto idP = ctx.createInstance("shared", eP, HE::ScriptLanguage::Python);
    REQUIRE(idL != ScriptEngine::kInvalidInstance);
    REQUIRE(idP != ScriptEngine::kInvalidInstance);
    CHECK(idL != idP);

    REQUIRE(ctx.callOnStart(idL));  // Lua kLuaSetX  → x = 3
    REQUIRE(ctx.callOnStart(idP));  // Python kMover → (7,8,9)
    CHECK(world.registry().get<TransformComponent>(eL).position.x == doctest::Approx(3.0f));
    CHECK(world.registry().get<TransformComponent>(eP).position.x == doctest::Approx(7.0f));
    CHECK(world.registry().get<TransformComponent>(eP).position.z == doctest::Approx(9.0f));
}

// #1b: hotReload must route by language too — a name loaded in both backends
// would otherwise send (e.g.) Lua source to the Python backend and silently fail.
TEST_CASE("ScriptContext: hotReload routes by language when a name exists in both")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("dup", kLuaSetX, HE::ScriptLanguage::Lua));    // Lua onStart → x=3
    REQUIRE(ctx.loadScript("dup", kMover,   HE::ScriptLanguage::Python)); // Py on_start → (7,8,9)

    auto eL = makeEntity(world, "L");
    auto eP = makeEntity(world, "P");
    auto idL = ctx.createInstance("dup", eL, HE::ScriptLanguage::Lua);
    auto idP = ctx.createInstance("dup", eP, HE::ScriptLanguage::Python);
    REQUIRE(idL != ScriptEngine::kInvalidInstance);
    REQUIRE(idP != ScriptEngine::kInvalidInstance);

    // Reload the LUA "dup" → x=9. Name-only routing (Python-first) would send this
    // Lua source to the Python backend and fail; language routing sends it to Lua.
    static const char* kLuaV2 =
        "local M={}\nfunction M.onBeginPlay(self) Engine.World.Transform.setPosition(self.entity, 9,0,0) end\nreturn M\n";
    CHECK(ctx.hotReloadScript("dup", kLuaV2, HE::ScriptLanguage::Lua));

    static const char* kPyV2 = R"py(
import Engine
class Mover(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Engine.World.Transform.setPosition(self.entity, 42.0, 0.0, 0.0)
)py";
    CHECK(ctx.hotReloadScript("dup", kPyV2, HE::ScriptLanguage::Python));

    REQUIRE(ctx.callOnStart(idL));  // Lua v2  → x = 9
    REQUIRE(ctx.callOnStart(idP));  // Py  v2  → x = 42
    CHECK(world.registry().get<TransformComponent>(eL).position.x == doctest::Approx(9.0f));
    CHECK(world.registry().get<TransformComponent>(eP).position.x == doctest::Approx(42.0f));
}

// #3: an instance finalizer that calls physics must be safe even when the
// PhysicsWorld was freed before the backend is destroyed (g_physics nulled first).
// A hard failure here needs ASAN; without it this still asserts no crash.
TEST_CASE("PyScriptBackend: finalizer touching freed physics during teardown is safe")
{
    HorizonWorld world;
    auto e  = makeEntity(world, "E");
    PyBackend py(world);

    static const char* kFinalizer = R"py(
import Engine
class F(Engine.Scripting.Behavior):
    def __del__(self):
        Engine.Physics.Body.setVelocity(self.entity, Engine.Vec3(1.0, 2.0, 3.0))
        Engine.Physics.Body.hasBody(self.entity)
)py";
    REQUIRE(py->loadScript("f", kFinalizer));
    {
        PhysicsWorld phys; phys.initialize(world);
        py->setPhysicsWorld(&phys);
        py->createInstance("f", static_cast<uint32_t>(e));
    } // phys destroyed here → g_physics now dangles
    py.reset(); // backend dtor runs the finalizer; must not touch freed physics
    CHECK(true);
}

// NOTE: the #endif used to sit HERE, above a test case that constructs a
// PyBackend — so a build without CPython would have failed to compile this file
// rather than skipping it. It closes at the end of the file now.

TEST_CASE("PyScriptBackend: Engine.Scripting.HorizonCode enums constants + structs constructors, Engine.Scripting.Behavior")
{
    // User-defined types bootstrap from the TypeRegistry at backend creation.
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
        stats.fields = { hp, w };
    }
    reg.registerStruct(stats);

    {
        HorizonWorld world;
        PyBackend py(world);
        // Report through the entity transform (the harness's readback channel):
        // x = the Bow constant, y = the constructed struct's hp default, z = 1
        // when __type round-trips.
        static const char* kSrc = R"(
import Engine
HC = Engine.Scripting.HorizonCode
class Reporter(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        s = HC.structs.PlayerStats()
        ok = 1.0 if s["__type"] == "Content/T/PlayerStats.hasset" and isinstance(self.entity, Engine.Entity) else 0.0
        Engine.World.Transform.setPosition(self.entity, float(HC.enums.Weapon.Bow), s["hp"], ok)
)";
        REQUIRE(py->loadScript("reporter", kSrc));
        auto e  = makeEntity(world, "Hero");
        auto id = py->createInstance("reporter", static_cast<uint32_t>(e));
        REQUIRE(id != IScriptBackend::kInvalidInstance);
        REQUIRE(py->callOnStart(id));
        const auto& t = world.registry().get<TransformComponent>(e);
        CHECK(t.position.x == doctest::Approx(7.0f));
        CHECK(t.position.y == doctest::Approx(100.0f));
        CHECK(t.position.z == doctest::Approx(1.0f));
    }

    reg.removeType(weapon.assetPath);
    reg.removeType(stats.assetPath);
}

TEST_CASE("PyScriptBackend: Set and Map fields cross into Python and back, in order")
{
    // Python needs no `__keys` sidecar the way Lua does: a dict is
    // insertion-ordered by the language, so a map's order survives the round
    // trip exactly. A Set crosses as a LIST, not a `set` — a `set` would throw
    // the order away, which is the one thing the container promises to keep.
    namespace save = HE::impl::save;
    using P = HorizonCode::PinType;
    using CK = HorizonCode::ContainerKind;
    using V = HorizonCode::Value;
    auto& reg = HE::TypeRegistry::instance();
    const char* kBag = "Content/T/PyBag.hasset";
    const auto root = std::filesystem::temp_directory_path() / "he_py_ctr_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    HE::impl::fs::setSandboxRoot(root.string());
    save::close();

    HE::StructDef bag;
    bag.name = "PyBag"; bag.assetPath = kBag;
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
        a.name = "PyBagTemplate"; a.path = "mem://py_bag_tpl";
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        save::setDefaultTemplate("mem://py_bag_tpl");
    }
    REQUIRE(save::create("pybag", &cm));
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
        PyBackend py(world);
        // x = 1 when the set arrived as an ordered list, y = 1 when the dict
        // iterated in insertion order (NOT alphabetically), z = its first value.
        static const char* kSrc = R"(
import Engine
class Bagger(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        b = Engine.Storage.SaveGame.structValue("bag")
        ordered = 1.0 if b["tags"] == ["zeta", "alpha"] else 0.0
        keys = list(b["ammo"].keys())
        keyorder = 1.0 if keys == ["zeta", "alpha"] else 0.0
        first = float(b["ammo"]["zeta"])
        b["tags"].append("zeta")   # a duplicate — the set drops it
        b["tags"].append("mid")
        b["ammo"]["omega"] = 5
        Engine.Storage.SaveGame.setStruct("bag", b)
        Engine.World.Transform.setPosition(self.entity, ordered, keyorder, first)
)";
        REQUIRE(py->loadScript("bagger", kSrc));
        auto e  = makeEntity(world, "Bag");
        auto id = py->createInstance("bagger", static_cast<uint32_t>(e));
        REQUIRE(id != IScriptBackend::kInvalidInstance);
        REQUIRE(py->callOnStart(id));
        const auto& t = world.registry().get<TransformComponent>(e);
        CHECK(t.position.x == doctest::Approx(1.0f));
        CHECK(t.position.y == doctest::Approx(1.0f));
        CHECK(t.position.z == doctest::Approx(9.0f));
    }

    const V back = save::getStructV("bag");
    REQUIRE(back.items.size() == 2);
    CHECK(back.items[0].kind() == CK::Set);
    REQUIRE(back.items[0].items.size() == 3);          // "zeta" appended twice, kept once
    CHECK(back.items[0].items[0].s == "zeta");
    CHECK(back.items[0].items[1].s == "alpha");
    CHECK(back.items[0].items[2].s == "mid");
    CHECK(back.items[1].kind() == CK::Map);
    REQUIRE(back.items[1].keys.size() == 3);
    CHECK(back.items[1].keys[0].s == "zeta");          // dict insertion order,
    CHECK(back.items[1].keys[1].s == "alpha");         // straight through
    CHECK(back.items[1].keys[2].s == "omega");
    CHECK(back.items[1].items[2].i == 5);

    save::close();
    save::setDefaultTemplate("");
    reg.removeType(kBag);
    std::filesystem::remove_all(root, ec);
}

// The Python half of "the application groups reach both text languages" (the Lua
// half lives in test_scripting_binding.cpp). Same nine, same one function
// each, same reason for checking presence rather than effect. (json, datetime
// and timer moved to Engine.Core, which the last line reaches.)
static const char* kPyAppGroups = R"py(
import Engine

class AppGroups(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        # (widget, theme and dialog are Engine.UI.* now, prefs and db
        # Engine.Storage.*, reached by path.)
        # clipboard, process, print and window are Engine.Platform.* now.
        names = [('Clipboard', 'hasText'),
                 ('Process', 'which'),
                 ('Printing', 'isAvailable'), ('Window', 'open')]
        found = 0
        for g, f in names:
            ns = getattr(Engine.Platform, g, None)
            if ns is not None and callable(getattr(ns, f, None)):
                found += 1
        found += callable(Engine.Storage.Prefs.has) + callable(Engine.Storage.Database.Connection.lastError)
        Engine.World.Transform.setPosition(self.entity, found,
                            Engine.Core.Json.number('{"a":42}', 'a', 0), 0)
)py";

// Engine.Storage in Python (Storage.md): Prefs by key, a database that takes and
// gives lists and dicts, the FileWatch and Save handles as their classes.
static const char* kPyStorage = R"py(
import Engine

class Store(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        P = Engine.Storage.Prefs
        P.setString('k', 'v')
        a = 1.0 if P.string('k') == 'v' and P.has('k') and P.number('k', 3.0) == 3.0 else 0.0
        db = Engine.Storage.Database.open('py.db')
        db.execute('CREATE TABLE t(n INTEGER, s TEXT)')
        db.execute('INSERT INTO t VALUES(?, ?)', [41, 'x'])
        rows = db.query('SELECT n, s FROM t WHERE n > ?', [40])
        b = float(rows[0]['n']) if isinstance(rows, list) and rows[0]['s'] == 'x' else -1.0
        b += 100.0 * db.lastInsertId()
        db.close()
        w = Engine.Storage.FileSystem.watch('../outside')
        s = Engine.Storage.SaveGame.create('nosuchtemplate')
        c = 1.0 if isinstance(w, Engine.FileWatch) and not w.isValid() else 0.0
        c += 2.0 if isinstance(s, Engine.Save) and not s.isValid() else 0.0
        Engine.World.Transform.setPosition(self.entity, a, b, c)
)py";

TEST_CASE("ScriptContext: Engine.Storage reaches Python")
{
    const auto root = std::filesystem::temp_directory_path() / "he_py_storage_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    const std::string oldRoot = HE::impl::fs::sandboxRoot();
    HE::impl::fs::setSandboxRoot(root.string());
    const HE::impl::perm::Grants before = HE::impl::perm::get();
    HE::impl::perm::Grants g = before; g.files = true;
    HE::impl::perm::set(g);

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("store", kPyStorage, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "Store");
    auto id = ctx.createInstance("store", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    INFO("python said: " << ctx.lastError());
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(1.0f));
    CHECK(t.position.y == doctest::Approx(141.0f));   // the row, and lastInsertId 1
    CHECK(t.position.z == doctest::Approx(3.0f));

    HE::impl::db::closeAll();
    HE::impl::prefs::flush();
    HE::impl::perm::set(before);
    HE::impl::fs::setSandboxRoot(oldRoot);
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("ScriptContext: the application groups reach Python")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pygroups", kPyAppGroups, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "GroupHero");
    auto id = ctx.createInstance("pygroups", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    const auto& t = world.registry().get<TransformComponent>(e);
    // BEFORE THE CHANGE: 0 — bootstrapEngineApiGroups skipped every one of
    // their rows, exactly as the Lua side did.
    CHECK(t.position.x == doctest::Approx(6.0f));
    CHECK(t.position.y == doctest::Approx(42.0f));   // …and Engine.Core.Json dispatches
}

// The Python half of the datetime precision probe (Lua: test_scripting_binding).
// A transform carries floats, so the script does the comparing itself and only
// hands out small numbers: the drift against time.time() and two match flags.
static const char* kPyDatetimePrecision = R"py(
import time, Engine

class DtProbe(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        T = 1758800007  # float(T) would be 1758800000: second 20, not 27
        want = time.localtime(T).tm_sec
        sec_ok = 1 if Engine.Core.DateTime.second(T) == want else 0
        fmt_ok = 1 if Engine.Core.DateTime.format(float(T), '%S') == '%02d' % want else 0
        drift = abs(Engine.Core.DateTime.now() - time.time())
        Engine.World.Transform.setPosition(self.entity, sec_ok, fmt_ok, drift)
)py";

TEST_CASE("ScriptContext: Engine.Core.DateTime keeps whole seconds in Python")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pydt", kPyDatetimePrecision, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "DtHero");
    auto id = ctx.createInstance("pydt", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    const auto& t = world.registry().get<TransformComponent>(e);
    // BEFORE THE CHANGE: 0, 0 and a drift of up to 64 s.
    CHECK(t.position.x == doctest::Approx(1.0f));
    CHECK(t.position.y == doctest::Approx(1.0f));
    // now() is whole seconds, time.time() is not — up to 1 s apart legitimately.
    CHECK(t.position.z <= 2.0f);
}

// ─── Input actions and timers ───────────────────────────────────────────────
// The events a Player graph gets as Input.<Action>.*, and the timer
// callback, delivered through the SAME ScriptContext door the apps use. Each
// handler writes what it heard into the transform, which the test can read
// without a second channel into the interpreter.
static const char* kPyInputEcho = R"py(
import Engine

class Ears(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.log = ""
        self.axis = 0.0
        self.ax = 0.0
        self.ay = 0.0
        self.timer = 0
    # Input events carry the player first, as its Engine.Player object.
    def onInputPressed(self, player, action):
        self.log += "+" + action + str(int(player)) + ("P" if isinstance(player, Engine.Player) else "?")
    def onInputReleased(self, player, action):
        self.log += "-" + action
    def onInputAxis(self, player, action, value):
        self.axis = value
    def onInputAxis2D(self, player, action, x, y):
        self.ax = x
        self.ay = y
    # Backlog C item 22: onTimer (camelCase like every public event) with an Engine.Timer.
    def onTimer(self, timer):
        assert isinstance(timer, Engine.Timer), timer
        self.timer = int(timer)
    def onTick(self, dt):
        # x = how many edges were heard, y = the axis, z = the timer handle
        Engine.World.Transform.setPosition(self.entity, float(len(self.log)),
                            self.axis + self.ax * 10.0 + self.ay * 100.0,
                            float(self.timer))
)py";

TEST_CASE("ScriptContext: input actions and timers reach a Python instance")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("ears", kPyInputEcho, HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "Ears");
    auto id = ctx.createInstance("ears", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    using HorizonCode::Value;
    // As PlayerHost sends it: a Ref typed as the Player handle.
    Value player = Value::ofRef(7);
    player.typeName = "handle:Player";
    CHECK(ctx.callRpc(id, "onInputPressed", { player, Value::ofString("Jump") }));
    CHECK(ctx.callRpc(id, "onInputReleased", { player, Value::ofString("Jump") }));
    CHECK(ctx.callRpc(id, "onInputAxis", { player, Value::ofString("Move"), Value::ofFloat(0.5f) }));
    CHECK(ctx.callRpc(id, "onInputAxis2D", { player, Value::ofString("Look"), Value::ofFloat(0.25f),
                                             Value::ofFloat(0.75f) }));
    CHECK(ctx.callRpc(id, "onTimer", { HorizonCode::timerValue(17) }));
    CHECK(ctx.lastError().empty());
    REQUIRE(ctx.callOnUpdate(id, 0.0f));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(12.0f));     // "+Jump7P-Jump"
    CHECK(t.position.y == doctest::Approx(0.5f + 2.5f + 75.0f));
    CHECK(t.position.z == doctest::Approx(17.0f));

    // A script without the handlers does not claim the call (callRpc answers
    // false), and nothing fails — this is what lets the pump fire at EVERY instance.
    REQUIRE(ctx.loadScript("deaf", kSpeedEcho, HE::ScriptLanguage::Python));
    auto d = ctx.createInstance("deaf", makeEntity(world, "Deaf"));
    CHECK_FALSE(ctx.callRpc(d, "onInputPressed", { player, Value::ofString("Jump") }));
    CHECK_FALSE(ctx.callRpc(d, "onTimer", { HorizonCode::timerValue(1) }));
    CHECK_FALSE(ctx.callRpc(d, "onCheatDetected", { HorizonCode::antiCheatReportValue(1) }));
}

// ─── Widget events, AudioBus, and a raising handler (backlog A) ─────────────
// A widget's events reach a Python instance as Lua's do (WidgetScriptEvents):
// the sender an Engine.WidgetElement, the payload after it. A handler that
// raises is logged by ScriptContext::callRpc, not swallowed.
static const char* kPyWidgetEars = R"py(
import Engine

class Menu(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.score = 0.0
        bus = Engine.Audio.AudioBus("Master")
        if bus.name() == "Master" and bus.isValid() and not Engine.Audio.AudioBus("Nope").isValid():
            self.score += 1000.0
    def onTextChanged(self, element, text):
        if isinstance(element, Engine.WidgetElement) and text == "hi":
            self.score += int(element)
    def onAnimationFinished(self, element, prop):
        self.score += 100.0 * prop
    def onDismissed(self, widget):
        if isinstance(widget, Engine.Widget) and int(widget) == 42:
            self.score += 0.5
    def onClipFinished(self, widget, clip):
        if isinstance(widget, Engine.Widget) and clip == "Intro":
            self.score += 20.0
    def onDrop(self, element, payload):
        raise RuntimeError("drop handler broke")
    def onTick(self, dt):
        Engine.World.Transform.setPosition(self.entity, self.score, 0.0, 0.0)
)py";

TEST_CASE("ScriptContext: widget events, AudioBus and a raising handler in Python")
{
    (void)HE::impl::registry();
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("menu", kPyWidgetEars, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "Menu");
    auto id = ctx.createInstance("menu", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    const ScriptContext::InstanceMap instances{ { static_cast<uint32_t>(e), id } };

    using HorizonCode::Value;
    // The instance owns widget 42 (it made it); events of a widget nobody's script
    // made (owner 0) reach it not at all (backlog B item 33).
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 7u, "OnTextChanged", Value::ofString("hi"));
    WidgetScriptEvents::deliver(&ctx, instances, 0, 42, 7u, "OnTextChanged", Value::ofString("hi"));
    Value prop = Value::ofInt(3);
    prop.type = HorizonCode::PinType::Enum;
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 7u, "OnAnimationFinished", HorizonCode::eventArgs({ prop }));
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 0u, "OnDismissed", Value{});
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 0u, "OnClipFinished", Value::ofString("Intro"));
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 7u, "OnTimer", Value::ofInt(1));   // not a widget event: ignored

    static std::vector<std::string> logged;
    logged.clear();
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
    { if (r.message && std::string(r.message).find("onDrop") != std::string::npos) logged.push_back(r.message); }, nullptr);
    WidgetScriptEvents::deliver(&ctx, instances, id, 42, 7u, "OnDrop", Value::ofString("card"));
    HE::Log::removeSink(sink);
    REQUIRE_FALSE(logged.empty());
    CHECK(logged[0].find("drop handler broke") != std::string::npos);

    REQUIRE(ctx.callOnUpdate(id, 0.0f));
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(1000.0f + 7.0f + 300.0f + 0.5f + 20.0f));
}

// ─── Anti-cheat: the event and Engine.Net.AntiCheat reach Python ────────────
// The plan's own Python example (docs/anti-cheat-plan.md §4.3) in the public
// form: onCheatDetected gets an Engine.AntiCheatReport, its members read it,
// respond overrules the policy from inside the handler. The host has a service
// and no session, so the observation is reported on its connection (a Player
// needs a roster: test_net_rpc.cpp). The handler writes what it read into the
// transform, the one channel this test has back out of the interpreter.
static const char* kPyCheatHandler = R"py(
import Engine

class Warden(Engine.Scripting.Behavior):
    def onCheatDetected(self, report):
        AC = Engine.Net.AntiCheat
        level = report.level()
        rule = report.rule()
        handle = 1.0 if isinstance(report, Engine.AntiCheatReport) else 0.0
        if level >= AC.AntiCheatLevel.Confirmed and AC.isEnabled():
            report.respond(AC.AntiCheatResponse.Flag)   # instead of the policy
        # x = level, y = 10 * handle + the player (none without a roster), z = length of the rule name
        Engine.World.Transform.setPosition(self.entity, float(level), 10.0 * handle + int(report.player()),
                                           float(len(rule)))
)py";

TEST_CASE("ScriptContext: OnCheatDetected reaches a Python instance as an AntiCheatReport")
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
    REQUIRE(ctx.loadScript("warden", kPyCheatHandler, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "Warden");
    auto id = ctx.createInstance("warden", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    // The observation from the engine side; the readers go through the same
    // host the Python module resolved from the published services.
    svc.setPlayerLabel(5, "Mallory");
    svc.report(5, "Sight", 25.0f, "through a wall");
    int fired = 0;
    const AntiCheatEvents::InstanceMap instances{ { static_cast<uint32_t>(e), id } };
    host.setEventSink([&](int reportId, const HE::AntiCheat::Report& r) {
        fired = reportId;
        AntiCheatEvents::dispatch(reportId, r, nullptr, &world, nullptr, nullptr, &ctx, &instances);
    });
    REQUIRE(host.pump() == 1);
    REQUIRE(fired != 0);

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(2.0f));   // Confirmed
    CHECK(t.position.y == doctest::Approx(10.0f));  // an Engine.AntiCheatReport; no roster, no player
    CHECK(t.position.z == doctest::Approx(5.0f));   // "Sight"
    host.flush();
    CHECK(host.isFlagged(5));
    CHECK(host.stats().kicked == 0);

    ctx.setHostServices({});
}

// ─── Storage.FileSystem's event and the entity's anti-cheat view, in Python ──
// onFileChanged(self, path) reaches a Python instance through the same
// StorageEvents::dispatch both applications call; entity.net().expectDisplacement
// lands in the anti-cheat as the one-shot allowance of that entity's network id.
static const char* kPyStorageAndDash = R"py(
import Engine

class Courier(Engine.Scripting.Behavior):
    def watch(self):
        Fs = Engine.Storage.FileSystem
        Fs.makeDirectory('pynotes')
        self.w = Fs.watch('pynotes')
        Engine.World.Transform.setPosition(self.entity, 0.0, 1.0 if self.w.isValid() else 0.0, 0.0)
    def touch(self):
        Engine.Storage.FileSystem.writeText('pynotes/seen.txt', 'x')
    def dash(self):
        Engine.Entity(self.entity).net().expectDisplacement(50.0)
    def onFileChanged(self, path):
        # x = how many changes, z = 1 when the path is the one written
        p = Engine.World.Transform.position(self.entity)
        Engine.World.Transform.setPosition(self.entity, p.x + 1.0, p.y, 1.0 if path == 'pynotes/seen.txt' else 0.0)
)py";

TEST_CASE("ScriptContext: onFileChanged and entity.net().expectDisplacement from Python")
{
    namespace fsys = std::filesystem;
    const fsys::path root = fsys::temp_directory_path() / "he_py_storage_events";
    std::error_code ec;
    fsys::remove_all(root, ec);
    const std::string oldRoot = HE::impl::fs::sandboxRoot();
    HE::impl::fs::setSandboxRoot(root.string());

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
    REQUIRE(ctx.loadScript("courier", kPyStorageAndDash, HE::ScriptLanguage::Python));
    auto e = makeEntity(world, "Courier");
    world.registry().emplace_or_replace<NetworkComponent>(e).netId = 7;
    auto id = ctx.createInstance("courier", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    const StorageEvents::InstanceMap instances{ { static_cast<uint32_t>(e), id } };
    const auto& t = world.registry().get<TransformComponent>(e);

    // The watch, a baseline scan, the write, and the change arrives once.
    REQUIRE(ctx.callRpc(id, "watch", {}));
    CHECK(t.position.y == doctest::Approx(1.0f));   // a valid FileWatch
    StorageEvents::dispatch(1.1, nullptr, &world, &ctx, &instances);
    REQUIRE(ctx.callRpc(id, "touch", {}));
    for (int i = 0; i < 3 && t.position.x < 0.5f; ++i) StorageEvents::dispatch(1.1, nullptr, &world, &ctx, &instances);
    CHECK(t.position.x == doctest::Approx(1.0f));
    CHECK(t.position.z == doctest::Approx(1.0f));

    // The allowance: a 40-unit move of net id 7 passes once, the same move again does not.
    REQUIRE(ctx.callRpc(id, "dash", {}));
    HE::AntiCheat::MoveCheck move;
    move.netId = 7;
    move.after = glm::vec3(40.0f, 0.0f, 0.0f);
    move.deltaTime = 0.1f;
    move.limits.maxSpeed = 1.0f;
    CHECK(svc.postApply(5, move));
    CHECK_FALSE(svc.postApply(5, move));

    ctx.setHostServices({});
    HE::impl::fs::clearWatches();
    HE::impl::fs::setSandboxRoot(oldRoot);
    fsys::remove_all(root, ec);
}

// ─── Platform's events reach Python (PlatformEvents, as the hosts call it) ───
static const char* kPyShell = R"py(
import Engine

class Shell(Engine.Scripting.Behavior):
    def onTrayItem(self, id):
        self.tray = id
    def onMenuItem(self, id):
        self.menu = id
    def onWindowClosed(self, window):
        # x = the window id, y = 1 when it is an Engine.Window
        Engine.World.Transform.setPosition(self.entity, float(int(window)), 1.0 if isinstance(window, Engine.Window) else 0.0, 0.0)
    def onWindowFocusChanged(self, focused):
        p = Engine.World.Transform.position(self.entity)
        ok = getattr(self, 'tray', '') == 'open' and getattr(self, 'menu', '') == 'save'
        Engine.World.Transform.setPosition(self.entity, p.x, p.y, (2.0 if ok else 0.0) + (1.0 if focused else 0.0))
    def onLanguageChanged(self, language):
        p = Engine.World.Transform.position(self.entity)
        Engine.World.Transform.setPosition(self.entity, p.x, 5.0 if language == 'en' and Engine.Localization.language() == 'en' else 0.0, p.z)
)py";

TEST_CASE("ScriptContext: Platform's tray, menu, window and focus events reach a Python instance")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("shell", kPyShell, HE::ScriptLanguage::Python));
    auto e = makeEntity(world, "Shell");
    auto id = ctx.createInstance("shell", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));
    const PlatformEvents::InstanceMap instances{ { static_cast<uint32_t>(e), id } };
    PlatformEvents::trayItem("open", nullptr, &ctx, &instances);
    PlatformEvents::menuItem("save", nullptr, &ctx, &instances);
    PlatformEvents::windowClosed(7, nullptr, &ctx, &instances);
    PlatformEvents::focusChanged(false, &ctx, &instances);
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(7.0f));
    CHECK(t.position.y == doctest::Approx(1.0f));
    CHECK(t.position.z == doctest::Approx(2.0f));   // tray + menu heard, focus lost

    HE::loc::setTables({ HE::loc::Table{ { "de", "en" }, { { "k", { "Ja", "Yes" } } } } });
    GameInstanceHost game;
    game.setGraph("");
    game.fireInit();
    HE::loc::chooseLanguage({ "en" });
    CHECK(PlatformEvents::language(game, &ctx, &instances));
    CHECK(world.registry().get<TransformComponent>(e).position.y == doctest::Approx(5.0f));
    HE::loc::setTables({});
}

// ─── Platform's functions reach the host from Python ─────────────────────────
// The Lua twin is in test_engine_api_modules.cpp, held to the same expected list
// (PlatformHostRecorder). The plugin reads HostServices across the module
// boundary, so this is the case that proves bindCtx crosses it.
static const char* kPyPlatformHost = R"py(
import Engine

class PlatformUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        P = Engine.Platform
        W = P.Window
        m = W.main()
        m.setTitle("Notes")
        m.setSize(Engine.Vec2(800, 600))
        assert m.size().x == 1280
        t = W.open("Tools", Engine.Vec2(400, 300))
        assert t.isValid() and int(t) == 7
        t.setTitle("Palette")
        t.setSize(Engine.Vec2(640, 480))
        assert t.size().x == 400
        t.close()
        W.minimize()
        W.setMaximized(True)
        assert W.isMaximized() is True
        P.App.requestRedraw()
        P.App.holdLoadingScreen(True)
        P.App.setLoadingProgress(0.5)
        P.App.holdLoadingScreen(False)
        P.App.setAutostart(True)
        assert P.App.isAutostartEnabled() is True
        P.Tray.show("Tip")
        P.Tray.addItem("show", "Show")
        P.Tray.clearMenu()
        P.Tray.hide()
        P.Menu.add("file", "File")
        P.Menu.addItem("file", "save", "Save", "Ctrl+S")
        P.Menu.addSeparator("file")
        P.Menu.setItemEnabled("save", True)
        P.Menu.setItemChecked("save", True)
        assert P.Menu.isItemEnabled("save") is True
        assert P.Menu.isItemChecked("save") is True
        P.Menu.clear()
        assert P.Notification.isAvailable() is True
        assert P.Notification.show("Hi", "Body") is True
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Platform's window, tray, menu, notification and autostart reach the host (Python)")
{
    PlatformHostRecorder host;
    HE::impl::perm::set({ false, true, false });   // setAutostart needs "Run other programs"
    HorizonWorld world;
    ScriptContext ctx(world);
    {
        ScriptContext::HostServices hs;
        hs.bindCtx = host.binder();
        ctx.setHostServices(std::move(hs));
    }
    REQUIRE(ctx.loadScript("pyplatformhost", kPyPlatformHost, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "PlatformHero");
    auto id = ctx.createInstance("pyplatformhost", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const bool started = ctx.callOnStart(id);
    INFO("python said: " << ctx.lastError());
    REQUIRE(started);
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));   // the asserts ran
    CHECK(host.log == PlatformHostRecorder::expected());
    ctx.setHostServices({});
    HE::impl::perm::set({});
}

// ─── The session's lifecycle reaches Python ──────────────────────────────────
// docs/gameplay-replication-plan.md §7.4. The six events go through ONE backend
// method with a kind, so the hook NAMES live in a hand-written table
// in PyScriptBackend.cpp — and a typo there is silent: the hook never fires and
// nothing says so. The handler writes what it saw into the transform, the one
// channel this file has back out of the interpreter.
static const char* kPyNetHandler = R"py(
import Engine

class Lobby(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.joined = -1
        self.left = -1
        self.reason = -1
        self.noarg = 0
    def onPlayerJoined(self, player):
        self.joined = player
        self._report()
    def onPlayerLeft(self, player):
        self.left = player
        self._report()
    def onConnected(self):
        self.noarg += 1
        self._report()
    def onDisconnected(self, reason):
        self.reason = reason
        self._report()
    def onSessionStarted(self):
        self.noarg += 1
        self._report()
    def onSessionEnded(self):
        self.noarg += 1
        self._report()
    def _report(self):
        # x = who joined, y = the disconnect reason, z = how many no-arg hooks ran
        Engine.World.Transform.setPosition(self.entity, float(self.joined), float(self.reason),
                            float(self.noarg))
)py";

TEST_CASE("ScriptContext: the session's six events reach a Python instance under their own names")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("lobby", kPyNetHandler, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "Lobby");
    auto id = ctx.createInstance("lobby", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    // The two that carry a PlayerId, the one that carries a reason code, and
    // the three that carry nothing. Pushing an argument at a no-arg hook would
    // be a TypeError inside the interpreter, which is what the three no-arg
    // calls below are really checking.
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::PlayerJoined,   4));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::PlayerLeft,     4));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::Connected,      0));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::Disconnected,   3));   // Rejected
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::SessionStarted, 0));
    CHECK(ctx.callOnNetEvent(id, NetScriptEvent::SessionEnded,   0));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(4.0f));   // onPlayerJoined saw the id
    CHECK(t.position.y == doctest::Approx(3.0f));   // onDisconnected saw the reason
    CHECK(t.position.z == doctest::Approx(3.0f));   // all three no-arg hooks ran

    // A script without the handlers is a no-op success, like every other
    // optional callback — which is what lets the dispatcher fire at EVERY
    // instance without asking first.
    REQUIRE(ctx.loadScript("netdeaf", kSpeedEcho, HE::ScriptLanguage::Python));
    auto d = ctx.createInstance("netdeaf", makeEntity(world, "Deaf"));
    CHECK(ctx.callOnNetEvent(d, NetScriptEvent::PlayerJoined, 1));
    CHECK(ctx.callOnNetEvent(d, NetScriptEvent::SessionEnded, 0));
}

// ─── OnRep reaches Python, with the old value ────────────────────────────────
// docs/gameplay-replication-plan.md §6.4. The handler's NAME is composed from
// the variable's (onRep_<name>), and its argument is a HorizonCode::Value that
// may be a struct or a map — so it crosses as the same dict/list shape every
// other value takes at this boundary (pyFieldValueToObj), rather than through a
// second marshaller written for this path.
static const char* kPyRepHandler = R"py(
import Engine

class Door(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.old_health = -1
        self.old_slot = -1
        self.calls = 0
    def onRep_health(self, old):
        self.old_health = old
        self.calls += 1
        self._report()
    def onRep_loadout(self, old):
        # A struct arrives as a dict keyed by field name.
        self.old_slot = old["slot"]
        self.calls += 1
        self._report()
    def _report(self):
        Engine.World.Transform.setPosition(self.entity, float(self.old_health), float(self.old_slot),
                            float(self.calls))
)py";

TEST_CASE("ScriptContext: OnRep reaches a Python instance under onRep_<name>, with the old value")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("door", kPyRepHandler, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "Door");
    auto id = ctx.createInstance("door", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(id));

    CHECK(ctx.callOnRep(id, "health", HorizonCode::Value::ofInt(42)));

    // The field NAMES come from the registered definition, not from anything
    // this call knows — which is what proves the value took the ordinary
    // boundary path rather than a second one written for OnRep.
    auto& reg = HE::TypeRegistry::instance();
    HE::StructDef def;
    def.name = "PyRepLoadout"; def.assetPath = "Content/T/PyRepLoadout.hasset";
    { HE::StructField slot; slot.name = "slot"; slot.type = HorizonCode::PinType::Int;
      def.fields = { slot }; }
    reg.registerStruct(def);

    HorizonCode::Value loadout;
    loadout.type     = HorizonCode::PinType::Struct;
    loadout.typeName = def.assetPath;
    loadout.items    = { HorizonCode::Value::ofInt(3) };
    CHECK(ctx.callOnRep(id, "loadout", loadout));

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(42.0f));   // onRep_health saw the old value
    CHECK(t.position.z == doctest::Approx(2.0f));    // both handlers ran

    // The name is used verbatim after the prefix, so a differently-cased
    // variable is a different handler and calls nothing here.
    CHECK(ctx.callOnRep(id, "Health", HorizonCode::Value::ofInt(99)));
    CHECK(t.position.x == doctest::Approx(42.0f));   // unchanged
    CHECK(t.position.z == doctest::Approx(2.0f));

    // No handler for this variable is an ordinary no-op success.
    REQUIRE(ctx.loadScript("repdeaf", kSpeedEcho, HE::ScriptLanguage::Python));
    auto d = ctx.createInstance("repdeaf", makeEntity(world, "Deaf"));
    CHECK(ctx.callOnRep(d, "health", HorizonCode::Value::ofInt(1)));
}

// ─── A watched HorizonCode variable reaches Python (Thema 137 step 5) ────────
// docs/bind-to-variable-binding-plan.md §4.5: Engine.Scripting.HorizonCode.
// watchVariable from Python, the change reported at the frame-end compare,
// routed by HcWatchEvents (the hosts' dispatcher) to onChanged_<Var>(self,
// source, old, new). The handler takes exactly four parameters — Python refuses
// a call with more arguments than that, so the arity is the contract and this
// case pins it. Also the Object handle (Scripting step): the Game Instance as
// Engine.Object, its variable as an Engine.Json, Core.Value's readers, as_.
static const char* kPyWatcher = R"py(
import Engine
HC = Engine.Scripting.HorizonCode
V = Engine.Core.Value

class Ear(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        self.calls = 0
        gi = Engine.Scripting.gameInstance()
        doc = gi.variable("Score")
        ok = (HC.watchVariable(self.entity, gi, "Score") and isinstance(gi, Engine.Object)
              and isinstance(doc, Engine.Json) and doc.number("") == 5 and doc == "5"
              and V.number(doc.number(""), -1) == 5 and V.string(3, "x") == "x" and V.boolean(True)
              and gi.as_("Content/Nope.hasset") == 0 and getattr(gi, "as")("Content/Nope.hasset") == 0)
        Engine.World.Transform.setPosition(self.entity, 1.0 if ok else 0.0, 0.0, 0.0)
    def onChanged_Score(self, source, old, new):
        if source == 0:
            self.calls += 1
        Engine.World.Transform.setPosition(self.entity, float(old), float(new), float(self.calls))
)py";

TEST_CASE("ScriptContext: a watched HorizonCode variable reaches Python as onChanged_<Var>(source, old, new)")
{
    HorizonWorld world;
    HorizonCode::Runtime rt;
    ScriptContext::InstanceMap instances;
    {
        ScriptContext ctx(world);
        ScriptContext::HostServices hs;
        hs.runtime = &rt;
        ctx.setHostServices(hs);
        rt.onVariableChanged = [&](HorizonCode::InstanceId owner, const std::string& var,
                                   const HorizonCode::Value& old, const HorizonCode::Value& now,
                                   const std::vector<uint64_t>& tokens)
        { HcWatchEvents::dispatch(rt, owner, var, old, now, tokens, &ctx, &instances); };

        HorizonCode::Graph g;
        { HorizonCode::Variable s; s.name = "Score"; s.type = HorizonCode::PinType::Int;
          s.f[0] = 5.0f; g.variables = { s }; }
        const auto gi = rt.setGameInstance(g);

        REQUIRE(ctx.loadScript("ear", kPyWatcher, HE::ScriptLanguage::Python));
        auto e  = makeEntity(world, "Ear");
        auto id = ctx.createInstance("ear", e);
        REQUIRE(id != ScriptEngine::kInvalidInstance);
        instances[(uint32_t)e] = id;
        REQUIRE(ctx.callOnStart(id));
        const auto& t = world.registry().get<TransformComponent>(e);
        CHECK(ctx.lastError().empty());
        CHECK(t.position.x == doctest::Approx(1.0f));    // watchVariable said yes

        rt.exchangeState();                               // baseline: nothing
        rt.setVariable(gi, "Score", HorizonCode::Value::ofInt(7));
        rt.exchangeState();
        CHECK(ctx.lastError().empty());
        CHECK(t.position.x == doctest::Approx(5.0f));    // old
        CHECK(t.position.y == doctest::Approx(7.0f));    // new
        CHECK(t.position.z == doctest::Approx(1.0f));    // once, from source 0
    }
    rt.onVariableChanged = nullptr;
}

// The water physics rows (Thema 179 step 5) reach Python as Engine.World.Water.*, the same
// rows Lua and HorizonCode call. Asserted INSIDE the script, so a wrong answer is a raised
// error and not a position that happens to look right. No physics world is wired in, so the
// clock stands at 0. A position is two numbers (world X, Z).
static const char* kPyWater = R"py(
import Engine

class WaterUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        W = Engine.World.Water
        wet, y = W.surfaceAt(0.0, 0.0)
        assert wet
        assert 2.5 < y < 3.5, y                      # the lake's level is 3, the waves are +/- 0.24
        assert 2.5 < W.depthAt(0.0, 0.0) < 3.5
        wet2, y2 = W.surfaceAt(50.0, 50.0)
        assert not wet2                              # off the landscape
        assert W.depthAt(50.0, 50.0) == 0.0
        assert tuple(W.flowAt(0.0, 0.0)) == (0.0, 0.0, 0.0)
        assert W.setFlow(LAND, LAKE, 0.0, 2.0)
        fx, fy, fz = W.flowAt(0.0, 0.0)
        assert abs(fz - 2.0) < 1e-4 and fx == 0.0, (fx, fz)
        assert not W.setFlow(LAND, LAKE + 40, 0.0, 2.0)   # no such body
        assert W.submergedShare(self.entity) == 0.0
        assert W.buoyancy(self.entity) == 0.0
        W.disturb(0.0, 0.0, 1.0, 0.5)                # no physics world to hold it: quietly nothing
        Engine.World.Transform.setPosition(self.entity, 1.0, 0.0, 0.0)
)py";

TEST_CASE("ScriptContext: registry-driven Engine.World.Water physics rows (Python)")
{
    HorizonWorld world;
    const auto land = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(land, TransformComponent{});
    TerrainComponent tc;
    tc.sizeX = tc.sizeZ = 64.0f;
    tc.resolution = 9;                  // flat ground
    tc.water.res = 64;                  // a cell is a metre
    world.registry().emplace<TerrainComponent>(land, tc);
    TerrainComponent& terrain = world.registry().get<TerrainComponent>(land);
    const uint16_t lake = terrain.water.createBody(3.0f);
    REQUIRE(HE::water::addPolygon(terrain, lake,
                                  { { -20.0f, -20.0f }, { 20.0f, -20.0f }, { 20.0f, 20.0f }, { -20.0f, 20.0f } }).ok);

    const std::string source = "LAND = " + std::to_string(static_cast<uint32_t>(land)) +
                               "\nLAKE = " + std::to_string(static_cast<int>(lake)) + "\n" + kPyWater;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pywater", source.c_str(), HE::ScriptLanguage::Python));

    auto e  = makeEntity(world, "Swimmer");
    auto id = ctx.createInstance("pywater", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    CHECK(ctx.callOnStart(id));
    CHECK(ctx.lastError().empty());

    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.x == doctest::Approx(1.0f));                 // every assertion in the script held
    CHECK(terrain.water.findBody(lake)->physics.flow.y == doctest::Approx(2.0f));   // and setFlow reached the lake
}

// The manual's Python water example (Systems, Water Physics) in its event form: the entry
// arrives as onEnterWater(entity, speed, position) on every script instance. (The Lua one is in
// test_water_api.cpp.) The editor's manual (EditorDeps/Docs/he-docs.json) carries this text.
static const char* kPyManualSplash = R"py(import Engine

class Splash(Engine.Scripting.Behavior):
    # Rings and a log line where something heavy hits the water, and a wading check.
    def onEnterWater(self, entity, speed, position):
        if speed > 2.0:
            x, y, z = position                   # a vec3 argument is [x, y, z]
            Engine.World.Water.disturb(x, z, 1.0, min(1.0, speed / 6.0))
            Engine.Core.Log.info(f"entity {entity} hit the water at {speed:.1f} m/s")

    def onTick(self, dt):
        x, y, z = Engine.World.Transform.position(self.entity)
        wet, surface = Engine.World.Water.surfaceAt(x, z)
        self.wading = wet and surface > y        # the surface is above my feet
)py";

TEST_CASE("ScriptContext: the manual's Python water example runs, and rings where the crate landed")
{
    HorizonWorld world;
    const auto land = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(land, TransformComponent{});
    TerrainComponent tc;
    tc.sizeX = tc.sizeZ = 64.0f;
    tc.resolution = 9;                  // flat ground
    tc.water.res = 64;                  // a cell is a metre
    world.registry().emplace<TerrainComponent>(land, tc);
    TerrainComponent& terrain = world.registry().get<TerrainComponent>(land);
    const uint16_t lake = terrain.water.createBody(3.0f);
    REQUIRE(HE::water::addPolygon(terrain, lake,
                                  { { -20.0f, -20.0f }, { 20.0f, -20.0f }, { 20.0f, 20.0f }, { -20.0f, 20.0f } }).ok);

    // A crate of half the water's density, dropped from 1.5 m over the surface at (2, -3).
    const auto crate = world.createEntity("Crate");
    TransformComponent ct;
    ct.position = { 2.0f, 5.0f, -3.0f };
    world.registry().emplace<TransformComponent>(crate, ct);
    RigidBodyComponent rb;
    rb.type = RigidBodyType::Dynamic;
    rb.mass = 500.0f;
    rb.density = 500.0f;
    world.registry().emplace<RigidBodyComponent>(crate, rb);
    ColliderComponent col;
    col.shape = ColliderShape::Box;
    col.halfExtents = { 0.5f, 0.5f, 0.5f };
    world.registry().emplace<ColliderComponent>(crate, col);

    PhysicsWorld phys;
    phys.initialize(world);
    phys.setThreadCount(1);
    phys.setWaterPhysics(true);
    for (int i = 0; i < 150; ++i) phys.step(world, 1.0f / 60.0f);       // it lands, plunges, floats

    ScriptContext ctx(world);
    ctx.setPhysicsWorld(&phys);
    REQUIRE(ctx.loadScript("pysplash", kPyManualSplash, HE::ScriptLanguage::Python));
    const auto id = ctx.createInstance("pysplash", crate);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    phys.waterRipples().clear();                                         // the physics' own impact ring is not what is asked

    // The one drain both applications call delivers the entry to the script.
    CollisionSystem::dispatch(phys, world, ctx, { { static_cast<uint32_t>(crate), id } });
    CHECK(ctx.lastError().empty());
    CHECK(ctx.callOnUpdate(id, 0.016f));
    CHECK(ctx.lastError().empty());

    int scripted = 0;
    for (int i = 0; i < phys.waterRipples().count(); ++i)
    {
        const HE::water::Ripple& r = phys.waterRipples().at(i);
        if (r.kind != WaterRippleScript) continue;
        ++scripted;
        CHECK(r.pos.x == doctest::Approx(2.0f).epsilon(0.1));
        CHECK(r.pos.y == doctest::Approx(-3.0f).epsilon(0.1));
    }
    CHECK(scripted >= 1);
    CHECK(phys.pollWaterEvents().empty());                               // the dispatch took the news
}

// Engine.Physics from Python: a raycast past an excluded entity (handles are ints,
// so a list of them is a list), the hit's point as an Engine.Vec3, and the
// collision event with its Contact as a dict.
static const char* kPyPhysics = R"py(import Engine

class Probe(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        Q = Engine.Physics.Query
        # Backlog C item 21: ONE RaycastHit, fields as in C++.
        h = Q.raycast(Engine.Vec3(0, 10, 0), Engine.Vec3(0, -1, 0))
        assert isinstance(h, Q.RaycastHit) and h.hit and h.entity == TOP, h
        assert isinstance(h.entity, Engine.Entity) and isinstance(h.point, Engine.Vec3), h
        h = Q.raycast(Engine.Vec3(0, 10, 0), Engine.Vec3(0, -1, 0), 100, 65535, [Engine.Entity(TOP)])
        assert h.entity == BOTTOM and abs(h.point.y - 0.5) < 0.05 and h.normal.y > 0.9, h
        h = Q.boxCast(Engine.Vec3(0, 10, 0), Engine.Vec3(0.2, 0.2, 0.2), Engine.Vec3(), Engine.Vec3(0, -1, 0), 100)
        assert h.hit and h.entity == TOP and h.distance > 0, h
        # The box's centre stops above the face it touches; TOP's face is at 4.5.
        assert abs(h.contact.y - 4.5) < 0.05 and h.point.y > 4.6 and h.depth == 0 and h.surface == "Wood", h.contact
        inside = Q.sphereCast(Engine.Vec3(0, 4.8, 0), Engine.Vec3(0, -1, 0), 0.5, 5)
        assert inside.hit and abs(inside.depth - 0.2) < 0.05, inside.depth
        miss = Q.raycast(Engine.Vec3(0, 10, 0), Engine.Vec3(0, -1, 0), 100, 0)
        assert miss.hit is False and miss.entity == 0, miss
        hits = Q.raycastAll(Engine.Vec3(0, 10, 0), Engine.Vec3(0, -1, 0), 100)
        assert [x.entity for x in hits] == [TOP, BOTTOM] and all(x.hit for x in hits), hits
        assert [x.surface for x in hits] == ["Wood", ""] and all(x.contact == x.point for x in hits), hits
        # No character: the ground row's seven values come back as a tuple.
        ground = Engine.Entity(TOP).movement().ground()
        assert len(ground) == 7 and ground[0] is False and ground[6] == "", ground
        assert Engine.Entity(TOP).body().hasBody()
        assert Engine.Physics.JointType.Distance == 4
        self.heard = None

    def onCollisionEnter(self, other, contact):
        # Backlog B item 18: the other entity is an Engine.Entity (still an int).
        assert isinstance(other, Engine.Entity) and other.hasTag("Falling"), other
        # Backlog C item 20: how hard it landed (a 1 kg box after a 3 m fall: ~7.7 N·s).
        assert contact["impulse"] > 3.0, contact
        self.heard = (other, contact["normal"])
        Engine.World.Transform.setPosition(OUT, 1, abs(contact["normal"][1]), other)
)py";

TEST_CASE("ScriptContext: Engine.Physics queries and onCollisionEnter with its Contact (Python)")
{
    HorizonWorld world;
    auto box = [&](const char* name, const glm::vec3& pos, RigidBodyType type) {
        const auto e = world.createEntity(name);
        TransformComponent t; t.position = pos; t.scale = { 1.0f, 1.0f, 1.0f };
        world.registry().emplace<TransformComponent>(e, t);
        RigidBodyComponent rb; rb.type = type; rb.mass = 1.0f;
        world.registry().emplace<RigidBodyComponent>(e, rb);
        return e;
    };
    const auto top    = box("Top", { 0.0f, 4.0f, 0.0f }, RigidBodyType::Dynamic);
    const auto bottom = box("Bottom", { 0.0f, 0.0f, 0.0f }, RigidBodyType::Static);
    world.registry().emplace<TagComponent>(top, TagComponent{ { "Falling" } });
    ColliderComponent wood; wood.surface = "Wood";
    world.registry().emplace<ColliderComponent>(top, wood);
    const auto out = makeEntity(world, "Out");   // where the handler writes what it heard
    PhysicsWorld phys;
    phys.initialize(world);

    ScriptContext ctx(world);
    ctx.setPhysicsWorld(&phys);
    const std::string source = "OUT = " + std::to_string(static_cast<uint32_t>(out)) +
                               "\nTOP = " + std::to_string(static_cast<uint32_t>(top)) +
                               "\nBOTTOM = " + std::to_string(static_cast<uint32_t>(bottom)) + "\n" + kPyPhysics;
    REQUIRE(ctx.loadScript("pyphysics", source.c_str(), HE::ScriptLanguage::Python));
    const auto id = ctx.createInstance("pyphysics", bottom);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    CHECK(ctx.callOnStart(id));
    INFO("python said: " << ctx.lastError());
    CHECK(ctx.lastError().empty());

    // The top box falls onto the bottom one: the bottom's script hears it.
    for (int i = 0; i < 120; ++i)
    {
        phys.step(world, 1.0f / 60.0f);
        CollisionSystem::dispatch(phys, world, ctx, { { static_cast<uint32_t>(bottom), id } });
    }
    CHECK(ctx.lastError().empty());
    const auto& t = world.registry().get<TransformComponent>(out);
    CHECK(t.position.x == doctest::Approx(1.0f));
    CHECK(t.position.y == doctest::Approx(1.0f).epsilon(0.02));             // the flat contact's normal
    CHECK(t.position.z == doctest::Approx(static_cast<float>(static_cast<uint32_t>(top))));
}

// Backlog B (items 14-17): tags, MoveSpace, the finer Water forms, Engine.Vec2
// and an event's vectors as Engine.Vec3 / Engine.Vec2, asserted in Python.
static const char* kPyBacklogB = R"py(import Engine

class Probe(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        e = Engine.World.Entity.findByName("Hero")
        e.addTag("Coin"); e.addTag("Alpha"); e.addTag("Coin")
        assert e.tags() == ["Alpha", "Coin"], e.tags()
        assert e.hasTag("Coin") and not e.hasTag("coin")
        e.removeTag("Alpha")
        assert Engine.World.Entity.tags(e) == ["Coin"]
        L = Engine.Gameplay.Locomotion
        e.locomotion().setMoveSpace(L.MoveSpace.Camera)
        assert L.moveSpace(e) == L.MoveSpace.Camera == 1
        assert e.submergedShare() == 0 and e.water().submergedShare() == 0
        assert e.lake().reshape() == -1 and not e.lake().setLevel(2)
        assert not e.lake().body()
        b = Engine.WaterBody(3)
        assert b.wetCellCount(e) == 0 and not b.spline(e)
        T = Engine.World.Trails
        T.stampFootprint(Engine.Vec2(10.125, 10.125), 1, 0.5, 0, 0.8, T.TrailSurface.Sand)
        d1 = T.depthAt(Engine.Vec2(10.125, 10.125))
        assert d1 > 0.5 and d1 == T.depthAt(10.125, 10.125)
        T.clear()
        m = Engine.Input.Mouse.position()
        assert isinstance(m, Engine.Vec2) and len(m) == 2
        x, y = m
        v = Engine.Vec2(3, 4)
        assert v.length() == 5 and (v * 2)[1] == 8 and v == [3, 4]

    def onThing(self, p, q):
        assert isinstance(p, Engine.Vec3) and p.x == 1 and p[2] == 3, p
        assert isinstance(q, Engine.Vec2) and q.y == 4, q
        Engine.World.Transform.setPosition(self.entity, 7, 0, 0)
)py";

TEST_CASE("ScriptContext: backlog B forms in Python (tags, MoveSpace, Water, Engine.Vec2, event vectors)")
{
    HorizonWorld world;
    const auto hero = makeEntity(world, "Hero");
    world.registry().emplace<MovementComponent>(hero);
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("probeB", kPyBacklogB, HE::ScriptLanguage::Python));
    const auto id = ctx.createInstance("probeB", hero);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const bool started = ctx.callOnStart(id);
    INFO("python said: " << ctx.lastError());
    REQUIRE(started);
    CHECK(world.registry().get<TagComponent>(hero).tags == std::vector<std::string>{ "Coin" });
    CHECK(world.registry().get<MovementComponent>(hero).moveSpace == MovementComponent::Space::Camera);
    REQUIRE(ctx.callRpc(id, "onThing", { HorizonCode::Value::ofVec3({ 1, 2, 3 }), HorizonCode::Value::ofVec2({ 3, 4 }) }));
    CHECK(ctx.lastError().empty());
    CHECK(world.registry().get<TransformComponent>(hero).position.x == doctest::Approx(7.0f));
}

// The fixed tick (item 13 follow-up): onFixedTick(self, dt) in both languages,
// driven by the same HE::runFixedTicks the game and the editor's Play call.
// x counts the steps, y is the last dt.
static const char* kPyFixedTick = R"py(
import Engine

class Fixed(Engine.Scripting.Behavior):
    n = 0
    def onFixedTick(self, dt):
        self.n += 1
        Engine.World.Transform.setPosition(self.entity, self.n, dt, 0.0)
)py";

static const char* kLuaFixedTick = R"lua(
local M = {}
function M.onFixedTick(self, dt)
    self.n = (self.n or 0) + 1
    Engine.World.Transform.setPosition(self.entity, self.n, dt, 0)
end
return M
)lua";

#include <HorizonScene/FixedTick.h>
TEST_CASE("Fixed tick: Lua and Python scripts hear onFixedTick at the project's step, clamped")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyfixed",  kPyFixedTick,  HE::ScriptLanguage::Python));
    REQUIRE(ctx.loadScript("luafixed", kLuaFixedTick, HE::ScriptLanguage::Lua));
    const auto ePy  = makeEntity(world, "PyFixed");
    const auto eLua = makeEntity(world, "LuaFixed");
    ScriptContext::InstanceMap scripts;
    scripts[static_cast<uint32_t>(ePy)]  = ctx.createInstance("pyfixed", ePy);
    scripts[static_cast<uint32_t>(eLua)] = ctx.createInstance("luafixed", eLua);
    for (const auto& [e, id] : scripts) REQUIRE(id != ScriptEngine::kInvalidInstance);

    constexpr float kStep = 1.0f / 64.0f;
    float accum = 0.0f;
    CHECK(HE::runFixedTicks(accum, 0.05f, 1.0f, kStep, 5, nullptr, &ctx, scripts).steps == 3);
    INFO("script said: " << ctx.lastError());
    CHECK(ctx.lastError().empty());
    for (const auto e : { ePy, eLua })
    {
        CHECK(world.registry().get<TransformComponent>(e).position.x == doctest::Approx(3.0f));
        CHECK(world.registry().get<TransformComponent>(e).position.y == doctest::Approx(kStep));
    }
    // A stall: five steps (the cap), the rest dropped.
    CHECK(HE::runFixedTicks(accum, 2.0f, 1.0f, kStep, 5, nullptr, &ctx, scripts).steps == 5);
    for (const auto e : { ePy, eLua })
        CHECK(world.registry().get<TransformComponent>(e).position.x == doctest::Approx(8.0f));
}

// Engine.Platform from a Python about box: the hardware facts with their enums,
// the main Window, a refused second window, Run Program's ProcessResult without
// the permission (nothing starts) and the permission readers. Asserted inside
// the script; the clipboard is not touched (it is the user's).
static const char* kPyHardware = R"py(
import Engine

class AboutBox(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        H = Engine.Platform.Hardware
        assert H.cpuName() == "Py CPU"
        assert H.cpuThreads() == 12
        assert H.gpuName() == "Py GPU"
        assert H.gpuVramMB() == 6144
        assert H.graphicsApi() == H.GraphicsApi.D3D11
        assert H.gpuVendor() == H.GpuVendor.Unknown
        assert H.info(H.HardwareProperty.RamTotalMB) == "8192"
        assert "GPU: Py GPU" in H.summary()
        W = Engine.Platform.Window
        main = W.main()
        assert isinstance(main, Engine.Window) and main.isValid()
        second = W.open("Tools", Engine.Vec2(400, 300))
        assert not second.isValid()
        P = Engine.Platform.Process
        r = P.run("definitely-not-a-program", ["--x"], 1.0)
        assert isinstance(r, P.ProcessResult) and not r.ok and r.exitCode == -1
        assert Engine.Platform.Permissions.isProcessesGranted() == False
        Engine.World.Transform.setPosition(self.entity, 4, 5, 6)
)py";

TEST_CASE("ScriptContext: Engine.Platform reads the machine's facts (Python)")
{
    HE::impl::perm::set({});   // Run Program is refused: nothing is started
    struct Restore { ~Restore() { HE::setHardwareProvider(nullptr); } } restore;
    struct Fake final : HE::HardwareProvider
    {
        HE::HardwareInfo detect() override
        {
            HE::HardwareInfo h;
            h.cpuName = "Py CPU"; h.cpuCores = 6; h.cpuThreads = 12; h.ramTotalMB = 8192;
            return h;
        }
        uint64_t freeMemoryMB() override { return 1000; }
        bool     onBattery() override    { return false; }
    };
    HE::setHardwareProvider(std::make_shared<Fake>());
    HE::GpuInfo gpu; gpu.name = "Py GPU"; gpu.vramMB = 6144; gpu.api = "D3D11";
    HE::setGpuInfo(gpu);

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pyhardware", kPyHardware, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "AboutHero");
    auto id = ctx.createInstance("pyhardware", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const bool started = ctx.callOnStart(id);
    INFO("python said: " << ctx.lastError());
    REQUIRE(started);
    const auto& t = world.registry().get<TransformComponent>(e);
    CHECK(t.position.z == doctest::Approx(6.0f));   // the script's asserts all held
}

// Net from Python: the dynamic replicated-variable forms, the entity's net()
// view, the Player's roster members and an Http request that never starts.
// Nothing opens a socket.
static const char* kPyNet = R"py(
import Engine
import Engine

class NetUser(Engine.Scripting.Behavior):
    def onBeginPlay(self):
        e = Engine.World.Entity.findByName("NetHero")
        R = Engine.Net.Replication
        assert R.declareVariable(e, "speed", 1.5) is True
        assert R.setVariable(e, "speed", 3) is True          # an int into a Float
        assert R.variable(e, "speed") == 3.0
        assert R.declareVariable(e, "alive", True) is True    # bool, not int
        assert R.variableBool(e, "alive") is True
        assert e.net().declareVariable("aim", Engine.Vec3(4, 5, 6)) is True
        aim = R.variable(e, "aim")
        assert isinstance(aim, Engine.Vec3) and aim.y == 5
        assert e.net().hasVariable("aim") is True
        assert R.variable(e, "nope") is None
        assert e.net().callServer("Open", 5, Engine.Vec3(1, 2, 3)) is False   # no class here
        me = Engine.Net.Session.localPlayer()
        assert isinstance(me, Engine.Player)
        assert me.name() == "" and me.ping() == 0
        assert e.net().callClient(me, "Open") is False
        assert Engine.Net.Session.status() == Engine.Net.Session.SessionStatus.Idle
        r = Engine.Net.Http.get("")
        assert isinstance(r, Engine.HttpRequest) and r.isValid() is False
        Engine.World.Transform.setPosition(self.entity, 1, 2, 3)
)py";

TEST_CASE("ScriptContext: Engine.Net replication, views and handles (Python)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("pynet", kPyNet, HE::ScriptLanguage::Python));
    auto e  = makeEntity(world, "NetHero");
    auto id = ctx.createInstance("pynet", e);
    REQUIRE(id != ScriptEngine::kInvalidInstance);
    const bool started = ctx.callOnStart(id);
    INFO("python said: " << ctx.lastError());
    REQUIRE(started);
    CHECK(world.registry().get<TransformComponent>(e).position.z == doctest::Approx(3.0f));
}

#endif // HE_HAVE_PYTHON
