#include "doctest.h"
// The public engine API (Thema 360): Engine::<Module>::<Submodule>, one function
// reached the same way from C++, the registry (HorizonCode) and Lua. The first
// rows are Engine::Rendering::DLSS::Upscaling; the rest of the API follows them.
#include <Engine/Engine.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/EngineApiCpp.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/WidgetScriptEvents.h>
#include <Diagnostics/Log.h>
#include <Types/TypeRegistry.h>

namespace settings = HE::impl::settings;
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
    const HE::impl::ApiFn* fn = HE::impl::find(id);
    REQUIRE(fn != nullptr);
    HE::impl::Ctx c;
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
    (void)HE::impl::registry();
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
    const HE::impl::ApiFn* setRow = HE::impl::find("Rendering.DLSS.Upscaling.setMode");
    REQUIRE(setRow != nullptr);
    CHECK(setRow->cppForm == HE::impl::CppForm::Free);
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
    const HE::impl::ApiFn* setRow = HE::impl::find("Rendering.DLSS.Upscaling.setMode");
    REQUIRE(setRow != nullptr);
    CHECK(HE::impl::cpp::callExpr(*setRow, "api", { "m" }) ==
          "Engine::Rendering::DLSS::Upscaling::setMode(static_cast<::Engine::Rendering::DLSS::DLSSUpscalingMode>(m))");
    CHECK(HE::impl::cpp::engineEnumCppType("engine:HardwareProperty").empty());   // pre-360 key: stays int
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

    HE::impl::Ctx c{ &world, nullptr, nullptr };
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
        HE::impl::Ctx none;
        {
            Engine::detail::CallerScope inner(none);
            CHECK_FALSE(e.isValid());
        }
        CHECK(e.isValid());
    }
    CHECK_FALSE(e.isValid());

    // The registry row opens the scope itself: same answer, through invoke.
    const HE::impl::ApiFn* row = HE::impl::find("World.Transform.forward");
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
    HE::impl::Ctx c{ &world, nullptr, nullptr };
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
    const std::string split = HE::impl::replacementHint("settings.setUpscalerMode");
    CHECK(split.find("Rendering.DLSS.Upscaling.setMode") != std::string::npos);
    CHECK(split.find("Rendering.FSR.Upscaling.setMode") != std::string::npos);
    CHECK(HE::impl::replacementHint("transform.getPosition") == "now World.Transform.position");
    CHECK(HE::impl::replacementHint("anticheat.check") == "removed without replacement");
    CHECK(HE::impl::replacementHint("not.aRow").empty());
    // A PUBLIC id a later step moved again (step 5b's row, gone in step 10).
    CHECK(HE::impl::replacementHint("World.Entity.saveState") == "now Storage.SaveGame.saveEntityState");
    CHECK(HE::impl::replacementHint("World.Entity.applySavedState") == "now Storage.SaveGame.applyEntityState");
    CHECK(HE::impl::replacementHint("World.Entity.hasSavedState") == "now Storage.SaveGame.hasEntityState");
    // …and the Platform step's (queue item 11).
    CHECK(HE::impl::replacementHint("app.setTitle") == "now Platform.Window.Window.setTitle");
    CHECK(HE::impl::replacementHint("hardware.cpuArch") == "now Platform.Hardware.cpuArchitecture");
    // A live public id has no hint.
    CHECK(HE::impl::replacementHint("Storage.SaveGame.saveEntityState").empty());
}

TEST_CASE("Engine API asset pins: a typed path, offered by kind in the editor, a typed handle in C++")
{
    const HE::impl::ApiFn* row = HE::impl::find("World.Level.load");
    REQUIRE(row != nullptr);
    REQUIRE(row->params.size() == 2);
    CHECK(row->params[0].type == HorizonCode::PinType::String);       // the path travels as text
    CHECK(std::string(row->params[0].typeName) == "asset:Scene");     // …typed for the editor's dropdown
    CHECK(HE::impl::cpp::callExpr(*row, "api", { "p", "h" }) == "Engine::World::Level::load(p, h)");

    // The C++ handle: built from a path (what the pin and the scripts carry).
    const Engine::Content::LevelAsset arena = std::string("Levels/Arena.hescene");
    CHECK(arena.isValid());
    CHECK(arena.path() == "Levels/Arena.hescene");
    CHECK_FALSE(Engine::Content::LevelAsset{}.isValid());
}

// ── Engine::Rendering::{Camera, Material, Effects} (Rendering.md) ────────────
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/ParticleSystemComponent.h>
#include <HorizonCode/HorizonCode.h>
#include <ContentManager/ContentManager.h>

namespace {
// A main camera; with a rig when asked.
entt::entity mainCamera(HorizonWorld& world, bool rig)
{
    const auto cam = world.createEntity("Cam");
    world.addComponent(cam, TransformComponent{});
    CameraComponent cc;
    cc.isMain = true;
    world.registry().emplace<CameraComponent>(cam, cc);
    if (rig) world.registry().emplace<CameraRigComponent>(cam);
    return cam;
}
} // namespace

TEST_CASE("Engine::Rendering::Camera: enums for the rig, a CameraShake handle for a shake")
{
    namespace Cam = Engine::Rendering::Camera;
    HorizonWorld world;
    const auto cam = mainCamera(world, true);
    const auto hero = world.createEntity("Hero");
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        CHECK(Cam::hasRig());
        Cam::setRigMode(Cam::CameraRigMode::ThirdPerson);
        CHECK(Cam::rigMode() == Cam::CameraRigMode::ThirdPerson);
        CHECK(world.registry().get<CameraRigComponent>(cam).mode == CameraRigComponent::Mode::ThirdPerson);
        Cam::setTargetYawMode(Cam::CameraTargetYawMode::FollowSmoothed);
        CHECK(Cam::targetYawMode() == Cam::CameraTargetYawMode::FollowSmoothed);

        // The target round-trips; an invalid Entity puts the rig back on the player.
        Cam::setRigTarget(Engine::Entity(static_cast<uint32_t>(hero)));
        CHECK(Cam::rigTarget().id() == static_cast<uint32_t>(hero));
        Cam::setRigTarget(Engine::Entity{});
        CHECK_FALSE(Cam::rigTarget().isValid());

        // A shake is a handle with methods; it ends when stopped.
        const Engine::CameraShake s = Cam::playShake(Cam::ShakePreset::Explosion);
        CHECK(s.id() != 0u);
        CHECK(s.isPlaying());
        s.stop();
        CHECK_FALSE(s.isPlaying());
        CHECK_FALSE(Cam::CameraShake::isPlaying(s));

        // The presets form a scale: each one harder, slower and longer than the last.
        auto instanceOf = [&](Engine::CameraShake h) -> HE::ShakeInstance {
            for (const auto& i : world.registry().get<CameraRigComponent>(cam).shakes)
                if (i.id == h.id()) return i;
            FAIL("shake not on the rig");
            return {};
        };
        HE::ShakeInstance prev{};
        prev.posAmplitude = glm::vec3(0.0f);
        prev.rotAmplitude = glm::vec3(0.0f);
        prev.frequency = 1000.0f;
        prev.duration = 0.0f;
        for (auto p : { Cam::ShakePreset::Small, Cam::ShakePreset::Medium,
                        Cam::ShakePreset::Large, Cam::ShakePreset::Explosion })
        {
            const HE::ShakeInstance i = instanceOf(Cam::playShake(p));
            CHECK(i.posAmplitude.x > prev.posAmplitude.x);
            CHECK(i.rotAmplitude.x > prev.rotAmplitude.x);
            CHECK(i.frequency < prev.frequency);
            CHECK(i.duration > prev.duration);
            prev = i;
        }
        Cam::stopAllShakes();
    }

    // The registry: enum pins and results, the handle as an Int pin typed for the editor.
    const HE::impl::ApiFn* play = HE::impl::find("Rendering.Camera.playShake");
    REQUIRE(play != nullptr);
    CHECK(std::string(play->params[0].typeName) == "engine:Rendering.Camera.ShakePreset");
    CHECK(std::string(play->results[0].handle) == "CameraShake");
    CHECK(HE::impl::toFuncParam(play->results[0]).typeName == "handle:CameraShake");
    const auto shake = play->invoke(c, { Value::ofInt(static_cast<int>(Cam::ShakePreset::Small)) });
    REQUIRE(shake.size() == 1);
    CHECK(HE::impl::find("Rendering.Camera.CameraShake.isPlaying")->invoke(c, shake)[0].b);
    const auto mode = HE::impl::find("Rendering.Camera.rigMode")->invoke(c, {});
    CHECK(mode[0].type == HorizonCode::PinType::Enum);
    CHECK(mode[0].i == static_cast<int>(Cam::CameraRigMode::ThirdPerson));
    // 0 is "follow the player" here, never Self.
    CHECK_FALSE(HE::impl::find("Rendering.Camera.setRigTarget")->params[0].selfDefault);
    CHECK(HE::impl::cpp::callExpr(*play, "api", { "p" }) ==
          "Engine::Rendering::Camera::playShake(static_cast<::Engine::Rendering::Camera::ShakePreset>(p))");

    // Shoulder, pivot, roll, and the way into the picture and back, by row and by Lua.
    {
        auto row = [&](const char* id, std::vector<Value> a = {}) { return HE::impl::find(id)->invoke(c, a); };
        const auto& rig = world.registry().get<CameraRigComponent>(cam);
        row("Rendering.Camera.setArmOffset", { Value::ofVec3({ -0.5f, 0.25f, 0.0f }) });
        CHECK(rig.armOffset == glm::vec3(-0.5f, 0.25f, 0.0f));
        CHECK(row("Rendering.Camera.armOffset")[0].v3 == rig.armOffset);
        row("Rendering.Camera.setPivotOffset", { Value::ofVec3({ 0.0f, 1.0f, 0.0f }) });
        CHECK(rig.pivotOffset == glm::vec3(0.0f, 1.0f, 0.0f));
        CHECK(row("Rendering.Camera.pivotOffset")[0].v3 == rig.pivotOffset);
        row("Rendering.Camera.setRigRoll", { Value::ofFloat(12.5f) });
        CHECK(rig.roll == 12.5f);
        CHECK(row("Rendering.Camera.rigRoll")[0].f == 12.5f);

        // The camera is at the origin, looking down -Z.
        const auto at = row("Rendering.Camera.worldToScreen", { Value::ofVec3({ 1.0f, 1.0f, -5.0f }) });
        REQUIRE(at.size() == 3);
        CHECK((at[0].v2.x > 0.5f && at[0].v2.x < 1.0f));   // right
        CHECK((at[0].v2.y < 0.5f && at[0].v2.y > 0.0f));   // and up
        CHECK(at[1].b);
        CHECK(at[2].b);
        const auto ray = row("Rendering.Camera.screenToRay", { at[0] });
        REQUIRE(ray.size() == 2);
        CHECK(ray[0].v3 == glm::vec3(0.0f));
        CHECK(glm::length(ray[1].v3 - glm::normalize(glm::vec3(1.0f, 1.0f, -5.0f))) < 1e-4f);

        ScriptContext ctx(world);
        const bool ran = ctx.engine().exec(
            "local C = Engine.Rendering.Camera\n"
            "C.setRigRoll(C.rigRoll() * 2)\n"
            "C.setArmOffset(Engine.Vec3(-C.armOffset().x, 0, 0))\n"
            "local at, front, on = C.worldToScreen(Engine.Vec3(0, 0, 5))\n"
            "_G._behind = (at.x == 0.5 and not front and not on) and 1 or 0\n"
            "local from, dir = C.screenToRay(Engine.Vec2(0.5, 0.5))\n"
            "_G._z = dir.z\n");
        INFO("lua said: " << ctx.engine().lastError());
        REQUIRE(ran);
        CHECK(rig.roll == 25.0f);
        CHECK(rig.armOffset == glm::vec3(0.5f, 0.0f, 0.0f));
        CHECK(ctx.engine().getGlobalNumber("_behind") == 1.0);
        CHECK(ctx.engine().getGlobalNumber("_z") == doctest::Approx(-1.0));
    }

    // Without a rig: nothing shakes, and the handle says so.
    HorizonWorld bare;
    mainCamera(bare, false);
    HE::impl::Ctx b{ &bare, nullptr, nullptr };
    Engine::detail::CallerScope scope(b);
    CHECK_FALSE(Cam::hasRig());
    CHECK(Cam::rigMode() == Cam::CameraRigMode::FirstPerson);
    CHECK(Cam::playShake(Cam::ShakePreset::Small).id() == 0u);
}

#include <HorizonScene/CameraShake.h>
#include <ContentManager/Assets.h>
#include <filesystem>

namespace {
// A project whose content holds one CameraShake asset, Shakes/Boom.hasset.
struct ShakeProject
{
    std::filesystem::path dir;
    HE::ShakeInstance     authored;
    explicit ShakeProject(const char* tag)
    {
        dir = std::filesystem::temp_directory_path() / (std::string("he_shake_api_") + tag);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "Shakes");
        authored.posAmplitude = glm::vec3(0.3f, 0.1f, 0.0f);
        authored.rotAmplitude = glm::vec3(2.0f, 1.0f, 4.0f);
        authored.frequency    = 7.0f;
        authored.duration     = 0.0f;   // endless: still playing when we look
        authored.blendIn      = 0.2f;
        authored.blendOut     = 0.5f;
        authored.seed         = 42;
        ContentManager cm(dir.string());
        CameraShakeAsset a;
        a.type = HE::AssetType::CameraShake; a.name = "Boom"; a.path = "Shakes/Boom.hasset";
        a.json = HE::shakeToJson(authored);
        REQUIRE(cm.saveAsset(a));
    }
    ~ShakeProject() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
};

const HE::ShakeInstance* runningShake(const CameraRigComponent& rig, uint32_t id)
{
    for (const auto& s : rig.shakes) if (s.id == id) return &s;
    return nullptr;
}
} // namespace

TEST_CASE("Engine::Rendering::Camera::playShake(asset): an authored CameraShake, from C++, the registry and Lua")
{
    namespace Cam = Engine::Rendering::Camera;
    ShakeProject p("modules");
    ContentManager cm(p.dir.string());
    HorizonWorld world;
    const auto cam = mainCamera(world, true);
    HE::impl::Ctx c{ &world, nullptr, &cm };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Content::CameraShakeAsset boom = std::string("Shakes/Boom.hasset");
        const Engine::CameraShake s = Cam::playShake(boom);
        REQUIRE(s.id() != 0u);
        CHECK(s.isPlaying());
        // The rig runs exactly what the asset says, field for field.
        const HE::ShakeInstance* run = runningShake(world.registry().get<CameraRigComponent>(cam), s.id());
        REQUIRE(run != nullptr);
        CHECK(run->posAmplitude == p.authored.posAmplitude);
        CHECK(run->rotAmplitude == p.authored.rotAmplitude);
        CHECK(run->frequency == doctest::Approx(7.0f));
        CHECK(run->duration  == doctest::Approx(0.0f));
        CHECK(run->blendIn   == doctest::Approx(0.2f));
        CHECK(run->blendOut  == doctest::Approx(0.5f));
        CHECK(run->seed == 42u);
        s.stop();
        CHECK_FALSE(s.isPlaying());
        // The named twin is the same call.
        CHECK(Cam::playShakeAsset(boom).isPlaying());
        // No asset there, or no path at all: no shake.
        CHECK(Cam::playShake(Engine::Content::CameraShakeAsset("Shakes/Nope.hasset")).id() == 0u);
        CHECK(Cam::playShake(Engine::Content::CameraShakeAsset{}).id() == 0u);
    }

    // The registry: an asset pin of kind CameraShake, a CameraShake handle out.
    const HE::impl::ApiFn* row = HE::impl::find("Rendering.Camera.playShakeAsset");
    REQUIRE(row != nullptr);
    REQUIRE(row->params.size() == 1);
    CHECK(row->params[0].type == HorizonCode::PinType::String);
    CHECK(std::string(row->params[0].typeName) == "asset:CameraShake");
    CHECK(std::string(row->results[0].handle) == "CameraShake");
    CHECK(HE::impl::cpp::callExpr(*row, "api", { "p" }) == "Engine::Rendering::Camera::playShakeAsset(p)");
    const auto shake = row->invoke(c, { Value::ofString("Shakes/Boom.hasset") });
    REQUIRE(shake.size() == 1);
    CHECK(shake[0].i != 0);
    CHECK(HE::impl::find("Rendering.Camera.CameraShake.isPlaying")->invoke(c, shake)[0].b);

    // Lua: the path in, an Engine.CameraShake with its methods out.
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local s = Engine.Rendering.Camera.playShakeAsset('Shakes/Boom.hasset')\n"
        "_G._playing = s:isPlaying() and 1 or 0\n"
        "s:stop()\n"
        "_G._stopped = s:isPlaying() and 0 or 1\n"));
    CHECK(engine.getGlobalNumber("_playing") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_stopped") == doctest::Approx(1.0));

    // Without a rig nothing shakes, asset or not.
    HorizonWorld bare;
    mainCamera(bare, false);
    HE::impl::Ctx b{ &bare, nullptr, &cm };
    Engine::detail::CallerScope scope(b);
    CHECK(Cam::playShake(Engine::Content::CameraShakeAsset("Shakes/Boom.hasset")).id() == 0u);
}

TEST_CASE("Engine::Rendering::Effects and Material: the entity's emitter and material, as members")
{
    ContentManager cm;
    HorizonWorld world;
    const auto fx = world.createEntity("Fx");
    world.addComponent(fx, TransformComponent{});
    world.registry().emplace<ParticleSystemComponent>(fx, ParticleSystemComponent{});
    const auto plain = world.createEntity("Plain");
    HE::impl::Ctx c{ &world, nullptr, &cm };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(static_cast<uint32_t>(fx));
        const Engine::ParticleEmitter em = e.particleEmitter();
        CHECK(em.id() == e.id());
        CHECK(em.burst(7) == 7);
        CHECK(em.isPlaying());
        em.stop();
        CHECK(world.registry().get<ParticleSystemComponent>(fx).stopping);
        em.play();
        CHECK_FALSE(world.registry().get<ParticleSystemComponent>(fx).stopping);
        // No emitter, no material: silent zeros.
        const Engine::Entity p(static_cast<uint32_t>(plain));
        CHECK(p.particleEmitter().burst(3) == 0);
        CHECK_FALSE(p.material().setParam("Tint", Engine::Color(1.0f)));
        CHECK(p.material().param("Tint") == Engine::Color(0.0f));
    }

    // Lua: the accessor hands out an Engine.ParticleEmitter with its methods.
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local e = Engine.World.Entity.findByName('Fx')\n"
        "local em = e:particleEmitter()\n"
        "_G._n = em:burst(4)\n"
        "_G._playing = em:isPlaying() and 1 or 0\n"
        "_G._same = (em.id == e.id) and 1 or 0\n"
        "em:setRateScale(0.5); em:setSpeedScale(2); em:setSizeScale(3); em:setLifetimeScale(4)\n"
        "em:setRateScale()\n"                                            // left off = as authored
        "_G._ok = e:material():setParam('Tint', 1, 0, 0, 1) and 1 or 0\n"));
    CHECK(engine.getGlobalNumber("_n") == doctest::Approx(4.0));
    CHECK(engine.getGlobalNumber("_playing") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_same") == doctest::Approx(1.0));
    const ParticleEmitterModifiers& m = world.registry().get<ParticleSystemComponent>(fx).modifiers;
    CHECK(m.rateScale == 1.0f);
    CHECK(m.velocityScale == glm::vec3(2.0f));
    CHECK(m.sizeScale == 3.0f);
    CHECK(m.lifetimeScale == 4.0f);
    CHECK(engine.getGlobalNumber("_ok") == doctest::Approx(0.0));   // no material on it
    // No e:effects() view and no e:camera(): accessors are members, Camera takes no handle.
    REQUIRE(engine.exec("local e = Engine.World.Entity.findByName('Fx')\n"
                        "_G._views = (e.effects == nil and e.camera == nil and e.material ~= nil) and 1 or 0\n"));
    CHECK(engine.getGlobalNumber("_views") == doctest::Approx(1.0));
}

TEST_CASE("Engine API handles in HorizonCode: an emitter wire does not land on an Entity pin")
{
    auto engineNode = [](const char* id)
    {
        const HE::impl::ApiFn* fn = HE::impl::find(id);
        REQUIRE(fn != nullptr);
        HorizonCode::Node n;
        n.type = HorizonCode::NodeType::EngineCall;
        n.s = fn->id;
        n.hasArg = fn->isExec;
        for (const auto& p : fn->params)  n.params.push_back(HE::impl::toFuncParam(p));
        for (const auto& r : fn->results) n.results.push_back(HE::impl::toFuncParam(r));
        return n;
    };
    HorizonCode::Graph g;
    // Pure nodes: data-in 0, data-out 1.
    const int get = g.addNode(engineNode("Rendering.Effects.particleEmitter"));
    const int valid = g.addNode(engineNode("World.Entity.isValid"));
    const int playing = g.addNode(engineNode("Rendering.Effects.ParticleEmitter.isPlaying"));
    CHECK_FALSE(g.connect(get, 1, valid, 0));
    CHECK(g.connect(get, 1, playing, 0));
    // An untyped Int (a constant) still feeds a handle pin.
    HorizonCode::Node k;
    k.type = HorizonCode::NodeType::ConstInt;
    const int konst = g.addNode(k);
    CHECK(g.connect(konst, 0, valid, 0));

    // A list of asset pins takes any text list, and a list of handles goes through
    // For Each to a row of that handle. Exec rows: in 0, out 1, then the data pins.
    const int texts  = g.addNode(engineNode("Input.Actions.rebindConflicts"));   // pure: player 0, actions 1
    const int layers = g.addNode(engineNode("Audio.Playback.playLayers"));       // layers 2 … sounds 5
    const int fade   = g.addNode(engineNode("Audio.Playback.Sound.fadeTo"));
    HorizonCode::Node loop;
    loop.type = HorizonCode::NodeType::ForEach;
    const int each = g.addNode(loop);
    CHECK(g.connect(texts, 1, layers, 2));
    HorizonCode::adoptForEachElementType(g, layers, 5, each, 3);
    CHECK(g.connect(layers, 5, each, 3));
    CHECK(g.connect(each, 4, fade, 2));
    CHECK_FALSE(g.connect(layers, 5, fade, 2));   // the list is no Sound
}

TEST_CASE("Engine::Core::String: UTF-8 characters, not bytes, from C++ and the registry")
{
    namespace Str = Engine::Core::String;
    const std::string s = "Gr\xC3\xBC\xC3\x9F" "e \xE6\x97\xA5";   // "Grüße 日"
    CHECK(Str::length(s) == 7);
    CHECK(Str::byteLength(s) == 11);
    CHECK(Str::substring(s, 2, 2) == "\xC3\xBC\xC3\x9F");           // "üß", never half of one
    CHECK(Str::find(s, "e") == 4);
    CHECK(Str::find(s, "\xE6\x97\xA5") == 6);
    CHECK(Str::toUpper(s) == "GR\xC3\x9C\xC3\x9F" "E \xE6\x97\xA5"); // ß has no simple capital
    CHECK(Str::toLower("\xD0\x9F\xD0\xA0\xCE\xA3\xC3\x89") == "\xD0\xBF\xD1\x80\xCF\x83\xC3\xA9"); // ПРΣÉ
    CHECK(Str::toUpper("\xC4\x8D\xC5\xBE") == "\xC4\x8C\xC5\xBD");   // čž: both Latin Extended-A parities
    // An invalid byte is one character and passes through unchanged.
    const std::string bad = "a\xFF" "b";
    CHECK(Str::length(bad) == 3);
    CHECK(Str::toUpper(bad) == "A\xFF" "B");
    CHECK(Str::substring(bad, 1, 1) == "\xFF");
    CHECK(call("Core.String.length", { Value::ofString(s) })[0].i == 7);
    CHECK(call("Core.String.byteLength", { Value::ofString(s) })[0].i == 11);
}

TEST_CASE("Engine::Core::DateTime: UTC twins, a Weekday enum and a sub-second now")
{
    namespace Dt = Engine::Core::DateTime;
    const double T = 1000000000.5;   // 2001-09-09 01:46:40.5 UTC, a Sunday
    CHECK(Dt::utcYear(T) == 2001);
    CHECK(Dt::utcMonth(T) == 9);
    CHECK(Dt::utcDay(T) == 9);
    CHECK(Dt::utcHour(T) == 1);
    CHECK(Dt::utcMinute(T) == 46);
    CHECK(Dt::utcSecond(T) == 40);
    CHECK(Dt::utcWeekday(T) == Dt::Weekday::Sunday);
    CHECK(Dt::utcFormat(T, "%Y-%m-%d %H:%M:%S") == "2001-09-09 01:46:40");
    const auto wd = call("Core.DateTime.utcWeekday", { Value::ofDouble(T) });
    REQUIRE(wd.size() == 1);
    CHECK(wd[0].i == 0);
    CHECK(std::string(wd[0].typeName) == "engine:Core.DateTime.Weekday");
    // Two reads a few ms apart differ: the fraction is there.
    const double a = Dt::now();
    double b = a;
    for (int i = 0; i < 1000000 && b == a; ++i) b = Dt::now();
    CHECK(b > a);
    CHECK(b - a < 1.0);
}

TEST_CASE("Engine::Core::Timer: a Timer handle in C++ and Lua, logs at three levels")
{
    HE::impl::timer::cancelAll();
    const Engine::Timer t = Engine::Core::Timer::after(5.0f);
    CHECK(t.id() != 0);
    CHECK(t.isActive());
    CHECK(t.cancel());
    CHECK_FALSE(t.isActive());
    CHECK_FALSE(Engine::Timer().isActive());

    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local t = Engine.Core.Timer.every(1)\n"
        "_G._active = t:isActive() and 1 or 0\n"
        "_G._id = t.id\n"
        "_G._cancel = t:cancel() and 1 or 0\n"
        "_G._after = Engine.Core.Timer.isActive(t) and 1 or 0\n"
        "Engine.Core.Log.info('core info')\n"
        "Engine.Core.Log.warning('core warning')\n"
        "Engine.Core.Log.error('core error')\n"
        "_G._len = Engine.Core.String.length('\xC3\xA4\xC3\xB6')\n"
        "_G._wd = Engine.Core.DateTime.Weekday.Saturday\n"));
    CHECK(engine.getGlobalNumber("_active") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_id") > 0.0);
    CHECK(engine.getGlobalNumber("_cancel") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_after") == doctest::Approx(0.0));
    CHECK(engine.getGlobalNumber("_len") == doctest::Approx(2.0));
    CHECK(engine.getGlobalNumber("_wd") == doctest::Approx(6.0));
    HE::impl::timer::cancelAll();
}

// ── Engine::World part A (World.md): Level, Entity, Transform; Content.Assets ─
TEST_CASE("Engine::World::Level: a Zone handle in C++, the registry and Lua, queued like the load")
{
    (void)HE::impl::scene::takeRequests();
    HE::impl::scene::clearZones();
    // C++: the zone is not there before the app carried the load out.
    const Engine::Zone z = Engine::World::Level::loadAdditive("Levels/Cave.hescene", true, Engine::Vec3(5, 0, 0));
    CHECK(z.id() != 0);
    // Backlog B item 19: valid in the frame that asks for it (queued, then loading).
    CHECK(z.isValid());
    CHECK_FALSE(Engine::Zone(z.id() + 100).isValid());
    z.setVisible(true);   // queued behind the load
    auto reqs = HE::impl::scene::takeRequests();
    CHECK(z.isValid());                                   // taken by the app, still loading
    REQUIRE(reqs.size() == 2);
    CHECK(reqs[0].kind == 1);
    CHECK(reqs[0].pos.x == doctest::Approx(5.0f));
    CHECK(reqs[1].kind == 4);
    CHECK(reqs[1].flag);

    // …the app reports it loaded: now it is valid and knows its level.
    HE::impl::scene::noteZoneLoaded(static_cast<int>(z.id()), { "Levels/Cave.hescene", 0, {} });
    CHECK(z.isValid());
    CHECK(z.level().path() == "Levels/Cave.hescene");
    REQUIRE(Engine::World::Level::loadedZones().size() == 1);
    CHECK(Engine::World::Level::loadedZones()[0] == z);

    // Registry: zone pins are Zone handles; the old show/hide pair is one setVisible.
    CHECK(call("World.Level.Zone.isValid", { Value::ofInt(static_cast<int>(z.id())) })[0].b);
    CHECK(call("World.Level.Zone.level", { Value::ofInt(static_cast<int>(z.id())) })[0].s == "Levels/Cave.hescene");
    CHECK(std::string(HE::impl::find("World.Level.Zone.setVisible")->params[0].handle) == "Zone");
    CHECK(HE::impl::find("scene.showZone") == nullptr);

    // Lua: a Zone object with methods.
    HorizonWorld world;
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local zs = Engine.World.Level.loadedZones()\n"
        "local zz = Engine.Zone.new(zs[1])\n"
        "_G._valid = zz:isValid() and 1 or 0\n"
        "zz:unload()\n"));
    CHECK(engine.getGlobalNumber("_valid") == doctest::Approx(1.0));
    reqs = HE::impl::scene::takeRequests();
    REQUIRE(reqs.size() == 1);
    CHECK(reqs[0].kind == 2);
    CHECK(reqs[0].zone == static_cast<int>(z.id()));
    HE::impl::scene::clearZones();
    CHECK_FALSE(z.isValid());
}

TEST_CASE("Engine::World::Entity and Transform: free functions, members and views agree")
{
    HorizonWorld world;
    const auto hero = world.createEntity("Hero");
    world.addComponent(hero, TransformComponent{});
    const auto other = world.createEntity("Other");
    world.addComponent(other, TransformComponent{});
    world.registry().get<TransformComponent>(other).position = { 3.0f, 4.0f, 0.0f };

    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(static_cast<uint32_t>(hero));
        CHECK(e.name() == "Hero");
        e.transform().setPosition(Engine::Vec3(1, 2, 3));
        CHECK(Engine::World::Transform::position(e) == Engine::Vec3(1, 2, 3));
        CHECK(e.transform().worldPosition() == Engine::Vec3(1, 2, 3));
        e.transform().setRotation(Engine::Vec3(0, 90, 0));
        CHECK(e.transform().rotation().y == doctest::Approx(90.0f));
        CHECK(e.transform().scale() == Engine::Vec3(1.0f));
        CHECK(Engine::World::Transform::distance(Engine::Entity(static_cast<uint32_t>(other)),
                                                 Engine::Entity(static_cast<uint32_t>(other))) == doctest::Approx(0.0f));
        CHECK(Engine::World::Transform::distance(e, Engine::Entity()) == doctest::Approx(-1.0f));

        const Engine::Entity child = Engine::World::Entity::spawn(e, "");
        REQUIRE(child.isValid());
        CHECK(child.name() == "Entity");   // an empty name becomes "Entity"
        CHECK(child.isVisible());
        CHECK(child.object() == 0u);       // no class on it
        child.destroy();
        CHECK_FALSE(child.isValid());
        CHECK(Engine::World::Entity::self() == Engine::Entity());   // no caller entity in this scope
    }

    // Lua: methods on the handle, the transform as a view.
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    const bool ran = engine.exec(
        "local e = Engine.World.Entity.findByName('Hero')\n"
        "_G._name = e:name()\n"
        "e:transform():setPosition(Engine.Vec3(7, 0, 0))\n"
        "_G._x = e:transform():position().x\n"
        "_G._d = e:transform():distance(Engine.World.Entity.findByName('Other'))\n"
        "local s = Engine.World.Entity.spawn(e, 'Kid')\n"
        "_G._kid = s:isValid() and 1 or 0\n"
        "s:destroy()\n"
        "_G._gone = s:isValid() and 1 or 0\n"
        // The hierarchy and the world rotation: Hero at (7, 0, 0) turned 90, Other at (3, 4, 0).
        "local o = Engine.World.Entity.findByName('Other')\n"
        "_G._set = o:setParent(e) and 1 or 0\n"                        // Keep World left off = on
        "_G._stays = o:transform():worldPosition().x\n"
        "_G._up = o:parent().id == e.id and 1 or 0\n"
        "_G._first = Engine.Entity.new(e:children()[1]):name()\n"      // a list of ids
        "e:transform():setRotation(0, 180, 0)\n"
        "_G._yaw = o:transform():worldRotation().y\n"
        "o:transform():setWorldRotation(Engine.Vec3(0, 30, 0))\n"
        "_G._local = o:transform():rotation().y\n"
        "o:transform():lookAt(o:transform():worldPosition() + Engine.Vec3(4, 0, 0))\n"
        "_G._fx = o:transform():forward().x\n"
        "_G._cycle = e:setParent(o) and 1 or 0\n"
        "_G._free = (o:setParent(0) and not o:parent():isValid()) and 1 or 0\n"
        "_G._kept = o:transform():position().z\n"
        "_G._back = o:setParent(e, false) and o:transform():worldPosition().z or 0\n");
    INFO("lua said: " << engine.lastError());
    REQUIRE(ran);
    CHECK(engine.getGlobalNumber("_set") == 1.0);
    CHECK(engine.getGlobalNumber("_stays") == doctest::Approx(3.0));
    CHECK(engine.getGlobalNumber("_up") == 1.0);
    CHECK(engine.getGlobalString("_first") == "Other");
    CHECK(engine.getGlobalNumber("_yaw") == doctest::Approx(90.0));    // Hero turned another 90
    CHECK(engine.getGlobalNumber("_local") == doctest::Approx(-150.0));
    CHECK(engine.getGlobalNumber("_fx") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_cycle") == 0.0);
    CHECK(engine.getGlobalNumber("_free") == 1.0);
    CHECK(engine.getGlobalNumber("_kept") == doctest::Approx(4.0));    // swung round with Hero to (7, 4, 4)
    CHECK(engine.getGlobalNumber("_back") == doctest::Approx(-4.0));   // (7, 4, 4) as the offset now, under yaw 180
    CHECK(engine.getGlobalString("_name") == "Hero");
    CHECK(engine.getGlobalNumber("_x") == doctest::Approx(7.0));
    CHECK(engine.getGlobalNumber("_d") == doctest::Approx(std::sqrt(32.0)));   // (7,0,0) to (3,4,0)
    CHECK(engine.getGlobalNumber("_kid") == doctest::Approx(1.0));
    CHECK(engine.getGlobalNumber("_gone") == doctest::Approx(0.0));
}

#include <HorizonScene/Components/EnvironmentComponent.h>

TEST_CASE("Engine::World::Environment, Weather, Trails and Water: enums, colours, the WaterBody handle")
{
    namespace Env = Engine::World::Environment;
    namespace Wx  = Engine::World::Weather;
    namespace Tr  = Engine::World::Trails;
    HorizonWorld world;
    const auto sky = world.createEntity("Sky");
    world.addComponent(sky, EnvironmentComponent{});
    const auto& env = world.registry().get<EnvironmentComponent>(sky);

    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        Env::setCloudMode(Env::CloudMode::Volumetric);
        CHECK(env.cloudMode == 1);
        CHECK(Env::cloudMode() == Env::CloudMode::Volumetric);
        Env::setFogQuality(Env::EnvironmentQuality::High);
        CHECK(env.fogQuality == 2);
        Env::setCloudType(static_cast<Env::CloudType>(42));          // out of range: clamped
        CHECK(Env::cloudType() == Env::CloudType::Cumulonimbus);
        Env::setMoonPhaseAutomatic(true);
        CHECK(env.moonPhaseAuto);
        CHECK(Env::isMoonPhaseAutomatic());
        Env::setSunColor(Engine::Color(0.5f, 0.25f, 0.125f, 0.0f));
        CHECK(Env::sunColor() == Engine::Color(0.5f, 0.25f, 0.125f, 1.0f));   // opaque on the way back
        Wx::setRainAmount(0.75f);
        CHECK(env.rainAmount == doctest::Approx(0.75f));
        CHECK(Wx::rainAmount() == doctest::Approx(0.75f));

        Tr::stampFootprint(Engine::Vec2(10.125f, 10.125f), 1.0f, 0.5f, 0.0f, 0.8f, Tr::TrailSurface::Sand);
        CHECK(Tr::depthAt(Engine::Vec2(10.125f, 10.125f)) > 0.5f);
        CHECK(Tr::heightOffsetAt(Engine::Vec2(10.125f, 10.125f)) < 0.0f);
        Tr::clear();
        CHECK(Tr::depthAt(Engine::Vec2(10.125f, 10.125f)) == 0.0f);

        CHECK_FALSE(Engine::WaterBody().isValid());
        CHECK(Engine::WaterBody(3).isValid());
        // No landscape: every answer is the neutral one, through the view as through the function.
        const Engine::Entity notLand(static_cast<uint32_t>(sky));
        CHECK_FALSE(notLand.water().bodyAt(Engine::Vec2(0.0f)).isValid());
        CHECK_FALSE(Engine::World::Water::levelAt(notLand, Engine::Vec2(0.0f)).isWet);
    }

    // The registry: an enum pin, the weather fields in their own submodule.
    CHECK(HE::impl::find("World.Environment.setCloudStyle")->params[0].type == HorizonCode::PinType::Enum);
    CHECK(HE::impl::find("World.Environment.windSpeed") == nullptr);
    CHECK(HE::impl::find("World.Weather.windSpeed") != nullptr);
    CHECK(HE::impl::find("env.getWindSpeed") == nullptr);
    CHECK(HE::impl::replacementHint("env.setTimeOfDay") == "now World.Environment.setTimeOfDay");

    // Lua: the enum tables and the setters.
    ScriptContext ctx(world);
    auto& engine = ctx.engine();
    REQUIRE(engine.exec(
        "local E = Engine.World.Environment\n"
        "E.setFogMode(E.FogMode.Volumetric)\n"
        "_G._fog = E.fogMode()\n"
        "Engine.World.Weather.setSnowAmount(0.5)\n"
        "Engine.World.Trails.stampCapsule(40, 40, 50, 40, 0.3, 0.6, Engine.World.Trails.TrailSurface.Snow)\n"
        "_G._pressed = Engine.World.Trails.depthAt(45, 40)\n"));
    CHECK(engine.getGlobalNumber("_fog") == doctest::Approx(1.0));
    CHECK(env.fogMode == 1);
    CHECK(env.snowAmount == doctest::Approx(0.5f));
    CHECK(engine.getGlobalNumber("_pressed") > 0.3);
}

#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/CollisionSystem.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonCode/HorizonCodeRuntime.h>

namespace {
uint32_t physBox(HorizonWorld& world, const char* name, const glm::vec3& pos, RigidBodyType type)
{
    const auto e = world.createEntity(name);
    TransformComponent t; t.position = pos; t.scale = { 1.0f, 1.0f, 1.0f };
    world.addComponent(e, t);
    RigidBodyComponent rb; rb.type = type; rb.mass = 1.0f;
    world.addComponent(e, rb);
    return static_cast<uint32_t>(e);
}
} // namespace

TEST_CASE("Engine::Physics: a query skips its excluded entities in C++, the registry and Lua")
{
    namespace Qu = Engine::Physics::Query;
    HorizonWorld world;
    const uint32_t top    = physBox(world, "Top",    { 0.0f, 4.0f, 0.0f }, RigidBodyType::Static);
    const uint32_t bottom = physBox(world, "Bottom", { 0.0f, 0.0f, 0.0f }, RigidBodyType::Static);
    PhysicsWorld phys;
    phys.initialize(world);
    HE::impl::Ctx c{ &world, &phys, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        CHECK(Qu::raycast(Engine::Vec3(0, 10, 0), Engine::Vec3(0, -1, 0)).entity.id() == top);
        const Qu::RaycastHit past = Qu::raycast(Engine::Vec3(0, 10, 0), Engine::Vec3(0, -1, 0), 100.0f,
                                                Engine::Physics::CollisionMask::All, { Engine::Entity(top) });
        CHECK(past.entity.id() == bottom);
        CHECK(past.point.y == doctest::Approx(0.5f).epsilon(0.02));
        CHECK_FALSE(Qu::raycast(Engine::Vec3(0, 10, 0), Engine::Vec3(0, -1, 0), 100.0f,
                                Engine::Physics::CollisionMask::None).hit);
        CHECK(Qu::overlapSphere(Engine::Vec3(0, 2, 0), 5.0f, Engine::Physics::CollisionMask::All,
                                { Engine::Entity(bottom) }).size() == 1);
        CHECK(Engine::Entity(top).body().hasBody());
    }

    // The registry: the list is an Int array pin; a script that leaves the mask
    // and the list off still sees every channel.
    Value excl = Value::ofArray(HorizonCode::PinType::Int);
    excl.items.push_back(Value::ofInt(static_cast<int>(top)));
    auto out = HE::impl::find("Physics.Query.raycast")->invoke(c,
        { Value::ofVec3({ 0, 10, 0 }), Value::ofVec3({ 0, -1, 0 }), Value::ofFloat(100.0f), Value::ofInt(65535), excl });
    REQUIRE(out.size() == 9);
    CHECK(out[1].i == static_cast<int>(bottom));
    out = HE::impl::find("Physics.Query.raycast")->invoke(c, { Value::ofVec3({ 0, 10, 0 }), Value::ofVec3({ 0, -1, 0 }) });
    CHECK(out[0].b);
    CHECK(out[1].i == static_cast<int>(top));

    ScriptContext ctx(world);
    ctx.setPhysicsWorld(&phys);
    const std::string script =
        "local Q = Engine.Physics.Query\n"
        "local top = Engine.Entity.new(" + std::to_string(top) + ")\n"
        "local h = Q.raycast(Engine.Vec3.new(0, 10, 0), Engine.Vec3.new(0, -1, 0))\n"
        "_G._first = h.entity.id\n"
        "h = Q.raycast(Engine.Vec3.new(0, 10, 0), Engine.Vec3.new(0, -1, 0), 100, 65535, { top })\n"
        "_G._past = h.entity.id; _G._py = h.point.y\n"
        "_G._has = top:body():hasBody() and 1 or 0\n"
        "_G._hinge = Engine.Physics.JointType.Hinge\n";
    const bool ran = ctx.engine().exec(script.c_str());
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_first")) == top);
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_past")) == bottom);
    CHECK(ctx.engine().getGlobalNumber("_py") == doctest::Approx(0.5).epsilon(0.02));
    CHECK(ctx.engine().getGlobalNumber("_has") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_hinge") == 2.0);
}

TEST_CASE("Engine::Physics: a broken joint is the event OnJointBroken in HorizonCode and Lua")
{
    using namespace HorizonCode;
    HorizonWorld world;
    const uint32_t hook = physBox(world, "Hook", { 0.0f, 10.0f, 0.0f }, RigidBodyType::Static);
    const uint32_t load = physBox(world, "Load", { 0.0f, 8.0f, 0.0f }, RigidBodyType::Dynamic);
    PhysicsWorld phys;
    phys.initialize(world);
    HE::impl::Ctx c{ &world, &phys, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(Engine::Entity(load).joint().add(Engine::Entity(hook), Engine::Physics::JointType::Distance,
                                                 Engine::Vec3(0.0f), Engine::Vec3(0.0f), Engine::Vec3(0, 1, 0), 0, 0));
        REQUIRE(Engine::Physics::Joint::setBreakForce(Engine::Entity(load), 0.5f));   // m·g ≈ 9.8 N is far more
        CHECK_FALSE(Engine::Physics::Joint::add(Engine::Entity(load), Engine::Entity(hook),
                                                static_cast<Engine::Physics::JointType>(9), Engine::Vec3(0.0f),
                                                Engine::Vec3(0.0f), Engine::Vec3(0.0f), 0, 0));   // no such type
    }

    // The class on the load: Event OnJointBroken -> a := A.
    Graph g;
    Variable va; va.name = "a"; va.type = PinType::Int; g.variables.push_back(va);
    Node ev; ev.type = NodeType::Event; ev.s = "OnJointBroken";
    const int e = g.addNode(std::move(ev));
    REQUIRE(signatureOf(*g.findNode(e)).dataOuts.size() == 2);
    Node sa; sa.type = NodeType::SetVariable; sa.s = "a"; sa.propType = PinType::Int;
    const int s1 = g.addNode(std::move(sa));
    REQUIRE(g.connect(e, 0, s1, 0));
    REQUIRE(g.connect(e, 1, s1, 2));
    Runtime rt;
    const InstanceId hc = rt.add(std::move(g), {}, { "Content/Load.hasset", "Entity" });

    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("snap",
        "local M = {}\n"
        // Backlog B item 18: the entities arrive as Engine.Entity objects.
        "function M.onJointBroken(self, a, b) _G._a = a.id; _G._b = b:isValid() and b.id or -1; _G._n = (_G._n or 0) + 1 end\n"
        "return M\n"));
    const auto lua = ctx.createInstance("snap", static_cast<entt::entity>(hook));
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    for (int i = 0; i < 30; ++i)
    {
        phys.step(world, 1.0f / 60.0f);
        CollisionSystem::dispatch(phys, world, &ctx, { { hook, lua } }, &rt, { { load, hc } });
    }
    CHECK(ctx.lastError().empty());
    CHECK(rt.getVariable(hc, "a").i == static_cast<int>(load));
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_a")) == load);
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_b")) == hook);
    CHECK(ctx.engine().getGlobalNumber("_n") == 1.0);                    // once
    CHECK(phys.pollJointBroken().empty());                               // the dispatch drained it
}

TEST_CASE("Engine::Animation: rows, the entity views and neutral answers")
{
    HorizonWorld world;
    const auto bare = static_cast<uint32_t>(world.createEntity("Bare"));
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(bare);
        e.animator().setParam("speed", 2.0f);                   // no animator: nothing to write
        CHECK(e.animator().param("speed") == 0.0f);
        CHECK(e.animator().state().empty());
        CHECK(e.animator().layerNames().empty());
        CHECK_FALSE(e.sequence().play());
        CHECK(e.sequence().duration() == 0.0f);
        CHECK(Engine::Animation::Animator::notifiesOf("Content/Nope.hasset").empty());
    }
    CHECK(HE::impl::find("animator.setParam") == nullptr);
    CHECK(HE::impl::replacementHint("animator.getParam") == "now Animation.Animator.param");
    CHECK(std::string(HE::impl::find("Animation.Animator.notifiesOf")->params[0].typeName).rfind("asset:", 0) == 0);

    ScriptContext ctx(world);
    const std::string script =
        "local e = Engine.Entity.new(" + std::to_string(bare) + ")\n"
        "_G._st = e:animator():state()\n"
        "_G._pl = e:sequence():isPlaying() and 1 or 0\n";
    const bool ran = ctx.engine().exec(script.c_str());
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalString("_st").empty());
    CHECK(ctx.engine().getGlobalNumber("_pl") == 0.0);
}

// ── Engine::Gameplay (Gameplay.md): Movement, Locomotion, Navigation, Player ─
#include <HorizonScene/MovementSystem.h>
#include <HorizonScene/Components/MovementComponent.h>
#include <HorizonScene/Components/TransformComponent.h>

TEST_CASE("Engine::Gameplay: entity views, one jump, look pitch on the rig, Player handles in Lua")
{
    HorizonWorld world;
    const Entity hero = world.createEntity("Hero");
    world.addComponent(hero, TransformComponent{});
    world.addComponent(hero, MovementComponent{});
    const Entity cam = world.createEntity("Cam");
    CameraRigComponent rig;
    rig.pitch = 0.0f;
    rig.followedEntity = hero;
    world.addComponent(cam, rig);
    const auto id = static_cast<uint32_t>(hero);

    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(id);
        e.locomotion().setMaxSpeed(7.0f);
        CHECK(e.locomotion().maxSpeed() == doctest::Approx(7.0f));
        CHECK_FALSE(e.movement().isGrounded());              // no controller: neutral
        CHECK_FALSE(e.locomotion().jump());                  // no physics: refused
        CHECK(e.navigation().remainingDistance() == doctest::Approx(-1.0f));
        e.locomotion().look(0.0f, 10.0f);
    }
    MovementSystem::update(world, nullptr, 1.0f / 60.0f);
    CHECK(world.registry().get<CameraRigComponent>(cam).pitch == doctest::Approx(10.0f));

    CHECK(HE::impl::find("locomotion.jumpWith") == nullptr);
    CHECK(HE::impl::replacementHint("locomotion.jumpWith") == "now Gameplay.Locomotion.jump");
    CHECK(HE::impl::find("Gameplay.Locomotion.jump")->params.size() == 2);
    CHECK(HE::impl::find("Gameplay.Player.possess")->params[0].type == HorizonCode::PinType::Ref);

    HE::impl::player::clear();
    HE::impl::player::setControllers({ 7 });
    CHECK(Engine::Gameplay::Player::localPlayer(0).id() == 7u);
    CHECK(Engine::Gameplay::Player::localCount() == 1);
    CHECK(Engine::Player(7).index() == 0);
    CHECK_FALSE(Engine::Player(9).isLocal());

    ScriptContext ctx(world);
    const bool ran = ctx.engine().exec(
        "local p = Engine.Gameplay.Player.localPlayer(0)\n"
        "p:possess(Engine.PlayerCharacter.new(8))\n"
        "_G._ch = p:possessed().id\n"
        "_G._back = Engine.Gameplay.Player.localCharacter():controllerOf().id\n"
        "_G._idx = p:index()\n"
        "_G._ms = Engine.Entity.new(" + std::to_string(id) + "):locomotion():maxSpeed()\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_ch") == 8.0);
    CHECK(ctx.engine().getGlobalNumber("_back") == 7.0);
    CHECK(ctx.engine().getGlobalNumber("_idx") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_ms") == doctest::Approx(7.0));
    CHECK(HE::impl::player::possessed(7) == 8u);
    HE::impl::player::clear();
}

// ── Engine::Audio (Audio.md): Playback with a Sound handle, the runtime Mixer ──
#include <HorizonScene/AudioEngine.h>

TEST_CASE("Engine::Audio: play answers a Sound and success, the Mixer is its own layer")
{
    ContentManager cm;
    cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
    AudioEngine engine;
    REQUIRE(engine.init(/*noDevice=*/true));
    REQUIRE(engine.createBus("Music", 0.8f));
    HE::impl::Ctx c{};
    c.audio = &engine; c.content = &cm;
    const std::string clip = "Engine/Audio/Weather/Thunder.hasset";
    {
        Engine::detail::CallerScope scope(c);
        namespace Pb = Engine::Audio::Playback;
        const Pb::PlayResult r = Pb::playAt(clip, Engine::Vec3(1.0f, 2.0f, 3.0f), 1.0f, 1.0f, true);
        REQUIRE(r.success);
        CHECK(r.sound.isPlaying());
        CHECK(r.sound.isLooping());
        CHECK(r.sound.position() == Engine::Vec3(1.0f, 2.0f, 3.0f));
        r.sound.setLooping(false);
        CHECK_FALSE(r.sound.isLooping());
        r.sound.stop();
        CHECK_FALSE(r.sound.isPlaying());
        CHECK(r.sound.pitch() == doctest::Approx(1.0f));   // gone: the neutral answer

        const Pb::PlayResult miss = Pb::play("Sounds/NotThere.hasset");
        CHECK_FALSE(miss.success);
        CHECK_FALSE(miss.sound.isValid());

        // Three layers: project fader × player × runtime, none overwriting another.
        const Engine::Audio::AudioBus music("Music");
        CHECK(music.isValid() == false);   // no Settings host: only Master is known
        music.setVolume(0.5f);
        CHECK(music.volume() == doctest::Approx(0.5f));
        CHECK(engine.getBusVolume("Music") == doctest::Approx(0.8f));
        engine.setBusPlayerGain("Music", 0.25f);
        CHECK(Engine::Audio::Mixer::volume("Music") == doctest::Approx(0.5f));
        Engine::Audio::Mixer::setVolume("Music", 9.0f);     // clamped to 2
        CHECK(Engine::Audio::Mixer::volume("Music") == doctest::Approx(2.0f));
        Engine::Audio::Mixer::setVolume("Nope", 0.1f);      // unknown: warned, not created
        CHECK_FALSE(engine.hasBus("Nope"));
        Engine::Audio::Mixer::setVolume(Engine::Audio::AudioBus::Master, 0.75f);
        CHECK(engine.getMasterRuntimeGain() == doctest::Approx(0.75f));
        CHECK(engine.getMasterVolume() == doctest::Approx(1.0f));
        engine.resetRuntimeGains();
        CHECK(Engine::Audio::Mixer::volume("Music") == doctest::Approx(1.0f));
    }

    // The registry: two results, the Sound pin a handle.
    const HE::impl::ApiFn* play = HE::impl::find("Audio.Playback.play");
    REQUIRE(play != nullptr);
    REQUIRE(play->results.size() == 2);
    CHECK(std::string(play->results[0].handle) == "Sound");
    CHECK(HE::impl::find("audio.play") == nullptr);
    CHECK(HE::impl::replacementHint("audio.getTime") == "now Audio.Playback.Sound.time");
    CHECK(HE::impl::replacementHint("audio.setBusVolume") == "now Audio.Mixer.setVolume");

    // Lua: two returns, the first a Sound with its methods.
    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    ScriptContext::HostServices hs;
    hs.audio = &engine;
    ctx.setHostServices(std::move(hs));
    const bool ran = ctx.engine().exec(
        "local s, ok = Engine.Audio.Playback.play('" + clip + "', 1, 1, true)\n"
        "_G._ok = ok and 1 or 0\n"
        "_G._loop = s:isLooping() and 1 or 0\n"
        "s:setVolume(0.5)\n"
        "_G._vol = s:volume()\n"
        "s:stop()\n"
        "_G._after = s:isPlaying() and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_ok") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_loop") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_vol") == doctest::Approx(0.5));
    CHECK(ctx.engine().getGlobalNumber("_after") == 0.0);

    // Layers: a list of paths in, a list of ids out, each made a Sound by hand.
    const bool layered = ctx.engine().exec(
        "local l = Engine.Audio.Playback.playLayers({ '" + clip + "', 'Sounds/NotThere.hasset' }, 0, true)\n"
        "assert(#l == 2 and l[1] ~= 0 and l[2] == 0)\n"
        "_G.music = Engine.Sound.new(l[1])\n"
        "assert(music:isLooping() and music:volume() == 0)\n"
        "music:fadeTo(0.5, 0)\n"
        "assert(music:volume() == 0.5)\n"
        "music:setLowPass(500)\n"
        "music:setBus('Music')\n"
        "Engine.Audio.Mixer.setLowPass('Music', 500)\n"
        "_G._layer = l[1]\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(layered);
    const auto layer = static_cast<uint64_t>(ctx.engine().getGlobalNumber("_layer"));
    CHECK(engine.getSoundBus(layer) == "Music");
    REQUIRE(ctx.engine().exec("music:fadeOut()\nassert(music:isPlaying())\n"   // left off: a second
                              "music:fadeOut(0)\nassert(not music:isPlaying())\n"));
    engine.shutdown();
}

// ── Engine::Input (Input.md) ──────────────────────────────────────────────────
#include <Application/InputAssets.h>
TEST_CASE("Engine::Input: an enum pin default survives the file, Lua reads the devices by enum")
{
    // Set Input Mode is one node with the mode as an enum pin: the editor's pick
    // (the entry's number) has to come back from disk, or every saved graph
    // would set Game Only.
    HorizonCode::Graph g;
    HorizonCode::Node n;
    n.type = HorizonCode::NodeType::EngineCall;
    n.s = "Input.Routing.setMode";
    n.hasArg = true;
    for (const auto& p : HE::impl::find(n.s)->params) n.params.push_back(HE::impl::toFuncParam(p));
    Value ui = Value::ofInt(static_cast<int>(Engine::Input::InputMode::UIOnly));
    ui.type = HorizonCode::PinType::Enum;
    ui.typeName = "engine:Input.InputMode";
    n.pinDefaults[0] = ui;
    const int id = g.addNode(n);
    HorizonCode::Graph back;
    REQUIRE(HorizonCode::fromJson(HorizonCode::toJson(g), back));
    CHECK(back.findNode(id)->pinDefaults.at(0).i == static_cast<int>(Engine::Input::InputMode::UIOnly));

    // Every mouse input binds (answer 48): the sideways wheel is an axis source too.
    CHECK(HE::axisSourceFromName(HE::axisSourceName(AxisSource::MouseWheelX)) == AxisSource::MouseWheelX);
    CHECK(axisSourceIsDelta(AxisSource::MouseWheelX));

    // Lua: the enums are tables of numbers, the rows take them.
    HE::impl::input::clear();
    HE::impl::input::setKeysDown({ "Left Shift" });
    float axes[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f };
    bool buttons[16] = {};
    buttons[2] = true;   // West
    HE::impl::input::setGamepad(true, axes, 6, buttons, 16);
    HorizonWorld world;
    ScriptContext ctx(world);
    const bool ran = ctx.engine().exec(
        "local I = Engine.Input\n"
        "_G._shift = I.Keyboard.isDown(I.Key.LeftShift) and 1 or 0\n"
        "_G._west = I.Gamepad.isDown(I.GamepadButton.West) and 1 or 0\n"
        "_G._rt = I.Gamepad.axis(I.GamepadAxis.RightTrigger)\n"
        "I.Routing.setMode(I.InputMode.UIOnly)\n"
        "_G._mode = I.Routing.mode()\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_shift") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_west") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_rt") == doctest::Approx(0.5));
    CHECK(ctx.engine().getGlobalNumber("_mode") == 2.0);
    HE::impl::input::setMode(HE::impl::input::Mode::GameAndUI);
    HE::impl::input::clear();
}

// ── Engine::UI (UI.md): the Widget and WidgetElement handles, typed events ─────
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <UIWidget/UIElement.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/WidgetManager.h>
#include <set>

TEST_CASE("Engine::UI: WidgetProperty is every animatable designer property, one to one")
{
    // The enum is the designer's number, colour and point rows without their
    // spaces. Every element type and every shared row is checked, so a property
    // added to an element without its WidgetProperty fails here.
    std::set<std::string> designer;
    auto collect = [&](const std::vector<HE::UIPropDesc>& props) {
        for (const HE::UIPropDesc& d : props)
            if (d.type == HE::UIPropType::Float || d.type == HE::UIPropType::Color || d.type == HE::UIPropType::Vec2)
                designer.insert(d.name);
    };
    collect(HE::uiBaseProperties());
    for (int t = 0; t < static_cast<int>(HE::UIWidgetType::COUNT); ++t)
        if (auto e = HE::makeUIElement(static_cast<HE::UIWidgetType>(t))) collect(e->allProperties());

    std::set<std::string> fromDesigner;
    for (const std::string& name : designer)
    {
        Engine::UI::WidgetProperty p{};
        INFO("designer property: " << name);
        CHECK(Engine::detail::widgetPropertyOf(name, p));
        fromDesigner.insert(Engine::enumName(p));
    }
    const auto& entries = enumDesc(Engine::UI::WidgetProperty{}).entries;
    CHECK(fromDesigner.size() == designer.size());   // no two rows fold into one entry
    for (const std::string& e : entries)
    {
        INFO("enum entry without a designer row: " << e);
        CHECK(fromDesigner.count(e) == 1);
    }
}

TEST_CASE("Engine::UI: Widget and WidgetElement handles from C++, the registry and Lua")
{
    ContentManager cm;
    int title = 0, box = 0, slider = 0, combo = 0, list = 0, pic = 0;
    {
        HE::UIWidgetTree tree;
        box    = tree.add(HE::UIWidgetType::VerticalBox);
        title  = tree.add(HE::UIWidgetType::Text);
        slider = tree.add(HE::UIWidgetType::Slider);
        combo  = tree.add(HE::UIWidgetType::ComboBox);
        list   = tree.add(HE::UIWidgetType::ListView);
        pic    = tree.add(HE::UIWidgetType::Image);
        tree.find(box)->name = "Box";
        tree.find(title)->name = "Title";
        tree.find(title)->parentId = box;
        tree.find(slider)->name = "Volume";
        tree.find(combo)->name = "Mode";
        tree.find(list)->name = "Items";
        tree.find(pic)->name = "Pic";
        tree.find(tree.add(HE::UIWidgetType::Button))->name = "Go";
        UIWidgetAsset a;
        a.treeJson = HE::uiWidgetTreeToJson(tree);
        a.path     = "mem://ui_module.hasset";
        cm.registerWidget(std::move(a));

        TextureAsset tex;
        tex.type = HE::AssetType::Texture; tex.name = "Pic"; tex.path = "mem://ui_module_tex.hasset";
        tex.width = tex.height = 1; tex.channels = 4;
        tex.data.assign(4, 255);
        cm.registerTexture(std::move(tex));
        MaterialAsset mat;
        mat.type = HE::AssetType::Material; mat.name = "Glass"; mat.path = "mem://ui_module_mat.hasset";
        cm.registerMaterial(std::move(mat));
    }
    HorizonWorld world;
    HE::impl::Ctx c{ &world, nullptr, &cm };

    using Engine::UI::WidgetProperty;
    Engine::Widget w;
    {
        Engine::detail::CallerScope scope(c);
        w = Engine::UI::Widget::create("mem://ui_module.hasset");
        REQUIRE(w.isValid());
        CHECK_FALSE(w.isVisible());               // made hidden
        w.show();
        CHECK(w.isVisible());

        const Engine::WidgetElement t = w.element("Title");
        REQUIRE(t.isValid());
        CHECK(t == w.element("Title"));           // equal elements, equal handles
        CHECK_FALSE(w.element("Nope").isValid());
        CHECK(t.name() == "Title");
        CHECK(t.parent() == w.element("Box"));
        CHECK_FALSE(w.element("Box").parent().isValid());
        t.setText("Hello");
        CHECK(t.text() == "Hello");

        const Engine::WidgetElement v = w.element("Volume");
        v.setValue(0.25f);
        CHECK(v.value() == doctest::Approx(0.25f));
        // Zero seconds writes at once; a property the element lacks is refused.
        CHECK(v.animateColor(WidgetProperty::HandleColor, Engine::Color(1, 0, 0, 1), 0.0f));
        CHECK_FALSE(t.animate(WidgetProperty::HeaderHeight, 3.0f, 0.0f));
        CHECK(t.animate(WidgetProperty::RenderOpacity, 0.5f, 1.0f, Engine::UI::UIEase::OutBack));
        CHECK(t.stopAnimation(WidgetProperty::RenderOpacity) == 1);

        const Engine::WidgetElement m = w.element("Mode");
        m.setItems({ "Easy", "Normal", "Hard" });
        CHECK(m.selectedIndex() == 0);           // a ComboBox starts on its first option
        CHECK(m.selectedText() == "Easy");
        REQUIRE(world.widgets().setElementProp(static_cast<int>(w.id()), combo, "Selected Index",
                                               HE::UIPropValue::ofInt(2)));
        CHECK(m.selectedText() == "Hard");
        m.setItems({ "Easy" });                  // the pick no longer fits: cleared
        CHECK(m.selectedIndex() == -1);
        CHECK(m.selectedText().empty());

        using Engine::UI::ListSelectionMode;
        CHECK(w.setSelectionMode("Items", ListSelectionMode::Multiple));
        CHECK(w.selectionMode("Items") == ListSelectionMode::Multiple);
        CHECK_FALSE(w.setSelectionMode("Title", ListSelectionMode::None));   // not a list
    }
    // Outside a caller's scope there is no world: neutral answers.
    CHECK_FALSE(Engine::UI::Widget::isVisible(w));
    CHECK(Engine::UI::WidgetElement::text(Engine::WidgetElement(1)).empty());

    // The registry: the Widget is a Ref (what Create Widget hands out), the element an Int.
    const auto el = HE::impl::find("UI.Widget.element")->invoke(c, { Value::ofRef(w.id()), Value::ofString("Title") });
    REQUIRE(el.size() == 1);
    const auto txt = HE::impl::find("UI.WidgetElement.text")->invoke(c, { el[0] });
    REQUIRE(txt.size() == 1);
    CHECK(txt[0].s == "Hello");
    CHECK(HE::impl::find("widget.animate") == nullptr);
    CHECK(HE::impl::replacementHint("widget.animate") == "now UI.WidgetElement.animate");

    // Picture, material, font, enabled, opacity and focus by row.
    {
        auto call = [&](const char* id, std::vector<Value> args) {
            const auto* row = HE::impl::find(id);
            REQUIRE(row != nullptr);
            return row->invoke(c, args);
        };
        const Value self  = Value::ofRef(w.id());
        const Value picEl = call("UI.Widget.element", { self, Value::ofString("Pic") })[0];
        const Value go    = call("UI.Widget.element", { self, Value::ofString("Go") })[0];
        const auto live = [&] { return world.widgets().tree(static_cast<int>(w.id()))->find(pic); };
        CHECK(std::string(HE::impl::find("UI.WidgetElement.setImage")->params[1].typeName) == "asset:Texture");
        CHECK(std::string(HE::impl::find("UI.WidgetElement.setMaterial")->params[1].typeName) == "asset:Material");
        CHECK(std::string(HE::impl::find("UI.WidgetElement.setFont")->params[1].typeName) == "asset:Font");

        CHECK(call("UI.WidgetElement.setImage", { picEl, Value::ofString("mem://ui_module_tex.hasset") })[0].b);
        CHECK(live()->texture == "mem://ui_module_tex.hasset");
        CHECK_FALSE(call("UI.WidgetElement.setImage", { picEl, Value::ofString("mem://none.hasset") })[0].b);
        CHECK(live()->texture == "mem://ui_module_tex.hasset");
        CHECK(call("UI.WidgetElement.setMaterial", { picEl, Value::ofString("mem://ui_module_mat.hasset") })[0].b);
        CHECK(live()->material == "mem://ui_module_mat.hasset");
        CHECK_FALSE(call("UI.WidgetElement.setFont", { picEl, Value::ofString("") })[0].b);   // no text, no font
        CHECK(call("UI.WidgetElement.setFont", { el[0], Value::ofString("") })[0].b);

        CHECK(call("UI.WidgetElement.setOpacity", { go, Value::ofFloat(0.5f) }).empty());
        CHECK(call("UI.WidgetElement.opacity", { go })[0].f == doctest::Approx(0.5f));

        // Unwired, the Widget pin of Get Focused Element is the graph's own widget.
        CHECK(HE::impl::find("UI.Widget.focusedElement")->params[0].selfDefault);
        CHECK(call("UI.Widget.focusedElement", { self })[0].i == 0);
        CHECK(call("UI.WidgetElement.focus", { go })[0].b);
        CHECK(call("UI.Widget.focusedElement", { self })[0].i == go.i);
        CHECK_FALSE(call("UI.WidgetElement.focus", { el[0] })[0].b);      // a label

        CHECK(call("UI.WidgetElement.isEnabled", { go })[0].b);
        CHECK(call("UI.WidgetElement.setEnabled", { go, Value::ofBool(false) }).empty());
        CHECK_FALSE(call("UI.WidgetElement.isEnabled", { go })[0].b);
        CHECK_FALSE(call("UI.WidgetElement.focus", { go })[0].b);
    }

    // A widget event's sender, as the native adapter makes it: the caller's own element.
    {
        HE::impl::Ctx self = c;
        self.self = w.id();
        Engine::detail::CallerScope scope(self);
        CHECK(Engine::detail::widgetElementOfCaller(title) == w.element("Title"));
        CHECK(Engine::UI::Widget().self() == w);
    }

    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    const bool ran = ctx.engine().exec(
        "local w = Engine.UI.Widget.create('mem://ui_module.hasset')\n"
        "local t = w:element('Title')\n"
        "t:setText('from lua')\n"
        "_G._txt = t:text()\n"
        "_G._name = t:parent():name()\n"
        "_G._vis = w:isVisible() and 1 or 0\n"
        "w:show()\n"
        "local go, pic = w:element('Go'), w:element('Pic')\n"
        "_G._focus = go:focus() and w:focusedElement():name() or 'refused'\n"
        "go:setOpacity(go:opacity() - 0.75)\n"
        "_G._opacity = go:opacity()\n"
        "go:setEnabled(false)\n"
        "_G._enabled = go:isEnabled() and 1 or 0\n"
        "_G._image = pic:setImage('mem://ui_module_tex.hasset') and 1 or 0\n"
        "_G._material = pic:setMaterial('mem://ui_module_mat.hasset') and 1 or 0\n"
        "_G._font = t:setFont('mem://none.hasset') and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalString("_focus") == "Go");
    CHECK(ctx.engine().getGlobalNumber("_opacity") == doctest::Approx(0.25));
    CHECK(ctx.engine().getGlobalNumber("_enabled") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_image") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_material") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_font") == 0.0);
    CHECK(ctx.engine().getGlobalString("_txt") == "from lua");
    CHECK(ctx.engine().getGlobalString("_name") == "Box");
    CHECK(ctx.engine().getGlobalNumber("_vis") == 0.0);
}

TEST_CASE("Engine::UI: the two hover pairs are one, and old graphs load as it")
{
    using HorizonCode::findEngineEvent;
    CHECK(findEngineEvent("OnHoverEnter") != nullptr);
    CHECK(findEngineEvent("OnHoverExit") != nullptr);
    for (const char* old : { "OnHovered", "OnUnhovered", "OnMouseEnter", "OnMouseLeave" })
    {
        INFO(old);
        CHECK(findEngineEvent(old) == nullptr);
    }
    HorizonCode::Graph g;
    for (const char* old : { "OnMouseEnter", "OnUnhovered" })
    {
        HorizonCode::Node ev;
        ev.type = HorizonCode::NodeType::Event;
        ev.s = old;
        ev.elem = 3;
        g.addNode(ev);
    }
    HorizonCode::Graph back;
    REQUIRE(HorizonCode::fromJson(HorizonCode::toJson(g), back));
    REQUIRE(back.nodes.size() == 2);
    CHECK(back.nodes[0].s == "OnHoverEnter");
    CHECK(back.nodes[1].s == "OnHoverExit");
    CHECK(back.nodes[0].elem == 3);
}

TEST_CASE("Engine::UI: a Tab Box's, Splitter's and Accordion's old events load as OnValueChanged")
{
    HorizonCode::Graph g;
    for (const char* old : { "OnTabChanged", "OnSplitChanged", "OnSectionToggled" })
    {
        HorizonCode::Node ev;
        ev.type = HorizonCode::NodeType::Event;
        ev.s = old;
        ev.elem = 7;
        ev.hasArg = true;
        ev.propType = HorizonCode::PinType::Int;
        const int e = g.addNode(ev);
        // What hung on it stays hung: the flow and the value, into a variable.
        HorizonCode::Node set;
        set.type = HorizonCode::NodeType::SetVariable;
        set.s = "v";
        set.propType = HorizonCode::PinType::Float;
        const int s = g.addNode(set);
        g.links.push_back({ e, 0, s, 0 });
        g.links.push_back({ e, 1, s, 2 });
    }
    HorizonCode::Graph back;
    REQUIRE(HorizonCode::fromJson(HorizonCode::toJson(g), back));
    REQUIRE(back.nodes.size() == 6);
    CHECK(back.links.size() == 6);
    back.nodes.erase(std::remove_if(back.nodes.begin(), back.nodes.end(),
        [](const HorizonCode::Node& n) { return n.type != HorizonCode::NodeType::Event; }), back.nodes.end());
    REQUIRE(back.nodes.size() == 3);
    for (const HorizonCode::Node& n : back.nodes)
    {
        CHECK(n.s == "OnValueChanged");
        CHECK(n.propType == HorizonCode::PinType::Float);
        CHECK(n.hasArg);
        CHECK(n.elem == 7);
    }
}

#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UITextComponent.h>
#include <HorizonScene/ScriptApi.h>

// Backlog A (items 1-5, 10): a widget event names its sender. HorizonCode's Event
// node has an Element pin (after its value pins), OnAnimationFinished carries the
// WidgetProperty, Lua hears the same events with an Engine.WidgetElement, and a
// handler that raises is logged.
TEST_CASE("Engine::UI: widget events name their element to HorizonCode and Lua")
{
    using namespace HorizonCode;
    (void)HE::impl::registry();   // registers UI.WidgetProperty
    HE::UIWidgetTree tree;
    const int play = tree.add(HE::UIWidgetType::Button);
    tree.find(play)->name = "Play";
    const int back = tree.add(HE::UIWidgetType::Panel);
    tree.find(back)->name = "Back";

    // OnClicked on any element: clicked := Element. OnAnimationFinished:
    // prop := Property, animElem := Element.
    Graph g;
    auto var = [&](const char* n, PinType t, const char* tn) {
        Variable v; v.name = n; v.type = t; if (tn) v.typeName = tn; g.variables.push_back(v); };
    var("clicked", PinType::Int, nullptr);
    var("prop", PinType::Enum, "engine:UI.WidgetProperty");
    var("animElem", PinType::Int, nullptr);
    auto event = [&](const char* name) { Node e; e.type = NodeType::Event; e.s = name; return g.addNode(std::move(e)); };
    auto set = [&](const char* v, PinType t, const char* tn) {
        Node n; n.type = NodeType::SetVariable; n.s = v; n.propType = t; if (tn) n.typeName = tn;
        return g.addNode(std::move(n)); };
    const int click = event("OnClicked");
    CHECK(eventElementPin(*g.findNode(click)) == 0);
    REQUIRE(signatureOf(*g.findNode(click)).dataOuts.size() == 1);
    CHECK(std::string(signatureOf(*g.findNode(click)).dataOuts[0].typeName) == "handle:WidgetElement");
    const int s1 = set("clicked", PinType::Int, nullptr);
    REQUIRE(g.connect(click, 0, s1, 0));
    REQUIRE(g.connect(click, 1, s1, 2));                        // Element
    const int fin = event("OnAnimationFinished");
    const NodeSig sig = signatureOf(*g.findNode(fin));
    REQUIRE(sig.dataOuts.size() == 2);                          // Property, then Element
    CHECK(sig.dataOuts[0].type == PinType::Enum);
    CHECK(std::string(sig.dataOuts[0].typeName) == "engine:UI.WidgetProperty");
    CHECK(eventElementPin(*g.findNode(fin)) == 1);
    // A value event keeps Value on pin 0, so saved links stay where they were.
    Node tc; tc.type = NodeType::Event; tc.s = "OnTextChanged"; tc.hasArg = true; tc.propType = PinType::String;
    CHECK(eventElementPin(tc) == 1);
    CHECK(eventElementPin([] { Node t; t.type = NodeType::Event; t.s = "OnTimer"; return t; }()) == -1);
    const int s2 = set("prop", PinType::Enum, "engine:UI.WidgetProperty");
    const int s3 = set("animElem", PinType::Int, nullptr);
    REQUIRE(g.connect(fin, 0, s2, 0));
    REQUIRE(g.connect(fin, 1, s2, 2));
    REQUIRE(g.connect(s2, 1, s3, 0));
    REQUIRE(g.connect(fin, 2, s3, 2));

    ContentManager cm;
    {
        UIWidgetAsset a;
        a.treeJson = HE::uiWidgetTreeToJson(tree);
        a.graphJson = toJson(g);
        a.path = "mem://ui_events.hasset";
        cm.registerWidget(std::move(a));
    }
    HorizonWorld world;
    HE::impl::Ctx c{ &world, nullptr, &cm };
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    REQUIRE(ctx.loadScript("menu",
        "local M = {}\n"
        "function M.onClicked(self, e) _G._clicked = e.id; _G._name = e:name() end\n"
        "function M.onAnimationFinished(self, e, p) _G._anim = e.id; _G._prop = p end\n"
        "function M.onTextChanged(self, e, t) _G._text = t end\n"
        "function M.onDismissed(self, w) _G._dismissed = w.id end\n"
        "function M.onClipFinished(self, w, clip) _G._clipW = w.id; _G._clip = clip end\n"
        "function M.onDragMoved(self, e, pos) error('drag handler broke') end\n"
        // Backlog B item 33: the widgets this script makes are its own.
        "function M.make(self, path) _G._made = Engine.UI.Widget.create(path).id end\n"
        "return M\n"));
    // A second script with the same handlers that made no widget: it hears none
    // of them (its entity UI's onHoverEnter(self) stays its own).
    REQUIRE(ctx.loadScript("bystander",
        "local M = {}\n"
        "function M.onClicked(self, e) _G._bystander = (_G._bystander or 0) + 1 end\n"
        "function M.onHoverEnter(self, e) _G._bystander = (_G._bystander or 0) + 1 end\n"
        "function M.onDismissed(self, w) _G._bystander = (_G._bystander or 0) + 1 end\n"
        "return M\n"));
    const auto ent = world.createEntity("Menu");
    const auto lua = ctx.createInstance("menu", ent);
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    const auto other = world.createEntity("Other");
    const auto bystander = ctx.createInstance("bystander", other);
    REQUIRE(bystander != ScriptEngine::kInvalidInstance);
    const ScriptContext::InstanceMap instances{ { static_cast<uint32_t>(ent), lua },
                                                { static_cast<uint32_t>(other), bystander } };
    world.widgets().setScriptEventSink([&](int wid, uint32_t el, const char* ev, const Value& arg)
    { WidgetScriptEvents::deliver(&ctx, instances, world.widgets().scriptOwner(wid), wid, el, ev, arg); });

    Engine::Widget w;
    Engine::WidgetElement playEl, backEl;
    REQUIRE(ctx.callRpc(lua, "make", { Value::ofString("mem://ui_events.hasset") }));
    {
        Engine::detail::CallerScope scope(c);
        w = Engine::Widget(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_made")));
        REQUIRE(w.isValid());
        CHECK(world.widgets().scriptOwner(static_cast<int>(w.id())) == lua);
        playEl = w.element("Play");
        backEl = w.element("Back");
        // Item 3: the widget a HorizonCode object is the logic of.
        CHECK(Engine::UI::Widget::ofScript(w.id()) == w);
        CHECK_FALSE(Engine::UI::Widget::ofScript(987654).isValid());
    }
    const auto of = HE::impl::find("UI.Widget.ofScript")->invoke(c, { Value::ofRef(w.id()) });
    REQUIRE(of.size() == 1);
    CHECK(of[0].ref == w.id());

    Runtime& rt = world.scripts();
    rt.fireOnClicked(w.id(), play);
    CHECK(rt.getVariable(w.id(), "clicked").i == static_cast<int>(playEl.id()));
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_clicked")) == playEl.id());
    CHECK(ctx.engine().getGlobalString("_name") == "Play");
    // A widget with no graph at all (what a Lua-driven widget is) is heard too.
    {
        UIWidgetAsset a;
        a.treeJson = HE::uiWidgetTreeToJson(tree);
        a.path = "mem://ui_plain.hasset";
        cm.registerWidget(std::move(a));
    }
    REQUIRE(ctx.callRpc(lua, "make", { Value::ofString("mem://ui_plain.hasset") }));
    REQUIRE(ctx.engine().exec(
        "_G._plainPlay = Engine.Widget.new(_G._made):element('Play').id\n"));
    const auto plain = static_cast<HorizonCode::InstanceId>(ctx.engine().getGlobalNumber("_made"));
    REQUIRE(plain != 0);
    rt.fireOnClicked(plain, play);
    CHECK(ctx.engine().getGlobalNumber("_clicked") == ctx.engine().getGlobalNumber("_plainPlay"));
    CHECK(ctx.engine().getGlobalNumber("_clicked") != static_cast<double>(playEl.id()));   // another widget's Play

    rt.fireOnTextChanged(w.id(), play, "typed");
    CHECK(ctx.engine().getGlobalString("_text") == "typed");
    rt.fireOnDismissed(w.id());
    // Item 32: the widget's own events name the widget.
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_dismissed")) == w.id());
    rt.fireOnClipFinished(w.id(), "Intro");
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_clipW")) == w.id());
    CHECK(ctx.engine().getGlobalString("_clip") == "Intro");
    // Item 33: the script that made no widget heard none of it.
    rt.fireOnHoverEnter(w.id(), play);
    CHECK(ctx.engine().getGlobalNumber("_bystander") == 0.0);
    // A widget nobody's script made (HorizonCode, a bare exec) reaches no script.
    REQUIRE(ctx.engine().exec("_G._orphan = Engine.UI.Widget.create('mem://ui_plain.hasset').id\n"));
    const double clickedBefore = ctx.engine().getGlobalNumber("_clicked");
    rt.fireOnClicked(static_cast<HorizonCode::InstanceId>(ctx.engine().getGlobalNumber("_orphan")), play);
    CHECK(ctx.engine().getGlobalNumber("_clicked") == clickedBefore);
    CHECK(ctx.engine().getGlobalNumber("_bystander") == 0.0);

    using Engine::UI::WidgetProperty;
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(backEl.animateColor(WidgetProperty::Color, Engine::Color(1, 0, 0, 1), 0.25f));
    }
    world.widgets().tick(0.5f);
    CHECK(rt.getVariable(w.id(), "prop").i == static_cast<int>(WidgetProperty::Color));
    CHECK(rt.getVariable(w.id(), "animElem").i == static_cast<int>(backEl.id()));
    CHECK(ctx.engine().getGlobalNumber("_prop") == static_cast<double>(WidgetProperty::Color));
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_anim")) == backEl.id());

    // Item 10: the raise inside a handler is logged, with the handler's name.
    static std::vector<std::string> logged;
    logged.clear();
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
    { if (r.message && std::string(r.message).find("onDragMoved") != std::string::npos) logged.push_back(r.message); }, nullptr);
    rt.fireOnDragMoved(w.id(), play, { 1.0f, 2.0f });
    HE::Log::removeSink(sink);
    REQUIRE_FALSE(logged.empty());
    CHECK(logged[0].find("drag handler broke") != std::string::npos);

    // Item 5: stop every tween of one element; Lua leaves the property off.
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(backEl.animate(WidgetProperty::CornerRadius, 8.0f, 2.0f));
        REQUIRE(backEl.animateColor(WidgetProperty::Color, Engine::Color(0, 1, 0, 1), 2.0f));
        CHECK(Engine::UI::WidgetElement::stopAnimation(backEl) == 2);   // no property: the whole element
        REQUIRE(backEl.animate(WidgetProperty::CornerRadius, 2.0f, 2.0f));
        CHECK(Engine::UI::WidgetElement::stopAllAnimations(backEl) == 1);
        REQUIRE(backEl.animate(WidgetProperty::CornerRadius, 3.0f, 2.0f));
    }
    const auto stopped = HE::impl::find("UI.WidgetElement.stopAllAnimations")->invoke(
        c, { Value::ofInt(static_cast<int>(backEl.id())) });
    REQUIRE(stopped.size() == 1);
    CHECK(stopped[0].i == 1);
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(backEl.animate(WidgetProperty::CornerRadius, 4.0f, 2.0f));
        REQUIRE(backEl.animate(WidgetProperty::RenderOpacity, 0.5f, 2.0f));
    }
    REQUIRE(ctx.engine().exec(
        "local w = Engine.UI.Widget.ofScript(" + std::to_string(w.id()) + ")\n"
        "_G._stopped = w:element('Back'):stopAnimation()\n"));
    CHECK(ctx.engine().getGlobalNumber("_stopped") == 2.0);

    // Item 4 / backlog B item 30: an UNWIRED Widget pin (the interpreter's mark)
    // is the calling widget; a wired 0 (an unset variable) is no widget and does
    // nothing, Hide and Destroy included.
    HE::impl::Ctx self = c;
    self.self = w.id();
    {
        Engine::detail::CallerScope scope(c);
        w.show();
        CHECK(w.isVisible());
    }
    HE::impl::find("UI.Widget.hide")->invoke(self, { Value::ofRef(0) });             // wired, empty
    HE::impl::find("UI.Widget.destroy")->invoke(self, { Value::ofRef(0) });
    {
        Engine::detail::CallerScope scope(c);
        CHECK(w.isValid());
        CHECK(w.isVisible());
    }
    Value unwired = Value::ofRef(0);
    unwired.typeName = HorizonCode::kUnwiredSelf;
    HE::impl::find("UI.Widget.hide")->invoke(self, { unwired });
    {
        Engine::detail::CallerScope scope(c);
        CHECK_FALSE(w.isVisible());
    }
}

// Backlog A item 6: the AudioBus handle from its name, in C++, the registry and Lua.
TEST_CASE("Engine::Audio: AudioBus(name), name() and isValid()")
{
    const Engine::Audio::AudioBus master("Master");
    CHECK(master.name() == "Master");
    CHECK(master.isValid());
    CHECK_FALSE(Engine::Audio::AudioBus("Nope").isValid());
    const auto made = call("Audio.AudioBus.AudioBus", { Value::ofString("Master") });
    REQUIRE(made.size() == 1);
    CHECK(made[0].s == "Master");
    CHECK(std::string(HE::impl::find("Audio.AudioBus.AudioBus")->results[0].typeName) == HE::impl::kAudioBusTypeName);
    CHECK(call("Audio.AudioBus.name", { Value::ofString("Music") })[0].s == "Music");
    CHECK(call("Audio.AudioBus.isValid", { Value::ofString("Master") })[0].b);
    CHECK_FALSE(call("Audio.AudioBus.isValid", { Value::ofString("Nope") })[0].b);

    HorizonWorld world;
    ScriptContext ctx(world);
    const bool ran = ctx.engine().exec(
        "local b = Engine.Audio.AudioBus('Master')\n"
        "_G._name = Engine.Audio.AudioBus.name(b)\n"
        "_G._valid = Engine.Audio.AudioBus.isValid(b) and 1 or 0\n"
        "_G._nope = Engine.Audio.AudioBus.isValid(Engine.Audio.AudioBus('Nope')) and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalString("_name") == "Master");
    CHECK(ctx.engine().getGlobalNumber("_valid") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_nope") == 0.0);
}

TEST_CASE("Engine::UI: Hud on the entity, Theme and Cursor by enum and Lua, MessageKind")
{
    HorizonWorld world;
    const Entity label = world.createEntity("Label");
    world.addComponent(label, UIElementComponent{});
    world.addComponent(label, UITextComponent{});
    const auto id = static_cast<uint32_t>(label);
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(id);
        e.hud().setText("Score: 3");
        CHECK(e.hud().text() == "Score: 3");
        e.hud().setPosition({ 10.0f, 20.0f });
        CHECK(e.hud().position().y == doctest::Approx(20.0f));
        e.hud().setVisible(false);
        CHECK_FALSE(Engine::UI::Hud::isVisible(e));

        using Engine::UI::ThemePreference;
        Engine::UI::Theme::setPreference(ThemePreference::Light);
        CHECK(Engine::UI::Theme::preference() == ThemePreference::Light);
        CHECK(Engine::UI::Theme::mode() == Engine::UI::ThemeMode::Light);
        CHECK_FALSE(Engine::UI::Theme::set("missing.hasset"));
    }
    CHECK(HE::impl::find("ui.setText") == nullptr);
    CHECK(HE::impl::replacementHint("theme.setMode") == "now UI.Theme.setPreference");
    CHECK(HE::impl::find("UI.Hud.setText")->params[0].selfDefault);   // a leading entity, as everywhere
    CHECK(std::string(HE::impl::find("UI.Dialog.showMessage")->params[2].typeName) == "engine:UI.MessageKind");
    CHECK(Engine::enumName(Engine::UI::MessageKind::Error) == "Error");

    ScriptApi::setCursorVisible(true);
    ScriptContext ctx(world);
    const bool ran = ctx.engine().exec(
        "Engine.UI.Cursor.setVisible(false)\n"
        "_G._cur = Engine.UI.Cursor.isVisible() and 1 or 0\n"
        "_G._txt = Engine.Entity.new(" + std::to_string(id) + "):hud():text()\n"
        "Engine.UI.Theme.setPreference(Engine.UI.ThemePreference.Dark)\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_cur") == 0.0);
    CHECK(ctx.engine().getGlobalString("_txt") == "Score: 3");
    CHECK_FALSE(ScriptApi::cursorVisible());
    ScriptApi::setCursorVisible(true);
    HE::impl::Ctx c2{ &world, nullptr, nullptr };
    Engine::detail::CallerScope scope(c2);
    CHECK(Engine::UI::Theme::preference() == Engine::UI::ThemePreference::Dark);
}

#include <HorizonScene/Components/UIImageComponent.h>
TEST_CASE("Engine::UI::Hud: picture, rotation and text size by registry row and by Lua")
{
    HorizonWorld world;
    const Entity icon = world.createEntity("Icon");
    world.addComponent(icon, UIElementComponent{});
    world.addComponent(icon, UIImageComponent{});
    world.addComponent(icon, UITextComponent{});
    ContentManager cm(std::filesystem::temp_directory_path().string());
    TextureAsset tex;
    tex.type = HE::AssetType::Texture;
    tex.name = "icon"; tex.path = "icon.hasset";
    tex.width = tex.height = 1; tex.channels = 4;
    tex.data.assign(4, 255);
    const HE::UUID texture = cm.registerTexture(std::move(tex));

    HE::impl::Ctx c{ &world, nullptr, &cm };
    Engine::detail::CallerScope scope(c);
    using V = HorizonCode::Value;
    auto call = [&](const char* id, std::vector<V> args) {
        const auto* row = HE::impl::find(id);
        REQUIRE(row != nullptr);
        CHECK(row->params[0].selfDefault);
        args.insert(args.begin(), V::ofInt(static_cast<int>(icon)));
        return row->invoke(c, args);
    };
    CHECK(std::string(HE::impl::find("UI.Hud.setImage")->params[1].typeName) == "asset:Texture");
    const auto image = [&] { return world.registry().get<UIImageComponent>(icon).textureAssetId; };

    CHECK(call("UI.Hud.setImage", { V::ofString("icon.hasset") })[0].b);
    CHECK(image() == texture);
    CHECK_FALSE(call("UI.Hud.setImage", { V::ofString("missing.hasset") })[0].b);
    CHECK(image() == texture);
    CHECK(call("UI.Hud.setRotation", { V::ofFloat(30.0f) }).empty());
    CHECK(call("UI.Hud.rotation", {})[0].f == doctest::Approx(30.0f));
    const glm::vec2 size = call("UI.Hud.textSize", {})[0].v2;
    CHECK(size.x > 0.0f);
    CHECK(size.y == doctest::Approx(UITextComponent{}.fontSize));

    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    const bool ran = ctx.engine().exec(
        "local h = Engine.Entity.new(" + std::to_string(static_cast<uint32_t>(icon)) + "):hud()\n"
        "h:setRotation(h:rotation() + 15)\n"
        "_G._deg = h:rotation()\n"
        "_G._w = h:textSize().x\n"
        "_G._missing = h:setImage('missing.hasset') and 1 or 0\n"
        "_G._off = h:setImage('') and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_deg") == doctest::Approx(45.0));
    CHECK(ctx.engine().getGlobalNumber("_w") == doctest::Approx(size.x));
    CHECK(ctx.engine().getGlobalNumber("_missing") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_off") == 1.0);
    CHECK(image() == HE::UUID{});
}

// ── Engine::Net (Net.md): Session, Replication, Rpc, Http ────────────────────
// Nothing here opens a socket: no host/join/refreshLan, and Http only with an
// empty URL (which never starts a request).
#include <HorizonScene/Net/NetGameSession.h>
#include <HorizonScene/Net/NetEvents.h>

TEST_CASE("Engine::Net: the enums mirror NetGameSession's, one to one")
{
    using S = NetGameSession::Status;
    using D = NetGameSession::DisconnectReason;
    using Engine::Net::Session::SessionStatus;
    using Engine::Net::Session::DisconnectReason;
    CHECK(enumDesc(SessionStatus{}).entries.size() == 5);
    CHECK(static_cast<int>(SessionStatus::Idle) == static_cast<int>(S::Idle));
    CHECK(static_cast<int>(SessionStatus::Hosting) == static_cast<int>(S::Hosting));
    CHECK(static_cast<int>(SessionStatus::Connecting) == static_cast<int>(S::Connecting));
    CHECK(static_cast<int>(SessionStatus::Joined) == static_cast<int>(S::Joined));
    CHECK(static_cast<int>(SessionStatus::Failed) == static_cast<int>(S::Failed));
    CHECK(enumDesc(DisconnectReason{}).entries.size() == 6);
    CHECK(static_cast<int>(DisconnectReason::Leave) == static_cast<int>(D::Leave));
    CHECK(static_cast<int>(DisconnectReason::Timeout) == static_cast<int>(D::Timeout));
    CHECK(static_cast<int>(DisconnectReason::Kicked) == static_cast<int>(D::Kicked));
    CHECK(static_cast<int>(DisconnectReason::Rejected) == static_cast<int>(D::Rejected));
    CHECK(static_cast<int>(DisconnectReason::VersionMismatch) == static_cast<int>(D::VersionMismatch));
    CHECK(static_cast<int>(DisconnectReason::WrongProject) == static_cast<int>(D::WrongProject));
    // The event's argument names the enum, and building the registry registered it.
    const HorizonCode::EngineEventDesc* ev = HorizonCode::findEngineEvent("OnDisconnected");
    REQUIRE(ev != nullptr);
    REQUIRE(ev->args.size() == 1);
    CHECK(ev->args[0].typeName == "engine:Net.Session.DisconnectReason");
    (void)HE::impl::registry();
    HE::EnumDef def;
    CHECK(HE::TypeRegistry::instance().getEnum("engine:Net.Session.DisconnectReason", def));
    CHECK(def.entries.size() == 6);
    CHECK(HorizonCode::findEngineEvent("OnLanSessionsChanged") != nullptr);
}

TEST_CASE("Engine::Net: offline answers, replicated variables and Http from C++, the registry and Lua")
{
    HorizonWorld world;
    const auto id = static_cast<uint32_t>(world.createEntity("Crate"));
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        namespace Se = Engine::Net::Session;
        CHECK(Se::isAuthority());
        CHECK_FALSE(Se::isClient());
        CHECK(Se::status() == Se::SessionStatus::Idle);
        const Engine::Player me = Se::localPlayer();
        CHECK(me.id() != 0u);
        CHECK(Se::playerAt(0) == me);
        CHECK(Se::playerAt(1).id() == 0u);
        CHECK(me.name().empty());          // no roster offline
        CHECK(me.ping() == 0.0f);
        me.kick(3);                        // not the host of anything: a no-op
        CHECK(Se::lanSessions().empty());
        CHECK_FALSE(Engine::LanSession().isValid());

        const Engine::Entity e(id);
        namespace Re = Engine::Net::Replication;
        CHECK(Re::declareVariable(e, "hp", 100, true));
        CHECK(Re::declareVariable(e, "tag", "red"));          // a literal is a string
        CHECK(e.net().declareVariable("spot", Engine::Vec3(1, 2, 3)));
        CHECK(e.net().setVariable("hp", 90));
        CHECK_FALSE(e.net().setVariable("hp", 1.5f));        // declared Int: refused
        CHECK(Re::variableInt(e, "hp") == 90);
        CHECK(e.net().variableString("tag") == "red");
        CHECK(Re::variableVec3(e, "spot") == Engine::Vec3(1, 2, 3));
        CHECK(e.net().hasVariable("tag"));
        CHECK_FALSE(Re::hasVariable(e, "nope"));
        CHECK(e.net().owner().id() == 0u);
        CHECK(e.net().isLocallyControlled());
        // No HorizonCode class on it: a local call has nobody to run it.
        CHECK_FALSE(e.net().callServer("Open", 5, "north"));
        CHECK(Engine::Net::Rpc::sender().id() == 0u);

        const Engine::HttpRequest r = Engine::Net::Http::get("");   // never starts
        CHECK_FALSE(r.isValid());
        CHECK_FALSE(r.isDone());
        CHECK(r.status() == 0);
    }
    CHECK(call("Net.Replication.variableInt", { Value::ofInt(static_cast<int>(id)), Value::ofString("hp") }).at(0).i == 0);
    CHECK(HE::impl::replacementHint("net.getVarInt") == "now Net.Replication.variableInt");
    CHECK(HE::impl::replacementHint("net.localCharacter") == "now Gameplay.Player.localCharacter");
    CHECK(HE::impl::find("Net.Session.kick")->params[0].type == HorizonCode::PinType::Ref);

    ScriptContext ctx(world);
    const std::string script =
        "local e = Engine.Entity.new(" + std::to_string(id) + ")\n"
        "local R = Engine.Net.Replication\n"
        "_G._decl = R.declareVariable(e, 'speed', 1.5, false) and 1 or 0\n"
        "_G._set = R.setVariable(e, 'speed', 3) and 1 or 0\n"     // an integer into a Float
        "_G._speed = R.variable(e, 'speed')\n"
        "e:net():declareVariable('aim', Engine.Vec3(4, 5, 6))\n"
        "_G._aimY = R.variable(e, 'aim').y\n"
        "_G._typed = R.variableInt(e, 'hp')\n"
        "_G._has = e:net():hasVariable('aim') and 1 or 0\n"
        "_G._none = R.variable(e, 'nope') == nil and 1 or 0\n"
        "_G._rpc = e:net():callServer('Open', 5, Engine.Vec3(1, 2, 3)) and 1 or 0\n"
        "_G._cc = e:net():callClient(Engine.Net.Session.localPlayer(), 'Open') and 1 or 0\n"
        "local r = Engine.Net.Http.get('')\n"
        "_G._valid = r:isValid() and 1 or 0\n"
        "_G._idle = Engine.Net.Session.status() == Engine.Net.Session.SessionStatus.Idle and 1 or 0\n"
        "_G._name = Engine.Net.Session.localPlayer():name()\n";
    const bool ran = ctx.engine().exec(script.c_str());
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_decl") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_set") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_speed") == 3.0);
    CHECK(ctx.engine().getGlobalNumber("_aimY") == 5.0);
    CHECK(ctx.engine().getGlobalNumber("_typed") == 90.0);
    CHECK(ctx.engine().getGlobalNumber("_has") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_none") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_rpc") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_cc") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_valid") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_idle") == 1.0);
    CHECK(ctx.engine().getGlobalString("_name").empty());
}

TEST_CASE("Engine::Net: session and HTTP events reach HorizonCode and Lua with typed values")
{
    using namespace HorizonCode;
    HorizonWorld world;
    // The Game Instance: OnPlayerJoined -> who := Player, OnDisconnected -> why := Reason.
    Graph g;
    Variable who; who.name = "who"; who.type = PinType::Ref; g.variables.push_back(who);
    Variable why; why.name = "why"; why.type = PinType::Enum; why.typeName = "engine:Net.Session.DisconnectReason";
    g.variables.push_back(why);
    auto setOn = [&](const char* event, const char* var, PinType t, const char* typeName) {
        Node ev; ev.type = NodeType::Event; ev.s = event;
        const int e = g.addNode(std::move(ev));
        Node sv; sv.type = NodeType::SetVariable; sv.s = var; sv.propType = t;
        if (typeName) sv.typeName = typeName;
        const int s = g.addNode(std::move(sv));
        REQUIRE(g.connect(e, 0, s, 0));
        return std::pair<int, int>{ e, s };
    };
    const auto joined = setOn("OnPlayerJoined", "who", PinType::Ref, nullptr);
    g.findNode(joined.first)->hasArg = true;                // a one-value event, as the editor makes it
    g.findNode(joined.first)->propType = PinType::Ref;
    REQUIRE(g.connect(joined.first, 1, joined.second, 2));
    // …then valid := Is Valid(Player): a remote player is a valid reference.
    Variable valid; valid.name = "valid"; valid.type = PinType::Bool; g.variables.push_back(valid);
    Node isv; isv.type = NodeType::IsValid;
    const int iv = g.addNode(std::move(isv));
    Node sv2; sv2.type = NodeType::SetVariable; sv2.s = "valid"; sv2.propType = PinType::Bool;
    const int s2 = g.addNode(std::move(sv2));
    REQUIRE(g.connect(joined.second, 1, s2, 0));
    REQUIRE(g.connect(joined.first, 1, iv, 0));
    REQUIRE(g.connect(iv, 1, s2, 2));
    const auto gone = setOn("OnDisconnected", "why", PinType::Enum, "engine:Net.Session.DisconnectReason");
    REQUIRE(signatureOf(*g.findNode(gone.first)).dataOuts.size() == 1);
    REQUIRE(g.connect(gone.first, 1, gone.second, 2));
    Runtime rt;
    const InstanceId gi = rt.setGameInstance(std::move(g));
    REQUIRE(gi != 0);

    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("lobby",
        "local M = {}\n"
        "function M.onPlayerJoined(self, p) _G._p = p.id; _G._pn = p:name() end\n"
        "function M.onDisconnected(self, r) _G._r = r end\n"
        "function M.onLanSessionsChanged(self) _G._lan = (_G._lan or 0) + 1 end\n"
        "function M.onHttpResponse(self, req) _G._req = req.id; _G._ok = req:isDone() and 1 or 0 end\n"
        "return M\n"));
    const auto ent = world.createEntity("Lobby");
    const auto lua = ctx.createInstance("lobby", ent);
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    const NetEvents::InstanceMap instances{ { static_cast<uint32_t>(ent), lua } };

    NetGameSession::Event ev;
    ev.kind = NetGameSession::Event::Kind::PlayerJoined;
    ev.player = 7;
    NetEvents::dispatch(ev, &rt, &world, &ctx, &instances);
    ev = {};
    ev.kind = NetGameSession::Event::Kind::Disconnected;
    ev.reason = static_cast<int>(NetGameSession::DisconnectReason::Kicked);
    NetEvents::dispatch(ev, &rt, &world, &ctx, &instances);
    ev = {};
    ev.kind = NetGameSession::Event::Kind::LanSessionsChanged;
    NetEvents::dispatch(ev, &rt, &world, &ctx, &instances);
    NetEvents::dispatchHttp(42, &rt, &world, &ctx, &instances);

    // A joining player is a remote Player, the same handle the Session rows answer.
    const uint32_t seven = HE::impl::net::remotePlayerHandle(7);
    CHECK(rt.getVariable(gi, "who").ref == seven);
    CHECK(rt.getVariable(gi, "valid").b);
    CHECK(ctx.engine().getGlobalString("_pn").empty());        // a handle object, its members work
    CHECK(ctx.engine().getGlobalNumber("_ok") == 0.0);
    CHECK(rt.getVariable(gi, "why").i == static_cast<int>(Engine::Net::Session::DisconnectReason::Kicked));
    CHECK(ctx.lastError().empty());
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_p")) == seven);
    CHECK(ctx.engine().getGlobalNumber("_r") == 2.0);
    CHECK(ctx.engine().getGlobalNumber("_lan") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_req") == 42.0);
    HE::impl::Ctx c;
    CHECK(HE::impl::net::rosterOf(c, seven) == 7);

    // What decides that a LAN list changed: the rows a lobby shows.
    using Browser = HE::Net::LanBeacon::Browser;
    std::vector<Browser::Session> list(1);
    list[0].hostName = "Ana";
    list[0].participants = 1;
    const std::string before = NetGameSession::lanListSignature(list);
    list[0].participants = 2;
    CHECK(NetGameSession::lanListSignature(list) != before);
    CHECK(NetGameSession::lanListSignature({}) != before);
}

// ═══ Backlog B: the open items of Gameplay (6b), World (5b/5c) and backlog A ══

#include <HorizonScene/Components/TagComponent.h>
#include <Engine/Gameplay/Player.h>

TEST_CASE("Backlog B: tags on the entity in C++, the registry and Lua")
{
    HorizonWorld world;
    const auto coin = world.createEntity("Coin");
    const auto id = static_cast<uint32_t>(coin);
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(id);
        CHECK_FALSE(e.hasTag("Coin"));
        CHECK(e.tags().empty());
        e.addTag("Pickup");
        e.addTag("Coin");
        e.addTag("Coin");                       // once
        e.addTag("");                           // ignored
        CHECK(e.tags() == std::vector<std::string>{ "Coin", "Pickup" });
        CHECK(Engine::World::Entity::hasTag(e, "Coin"));
        CHECK_FALSE(e.hasTag("coin"));          // case-sensitive
        e.removeTag("Missing");                 // no error
        e.removeTag("Pickup");
        CHECK(e.tags() == std::vector<std::string>{ "Coin" });
        CHECK_FALSE(Engine::Entity().hasTag("Coin"));
    }
    // The last tag gone, the component goes too (a scene then writes no key).
    CHECK(world.registry().all_of<TagComponent>(coin));
    {
        const auto r = HE::impl::find("World.Entity.tags")->invoke(c, { Value::ofInt(static_cast<int>(id)) });
        REQUIRE(r.size() == 1);
        REQUIRE(r[0].items.size() == 1);
        CHECK(r[0].items[0].s == "Coin");
        CHECK(HE::impl::find("World.Entity.hasTag")->params[0].selfDefault);
    }
    ScriptContext ctx(world);
    REQUIRE(ctx.engine().exec(
        "local e = Engine.World.Entity.findByName('Coin')\n"
        "e:addTag('Enemy')\n"
        "_G._has = e:hasTag('Enemy') and 1 or 0\n"
        "_G._n = #e:tags()\n"
        "e:removeTag('Enemy'); e:removeTag('Coin')\n"
        "_G._after = #Engine.World.Entity.tags(e)\n"));
    CHECK(ctx.engine().getGlobalNumber("_has") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_n") == 2.0);
    CHECK(ctx.engine().getGlobalNumber("_after") == 0.0);
    CHECK_FALSE(world.registry().all_of<TagComponent>(coin));
}

TEST_CASE("Backlog B: MoveSpace on Locomotion, the Player class name, and in Lua")
{
    namespace Lo = Engine::Gameplay::Locomotion;
    CHECK(std::string(Engine::Gameplay::Player::kEngineBase) == "Player");
    CHECK(HorizonCode::findEngineClass("Player") != nullptr);
    CHECK(Engine::enumName(Lo::MoveSpace::Camera) == "Camera");
    CHECK(static_cast<int>(Lo::MoveSpace::World) == static_cast<int>(MovementComponent::Space::World));
    CHECK(static_cast<int>(Lo::MoveSpace::Camera) == static_cast<int>(MovementComponent::Space::Camera));

    HorizonWorld world;
    const auto hero = world.createEntity("Hero");
    world.addComponent(hero, MovementComponent{});
    const auto bare = world.createEntity("Bare");
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(static_cast<uint32_t>(hero));
        CHECK(e.locomotion().moveSpace() == Lo::MoveSpace::World);
        e.locomotion().setMoveSpace(Lo::MoveSpace::Camera);
        CHECK(world.registry().get<MovementComponent>(hero).moveSpace == MovementComponent::Space::Camera);
        CHECK(Lo::moveSpace(e) == Lo::MoveSpace::Camera);
        Lo::setMoveSpace(e, static_cast<Lo::MoveSpace>(7));          // no such space: ignored
        CHECK(Lo::moveSpace(e) == Lo::MoveSpace::Camera);
        CHECK(Lo::moveSpace(Engine::Entity(static_cast<uint32_t>(bare))) == Lo::MoveSpace::World);
    }
    CHECK(HE::impl::find("Gameplay.Locomotion.setMoveSpace")->params[1].type == HorizonCode::PinType::Enum);
    HE::impl::find("Gameplay.Locomotion.setMoveSpace")->invoke(c,
        { Value::ofInt(static_cast<int>(hero)), Value::ofInt(0) });
    CHECK(world.registry().get<MovementComponent>(hero).moveSpace == MovementComponent::Space::World);

    ScriptContext ctx(world);
    REQUIRE(ctx.engine().exec(
        "local L = Engine.Gameplay.Locomotion\n"
        "local e = Engine.World.Entity.findByName('Hero')\n"
        "e:locomotion():setMoveSpace(L.MoveSpace.Camera)\n"
        "_G._space = L.moveSpace(e)\n"));
    CHECK(ctx.engine().getGlobalNumber("_space") == 1.0);
}

TEST_CASE("Backlog B: the finer Water forms on Entity, lake() and WaterBody, in C++ and Lua")
{
    HorizonWorld world;
    const auto rock = world.createEntity("Rock");
    const auto id = static_cast<uint32_t>(rock);
    HE::impl::Ctx c{ &world, nullptr, nullptr };
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Entity e(id);
        // No landscape, no physics: every form gives the free function's neutral answer.
        CHECK(e.submergedShare() == Engine::World::Water::submergedShare(e));
        CHECK(e.buoyancy() == e.water().buoyancy());
        CHECK(e.lake().setLevel(3.0f) == Engine::World::Water::setLakeLevel(e, 3.0f));
        CHECK(e.lake().reshape() == -1);
        CHECK(e.lake().dig(1.0f, 1.0f) == -1);
        CHECK_FALSE(e.lake().remove());
        CHECK_FALSE(e.lake().body().isValid());
        const Engine::WaterBody body(3);
        CHECK(body.wetCellCount(e) == Engine::World::Water::wetCellCount(e, body));
        CHECK_FALSE(body.spline(e).isValid());
    }
    // The aliases are in the handle table the scripts are built from.
    const HE::impl::EngineHandle* entity = nullptr;
    for (const auto& h : HE::impl::engineHandles()) if (std::string(h.name) == "Entity") entity = &h;
    REQUIRE(entity != nullptr);
    CHECK(entity->aliases.size() == 7);

    ScriptContext ctx(world);
    const std::string script =
        "local e = Engine.Entity.new(" + std::to_string(id) + ")\n"
        "_G._share = e:submergedShare()\n"
        "_G._viewShare = e:water():submergedShare()\n"
        "_G._reshape = e:lake():reshape()\n"
        "_G._level = e:lake():setLevel(2) and 1 or 0\n"
        "_G._body = e:lake():body().id\n"
        "local b = Engine.WaterBody.new(3)\n"
        "_G._cells = b:wetCellCount(e)\n"
        "_G._spline = b:spline(e).id\n";
    const bool ran = ctx.engine().exec(script.c_str());
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_share") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_viewShare") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_reshape") == -1.0);
    CHECK(ctx.engine().getGlobalNumber("_level") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_body") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_cells") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_spline") == 0.0);
}

TEST_CASE("Backlog B: event vectors are Engine.Vec3 / Engine.Vec2, Vec2 pins take Engine.Vec2 (Lua)")
{
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("vec",
        "local M = {}\n"
        "function M.onThing(self, p, q, list)\n"
        "  _G._isV3 = getmetatable(p) == Engine.Vec3 and 1 or 0\n"
        "  _G._isV2 = getmetatable(q) == Engine.Vec2 and 1 or 0\n"
        "  _G._px = p.x; _G._p2 = p[2]; _G._qy = q.y; _G._q1 = q[1]\n"
        "  _G._len = (q * 2):length()\n"
        "  _G._listX = list[1][1]\n"   // inside a list a vector keeps the table form
        "end\n"
        "return M\n"));
    const auto e = world.createEntity("V");
    const auto inst = ctx.createInstance("vec", e);
    REQUIRE(inst != ScriptEngine::kInvalidInstance);
    Value list = Value::ofArray(HorizonCode::PinType::Vec3);
    list.items.push_back(Value::ofVec3({ 9.0f, 0.0f, 0.0f }));
    REQUIRE(ctx.callRpc(inst, "onThing", { Value::ofVec3({ 1.0f, 2.0f, 3.0f }), Value::ofVec2({ 3.0f, 4.0f }), list }));
    INFO("lua said: " << ctx.lastError());
    CHECK(ctx.engine().getGlobalNumber("_isV3") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_isV2") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_px") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_p2") == 2.0);
    CHECK(ctx.engine().getGlobalNumber("_qy") == 4.0);
    CHECK(ctx.engine().getGlobalNumber("_q1") == 3.0);
    CHECK(ctx.engine().getGlobalNumber("_len") == doctest::Approx(10.0));
    CHECK(ctx.engine().getGlobalNumber("_listX") == 9.0);

    // A Vec2 pin takes an Engine.Vec2 and still two numbers; a Vec2 result is one.
    REQUIRE(ctx.engine().exec(
        "local T = Engine.World.Trails\n"
        "T.stampFootprint(Engine.Vec2(10.125, 10.125), 1, 0.5, 0, 0.8, T.TrailSurface.Sand)\n"
        "_G._d1 = T.depthAt(Engine.Vec2(10.125, 10.125))\n"
        "_G._d2 = T.depthAt(10.125, 10.125)\n"
        "local m = Engine.Input.Mouse.position()\n"
        "_G._mouse = getmetatable(m) == Engine.Vec2 and 1 or 0\n"
        "T.clear()\n"));
    CHECK(ctx.engine().getGlobalNumber("_d1") > 0.5);
    CHECK(ctx.engine().getGlobalNumber("_d1") == ctx.engine().getGlobalNumber("_d2"));
    CHECK(ctx.engine().getGlobalNumber("_mouse") == 1.0);
}

TEST_CASE("Backlog B: a collision hands Lua the other entity as Engine.Entity (other:hasTag)")
{
    HorizonWorld world;
    const uint32_t ground = physBox(world, "Ground", { 0.0f, 0.0f, 0.0f }, RigidBodyType::Static);
    const uint32_t crate  = physBox(world, "Crate",  { 0.0f, 1.2f, 0.0f }, RigidBodyType::Dynamic);
    world.registry().emplace<TagComponent>(static_cast<entt::entity>(ground), TagComponent{ { "Floor" } });
    PhysicsWorld phys;
    phys.initialize(world);
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("crate",
        "local M = {}\n"
        "function M.onCollisionEnter(self, other, contact)\n"
        "  _G._other = other.id\n"
        "  _G._floor = other:hasTag('Floor') and 1 or 0\n"
        "end\n"
        "return M\n"));
    const auto lua = ctx.createInstance("crate", static_cast<entt::entity>(crate));
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    for (int i = 0; i < 60 && ctx.engine().getGlobalNumber("_other") == 0.0; ++i)
    {
        phys.step(world, 1.0f / 60.0f);
        CollisionSystem::dispatch(phys, world, ctx, { { crate, lua } });
    }
    INFO("lua said: " << ctx.lastError());
    CHECK(static_cast<uint32_t>(ctx.engine().getGlobalNumber("_other")) == ground);
    CHECK(ctx.engine().getGlobalNumber("_floor") == 1.0);
}

TEST_CASE("Backlog B: the C++ AudioBus constructor warns about an unknown name")
{
    static std::vector<std::string> said;
    said.clear();
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
    { if (r.message && std::string(r.message).find("audio buses") != std::string::npos) said.push_back(r.message); }, nullptr);
    const Engine::Audio::AudioBus nope("NoSuchBus");
    const Engine::Audio::AudioBus master("Master");
    const Engine::Audio::AudioBus quiet("AlsoNone", Engine::Audio::AudioBus::Unchecked{});
    HE::Log::removeSink(sink);
    CHECK_FALSE(nope.isValid());
    CHECK(master.isValid());
    CHECK(quiet.name() == "AlsoNone");
    REQUIRE(said.size() == 1);
    CHECK(said[0].find("NoSuchBus") != std::string::npos);
}

// ── Engine::Storage (step 10) ────────────────────────────────────────────────
#include <HorizonScene/StorageEvents.h>
#include <HorizonScene/AntiCheat/AntiCheatHost.h>
#include <filesystem>
#include <fstream>

namespace {
// A sandbox in the temp directory (never the player's real one) and a template
// with a Float, a String, a Vec3, an Enum and a Struct field.
struct StorageRig
{
    ContentManager cm;
    std::filesystem::path root;
    std::string oldRoot;
    static constexpr const char* kStats = "Content/T/StorageStats.hasset";
    static constexpr const char* kTpl   = "mem://storage_template";

    StorageRig() : root(std::filesystem::temp_directory_path() / "he_engine_storage_test")
    {
        (void)HE::impl::registry();   // registers the engine enum the Enum field names
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        oldRoot = HE::impl::fs::sandboxRoot();
        HE::impl::fs::setSandboxRoot(root.string());
        HE::impl::save::close();
        HE::StructDef stats;
        stats.name = "StorageStats"; stats.assetPath = kStats;
        HE::StructField lvl; lvl.name = "level"; lvl.type = HorizonCode::PinType::Int;
        lvl.defaultValue = Value::ofInt(1);
        stats.fields = { lvl };
        HE::TypeRegistry::instance().registerStruct(stats);

        HE::StructDef tpl;
        HE::StructField hp; hp.name = "hp"; hp.type = HorizonCode::PinType::Float;
        hp.defaultValue = Value::ofFloat(100.0f);
        HE::StructField title; title.name = "title"; title.type = HorizonCode::PinType::String;
        HE::StructField spawn; spawn.name = "spawn"; spawn.type = HorizonCode::PinType::Vec3;
        HE::StructField mode; mode.name = "mode"; mode.type = HorizonCode::PinType::Enum;
        mode.typeName = "engine:Net.AntiCheat.AntiCheatLevel";
        HE::StructField st; st.name = "stats"; st.type = HorizonCode::PinType::Struct; st.typeName = kStats;
        tpl.fields = { hp, title, spawn, mode, st };
        SaveGameTemplateAsset a;
        a.name = "StorageTemplate";
        a.path = kTpl;
        a.json = HE::TypeRegistry::structToJson(tpl);
        cm.registerSaveGameTemplate(std::move(a));
        HE::impl::save::setDefaultTemplate(kTpl);
    }
    ~StorageRig()
    {
        HE::impl::save::close();
        HE::impl::save::setDefaultTemplate("");
        HE::TypeRegistry::instance().removeType(kStats);
        HE::impl::fs::setSandboxRoot(oldRoot);
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};
} // namespace

TEST_CASE("Engine::Storage::SaveGame: a save in today's file form loads, the Save handle, Vec3 and Enum")
{
    StorageRig rig;
    namespace Sg = Engine::Storage::SaveGame;
    using Level = Engine::Net::AntiCheat::AntiCheatLevel;
    // The file shape is unchanged by the rework: a save written before it loads.
    std::filesystem::create_directories(rig.root / "Saves");
    std::ofstream(rig.root / "Saves" / "old.json")
        << R"({"template":"mem://storage_template","fields":{"hp":42,"title":"Ada","spawn":[1,2,3],)"
           R"("mode":2,"stats":{"__type":"Content/T/StorageStats.hasset","level":7}},"entities":{}})";

    HE::impl::Ctx c{};
    c.content = &rig.cm;
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Save old = Sg::load("old");
        REQUIRE(old.isValid());
        CHECK(Sg::activeId() == "old");
        CHECK(old.number("hp") == doctest::Approx(42.0f));
        CHECK(old.string("title") == "Ada");
        CHECK(Sg::vec3("spawn") == Engine::Vec3(1, 2, 3));
        CHECK(Sg::enumValue("mode", Level::Info) == Level::Confirmed);
        CHECK(Sg::number("mode") == doctest::Approx(2.0f));      // number still reads an Enum field
        CHECK(Sg::structValue("stats").find("\"level\":7") != std::string::npos);
        CHECK_FALSE(Sg::setVec3("hp", Engine::Vec3(0)));            // wrong field type: loud false
        CHECK(Sg::setVec3("spawn", Engine::Vec3(4, 5, 6)));
        CHECK(Sg::setEnum("mode", Level::Hard));
        CHECK(Sg::setStruct("stats", R"({"__type":"Content/T/StorageStats.hasset","level":9})"));
        CHECK(old.setNumber("hp", 50.0f));
        CHECK(old.write());

        // Another document makes the old handle stale: it reads its fallback and
        // writes nothing, instead of acting on the new one.
        const Engine::Save fresh = Sg::create("fresh");
        REQUIRE(fresh.isValid());
        CHECK_FALSE(old.isValid());
        CHECK(old.number("hp", -1.0f) == doctest::Approx(-1.0f));
        CHECK_FALSE(old.setNumber("hp", 1.0f));
        CHECK(fresh.number("hp") == doctest::Approx(100.0f));      // the template default
        fresh.close();
        CHECK_FALSE(fresh.isValid());
        CHECK(Sg::activeId().empty());
        CHECK_FALSE(Sg::create("bad id").isValid());

        // What was written reads back through load.
        REQUIRE(Sg::load("old").isValid());
        CHECK(Sg::number("hp") == doctest::Approx(50.0f));
        CHECK(Sg::vec3("spawn") == Engine::Vec3(4, 5, 6));
        CHECK(Sg::enumValue("mode", 0) == 3);
        CHECK(Sg::structValue("stats").find("\"level\":9") != std::string::npos);
        CHECK(Sg::list() == std::vector<std::string>{ "old" });
        CHECK_FALSE(Engine::Entity(0u).saveState());   // no play mode: the member answers false
    }

    // The registry: create answers the Save, its rows act on it.
    const auto* create = HE::impl::find("Storage.SaveGame.create");
    REQUIRE(create != nullptr);
    CHECK(std::string(create->results[0].handle) == "Save");
    const Value save = create->invoke(c, { Value::ofString("row") }).at(0);
    CHECK(HE::impl::find("Storage.SaveGame.Save.isValid")->invoke(c, { save }).at(0).b);
    const Value v3 = HE::impl::find("Storage.SaveGame.vec3")->invoke(
        c, { Value::ofString("spawn"), Value::ofVec3({ 9, 9, 9 }) }).at(0);
    CHECK(v3.v3 == Engine::Vec3(0));   // the field's default, not the fallback
    CHECK(HE::impl::replacementHint("save.getNumber") == "now Storage.SaveGame.number");
    CHECK(HE::impl::replacementHint("entity.saveState") == "now Storage.SaveGame.saveEntityState");

    // Lua: the handle, Vec3, enum members and a struct table.
    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&rig.cm);
    const bool ran = ctx.engine().exec(
        "local S = Engine.Storage.SaveGame\n"
        "local save = S.load('old')\n"
        "_G._valid = save:isValid() and 1 or 0\n"
        "_G._hp = save:number('hp')\n"
        "_G._y = S.vec3('spawn').y\n"
        "_G._mode = S.enumValue('mode')\n"
        "_G._hard = Engine.Net.AntiCheat.AntiCheatLevel.Hard\n"
        "local st = S.structValue('stats')\n"
        "st.level = st.level + 1\n"
        "_G._setStruct = S.setStruct('stats', st) and 1 or 0\n"
        "_G._level = S.structValue('stats').level\n"
        "save:setString('title', 'Grace')\n"
        "local other = S.create('lua')\n"
        "_G._stale = save:isValid() and 0 or 1\n"
        "_G._title = save:string('title', 'gone')\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_valid") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_hp") == 50.0);
    CHECK(ctx.engine().getGlobalNumber("_y") == 5.0);
    CHECK(ctx.engine().getGlobalNumber("_mode") == ctx.engine().getGlobalNumber("_hard"));
    CHECK(ctx.engine().getGlobalNumber("_setStruct") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_level") == 10.0);
    CHECK(ctx.engine().getGlobalNumber("_stale") == 1.0);
    CHECK(ctx.engine().getGlobalString("_title") == "gone");
}

TEST_CASE("Engine::Storage::Prefs: a set is memory; the interval, save() and a root change write")
{
    StorageRig rig;
    namespace Pr = Engine::Storage::Prefs;
    const auto file = rig.root / "Prefs.json";
    HE::impl::Ctx c{};
    {
        Engine::detail::CallerScope scope(c);
        Pr::clear();
        HE::impl::prefs::flush();
        Pr::setString("folder", "/work");
        Pr::setNumber("width", 1024.0f);
        Pr::setBool("tips", false);
        CHECK(Pr::string("folder") == "/work");
        CHECK(Pr::number("width") == doctest::Approx(1024.0f));
        CHECK_FALSE(Pr::boolean("tips", true));
        CHECK(Pr::number("folder", -1.0f) == doctest::Approx(-1.0f));   // another type: the fallback
    }
    auto onDisk = [&](const char* key) {
        std::ifstream in(file);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        return text.find(key) != std::string::npos;
    };
    CHECK_FALSE(onDisk("folder"));                       // owner answer 80: no write per set
    HE::impl::prefs::poll(1.0);
    CHECK_FALSE(onDisk("folder"));                       // the interval is not up
    HE::impl::prefs::poll(1.5);
    CHECK(onDisk("folder"));                             // …now it is

    CHECK(call("Storage.Prefs.has", { Value::ofString("width") }).at(0).b);
    call("Storage.Prefs.setString", { Value::ofString("theme"), Value::ofString("dark") });
    CHECK_FALSE(onDisk("theme"));
    CHECK(call("Storage.Prefs.save").at(0).b);           // explicit: at once
    CHECK(onDisk("theme"));

    // A pending change belongs to the root it was made under.
    call("Storage.Prefs.setString", { Value::ofString("late"), Value::ofString("x") });
    const auto other = rig.root / "elsewhere";
    HE::impl::fs::setSandboxRoot(other.string());
    CHECK(onDisk("late"));
    CHECK_FALSE(call("Storage.Prefs.has", { Value::ofString("late") }).at(0).b);   // the new root's file
    HE::impl::fs::setSandboxRoot(rig.root.string());
    CHECK(call("Storage.Prefs.string", { Value::ofString("late"), Value::ofString("") }).at(0).s == "x");

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.engine().exec("Engine.Storage.Prefs.setNumber('volume', 0.5)\n"
                              "_G._v = Engine.Storage.Prefs.number('volume', 1)\n"
                              "_G._s = Engine.Storage.Prefs.save() and 1 or 0"));
    CHECK(ctx.engine().getGlobalNumber("_v") == doctest::Approx(0.5));
    CHECK(ctx.engine().getGlobalNumber("_s") == 1.0);
    CHECK(onDisk("volume"));
    call("Storage.Prefs.clear");
    HE::impl::prefs::flush();
}

TEST_CASE("Engine::Storage::FileSystem: a FileWatch, and onFileChanged in HorizonCode and Lua")
{
    StorageRig rig;
    namespace Fs = Engine::Storage::FileSystem;
    HE::impl::Ctx c{};
    Engine::FileWatch w;
    {
        Engine::detail::CallerScope scope(c);
        CHECK(Fs::makeDirectory("notes"));
        CHECK(Fs::isDirectory("notes"));
        CHECK(Fs::writeText("notes/a.txt", "hi"));
        CHECK(Fs::readText("notes/a.txt") == "hi");
        CHECK(Fs::size("notes/a.txt") == doctest::Approx(2.0));
        CHECK(Fs::modifiedTime("notes/a.txt") > 0.0);
        CHECK(Fs::list("notes") == std::vector<std::string>{ "a.txt" });
        CHECK(Fs::copy("notes/a.txt", "notes/b.txt"));
        CHECK(Fs::rename("notes/b.txt", "notes/c.txt"));
        CHECK(Fs::remove("notes/c.txt"));
        CHECK_FALSE(Fs::exists("notes/c.txt"));
        CHECK_FALSE(Fs::watch("../outside").isValid());
        w = Fs::watch("notes");
        REQUIRE(w.isValid());
    }
    CHECK(std::string(HE::impl::find("Storage.FileSystem.watch")->results[0].handle) == "FileWatch");

    // The Game Instance's On File Changed and a Lua instance's onFileChanged.
    using namespace HorizonCode;
    Graph g;
    Variable got; got.name = "got"; got.type = PinType::String; g.variables.push_back(got);
    Node ev; ev.type = NodeType::Event; ev.s = "OnFileChanged"; ev.hasArg = true; ev.propType = PinType::String;
    const int en = g.addNode(std::move(ev));
    Node set; set.type = NodeType::SetVariable; set.s = "got"; set.propType = PinType::String;
    const int sn = g.addNode(std::move(set));
    REQUIRE(g.connect(en, 0, sn, 0));
    REQUIRE(g.connect(en, 1, sn, 2));
    Runtime rt;
    const InstanceId gi = rt.setGameInstance(std::move(g));
    REQUIRE(gi != 0);

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("ears", "local M = {}\n"
                                   "function M.onFileChanged(self, path) _G._path = path end\n"
                                   "return M\n"));
    const auto ent = world.createEntity("Ears");
    const auto lua = ctx.createInstance("ears", ent);
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    const StorageEvents::InstanceMap instances{ { static_cast<uint32_t>(ent), lua } };

    StorageEvents::dispatch(1.1, &rt, &world, &ctx, &instances);   // the baseline scan
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(Fs::writeText("notes/new.txt", "x"));
    }
    int fired = 0;
    for (int i = 0; i < 3 && fired == 0; ++i) fired = StorageEvents::dispatch(1.1, &rt, &world, &ctx, &instances);
    CHECK(fired == 1);
    CHECK(rt.getVariable(gi, "got").s == "notes/new.txt");
    CHECK(ctx.engine().getGlobalString("_path") == "notes/new.txt");

    // Stopped, the folder is quiet again.
    w.stop();
    {
        Engine::detail::CallerScope scope(c);
        REQUIRE(Fs::writeText("notes/more.txt", "y"));
    }
    CHECK(StorageEvents::dispatch(1.1, &rt, &world, &ctx, &instances) == 0);
    HE::impl::fs::clearWatches();
}

#include <HorizonScene/AntiCheat/AntiCheatEvents.h>
#include <HorizonScene/AntiCheat/AntiCheatService.h>
#include "HcEditorUtil.h"
// AntiCheatResponse is bit flags: HorizonCode's Respond To Report takes a SET as
// its pin default (the editor's ticks, HcEditorUtil enumFlagsLabel), it survives
// the file as the number, and the host gets exactly that set: 12 = Flag |
// Telemetry, and 0 = log only, neither of which is an entry of its own.
TEST_CASE("Engine::Net::AntiCheat: a set of responses as Respond To Report's pin default")
{
    using namespace HorizonCode;
    const char* kResp = "engine:Net.AntiCheat.AntiCheatResponse";
    REQUIRE(HE::impl::find("Net.AntiCheat.AntiCheatReport.respond") != nullptr);
    HE::EnumDef def;
    REQUIRE(HE::TypeRegistry::instance().getEnum(kResp, def));
    CHECK(def.flags);
    CHECK(HcEditorUtil::enumFlagsLabel(def, 12) == "Telemetry | Flag");
    CHECK(HcEditorUtil::enumFlagsLabel(def, 0) == "(none)");
    CHECK(HcEditorUtil::enumFlagsLabel(def, 8 | 128) == "Flag | 128");
    HE::EnumDef plain;
    REQUIRE(HE::TypeRegistry::instance().getEnum("engine:Net.AntiCheat.AntiCheatLevel", plain));
    CHECK_FALSE(plain.flags);

    for (const int mask : { 12, 0 })
    {
        INFO("responses: " << mask);
        Graph g;
        Node ev; ev.type = NodeType::Event; ev.s = "OnCheatDetected"; ev.hasArg = true; ev.propType = PinType::Int;
        const int en = g.addNode(std::move(ev));
        const HE::impl::ApiFn* fn = HE::impl::find("Net.AntiCheat.AntiCheatReport.respond");
        Node call; call.type = NodeType::EngineCall; call.s = fn->id; call.hasArg = true;
        for (const auto& p : fn->params) call.params.push_back(HE::impl::toFuncParam(p));
        Value v = Value::ofInt(mask); v.type = PinType::Enum; v.typeName = kResp;
        call.pinDefaults[1] = v;
        const int rn = g.addNode(std::move(call));
        REQUIRE(g.connect(en, 0, rn, 0));
        REQUIRE(g.connect(en, 1, rn, 2));
        Graph back;
        REQUIRE(fromJson(toJson(g), back));
        REQUIRE(back.findNode(rn)->pinDefaults.at(1).i == mask);

        HE::AntiCheat::AntiCheatService svc;
        HE::AntiCheat::AntiCheatHost host;
        host.attach(&svc, nullptr);
        Runtime rt;
        Runtime::Services s;
        s.callApi = [&](InstanceId, const std::string& id, const std::vector<Value>& args)
        {
            HE::impl::Ctx c{};
            c.antiCheat = &host;
            const HE::impl::ApiFn* row = HE::impl::find(id);
            return row ? row->invoke(c, args) : std::vector<Value>{};
        };
        rt.setServices(std::move(s));
        REQUIRE(rt.setGameInstance(std::move(back)) != 0);
        host.setEventSink([&](int reportId, const HE::AntiCheat::Report& r) {
            AntiCheatEvents::dispatch(reportId, r, &rt, nullptr, nullptr, nullptr, nullptr, nullptr);
        });
        svc.report(5, "Sight", 25.0f, "through a wall");   // Confirmed
        REQUIRE(host.pump() == 1);
        CHECK(host.stats().responded == 1);
        host.flush();
        CHECK(host.isFlagged(5) == (mask != 0));
        CHECK((host.stats().telemetryQueued > 0) == (mask != 0));
        CHECK(host.stats().kicked == 0);   // the policy's own answer was replaced
    }
}

TEST_CASE("Engine::Net::AntiCheat: the enums, the report's C++ class, the handle table")
{
    using L = Engine::Net::AntiCheat::AntiCheatLevel;
    CHECK(static_cast<int>(L::Info) == static_cast<int>(HE::AntiCheat::Level::Info));
    CHECK(static_cast<int>(L::Suspect) == static_cast<int>(HE::AntiCheat::Level::Suspect));
    CHECK(static_cast<int>(L::Confirmed) == static_cast<int>(HE::AntiCheat::Level::Confirmed));
    CHECK(static_cast<int>(L::Hard) == static_cast<int>(HE::AntiCheat::Level::Hard));
    // The response bits are the policy's, one to one (HE::AntiCheat::Response).
    using R = Engine::Net::AntiCheat::AntiCheatResponse;
    CHECK(static_cast<int>(R::Log) == static_cast<int>(HE::AntiCheat::Log));
    CHECK(static_cast<int>(R::Event) == static_cast<int>(HE::AntiCheat::Event));
    CHECK(static_cast<int>(R::Telemetry) == static_cast<int>(HE::AntiCheat::Telemetry));
    CHECK(static_cast<int>(R::Flag) == static_cast<int>(HE::AntiCheat::Flag));
    CHECK(static_cast<int>(R::Kick) == static_cast<int>(HE::AntiCheat::Kick));
    CHECK(static_cast<int>(R::Ban) == static_cast<int>(HE::AntiCheat::Ban));
    R parsed{};
    CHECK(Engine::enumFromName("Kick", parsed));
    CHECK(parsed == R::Kick);

    // Player's members and the entity's net() view reach the anti-cheat rows.
    for (const auto& [row, member] : std::vector<std::pair<const char*, const char*>>{
             { "Net.AntiCheat.report", "report" }, { "Net.AntiCheat.setPlayerLabel", "setLabel" },
             { "Net.AntiCheat.playerScore", "score" } })
    {
        const HE::impl::HandleRole r = HE::impl::handleRoleOf(*HE::impl::find(row));
        REQUIRE(r.handle != nullptr);
        CHECK(std::string(r.handle->name) == "Player");
        CHECK(r.name == member);
    }
    const HE::impl::HandleRole d = HE::impl::handleRoleOf(*HE::impl::find("Net.AntiCheat.expectDisplacement"));
    CHECK(d.form == HE::impl::HandleForm::View);
    CHECK(d.name == "net");
    const HE::impl::HandleRole s = HE::impl::handleRoleOf(*HE::impl::find("Storage.SaveGame.saveEntityState"));
    CHECK(s.form == HE::impl::HandleForm::Method);
    CHECK(s.name == "saveState");
}

// ── Engine::Platform (Platform.md) ────────────────────────────────────────────
#include <HorizonScene/PlatformEvents.h>
#include "platform_host_recorder.h"
// A recording window host: what the shipped game binds (GameApplication), so no
// real window opens. Window 7 is the one Open Window gets.
struct WindowRig
{
    HE::impl::Ctx c{};
    std::string mainTitle, titleOf;
    glm::vec2   mainSize{ 0.0f }, sizeOf{ 0.0f };
    int         closed = -1, shownIn = -1, minimized = 0;
    bool        maximized = false;
    WindowRig()
    {
        c.openWindow       = [](const std::string&, uint32_t, uint32_t) -> uint32_t { return 7; };
        c.closeWindow      = [this](uint32_t id) { closed = static_cast<int>(id); };
        c.setWindowTitleOf = [this](uint32_t, const std::string& t) { titleOf = t; };
        c.setWindowSizeOf  = [this](uint32_t, uint32_t w, uint32_t h) { sizeOf = { float(w), float(h) }; };
        c.windowSizeOf     = [](uint32_t id) { return id == 7 ? glm::vec2(400.0f, 300.0f) : glm::vec2(0.0f); };
        c.setWindowTitle   = [this](const std::string& t) { mainTitle = t; };
        c.setWindowSize    = [this](uint32_t w, uint32_t h) { mainSize = { float(w), float(h) }; };
        c.windowSize       = [] { return glm::vec2(1280.0f, 720.0f); };
        c.minimizeWindow     = [this] { ++minimized; };
        c.setWindowMaximized = [this](bool on) { maximized = on; };
        c.windowMaximized    = [this] { return maximized; };
    }
};

TEST_CASE("Engine::Platform::Window: the main window and a second one through one handle")
{
    namespace Wn = Engine::Platform::Window;
    WindowRig rig;
    {
        Engine::detail::CallerScope scope(rig.c);
        const Engine::Window main = Wn::main();
        CHECK(main.isValid());
        CHECK(main.isMain());
        main.setTitle("Notes");                    // was app.setTitle
        CHECK(rig.mainTitle == "Notes");
        main.setSize(Engine::Vec2(800.0f, 600.0f)); // was app.setSize
        CHECK(rig.mainSize == glm::vec2(800.0f, 600.0f));
        CHECK(main.size() == Engine::Vec2(1280.0f, 720.0f));
        main.close();                              // refused: that is App::quit
        CHECK(rig.closed == -1);

        const Engine::Window tools = Wn::open("Tools", Engine::Vec2(0.0f));
        REQUIRE(tools.isValid());
        CHECK(tools.id() == 7u);
        CHECK_FALSE(tools.isMain());
        tools.setTitle("Palette");
        CHECK(rig.titleOf == "Palette");
        tools.setSize(Engine::Vec2(640.0f, 480.0f));
        CHECK(rig.sizeOf == glm::vec2(640.0f, 480.0f));
        CHECK(tools.size() == Engine::Vec2(400.0f, 300.0f));
        tools.close();
        CHECK(rig.closed == 7);

        Wn::minimize();
        Wn::setMaximized(true);
        CHECK(Wn::isMaximized());
        CHECK(rig.minimized == 1);

        // An invalid handle does nothing at all.
        Engine::Window none;
        none.setTitle("x");
        CHECK(none.size() == Engine::Vec2(0.0f));
    }
    // Unbound (the editor): open is refused with an invalid handle.
    {
        HE::impl::Ctx bare{};
        Engine::detail::CallerScope scope(bare);
        CHECK_FALSE(Wn::open("Tools", Engine::Vec2(400.0f, 300.0f)).isValid());
        CHECK(Wn::main().size() == Engine::Vec2(0.0f));
    }

    // The rows: Window is an Int handle, its own submodule's rows are members.
    const HE::impl::ApiFn* setTitle = HE::impl::find("Platform.Window.Window.setTitle");
    REQUIRE(setTitle != nullptr);
    CHECK(std::string(setTitle->params[0].handle) == "Window");
    const HE::impl::HandleRole r = HE::impl::handleRoleOf(*setTitle);
    REQUIRE(r.handle != nullptr);
    CHECK(r.form == HE::impl::HandleForm::Method);
    CHECK(r.name == "setTitle");
    const Value mainId = HE::impl::find("Platform.Window.main")->invoke(rig.c, {})[0];
    CHECK(static_cast<uint32_t>(mainId.i) == Engine::Window::kMain);
    setTitle->invoke(rig.c, { mainId, Value::ofString("From a graph") });
    CHECK(rig.mainTitle == "From a graph");
    const Value tools = HE::impl::find("Platform.Window.open")->invoke(rig.c,
        { Value::ofString("T"), Value::ofVec2(glm::vec2(100.0f, 100.0f)) })[0];
    CHECK(tools.i == 7);
    CHECK(HE::impl::find("Platform.Window.Window.size")->invoke(rig.c, { tools })[0].v2 == glm::vec2(400.0f, 300.0f));
    CHECK(HE::impl::replacementHint("window.open") == "now Platform.Window.open");
    CHECK(HE::impl::replacementHint("hardware.displayWidth") == "now Platform.Hardware.displaySize");

    // Lua: the handle object, its members, the refused second window.
    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.engine().exec(
        "local W = Engine.Platform.Window\n"
        "local m = W.main()\n"
        "_G._main = (m:isValid() and m.id == W.main().id) and 1 or 0\n"
        "_G._open = W.open('Tools', Engine.Vec2.new(400, 300)):isValid() and 1 or 0\n"
        "_G._maxi = W.isMaximized() and 1 or 0\n"));
    CHECK(ctx.engine().getGlobalNumber("_main") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_open") == 0.0);   // nothing bound in a bare ScriptContext
    CHECK(ctx.engine().getGlobalNumber("_maxi") == 0.0);
}

// The same rows from Lua with a host bound the way the applications bind their
// scripts (HostServices::bindCtx). Before that hook the Lua Ctx carried quit and
// nothing else here, so every one of these calls was a silent no-op.
TEST_CASE("Engine::Platform from Lua: window, tray, menu, notification and autostart reach the host")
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
    const bool ran = ctx.engine().exec(
        "local P = Engine.Platform\n"
        "local W = P.Window\n"
        "local m = W.main()\n"
        "m:setTitle('Notes')\n"
        "m:setSize(Engine.Vec2.new(800, 600))\n"
        "_G._mainW = m:size().x\n"
        "local t = W.open('Tools', Engine.Vec2.new(400, 300))\n"
        "_G._toolsId = t.id\n"
        "t:setTitle('Palette')\n"
        "t:setSize(Engine.Vec2.new(640, 480))\n"
        "_G._toolsW = t:size().x\n"
        "t:close()\n"
        "W.minimize()\n"
        "W.setMaximized(true)\n"
        "_G._maxi = W.isMaximized() and 1 or 0\n"
        "P.App.requestRedraw()\n"
        "P.App.holdLoadingScreen(true)\n"
        "P.App.setLoadingProgress(0.5)\n"
        "P.App.holdLoadingScreen(false)\n"
        "P.App.setAutostart(true)\n"
        "_G._auto = P.App.isAutostartEnabled() and 1 or 0\n"
        "P.Tray.show('Tip')\n"
        "P.Tray.addItem('show', 'Show')\n"
        "P.Tray.clearMenu()\n"
        "P.Tray.hide()\n"
        "P.Menu.add('file', 'File')\n"
        "P.Menu.addItem('file', 'save', 'Save', 'Ctrl+S')\n"
        "P.Menu.addSeparator('file')\n"
        "P.Menu.setItemEnabled('save', true)\n"
        "P.Menu.setItemChecked('save', true)\n"
        "_G._en = P.Menu.isItemEnabled('save') and 1 or 0\n"
        "_G._ch = P.Menu.isItemChecked('save') and 1 or 0\n"
        "P.Menu.clear()\n"
        "_G._navail = P.Notification.isAvailable() and 1 or 0\n"
        "_G._shown = P.Notification.show('Hi', 'Body') and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(host.log == PlatformHostRecorder::expected());
    CHECK(ctx.engine().getGlobalNumber("_mainW") == 1280.0);
    CHECK(ctx.engine().getGlobalNumber("_toolsId") == 7.0);
    CHECK(ctx.engine().getGlobalNumber("_toolsW") == 400.0);
    CHECK(ctx.engine().getGlobalNumber("_maxi") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_auto") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_en") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_ch") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_navail") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_shown") == 1.0);
    ctx.setHostServices({});
    HE::impl::perm::set({});
}

TEST_CASE("Engine::Platform: menu, tray, notification, permissions and Run Program's ProcessResult")
{
    HE::impl::Ctx c{};
    std::vector<std::string> log;
    c.addMenu     = [&](const std::string& id, const std::string& label) { log.push_back("menu " + id + " " + label); };
    c.addMenuItem = [&](const std::string& m, const std::string& id, const std::string& label, const std::string& sc)
    { log.push_back("item " + m + " " + id + " " + label + " " + sc); };
    std::map<std::string, bool> enabled;
    c.setMenuItemEnabled = [&](const std::string& id, bool on) { enabled[id] = on; };
    c.menuItemEnabled = [&](const std::string& id) { return enabled.count(id) ? enabled[id] : false; };
    {
        Engine::detail::CallerScope scope(c);
        namespace Mn = Engine::Platform::Menu;
        Mn::add("file", "File");
        Mn::addItem("file", "save", "Save", "Ctrl+S");
        Mn::setItemEnabled("save", true);
        CHECK(Mn::isItemEnabled("save"));
        CHECK_FALSE(Mn::isItemEnabled("nope"));
        CHECK_FALSE(Engine::Platform::Notification::show("t", "x"));   // nothing bound: refused, with a warning
        CHECK_FALSE(Engine::Platform::Notification::isAvailable());
    }
    REQUIRE(log.size() == 2);
    CHECK(log[0] == "menu file File");
    CHECK(log[1] == "item file save Save Ctrl+S");

    // Permissions are read, not changed. Run Program refused without them: nothing starts.
    HE::impl::perm::set({ true, false, true });
    {
        Engine::detail::CallerScope scope(c);
        namespace Pm = Engine::Platform::Permissions;
        CHECK(Pm::isFilesGranted());
        CHECK_FALSE(Pm::isProcessesGranted());
        CHECK(Pm::isNetworkGranted());
        const Engine::Platform::Process::ProcessResult r =
            Engine::Platform::Process::run("definitely-not-a-program", { "--x" }, 1.0f);
        CHECK_FALSE(r.ok);
        CHECK(r.exitCode == -1);
    }
    const auto pins = HE::impl::find("Platform.Process.run")->invoke(c,
        { Value::ofString("definitely-not-a-program"), Value::ofArray(HorizonCode::PinType::String), Value::ofFloat(1.0f) });
    REQUIRE(pins.size() == 4);   // HorizonCode keeps four result pins
    CHECK_FALSE(pins[0].b);

    // Lua: one ProcessResult table; the permission readers.
    HorizonWorld world;
    ScriptContext ctx(world);
    const bool ran = ctx.engine().exec(
        "local r = Engine.Platform.Process.run('definitely-not-a-program', {'--x'}, 1)\n"
        "_G._ok = r.ok and 1 or 0\n"
        "_G._code = r.exitCode\n"
        "_G._files = Engine.Platform.Permissions.isFilesGranted() and 1 or 0\n");
    INFO("lua said: " << ctx.engine().lastError());
    REQUIRE(ran);
    CHECK(ctx.engine().getGlobalNumber("_ok") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_code") == -1.0);
    CHECK(ctx.engine().getGlobalNumber("_files") == 1.0);
    HE::impl::perm::set({});
}

TEST_CASE("Engine::Platform: the tray, menu, window-closed and focus events reach the Game Instance and Lua")
{
    using namespace HorizonCode;
    // A Game Instance graph storing what On Window Closed (typed Window) and On
    // Menu Item carry.
    Graph g;
    Variable win; win.name = "win"; win.type = PinType::Int; g.variables.push_back(win);
    Variable menu; menu.name = "menu"; menu.type = PinType::String; g.variables.push_back(menu);
    Node closedEv; closedEv.type = NodeType::Event; closedEv.s = "OnWindowClosed"; closedEv.hasArg = true; closedEv.propType = PinType::Int;
    const int ce = g.addNode(std::move(closedEv));
    {
        const auto sig = signatureOf(*g.findNode(ce));
        REQUIRE(sig.dataOuts.size() >= 1);
        CHECK(std::string(sig.dataOuts[0].typeName ? sig.dataOuts[0].typeName : "") == "handle:Window");
    }
    Node setWin; setWin.type = NodeType::SetVariable; setWin.s = "win"; setWin.propType = PinType::Int;
    const int sw = g.addNode(std::move(setWin));
    REQUIRE(g.connect(ce, 0, sw, 0));
    REQUIRE(g.connect(ce, 1, sw, 2));
    Node menuEv; menuEv.type = NodeType::Event; menuEv.s = "OnMenuItem"; menuEv.hasArg = true; menuEv.propType = PinType::String;
    const int me = g.addNode(std::move(menuEv));
    Node setMenu; setMenu.type = NodeType::SetVariable; setMenu.s = "menu"; setMenu.propType = PinType::String;
    const int sm = g.addNode(std::move(setMenu));
    REQUIRE(g.connect(me, 0, sm, 0));
    REQUIRE(g.connect(me, 1, sm, 2));
    Runtime rt;
    const InstanceId gi = rt.setGameInstance(std::move(g));
    REQUIRE(gi != 0);

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("shell", "local M = {}\n"
        "function M.onTrayItem(self, id) _G._tray = id end\n"
        "function M.onMenuItem(self, id) _G._menu = id end\n"
        "function M.onWindowClosed(self, w) _G._win = w.id; _G._isWin = (getmetatable(w) == getmetatable(Engine.Platform.Window.main())) and 1 or 0 end\n"
        "function M.onWindowFocusChanged(self, focused) _G._focus = focused and 1 or 0 end\n"
        "function M.onLanguageChanged(self, language) _G._told = (_G._told or '') .. language .. Engine.Localization.language() .. ';' end\n"
        "return M\n"));
    const auto ent = world.createEntity("Shell");
    const auto lua = ctx.createInstance("shell", ent);
    REQUIRE(lua != ScriptEngine::kInvalidInstance);
    const PlatformEvents::InstanceMap instances{ { static_cast<uint32_t>(ent), lua } };

    PlatformEvents::trayItem("open", &rt, &ctx, &instances);
    PlatformEvents::menuItem("save", &rt, &ctx, &instances);
    PlatformEvents::windowClosed(7, &rt, &ctx, &instances);
    PlatformEvents::focusChanged(false, &ctx, &instances);
    CHECK(rt.getVariable(gi, "menu").s == "save");
    CHECK(rt.getVariable(gi, "win").i == 7);
    CHECK(ctx.engine().getGlobalString("_tray") == "open");
    CHECK(ctx.engine().getGlobalString("_menu") == "save");
    CHECK(ctx.engine().getGlobalNumber("_win") == 7.0);
    CHECK(ctx.engine().getGlobalNumber("_isWin") == 1.0);   // an Engine.Window, not a number
    CHECK(ctx.engine().getGlobalNumber("_focus") == 0.0);

    // Localization's: once per change, with the language that runs now.
    HE::loc::setTables({ HE::loc::Table{ { "de", "en" }, { { "k", { "Ja", "Yes" } } } } });
    GameInstanceHost game;
    game.setGraph("");
    game.fireInit();
    CHECK_FALSE(PlatformEvents::language(game, &ctx, &instances));
    HE::loc::chooseLanguage({ "en" });
    CHECK(PlatformEvents::language(game, &ctx, &instances));
    CHECK_FALSE(PlatformEvents::language(game, &ctx, &instances));
    CHECK(ctx.engine().getGlobalString("_told") == "enen;");
    HE::loc::setTables({});
}

TEST_CASE("Engine::Scripting: the Object handle, the Game Instance, Json and Core::Value in C++, the registry and Lua")
{
    using namespace HorizonCode;
    Graph g;
    Variable score; score.name = "Score"; score.type = PinType::Int; score.f[0] = 5.0f;
    g.variables.push_back(score);
    Runtime rt;
    const InstanceId gi = rt.setGameInstance(std::move(g));
    REQUIRE(gi != 0);
    HorizonWorld world;
    ScriptContext ctx(world);
    ScriptContext::HostServices hs;
    hs.runtime = &rt;
    ctx.setHostServices(hs);
    HE::impl::Ctx c{};
    c.world = &world;
    c.runtime = &rt;

    {
        Engine::detail::CallerScope scope(c);
        const Engine::Object gio = Engine::Scripting::gameInstance();
        CHECK(gio.id() == gi);
        // An Entity converts to its object and stays that entity (no class here).
        const Engine::Object onEntity = Engine::Entity(77u);
        CHECK(onEntity.sourceEntity() == 77u);
        CHECK(onEntity.id() == 0u);
        CHECK(Engine::World::Entity::owner(Engine::Entity(77u)) == Engine::Entity(77u));
        const Engine::Json doc = gio.variable("Score");
        CHECK(doc.number("") == doctest::Approx(5.0f));
        CHECK(std::string(doc) == "5");
        CHECK(Engine::Json("{\"a\":{\"b\":2}}").withString("c", "x").string("c") == "x");
        CHECK(Engine::Json("{\"a\":{\"b\":2}}").count("a") == 0);
        CHECK(Engine::Json().isNull());
        CHECK(Engine::Core::Value(Value::ofInt(3)).number() == doctest::Approx(3.0f));
        CHECK(Engine::Core::Value(Value::ofDouble(2.5)).number() == doctest::Approx(2.5f));
        CHECK(Engine::Core::Value(Value::ofString("s")).number(-1.0f) == doctest::Approx(-1.0f));
        CHECK(Engine::Core::Value(Value::ofString("s")).string() == "s");
        CHECK(Engine::Core::Value(Value::ofBool(true)).boolean());
        CHECK_FALSE(Engine::Core::Value(Value::ofInt(1)).boolean());
        // Not a class it is: none.
        CHECK(gio.as(Engine::Content::ClassAsset("Content/Nope.hasset")).id() == 0u);
    }

    // The registry: Object pins are Ref pins typed handle:Object; an Int there
    // is an entity (what a script's Engine.Entity arrives as).
    CHECK(std::string(HE::impl::find("World.Entity.object")->results[0].handle) == "Object");
    CHECK(std::string(HE::impl::find("UI.Widget.ofScript")->params[0].handle) == "Object");
    const auto own = HE::impl::find("World.Entity.owner")->invoke(c, { Value::ofInt(77) });
    REQUIRE(own.size() == 1);
    CHECK(own[0].i == 77);
    const auto giRow = HE::impl::find("Scripting.gameInstance")->invoke(c, {});
    REQUIRE(giRow.size() == 1);
    CHECK(giRow[0].ref == gi);
    const auto var = HE::impl::find("Scripting.HorizonCode.variable")->invoke(
        c, { Value::ofRef(gi), Value::ofString("Score") });
    REQUIRE(var.size() == 1);
    CHECK(var[0].s == "5");
    CHECK(HE::impl::handleRoleOf(*HE::impl::find("Scripting.HorizonCode.variable")).name == "variable");
    CHECK(HE::impl::handleRoleOf(*HE::impl::find("World.Entity.owner")).form == HE::impl::HandleForm::Method);
    CHECK(HE::impl::handleRoleOf(*HE::impl::find("Scripting.Object.as")).form == HE::impl::HandleForm::Method);

    REQUIRE(ctx.engine().exec(
        "local gi = Engine.Scripting.gameInstance()\n"
        "_G._isObj = getmetatable(gi) == Engine.Object and 1 or 0\n"
        "_G._id = gi.id\n"
        "_G._score = gi:variable('Score'):number('', -1)\n"
        "_G._as = gi:as('Content/Nope.hasset').id\n"
        "_G._owner = Engine.World.Entity.owner(Engine.Entity.new(77)).id\n"
        "_G._val = Engine.Core.Value.number('x', 4) + Engine.Core.Value.number(2)\n"
        "_G._str = Engine.Core.Value.string(1, 'f') .. Engine.Core.Value.string('s')\n"
        "_G._json = Engine.Json('{\"a\":1}'):withNumber('b', 2):number('b')\n"
        "_G._beh = type(Engine.Scripting.Behavior) == 'table' and 1 or 0\n"));
    CHECK(ctx.engine().getGlobalNumber("_isObj") == 1.0);
    CHECK(ctx.engine().getGlobalNumber("_id") == static_cast<double>(gi));
    CHECK(ctx.engine().getGlobalNumber("_score") == 5.0);
    CHECK(ctx.engine().getGlobalNumber("_as") == 0.0);
    CHECK(ctx.engine().getGlobalNumber("_owner") == 77.0);
    CHECK(ctx.engine().getGlobalNumber("_val") == 6.0);
    CHECK(ctx.engine().getGlobalString("_str") == "fs");
    CHECK(ctx.engine().getGlobalNumber("_json") == 2.0);
    CHECK(ctx.engine().getGlobalNumber("_beh") == 1.0);
}
