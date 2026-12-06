# Engine API migration (0.8.0, Thema 360)

Moving a project from the old scripting API to `Engine::<Module>::<Submodule>`. Old projects are
not rewritten (owner decision): a call that no longer exists fails where it is used and says
where it went. Per-id detail: `docs/engine-api-inventory/id-map.json` (1335 old ids, each with
`targets` and `action`); the full new surface: `scripts/script_api_docs/registry.json` and the
website's Engine API Reference (`scripting-reference.html`).

## One spelling everywhere

| | Old | New |
|---|---|---|
| C++ (engine, game library) | `HE::api::physics::addImpulse(ctx, e, v)`, `he::physics::addImpulse(e, v)` | `Engine::Physics::Body::addImpulse(e, v)` (`#include <Engine/Engine.h>`) |
| HorizonCode | Engine Call node `physics.addImpulse` | node *Add Impulse*, id `Physics.Body.addImpulse` |
| Lua | `horizon.physics.addImpulse(self.entityId, 0, 5, 0)` | `Engine.Physics.Body.addImpulse(self.entity, Engine.Vec3(0, 5, 0))` or `self.entity:body():addImpulse(...)` |
| Python | `import horizon` / `horizon.physics.addImpulse(self.entity_id, 0, 5, 0)` | `import Engine` / `Engine.Physics.Body.addImpulse(self.entity, Engine.Vec3(0, 5, 0))` |

Functions are camelCase in every language, types and enums PascalCase. `horizon` is gone: in Lua
it is a table that errors on any use and names `Engine`; in Python `import horizon` raises
`ImportError` naming `Engine`.

## Old group to new submodule

| Old group | New | Old group | New |
|---|---|---|---|
| `math`, `string`, `random`, `json` | `Core.Math`, `Core.String`, `Core.Random`, `Core.Json` | `audio` | `Audio.Playback` (+ `Sound` handle), `Audio.Mixer` |
| `time`, `timer`, `datetime`, `debug`, `log` | `Core.Time`, `Core.Timer`, `Core.DateTime`, `Core.Debug`, `Core.Log` | `input` | `Input.Actions`, `Input.Gamepad`, `Input.Mouse`, `Input.Keyboard`, `Input.Routing` |
| `scene` | `World.Level` (+ `Zone` handle) | `ui` | `UI.Hud`, `UI.Cursor` |
| `entity`, `transform` | `World.Entity`, `World.Transform` | `widget` | `UI.Widget`, `UI.WidgetElement` |
| `streaming` | `World.Streaming` | `theme`, `cursor`, `dialog` | `UI.Theme`, `UI.Cursor`, `UI.Dialog` |
| `water`, `env`, `trail` | `World.Water`, `World.Environment` + `World.Weather`, `World.Trails` | `net` | `Net.Session`, `Net.Replication`, `Net.Rpc` |
| `content` | `Content.Assets` | `http`, `anticheat` | `Net.Http`, `Net.AntiCheat` |
| `physics` | `Physics.Body`, `Physics.Query`, `Physics.Joint`, `Physics.Simulation` | `save`, `prefs`, `fs`, `db` | `Storage.SaveGame`, `Storage.Prefs`, `Storage.FileSystem`, `Storage.Database` |
| `animator`, `sequence` | `Animation.Animator`, `Animation.Sequence` | `app`, `window`, `clipboard`, `process`, `print` | `Platform.App` / `Menu` / `Tray` / `Notification`, `Platform.Window`, `Platform.Clipboard`, `Platform.Process`, `Platform.Printing` |
| `player`, `movement`, `locomotion`, `nav` | `Gameplay.Player`, `Gameplay.Movement`, `Gameplay.Locomotion`, `Gameplay.Navigation` | `hardware` | `Platform.Hardware` (suggestion: `Settings.Graphics.recommendedLevel`) |
| `camera`, `material`, `particle` | `Rendering.Camera`, `Rendering.Material`, `Rendering.Effects` | `settings` | `Settings.Graphics` / `Audio` / `Display` / `Controls`, `Rendering.<DLSS\|FSR\|XeSS\|MetalFX>.<Upscaling\|FrameGen\|LowLatency>` |
| `hc` | `Scripting.HorizonCode` | flat `horizon.getPosition` ... | `World.Transform`, `World.Entity`, `Physics.*`, `Rendering.Material`, `UI.*` rows |

Removed without replacement: `anticheat.check` (it always answered true), `settings.engine`,
`settings.qualityFields`, `settings.qualityPresetNames`. `net.localCharacter` is
`Gameplay.Player.localCharacter`.

## Values

| Old | New |
|---|---|
| entity ids (`self.entityId`, `self.entity_id`, `int`) | `self.entity`, an `Engine.Entity` handle (Python: an `int` subclass, `==` with an id still holds) |
| three numbers for a vector | `Engine.Vec3` / `Engine.Vec2` objects; Vec3 and Vec2 pins still take plain numbers |
| strings for closed sets (`"GameAndUI"`, key names, easing) | enums: `Engine.Input.InputMode.GameAndUI`, `Engine.Input.Key.Space`, C++ `enum class` |
| ints for handles (sound, timer, widget, request, save, db) | handle objects with methods: `sound:stop()`, `timer:isActive()`, `request:body()`, `save:write()` |
| `PlayerController`, `Net::PlayerId` | `Engine.Player` (`Gameplay.Player`), local and remote |
| raycast as six values / parallel lists | one `Engine.Physics.Query.RaycastHit` (`hit`, `entity`, `point`, `normal`, `distance`, `layer`); `raycastAll` a list |
| lists not crossing into scripts | Lua tables / Python sequences both ways |
| asset paths as strings | asset pins (`Engine::Content::Asset<Kind>`); scripts still pass the path |

## Script hooks and handler shapes

| Old Lua | Old Python | New (C++, Lua and Python) |
|---|---|---|
| `onStart(self)` | `on_start(self)` | `onBeginPlay(self)` |
| `onUpdate(self, dt)` | `on_update(self, dt)` | `onTick(self, dt)` |
| fixed-step `IGameLogic::onUpdate` (GameLoop) | | `onFixedTick(self, dt)`: every object, Project Settings fixed timestep / max steps (1/60 s, 5) |
| `onCollisionEnter(self, otherId)` | `on_collision_enter` | `onCollisionEnter(self, other, contact)`: `Engine.Entity`, `{point, normal, relativeVelocity, impulse}` |
| `onCollisionExit`, `onBeginOverlap`, `onEndOverlap` | snake_case | `(self, other)`, `other` an `Engine.Entity` |
| `onInputPressed(self, name)` | `on_input_pressed` | `onInputPressed(self, player, action)`; also `Released`, `onInputAxis(self, player, action, value)`, `onInputAxis2D(self, player, action, x, y)` |
| `onTimer(self, id)` | `on_timer` | `onTimer(self, timer)`, an `Engine.Timer` |
| `onCheatDetected(self, reportId)` | `on_cheat_detected` | `onCheatDetected(self, report)`, an `AntiCheatReport` |
| `onChanged_<Var>` | `on_changed_<var>` | `onChanged_<Var>(self, source, old, new)`; C++ `onVariableChanged` |
| `onClick` / `onHoverEnter` / `onHoverExit` | `on_click` / `on_hover_*` | same names, camelCase in Python too |
| polling `water.pollImmersion`, `physics.pollJointBroken` | | `onEnterWater(self, entity, speed, position)`, `onLeaveWater`, `onJointBroken(self, a, b)` |
| graph-only events | | now reach Lua/Python: widget events (`onClicked(self, element)`, `onClipFinished(self, widget, clip)`, ...), `onHttpResponse(self, request)`, `onFileChanged(self, path)`, `onPlayerJoined(self, player)`, tray, menu, window |

Python's base class is `Engine.Scripting.Behavior`. Every hook is listed with its receivers in the
reference's Events section.

## HorizonCode

* Engine Call nodes have path ids (`World.Transform.forward`) and appear in the add menu as
  *Module » Submodule*. A saved graph that names an old id loads, and its node shows
  **"now X"** (or "removed without replacement") in its title, tooltip, the runtime warning and
  generated code; re-place the node. `OnHovered`/`OnMouseEnter` load as `OnHoverEnter`
  (`OnUnhovered`/`OnMouseLeave` as `OnHoverExit`). `OnHit`/`OnHitEnd` are not remapped:
  replace them with `OnCollisionEnter`/`OnCollisionExit`, which fire at the same moments.
* `PlayerController` assets load as `Player`. Generated C++ calls `Engine::` directly.
* New lifecycle event *Fixed Tick* on every object.

## Native C++ game libraries

| Old | New |
|---|---|
| `HorizonGameServices.h`, `IGameLogic`, `he::` wrappers, `He*Services` tables | gone |
| the library saw only the C ABI | it links the engine libraries and includes `<Engine/Engine.h>` |
| one `IGameLogic` object with `onStart/onUpdate/onStop` | classes deriving from the engine's: `Engine::Scripting::GameInstance`, `Engine::World::EntityObject`, `Engine::Gameplay::PlayerCharacter`, `Engine::Gameplay::Player`, `Engine::UI::Widget`, `Engine::World::LevelScript`; override `onBeginPlay()`, `onTick(float)`, `onFixedTick(float)`, the module events |
| hand-written registration | generated before each build from the class assets (`HorizonNativeClasses.gen.cpp`: `HE_ENGINE_CLASS`, `HE_IMPLEMENT_NATIVE_CLASSES`); by hand: `hc_codegen --native-classes PROJECT FILE` |
| a binary kept working across engine versions | **rebuild with every engine update**: the loader refuses a library whose `kNativeClassAbi` is not the engine's (now 8) |

A library reloads under live instances: every instance of its classes gets OnShutdown /
OnLevelUnloaded / Destruct, the new library is loaded, and the instances are rebuilt under the
same ids (OnInit / OnLevelLoaded / Construct + BeginPlay). Member fields start fresh.

## What breaks in an old project

1. Every Lua/Python script: `horizon`, the hook names and `entityId`.
2. Every Engine Call node with an old id (shows "now X"; re-place it).
3. Every native C++ library: port to native classes and rebuild.
4. Behaviour that changed under the same idea: see `docs/release-notes-0.8.0-engine-api.md`
   (Prefs write at most every 2 s, String counts UTF-8 code points, Lua Vec2 results are one
   `Engine.Vec2`, widget events reach only the script that created the widget, ...).

Save files, scenes and assets keep their formats.
