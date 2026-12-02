# Release notes 0.8.0: the new Engine API (draft)

**Status:** draft for the 0.8.0 announcement, branch `claude/engine-api-modules`. Not published
yet. Sources: the "Done" sections of `docs/engine-api-inventory/README.md`. How to port a project:
`docs/engine-api-migration-2026-12.md`.

## The short version

Every engine function now has one home and one name, the same in C++, HorizonCode, Lua and
Python: `Engine::World::Transform::forward` in C++ is `Engine.World.Transform.forward` in a script
and the *Get Forward Vector* node in a graph. 845 functions in 96 submodules of 15 modules
(Core, World, Content, Physics, Animation, Gameplay, Rendering, Audio, Input, UI, Net, Storage,
Platform, Settings, Scripting), 67 events.

**Old projects break on purpose.** The `horizon` script root, the lowercase ids, the C ABI and
`IGameLogic` are gone. Nothing is rewritten behind your back: an old graph node says where its
function went ("now World.Level.load"), and `import horizon` tells you to `import Engine`.

## Everywhere

* **Handles with methods.** Entities, sounds, timers, widgets, players, HTTP requests, saves,
  database connections, file watches and windows are objects: `self.entity:transform():forward()`,
  `sound:stop()`, `request:body()`. `self.entity` replaces `self.entityId`.
* **Vectors and enums.** `Engine.Vec3` and `Engine.Vec2` objects in Lua and Python. Every Vec2
  result is now one `Engine.Vec2` in Lua too, not two numbers. Closed sets of strings became
  enums (`Engine.Input.Key.Space`, `Engine.Input.InputMode.GameAndUI`).
* **One name for every hook.** `onBeginPlay` and `onTick` replace `onStart`/`onUpdate` (Lua) and
  `on_start`/`on_update` (Python). Every event is spelled the same in C++, Lua and Python
  (`onCollisionEnter`, `onInputPressed`, `onTimer`), and Python hooks are camelCase now.
* **New: FixedTick.** Every object, graph and script can handle *Fixed Tick*
  (`onFixedTick(self, dt)`), run at the project's fixed timestep (default 1/60 s, at most 5 steps
  per frame), in the game and in the editor's Play.
* **Polling became events.** Water entry and exit (`onEnterWater`/`onLeaveWater`) and broken
  joints (`onJointBroken`) arrive as events instead of lists to poll.
* **Events reach every language.** OnHttpResponse, OnFileChanged, widget events, tray, menu and
  window events now reach the level script, Lua and Python, not only graphs.
* **Lists cross both ways.** A list argument takes a Lua table or Python sequence, a list result
  comes back as one.

## Native C++

* A game library links the engine and calls `Engine::` directly. Its classes derive from the
  engine's (`GameInstance`, `EntityObject`, `PlayerCharacter`, `Player`, `Widget`, `LevelScript`)
  and override the same events a graph handles. Registration is generated from the class assets.
* **Rebuild your game library with every engine update.** The loader refuses a library built
  for another engine version.
* A game library reloads under live objects: they are rebuilt under the same ids with their
  start events, member fields start fresh.

## By module

**Core.** String functions count characters (UTF-8 code points), not bytes, and change case for
Latin, Greek and Cyrillic. `DateTime.now` has sub-second precision, with UTC twins of every
function. `Time.elapsed` is a double. Timers hand out a `Timer` handle, and `onTimer` receives it.
Debug drawing takes Vec3 positions.

**World.** "Scene" is "Level" everywhere (`World.Level`, with a `Zone` handle for additive
levels). Entities have **tags** (`hasTag`, `addTag`, `removeTag`, `tags`), edited in the Details
panel. The sky and weather fields have getters and setters per field under `World.Environment`
and `World.Weather`; enum fields are enums.

**Physics.** Every query takes a layer mask and a list of entities to ignore. A raycast answers
one `RaycastHit`. `onCollisionEnter` carries the contact (point, normal, relative velocity and,
new, the impulse). OnHit/OnHitEnd are merged into OnCollisionEnter/Exit. `teleport` replaces the
two set-position calls.

**Gameplay.** `PlayerController` is now `Player`, one per local player, created by the engine
even without a Player class. **Couch co-op:** Project Settings "Local players" (1 to 8) creates
one Player each, and input events say which player pressed. `Locomotion.jump(entity, speed)`
works for every character, the look pitch tilts the camera, and the move space is an enum.

**Rendering.** Upscaling, frame generation and low latency are grouped by vendor:
`Rendering.DLSS`, `Rendering.FSR`, `Rendering.XeSS`, `Rendering.MetalFX`, each with its own
modes. Camera shake takes a preset or a Camera Shake asset (new asset type) instead of four
numbers.

**Audio.** `play` answers the `Sound` and whether it started. Bus volume has three layers that
multiply: the project's mix, the player's setting (`Settings.Audio`) and the game's runtime value
(`Audio.Mixer`, for ducking and fades, reset when Play stops). An unknown bus name warns and is
no longer created.

**Input.** Every mouse input arrives and binds to actions: X1/X2 buttons, both wheel axes, and
wheel notches as buttons. Rebinding, cancelling and saving work per player.

**UI.** OnHovered and OnMouseEnter are one event, OnHoverEnter (OnHoverExit likewise). Widget
element events carry the element; animations take a `WidgetProperty` and an ease enum. **Widget
events reach only the script that created the widget.** `onClipFinished` and `onDismissed` say
which widget.

**Net.** A remote player is a `Player` too: `player:name()`, `player:ping()`, `kick(player,
reason)`. Replicated script variables are typed and refuse a value of another type. RPCs take
any number of arguments, vectors and handles included. A new event tells you when the list of
LAN sessions changes. Anti-cheat reports are handles with `respond(flags)`.

**Storage.** **Preferences are no longer written to disk on every set:** at most every 2 seconds
when something changed, on quit, when Play stops and on `Prefs.save()`. A save is a `Save` handle
that goes stale once another save is created or loaded. Database queries take and return
tables/lists. File watches deliver `onFileChanged`.

**Platform.** The main window is a `Window` handle (`Window.main()`), title and size live there.
Process results are one object (ok, exit code, output, errors). Hardware info is typed (CPU
architecture, GPU vendor and graphics API are enums with `Unknown`). Scripts can read the
project's permissions.

**Settings.** The player's options live in one place, laid out like an options menu:
`Settings.Graphics` (quality per area, render scale, automatic quality, the recommendation),
`Settings.Audio`, `Settings.Display` (window mode, resolution, exclusive fullscreen, VSync),
`Settings.Controls` (stick and mouse sensitivity and invert). New quality area **VFX**: particle
density (Low 25 %, Medium 50 %, High and Ultra 100 %) scales emitters, weather particles and
trails.

**Scripting.** An `Object` handle stands for any HorizonCode object (entity class, Player,
Widget, the Game Instance). Watching a variable works from every language, a native class
included (`onVariableChanged`).

## Known limits

* Window, menu, tray, notification and autostart functions do nothing when called from Lua or
  Python (their events do arrive). Graphs and C++ are not affected.
* OnPossessed and OnCharacterDestroyed reach graphs and C++ only.
