# Game sessions driven from a script

What a game written in Lua needs from the engine for four players on four PCs, over a relay server or in the
home network. The network layers were there; this closes what stood in the way when a script, not the editor,
opens and leaves sessions.

## What a script sees

```lua
local S = Engine.Net.Session
S.setUseRelay(false)                    -- "home network"; true (the start value) = the project's relay server
S.host(0, "Anna", code)                 -- code: "" or left off = a new one; else the one the players keep
S.lastError()                           -- "" once people can join
```

| Case | Before | Now |
|---|---|---|
| Hosting after any earlier session in the same process | nothing replicated, every call lost | works, also after having been a guest |
| Join code | always generated | optional third argument of `host`: at least 20 characters, digits and capital letters without I, L, O, U, at least 8 different ones; anything else is refused, `lastError` says why. Keep one that `joinCode()` gave: a made-up one passes and can still be guessed |
| Relay set, but playing at home | every session went to the relay, the LAN list stayed empty | `setUseRelay(false)` before `host` / `joinLan` / `joinDirect`; stronger than `HE_NET_RELAY` |
| The host's relay does not answer | `host` true, no error, a code nobody can use | `lastError`: "Nobody can join yet: ... (reason)", empty once the relay has the session, back when it is lost. Status stays Hosting, the link keeps trying (1 s doubling to 30 s) |
| The relay still holds a session with the kept code (a crashed host) | could not happen | the same text with `id-taken`, tried again until it is free |
| Direct join, nobody there | Connecting for good | Failed after the project's Timeout, "the host could not be reached" |
| Direct join, wrong code | Connecting for good | Failed at once, "the host did not accept the join code" |
| Join over a relay that takes the connection and then hangs | Connecting for good | Failed after 20 s, "no answer through the relay server"; if it wakes up later nobody gets seated |
| Hosting in `onBeginPlay` or On Level Loaded | without the project's settings (no relay), 0 entities replicated; in a level that was just loaded a crash | works; the editor's Play too. The GameInstance's OnInit is still too early in a shipped game: the first level is not loaded yet, so 0 of its entities are replicated |
| Loading a level after a join failed or the host was lost, without `leave()` | the session kept following pointers into the destroyed level | it is left: `status()` is Idle in the new level, `lastError()` stays readable |
| Joining after an earlier session in the same process | an entity the new host does not share kept its old number and stood for another one | all numbers and owners start fresh |
| Pause or slow motion on one machine | its snapshots stopped, a paused host refused calls after two seconds' worth | the session runs on real time |
| Window loses focus during a session | the game paused, for a host the whole session | no pause while a session is active; it comes when the session ends with the window still in the background |
| `leave()` inside a function called over the net or an `onRep_` | the drain went on with freed memory | allowed |
| Lua string with zero bytes | cut at the first one | whole, up to 65535 bytes, in remote calls and in replicated variables (typed functions too) |
| Lua string `"1337"` | arrived as a number | stays a string |
| Lua list `{ 1.5, 2 }` | arrived as 1.5, 0 | 1.5, 2.0 (all floats; whole numbers above 2^24 lose their last digits) |

A string of digits passed to an Int or Float parameter of a **HorizonCode** function is refused now; it used
to arrive as a number. Pass a number: with the anti-cheat on, a call that does not fit the function counts as
one no honest client makes, and the caller can be kicked for it.

A path with a zero byte in it is refused by every file function (`fs::resolved`). Whole strings reach them from
Lua now, and the system stops reading at the zero byte: `"..\0"` would have been the folder above the sandbox.

## Saved graphs

`Net.Session.host` gained a parameter. A saved Host Session node keeps its two inputs and runs as before in
the interpreter. Generated C++ mirrors the node from the registry again and used to leave the wires at their
old pin numbers, so the node's result was read from the new input; `HcCodegen` moves the wires by pin name now
(`captureLinkRemapSnapshot` / `remapLinksFromSnapshot`). That holds for every function that gains a parameter.

## The build trap

`deploy/Game` and `deploy/Editor/Game` are filled by POST_BUILD steps of the two executables. On Windows an
executable links the import library, which does not change with code inside the DLL, so a build of
`HorizonEditor` could leave both with the old `HorizonEngine.dll` and an export shipped it. Both executables
now depend on the file they ship (`LINK_DEPENDS`). `EngineSDK/bin/dev` is installed on every build of
`HorizonEditor` and was only behind when another target had built the DLL afterwards.

Not changed: `tests/*.dll` and the DLLs beside the tools (`hc_codegen`, `asset_compiler`) are copied the same
way and can still be old after a change inside a DLL. Compare md5 before believing a test run.

## Handoff

- **Topic / step:** multiplayer for a Lua game, engine part
- **Branch / commit:** claude/game-net, from 932d2dbd1 (pushed: no)
- **Done:** the table above; the flaky `Platform.Hardware.ramFreeMB` comparison is out of the direct API pass; the build trap
- **Files touched:** `src/HE_Scene/src/Net/NetGameSession.cpp` (`host`, `joinDirect`, `noteRelayState`, the failed-join block in
  `update`, the reset of ids and owners in `startCommon`), `src/HE_Net/src/SecureTransport.cpp` (`isUsableJoinSecret`, `failure`),
  `src/HE_Scene/include/HorizonScene/Net/NetEvents.h` (`drain`, used by game and editor),
  `src/HE_Game/src/GameApplication.cpp` (session update; world and settings before the first script; `swapToWorld`; the focus pause
  in `OnRender`), `src/HE_Editor/EditorApplication.cpp` (`setPlayMode`), `src/HE_Scene/src/ScriptContext.cpp` (`luaGuessValue`),
  `src/HE_Scene/src/HcCodegen.cpp`, `src/HE_Game/CMakeLists.txt`, root `CMakeLists.txt`
- **Verified:** Windows Release. New tests in `test_net_rpc.cpp` (Lua to Lua both ways with every byte, host again, leave inside a
  call), `test_net_relay.cpp` (relay silent / lost, code taken and freed, relay off, host and three clients with one broadcast),
  `test_net_game_session.cpp` (wrong code, nobody there, weak codes), `test_engine_api.cpp`, `test_horizoncode_codegen.cpp`. Six of
  them were seen failing on the old code. Two exported games on one PC (hidden, loopback only): a dead relay reported, the same
  process hosting again directly with the kept code, 400 calls of 256 bytes each way at 20 a second, all answered, 15 s of them
  while the host's game was paused. md5 of all four `HorizonEngine.dll` after touching one engine file: equal.
  The whole suite through ctest, one process per test file: 423 of 423 (the gamepad file with SDL's physical pad drivers off,
  `sdk_example_project` in a shell with vcvars). `python scripts/editor_help_audit.py --check`: clean.
  Review of the branch (2026-12-24): four more cases seen failing first (codes like `000…`, a relay that hangs, a zero byte in a
  path, an old id in the next session), and an exported game that crashed (0xC0000005) when a level script hosted in `onBeginPlay`
  after `Level.load`, replicated nothing when the first level did, and does both right now. The whole suite again on ad5854e4c: 423 of
  423, same settings.
- **Not verified:** a real relay server and two PCs. In the editor's Play the same order (world, settings and `setUseRelay(true)`
  before the scripts) was only read, not run. The LAN list between two processes: in loopback-only mode no announcement
  arrives, and without it Windows asks the person at the PC; the log shows the announcement with a relay address set. The focus rule
  in a running game (a hidden window has no focus to lose). The freed memory after `leave()` inside a call does not show without a
  sanitizer, so that test passes on the old code too. macOS and Linux builds.
- **Decisions taken:** a new parameter on `host` instead of a second function, with the codegen fixed for it; `setUseRelay` lasts
  until set again (the editor puts it back to true at every Play); a relay that does not answer is a state, not a failure.
- **Pending:** Python has the list fault too (`pyGuessValue`, `PyScriptBackend.cpp`: the first element decides). `joinDirect` with
  port 0 is refused without a `lastError`, also over a relay that ignores the port. A client still sees only itself in the roster.
  The 20 s limit of a relay join ends once the encrypted link stands: a host that hangs between that and its welcome still leaves
  the guest in Connecting. `leave()` in the Begin Play of an object the host spawned is still not safe on a guest: it runs while the
  host's message is being handled (`SpawnReplicator::handleSpawn`).
- **Traps:** the script host services are one per process: two Lua sides in one test publish theirs in turn (`LuaSide` in
  `test_net_rpc.cpp`). `gen_reference.py` still stops at `World.Environment.fadeSeason`; the three manual sections were made with its
  own functions and put into `he-docs.json` one by one.
- **Next steps:** 1. A run against a real `collab_server` with `HE_TEST_RELAY=host:port he_tests --test-case="*real collab_server*"`.
  2. Two PCs in one home network: LAN list, `joinLan`, Alt+Tab on the host.
