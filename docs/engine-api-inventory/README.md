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
| Localization | (the module itself; added for 0.9.0, `Localization.md`) |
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
2. **Player settings are their own module, `Engine::Settings`, laid out like an options menu (variant B).**
   - `Settings::Graphics`: the quality levels per area (including VFX), the single values, automatic quality and the recommendation.
   - `Settings::Audio`: the player's bus volumes.
   - `Settings::Display`: VSync and fullscreen.
   - `Settings::Controls`: the stick settings.
   - `Settings` itself holds only `save()` and `reset()`.
   - Loading happens automatically at start. `reset` returns to the project's values.
   - `Rendering::Quality` goes away. The upscaler technologies stay under Rendering (decision 6) and are saved along with the settings.
   - **Bus volumes come in three layers, multiplied together:** the project's bus volume × the player's setting (`Settings::Audio::setVolume`) × the game's runtime value (`Audio::Mixer::setVolume`, for ducking and fades, never saved).
     - Today the player setting and `audio.setBusVolume` write the same value and overwrite each other.
   - **Buses are named by the project** (`AudioBusConfig`).
     - The type is an `AudioBus` handle with `Master` built in, plus `Settings::Audio::buses()`.
     - In HorizonCode it is a dropdown fed from the project's bus list. Lua and Python pass the name, and an unknown name logs a warning.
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

## Owner answers to the module questions (2026-12-01, second round)

Numbers refer to the question list given in chat. Where an answer is not listed, the recommendation in the module file stands unless the owner says otherwise.

| # | Topic | Decision |
|---|---|---|
| 26 | Physics queries | Every query takes an `excluded: List<Entity>` (default empty). |
| 31 | Jump | One `Locomotion::jump(entity, speed)` with speed optional (default = the character's authored jump speed). It works for every character, not just the player. |
| 32 | Player type | The possessed character is a `PlayerCharacter` type, not a plain Entity. `PlayerController` is still open (to discuss). |
| 36 | `Locomotion::look` pitch | Pitch is applied, not ignored. |
| 39 | `Audio::play` | Returns the `Sound` handle and a `bool` success. |
| 40 | Sound | Add both `isLooping()` and `position()`. |
| 48 | Mouse input | Every mouse input (all buttons incl. X1/X2, wheel both axes, motion) arrives and can be bound to actions. |
| 81 | Project permissions | Readable from scripts. |
| 94 | DateTime | Add UTC variants and sub-second `now`. |
| 95 | String | UTF-8-aware functions now, not later. |
| 97 | Assets in scripts | Real asset pins. HorizonCode shows a dropdown of the project's assets filtered by the requested type. |
| 98 | `Assets::load` | Returns only the handle (it has `isValid()`). |
| 62 | kick | One `kick(player, reasonCode = 0)`. |
| 104 | Duplicate events | Merged: `onCollisionEnter/Exit` (was also OnHit/OnHitEnd), `onHoverEnter/Exit` (was also OnHovered/OnMouseEnter pairs), after checking that both fire at the same moment. |
| 38 | forward/right amount | Fixed: world facing instead of local rotation (`EngineApi.cpp` `localTravel`, test in `test_movement.cpp`). |
| 55 | Widget element / property / list mode | Typed: a `WidgetElement` handle in widget events, a `WidgetProperty` enum for `animate*` and `onAnimationFinished`, a `ListSelectionMode` enum (None, Single, Multiple). |
| 70 | `AntiCheat::check` | Left out of the public API until the rule table exists (it always returns true today). |
| 80 | `Storage::Prefs` | No disk write per `set`. Values live in memory and are written at most once per interval (2 s) when something changed, on quit, and on an explicit `Prefs::save()`. |
| 100 | Game Instance | A shared `Object` type for every HorizonCode object (on an entity or the Game Instance) plus `Scripting::gameInstance()`. `watchVariable(target: Object, ...)` and friends take it. |
| - | Native C++ GameLogic | Variant (a): the C ABI (`HorizonGameServices.h`, `he::` wrappers) is removed. GameLogic libraries link against the engine libraries and call the exported `Engine::` functions directly; a game library is rebuilt with each engine update. |
| - | Where events live | In the module they come from (Net::Session::onPlayerJoined, UI::Widget::onClicked, Physics::Body::onCollisionEnter, ...). Scripting::Events keeps only the lifecycle hooks of every object (onConstruct, onDestruct, onBeginPlay, onTick). |
| - | Script spelling | Python (and Lua) spell paths exactly like C++: `Engine.Rendering.DLSS.Upscaling.setMode(...)`. |
| - | Native classes | Native C++ classes derive directly from the engine's classes (`Engine::Scripting::GameInstance`, `Engine::Gameplay::PlayerCharacter`, `Engine::UI::Widget`, ...) and override their events, like HorizonCode, Lua and Python classes. This is part of the rework. |
| - | Script root | `Engine` is the module name in Python (`import Engine`) and Lua (global `Engine`). |
| 32 | PlayerController | Becomes `Engine::Gameplay::Player`, the local player. The engine creates one per local player automatically; a project class deriving from `Player` is optional (respawn, spawn points, menus). It owns the input slot, the player's bindings and `possess`. Couch co-op = several instances of one class. On the network a remote player is a `Player` too, replacing `Net::PlayerId`. Input events carry the player (`onInputPressed(player, action)`). |
| - | Nicer forms | Camera shake takes a `ShakePreset` (or a shake asset) instead of four raw numbers; `element.addChild(template)` and `element.animate(property, to, seconds, ease)` live on the element; `watchVariable`'s subscriber is an `Object` (widgets can listen too). |
| - | Generated HorizonCode C++ | hc_codegen emits calls to the new `Engine::` functions, so generated code reads like hand-written code. |

## Follow-ups after the rework (do not forget)

- Mouse look sensitivity and mouse invert Y as player settings (`Settings::Controls`), parallel to the stick settings. Owner decision 2026-12-01.
- Exclusive fullscreen with a chosen display mode (`Settings::Display::setResolution`), see Settings.md "Owner answers". This is part of the rework if `setResolution` ships with it.

## Open questions

Every module file ends with "Open questions for the owner". The cross-module questions from the first pass are answered above.

## Handoff

- **Topic / step:** 360, step 2 of 11 (inventory) done. Step 3 (scaffold) is next.
- **Branch / commit:** claude/engine-api-modules (pushed). It also carries the forwardAmount/rightAmount world-facing fix (`EngineApi.cpp` `localTravel`, `tests/test_movement.cpp`).
- **Done:** every API function is inventoried with its module, new name and signature (`docs/engine-api-inventory/*.md`, one file per module plus `Settings.md`). The owner decisions are in this README in three rounds.
- **How it was made:** a workflow ran 70 slice readers plus 15 consolidators. After that, sonnet agents folded the decisions into the files.
- **Verified:**
  - By script: all 564 registry ids, 35/35 hand-bound Lua functions and 39/39 hand-bound Python functions appear as table rows.
  - `test_movement` passes: 6 cases, including a new test for a character under a rotated parent.
- **Not verified:**
  - Row contents (signatures, values) were written by sonnet agents and are not line-checked against the source.
  - Enum value lists per upscaling technology are provisional.
  - The Settings::* names in the Input and Audio files may not match `Settings.md`.
- **Decisions taken:** see "Owner decisions" and "Owner answers" above. Native GameLogic links the engine (variant a), and the C ABI is removed.
- **Decisions suggested, not taken:**
- **Pending:** Hive steps 3-11 (re-planned 2026-12-01).
- **Traps:**
  - `EngineApi.cpp` and `EngineApi.h` are huge. Grep, then read 100-line windows.
  - Native GameLogic links nothing today: `HorizonGameServices.h` is the only header it sees.
  - MSVC rejects a dll-exported `thread_local`. Reach the ambient Ctx through an exported accessor function.
  - The all-rows tests (`test_engine_api*`, `hc_codegen --api-direct`, HcNodeDocs, display names, script docs) decide what a new row must carry.
- **Next steps:**
  1. Write a script that checks every "moved to"/"merge into" target exists as a row.
  2. Vertical slice: one free function with an engine enum, one handle method (Timer or Sound), one event, each through C++, HorizonCode, Lua and Python. Run the all-rows tests right after adding the first new-style row.
  3. Ambient scoped Ctx stack, installed at every entry into user code.
  4. One source per enum (C++ enum, TypeRegistry entry, Lua/Python table).
  5. A machine-readable old-id → new-id map, used for a temporary load-time remap until step 10.
  6. Split asset pins and Design B into their own Hive steps (serialization needs an old-form load test; Design B needs help entries and a UI test).

## Handoff, step 3 (scaffold, in progress)

- **Branch / PR:** claude/engine-api-modules, PR #238 into release/0.8.0. Status as of commit d6485b0a8:
  - Enums.
  - Rows with path ids.
  - Lua and Python.
  - CallerScope.
  - The Entity handle.
- **Verified:** the full `he_tests` on macOS passes (6727 cases).
- **Not verified:** Windows and Linux. PR #238 exists so CI builds them.

### How to add a public row (the brief for module agents)

1. **Header** `src/HE_Scene/include/Engine/<Module>/<Submodule>.h`:
   - Put it in `namespace Engine::<Module>::<Submodule>`, with no `HE_API`. HorizonScene exports everything.
   - Enums use `HE_ENGINE_ENUM(Name, "<Module>.<Submodule>", A, B, C)`: values 0.. in order, no explicit values.
   - Inside `Engine::World`, write the handle as `::Engine::Entity`, because `World::Entity` is a submodule.
   - Add the header to `Engine/Engine.h`.
2. **Implementation** `src/HE_Scene/src/Engine/<Module>.cpp`, listed in `src/HE_Scene/CMakeLists.txt`:
   - Include `"EngineImpl.h"`.
   - Get the caller with `detail::ctx()`. It has every handle null outside a scope, so return the neutral answer then.
   - Forward to the existing `HE::api` function. Do not copy its logic.
3. **Registry row** in `src/HE_Scene/src/EngineApi.cpp`, next to the "Public engine API" block:
   - The id is the C++ path with dots, for example `"World.Transform.forward"`. The category is the submodule for now.
   - `cppCall` is `"Engine::…"`.
   - Enum pins use `engineEnumP<E>(name)`. Enum results use `ofEngineEnum(v)` or `ofEngineEnums(vec)`.
   - Entity pins are `ApiParam{ "entity", P::Int }` with `.handle = "Entity"`.
   - The rows are Free automatically. The registry wraps `invoke` in a CallerScope.
   - Add the HC display name in `kNames`. A leading "entity" param gets the self-default unless listed in `kNoSelfDefault` and in `test_engine_api.cpp`.
4. **Node doc** in `src/HE_Editor/HcNodeDocs.cpp`, at least 20 characters.
5. **Test** in `tests/test_engine_api_modules.cpp`:
   - C++ inside a `CallerScope`.
   - `invoke`.
   - Lua through `ScriptContext::engine().exec`.
   - Python in `tests/test_python_scripting.cpp` when the shape is new.
6. **Build:** this worktree has no build tree. Apply the diff to the configured one and build there:
   - `git diff 84fb0524c -- src tests > p.patch`
   - In `../claude-engine-quality-settings`: `git apply p.patch`, then `cmake --build cmake-build-release --target he_tests -j 8`, then run `cmake-build-release/tests/he_tests`.
   - Afterwards `git checkout -- . && git clean -fd src tests` there.
   - Run the full suite before each commit.

### Next steps
1. Script value shapes: Vec3 objects (`Engine.Vec3`, arithmetic) for Engine rows in Lua and Python, and handles wrapped inside lists and multi-result rows. This blocks the module fan-out.
2. A table from each handle to its own path (Sound → Audio.Playback, Connection → Storage.Database, WidgetElement → UI.Widget) instead of the hard-coded "Entity".
3. `--api-direct` emits the C++ member form of each handle view, so a missing member stops the build.
4. One two-argument event (for example `onCollisionEnter(other, contact)`) through the interpreter, the compiled hook, Lua and Python.
5. Native classes as compiled classes:
   - Read `CppScaffoldTemplates.cpp`, `AssetStubWriter.h` and `HcCompiledLoader.cpp`.
   - Key them by an asset path (a stub class asset).
   - Load them through the generated library's path, with its engineVersion check.
   - The base classes open the CallerScope in their adapter overrides.
   - Automatic `Player` creation belongs to the Gameplay step.
6. A machine-readable old-id → new-id map (JSON next to the inventory) for loading saved graphs and for the step-4 game template menu.

### Done since the step 3 handoff
- `Engine.Vec3` objects (ee6aff26c).
- The handle table `HE::api::engineHandles()` (131329ee0).
- `id-map.json` and its generator (65587839e).
- Old-id hints in the node title, the tooltip, the runtime warning, the codegen fallback and the Python KeyError (4226d5519). They come from `EngineApiRenames.inc`, which `scripts/engine_api_id_map.py` generates. No graph is rewritten (owner decision).

### Design: events with several arguments (next)
**Today**
- `EngineEventDesc { name, hook, arg (one PinType), elem }` in `HorizonCode.h:997`.
- The Event node gets its single data pin from `n.hasArg` / `n.propType` (`HorizonCode.cpp:123`).
- The interpreter reads `m_eventArg` (`HorizonCode.cpp:4523`).
- The compiled hooks are `CompiledInstance::onX(int elem, <one arg>)` → `fireEvent(name, elem, Value)`.

**Plan**
1. `EngineEventDesc` gets an argument list `{name, PinType, typeName, handle}`, with `arg`/`elem` kept for the existing events until they move.
2. The Event node of a multi-argument event carries its pins in `n.params`. That field already persists for FunctionEntry, so the graph format needs no new chunk. Old single-argument nodes load unchanged.
3. The interpreter keeps a `std::vector<Value>` of event arguments, and output k reads item k.
4. `CompiledInstance` gets `fireEvent(name, elem, const std::vector<Value>&)`. The new hooks have typed parameters, e.g. `onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& contact)`. The `--api-direct` parity source keeps their signatures honest.
5. Lua/Python receive the arguments as separate parameters, with handles wrapped (Entity) and structs as tables / objects.
6. The first event to carry it is `Physics.Body.onCollisionEnter(other, contact)`. This needs the contact data from Jolt's `OnContactAdded` (`PhysicsWorld.cpp:244`). Today `CollisionEvent` (`PhysicsWorld.h:37`) holds only the two ids.

### Done since (2026-12-01, later)
- **Events with several arguments** (d7861cd2e):
  - `EngineEventDesc::args`; values travel as `HorizonCode::eventArgs`.
  - `OnCollisionEnter(Other, Contact)` and `OnCollisionExit`.
  - The built-in struct `engine:Physics.Contact`.
  - Contact data from Jolt (9c79abbbd).
- **Native C++ classes** (0433fd6a3):
  - `Engine/Class.h` provides `HE_ENGINE_CLASS` and `HE_IMPLEMENT_NATIVE_CLASSES`. `NativeInstance<T>` adapts the raw hooks to the typed events and opens the caller's context.
  - GameLogicLoader reads `HE_NativeClasses` (`kNativeClassAbi`).
  - Test: `tests/test_engine_native_classes.cpp`.

### Done (2026-12-01, evening)
- **Native classes without registration code** (8567da2e1, e3b1d10b5).
  - A class asset carries `CHUNK_HCNC` = "Class\nheader[\ntarget]".
  - Before each build, `gameLogicSpec` writes `HorizonNativeClasses.gen.cpp` from the assets: includes, `HE_ENGINE_CLASS`, and the extra keys `__game_instance__`, widget asset and `level:<uuid>`.
  - Base classes: Object, GameInstance, EntityObject, PlayerCharacter, Player, Widget, LevelScript.
  - The C++ project scaffold is all native classes. The IGameLogic templates are gone.
  - Tests build a scaffolded project against the engine.

### Still open in step 3
1. Lua and Python do not get the Contact with `onCollisionEnter` yet. This lands with the Physics module (step 7), where the script hooks get their new names.
2. A codegen test that compiles a class handling `OnCollisionEnter`.
3. ~~The C++ member forms of handle views (`entity.transform()`) are hand-written. `--api-direct` should emit them so that a missing one breaks the build.~~ (closed, backlog C)
4. Done:
   - **Rename** needs nothing. The key is the asset path, read fresh at every build.
   - **Delete** leaves the user's Source files on purpose.
   - `hc_codegen --native-classes PROJECT FILE` generates the registration for builds by hand.
   - The widget editor has a **C++ Class** button in C++ projects.
   - `--api-direct` static_asserts every handle's C++ member form.
5. More events on the bases: net events on GameInstance, `onPossessed`/`onCharacterDestroyed` on Player.
6. Done:
   - **Design B** (3e1ab145b). `GraphEditor::Model::headerStripe`/`headerTag`. The module styles are in `HcEditorUtil::engineModuleStyles()`. Add-menu groups are "Module » Submodule".
   - **Asset pins.** An asset pin is a String pin (the path) with typeName `asset:<AssetType>`, built in the registry with `assetP(name, HE::AssetType)`. `HcEditorUtil::paramSourceOf` turns it into the dropdown of that kind; Scene gives the level list. The graph format is unchanged, so old graphs load as before and a String wire still connects. The C++ side is `Engine::Content::Asset<AssetKind>`, constructible from the path. First row: `World.Level.load(level: LevelAsset, hidden)`.

### Done: Rendering module, step 4b
- **Rows:** `Rendering.Camera.*` (29), `Rendering.Material.{param,setParam}`, `Rendering.Effects.particleEmitter` + `Rendering.Effects.ParticleEmitter.*`. Headers `Engine/Rendering/{Camera,Material,Effects}.h`, impl `src/Engine/Rendering.cpp`. The old `camera.*` (except the four stick rows, Settings::Controls), `material.*`, `particle.*` rows, the flat Lua/Python `setMaterialParam`/`getMaterialParam` and `ScriptApi::{set,get}MaterialParam` are gone.
- **Handles:** `EngineHandle` has an explicit `views` list; `HE::api::handleRoleOf(fn)` is the one rule Lua, Python and the `--api-direct` member check read (Method: own submodule, or an accessor returning another handle → `e:particleEmitter()`; View; None). C++ handles are classes in `::Engine` (`CameraShake`, `ParticleEmitter`) beside a same-named namespace of free functions, as `Entity`.
- **HC pins:** `toFuncParam` types a handle pin `handle:<Name>`; `dataWireAllowed` refuses two different handle types. An untyped Int (constants, older rows, graphs saved before) still connects.
- **Camera Shake asset** (8b78222e9): `AssetType::CameraShake`, `CHUNK_CSHK` (ShakeInstance fields as JSON), `CameraShakePanel`, `Rendering.Camera.playShakeAsset`.
- **Open:** ~~ShakePreset strengths are provisional (`Rendering.cpp`)~~ (closed, backlog C). ~~Lua/Python `Material.setParam` takes all four Color numbers (no 1..3 short form)~~ (closed, backlog C).

### Queue for the remaining modules (owner: "mach den rest", 2026-12-01)
One writer at a time in this worktree (shared EngineApi.cpp/kNames/HcNodeDocs/ScriptContext, one build tree); commit + push after each agent; at most ~50 new rows per agent. Old rows of a module go when it moves.
1. done — Rendering (333fc440d, 6917e222e), Camera Shake asset (8b78222e9)
2. done — Settings complete (Settings.md) + the rows it absorbs: camera stick rows, app.vsync/fullscreen, settings.volume, hardware.recommended*, input deadzone; template settings menu. Full suite + CI checkpoint after it.
3. done — Core (math, time, datetime, string, json, random, timer, print/log, debug), step 5a
4. done — World + Content: part A (step 5b: Level, Entity, Transform, Streaming, Content), part B (step 5c: Water, Weather, Environment, Trails)
5. done — Physics + Animation, step 6a
6. done — Gameplay (automatic Player), step 6b; PlayerId → Player is the Net step's
7. done — Audio + Input (input events carry the Player), step 7a. Checkpoint.
8. done — UI (widget, ui, theme, dialog, cursor), step 8
9. done — Net + Http, step 9
10. done — AntiCheat + Storage (save, prefs, fs, db), step 10
11. done — Platform (hardware, app, window, clipboard, process, print), step 11
12. done — Scripting (hc, events), step 12. Checkpoint.
13. done — HE::api, C ABI, horizon.* root, step 13.
14. done — docs + release notes (website text waits for the owner's go).

### Done: Settings module, step 4c
- **Rows (35):** `Settings.{save,reset}`; `Settings.Graphics.*` (11: level/setLevel, value/setValue, renderScale/setRenderScale, isAutoQuality/setAutoQuality, autoQualityLevel, recommendedLevel(+Reason)); `Settings.Audio.{setVolume,volume,buses}`; `Settings.Display.*` (7: window mode, resolution, availableResolutions, VSync); `Settings.Controls.*` (10: stick deadzone/look/invert and the mouse twins, the owner follow-up). Headers `Engine/Settings/*.h`, `Engine/Audio/AudioBus.h`; impl `src/Engine/Settings.cpp`.
- **Gone:** every `settings.*` row, `app.{setVSync,vsync,setFullscreen,isFullscreen}`, the four `camera.*Stick*` rows, `hardware.recommendedPreset(Reason)`, `input.{setStickDeadzone,stickDeadzone}`; `HE::api::app::{setFullscreen,isFullscreen}` and `settings::{engineSettings,qualityOf,setQualityOf}`.
- **Enums:** `QualityLevel`, `QualitySetting` (+VFX), `QualityField` (1:1 with `qualityFieldName`, tested), `WindowMode`. **Struct:** built-in `engine:Settings.Display.DisplayResolution` (its three rows and `Audio.buses` are Thunk rows; Lua/Python take a plain table/dict). **AudioBus:** a String pin typed `audiobus` (old `audio.setBusVolume` is now named "Set Bus Volume (Runtime)"), dropdown from the project's buses (`HcEditorUtil::setAudioBusSource`).
- **Store:** `Values::fullscreen` → `windowMode` + `resolution` (old `"fullscreen"` key still read); `Host::applyFullscreen/currentVolume` → `applyDisplay/displayModes/windowResolution/buses`. Player volume is a separate factor (`AudioEngine::setBusPlayerGain`), so `volume()` is 1 when unset.
- **Exclusive fullscreen:** `Window::GetFullscreenModes/SetFullscreenMode` (SDL3 display modes), applied by the game; the editor's Play lists modes, records only. Not tried on a real display.
- **Open:** VSync/window mode in PIE are recorded only (as before). ~~VFX has no quality fields (setLevel(VFX) warns, false)~~ (closed, backlog C). Project × runtime volume split is the Audio step's (`Mixer::setVolume`). ~~The built-in `engine:QualityLevel/QualitySetting` enums stay for now (no row uses them)~~ (closed, backlog C).

### Done: Core module, step 5a
- **Rows (100):** `Core.Log.{info,warning,error}`, `Core.Time.*` (13), `Core.Timer.{after,every,cancel,isActive,cancelAll}`, `Core.Math.*` (31; the Vec3 `length`/`distance` overloads are the row twins `length3`/`distance3`), `Core.Random.*` (5, `seed` → `setSeed`), `Core.String.*` (13 with `byteLength`), `Core.Json.*` (8, `get*` → `string/number/boolean`, `set*` → `with*`), `Core.DateTime.*` (17 with the `utc*` twins), `Core.Debug.{drawLine,drawSphere,drawBox,clearDrawings,trailPageCount}`. Headers `Engine/Core/*.h`, impl `src/Engine/Core.cpp`.
- **Gone:** every `math/time/datetime/string/json/random/timer/debug.*` row, `log`, `trail.pageCount`; flat Lua `horizon.log` / Python `log`; `HE::api::log`. The groups left `kFreeGroups` and `isScriptGroup` (scripts use `Engine.Core.*`).
- **Handle:** `::Engine::Timer` (own path `Core.Timer`, `t:cancel()`, `t:isActive()`). **Enum:** `Core.DateTime.Weekday`. Debug positions are Vec3 pins now (were Color).
- **Behaviour:** String counts UTF-8 code points (case mapping Latin/Greek/Cyrillic, `shortcut:` in `HE::api::str`); `DateTime.now` has the fraction; `Time.elapsed/unscaledElapsed` are Double (pins too); `groupAllowed` takes `Module.Submodule` groups (design-time pure groups, animator graph menu).
- **Open:** ~~On Timer still carries the Int id (not a typed `Timer` payload; Lua compares `t.id == handle`)~~ (closed, backlog C). `Core.Value.*` (watch payload accessors) and a C++ `Json` document class are left for the Scripting step. The website manual's Water example still says `horizon.log`.

### Done: World part A + Content, step 5b
- **Rows (51, 45 new):** `World.Level.*` (6 + `Zone.{isValid,unload,setVisible,position,setPosition,level}`), `World.Entity.*` (17 with `findByName`/`isValid`; twins `spawnClassRotated`, `destroyObject`), `World.Transform.*` (12 with `distance` and the three directions), `World.Streaming.{cellAt,isLoaded,isSettled,pin}` + `StreamingPin.{isValid,unpin}`, `Content.Assets.{load,unload,isLoaded,type}`. Headers `Engine/World/{Entity,Transform,Level,Streaming}.h`, `Engine/Content/{Asset,Assets}.h`; impl `src/Engine/World.cpp`.
- **Gone:** every `scene.*`, `entity.*`, `transform.*`, `streaming.*`, `content.*` row (show/hide zone are one `Zone.setVisible`); flat Lua/Python `getName/getPosition/setPosition/getRotation/setRotation/getScale/setScale/spawn/destroy`; the groups left `isScriptGroup`.
- **Handles:** `Zone` (`World.Level.Zone`), `StreamingPin` (`World.Streaming.StreamingPin`, `CellRuntime::isPinned`); `Entity` members `name/destroy/setVisible/isVisible/object/saveState/hasSavedState/applySavedState`, `EntityTransform` has every Transform row. `Asset<K>` has `unload/isLoaded/type`; `AnyAsset`, `ClassAsset`. Lua: an untyped Int pin of the public API takes a handle object too (`spawn(e, ...)`).
- **Enum:** `Content.Assets.AssetType` (HE::AssetType's order, Level for Scene, tested). **Struct:** built-in `engine:World.Streaming.StreamingCell` (cellAt/isLoaded are Thunk rows, as are loadedZones/available/Zone.level/Assets.load).
- **Events:** OnLevelLoaded/OnLevelUnloaded were already `World::LevelScript` hooks; nothing moved.
- **Open:** ~~Tags (`hasTag/addTag/removeTag/tags`) need a TagComponent (six places, tail chunk, old-scene test)~~ (closed, backlog B). Objects stay `P::Ref` / `uint32_t` until the Scripting step's `Object` handle (Lua handle args are Int-only). ~~`Zone.isValid` is false until the end of the frame that loads it~~ (closed, backlog B). Verified on macOS (own build tree, he_tests + HorizonEditor + HorizonGame): full he_tests 6745/6746, the one failure a collab-session flake that passes alone; Windows/Linux not built.

### Done: World part B, step 5c
- **Rows (172, all new ids):** `World.Water.*` (21 + `WaterBody.isValid`; `wetCells` → `wetCellCount`, `submerged` → `submergedShare`, positions/flow are Vec2), `World.Environment.*` (130: get/set of 42 float, 6 bool as `is…Enabled`/`isMoonPhaseAutomatic`, 7 enum, 10 Color fields), `World.Weather.*` (12), `World.Trails.*` (8: `stampFootprint/stampCapsule/plowCapsule/depthAt/heightOffsetAt/clear/saveToSaveGame/loadFromSaveGame`). Over the ~50 guideline: 142 come from the field X-lists, now in `Engine/World/EnvironmentFields.h` (EngineApi.h and SceneSerializer include it; the extra column picks the submodule, public bool name or enum). Headers `Engine/World/{Water,Weather,Environment,Trails}.h`; impl `src/Engine/World.cpp`.
- **Gone:** every `water.*`, `trail.*`, `env.*` row, `HE::api::water::pollImmersion` + `ImmersionEvent`; `water`, `env`, `trail` left `isScriptGroup` (scripts use `Engine.World.*`). `engine_api_id_map.py` expands the `env.get/set<Name>` hints from the field lists.
- **Handles/enums:** `WaterBody` (`World.Water.WaterBody`); Entity's view `World.Water` (`terrain.water().paint(p, r, f)`, C++ `Engine::World::EntityWater`). `handleRoleOf`: a view now wins over the accessor rule (a view row answering a handle stays in the view). Enums `TrailSurface`, `CloudMode`, `EnvironmentQuality`, `CloudStyle`, `CloudType`, `NebulaQuality`, `FogMode` (checked against the inspector combos; set clamps into range). `levelAt`/`surfaceAt` are two pins named like the C++ structs `WaterLevel{isWet, level}` / `WaterSurface{isWet, height}` (no built-in struct, no Thunk).
- **Events:** `OnEnterWater` / `OnLeaveWater` (Entity, Speed, Position) replace the poll. `CollisionSystem::dispatch` drains `pollWaterEvents` and delivers like an anti-cheat report: Game Instance, level script, the class on the entity (taxonomy: Entity; both editor event lists), every Lua/Python instance via `callRpc` (`onEnterWater(self, entity, speed, position)`, the vec3 as `{x, y, z}` / `[x, y, z]`). C++: `Scripting::Object::onEnterWater/onLeaveWater`, `CompiledInstance` hooks, `hookArgType` knows Vec3.
- **Open:** ~~the finer handle forms of World.md (`spline.lake().setLevel`, `body.wetCellCount(terrain)`, `entity.submergedShare()` directly on Entity) are not built~~ (closed, backlog B). ~~Vec2 pins take two numbers in Lua/Python (no `Engine.Vec2`)~~ (closed, backlog B). ~~An Entity-pinned event argument is an Int, like OnCollisionEnter's Other~~ (closed, backlog B). **Docs step:** the website manual's Water Physics example (Lua and Python) still polls `horizon.water.pollImmersion` and uses `horizon.water.*`; the event form is in `test_water_api.cpp` / `test_python_scripting.cpp`.

### Done: Physics + Animation, step 6a
- **Rows (43):** `Physics.Query.*` (8: raycast, sphereCast, overlapSphere, boxCast, capsuleCast, overlapBox, overlapCapsule, raycastAll), `Physics.Body.*` (11, `setPosition`/`…AndReset` → `teleport(e, p, resetVelocity)`, `hasPhysics` → `hasBody`), `Physics.Joint.*` (6), `Physics.Simulation.{setGravity,gravity}`, `Animation.Animator.*` (8), `Animation.Sequence.*` (8). Headers `Engine/Physics/{Body,Query,Joint,Simulation}.h`, `Engine/Animation/{Animator,Sequence}.h`; impl `src/Engine/{Physics,Animation}.cpp`.
- **Gone:** every `physics.*` (incl. the three `…Layers` twins, `isGrounded` → `movement.isGrounded` until Gameplay, `pollJointBroken`), `animator.*`, `sequence.*` row; flat Lua/Python `raycast/setVelocity/isGrounded`, `ScriptApi::raycast`, `HE::api::physics::pollJointBroken`; the groups left `isScriptGroup`.
- **Query:** every query ends in `layerMask` (C++ default `CollisionMask::All`, HC pin seeded 65535 via `kDefs` — the editor now seeds non-zero Int defaults too) and `excluded: EntityList` (an Int-list pin typed `handle:Entity`; `PhysicsWorld` queries take a `std::span` of excluded ids). Lua/Python may leave trailing public-API arguments off (the row answers its default) and pass a list as a table/sequence of handles or ids. A hit is six pins named like `RaycastHit`'s members; Lua/Python get six returns (Python multi-results now carry `Engine.Vec3` objects).
- **Handles/enums:** Entity views `body()`, `joint()`, `animator()`, `sequence()` (C++ `Physics::EntityBody/EntityJoint`, `Animation::EntityAnimator/EntitySequence`); enum `Physics.JointType` (an unknown type is refused, not Fixed); `Content::AnimationClipAsset` (`notifiesOf` takes an asset pin).
- **Events:** `OnHit`/`OnHitEnd` merged into `OnCollisionEnter/Exit` (answer 104; blocking contacts only, triggers are `OnBeginOverlap/EndOverlap` everywhere). Lua/Python get all four through `callRpc` (`onCollisionEnter(self, other, contact)`, Contact as table/dict); the `IScriptBackend::callOnCollision*/…Overlap` hooks are gone. New `OnJointBroken(A, B)` delivered like the water events (Game Instance, level script, classes on both entities, every Lua/Python instance). Native `EntityObject` gained `onBeginOverlap/onEndOverlap/onAnimationNotify*`, `Object` `onJointBroken`. Python notify hooks are camelCase (`onAnimationNotify`).
- **Open:** ~~`Contact.impulse` (needs post-solve data)~~ (closed, backlog C). ~~Scripts get the hit as six values, not a `RaycastHit` table/object~~ (closed, backlog C). Joint/Body C ABI rows wait for step 10.

### Done: Gameplay, step 6b
- **Rows (27):** `Gameplay.Movement.*` (6), `Gameplay.Locomotion.*` (6 with `maxSpeed`; one `jump(entity, speed)`, 0/omitted = authored Jump Speed), `Gameplay.Navigation.*` (6, `moveTo` takes a Vec3), `Gameplay.Player.*` (9: possess, unpossess, possessed, controllerOf, localPlayer, localCount, localCharacter, isLocal, index). Headers `Engine/Gameplay/{Movement,Locomotion,Navigation,Player}.h`; impl `src/Engine/Gameplay.cpp`.
- **Gone:** every `player.*`, `movement.*`, `locomotion.*` (incl. `jumpWith`), `nav.*` row; the four groups left `isScriptGroup`, `player` left `kFreeGroups`. Sync-graph palette allows `Gameplay.Movement`.
- **Handles:** `::Engine::Player` and `::Engine::PlayerCharacter` (object references on Ref pins typed `handle:Player`/`handle:PlayerCharacter`; Lua/Python now pass and return Ref handles), `character.entity()`; `Gameplay::Player`'s statics are the free functions. Entity views `movement()`, `locomotion()`, `navigation()`.
- **Automatic Player:** `PlayerHost::begin` makes a bare engine Player (no graph) when the project has no Player class, so both apps get it; its input still falls back to the placed characters unless it possesses one.
- **Events:** `OnPossessed(Character)` / `OnCharacterDestroyed(Character)` on the Player class (HC, compiled hook, native `Gameplay::Player`), fired by a per-tick possession diff in `PlayerHost::tick` (one frame late); a destroyed character is unpossessed. Not delivered to Lua/Python (they have no Player object).
- **Look pitch** tilts the camera rig that follows the character (`CameraRigComponent::followedEntity`, applied in MovementSystem, clamped).
- **Open:** ~~the HorizonCode/on-disk class name stays `PlayerController`~~ (closed, backlog B). ~~One Player per Player class; a second instance of one class for couch co-op is not built~~ (closed, backlog B). `Net::PlayerId` → `Player` belongs to the Net step. `local` is a Lua keyword: Lua writes `Engine.Gameplay.Player.localPlayer(0)` (rename if the owner prefers). Template graphs migrated (third person); ~~`MoveSpace` enum deferred~~ (closed, backlog B).

### Done: Audio + Input, step 7a
- **Rows (46):** `Audio.Playback.{play,playAt,stopAll}` + `Audio.Playback.Sound.*` (16, with `isLooping`/`position`), `Audio.Mixer.{setVolume,volume}`; `Input.Keyboard.isDown`, `Input.Mouse.{isDown,position,delta,scrollDelta}`, `Input.Gamepad.*` (6), `Input.Actions.*` (12, `rebindConflicts` a String list), `Input.Routing.{setMode,mode}`. Headers `Engine/Audio/{Playback,Mixer}.h`, `Engine/Input/{Keyboard,Mouse,Gamepad,Actions,Routing}.h`; impl `src/Engine/{Audio,Input}.cpp`.
- **Gone:** every `audio.*` and `input.*` row; `HE::api::audio::setBusVolume`, `input::{setModeGameOnly,setModeGameAndUI,setModeUIOnly,modeName}`; the `IScriptBackend::callOnInput*` hooks (Lua, Python, ScriptContext); `audio`/`input` left `isScriptGroup`, `input` left `kFreeGroups`; the gamepad string dropdowns in HcEditorUtil.
- **Handles/enums:** `::Engine::Sound` (`Audio.Playback.Sound`); `AudioBus` gains `isValid/setVolume/volume`. Enums `Input.Key` (scancode table in Input.cpp, append-only, tested one-to-one against SDL), `MouseButton` (X1/X2), `GamepadButton`/`GamepadAxis` (static_assert against SDL), `InputDevice`, `InputMode`. `play`/`playAt` answer `PlayResult{sound, success}`.
- **Mixer:** a third factor `AudioEngine::setBusRuntimeGain`/`setMasterRuntimeGain` (fader × player × runtime), reset at editor Play stop; an unknown bus warns and is no longer created.
- **Input feed:** the snapshot carries X1/X2 and both wheel axes (`MouseFrame::wheelX`, `pushSdlSnapshot(dx, dy, wheel)`); action states per local player (`setActions(states, player)`); `BindingService` takes the player index; new axis source `MouseWheelX` (X1/X2 were bindable already). Enum pin defaults now survive the file (number when no entry name; the editor adopts the pin's typeName) — they were lost on reload before.
- **Events:** `onInputPressed/Released(player, action)`, `onInputAxis(player, action, v)`, `onInputAxis2D(player, action, x, y)` reach Lua/Python through `callRpc` for every local player (Ref crosses as an integer now); native `Object::onInput*` take `const Engine::Player&` (the event's elem). HorizonCode's `Input.<Action>.*` nodes have no Player pin (the receiving Player is self).
- **Open:** ~~`AudioBus(name)`/`name()` rows~~ (closed, backlog A); ~~cancel/isRebinding/save act on all players~~ (closed, backlog A); ~~wheel notches as button bindings~~ (closed, backlog A); ~~HorizonCode's Input nodes have no Player pin~~ (closed, backlog A); ~~script errors inside input handlers are not logged~~ (closed, backlog A); merged hover events belong to the UI step (UI.md); ~~Lua/Python get the event Player as a number~~ (closed, backlog A).

### Done: UI, step 8
- **Rows (73):** `UI.Widget.*` (31: create/destroy/show/hide as rows beside the built-in nodes, layers, children, `element`, lists with `selectionMode`/`setSelectionMode`, clips `playClip/playClipLooped/stopClip/isClipPlaying`), `UI.WidgetElement.*` (15: name, parent, text/setText, setVisible, setItems, selectedIndex/Text, value/setValue, addChild, animate/animateColor/animateVec2/stopAnimation), `UI.Hud.*` (11), `UI.Theme.*` (6), `UI.Cursor.{setVisible,isVisible,isPointerOverUI}`, `UI.Dialog.*` (5). Headers `Engine/UI/{Widget,Hud,Theme,Cursor,Dialog}.h`; impl `src/Engine/UI.cpp`.
- **Gone:** every `widget.*`, `ui.*`, `theme.*`, `cursor.*`, `dialog.*` row; the flat Lua/Python `setUIText…setUIMaterialParam`, `createWidget…callWidgetFunction`, `showCursor/hideCursor` (the Lua `horizon` table now only carries registry groups); `ui`, `widget`, `theme`, `dialog` left `isScriptGroup`; the string vocabularies (easing, direction, theme mode) in HcEditorUtil.
- **Handles:** `::Engine::Widget` (Ref pin `handle:Widget`, so Create Widget/Get Self wire in; `UI::Widget`'s statics are the free functions, as `Gameplay::Player`), `::Engine::WidgetElement` (Int pin; an interned (widget, element) pair in UI.cpp, so equal elements are equal handles; `shortcut:` never freed). Entity view `hud()` (`UI::EntityHud`).
- **Enums:** `UIEase`, `WidgetAnimDirection`, `ListSelectionMode`, `WidgetProperty` (the designer's Float/Color/Vec2 rows without spaces, tested 1:1 against every element type), `ThemePreference`, `ThemeMode`, `MessageKind`. `Content::WidgetAsset`, `Content::ThemeAsset`.
- **Events:** OnHovered/OnMouseEnter → `OnHoverEnter`, OnUnhovered/OnMouseLeave → `OnHoverExit` (WidgetManager fired both pairs back to back); old graphs load as the new names (`nodeFromJsonObj`). Native `UI::Widget` has the whole widget event table with a `WidgetElement` sender (`detail::widgetElementOfCaller`, embed ids shifted via `WidgetManager::hostElementId`) and `onAnimationFinished(element, WidgetProperty)`.
- **Open:** ~~HorizonCode widget Event nodes have no Element output pin and OnAnimationFinished carries the property NAME~~ (closed, backlog A); ~~`Widget::ofScript`~~ (closed, backlog A); ~~the HC "self" default covers the clip rows, `child` and `element` only~~ (closed, backlog A); ~~widget events do not reach Lua/Python~~ (closed, backlog A); ~~`stopAnimation` lost its "empty = whole element" form~~ (closed, backlog A).

### Done: Net + Http, step 9
- **Rows (57):** `Net.Session.*` (21 + `lanSessions` + `LanSession.{name,players}`; `kick(player, reasonCode)`), `Net.Replication.*` (18: `owner`, `isLocallyControlled`, five typed `declareVariable<T>`/`setVariable<T>` rows (C++ also has the overloaded `declareVariable`/`setVariable`; a script variable now refuses a value of another type, offline and in `PropertyReplicator`), `variable<T>`, `hasVariable`), `Net.Rpc.{callServer,callClient,callAllClients,setAllowAnyClient,sender}` (call* are Thunk rows, variadic in C++ `RpcArg`, Lua, Python), `Net.Http.{get,post,isAvailable}` + `HttpRequest.{isValid,isDone,isOk,status,body,error,forget}`. Headers `Engine/Net/{Session,Replication,Rpc,Http}.h`; impl `src/Engine/Net.cpp`.
- **Gone:** every `net.*` and `http.*` row (`net.localCharacter` → `Gameplay.Player.localCharacter`), the `net`/`http` script groups, the `horizon.net.call*` overrides. Lua/Python have dynamic `Engine.Net.Replication.{declareVariable,setVariable,variable}` (a number takes the declared type) and variadic `Engine.Net.Rpc.call*` (Vec3 and handle objects cross).
- **Player:** `HE::api::net::{playerHandle,rosterOf}`: this machine's roster id is `controllerAt(0)`, every other player the roster id with `kRemotePlayerTag` (`shortcut:` in EngineApi.h). `player.name()/ping()/kick()` via `EngineHandle::members`; `entity.net()` spans Replication + Rpc via a named view (`"Net.Replication:net"`), `HandleRole::name` is what Lua, Python and the `--api-direct` member check read.
- **Handles/enums:** `HttpRequest`, `LanSession` (row + 1, valid until the list changes); `SessionStatus`, `DisconnectReason` (tested 1:1 against NetGameSession).
- **Events:** OnPlayerJoined/Left carry the Player (Ref), OnDisconnected the enum (args form), new `OnLanSessionsChanged` (`NetGameSession` compares `lanListSignature` each update), OnHttpResponse now reaches the level script and Lua/Python (`NetEvents::dispatchHttp`, drained in the editor's Play too). Native `Scripting::Object::on{PlayerJoined,PlayerLeft,Connected,Disconnected,SessionStarted,SessionEnded,LanSessionsChanged,HttpResponse}`. Python hooks are camelCase like C++ (`onPlayerJoined`, `onRep_<name>`).
- **Open:** AntiCheat rows, `onCheatDetected` and the Player's anti-cheat members are queue item 10; the C ABI (`HeNetServices`, `IGameLogic` net hooks) is item 13.

### Done: backlog A (UI step 8 and Audio + Input 7a leftovers)
- **Widget events:** an element event's HorizonCode Event node has an `Element` output (Int, `handle:WidgetElement`) AFTER its value pins, so saved links keep their index (`eventElementPin`); OnAnimationFinished carries `Property` (`UI.WidgetProperty`, args form; hook `onAnimationFinished(int elem, int property)`, a name that is no WidgetProperty is not fired). Interpreter and codegen read the run's elem (`Runner::m_eventElem`, `RunState::eventElem`, also through a breakpoint); the handle comes from `HostBindings::elementHandle` (the intern table moved into `WidgetManager::elementHandle`, UI.cpp uses it).
- **Lua/Python:** every widget event reaches every script instance through `HostBindings::onEvent` → `WidgetManager::setScriptEventSink` → `WidgetScriptEvents::deliver` (callRpc, `onClicked(self, element)`, `onTextChanged(self, element, text)`, `onClipFinished(self, clip)`, `onDismissed(self)`); wired in the editor and the game. A Value typed `handle:<Name>` crosses as its object (`luaPushFieldValue`, `pyFieldValueToObj`): the input events' Player (PlayerHost) and the widget element, the same objects step 9's net events use.
- **Errors:** `ScriptContext::callRpc` logs a raise in any handler it delivers (input, contacts, water, widget, RPC) through `reportCallbackError`; Python's callRpc clears `lastError` first so a raise is told from a success.
- **Rows (+5):** `UI.Widget.ofScript` (the argument is an object Ref, not an Entity), `UI.WidgetElement.stopAllAnimations` (+ C++ `stopAnimation(element)`, Lua/Python may leave the property off), `Audio.AudioBus.{AudioBus,name,isValid}` (Thunk; Lua `Engine.Audio.AudioBus(name)` via `__call`, Python a `str` subclass). Every `UI.Widget.*` row leading with a Widget has the HC self default.
- **Input:** cancel/isRebinding/save per player (`HE::api::input::kAllPlayers` keeps the any-player form for Escape and the C ABI); wheel notches `wheelUp/Down/Left/Right` bind as buttons (`kMouseWheelUp…`, `mouseBindingDown`; scrolling on consecutive frames is one press), rebind captures them; the Input Action node has a `Player` output (Ref, after Value).
- **ABI:** `kNativeClassAbi` 2 (the hook signature and `Context` changed); generated hook arguments are named after the event's (`hookArgName`).
- **Flag for the owner:** ~~a Lua script's entity-UI `onHoverEnter(self)` now also hears widget hovers~~ (closed, backlog B). ~~`onClipFinished`/`onDismissed` do not say which widget~~ (closed, backlog B). ~~A Widget pin holding 0 (an unset variable) now means the calling widget, Destroy included~~ (closed, backlog B). ~~The C++ `AudioBus` constructor stays silent~~ (closed, backlog B). `ofScript` takes the object Ref until the Object handle (queue item 12).

### Done: backlog B (Gameplay 6b, World 5b/5c, leader decisions on backlog A)
- **Player:** the engine class is `Player` in HorizonCode, C++ (`kEngineBase`), the template (`Gameplay/Player.hasset`), Content Browser and help; an asset saying `PlayerController` loads as `Player` (ContentManager, logged), Cast/is-a still answer to the old name (`normalizedClassName`). Couch co-op: Project Settings "Local players" (`ProjectGameSettings::localPlayers`, 1..8) → `PlayerHost::setLocalPlayerCount`: that many instances of the Player class (one per class at least, extra seats the last class; engine Players without a class).
- **Rows (+6):** `Gameplay.Locomotion.{setMoveSpace,moveSpace}` + enum `Locomotion.MoveSpace` (= `MovementComponent::Space`), `World.Entity.{hasTag,addTag,removeTag,tags}` on the new `TagComponent` (scene key `tags`, sorted; six places incl. Inspector "Tags"; old scenes load without it, `test_scene_serializer`).
- **Water forms:** `EngineHandle::aliases` (row, view, name, handle argument): `entity.submergedShare()/buoyancy()`, `spline.lake().{setLevel,reshape,dig,remove,body}`, `body.wetCellCount(terrain)/spline(terrain)` in C++ (`EntityLake`), Lua, Python; `water()` keeps them all; the C++ member check covers aliases.
- **Script values:** `Engine.Vec2` (Lua/Python): Vec2 pins take it (two numbers still work), Vec2 results are one. Every top-level event vector (`callRpc`) is an `Engine.Vec3`/`Engine.Vec2` (Lua keeps `v[1]`); entity event arguments (collision/overlap Other, joint A/B, water Entity, `onChanged` source) are `Engine.Entity`. In a list or struct (Contact) vectors keep the table/list form.
- **Zone.isValid** is true from the frame `loadAdditive` asks (queued or being loaded: `scene::isZonePending`, in-flight cleared at the next take).
- **Leader decisions:** Widget self default only for an UNWIRED pin (`HorizonCode::kUnwiredSelf`, set by interpreter and `hc::unwiredSelf`; direct C++ `widgetOrNone` for a wired pin); a wired 0 warns and does nothing. C++ `AudioBus(name)` warns (`AudioBus::Unchecked` for the engine's own). `onClipFinished(self, widget, clip)` / `onDismissed(self, widget)`. Widget events reach only the script instance that created the widget (`ScriptContext::callingInstance`, `WidgetManager::scriptOwner`).
- **Open:** nothing.

### Done: backlog C (Physics 6a, Core 5a, Rendering/Settings leftovers, cross-cutting)
- **Contact.impulse** (N·s, summed over the manifold points): Jolt's `EstimateCollisionResponse` in `OnContactAdded`, because the solver's impulses are private and a post-step velocity delta reads 0 for speculative contacts. Appended to `engine:Physics.Contact`, `CollisionEvent`, C++ `Contact`; `kNativeClassAbi` 3.
- **RaycastHit in scripts:** `raycast/sphereCast/boxCast/capsuleCast` answer one `Engine.Physics.Query.RaycastHit` (Lua table, Python class; entity an `Engine.Entity`, vectors `Engine.Vec3`, `hit=false` on a miss), `raycastAll` a list of them. The rows keep their pins.
- **On Timer** carries `::Engine::Timer`: HC pin `handle:Timer` (args form, same index), compiled hook unchanged, native `Object::onTimer(const Timer&)`, Lua/Python `onTimer(self, timer)` via `callRpc` (`callOnTimer` chain and Python `on_timer` gone).
- **ShakePreset** strengths final, one reason per preset (`Rendering.cpp`). **Material.setParam** in Lua/Python: a Color that is the last parameter takes 1..4 numbers (rest 0), any Color a table / sequence.
- **VFX quality:** `HE::QualitySetting::VFX` (count 11), field `particleDensity` (Low .25, Medium .5, High/Ultra 1) scales emitters, weather particles and ribbon trails through `ParticleSystem::setDensity`, set per frame by game and editor; Preferences ▸ Effects ▸ Particle Density; old preset files keep their preset. Built-in `engine:QualityLevel/QualitySetting` removed.
- **Digest test order:** `uiResetSharedFontForTests()`; the font tests restore the default shared font, so the single-process suite is order-independent.
- **Handler shapes** documented per module ("Lua/Python handler arguments" in Input/UI/World/Physics/Core.md) and pinned in one Lua + one Python test.
- **`--api-direct`** emits each handle row's call through its C++ member (`::Engine::Entity(e).transform().forward()`), type-checked against the free call and compared with `invoke` in the null-Ctx and lockstep passes.
- **Open:** nothing.

### Done: AntiCheat + Storage, step 10
- **Rows (13 + 63):** `Net.AntiCheat.{expectDisplacement,report,setPlayerLabel,playerScore,isEnabled}` + `AntiCheatReport.{level,rule,player,entity,score,detail,reason,respond}`; `Storage.Prefs.*` (10 with `save`), `Storage.FileSystem.*` (12 + `FileWatch.{isValid,stop}`), `Storage.Database.open` + `Connection.*` (7, `lastInsertId` Double), `Storage.SaveGame.*` (24 with `vec3/setVec3/enumValue/setEnum` and the entity state, moved from `World.Entity.*`) + `Save.*` (7). Headers `Engine/Net/AntiCheat.h`, `Engine/Storage/{Prefs,FileSystem,Database,SaveGame}.h`; impl `Net.cpp`, `Storage.cpp`.
- **Gone:** every `anticheat.*`, `prefs.*`, `fs.*`, `db.*`, `save.*` row (`anticheat.check` without replacement, answer 70; `anticheat.kick` → `Net.Session.kick`, which takes the anti-cheat path), `World.Entity.{saveState,hasSavedState,applySavedState}` (now `entity:saveState()` etc. via `EngineHandle::members`), the five script groups, `callOnCheatDetected` (IScriptBackend, ScriptEngine, ScriptContext, Python `on_cheat_detected`).
- **Handles/enums:** `AntiCheatReport`, `FileWatch`, `Connection`, `Save` (generation of the active document: stale after another create/load or close, its calls then fall back); Player members `report/setLabel/score`, `entity.net().expectDisplacement`. `AntiCheatLevel`; `AntiCheatResponse` is bit flags (`EnumDesc::flags`, values 1…32, `operator|`); its HC pin is the enum, an Int wire carries a sum (0 = log only). Players/entities map to connections/net ids via `HE::api::net::{connectionOf,rosterOfConnection,netIdOf,entityOfNetId}`.
- **Events:** OnCheatDetected carries `handle:AntiCheatReport` (args form, same index); Lua/Python `onCheatDetected(self, report)` via `callRpc`; native `Object::onCheatDetected/onFileChanged` (`kNativeClassAbi` 4). OnFileChanged now reaches the level script, Lua/Python and the editor's Play (`StorageEvents::dispatch`).
- **Behaviour:** Prefs write at most every 2 s (`prefs::poll` in `StorageEvents`), on quit/Play stop (`prefs::flush`), on `save()` and `Settings.save`; a sandbox-root change writes the pending ones to the old root and reloads. Lua/Python `query/execute` take and return tables/lists. Save files keep their format (old-form load test).
- **Open:** nothing. The C ABI (`HeSaveServices`, `HeAntiCheatServices`, `IGameLogic::onCheatDetected(int)`) is item 13.

### Done: Platform, step 11 (with the step 10 leftovers)
- **Rows (74):** `Platform.App.*` (4), `Platform.Window.{open,main,minimize,setMaximized,isMaximized}` + `Window.{isValid,close,setTitle,setSize,size,show}`, `Platform.Tray.*` (4), `Platform.Menu.*` (8), `Platform.Notification.{show,isAvailable}`, `Platform.Clipboard.*` (3), `Platform.Process.{run,openUrl,which}` (run answers `ProcessResult{ok,exitCode,out,err}`; HC keeps four pins, Lua/Python one table/object; a String-list pin now takes a Lua table / Python sequence), `Platform.Permissions.*` (3, new), `Platform.Printing.{toPdf,printFile,isAvailable}`, `Platform.Hardware.*` (33). Headers `Engine/Platform/*.h`; impl `src/Engine/Platform.cpp`. Over the ~50 guideline: 33 are Hardware's one-line getters.
- **Gone:** every `app.*`, `window.*`, `clipboard.*`, `process.*`, `print.*`, `hardware.*` row (`app.setTitle/setSize/size` merged into the Window handle on `Window::main()`, `displayWidth/Height` → `displaySize`, `fields/value` → `info(HardwareProperty)`), the six script groups, `kFreeGroups`, `HE::api::hardware::{fields,value}`, the built-in `engine:HardwareProperty` (now `engine:Platform.Hardware.HardwareProperty`).
- **Handle/enums:** `::Engine::Window` (Int; second windows by id, the main window the tag `Window::kMain`; `Ctx::windowSizeOf` new, bound by the game). `CpuArchitecture`, `GpuVendor`, `GraphicsApi` (each with `Unknown`: empty/unknown strings, never a guess; flag for the owner: the inventory listed no Unknown for arch and API), `HardwareProperty` (static_assert 1:1).
- **Events:** OnWindowClosed carries `handle:Window` (args form, same index). Tray/menu/window/focus reach Lua/Python and native classes (`Object::onTrayItem/onMenuItem/onWindowClosed/onWindowFocusChanged`, `kNativeClassAbi` 5) through `PlatformEvents` (game; editor focus), the drawn menu bar through `WidgetManager::setMenuItemSink`. OnInit/OnShutdown stay the Game Instance's (semantics unchanged).
- **Step 10 leftovers:** flags enums carry `EnumDef::flags`; the pin editor shows a tick list (`HcEditorUtil::enumFlagsLabel`), a set survives the file and both backends (cheat_event fixture). Tests: `expectDisplacement` through the public call (allowance used, exceeded), Python `onFileChanged` + `entity.net().expectDisplacement`, a native class hearing `onCheatDetected`/`onFileChanged`. `engine_api_id_map.py` hints removed PUBLIC ids too (inventory rows `World.Entity.saveState` …).
- **Open:** nothing. The C ABI and `HE::api` (incl. `perm`, `settings::install`) are item 13; the website manual's `horizon.hardware` examples are item 14.

### Done: Scripting, step 12 (with the Object handle, Core.Value and the Json class)
- **Rows (5):** `Scripting.gameInstance`, `Scripting.Object.as`, `Scripting.HorizonCode.{watchVariable,unwatchVariable,variable}` (variable is a Thunk row: C++ answers `::Engine::Json`, the pin is its text). Headers `Engine/Scripting/{Object,HorizonCode}.h`, `Engine/Core/{Value,Json}.h`; impl `src/Engine/Scripting.cpp`. No lowercase registry id is left; `isScriptGroup` answers false (goes with item 13).
- **Gone:** `hc.watch/unwatch/getJson`, `HE::api::hc::{watch,unwatch}`, Lua `horizon.enums/structs` and Python's (now `Engine.Scripting.HorizonCode.enums/structs`), Lua `onStart/onUpdate`, Python `on_start/on_update/on_changed_*/on_click/on_hover_*`, `self.entityId`/`entity_id` (now `self.entity`, an `Engine.Entity`).
- **Object handle:** `::Engine::Object` (Ref pin `handle:Object`; Player/PlayerCharacter/Widget/Get Self wire in). An `Entity` converts to it and stays that entity, so a script-only entity can subscribe; an Int on an Object pin is that entity (Lua/Python pass `Engine.Entity`). Typed now: `World.Entity.{object,selfObject,owner,destroyObject}`, `UI.Widget.ofScript`. Members `variable/watchVariable/unwatchVariable/as/owner/ofScript`, C++ `as<T>()` (via `CompiledInstance::nativeObject`).
- **Events:** a native class as subscriber hears `Scripting::Object::onVariableChanged(source, var, Core::Value old, new)` (instance token, `HcWatchEvents`; `kNativeClassAbi` 6). `Scripting::Events` holds only Construct/Destruct/BeginPlay/Tick; every other hook already lives in its module (Lua/Python names as in C++).
- **Flags for the owner:** display names "Get Game Instance Object" / "Cast Object To Class" (the built-in Get Game Instance and Cast To nodes keep theirs); Python spells `as` as `as_`; the C++ change hook is one `onVariableChanged` (name chosen here); Core.Value has no HC node (a graph has no untyped value pin).
- **Open:** (closed, item 13) `HE::api::Scope` → `Engine::Scripting::HorizonCode::Scope`, the `HE::api::pin` helpers, the C ABI watch (`he::hc`, `IGameLogic::onHcVariableChanged`, the native-module overload's delivery) and `horizon.Behavior` are item 13; docs item 14.

### Done: HE::api, C ABI, horizon.* root, item 13
- **C ABI gone:** `HorizonGameServices.h`, `IGameLogic.h`, the `He*Services` tables, `he::` wrappers, `GameServicesBinding`/`fill*Services`, `GameLoop` (fixed-step onUpdate) and `GameLogicDeltaTime`. A game library links the engine, calls `Engine::` and registers native classes (`HE_IMPLEMENT_NATIVE_CLASSES`); `GameLogicLoader` is `load/unload/reload/isLoaded` and refuses a library without `HE_NativeClasses`. Every `cabi:` row is marked done; each survivor exists in its submodule header (`AntiCheat::check` stays removed, answer 70).
- **New native hooks:** `World::EntityObject::onRep(variable, old)` and `onRemoteCall(function, args) -> bool` (through `NativeInstance::callFunction`, so NetEvents' station 1 reaches a native class); `HorizonCode::watchVariable(target, variable)` subscribes the caller (was the module token). `argsToJson` and the native watch token are gone.
- **HE::api → HE::impl** (internal registry + implementations, sed over 130 files). Generated code names only `Engine::`: `Engine::Scripting::HorizonCode::Scope`, `Engine::detail::pin`, `Engine::detail::entityOrSelf/widgetOrSelf/widgetOrNone` (HorizonEngineApi.h). SDK probe migrated.
- **horizon root:** Lua `horizon` is a table that errors on any use, naming Engine; Python's native module is `_Engine`, `import horizon` raises ImportError naming Engine. `isScriptGroup` and the group bootstraps are gone.
- **Remap:** no load-time old-id remap existed; the "now X" hints (`replacementHint`) stay.
- **Open:** docs/website/release notes are item 14.
- **Follow-up (fixed tick, reload):** `GameLoop`'s fixed-rate update is back as the lifecycle hook FixedTick: HC event "Fixed Tick" (on Object), `Scripting::Object::onFixedTick`, Lua/Python `onFixedTick(self, dt)`; `HE::runFixedTicks` (HorizonScene/FixedTick.h) drives every live runtime object and text script at `ProjectGameSettings::fixedTimestep`/`maxFixedSteps` (defaults 1/60 s, 5: the old ApplicationConfig's) in the game and the editor's Play; `kNativeClassAbi` 8. `GameLogicLoader::reload(path, runtime)` releases every instance of the library's classes before the unload (OnShutdown / OnLevelUnloaded / Destruct) and rebuilds it under its id from the new library after (OnInit / OnLevelLoaded / Construct + BeginPlay for Entity classes); a class the new library lacks leaves the instance bare.

### Done: docs and release notes, item 14
- **Reference generator** `scripts/script_api_docs/` ported: `dump_engine_api.cpp` dumps the public rows (845, with handle form/member, typeNames) and `engineEvents()` (67); `gen_reference.py` writes one section per submodule, an Events section held to the dump, the module tables in the GEN blocks. Overlay rewritten for the new ids: `sections/conventions.html`, `events.json`, `notes/<Module>.json`, `groups/<Module.Submodule>.html` (old `notes.json`, `flat.json`, `callbacks.json`, group intros and `coverage.py` removed). Always pass `--docs` unless writing the real Website checkout is intended.
- **Editor manual** `EditorDeps/Docs/he-docs.json`: pages regenerated from the edited website copy, merged section by section with the committed bundle (it carries sections the website never published: rendering#hardware, systems#water-physics, materials#water, ...); their old-API text fixed by hand. `test_docs_library`, `test_ui_shot` topics on the new ids.
- **Docs:** `docs/engine-api-migration-2026-12.md`, `docs/release-notes-0.8.0-engine-api.md`, `docs/examples/trail_walker.lua`; stale comments naming `horizon.*` in src/tests.
- **Website:** not edited; the edited pages, a patch and per-section notes are handed to the owner (11 pages).
- **Trap:** do not regenerate the bundle with `scripts/build_docs_bundle.py` alone until the bundle-only sections are on the website: it would drop them. Merge per section instead (the item 14 report has the recipe).
- **Flags found while writing, fixed after:** the script Ctx builders now call `ScriptContext::HostServices::bindCtx` (each application's `bindHostCtx`, the same binder its HorizonCode Ctx uses), so Platform App/Window/Tray/Menu/Notification act from Lua/Python; `NetGameSession::setProjectAntiCheat` + `defaultHostOptions()` hand the project's Anti-Cheat page to every hosted session and `setAntiCheatHost` makes the application's host (the one the rows, the event sink and the frame use) the session's; Python `e.net().callClient(player, …)` was already right (`_HeNetView`), its test now asserts the routing; `Dialog.h` no longer names a dialog permission; `UI.Cursor.isPointerOverUI` counts interactive entity UI (`UIInputSystem::pointerOverUI`).
