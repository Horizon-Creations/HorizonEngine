# Engine API inventory (Thema 360, step 2)

This is a proposal for every function the old API exposes: its module, its new name and its new parameters. It still needs the owner's approval before step 3 (the implementation) starts.

## Module tree

C++ uses `Engine::<Module>::<Submodule>::fn` with the header `<Engine/<Module>/<Submodule>.h>`. Lua and Python use `horizon.<module>.<submodule>.fn`. Functions are camelCase. Types and enums are PascalCase.

| Module | Submodules |
|---|---|
| Core | Log, Time, Timer, Math, Random, String, Json, DateTime, Debug |
| World | Scene, Entity, Transform, Streaming, Water, Weather, Environment (new) |
| Rendering | Camera, Material, Effects, Quality, Upscaling (handles DLSS/FSR/XeSS/MetalFX), FrameGeneration, LowLatency, Display |
| Physics | Body, Query, Joint, Simulation |
| Animation | Animator, Sequence |
| Gameplay | Player, Movement, Locomotion, Navigation |
| Audio | Playback, Mixer |
| UI | Widget, Hud, Theme, Cursor, Dialog |
| Input | Keyboard, Mouse, Gamepad, Actions |
| Net | Session, Rpc, Replication, Http, AntiCheat |
| Storage | SaveGame, Prefs, Database, FileSystem |
| Platform | App, Window, Menu, Tray, Notification, Clipboard, Process, Environment, Hardware |
| Content | Assets |
| Scripting | HorizonCode, Events |

The old `settings.*` rows are split up by topic. `Internal.md` and `CAbiDetail.md` list plumbing that goes away and gets no public path.

## How it was made

A workflow gave 70 small agents one fixed line range each and had every line read:

- `EngineApi.cpp`: the registry, its implementation and the post-pass
- `EngineApi.h`
- `HcNodeDocs.cpp`
- the Lua binding (`ScriptContext.cpp`) and the Python binding (`PyScriptBackend.cpp`)
- the C ABI (`HorizonGameServices.h`)
- the C++ face: `HorizonEngineApi.h`, `EngineApiCpp.cpp`, `ScriptApi.cpp` and `CellScripts.cpp`
- `PlayerSettings.cpp`
- `engineEvents()` in `HorizonCode.cpp`

Each registry agent had to return exactly as many proposals as its range has rows. After that, one agent per module made the names consistent and wrote that module's file.

**Coverage, checked by script against the source on 2026-12-01:**

| Source | Coverage |
|---|---|
| Registry ids | All 564 are present as a table row. The `env.*` X-macro rows appear in their macro form, with one row per type. |
| Hand-bound Lua functions | 35 of 35 |
| Hand-bound Python functions | 39 of 39 |
| C ABI | 194 rows |
| Engine events | 62 rows |
| C++-only functions | 222 rows |

Rows with the same old id can appear more than once when two surfaces bind the same function, for example `lua:log` from two places.

## Open questions

Every module file ends with "Open questions for the owner". The decisions that cut across modules are these:

1. Where does `isGrounded` live? The proposal puts it in Gameplay::Movement.
2. Where do the save/load/reset functions for player settings live? The proposal puts them in Rendering::Quality. The alternative is a new Storage::PlayerSettings.
3. Should entity and widget handles get member functions (`entity.animator().setParam`) on top of the free functions?
4. Should polling functions become events (`Water::pollImmersion`, `Joint::pollBroken`)?
5. Should "Level" and "Scene" share one name?
