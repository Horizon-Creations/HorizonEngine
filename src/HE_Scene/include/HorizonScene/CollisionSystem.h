#pragma once
#include <Types/TypeRegistry.h>   // kPhysicsContactStruct
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/PhysicsWorld.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <Scripting/ScriptEngine.h>
#include <HorizonScene/Components/ScriptComponent.h>
#include <unordered_map>
#include <cstdint>

// Routes physics contacts from PhysicsWorld to whatever code is attached to the
// two entities involved. Call once per physics step (or per game frame) during
// play mode.
//
// ⚠ Polling DRAINS the queues, so there is exactly ONE dispatch entry point and
// it serves both frontends. Two calls — one for Lua/Python, one for HorizonCode
// — would leave whichever ran second with nothing, and it would look like the
// events simply never fire for that language.
struct CollisionSystem
{
    // entity id → the Lua/Python script instance on it.
    using InstanceMap   = std::unordered_map<uint32_t, ScriptEngine::InstanceId>;
    // entity id → the HorizonCode Entity-class instance on it (EntityHost).
    using HcInstanceMap = std::unordered_map<uint32_t, HorizonCode::InstanceId>;

    // Drain all four contact queues and deliver each contact to BOTH entities of
    // the pair, in every frontend; then the broken joints and the water events.
    //
    // `world` is what makes an event's two entity ids checkable, and it is
    // MANDATORY — a reference, second, where it cannot be left out. It was a
    // trailing `HorizonWorld* = nullptr` first, and every caller simply kept
    // the old shape: the guard below was compiled in and never armed once, so
    // the bug it exists for stayed open. A default that switches a check off
    // silently is worse than no check, because the code reads as if it checks.
    static void dispatch(PhysicsWorld& physics, HorizonWorld& world,
                         ScriptContext* scripts, const InstanceMap& instances,
                         HorizonCode::Runtime* runtime = nullptr,
                         const HcInstanceMap& hcInstances = {})
    {
        // An event names two entities, and one of them can already be gone by
        // the time it is delivered. entity.destroy from Lua/Python (ScriptApi's
        // destroy → HorizonWorld::destroyEntity) touches NO physics at all: the
        // body outlives the entity until the next PhysicsWorld::step() reaps it,
        // and the contact it generates in between carries an id that resolves to
        // nothing. A script receiving it looks up a name, a transform or a
        // component on a corpse — and the id looks perfectly ordinary, so there
        // is no shape of defensive scripting that would catch it.
        //
        // PhysicsWorld::removeEntity keeps that promise for its own path by
        // dropping the pair's pending bookkeeping; this keeps it for the path
        // that never calls removeEntity. It is a registry lookup per contact,
        // which is nothing next to the script call it is guarding.
        //
        // The WHOLE event is dropped, not just the dead half: firing a handler
        // on a dead entity's own instance is as wrong as handing a live one a
        // dead id, and a contact where either end no longer exists has nothing
        // left to mean. entt handles carry a version, so this also rejects an id
        // whose slot has already been recycled by a newly spawned entity —
        // which would otherwise deliver the event to the WRONG entity.
        const auto alive = [&](uint32_t id)
        {
            return world.registry().valid(static_cast<Entity>(id));
        };

        // Both directions of one pair, for one kind of contact. Every frontend
        // hears the same four events (Physics.Body): onCollisionEnter(other,
        // contact) / onCollisionExit(other) for a blocking contact,
        // onBeginOverlap / onEndOverlap(other) for a trigger. Lua and Python get
        // them through callRpc, the Contact as a table / dict.
        // An entity a script is handed is an Engine.Entity (other:hasTag("Coin")),
        // not a number: the Value says which handle it is.
        auto entityArg = [](uint32_t e)
        {
            HorizonCode::Value v = HorizonCode::Value::ofInt(static_cast<int>(e));
            v.typeName = "handle:Entity";
            return v;
        };
        auto deliver = [&](const PhysicsWorld::CollisionEvent& ev, bool overlap, bool begin)
        {
            if (!alive(ev.entityA) || !alive(ev.entityB)) return;

            auto one = [&](uint32_t self, uint32_t other)
            {
                const HorizonCode::Value otherV = entityArg(other);
                // The contact is seen from `self`: the event's normal points A → B,
                // so it flips when self is B.
                HorizonCode::Value contact;
                if (!overlap && begin)
                {
                    const float sign = self == ev.entityA ? 1.0f : -1.0f;
                    contact = HE::TypeRegistry::instance().makeDefaultValue(HE::kPhysicsContactStruct);
                    if (contact.items.size() == 4)
                    {
                        contact.items[0] = HorizonCode::Value::ofVec3(ev.point);
                        contact.items[1] = HorizonCode::Value::ofVec3(ev.normal * sign);
                        contact.items[2] = HorizonCode::Value::ofVec3(ev.relativeVelocity * sign);
                        contact.items[3] = HorizonCode::Value::ofFloat(ev.impulse);   // a magnitude: no side
                    }
                }
                if (scripts)
                {
                    const auto it = instances.find(self);
                    if (it != instances.end())
                    {
                        if (overlap) scripts->callRpc(it->second, begin ? "onBeginOverlap" : "onEndOverlap", { otherV });
                        else if (begin) scripts->callRpc(it->second, "onCollisionEnter", { otherV, contact });
                        else scripts->callRpc(it->second, "onCollisionExit", { otherV });
                    }
                }
                if (runtime)
                {
                    const auto it = hcInstances.find(self);
                    if (it != hcInstances.end())
                    {
                        if (overlap) begin ? runtime->fireOnBeginOverlap(it->second, other)
                                           : runtime->fireOnEndOverlap(it->second, other);
                        else if (begin) runtime->fireOnCollisionEnter(it->second, other, contact);
                        else            runtime->fireOnCollisionExit(it->second, other);
                    }
                }
            };
            one(ev.entityA, ev.entityB);
            one(ev.entityB, ev.entityA);
        };

        for (const auto& ev : physics.pollCollisionEnter()) deliver(ev, false, true);
        for (const auto& ev : physics.pollCollisionExit())  deliver(ev, false, false);
        for (const auto& ev : physics.pollOverlapEnter())   deliver(ev, true,  true);
        for (const auto& ev : physics.pollOverlapExit())    deliver(ev, true,  false);

        // Physics.Joint's OnJointBroken, drained here for the same reason, and
        // delivered like the water events: the Game Instance, the level script,
        // the classes on both entities, every Lua/Python instance.
        for (const PhysicsWorld::CollisionEvent& ev : physics.pollJointBroken())
        {
            if (!alive(ev.entityA) || !alive(ev.entityB)) continue;
            if (runtime)
            {
                auto fire = [&](HorizonCode::InstanceId inst)
                { if (inst) runtime->fireOnJointBroken(inst, ev.entityA, ev.entityB); };
                fire(runtime->gameInstance());
                fire(world.levelScriptInstance());
                for (const uint32_t e : { ev.entityA, ev.entityB })
                    if (const auto it = hcInstances.find(e); it != hcInstances.end()) fire(it->second);
            }
            if (scripts)
            {
                const std::vector<HorizonCode::Value> args = { entityArg(ev.entityA), entityArg(ev.entityB) };
                for (const auto& [entityId, inst] : instances) scripts->callRpc(inst, "onJointBroken", args);
            }
        }

        // World.Water's OnEnterWater / OnLeaveWater, drained here for the reason the
        // contacts are. The event names its entity, so it is not only that entity's:
        // like an anti-cheat report (AntiCheatEvents) it reaches the Game Instance,
        // the level script and the class on the entity, and every Lua/Python
        // instance hears every one (onEnterWater(self, entity, speed, position)).
        for (const PhysicsWorld::WaterEvent& ev : physics.pollWaterEvents())
        {
            if (!alive(ev.entity)) continue;
            const char* hook = ev.entered ? "onEnterWater" : "onLeaveWater";
            if (runtime)
            {
                auto fire = [&](HorizonCode::InstanceId inst)
                {
                    if (!inst) return;
                    ev.entered ? runtime->fireOnEnterWater(inst, ev.entity, ev.speed, ev.position)
                               : runtime->fireOnLeaveWater(inst, ev.entity, ev.speed, ev.position);
                };
                fire(runtime->gameInstance());
                fire(world.levelScriptInstance());
                const auto it = hcInstances.find(ev.entity);
                if (it != hcInstances.end()) fire(it->second);
            }
            if (scripts)
            {
                const std::vector<HorizonCode::Value> args = {
                    entityArg(ev.entity), HorizonCode::Value::ofFloat(ev.speed), HorizonCode::Value::ofVec3(ev.position) };
                for (const auto& [entityId, inst] : instances) scripts->callRpc(inst, hook, args);
            }
        }
    }

    // The pre-HorizonCode spelling: Lua/Python only, no HorizonCode runtime.
    // It carries the world for the same reason the full form does — there is no
    // shape of this call that may hand a script a destroyed entity's id.
    static void dispatch(PhysicsWorld& physics, HorizonWorld& world,
                         ScriptContext& scripts, const InstanceMap& instances)
    {
        dispatch(physics, world, &scripts, instances);
    }
};
