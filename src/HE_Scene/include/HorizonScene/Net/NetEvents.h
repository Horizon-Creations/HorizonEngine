#pragma once
#include "HorizonScene/EngineApi.h"
#include "HorizonScene/Net/NetGameSession.h"
#include "HorizonScene/Net/PropertyReplicator.h"
#include "HorizonScene/Net/RpcRouter.h"
#include "HorizonScene/Net/ValueWire.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/ScriptContext.h"
#include <HorizonCode/HorizonCodeRuntime.h>
#include <IGameLogic.h>
#include <Scripting/ScriptEngine.h>
#include <Scripting/ScriptTypes.h>
#include <Diagnostics/Log.h>
#include <cstdint>
#include <unordered_map>

// Delivers one session lifecycle event to every script frontend, in the plan's
// order (docs/gameplay-replication-plan.md §7.4). Sibling of AntiCheatEvents,
// built the same way and for the same reason: ONE entry point both applications
// drain NetGameSession::takeEvent into, so the packaged game and the editor's
// play mode cannot drift apart on who hears a join.
//
// Receivers, in this order:
//   1. the HorizonCode Game Instance — a session is session-wide by definition,
//   2. the level script,
//   3. every Lua/Python script instance of the session (onPlayerJoined /
//      in both languages …; every instance hears every event, like a timer),
//   4. the native C++ GameLogic module (IGameLogic::onPlayerJoined …).
//
// NO ENTITY STATION, unlike AntiCheatEvents. A report names the entity the
// flagged connection drives, so there is one obvious class to tell; a join does
// not. At OnPlayerJoined the player's character does not exist yet — the host
// spawns and assigns it afterwards (plan §5.4) — so an entity station would be
// reliably empty on the one event where somebody would expect it, which is
// worse than not having one. An entity that wants to know asks Net.Session.playerCount.
//
// WHY THIS IS NOT CALLED FROM A HANDLER. NetGameSession queues its events
// rather than firing them, and this is drained at the frame's end. Running a
// graph from inside pump() would run game code in the middle of draining a
// socket — the rule Memory `hc-breakpoints-latent-resume` states for the
// debugger, and it is the same rule.
struct NetEvents
{
    // entity id → the Lua/Python script instance on it.
    using InstanceMap = std::unordered_map<uint32_t, ScriptEngine::InstanceId>;

    static void dispatch(const NetGameSession::Event& ev,
                         HorizonCode::Runtime* runtime, HorizonWorld* world,
                         ScriptContext* scripts, const InstanceMap* instances,
                         IGameLogic* logic)
    {
        // The three shapes an event has, decided once here rather than at each
        // of the four stations: which hook, and what integer it carries.
        NetScriptEvent kind = NetScriptEvent::SessionEnded;
        int            arg  = 0;
        switch (ev.kind)
        {
            // The public API's Player (Net.Session): somebody else joining or
            // leaving is never this machine's own player, so a remote handle.
            case NetGameSession::Event::Kind::PlayerJoined:
                kind = NetScriptEvent::PlayerJoined;
                arg  = static_cast<int>(HE::api::net::remotePlayerHandle(ev.player));
                break;
            case NetGameSession::Event::Kind::PlayerLeft:
                kind = NetScriptEvent::PlayerLeft;
                arg  = static_cast<int>(HE::api::net::remotePlayerHandle(ev.player));
                break;
            case NetGameSession::Event::Kind::Connected:
                kind = NetScriptEvent::Connected;
                break;
            case NetGameSession::Event::Kind::Disconnected:
                kind = NetScriptEvent::Disconnected;
                arg  = ev.reason;
                break;
            case NetGameSession::Event::Kind::SessionStarted:
                kind = NetScriptEvent::SessionStarted;
                break;
            case NetGameSession::Event::Kind::SessionEnded:
                kind = NetScriptEvent::SessionEnded;
                break;
            case NetGameSession::Event::Kind::LanSessionsChanged:
                kind = NetScriptEvent::LanSessionsChanged;
                break;
        }

        if (runtime)
        {
            if (const HorizonCode::InstanceId gi = runtime->gameInstance())
                fireHc(*runtime, gi, kind, arg);
            if (world)
                if (const HorizonCode::InstanceId level = world->levelScriptInstance())
                    fireHc(*runtime, level, kind, arg);
        }
        if (scripts && instances)
            for (const auto& [entityId, inst] : *instances)
            {
                (void)entityId;
                scripts->callOnNetEvent(inst, kind, arg);
            }
        // The C ABI still speaks roster ids (it goes in step 10).
        if (logic)
            fireLogic(*logic, kind, kind == NetScriptEvent::PlayerJoined || kind == NetScriptEvent::PlayerLeft
                                        ? static_cast<int>(ev.player) : arg);
    }

private:
    static void fireHc(HorizonCode::Runtime& rt, HorizonCode::InstanceId id,
                       NetScriptEvent kind, int arg)
    {
        switch (kind)
        {
            case NetScriptEvent::PlayerJoined:   rt.fireOnPlayerJoined(id, arg);   break;
            case NetScriptEvent::PlayerLeft:     rt.fireOnPlayerLeft(id, arg);     break;
            case NetScriptEvent::Connected:      rt.fireOnConnected(id);           break;
            case NetScriptEvent::Disconnected:   rt.fireOnDisconnected(id, arg);   break;
            case NetScriptEvent::SessionStarted: rt.fireOnSessionStarted(id);      break;
            case NetScriptEvent::SessionEnded:   rt.fireOnSessionEnded(id);        break;
            case NetScriptEvent::LanSessionsChanged: rt.fireOnLanSessionsChanged(id); break;
            case NetScriptEvent::HttpResponse:   break;   // dispatchHttp fires it
        }
    }

public:
    // ── An HTTP request was answered (Net.Http.onHttpResponse) ───────────────
    // Session-wide like the lifecycle above, and for the same reason one entry
    // point: both applications drain HE::api::http::takeFinished into it. The
    // value is the HttpRequest handle (its ticket).
    static void dispatchHttp(int request,
                             HorizonCode::Runtime* runtime, HorizonWorld* world,
                             ScriptContext* scripts, const InstanceMap* instances)
    {
        if (runtime)
        {
            if (const HorizonCode::InstanceId gi = runtime->gameInstance())
                runtime->fireOnHttpResponse(gi, 0, request);
            if (world)
                if (const HorizonCode::InstanceId level = world->levelScriptInstance())
                    runtime->fireOnHttpResponse(level, 0, request);
        }
        if (scripts && instances)
            for (const auto& [entityId, inst] : *instances)
            {
                (void)entityId;
                scripts->callOnNetEvent(inst, NetScriptEvent::HttpResponse, request);
            }
    }

    // ── OnRep: a replicated variable arrived (plan §6.4) ─────────────────────
    // A sibling of dispatch() above and deliberately a SEPARATE entry point,
    // because the two have opposite addressing: a session event is heard by
    // every script in the game, and this one by the entity whose property
    // changed. Passing both through one function would mean a `target` that is
    // meaningless half the time.
    //
    // Three stations, not four — there is no Game Instance and no level script
    // here for that same reason: the value belongs to an entity.
    //
    //   1. the entity's HorizonCode class — OnRep_<Var>(old), called with
    //      requirePublic = false, because a notify handler is the class's own
    //      business and nobody outside calls it,
    //   2. the Lua/Python instance on that entity — onRep_<var> (both languages),
    //   3. the native module — IGameLogic::onRep(entity, name).
    //
    // NEVER ON THE HOST. The replicator queues nothing there (it set the value
    // and knows it), so this is only ever reached on a client — the guard lives
    // at the source rather than here, where a second copy of it could drift.
    static void dispatchRep(const PropertyReplicator::Notification& n,
                            HorizonCode::Runtime* runtime,
                            HorizonCode::InstanceId classInstance,
                            ScriptContext* scripts, const InstanceMap* instances,
                            IGameLogic* logic)
    {
        if (runtime && classInstance)
            runtime->callFunction(classInstance, "OnRep_" + n.name,
                                  /*requirePublic*/ false, { n.oldValue });

        if (scripts && instances)
        {
            const auto it = instances->find(static_cast<uint32_t>(n.entity));
            if (it != instances->end())
                scripts->callOnRep(it->second, n.name, n.oldValue);
        }

        if (logic) logic->onRep(static_cast<uint32_t>(n.entity), n.name.c_str());
    }

    // ── A remote call arrived (plan §7.2) ────────────────────────────────────
    // A third entry point, addressed like dispatchRep and for the same reason:
    // a call names an ENTITY, so the Game Instance and the level script are not
    // stations here either.
    //
    // FIRST MATCH WINS, which is the whole of the cross-frontend rule (§7.2):
    //
    //   1. the entity's HorizonCode class — callFunction with
    //      requirePublic = false, because a function somebody else triggers
    //      over the network is still the class's own business,
    //   2. the Lua/Python instance on that entity — the method of that name,
    //   3. the native module — IGameLogic::onRpc(entity, name, argsJson).
    //
    // The first one that HAS the function takes it, and nobody after it is
    // asked; a client's Lua calling a host's HorizonCode function is therefore
    // the ordinary case and not a special one. Nothing at all has it: one log
    // line naming the entity and the function, and no error — the plan is
    // explicit that a missing handler is not a fault, because the two machines
    // may legitimately run different halves of a game.
    static void dispatchRpc(const RpcRouter::Call& call,
                            HorizonCode::Runtime* runtime,
                            HorizonCode::InstanceId classInstance,
                            ScriptContext* scripts, const InstanceMap* instances,
                            IGameLogic* logic)
    {
        if (runtime && classInstance &&
            runtime->callFunction(classInstance, call.name, /*requirePublic*/ false, call.args))
            return;

        if (scripts && instances)
        {
            const auto it = instances->find(static_cast<uint32_t>(call.entity));
            if (it != instances->end() && scripts->callRpc(it->second, call.name, call.args))
                return;
        }

        if (logic)
        {
            logic->onRpc(static_cast<uint32_t>(call.entity), call.name.c_str(),
                         HE::Net::Game::argsToJson(call.args).c_str());
            return;
        }

        HE_LOG_INFO(Replication,
                    "Remote call '%s' for net id %u: no frontend on this entity has that "
                    "function; nothing ran", call.name.c_str(), (unsigned)call.netId);
    }

private:
    static void fireLogic(IGameLogic& logic, NetScriptEvent kind, int arg)
    {
        switch (kind)
        {
            case NetScriptEvent::PlayerJoined:   logic.onPlayerJoined(arg);  break;
            case NetScriptEvent::PlayerLeft:     logic.onPlayerLeft(arg);    break;
            case NetScriptEvent::Connected:      logic.onConnected();        break;
            case NetScriptEvent::Disconnected:   logic.onDisconnected(arg);  break;
            case NetScriptEvent::SessionStarted: logic.onSessionStarted();   break;
            case NetScriptEvent::SessionEnded:   logic.onSessionEnded();     break;
            case NetScriptEvent::LanSessionsChanged:
            case NetScriptEvent::HttpResponse:   break;   // the C ABI has no such hooks (it goes in step 10)
        }
    }
};
