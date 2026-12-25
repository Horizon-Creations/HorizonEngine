#include "doctest.h"
// Native classes (Thema 360): a game's C++ class derives from an engine class,
// is registered with HE_ENGINE_CLASS, and runs as a compiled class — its typed
// events get the engine's values and the caller's context.
#include <Engine/Class.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Engine/Scripting/HorizonCode.h>
#include <HorizonScene/CollisionSystem.h>
#include <HorizonScene/HcWatchEvents.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>

namespace {

class TestHero : public Engine::Gameplay::PlayerCharacter
{
public:
    int      constructs = 0, hits = 0;
    uint32_t lastOther  = 0;
    float    normalY    = 0.0f;
    bool     selfIsMine = false;
    float    forwardZ   = 0.0f;
    float    impulse    = 0.0f;
    uint32_t timer      = 0;
    bool     timerTyped = false;

    void onConstruct() override { ++constructs; }
    void onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& contact) override
    {
        ++hits;
        lastOther = other.id();
        normalY   = contact.normal.y;
        impulse   = contact.impulse;
        // Engine:: functions inside an event act for this object.
        selfIsMine = self().isValid();
        forwardZ   = transform().forward().z;
    }
    // Backlog C item 22: the timer arrives as its handle.
    void onTimer(const Engine::Timer& t) override
    {
        timer = t.id();
        timerTyped = !t.isActive();   // a one-shot is over by now; the handle still asks
    }
};

// The Game Instance side (step 10's events): a report and a file change arrive
// typed, and the report's readers answer through the caller's anti-cheat.
class TestWarden : public Engine::Scripting::GameInstance
{
public:
    uint32_t    report = 0;
    std::string rule, path;
    void onCheatDetected(const Engine::AntiCheatReport& r) override
    {
        report = r.id();
        rule   = r.rule();
    }
    void onFileChanged(const std::string& p) override { path = p; }
    // Platform's events (queue item 11).
    std::string tray, menu;
    uint32_t    window = 0;
    bool        windowTyped = false;
    int         focus = -1;
    void onTrayItem(const std::string& id) override { tray = id; }
    void onMenuItem(const std::string& id) override { menu = id; }
    void onWindowClosed(const Engine::Window& w) override { window = w.id(); windowTyped = !w.isMain(); }
    void onWindowFocusChanged(bool focused) override { focus = focused ? 1 : 0; }
    std::string language;
    void onLanguageChanged(const std::string& now) override { language = now; }
};

// Scripting's (queue item 12): a native class as the subscriber of a watched
// HorizonCode variable, its values as Core::Value.
class TestListener : public Engine::Scripting::Object
{
public:
    int         calls = 0;
    uint32_t    source = 99;
    std::string variable, text;
    float       oldValue = -1.0f, newValue = -1.0f;
    void onVariableChanged(const Engine::Entity& s, const std::string& v,
                           const Engine::Core::Value& o, const Engine::Core::Value& n) override
    {
        ++calls;
        source = s.id();
        variable = v;
        oldValue = o.number(-1.0f);
        newValue = n.number(-1.0f);
        text = n.string("not a string");   // a number is no string: the fallback
    }
};

// The fixed tick (item 13 follow-up): what the removed fixed-rate onUpdate did,
// now a lifecycle hook of every object. A Game Instance, to show it reaches the
// app-wide object and not only entity classes.
class TestFixedTicker : public Engine::Scripting::GameInstance
{
public:
    int   steps = 0;
    float lastDt = 0.0f;
    void onFixedTick(float deltaTime) override { ++steps; lastDt = deltaTime; }
};

// What the C++ scaffold writes for a level: onLevelLoaded and onTick.
class TestLevel : public Engine::World::LevelScript
{
public:
    static inline int loads = 0, ticks = 0;
    void onLevelLoaded() override { ++loads; }
    void onTick(float) override { ++ticks; }
};

} // namespace

HE_ENGINE_CLASS(TestHero, "Content/Test/TestHero.hasset")
HE_ENGINE_CLASS(TestWarden, "Content/Test/TestWarden.hasset")
HE_ENGINE_CLASS(TestListener, "Content/Test/TestListener.hasset")
HE_ENGINE_CLASS(TestFixedTicker, "Content/Test/TestFixedTicker.hasset")
HE_ENGINE_CLASS(TestLevel, "level:test-native-level")
HE_IMPLEMENT_NATIVE_CLASSES()

TEST_CASE("Native classes: a level script ticks while its level runs")
{
    int count = 0, abi = 0;
    const HorizonCode::CompiledClassEntry* rows = HE_NativeClasses(&count, &abi);
    static int owner = 0;
    HorizonCode::compiledClasses().addNative(rows, count, &owner);
    TestLevel::loads = TestLevel::ticks = 0;
    {
        HorizonWorld world;
        world.setLevelScriptKey("level:test-native-level");
        world.tickLevelScript(0.016f);   // no level runs yet
        CHECK(TestLevel::ticks == 0);
        world.fireLevelLoaded();
        world.tickLevelScript(0.016f);
        world.tickLevelScript(0.016f);
        CHECK(TestLevel::loads == 1);
        CHECK(TestLevel::ticks == 2);
        world.fireLevelUnloaded();
        world.tickLevelScript(0.016f);
        CHECK(TestLevel::ticks == 2);
    }
    HorizonCode::compiledClasses().removeNative(&owner);
}

TEST_CASE("Native classes: a C++ class deriving from PlayerCharacter gets its typed events in context")
{
    // What GameLogicLoader does with a game library's export.
    int count = 0, abi = 0;
    const HorizonCode::CompiledClassEntry* rows = HE_NativeClasses(&count, &abi);
    REQUIRE(count >= 1);
    CHECK(abi == HorizonCode::kNativeClassAbi);
    static int owner = 0;
    HorizonCode::compiledClasses().addNative(rows, count, &owner);

    HorizonWorld world;
    const auto floor = world.createEntity("Floor");
    {
        TransformComponent t; t.position = {0, 0, 0}; t.scale = {20, 0.5f, 20};
        world.addComponent(floor, t);
        RigidBodyComponent rb; rb.type = RigidBodyType::Static;
        world.addComponent(floor, rb);
    }
    const auto box = world.createEntity("Box");
    {
        TransformComponent t; t.position = {0, 2, 0}; t.scale = {1, 1, 1};
        world.addComponent(box, t);
        RigidBodyComponent rb; rb.type = RigidBodyType::Dynamic; rb.mass = 1.0f;
        world.addComponent(box, rb);
    }
    PhysicsWorld phys;
    phys.initialize(world);

    HorizonCode::Runtime rt;
    HorizonCode::Runtime::Services svc;
    svc.apiCtx = [&](HorizonCode::InstanceId self, HE::impl::Ctx& out)
    {
        out.world = &world; out.physics = &phys; out.runtime = &rt; out.self = self;
    };
    rt.setServices(std::move(svc));

    HorizonCode::CompiledPtr compiled = HorizonCode::compiledClasses().create("Content/Test/TestHero.hasset");
    REQUIRE(compiled);
    CHECK(std::string(compiled->baseClassKey()) == "PlayerCharacter");
    auto* hero = static_cast<Engine::detail::NativeInstance<TestHero>*>(compiled.get());
    const HorizonCode::InstanceId inst =
        rt.addCompiled(std::move(compiled), {}, { "Content/Test/TestHero.hasset", "PlayerCharacter" });
    REQUIRE(inst != 0);
    rt.setOwnedEntity(inst, static_cast<uint32_t>(box));
    rt.fireConstruct(inst);
    CHECK(hero->object().constructs == 1);

    CollisionSystem::HcInstanceMap hcMap{ { static_cast<uint32_t>(box), inst } };
    CollisionSystem::InstanceMap none;
    for (int i = 0; i < 90 && hero->object().hits == 0; ++i)
    {
        phys.step(world, 1.0f / 60.0f);
        CollisionSystem::dispatch(phys, world, nullptr, none, &rt, hcMap);
    }

    const TestHero& h = hero->object();
    CHECK(h.hits == 1);
    CHECK(h.lastOther == static_cast<uint32_t>(floor));
    CHECK(h.normalY < -0.9f);            // seen from the box: the floor is below
    CHECK(h.selfIsMine);                 // self() resolved through the caller's context
    CHECK(h.forwardZ == doctest::Approx(-1.0f));
    CHECK(h.impulse > 0.5f);             // backlog C item 20: how hard it landed

    // OnTimer reaches the native class as a Timer.
    rt.fireOnTimer(inst, 0, 23);
    CHECK(hero->object().timer == 23u);
    CHECK(hero->object().timerTyped);

    HorizonCode::compiledClasses().removeNative(&owner);
    CHECK_FALSE(HorizonCode::compiledClasses().create("Content/Test/TestHero.hasset"));
}

#include <HorizonScene/AntiCheat/AntiCheatHost.h>
#include <HorizonScene/AntiCheat/AntiCheatService.h>
TEST_CASE("Native classes: a Game Instance class hears onCheatDetected, onFileChanged and Platform's events, typed")
{
    int count = 0, abi = 0;
    const HorizonCode::CompiledClassEntry* rows = HE_NativeClasses(&count, &abi);
    static int owner = 0;
    HorizonCode::compiledClasses().addNative(rows, count, &owner);

    HE::AntiCheat::AntiCheatService svc;
    HE::AntiCheat::AntiCheatHost host;
    host.attach(&svc, nullptr);
    HorizonCode::Runtime rt;
    HorizonCode::Runtime::Services services;
    services.apiCtx = [&](HorizonCode::InstanceId self, HE::impl::Ctx& out) { out.antiCheat = &host; out.self = self; };
    rt.setServices(std::move(services));

    HorizonCode::CompiledPtr compiled = HorizonCode::compiledClasses().create("Content/Test/TestWarden.hasset");
    REQUIRE(compiled);
    CHECK(std::string(compiled->baseClassKey()) == "GameInstance");
    auto* warden = static_cast<Engine::detail::NativeInstance<TestWarden>*>(compiled.get());
    const HorizonCode::InstanceId inst =
        rt.addCompiled(std::move(compiled), {}, { "Content/Test/TestWarden.hasset", "GameInstance" });
    REQUIRE(inst != 0);

    int fired = 0;
    host.setEventSink([&](int reportId, const HE::AntiCheat::Report&) { fired = reportId; });
    svc.report(5, "Sight", 25.0f, "through a wall");
    REQUIRE(host.pump() == 1);
    REQUIRE(fired != 0);
    rt.fireOnCheatDetected(inst, fired);
    CHECK(warden->object().report == static_cast<uint32_t>(fired));
    CHECK(warden->object().rule == "Sight");   // read inside the event, through the caller's host

    rt.fireOnFileChanged(inst, 0, "notes/a.txt");
    CHECK(warden->object().path == "notes/a.txt");

    // Platform's four, through the same compiled hooks the hosts fire.
    rt.fireOnTrayItem(inst, 0, "open");
    rt.fireOnMenuItem(inst, 0, "save");
    rt.fireOnWindowClosed(inst, 0, 7);
    rt.fireOnWindowFocusChanged(inst, false);
    rt.fireOnLanguageChanged(inst, "de");
    CHECK(warden->object().tray == "open");
    CHECK(warden->object().menu == "save");
    CHECK(warden->object().window == 7u);
    CHECK(warden->object().windowTyped);
    CHECK(warden->object().focus == 0);
    CHECK(warden->object().language == "de");

    HorizonCode::compiledClasses().removeNative(&owner);
}

TEST_CASE("Native classes: a native subscriber hears onVariableChanged, and an Object finds its class")
{
    int count = 0, abi = 0;
    const HorizonCode::CompiledClassEntry* rows = HE_NativeClasses(&count, &abi);
    static int owner = 0;
    HorizonCode::compiledClasses().addNative(rows, count, &owner);

    HorizonCode::Runtime rt;
    HorizonCode::Graph gameInstance;
    {
        HorizonCode::Variable score; score.name = "Score"; score.type = HorizonCode::PinType::Int; score.f[0] = 5.0f;
        gameInstance.variables = { score };
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(gameInstance);
    HorizonCode::CompiledPtr compiled = HorizonCode::compiledClasses().create("Content/Test/TestListener.hasset");
    REQUIRE(compiled);
    auto* listener = static_cast<Engine::detail::NativeInstance<TestListener>*>(compiled.get());
    const HorizonCode::InstanceId inst =
        rt.addCompiled(std::move(compiled), {}, { "Content/Test/TestListener.hasset", "" });
    REQUIRE(inst != 0);
    rt.onVariableChanged = [&](HorizonCode::InstanceId o, const std::string& var, const HorizonCode::Value& old,
                               const HorizonCode::Value& now, const std::vector<uint64_t>& tokens)
    { HcWatchEvents::dispatch(rt, o, var, old, now, tokens, nullptr, nullptr); };

    HE::impl::Ctx c{};
    c.runtime = &rt;
    {
        Engine::detail::CallerScope scope(c);
        const Engine::Object me(inst);
        CHECK(me.as<TestListener>() == &listener->object());
        CHECK(me.as<TestWarden>() == nullptr);                               // another class
        CHECK(Engine::Scripting::gameInstance().as<TestListener>() == nullptr);  // a graph
        CHECK(me.as(Engine::Content::ClassAsset("Content/Test/TestListener.hasset")) == me);
        CHECK(me.as(Engine::Content::ClassAsset("Content/Test/TestWarden.hasset")).id() == 0u);
        // The object subscribes as itself (it is a native class): its own hook hears it.
        CHECK(me.watchVariable(Engine::Scripting::gameInstance(), "Score"));
    }
    rt.exchangeState();
    rt.setVariable(gi, "Score", HorizonCode::Value::ofInt(7));
    rt.exchangeState();
    CHECK(listener->object().calls == 1);
    CHECK(listener->object().variable == "Score");
    CHECK(listener->object().source == 0u);                 // the Game Instance
    CHECK(listener->object().oldValue == doctest::Approx(5.0f));
    CHECK(listener->object().newValue == doctest::Approx(7.0f));
    CHECK(listener->object().text == "not a string");

    {
        Engine::detail::CallerScope scope(c);
        Engine::Object(inst).unwatchVariable(Engine::Scripting::gameInstance(), "Score");
    }
    rt.setVariable(gi, "Score", HorizonCode::Value::ofInt(8));
    rt.exchangeState();
    CHECK(listener->object().calls == 1);

    // Without a subscriber the caller subscribes: inside the native class's own
    // event (self = its instance) that is the class itself.
    c.self = inst;
    {
        Engine::detail::CallerScope scope(c);
        CHECK(Engine::Scripting::HorizonCode::watchVariable(Engine::Scripting::gameInstance(), "Score"));
    }
    rt.exchangeState();   // the subscription's baseline
    rt.setVariable(gi, "Score", HorizonCode::Value::ofInt(9));
    rt.exchangeState();
    CHECK(listener->object().calls == 2);
    CHECK(listener->object().newValue == doctest::Approx(9.0f));
    {
        Engine::detail::CallerScope scope(c);
        Engine::Scripting::HorizonCode::unwatchVariable(Engine::Scripting::gameInstance(), "Score");
    }
    rt.setVariable(gi, "Score", HorizonCode::Value::ofInt(10));
    rt.exchangeState();
    CHECK(listener->object().calls == 2);

    HorizonCode::compiledClasses().removeNative(&owner);
}

#include <HorizonScene/FixedTick.h>
TEST_CASE("Fixed tick: steps per frame time, the max-steps clamp, a native Game Instance and a graph hear it")
{
    int count = 0, abi = 0;
    const HorizonCode::CompiledClassEntry* rows = HE_NativeClasses(&count, &abi);
    static int owner = 0;
    HorizonCode::compiledClasses().addNative(rows, count, &owner);

    using namespace HorizonCode;
    Runtime rt;
    CompiledPtr compiled = compiledClasses().create("Content/Test/TestFixedTicker.hasset");
    REQUIRE(compiled);
    auto* ticker = static_cast<Engine::detail::NativeInstance<TestFixedTicker>*>(compiled.get());
    REQUIRE(rt.setGameInstanceCompiled(std::move(compiled)) != 0);

    // A plain Object graph: Fixed Tick -> n = n + 1 (FixedTick is on Object).
    Graph g;
    {
        Variable n; n.name = "n"; n.type = PinType::Int;
        g.variables = { n };
        Node ev;  ev.type = NodeType::Event; ev.s = "FixedTick"; ev.hasArg = true; ev.propType = PinType::Float;
        const int e = g.addNode(std::move(ev));
        Node get; get.type = NodeType::GetVariable; get.s = "n"; get.propType = PinType::Int;
        const int gv = g.addNode(std::move(get));
        Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
        const int c = g.addNode(std::move(one));
        Node add; add.type = NodeType::Add;
        const int a = g.addNode(std::move(add));
        Node set; set.type = NodeType::SetVariable; set.s = "n"; set.propType = PinType::Int;
        const int s = g.addNode(std::move(set));
        REQUIRE(g.connect(gv, 0, a, 0));
        REQUIRE(g.connect(c, 0, a, 1));
        REQUIRE(g.connect(a, 2, s, 2));
        REQUIRE(g.connect(e, 0, s, 0));
    }
    const InstanceId obj = rt.add(std::move(g));
    REQUIRE(obj != 0);

    // A 1/64 s step (exact in binary): 0.05 s of game time holds three whole steps.
    constexpr float kStep = 1.0f / 64.0f;
    const ScriptContext::InstanceMap none;
    float accum = 0.0f;
    HE::FixedStepResult r = HE::runFixedTicks(accum, 0.05f, 1.0f, kStep, 4, &rt, nullptr, none);
    CHECK(r.steps == 3);
    CHECK_FALSE(r.dropped);
    CHECK(ticker->object().steps == 3);
    CHECK(ticker->object().lastDt == kStep);
    CHECK(rt.getVariable(obj, "n").i == 3);

    // A one-second stall: the cap (4 here), and the rest is dropped, not carried.
    r = HE::runFixedTicks(accum, 1.0f, 1.0f, kStep, 4, &rt, nullptr, none);
    CHECK(r.steps == 4);
    CHECK(r.dropped);
    CHECK(accum == 0.0f);
    // …so the next ordinary frame is one step again; a paused frame (0 s) none.
    CHECK(HE::runFixedTicks(accum, kStep, 1.0f, kStep, 4, &rt, nullptr, none).steps == 1);
    CHECK(HE::runFixedTicks(accum, 0.0f, 1.0f, kStep, 4, &rt, nullptr, none).steps == 0);
    // Twice real time doubles the cap, as for physics.
    CHECK(HE::runFixedTicks(accum, 1.0f, 2.0f, kStep, 4, &rt, nullptr, none).steps == 8);
    CHECK(ticker->object().steps == 16);
    CHECK(rt.getVariable(obj, "n").i == 16);

    rt.clear();
    HorizonCode::compiledClasses().removeNative(&owner);
}
