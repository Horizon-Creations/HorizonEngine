# Engine::Net — API inventory (Thema 360)

Net covers hosting/joining sessions, RPCs, replicated variables, HTTP and anti-cheat. C++ is `Engine::Net::<Submodule>::fn`, header `<Engine/Net/<Submodule>.h>`, Lua/Python `horizon.net.<submodule>.fn`. `HE::api`, the old registry ids, `HeNetServices`/`HeAntiCheatServices` (C ABI) and the `he::net` / `he::anticheat` wrappers are removed without aliases.

Conventions used in this module:
- **PlayerId** (roster id, `int` alias, 0 = none, 1 = host/offline) and **ConnectionId** (transport id, `int` alias, <=0 invalid) are two different id spaces (verified: `rpcSender` is a PlayerId, the `anticheat.*` rows take a ConnectionId). Never mix them.
- Entity parameters are `Entity`. Handles: `HttpRequest` (was int ticket), `AntiCheatReport` (was int reportId).
- One survivor per function. Registry rows survive; `lua:`/`python:`/`cabi:` duplicates are merged into them. Typed overloads (`declareVariable`, `setVariable`) are one C++/Lua/Python function, HorizonCode keeps one typed node per type.
- Net events (`onPlayerJoined` ...) are engine events and live in `Engine::Scripting::Events` (see "Moved to other modules").

## Http

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| http.get | http.get(url: String) -> ticket: Int, exec | Engine::Net::Http::get | get(url: String) -> HttpRequest | HTTP Get | rename | Ticket int becomes handle; invalid handle (old ticket 0 = never started: empty url, no permission, no backend). Permission key must be renamed with the API. |
| http.post | http.post(url: String, contentType: String, body: String) -> ticket: Int, exec | Engine::Net::Http::post | post(url: String, contentType: String, body: String) -> HttpRequest | HTTP Post | rename | contentType open MIME string (empty = application/json), no enum. |
| http.done | http.done(ticket: Int) -> done: Bool, pure | Engine::Net::Http::HttpRequest::isDone | isDone() -> bool | Response Arrived | rename | Unknown/forgotten/evicted tickets read as false. No script has to poll it: `onHttpResponse` fires exactly when it turns true (R4); `isDone` stays as the state read for C++ and for requests held past the event. |
| http.ok | http.ok(ticket: Int) -> ok: Bool, pure | Engine::Net::Http::HttpRequest::isOk | isOk() -> bool | Response OK | rename | Connection-level success only (404 is ok, status 404). Kept as bool, no RequestState enum. |
| http.status | http.status(ticket: Int) -> status: Int, pure | Engine::Net::Http::HttpRequest::status | status() -> int | Response Status | keep | HTTP code, 0 without answer. Not a closed set. |
| http.body | http.body(ticket: Int) -> body: String, pure | Engine::Net::Http::HttpRequest::body | body() -> String | Response Body | keep | |
| http.error | http.error(ticket: Int) -> error: String, pure | Engine::Net::Http::HttpRequest::error | error() -> String | Response Error | keep | Empty when ok. |
| http.forget | http.forget(ticket: Int) -> void, exec | Engine::Net::Http::HttpRequest::forget | forget() -> void | Forget Response | keep | Optional, engine keeps last 32 answers. |
| http.available | http.available() -> available: Bool, pure | Engine::Net::Http::isAvailable | isAvailable() -> bool | HTTP Available | rename | False only on Linux builds without libcurl. |
| cpp:HE::api::http::takeFinished (EngineApi.cpp) | takeFinished(int& ticket) -> bool | (internal, stays HE::) | - | - | keep-internal | Frame-loop plumbing (GameApplication). Not in public `Engine::Net::Http` header. |
| cpp:HE::api::http::shutdown (EngineApi.cpp) | shutdown() -> void | (internal, stays HE::) | - | - | keep-internal | Joins HTTP worker at teardown. Not public. |
| cpp:HE::api::http::takeFinished (EngineApi.h) | takeFinished(ticket: int&) -> bool | (internal, stays HE::) | - | - | keep-internal | Duplicate of the EngineApi.cpp entry; same decision. |
| cpp:HE::api::http::shutdown (EngineApi.h) | shutdown() -> void | (internal, stays HE::) | - | - | keep-internal | Duplicate of the EngineApi.cpp entry; same decision. |

## AntiCheat

All rows are neutral without an anti-cheat host (reads 0/empty, writes no-op) except `check`, which returns true.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| anticheat.check | anticheat.check(rule: String, value: Float, player: Int) -> ok: Bool, exec | Engine::Net::AntiCheat::check | check(rule: String, value: float, player: ConnectionId) -> bool | Check Rule | rename | Rule is an open game-declared string, no enum. Must stay true when no host. Currently a stub (always true). |
| anticheat.expectDisplacement | anticheat.expectDisplacement(entity: Int, maxDistance: Float) -> void, exec | Engine::Net::AntiCheat::expectDisplacement | expectDisplacement(entity: Entity, maxDistance: float) -> void | Expect Displacement | rename | One-shot allowance for the next move. |
| anticheat.report | anticheat.report(player: Int, rule: String, weight: Float, detail: String) -> void, exec | Engine::Net::AntiCheat::report | report(player: ConnectionId, rule: String, weight: float, detail: String) -> void | Report Observation | rename | Weight accumulates and decays toward the kick threshold. |
| anticheat.setPlayerLabel | anticheat.setPlayerLabel(player: Int, label: String) -> void, exec | Engine::Net::AntiCheat::setPlayerLabel | setPlayerLabel(player: ConnectionId, label: String) -> void | Set Player Label | rename | Label used in logs/telemetry/bans. |
| anticheat.respond | respond(reportId: Int, response: Int) -> void (exec) | Engine::Net::AntiCheat::AntiCheatReport::respond | respond(responses: AntiCheatResponse) -> void | Respond To Report | rename | Survivor of all respond variants. Flags enum, 0 = log only (Log always on). Only valid inside onCheatDetected. Moved onto the report handle; free-function form `respond(report, responses)` not kept. |
| anticheat.kick | kick(player: Int, reasonCode: Int) -> void (exec) | Engine::Net::AntiCheat::kick | kick(player: ConnectionId, reasonCode: int) -> void | Kick Player | rename | reasonCode is game-defined, no enum. Overlaps Session::kick (different id space and path), see open questions. Ignored in editor play mode. |
| anticheat.reportLevel | reportLevel(reportId: Int) -> level: Int (pure) | Engine::Net::AntiCheat::AntiCheatReport::level | level() -> AntiCheatLevel | Report Level | rename | Enum AntiCheatLevel. Info without host. |
| anticheat.reportRule | reportRule(reportId: Int) -> rule: String (pure) | Engine::Net::AntiCheat::AntiCheatReport::rule | rule() -> String | Report Rule | rename | Open string. |
| anticheat.reportPlayer | reportPlayer(reportId: Int) -> player: Int (pure) | Engine::Net::AntiCheat::AntiCheatReport::player | player() -> ConnectionId | Report Player | rename | Connection number, not PlayerId. 0 on a client. |
| anticheat.reportEntity | reportEntity(reportId: Int) -> entity: Int (pure) | Engine::Net::AntiCheat::AntiCheatReport::entity | entity() -> Entity | Report Entity | rename | Null Entity when none. |
| anticheat.reportScore | reportScore(reportId: Int) -> score: Float (pure) | Engine::Net::AntiCheat::AntiCheatReport::score | score() -> float | Report Score | rename | 0 on a client. |
| anticheat.reportDetail | reportDetail(reportId: Int) -> detail: String (pure) | Engine::Net::AntiCheat::AntiCheatReport::detail | detail() -> String | Report Detail | rename | |
| anticheat.reportReason | reportReason(reportId: Int) -> reasonCode: Int (pure) | Engine::Net::AntiCheat::AntiCheatReport::reason | reason() -> int | Report Reason | rename | Game-defined kick reason code (0 for host policy kicks); pairs with kick(reasonCode), so stays int. |
| anticheat.playerScore | playerScore(player: Int) -> score: Float (pure) | Engine::Net::AntiCheat::playerScore | playerScore(player: ConnectionId) -> float | Player Score | rename | |
| anticheat.isEnabled | isEnabled() -> enabled: Bool (pure) | Engine::Net::AntiCheat::isEnabled | isEnabled() -> bool | Anti-Cheat Enabled | keep | True only on a host with anti-cheat enabled. |
| cabi:HeAntiCheatServices.check | check(host, rule, value, player: uint32) -> int | Engine::Net::AntiCheat::check | (see anticheat.check) | - | merge | merge into Engine::Net::AntiCheat::check. C ABI removed. |
| cabi:HeAntiCheatServices.expectDisplacement | expectDisplacement(host, entity, maxDistance) | Engine::Net::AntiCheat::expectDisplacement | (see anticheat.expectDisplacement) | - | merge | merge into Engine::Net::AntiCheat::expectDisplacement. |
| cabi:HeAntiCheatServices.report | report(host, player, rule, weight, detail) | Engine::Net::AntiCheat::report | (see anticheat.report) | - | merge | merge into Engine::Net::AntiCheat::report. |
| cabi:HeAntiCheatServices.setPlayerLabel | setPlayerLabel(host, player, label) | Engine::Net::AntiCheat::setPlayerLabel | (see anticheat.setPlayerLabel) | - | merge | merge into Engine::Net::AntiCheat::setPlayerLabel. |
| cabi:HeAntiCheatServices.respond | respond(host, reportId, response) | Engine::Net::AntiCheat::AntiCheatReport::respond | (see anticheat.respond) | - | merge | merge into AntiCheatReport::respond. Proposed name CheatReport/CheatResponse rejected in favour of AntiCheatReport/AntiCheatResponse. |
| cabi:HeAntiCheatServices.kick | kick(host, player, reasonCode) | Engine::Net::AntiCheat::kick | (see anticheat.kick) | - | merge | merge into Engine::Net::AntiCheat::kick. Proposed KickReason enum rejected: reasonCode is game-defined (AntiCheatHost.h:98). |
| cabi:HeAntiCheatServices.reportLevel | reportLevel(host, reportId) -> int | Engine::Net::AntiCheat::AntiCheatReport::level | (see anticheat.reportLevel) | - | merge | merge into AntiCheatReport::level. The guessed CheatLevel values (Soft/Medium) are wrong; real values Info/Suspect/Confirmed/Hard. |
| cabi:HeAntiCheatServices.reportRule | reportRule(host, reportId, buf, cap) | Engine::Net::AntiCheat::AntiCheatReport::rule | (see anticheat.reportRule) | - | merge | merge into AntiCheatReport::rule. Two-call buffer API disappears. |
| cabi:HeAntiCheatServices.reportPlayer | reportPlayer(host, reportId) -> uint32 | Engine::Net::AntiCheat::AntiCheatReport::player | (see anticheat.reportPlayer) | - | merge | merge into AntiCheatReport::player. Typed ConnectionId, not PlayerId. |
| cabi:HeAntiCheatServices.reportEntity | reportEntity(host, reportId) -> uint32 | Engine::Net::AntiCheat::AntiCheatReport::entity | (see anticheat.reportEntity) | - | merge | merge into AntiCheatReport::entity. |
| cabi:HeAntiCheatServices.reportScore | reportScore(host, reportId) -> float | Engine::Net::AntiCheat::AntiCheatReport::score | (see anticheat.reportScore) | - | merge | merge into AntiCheatReport::score. |
| cabi:HeAntiCheatServices.reportDetail | reportDetail(host, reportId, buf, cap) | Engine::Net::AntiCheat::AntiCheatReport::detail | (see anticheat.reportDetail) | - | merge | merge into AntiCheatReport::detail. |
| cabi:HeAntiCheatServices.reportReason | reportReason(host, reportId) -> int | Engine::Net::AntiCheat::AntiCheatReport::reason | (see anticheat.reportReason) | - | merge | merge into AntiCheatReport::reason. Proposed CheatReason enum rejected (open game-defined int). |
| cabi:HeAntiCheatServices.playerScore | playerScore(host, player) -> float | Engine::Net::AntiCheat::playerScore | (see anticheat.playerScore) | - | merge | merge into Engine::Net::AntiCheat::playerScore. |
| cabi:HeAntiCheatServices.isEnabled | isEnabled(host) -> bool | Engine::Net::AntiCheat::isEnabled | (see anticheat.isEnabled) | - | merge | merge into Engine::Net::AntiCheat::isEnabled. |
| cabi:he::anticheat::Level | enum class Level : int { Info, Suspect, Confirmed, Hard } | Engine::Net::AntiCheat::AntiCheatLevel | enum class AntiCheatLevel | - | rename | Values Info=0, Suspect=1, Confirmed=2, Hard=3. |
| cabi:he::anticheat::Response | enum Response : int { Log=1 .. Ban=32 } | Engine::Net::AntiCheat::AntiCheatResponse | enum class AntiCheatResponse (bit flags, operator\|) | - | rename | Log=1, Event=2, Telemetry=4, Flag=8, Kick=16, Ban=32. |
| cabi:he::anticheat::available | available() -> bool | (removed) | - | - | remove | Use isEnabled(). |
| cabi:he::anticheat::check | check(rule, value, player: uint32) -> bool | Engine::Net::AntiCheat::check | (see anticheat.check) | - | merge | merge into Engine::Net::AntiCheat::check (keeps inverted default true). |
| cabi:he::anticheat::expectDisplacement | expectDisplacement(entity: uint32, maxDistance) | Engine::Net::AntiCheat::expectDisplacement | (see anticheat.expectDisplacement) | - | merge | merge into Engine::Net::AntiCheat::expectDisplacement. |
| cabi:he::anticheat::report | report(player, rule, weight, detailText = "") | Engine::Net::AntiCheat::report | (see anticheat.report) | - | merge | merge into Engine::Net::AntiCheat::report; detail may default to "". |
| cabi:he::anticheat::setPlayerLabel | setPlayerLabel(player, label) | Engine::Net::AntiCheat::setPlayerLabel | (see anticheat.setPlayerLabel) | - | merge | merge into Engine::Net::AntiCheat::setPlayerLabel. |
| cabi:he::anticheat::respond | respond(reportId: int, responses: int) | Engine::Net::AntiCheat::AntiCheatReport::respond | (see anticheat.respond) | - | merge | merge into AntiCheatReport::respond. |
| cabi:he::anticheat::kick | kick(player, reasonCode: int) | Engine::Net::AntiCheat::kick | (see anticheat.kick) | - | merge | merge into Engine::Net::AntiCheat::kick. AntiCheatReason enum rejected (open int). |
| cabi:he::anticheat::reportLevel | reportLevel(reportId) -> Level | Engine::Net::AntiCheat::AntiCheatReport::level | (see anticheat.reportLevel) | - | merge | merge into AntiCheatReport::level. |
| cabi:he::anticheat::reportRule | reportRule(reportId) -> string | Engine::Net::AntiCheat::AntiCheatReport::rule | (see anticheat.reportRule) | - | merge | merge into AntiCheatReport::rule. |
| cabi:he::anticheat::reportPlayer | reportPlayer(reportId) -> uint32 | Engine::Net::AntiCheat::AntiCheatReport::player | (see anticheat.reportPlayer) | - | merge | merge into AntiCheatReport::player. |
| cabi:he::anticheat::reportEntity | reportEntity(reportId) -> uint32 | Engine::Net::AntiCheat::AntiCheatReport::entity | (see anticheat.reportEntity) | - | merge | merge into AntiCheatReport::entity. |
| cabi:he::anticheat::reportScore | reportScore(reportId) -> float | Engine::Net::AntiCheat::AntiCheatReport::score | (see anticheat.reportScore) | - | merge | merge into AntiCheatReport::score. |
| cabi:he::anticheat::reportDetail | reportDetail(reportId) -> string | Engine::Net::AntiCheat::AntiCheatReport::detail | (see anticheat.reportDetail) | - | merge | merge into AntiCheatReport::detail. |
| cabi:he::anticheat::reportReason | reportReason(reportId) -> int | Engine::Net::AntiCheat::AntiCheatReport::reason | (see anticheat.reportReason) | - | merge | merge into AntiCheatReport::reason. |
| cabi:he::anticheat::playerScore | playerScore(player) -> float | Engine::Net::AntiCheat::playerScore | (see anticheat.playerScore) | - | merge | merge into Engine::Net::AntiCheat::playerScore. |
| cabi:he::anticheat::isEnabled | isEnabled() -> bool | Engine::Net::AntiCheat::isEnabled | (see anticheat.isEnabled) | - | merge | merge into Engine::Net::AntiCheat::isEnabled. |

## Session

Offline defaults stay: isAuthority = true, isClient = false, localPlayer = 1, playerCount = 1, playerAt(0) = 1.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| net.host | host(port: Int, displayName: String) -> ok: Bool (exec) | Engine::Net::Session::host | host(port: int, displayName: String) -> bool | Host Session | keep | Port 0 = project default (may be OS-assigned). Hosting again ends the running session. |
| net.joinDirect | joinDirect(address: String, port: Int, code: String, displayName: String) -> ok: Bool (exec) | Engine::Net::Session::joinDirect | joinDirect(address: String, port: int, code: String, displayName: String) -> bool | Join By Address | keep | Port 1..65535. code is a secret. |
| net.joinLan | joinLan(index: Int, code: String, displayName: String) -> ok: Bool (exec) | Engine::Net::Session::joinLan | joinLan(index: int, code: String, displayName: String) -> bool | Join LAN Session | keep | index from refreshLan list. |
| net.leave | leave() -> void (exec) | Engine::Net::Session::leave | leave() -> void | Leave Session | keep | |
| net.status | status() -> status: Int (pure) | Engine::Net::Session::status | status() -> SessionStatus | Session Status | keep | New enum SessionStatus. Idle without session. |
| net.lastError | lastError() -> error: String (pure) | Engine::Net::Session::lastError | lastError() -> String | Session Error | keep | Plain noun, no get. |
| net.sessionId | sessionId() -> sessionId: String (pure) | Engine::Net::Session::sessionId | sessionId() -> String | Session Id | keep | Host only. |
| net.joinCode | joinCode() -> code: String (pure) | Engine::Net::Session::joinCode | joinCode() -> String | Join Code | keep | Empty on clients on purpose. |
| net.refreshLan | refreshLan() -> void (exec) | Engine::Net::Session::refreshLan | refreshLan() -> void | Refresh LAN Sessions | keep | Async; count may be 0 right after. The result arrives as `onLanSessionsChanged` (R4), no polling of `lanSessionCount` needed. |
| net.lanSessionCount | lanSessionCount() -> count: Int (pure) | Engine::Net::Session::lanSessionCount | lanSessionCount() -> int | LAN Session Count | keep | Index family; LanSession handle left as open question. Re-read in `onLanSessionsChanged`. |
| net.lanSessionName | lanSessionName(index: Int) -> name: String (pure) | Engine::Net::Session::lanSessionName | lanSessionName(index: int) -> String | LAN Session Name | keep | Empty for out-of-range. |
| net.lanSessionPlayers | lanSessionPlayers(index: Int) -> players: Int (pure) | Engine::Net::Session::lanSessionPlayers | lanSessionPlayers(index: int) -> int | LAN Session Players | keep | 0 for out-of-range. |
| net.isAuthority | isAuthority() -> isAuthority: Bool (pure) | Engine::Net::Session::isAuthority | isAuthority() -> bool | Is Authority | keep | Survivor for all isAuthority variants. True offline. |
| net.isClient | isClient() -> Bool (pure) | Engine::Net::Session::isClient | isClient() -> bool | Is Client | keep | False offline. |
| net.localPlayer | localPlayer() -> player: Int (pure) | Engine::Net::Session::localPlayer | localPlayer() -> PlayerId | Local Player | keep | New PlayerId alias type. Offline 1. |
| net.playerCount | playerCount() -> count: Int (pure) | Engine::Net::Session::playerCount | playerCount() -> int | Player Count | keep | Client sees 1. |
| net.playerAt | playerAt(index: Int) -> player: Int (pure) | Engine::Net::Session::playerAt | playerAt(index: int) -> PlayerId | Player At | keep | 0 past the end (loop terminator). |
| net.playerName | playerName(player: Int) -> name: String (pure) | Engine::Net::Session::playerName | playerName(player: PlayerId) -> String | Player Name | keep | |
| net.ping | ping(player: Int) -> ms: Float (pure) | Engine::Net::Session::ping | ping(player: PlayerId) -> float | Player Ping | keep | Milliseconds; 0 = no sample / self. |
| net.kick | kick(player: Int) -> void (exec) | Engine::Net::Session::kick | kick(player: PlayerId) -> void | Kick From Session | keep | Host only, silent no-op otherwise. With anti-cheat on it takes the anti-cheat path. Not merged with AntiCheat::kick (PlayerId vs ConnectionId, no reasonCode), see open questions. |
| cabi:HeNetServices.isAuthority | isAuthority(host) -> bool | Engine::Net::Session::isAuthority | (see net.isAuthority) | - | merge | merge into Engine::Net::Session::isAuthority. |
| cabi:HeNetServices.localPlayer | localPlayer(host) -> uint32 | Engine::Net::Session::localPlayer | (see net.localPlayer) | - | merge | merge into Engine::Net::Session::localPlayer. |
| cabi:he::net::isAuthority | isAuthority() -> bool (true offline) | Engine::Net::Session::isAuthority | (see net.isAuthority) | - | merge | merge into Engine::Net::Session::isAuthority. |
| cabi:he::net::localPlayer | localPlayer() -> uint32 (default 1) | Engine::Net::Session::localPlayer | (see net.localPlayer) | - | merge | merge into Engine::Net::Session::localPlayer. |

## Replication

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| net.ownerOf | ownerOf(entity: Int) -> player: Int (pure) | Engine::Net::Replication::owner | owner(entity: Entity) -> PlayerId | Owner Of | rename | 0 = host/unowned. |
| net.isLocallyControlled | isLocallyControlled(entity: Int) -> local: Bool (pure) | Engine::Net::Replication::isLocallyControlled | isLocallyControlled(entity: Entity) -> bool | Is Locally Controlled | keep | True offline and for non-replicated entities. |
| net.localCharacter | localCharacter() -> entity: Int (pure) | Engine::Net::Replication::localCharacter | localCharacter() -> Entity | Local Character | keep | Null Entity when none. Overlaps Gameplay::Player, see open questions. |
| net.declareVarBool | declareVarBool(entity: Int, name: String, initial: Bool, notify: Bool) -> ok: Bool (exec) | Engine::Net::Replication::declareVariable | declareVariable(entity: Entity, name: String, initial: bool, notify: bool) -> bool | Declare Replicated Bool | merge | Survivor: one overloaded declareVariable (bool/int/float/String/Vec3). HC keeps five typed nodes. notify fires onRep_<name>. |
| net.declareVarInt | declareVarInt(entity: Int, name: String, initial: Int, notify: Bool) -> ok: Bool (exec) | Engine::Net::Replication::declareVariable | declareVariable(entity: Entity, name: String, initial: int, notify: bool) -> bool | Declare Replicated Int | merge | merge into Engine::Net::Replication::declareVariable (int overload). |
| net.declareVarFloat | declareVarFloat(entity: Int, name: String, initial: Float, notify: Bool) -> ok: Bool (exec) | Engine::Net::Replication::declareVariable | declareVariable(entity: Entity, name: String, initial: float, notify: bool) -> bool | Declare Replicated Float | merge | merge into declareVariable (float overload). |
| net.declareVarString | declareVarString(entity: Int, name: String, initial: String, notify: Bool) -> ok: Bool (exec) | Engine::Net::Replication::declareVariable | declareVariable(entity: Entity, name: String, initial: String, notify: bool) -> bool | Declare Replicated String | merge | merge into declareVariable (String overload). |
| net.declareVarVec3 | declareVarVec3(entity: Int, name: String, initial: Vec3, notify: Bool) -> ok: Bool (exec) | Engine::Net::Replication::declareVariable | declareVariable(entity: Entity, name: String, initial: Vec3, notify: bool) -> bool | Declare Replicated Vector | merge | merge into declareVariable (Vec3 overload). |
| net.setVarBool | setVarBool(entity: Int, name: String, value: Bool) -> ok: Bool (exec) | Engine::Net::Replication::setVariable | setVariable(entity: Entity, name: String, value: bool) -> bool | Set Replicated Bool | merge | Survivor: overloaded setVariable. False if undeclared / type mismatch. Host replicates, client predicts. |
| net.setVarInt | setVarInt(entity: Int, name: String, value: Int) -> ok: Bool (exec) | Engine::Net::Replication::setVariable | setVariable(entity: Entity, name: String, value: int) -> bool | Set Replicated Int | merge | merge into setVariable (int overload). |
| net.setVarFloat | setVarFloat(entity: Int, name: String, value: Float) -> ok: Bool (exec) | Engine::Net::Replication::setVariable | setVariable(entity: Entity, name: String, value: float) -> bool | Set Replicated Float | merge | merge into setVariable (float overload). |
| net.setVarString | setVarString(entity: Int, name: String, value: String) -> ok: Bool (exec) | Engine::Net::Replication::setVariable | setVariable(entity: Entity, name: String, value: String) -> bool | Set Replicated String | merge | merge into setVariable (String overload). |
| net.setVarVec3 | setVarVec3(entity: Int, name: String, value: Vec3) -> ok: Bool (exec) | Engine::Net::Replication::setVariable | setVariable(entity: Entity, name: String, value: Vec3) -> bool | Set Replicated Vector | merge | merge into setVariable (Vec3 overload). |
| net.getVarBool | getVarBool(entity: Int, name: String) -> value: Bool (pure) | Engine::Net::Replication::variableBool | variableBool(entity: Entity, name: String) -> bool | Get Replicated Bool | rename | C++ cannot overload on return type, so typed noun getters. Lua/Python additionally expose one dynamic `variable(entity, name)`. Type-zero when undeclared. |
| net.getVarInt | getVarInt(entity: Int, name: String) -> value: Int (pure) | Engine::Net::Replication::variableInt | variableInt(entity: Entity, name: String) -> int | Get Replicated Int | rename | See variableBool. |
| net.getVarFloat | getVarFloat(entity: Int, name: String) -> value: Float (pure) | Engine::Net::Replication::variableFloat | variableFloat(entity: Entity, name: String) -> float | Get Replicated Float | rename | See variableBool. |
| net.getVarString | getVarString(entity: Int, name: String) -> value: String (pure) | Engine::Net::Replication::variableString | variableString(entity: Entity, name: String) -> String | Get Replicated String | rename | See variableBool. |
| net.getVarVec3 | getVarVec3(entity: Int, name: String) -> value: Vec3 (pure) | Engine::Net::Replication::variableVec3 | variableVec3(entity: Entity, name: String) -> Vec3 | Get Replicated Vector | rename | Name aligned to variableBool/Int/Float/String (proposal `varVec3` dropped). |
| net.hasVar | hasVar(entity: Int, name: String) -> declared: Bool (pure) | Engine::Net::Replication::hasVariable | hasVariable(entity: Entity, name: String) -> bool | Has Replicated Variable | rename | Aligned with declareVariable/setVariable. Only way to tell undeclared from zero. |

## Rpc

Fire-and-forget; no return value from the remote call. The registry rows carried no argument list; the survivor is one variadic form for C++ (`Value...` / span), Lua and Python, HorizonCode keeps its function-header mode.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| net.callServer | callServer(entity: Int, function: String) -> ok: Bool (exec) | Engine::Net::Rpc::callServer | callServer(entity: Entity, function: String, args: Value...) -> bool | Call Server | rename | Survivor of all callServer forms. Only HorizonCode classes run RPCs locally. |
| net.callClient | callClient(player: Int, entity: Int, function: String) -> ok: Bool (exec) | Engine::Net::Rpc::callClient | callClient(player: PlayerId, entity: Entity, function: String, args: Value...) -> bool | Call Client | rename | Host only addresses remote players. |
| net.callAllClients | callAllClients(entity: Int, function: String) -> ok: Bool (exec) | Engine::Net::Rpc::callAllClients | callAllClients(entity: Entity, function: String, args: Value...) -> bool | Call All Clients | rename | Result is only the local run's result. |
| net.allowAnyClient | allowAnyClient(entity: Int, function: String) -> ok: Bool (exec) | Engine::Net::Rpc::allowAnyClient | allowAnyClient(entity: Entity, function: String) -> bool | Allow Any Client | keep | Declaration of a flag; setAllowAnyClient is more accurate, owner decision. Needed for Lua/Python/C++ classes (HC uses header tick). |
| net.rpcSender | rpcSender() -> player: Int (pure) | Engine::Net::Rpc::sender | sender() -> PlayerId | Call Sender | rename | PlayerId (not ConnectionId). 0 outside a delivery. |
| lua:net.callServer (ScriptContext.cpp 1-640) | horizon.net.callServer(entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. Hand-bound variadic override of the registry closure goes away. |
| lua:net.callClient (ScriptContext.cpp 1-640) | horizon.net.callClient(player, entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| lua:net.callAllClients (ScriptContext.cpp 1-640) | horizon.net.callAllClients(entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| lua:net.callServer (ScriptContext.cpp 641-1280) | horizon.net.callServer(entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. Lua value guessing (bool/int/float/string/table) stays in the binding. |
| lua:net.callClient (ScriptContext.cpp 641-1280) | horizon.net.callClient(player, entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| lua:net.callAllClients (ScriptContext.cpp 641-1280) | horizon.net.callAllClients(entity, fn, ...varargs) -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| lua:net.callServer (ScriptContext.cpp 1281-1904) | lua_net_callServer, variadic (signature not read) | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. |
| lua:net.callClient (ScriptContext.cpp 1281-1904) | lua_net_callClient, variadic (signature not read) | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| lua:net.callAllClients (ScriptContext.cpp 1281-1904) | lua_net_callAllClients, variadic (signature not read) | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| python:_netCallServer (PyScriptBackend.cpp 1-580) | _netCallServer(entity, name, *args) -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. Underscore-prefixed C name goes away. |
| python:_netCallClient (PyScriptBackend.cpp 1-580) | _netCallClient(player, entity, name, *args) -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| python:_netCallAllClients (PyScriptBackend.cpp 1-580) | _netCallAllClients(entity, name, *args) -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| python:_netCallServer (PyScriptBackend.cpp 581-1160) | _netCallServer(entity: int, name: str, *args) -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. |
| python:_netCallClient (PyScriptBackend.cpp 581-1160) | _netCallClient(player: int, entity: int, name: str, *args) -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| python:_netCallAllClients (PyScriptBackend.cpp 581-1160) | _netCallAllClients(entity: int, name: str, *args) -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| python:<rpc name verbatim> | <fn>(self, *args: Value) (user-defined handler) | (user-defined, not an engine function) | user-defined RPC handler called by name | - | keep | Not engine API; no rename. Callers use Rpc::callServer/callClient/callAllClients. |
| cabi:HeNetServices.callServer | callServer(host, entity, fn, argsJson) -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. JSON args become typed Values. |
| cabi:HeNetServices.callClient | callClient(host, player, entity, fn, argsJson) -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| cabi:HeNetServices.callAllClients | callAllClients(host, entity, fn, argsJson) -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| cabi:HeNetServices.allowAnyClient | allowAnyClient(host, entity, fn) -> bool | Engine::Net::Rpc::allowAnyClient | (see net.allowAnyClient) | - | merge | merge into Engine::Net::Rpc::allowAnyClient. |
| cabi:HeNetServices.rpcSender | rpcSender(host) -> uint32 | Engine::Net::Rpc::sender | (see net.rpcSender) | - | merge | merge into Engine::Net::Rpc::sender. |
| cabi:he::net::available | available() -> bool | (removed) | - | - | remove | Net is always present; use Session::status(). |
| cabi:he::net::callServer | callServer(entity, fn, argsJson = "[]") -> bool | Engine::Net::Rpc::callServer | (see net.callServer) | - | merge | merge into Engine::Net::Rpc::callServer. |
| cabi:he::net::callClient | callClient(player, entity, fn, argsJson = "[]") -> bool | Engine::Net::Rpc::callClient | (see net.callClient) | - | merge | merge into Engine::Net::Rpc::callClient. |
| cabi:he::net::callAllClients | callAllClients(entity, fn, argsJson = "[]") -> bool | Engine::Net::Rpc::callAllClients | (see net.callAllClients) | - | merge | merge into Engine::Net::Rpc::callAllClients. |
| cabi:he::net::allowAnyClient | allowAnyClient(entity, fn) -> bool | Engine::Net::Rpc::allowAnyClient | (see net.allowAnyClient) | - | merge | merge into Engine::Net::Rpc::allowAnyClient. |
| cabi:he::net::rpcSender | rpcSender() -> uint32 | Engine::Net::Rpc::sender | (see net.rpcSender) | - | merge | merge into Engine::Net::Rpc::sender. |

## New enums

- **SessionStatus** (`Engine::Net::Session`): Idle=0, Hosting=1, Connecting=2, Joined=3, Failed=4. Mirrors `NetGameSession::Status`. Joined = whole world arrived.
- **DisconnectReason** (`Engine::Net::Session`): Leave=0, Timeout=1, Kicked=2, Rejected=3, VersionMismatch=4, WrongProject=5. Payload of `onDisconnected`.
- **AntiCheatLevel** (`Engine::Net::AntiCheat`): Info=0, Suspect=1, Confirmed=2, Hard=3. Mirrors `HE::AntiCheat::Level`.
- **AntiCheatResponse** (`Engine::Net::AntiCheat`, bit flags, `operator|`): Log=1, Event=2, Telemetry=4, Flag=8, Kick=16, Ban=32. 0 = log only; Log is always kept.

Not enums on purpose: AntiCheat `rule` (game-declared string), kick `reasonCode` / report `reason` (game-defined int), HTTP `contentType` (MIME string), HTTP `status` (open int).

New id/handle types (not enums): `PlayerId` (int alias, roster id), `ConnectionId` (int alias, transport id), `HttpRequest` (handle), `AntiCheatReport` (handle, valid only inside `onCheatDetected` frame).

## Moved to other modules

Engine events belong to `Engine::Scripting::Events` (decided module tree). The payload types stay Net types.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| event:OnHttpResponse | onHttpResponse(Int) -> int payload (ticket), elem=true | Engine::Scripting::Events::onHttpResponse | onHttpResponse(element: int, request: Engine::Net::Http::HttpRequest) -> void | On Http Response | moved | Fires exactly when `isDone` turns true. |
| event:OnCheatDetected | onCheatDetected(Int) -> int payload (report ticket), elem=false | Engine::Scripting::Events::onCheatDetected | onCheatDetected(report: Engine::Net::AntiCheat::AntiCheatReport) -> void | On Cheat Detected | moved | Also listed on class Entity. `respond` only valid inside. |
| event:OnPlayerJoined | onPlayerJoined(Int) -> int payload (PlayerId), elem=false | Engine::Scripting::Events::onPlayerJoined | onPlayerJoined(player: Engine::Net::PlayerId) -> void | On Player Joined | moved | Host only. |
| event:OnPlayerLeft | onPlayerLeft(Int) -> int payload (PlayerId), elem=false | Engine::Scripting::Events::onPlayerLeft | onPlayerLeft(player: Engine::Net::PlayerId) -> void | On Player Left | moved | Host only. |
| event:OnConnected | onConnected() -> exec, elem=false | Engine::Scripting::Events::onConnected | onConnected() -> void | On Connected | moved | Client connected. |
| event:OnDisconnected | onDisconnected(Int) -> int payload (reason 0..5), elem=false | Engine::Scripting::Events::onDisconnected | onDisconnected(reason: Engine::Net::Session::DisconnectReason) -> void | On Disconnected | moved | Uses new enum DisconnectReason. A kick fires onCheatDetected first. |
| event:OnSessionStarted | onSessionStarted() -> exec, elem=false | Engine::Scripting::Events::onSessionStarted | onSessionStarted() -> void | On Session Started | moved | Host only. |
| event:OnSessionEnded | onSessionEnded() -> exec, elem=false | Engine::Scripting::Events::onSessionEnded | onSessionEnded() -> void | On Session Ended | moved | Both sides. |
| (new) lanSessionChanged | - (today `refreshLan` then repeated reads of `lanSessionCount`) | Engine::Scripting::Events::onLanSessionsChanged | onLanSessionsChanged() -> void | On LAN Sessions Changed | replaced by event | Fires when the LAN discovery list gained, lost or updated an entry after `refreshLan()`; read it with `lanSessionCount/Name/Players`. Replaces the poll-after-refresh pattern. Payload-free, so the list is read fresh. |

## Handles (member functions)

The free functions stay; the member form is the second door in.

- **Entity** (Replication, Rpc, AntiCheat): `entity.net().owner()` <= `Replication::owner(entity)`; `entity.net().isLocallyControlled()` <= `Replication::isLocallyControlled(entity)`; `entity.net().declareVariable(name, initial, notify)` <= `Replication::declareVariable(entity, name, initial, notify)`; `entity.net().setVariable(name, value)` <= `Replication::setVariable(entity, name, value)`; `entity.net().variableBool(name)` (and Int/Float/String/Vec3) <= `Replication::variableBool(entity, name)`; `entity.net().hasVariable(name)` <= `Replication::hasVariable(entity, name)`; `entity.net().callServer(function, args...)` <= `Rpc::callServer(entity, function, args...)`; `entity.net().callClient(player, function, args...)` <= `Rpc::callClient(player, entity, function, args...)`; `entity.net().callAllClients(function, args...)` <= `Rpc::callAllClients(entity, function, args...)`; `entity.net().allowAnyClient(function)` <= `Rpc::allowAnyClient(entity, function)`; `entity.net().expectDisplacement(maxDistance)` <= `AntiCheat::expectDisplacement(entity, maxDistance)`.
- **PlayerId** (Session roster, a handle struct that converts from the old int): `player.name()` <= `Session::playerName(player)`; `player.ping()` <= `Session::ping(player)`; `player.kick()` <= `Session::kick(player)`; `player.isLocal()` is not new API (compare with `Session::localPlayer()`).
- **ConnectionId** (AntiCheat): `connection.report(rule, weight, detail)` <= `AntiCheat::report(connection, rule, weight, detail)`; `connection.setLabel(label)` <= `AntiCheat::setPlayerLabel(connection, label)`; `connection.score()` <= `AntiCheat::playerScore(connection)`; `connection.kick(reasonCode)` <= `AntiCheat::kick(connection, reasonCode)`; `connection.check(rule, value)` <= `AntiCheat::check(rule, value, connection)`.
- **HttpRequest**: already members, `request.isDone()`, `isOk()`, `status()`, `body()`, `error()`, `forget()` (see the Http table).
- **AntiCheatReport**: already members, `report.level()`, `rule()`, `player()`, `entity()`, `score()`, `detail()`, `reason()`, `respond(responses)` (see the AntiCheat table).

## Open questions for the owner

1. **Event home**: events moved to `Scripting::Events`. Alternative is `Net::Session::onPlayerJoined` etc.; the Scripting owner must agree. **Recommendation:** keep them in `Scripting::Events` so every event has one home.
2. **Two kicks**: `Session::kick(PlayerId)` (roster, host) and `AntiCheat::kick(ConnectionId, reasonCode)` stay separate because the id spaces differ. **Recommendation:** merge into one `kick(player, reasonCode = 0)` taking a PlayerId with the connection lookup internal.
3. **ConnectionId in AntiCheat**: report `player()` and the `anticheat.*` rows still hand out a ConnectionId while everything else uses PlayerId. **Recommendation:** expose PlayerId everywhere in the public API and keep ConnectionId internal.
4. **HttpRequest validity**: old ticket 0 meant "never started". **Recommendation:** add `HttpRequest::isValid()` (false for empty url, missing permission, no backend).
5. **LanSession handle**: `lanSessionCount/Name/Players` could become `List<LanSession> lanSessions()` with `name()`/`players()`. **Recommendation:** do it for C++/Lua/Python and keep the index family only as HorizonCode nodes.
6. **Replication var getters**: typed `variableBool/Int/Float/String/Vec3` vs a templated `variable<T>`. **Recommendation:** keep the typed names (HorizonCode and C ABI need them).
7. **`Replication::localCharacter`** overlaps the Gameplay::Player local-entity lookup. **Recommendation:** keep one survivor in Gameplay::Player and delete this row.
8. **`allowAnyClient`** only stores a flag. **Recommendation:** rename to `setAllowAnyClient`.
9. **Permission key** `http.get`/`http.post` (perm network) must be renamed with the API. **Recommendation:** rename and migrate saved project permissions on load.
10. **`anticheat.check`** is a stub (always true, no rule table). **Recommendation:** keep the row, documented as always true until rules exist.
11. **`isDone` after the event**: `onHttpResponse` makes polling unnecessary. **Recommendation:** keep `isDone` as a read (C++ callers, late reads) and do not add a second poll function.
