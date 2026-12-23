# Engine gaps found by a game (2026-12-23)

While building an action game in Lua (walk, run, jump, fly, slide, HUD, layered music) a list of things the
engine could not do was written down with file and line, checked by a second reader, and closed here. Left out
on purpose because others work there: the animation state machine (Hive #375), inertialization (#376), montages
and sockets (#378), clip import, every render backend and shader (#384).

## What is new

| Area | For scripts (C++, Lua, Python, HorizonCode) | In the editor |
|---|---|---|
| Sound | `Sound.fadeTo`, `fadeOut`, `setLowPass`, `setBus`; `Playback.playLayers` (layers start on the same sample); `Mixer.setLowPass` | |
| Character | `Gameplay.Movement.ground`, `groundVelocity` | Collider: Surface (a free tag, reported in hits) |
| Physics hits | `contact`, `depth`, `surface` beside the documented `point` (C++, Python and HorizonCode; not yet in Lua's hit table) | |
| Transforms | `World.Transform.worldRotation`, `setWorldRotation`, `lookAt`; `World.Entity.parent`, `setParent`, `children` | |
| Camera | `worldToScreen`, `screenToRay`, `armOffset`, `pivotOffset`, `rigRoll` with their setters | Camera Rig: Roll |
| Particles | `ParticleEmitter.setRateScale`, `setSpeedScale`, `setSizeScale`, `setLifetimeScale` | Particle System: Follow Rotation |
| Scene HUD | `UI.Hud.setImage`, `rotation`, `setRotation`, `textSize` | Image: texture, UV, nine-slice, pixelated. Text: alignment, shadow, outline. Canvas: scale mode |
| Widgets | `WidgetElement.setImage`, `setMaterial`, `setFont`, `setEnabled`, `isEnabled`, `focus`, `setOpacity`, `opacity`; `Widget.focusedElement` | Text: shadow, outline |

## Bugs fixed

- The character kept its fall speed after landing and its rise after a head bump, and hung on slopes too steep to stand on.
- Finished voices were never freed; each held a full copy of its clip.
- An Audio Source or Audio Listener on a child entity used its local position. Without a listener the ears were at the
  world origin; now the main camera hears, with one line in the log.
- Colliders on child parts stayed behind when a script moved the parent.
- Turning a figure in the air gave it new coyote time, or took its own proxy body for ground.
- A menu that was opened a second time did not get the keyboard back; focus handlers could use a freed widget; a hidden text
  field kept taking keys; setting Texture on a running element changed the path but not the picture.
- With two canvases a HUD button was hit at the wrong place, and buttons under a switched-off canvas still took clicks.
- `World.Entity.spawn` made an entity without a transform; `World.Transform.distance` measured local positions.

## Behaviour that changes for existing projects

- The vertical speed is 0 on the landing step. A game that reads the impact speed for fall damage has to keep the value of the step before.
- A character's own velocity no longer contains the speed of the deck it stands on. It rides on moving bodies now.
- A default PlayerCharacter held in the air with `setPosition` every step builds up fall speed.
- A rotation saved on a HUD element was ignored and now takes effect. Clicks follow each element's own canvas.
- A graph's Set Property "Texture" and a bound Texture now really change the picture.
- `resume()` on a finished sound does nothing, as documented; before, it played it again.
- A level without an Audio Listener is heard from the main camera.

## Handoff

- **Topic / step:** Hive #394, step 1
- **Branch / commit:** claude/game-engine-gaps (see git log), from release/0.9.0 @ 87c97150d
- **Files touched:** `src/HE_Scene/src/AudioEngine.cpp` (StageNode: fade, low pass, bus EQ in one mixer node; `reapFinished`), `src/HE_Scene/include/HorizonScene/AudioSystem.h`,
  `src/HE_Scene/src/PhysicsWorld.cpp` (character step, `moveChildBodies`, `characterGround`), `src/HE_Scene/src/UISystem.cpp` (HUD), `src/HE_Core/src/UIWidget/WidgetManager.cpp` (focus),
  `src/HE_Scene/src/Engine/*.cpp` and `EngineApi.cpp` (48 rows are new since the last registry dump, 39 of them from here)
- **Verified:** Windows Release, MSVC: every test file on its own, 437 runs, 7531 cases, 0 failed. `python scripts/editor_help_audit.py --check` clean. Each area was written by one worker
  and attacked by another; bugs were seen failing on the old code first. The changed sources pass a syntax check with GCC 15 / libstdc++ and with Clang. The game runs on it (Vulkan, exported) with all of its own tests green.
- **Not verified:** macOS and Linux builds (CI runs on the push). Nothing was listened to by a person except in the game. The editor was started for exports only; nobody clicked the new Inspector rows. Text shadow and outline on a GPU.
- **Decisions taken:** new functions instead of new parameters, because saved HorizonCode nodes mirror a signature; every new field defaults to the old behaviour; `point` of a shape cast stays the shape's centre as documented.
- **Pending:** `contact`/`depth`/`surface` in Lua's hit table and lists of handles as objects (`ScriptContext.cpp`, changed on the web branch); Pixelated on D3D and Vulkan; opacity of UI elements
  with a material (shader); movement modes, acceleration and smoothing between physics steps; late tick for scripts; limiter.
- **Traps:** `hc_codegen` runs with the `HorizonScene.dll` beside it, which is only refreshed when hc_codegen relinks: after an API change delete nothing, relink it. `scripts/script_api_docs/registry.json` was
  dumped on Windows (compile `dump_engine_api.cpp` and `HcNodeDocs.cpp` with cl against HorizonScene.lib and HorizonCore.lib). `gen_reference.py` still stops, at `World.Environment.fadeSeason` from the seasons work, which has no setter pair.
- **Next steps:** 1. Teach `gen_reference.py` the fadeSeason exception and rebuild reference and docs bundle. 2. When #375 is merged, expect small conflicts in `EngineApi.cpp`, `HcNodeDocs.cpp`, `EditorHelp.cpp`, `SceneSerializer.cpp`: both sides only added lines. 3. Lua hit fields.
