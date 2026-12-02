#include "doctest.h"
// Native classes (Thema 360): a game's C++ class derives from an engine class,
// is registered with HE_ENGINE_CLASS, and runs as a compiled class — its typed
// events get the engine's values and the caller's context.
#include <Engine/Class.h>
#include <HorizonCode/HcCompiledLoader.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <HorizonScene/CollisionSystem.h>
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

} // namespace

HE_ENGINE_CLASS(TestHero, "Content/Test/TestHero.hasset")
HE_IMPLEMENT_NATIVE_CLASSES()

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
    svc.apiCtx = [&](HorizonCode::InstanceId self, HE::api::Ctx& out)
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
