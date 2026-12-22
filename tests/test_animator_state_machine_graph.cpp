#include "doctest.h"
#include <AnimatorStateMachine/AnimatorStateMachineGraph.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <HorizonScene/AnimationStateMachineSystem.h>
#include <HorizonScene/Components/AnimatorStateMachineComponent.h>
#include <HorizonScene/Components/SkeletalMeshComponent.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/HorizonWorld.h>

using namespace HE;

namespace
{
// One entity running `g`, with just enough skeleton for the system to tick it.
// No clips: the transitions are decided before any pose is looked at.
struct Rig
{
    ContentManager cm;
    HorizonWorld   world;
    entt::entity   e{};

    explicit Rig(const std::string& graphJson)
    {
        SkeletalMeshAsset mesh;
        mesh.id = HE::UUID::generate();
        mesh.skeleton.emplace_back();
        mesh.skeleton.back().name   = "Root";
        mesh.skeleton.back().parent = -1;

        SkeletalMeshComponent smc;
        smc.meshAssetId = mesh.id;
        cm.registerSkeletalMesh(std::move(mesh));

        AnimatorStateMachineAsset asset;
        asset.graphJson = graphJson;
        AnimatorStateMachineComponent sm;
        sm.stateMachineAssetId = cm.registerAnimatorStateMachine(std::move(asset));

        e = world.createEntity();
        world.addComponent(e, smc);
        world.addComponent(e, sm);
        tick(); // resolve: start state + parameter defaults
    }

    AnimatorStateMachineComponent& sm() { return world.registry().get<AnimatorStateMachineComponent>(e); }
    void tick() { AnimationStateMachineSystem::update(world, cm, 0.016f); }
    void set(const char* name, float v) { sm().params[name] = v; }
};

constexpr int A = 1, B = 2, C = 3;

// States A, B, C (A is the start) with instant transitions, so one tick is one hop.
AnimatorStateMachineGraph threeStates(std::vector<AnimationTransition> transitions)
{
    AnimatorStateMachineGraph g;
    for (const char* name : { "A", "B", "C" })
    {
        AnimationState s;
        s.id   = static_cast<int>(g.states.size()) + 1;
        s.name = name;
        g.states.push_back(s);
    }
    for (auto& t : transitions) t.duration = 0.0f;
    g.transitions = std::move(transitions);
    g.defaultParams = { { "jump", 0.0f }, { "speed", 0.0f } };
    g.paramTypes    = { { "jump", ParamType::Trigger } };
    return g;
}

const AnimationCondition kJump{ "jump", TransitionOp::IsSet };
const AnimationCondition kFast{ "speed", TransitionOp::Greater, 0.5f };
} // namespace

TEST_CASE("AnimatorStateMachineGraph defaults")
{
    AnimatorStateMachineGraph g;
    CHECK(g.states.empty());
    CHECK(g.transitions.empty());
    CHECK(g.defaultParams.empty());
    CHECK(g.startState.empty());
}

TEST_CASE("AnimationState defaults")
{
    AnimationState s;
    CHECK(s.id == 0);
    CHECK(s.name.empty());
    CHECK(s.clipId == HE::UUID{});
    CHECK(s.looping);
    CHECK(s.x == doctest::Approx(0.0f));
    CHECK(s.y == doctest::Approx(0.0f));
}

TEST_CASE("animatorStateMachineToJson/FromJson round-trips states, transitions, params, startState")
{
    AnimatorStateMachineGraph g;
    AnimationState idle; idle.id = 1; idle.name = "Idle"; idle.clipId = HE::UUID::generate();
    idle.looping = true; idle.x = 10.0f; idle.y = 20.0f;
    AnimationState walk; walk.id = 2; walk.name = "Walk"; walk.clipId = HE::UUID::generate();
    walk.looping = false; walk.x = 210.0f; walk.y = 30.0f;
    g.states = { idle, walk };

    AnimationTransition t;
    t.fromStateId = 1; t.toStateId = 2; t.duration = 0.25f;
    t.conditions = { { "speed", TransitionOp::Greater, 0.1f },
                     { "gait",  TransitionOp::NotEqual, 2.0f },
                     { "jump",  TransitionOp::IsSet } };
    g.transitions = { t };
    g.defaultParams = { { "speed", 0.5f }, { "gait", 1.0f }, { "jump", 0.0f }, { "armed", 1.0f } };
    g.paramTypes    = { { "gait", ParamType::Int }, { "jump", ParamType::Trigger },
                        { "armed", ParamType::Bool } };
    g.startState = "Idle";

    const std::string json = animatorStateMachineToJson(g);
    AnimatorStateMachineGraph parsed;
    REQUIRE(animatorStateMachineFromJson(json, parsed));

    REQUIRE(parsed.states.size() == 2);
    CHECK(parsed.states[0].id == 1);
    CHECK(parsed.states[0].name == "Idle");
    CHECK(parsed.states[0].clipId == idle.clipId);
    CHECK(parsed.states[0].looping);
    CHECK(parsed.states[0].x == doctest::Approx(10.0f));
    CHECK(parsed.states[0].y == doctest::Approx(20.0f));
    CHECK(parsed.states[1].id == 2);
    CHECK_FALSE(parsed.states[1].looping);
    CHECK(parsed.states[1].x == doctest::Approx(210.0f));

    REQUIRE(parsed.transitions.size() == 1);
    CHECK(parsed.transitions[0].fromStateId == 1);
    CHECK(parsed.transitions[0].toStateId   == 2);
    CHECK(parsed.transitions[0].duration    == doctest::Approx(0.25f));
    const auto& cs = parsed.transitions[0].conditions;
    REQUIRE(cs.size() == 3);
    CHECK(cs[0].paramName == "speed");
    CHECK(cs[0].op == TransitionOp::Greater);
    CHECK(cs[0].threshold == doctest::Approx(0.1f));
    CHECK(cs[1].op == TransitionOp::NotEqual);
    CHECK(cs[2].paramName == "jump");
    CHECK(cs[2].op == TransitionOp::IsSet);

    REQUIRE(parsed.defaultParams.count("speed"));
    CHECK(parsed.defaultParams.at("speed") == doctest::Approx(0.5f));
    CHECK(parsed.paramTypes == g.paramTypes);
    CHECK(parsed.startState == "Idle");

    // The single-item form collaboration sends is the same one.
    AnimationTransition item;
    REQUIRE(animationTransitionFromJson(animationTransitionToJson(t), {}, item));
    CHECK(animationTransitionToJson(item) == animationTransitionToJson(t));
    CHECK(item.conditions.size() == 3);
}

TEST_CASE("Any State, exit time and interruption round-trip; unknown interruption reads None")
{
    AnimationTransition t;
    t.toStateId = 2; t.fromAnyState = true; t.hasExitTime = true; t.exitTime = 2.5f;
    t.interruption = TransitionInterruption::Next;

    AnimationTransition back;
    REQUIRE(animationTransitionFromJson(animationTransitionToJson(t), {}, back));
    CHECK(back.fromAnyState);
    CHECK(back.hasExitTime);
    CHECK(back.exitTime == 2.5f);
    CHECK(back.interruption == TransitionInterruption::Next);

    // A transition saved before these keys: everything as it behaved then.
    REQUIRE(animationTransitionFromJson(R"({"fromState":"A","toState":"B","duration":0.2})", {}, back));
    CHECK_FALSE(back.fromAnyState);
    CHECK_FALSE(back.hasExitTime);
    CHECK(back.interruption == TransitionInterruption::None);

    REQUIRE(animationTransitionFromJson(R"({"interruption":7})", {}, back));
    CHECK(back.interruption == TransitionInterruption::None);
}

TEST_CASE("paramTypes: unknown values read as Float, a typed name exists as a parameter")
{
    AnimatorStateMachineGraph g;
    REQUIRE(animatorStateMachineFromJson(
        R"({"states":[],"transitions":[],"paramTypes":{"a":99,"b":-1,"jump":3}})", g));
    CHECK(g.paramTypes.at("a") == ParamType::Float);
    CHECK(g.paramTypes.at("b") == ParamType::Float);
    CHECK(g.paramTypes.at("jump") == ParamType::Trigger);
    CHECK(g.defaultParams.count("jump") == 1);
}

TEST_CASE("animatorStateMachineToJson/FromJson round-trips an empty graph")
{
    AnimatorStateMachineGraph g;
    const std::string json = animatorStateMachineToJson(g);
    AnimatorStateMachineGraph parsed;
    REQUIRE(animatorStateMachineFromJson(json, parsed));
    CHECK(parsed.states.empty());
    CHECK(parsed.transitions.empty());
    CHECK(parsed.defaultParams.empty());
    CHECK(parsed.startState.empty());
}

TEST_CASE("animatorStateMachineFromJson rejects garbage but doesn't crash")
{
    AnimatorStateMachineGraph g;
    CHECK_FALSE(animatorStateMachineFromJson("not json", g));
    CHECK_FALSE(animatorStateMachineFromJson("[1,2,3]", g)); // valid JSON, not an object
}

TEST_CASE("ContentManager registers and retrieves an AnimatorStateMachineAsset")
{
    ContentManager cm;

    AnimatorStateMachineGraph g;
    g.states.push_back({ 1, "Idle", HE::UUID::generate(), HE::UUID{}, true, 0.0f, 0.0f });
    g.startState = "Idle";

    AnimatorStateMachineAsset asset;
    asset.name      = "TestSM";
    asset.graphJson = animatorStateMachineToJson(g);

    const HE::UUID id = cm.registerAnimatorStateMachine(std::move(asset));
    REQUIRE(id != HE::UUID{});
    REQUIRE(cm.assetType(id) == HE::AssetType::AnimatorStateMachine);

    const AnimatorStateMachineAsset* got = cm.getAnimatorStateMachine(id);
    REQUIRE(got != nullptr);
    CHECK(got->name == "TestSM");

    AnimatorStateMachineGraph parsed;
    REQUIRE(animatorStateMachineFromJson(got->graphJson, parsed));
    REQUIRE(parsed.states.size() == 1);
    CHECK(parsed.states[0].name == "Idle");
}

TEST_CASE("ContentManager AnimatorStateMachineAsset wrong-type lookup returns nullptr")
{
    ContentManager cm;
    StaticMeshAsset mesh;
    const HE::UUID id = cm.registerStaticMesh(std::move(mesh));
    CHECK(cm.getAnimatorStateMachine(id) == nullptr);
}

TEST_CASE("ContentManager getAnimatorStateMachineMutable allows in-place edits")
{
    ContentManager cm;
    AnimatorStateMachineAsset asset;
    asset.name = "Mutable";
    const HE::UUID id = cm.registerAnimatorStateMachine(std::move(asset));

    AnimatorStateMachineAsset* mut = cm.getAnimatorStateMachineMutable(id);
    REQUIRE(mut != nullptr);
    AnimatorStateMachineGraph g;
    g.startState = "Edited";
    mut->graphJson = animatorStateMachineToJson(g);

    const AnimatorStateMachineAsset* got = cm.getAnimatorStateMachine(id);
    AnimatorStateMachineGraph parsed;
    REQUIRE(animatorStateMachineFromJson(got->graphJson, parsed));
    CHECK(parsed.startState == "Edited");
}

// ═══ On-disk format: what today's parser must keep accepting ═════════════════

TEST_CASE("animatorStateMachineFromJson loads a hand-written OLD-format document")
{
    // Byte-for-byte the shape earlier editors wrote: compact dump, states
    // with id/name/clipId{hi,lo}/looping/x/y, transitions referencing states BY
    // NAME, defaultParams as a plain object. Kept as a literal so a refactor of
    // the writer can never quietly redefine what "loadable" means.
    const std::string old =
        R"({"version":1,"startState":"Idle",)"
        R"("states":[{"id":1,"name":"Idle","clipId":{"hi":7,"lo":9},"looping":true,"x":10.0,"y":20.0},)"
        R"({"id":2,"name":"Run","clipId":{"hi":0,"lo":0},"looping":false,"x":200.0,"y":20.0}],)"
        R"("transitions":[{"fromState":"Idle","toState":"Run","paramName":"Speed","op":0,)"
        R"("threshold":0.25,"duration":0.15}],)"
        R"("defaultParams":{"Speed":1.5}})";

    AnimatorStateMachineGraph g;
    REQUIRE(animatorStateMachineFromJson(old, g));
    CHECK(g.startState == "Idle");
    REQUIRE(g.states.size() == 2);
    CHECK(g.states[0].id == 1);
    CHECK(g.states[0].name == "Idle");
    CHECK(g.states[0].clipId.hi == 7);
    CHECK(g.states[0].clipId.lo == 9);
    CHECK(g.states[0].looping);
    CHECK(g.states[0].x == doctest::Approx(10.0f));
    CHECK(g.states[1].name == "Run");
    CHECK_FALSE(g.states[1].looping);
    REQUIRE(g.transitions.size() == 1);
    CHECK(g.transitions[0].fromStateId == 1);
    CHECK(g.transitions[0].toStateId == 2);
    REQUIRE(g.transitions[0].conditions.size() == 1);
    CHECK(g.transitions[0].conditions[0].paramName == "Speed");
    CHECK(g.transitions[0].conditions[0].op == TransitionOp::Greater);
    CHECK(g.transitions[0].conditions[0].threshold == doctest::Approx(0.25f));
    CHECK(g.transitions[0].duration == doctest::Approx(0.15f));
    REQUIRE(g.defaultParams.count("Speed") == 1);
    CHECK(g.defaultParams.at("Speed") == doctest::Approx(1.5f));
    CHECK(g.paramTypes.empty()); // every parameter of an old asset is a Float

    // And it behaves as it did: strictly greater than the threshold.
    Rig rig(old);
    rig.sm().inTransition     = false; // the default 1.5 fired on the first tick
    rig.sm().currentStateName = "Idle";
    rig.set("Speed", 0.25f);
    rig.tick();
    CHECK_FALSE(rig.sm().inTransition);
    rig.set("Speed", 0.3f);
    rig.tick();
    CHECK(rig.sm().inTransition);
    CHECK(rig.sm().transitionTarget == "Run");
}

TEST_CASE("animatorStateMachineFromJson resolves names when states have no id, and keeps ids it finds")
{
    // The middle state has an id; the others get the next free ones.
    AnimatorStateMachineGraph g;
    REQUIRE(animatorStateMachineFromJson(
        R"({"startState":"A","states":[{"name":"A"},{"id":7,"name":"B"},{"name":"C"}],"transitions":[)"
        R"({"fromState":"A","toState":"C","paramName":"go","op":0,"threshold":0.5,"duration":0.0},)"
        R"({"fromState":"A","toState":"Gone","paramName":"go","op":0,"threshold":0.5,"duration":0.2}],)"
        R"("defaultParams":{"go":0.0}})", g));
    REQUIRE(g.states.size() == 3);
    CHECK(g.states[0].id == 8);
    CHECK(g.states[1].id == 7);
    CHECK(g.states[2].id == 9);
    REQUIRE(g.transitions.size() == 2);
    CHECK(g.transitions[0].fromStateId == 8);
    CHECK(g.transitions[0].toStateId == 9);
    CHECK(g.transitions[1].fromStateId == 8);
    CHECK(g.transitions[1].toStateId == 0); // kept, dangling

    // Written with ids only, and it runs.
    const std::string now = animatorStateMachineToJson(g);
    CHECK(now.find("\"fromState\"") == std::string::npos);
    Rig rig(now);
    rig.set("go", 1.0f);
    rig.tick();
    CHECK(rig.sm().currentStateName == "C");
}

TEST_CASE("animatorStateMachineFromJson reads transitions that carry ids and no names")
{
    AnimatorStateMachineGraph g;
    REQUIRE(animatorStateMachineFromJson(
        R"({"states":[{"id":4,"name":"A"},{"id":2,"name":"B"}],)"
        R"("transitions":[{"fromStateId":4,"toStateId":2,"conditions":[],"duration":0.2}]})", g));
    REQUIRE(g.transitions.size() == 1);
    CHECK(g.transitions[0].fromStateId == 4);
    CHECK(g.transitions[0].toStateId == 2);
}

TEST_CASE("renaming both states of a transition leaves it connected")
{
    AnimatorStateMachineGraph g = threeStates({ { A, B, { kFast } } });
    g.states[0].name = "Stand";
    g.states[1].name = "Sprint";
    g.startState     = "Stand";
    Rig rig(animatorStateMachineToJson(g));
    rig.set("speed", 1.0f);
    rig.tick();
    CHECK(rig.sm().currentStateName == "Sprint");
}

TEST_CASE("a transition into a state that does not exist is never taken")
{
    Rig rig(animatorStateMachineToJson(threeStates({ { A, 99, { kJump } }, { A, C, { kJump } } })));
    rig.set("jump", 1.0f);
    rig.tick();
    CHECK(rig.sm().currentStateName == "C"); // the next one that holds
}

TEST_CASE("animatorStateMachineFromJson reads every in-range TransitionOp")
{
    for (int op = 0; op <= 4; ++op)
    {
        const std::string json =
            R"({"startState":"","states":[],"transitions":[{"fromState":"A","toState":"B",)"
            R"("paramName":"p","op":)" + std::to_string(op) +
            R"(,"threshold":0.5,"duration":0.2}],"defaultParams":{}})";
        AnimatorStateMachineGraph g;
        REQUIRE(animatorStateMachineFromJson(json, g));
        REQUIRE(g.transitions.size() == 1);
        REQUIRE(g.transitions[0].conditions.size() == 1);
        CHECK(g.transitions[0].conditions[0].op == static_cast<TransitionOp>(op));
    }
}

TEST_CASE("animatorStateMachineFromJson clamps an OUT-OF-RANGE TransitionOp")
{
    // A file from a newer editor (or a hand-edit) can name an operator this build
    // has no enumerator for. Casting it blind produced a TransitionOp outside the
    // enum, which the evaluating switch then compared against — an undefined
    // transition decision. Unknown ops read as the field default (Greater).
    for (int op : { 5, 99, -1 })
    {
        const std::string json =
            R"({"startState":"","states":[],"transitions":[{"fromState":"A","toState":"B",)"
            R"("paramName":"p","op":)" + std::to_string(op) +
            R"(,"threshold":0.5,"duration":0.2}],"defaultParams":{}})";
        AnimatorStateMachineGraph g;
        REQUIRE(animatorStateMachineFromJson(json, g));
        REQUIRE(g.transitions.size() == 1);
        REQUIRE(g.transitions[0].conditions.size() == 1);
        CHECK(g.transitions[0].conditions[0].op == TransitionOp::Greater);
    }
}

// ═══ Conditions and triggers, run through the system ═════════════════════════

TEST_CASE("a trigger fires exactly once")
{
    Rig rig(animatorStateMachineToJson(threeStates({ { A, B, { kJump } },
                                                     { B, C, { kJump } } })));
    // Through the registry, the way a script or a graph sets it.
    impl::Ctx ctx{ &rig.world, nullptr, &rig.cm };
    impl::find("Animation.Animator.setTrigger")->invoke(ctx,
        { HorizonCode::Value::ofInt(static_cast<int>(rig.e)), HorizonCode::Value::ofString("jump") });
    CHECK(rig.sm().params.at("jump") == 1.0f);

    rig.tick();
    CHECK(rig.sm().currentStateName == "B");
    CHECK(rig.sm().params.at("jump") == 0.0f);
    rig.tick();
    rig.tick();
    CHECK(rig.sm().currentStateName == "B"); // B -> C tests the same trigger
}

TEST_CASE("a trigger a transition did not take stays set")
{
    SUBCASE("another transition wins")
    {
        Rig rig(animatorStateMachineToJson(threeStates({ { A, C, { kFast } },
                                                         { A, B, { kJump } } })));
        rig.set("speed", 1.0f);
        rig.set("jump", 1.0f);
        rig.tick();
        CHECK(rig.sm().currentStateName == "C");
        CHECK(rig.sm().params.at("jump") == 1.0f);
    }
    SUBCASE("blocked by a second condition, which is also the AND")
    {
        Rig rig(animatorStateMachineToJson(threeStates({ { A, B, { kJump, kFast } } })));
        rig.set("jump", 1.0f);
        rig.tick();
        CHECK(rig.sm().currentStateName == "A");
        CHECK(rig.sm().params.at("jump") == 1.0f);

        rig.set("jump", 0.0f);
        rig.set("speed", 1.0f);
        rig.tick();
        CHECK(rig.sm().currentStateName == "A"); // the other half alone

        rig.set("jump", 1.0f);
        rig.tick();
        CHECK(rig.sm().currentStateName == "B");
        CHECK(rig.sm().params.at("jump") == 0.0f);
        CHECK(rig.sm().params.at("speed") == 1.0f); // only triggers are spent
    }
    SUBCASE("set while a crossfade is running")
    {
        AnimatorStateMachineGraph g = threeStates({ { A, B, { kFast } }, { B, C, { kJump } } });
        g.transitions[0].duration = 0.1f;
        Rig rig(animatorStateMachineToJson(g));
        rig.set("speed", 1.0f);
        rig.tick();
        REQUIRE(rig.sm().inTransition);
        rig.set("jump", 1.0f);
        rig.tick();
        CHECK(rig.sm().params.at("jump") == 1.0f);
        for (int i = 0; i < 10; ++i) rig.tick();
        CHECK(rig.sm().currentStateName == "C");
        CHECK(rig.sm().params.at("jump") == 0.0f);
    }
}

TEST_CASE("a transition with no conditions never fires, setBool and setInt write 0/1 and whole numbers")
{
    Rig rig(animatorStateMachineToJson(threeStates({ { A, B, {} } })));
    rig.tick();
    CHECK(rig.sm().currentStateName == "A");

    impl::Ctx ctx{ &rig.world, nullptr, &rig.cm };
    const auto eid = HorizonCode::Value::ofInt(static_cast<int>(rig.e));
    impl::find("Animation.Animator.setBool")->invoke(ctx,
        { eid, HorizonCode::Value::ofString("armed"), HorizonCode::Value::ofBool(true) });
    impl::find("Animation.Animator.setInt")->invoke(ctx,
        { eid, HorizonCode::Value::ofString("gait"), HorizonCode::Value::ofInt(3) });
    CHECK(rig.sm().params.at("armed") == 1.0f);
    CHECK(rig.sm().params.at("gait") == 3.0f);
}

TEST_CASE("animatorStateMachineFromJson survives a state whose clipId is not an object")
{
    const std::string json =
        R"({"startState":"","states":[{"id":1,"name":"A","clipId":42,"looping":true}],)"
        R"("transitions":[],"defaultParams":{}})";
    AnimatorStateMachineGraph g;
    REQUIRE(animatorStateMachineFromJson(json, g));
    REQUIRE(g.states.size() == 1);
    CHECK(g.states[0].clipId == HE::UUID{}); // null UUID, not a throw
}
