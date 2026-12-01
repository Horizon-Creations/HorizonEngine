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

## Owner decisions (2026-12-01)

These apply on top of the module files. Step 3 carries them into the tables.

1. **Ground contact:** `isGrounded` lives only in `Gameplay::Movement`, the character's movement.
2. **Player settings get their own home, `Storage::PlayerSettings`.**
   - It holds saving and resetting.
   - It also holds the player's quality choices: the levels per area (Shadows, Textures, Materials and the others), the single values, automatic quality and the recommendation.
   - `Rendering::Quality` goes away.
   - The engine loads the settings automatically at start, as it already does, so there is no public `load`.
   - `reset` returns to the project's own settings.
3. **Handles get member functions.** Entity, Widget, Sound, Joint and the like get methods (`entity.animator().setParam(...)`), not only free functions.
4. **Polling becomes events.**
   - `Water::pollImmersion` becomes enter and leave events.
   - `Joint::pollBroken` becomes `onJointBroken`.
   - The same applies to every other poll function.
6. **Rendering is grouped by vendor technology, not by feature.**
   - The paths are `Engine::Rendering::<DLSS|FSR|XeSS|MetalFX>::<Upscaling|FrameGen|LowLatency>`.
   - Each technology has its own enum per feature, for example `DLSSUpscalingMode`, `DLSSFrameGenMode` and `DLSSLowLatencyMode`.
   - A feature that a technology does not have does not exist on it: XeSS and MetalFX have no LowLatency.
   - This replaces `Rendering::Upscaling`, `Rendering::FrameGeneration` and `Rendering::LowLatency` from Rendering.md.
7. **New quality area VFX.** `QualitySetting` gets a `VFX` area: particle effects, weather particles and trails. Which values it scales still has to be decided in the renderer.
5. **"Level" is the only name.** `World::Scene` becomes `World::Level`, and every "scene" in a name becomes "level".

## Open questions

Every module file ends with "Open questions for the owner". The decisions that cut across modules are these:

1. Where does `isGrounded` live? The proposal puts it in Gameplay::Movement.
2. Where do the save/load/reset functions for player settings live? The proposal puts them in Rendering::Quality. The alternative is a new Storage::PlayerSettings.
3. Should entity and widget handles get member functions (`entity.animator().setParam`) on top of the free functions?
4. Should polling functions become events (`Water::pollImmersion`, `Joint::pollBroken`)?
5. Should "Level" and "Scene" share one name?
