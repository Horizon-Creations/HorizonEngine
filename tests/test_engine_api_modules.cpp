#include "doctest.h"
// The public engine API (Thema 360): Engine::<Module>::<Submodule>, one function
// reached the same way from C++, the registry (HorizonCode) and Lua. The first
// rows are Engine::Rendering::DLSS::Upscaling; the rest of the API follows them.
#include <Engine/Engine.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/EngineApiCpp.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/ScriptContext.h>
#include <Types/TypeRegistry.h>

namespace settings = HE::api::settings;
using HorizonCode::Value;
using Engine::Rendering::DLSS::DLSSUpscalingMode;
namespace Upscaling = Engine::Rendering::DLSS::Upscaling;

namespace {

// A machine that runs DLSS with render scale, so every mode is real.
struct DlssMachine
{
    settings::GraphicsSupport g;
    DlssMachine()
    {
        settings::uninstall();
        settings::resetToDefaults();
        g.dlss = true;
        g.renderScale = true;
        settings::Host h;
        h.upscaler    = "Off";
        h.renderScale = 1.0f;
        h.graphicsSupport = [this] { return g; };
        settings::install(std::move(h));
    }
    ~DlssMachine() { settings::uninstall(); settings::resetToDefaults(); }
};

std::vector<Value> call(const char* id, std::vector<Value> args = {})
{
    const HE::api::ApiFn* fn = HE::api::find(id);
    REQUIRE(fn != nullptr);
    HE::api::Ctx c;
    return fn->invoke(c, args);
}

} // namespace

TEST_CASE("Engine enums: one declaration gives names, values and the registry entry")
{
    CHECK(Engine::enumName(DLSSUpscalingMode::Off) == "Off");
    CHECK(Engine::enumName(DLSSUpscalingMode::UltraPerformance) == "UltraPerformance");
    DLSSUpscalingMode m{};
    CHECK(Engine::enumFromName("Balanced", m));
    CHECK(m == DLSSUpscalingMode::Balanced);
    CHECK_FALSE(Engine::enumFromName("Nope", m));

    const auto& d = enumDesc(DLSSUpscalingMode{});
    CHECK(d.key == "engine:Rendering.DLSS.DLSSUpscalingMode");
    CHECK(d.entries.size() == 6);

    // Building the registry registers it, and a project switch keeps it.
    (void)HE::api::registry();
    HE::EnumDef def;
    REQUIRE(HE::TypeRegistry::instance().getEnum(d.key, def));
    CHECK(def.entries.size() == 6);
    CHECK(def.entries[1].name == "DLAA");
    CHECK(def.entries[1].value == 1);
    HE::TypeRegistry::instance().clear();
    CHECK(HE::TypeRegistry::instance().getEnum(d.key, def));
}

TEST_CASE("Engine::Rendering::DLSS::Upscaling: C++ and the registry drive the same choice")
{
    DlssMachine machine;
    REQUIRE(Upscaling::isAvailable());
    const auto modes = Upscaling::availableModes();
    REQUIRE(modes.size() == 6);
    CHECK(modes.front() == DLSSUpscalingMode::Off);

    // C++: a mode makes DLSS the active upscaler.
    CHECK(Upscaling::mode() == DLSSUpscalingMode::Off);
    Upscaling::setMode(DLSSUpscalingMode::Quality);
    CHECK(settings::upscaler() == "DLSS");
    CHECK(Upscaling::mode() == DLSSUpscalingMode::Quality);

    // DLAA is the store's NativeAA.
    Upscaling::setMode(DLSSUpscalingMode::DLAA);
    CHECK(settings::upscalerMode() == "NativeAA");
    CHECK(Upscaling::mode() == DLSSUpscalingMode::DLAA);

    // The registry row (what HorizonCode and the scripts call) answers in the enum.
    const HE::api::ApiFn* setRow = HE::api::find("Rendering.DLSS.Upscaling.setMode");
    REQUIRE(setRow != nullptr);
    CHECK(setRow->cppForm == HE::api::CppForm::Free);
    REQUIRE(setRow->params.size() == 1);
    CHECK(std::string(setRow->params[0].typeName) == "engine:Rendering.DLSS.DLSSUpscalingMode");
    call("Rendering.DLSS.Upscaling.setMode", { Value::ofInt(static_cast<int>(DLSSUpscalingMode::Performance)) });
    const auto r = call("Rendering.DLSS.Upscaling.mode");
    REQUIRE(r.size() == 1);
    CHECK(r[0].type == HorizonCode::PinType::Enum);
    CHECK(r[0].typeName == "engine:Rendering.DLSS.DLSSUpscalingMode");
    CHECK(r[0].i == static_cast<int>(DLSSUpscalingMode::Performance));
    const auto list = call("Rendering.DLSS.Upscaling.availableModes");
    REQUIRE(list.size() == 1);
    CHECK(list[0].isArray);
    CHECK(list[0].items.size() == 6);

    // Off switches upscaling off, because DLSS is what runs.
    Upscaling::setMode(DLSSUpscalingMode::Off);
    CHECK(settings::upscaler() == "Off");
}

TEST_CASE("Engine::Rendering::DLSS::Upscaling: Off does not switch off another upscaler")
{
    DlssMachine machine;
    machine.g.fsr = true;
    settings::setUpscaler("FSR");
    Upscaling::setMode(DLSSUpscalingMode::Off);
    CHECK(settings::upscaler() == "FSR");
    CHECK(Upscaling::mode() == DLSSUpscalingMode::Off);   // DLSS is not the active one
}

TEST_CASE("Engine::Rendering::DLSS::Upscaling: only Off where DLSS does not run")
{
    DlssMachine machine;
    machine.g.dlss = false;
    CHECK_FALSE(Upscaling::isAvailable());
    CHECK(Upscaling::availableModes() == std::vector<DLSSUpscalingMode>{ DLSSUpscalingMode::Off });
    Upscaling::setMode(DLSSUpscalingMode::Quality);   // refused, with a warning
    CHECK(settings::upscaler() == "Off");
}

TEST_CASE("Engine API from Lua: Engine.Rendering.DLSS spelled like C++, enums included")
{
    DlssMachine machine;
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local DLSS = Engine.Rendering.DLSS\n"
        "_G._q = DLSS.DLSSUpscalingMode.Quality\n"
        "_G._avail = DLSS.Upscaling.isAvailable() and 1 or 0\n"
        "DLSS.Upscaling.setMode(DLSS.DLSSUpscalingMode.Balanced)\n"
        "_G._mode = DLSS.Upscaling.mode()\n"
        "_G._n = #DLSS.Upscaling.availableModes()\n"));
    CHECK(engine.getGlobalNumber("_q") == doctest::Approx(2.0));
    CHECK(engine.getGlobalNumber("_avail") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_mode") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_n") == doctest::Approx(6.0));
    CHECK(Upscaling::mode() == DLSSUpscalingMode::Balanced);
}

TEST_CASE("Engine API in generated C++: the enum argument is cast, the call is the C++ path")
{
    const HE::api::ApiFn* setRow = HE::api::find("Rendering.DLSS.Upscaling.setMode");
    REQUIRE(setRow != nullptr);
    CHECK(HE::api::cpp::callExpr(*setRow, "api", { "m" }) ==
          "Engine::Rendering::DLSS::Upscaling::setMode(static_cast<::Engine::Rendering::DLSS::DLSSUpscalingMode>(m))");
    CHECK(HE::api::cpp::engineEnumCppType("engine:QualityLevel").empty());   // pre-360 key: stays int
}

// ── The caller's context and the Entity handle (Engine/Context.h) ────────────
#include <HorizonScene/Components/TransformComponent.h>

TEST_CASE("Engine API: functions read the caller's world from the scope, and nothing outside one")
{
    HorizonWorld world;
    const auto parent = world.createEntity("Parent");
    world.addComponent(parent, TransformComponent{});
    world.registry().get<TransformComponent>(parent).rotation.y = 90.0f;
    const auto child = world.createEntity("Child");
    world.addComponent(child, TransformComponent{});
    REQUIRE(world.reparentEntity(child, parent));
    const Engine::Entity e(static_cast<uint32_t>(child));

    // No scope: no world, the neutral answer.
    CHECK_FALSE(e.isValid());
    CHECK(glm::length(Engine::World::Transform::forward(e)) == doctest::Approx(0.0f));

    HE::api::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        CHECK(e.isValid());
        // The child's own rotation is zero; its parent turned it to face sideways.
        const Engine::Vec3 f = e.transform().forward();
        CHECK(glm::length(f) == doctest::Approx(1.0f));
        CHECK(std::abs(f.x) == doctest::Approx(1.0f));
        CHECK(f.z == doctest::Approx(0.0f).epsilon(0.001));
        CHECK(glm::length(e.transform().up() - Engine::Vec3(0, 1, 0)) == doctest::Approx(0.0f).epsilon(0.001));

        // Scopes nest: an inner caller without a world, then back to the outer one.
        HE::api::Ctx none;
        {
            Engine::detail::CallerScope inner(none);
            CHECK_FALSE(e.isValid());
        }
        CHECK(e.isValid());
    }
    CHECK_FALSE(e.isValid());

    // The registry row opens the scope itself: same answer, through invoke.
    const HE::api::ApiFn* row = HE::api::find("World.Transform.forward");
    REQUIRE(row != nullptr);
    const auto r = row->invoke(c, { HorizonCode::Value::ofInt(static_cast<int>(static_cast<uint32_t>(child))) });
    REQUIRE(r.size() == 1);
    CHECK(std::abs(r[0].v3.x) == doctest::Approx(1.0f));
}

TEST_CASE("Engine API from Lua: World.Transform reads the script's own world")
{
    HorizonWorld world;
    const auto e = world.createEntity("Probe");
    world.addComponent(e, TransformComponent{});
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec("local f = Engine.World.Transform.forward(" +
                        std::to_string(static_cast<uint32_t>(e)) + ")\n"
                        "_G._fz = f.z\n"
                        // An Engine.Vec3: arithmetic, as the examples use it.
                        "local ahead = f * 2 + Engine.Vec3(1, 0, 0)\n"
                        "_G._ax, _G._az = ahead.x, ahead.z\n"
                        "_G._len = (f * 3):length()\n"));
    CHECK(engine.getGlobalNumber("_fz") == doctest::Approx(-1.0));   // default facing is -Z
    CHECK(engine.getGlobalNumber("_ax") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_az") == doctest::Approx(-2.0));
    CHECK(engine.getGlobalNumber("_len") == doctest::Approx(3.0));
}

TEST_CASE("Engine API handles: an Entity is an object with methods in Lua, as in C++")
{
    HorizonWorld world;
    const auto probe = world.createEntity("Probe");
    world.addComponent(probe, TransformComponent{});

    // C++
    HE::api::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e = Engine::World::Entity::findByName("Probe");
        CHECK(e.id() == static_cast<uint32_t>(probe));
        CHECK(Engine::World::Entity::isValid(e));
        CHECK_FALSE(Engine::World::Entity::findByName("Nobody").isValid());
    }

    // Lua: the result is an Engine.Entity; methods and views mirror C++.
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local e = Engine.World.Entity.findByName('Probe')\n"
        "_G._id = e.id\n"
        "_G._valid = e:isValid() and 1 or 0\n"
        "_G._fz = e:transform():forward().z\n"
        "_G._eq = (e == Engine.Entity.new(e.id)) and 1 or 0\n"
        "_G._viaId = Engine.World.Transform.forward(e.id).z\n"   // the bare id still works
        "_G._none = Engine.World.Entity.findByName('Nobody'):isValid() and 1 or 0\n"));
    CHECK(engine.getGlobalNumber("_id") == doctest::Approx(static_cast<double>(static_cast<uint32_t>(probe))));
    CHECK(engine.getGlobalNumber("_valid") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_fz") == doctest::Approx(-1.0));
    CHECK(engine.getGlobalNumber("_eq") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_viaId") == doctest::Approx(-1.0));
    CHECK(engine.getGlobalNumber("_none") == doctest::Approx(0.0));
}

TEST_CASE("Engine API: an old id says where it went (no automatic rewrite)")
{
    const std::string split = HE::api::replacementHint("settings.setUpscalerMode");
    CHECK(split.find("Rendering.DLSS.Upscaling.setMode") != std::string::npos);
    CHECK(split.find("Rendering.FSR.Upscaling.setMode") != std::string::npos);
    CHECK(HE::api::replacementHint("transform.getPosition") == "now World.Transform.position");
    CHECK(HE::api::replacementHint("anticheat.check") == "removed without replacement");
    CHECK(HE::api::replacementHint("not.aRow").empty());
}

TEST_CASE("Engine API asset pins: a typed path, offered by kind in the editor, a typed handle in C++")
{
    const HE::api::ApiFn* row = HE::api::find("World.Level.load");
    REQUIRE(row != nullptr);
    REQUIRE(row->params.size() == 2);
    CHECK(row->params[0].type == HorizonCode::PinType::String);       // the path travels as text
    CHECK(std::string(row->params[0].typeName) == "asset:Scene");     // …typed for the editor's dropdown
    CHECK(HE::api::cpp::callExpr(*row, "api", { "p", "h" }) == "Engine::World::Level::load(p, h)");

    // The C++ handle: built from a path (what the pin and the scripts carry).
    const Engine::Content::LevelAsset arena = std::string("Levels/Arena.hescene");
    CHECK(arena.isValid());
    CHECK(arena.path() == "Levels/Arena.hescene");
    CHECK_FALSE(Engine::Content::LevelAsset{}.isValid());
}
