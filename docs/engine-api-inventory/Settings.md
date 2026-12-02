Inventory of the player settings, the new module `Engine::Settings`, laid out like an options menu (owner decision 2 of 2026-12-01, variant B). C++ is `Engine::Settings::<Submodule>::fn`, header `<Engine/Settings/<Submodule>.h>`, Lua/Python `horizon.settings.<submodule>.fn`.

Every row here moved in from another module's file. The old id stays in the first column so it stays traceable; the source file keeps the row too, with Action "moved to Settings". Getters have no `get` prefix, setters are `setX`, closed sets are enums. The store behind all of it is `HE::api::settings::Values` (EngineApi.h, namespace `settings`): every value is optional, and "never chosen" means the project's own value, so a project that changes its defaults still reaches every player who did not override them.

Shape of the module:

| Submodule | Holds |
|---|---|
| `Settings` (module itself) | `save()`, `reset()` |
| `Graphics` | quality level per area (including VFX), single quality values, render scale, automatic quality, recommendation |
| `Audio` | the player's bus volumes |
| `Display` | window mode (Windowed, Borderless, Fullscreen), resolution (exclusive fullscreen), VSync |
| `Controls` | stick deadzone, stick look sensitivity, stick look invert Y |

The upscaler technologies (DLSS, FSR, XeSS, MetalFX; `Engine::Rendering::<Tech>::<Upscaling|FrameGen|LowLatency>`) stay under Rendering (owner decision 6). Their choices are still part of the player settings: `save()` writes them and `reset()` clears them. Their rows are in Rendering.md.

## Settings

`save()` writes one prefs key (`"settings"`, a JSON object) holding every player choice of all submodules, including the upscaler technologies. Nothing is written before `save()`, so a menu slider does not hit the disk on every step of a drag (same contract as `input.saveBindings`).

The engine loads the saved settings automatically at start and applies them before the first frame. There is no public `load()`. Bad JSON logs a warning and starts from the project's values. `reset()` returns every setting to the project's values, applied at once; it is not saved until `save()`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.save | save() -> Bool | Engine::Settings::save | save() -> bool | Save Settings | rename (moved here) (done, step 4c) | Persists graphics, audio, display (window mode, resolution, VSync), controls and the upscaler choices in one go. Was Rendering::Quality::saveSettings. False without a sandbox (no prefs); removes the key when nothing is chosen. |
| settings.resetToDefaults | resetToDefaults() | Engine::Settings::reset | reset() -> void | Reset Settings | rename (moved here) (done, step 4c) | Back to the project's values (graphics, bus volumes, window mode, resolution, VSync, stick values, upscaler choices), applied at once, not saved until `save()`. Was Rendering::Quality::resetSettings. |
| cpp:HE::api::settings::load | load() -> bool (host) | n/a | n/a | n/a | remove | Removed: the engine loads automatically at start (the host calls it itself). Stays `HE::api::settings::load`, engine-internal, not `Engine::`. Empty prefs applies nothing; bad JSON logs a warning and starts from the project's values. Was Rendering::Quality::loadSettings. |
| cpp:HE::api::settings::load | load() -> bool (reads prefs key "settings", sanitizes, applies) (Storage) | n/a | n/a | n/a | remove | Storage-side row of the same function, see above. |

## Graphics

`Graphics` is the old `Rendering::Quality`. Levels are per area (`QualitySetting`); `Overall` is the preset. `settings.qualityPreset` equals the `QualityLevel` of `QualitySetting::Overall`, so the preset rows merge into `level` / `setLevel`. The by-name regulator pair stays as typed `QualityField`.

Side effects kept from today: choosing a level turns automatic quality off; single values (`setValue`) apply at once and do not clear the level; a level chosen after single values replaces them. `Custom` is what the values read as once a single value has moved off a preset; it is never stored and setters treat it as a no-op returning true.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.qualityLevel | qualityLevel(setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | level(area: QualitySetting) -> QualityLevel | Get Quality Level | rename (moved here) (done, step 4c) | Survivor of qualityOf and qualityPreset. Promote HE::QualitySetting / QualityLevel to public enums. Out-of-range area: warn, Custom. Was Rendering::Quality::level. |
| settings.setQualityLevel | setQualityLevel(setting: QualitySetting, level: QualityLevel) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(area: QualitySetting, level: QualityLevel) -> bool | Set Quality Level | rename (moved here) (done, step 4c) | Survivor of setQualityOf and setQualityPreset. A non-Overall area copies only that area's fields. Was Rendering::Quality::setLevel. |
| settings.qualityPreset | qualityPreset() -> String | Engine::Settings::Graphics::level | level(QualitySetting::Overall) -> QualityLevel | Get Quality Preset | rename (moved here) (done, step 4c) | Merged into `level(Overall)`. Custom when single values deviate. |
| settings.setQualityPreset | setQualityPreset(preset: String) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(QualitySetting::Overall, level: QualityLevel) -> bool | Set Quality Preset | rename (moved here) (done, step 4c) | Merged into `setLevel(Overall, level)`. Side effects kept: clears single values, turns auto quality off, restarts the governor. |
| settings.qualityOf | qualityOf(settings: Ref, setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | n/a | Get Quality Of | rename (moved here) (done, step 4c) | Merged into `level`; duplicate with a dummy Ref first argument. |
| settings.setQualityOf | setQualityOf(settings: Ref, setting, level) -> Bool | Engine::Settings::Graphics::setLevel | n/a | Set Quality Of | rename (moved here) (done, step 4c) | Merged into `setLevel`; same dummy Ref. |
| settings.setQualityValue | setQualityValue(field: String, value: float) -> Bool | Engine::Settings::Graphics::setValue | setValue(field: QualityField, value: float) -> bool | Set Quality Value | rename (moved here) (done, step 4c) | Normalised and clamped per field, bools 0/1; non-finite rejected. Applies at once; does not clear the level or auto quality. Fine-grained complement to `setLevel`. `QualityField::renderScale` stays a field, but scripts use `setRenderScale` / `renderScale`. |
| new:Engine::Settings::Graphics::setRenderScale | n/a | Engine::Settings::Graphics::setRenderScale | setRenderScale(scale: float) -> void | Set Render Scale | new (owner) (done, step 4c) | Own function instead of `setValue(QualityField::renderScale)`; the field stays the storage underneath. The output resolution (`Display::resolution`) counts as 100 %; the render resolution is the output resolution × `renderScale`. Clamped and applied like the field (see `setValue`). |
| new:Engine::Settings::Graphics::renderScale | n/a | Engine::Settings::Graphics::renderScale | renderScale() -> float | Get Render Scale | new (owner) (done, step 4c) | Effective value of the `renderScale` field (1 = output resolution). |
| settings.qualityValue | qualityValue(field: String) -> float | Engine::Settings::Graphics::value | value(field: QualityField) -> float | Get Quality Value | rename (moved here) (done, step 4c) | Effective value; the enum removes the "unknown field returns 0" case. |
| settings.autoQuality | autoQuality() -> Bool | Engine::Settings::Graphics::isAutoQuality | isAutoQuality() -> bool | Get Auto Quality | rename (moved here) (done, step 4c) | The governor holding the target fps is active; only in the exported game, false in the editor. |
| settings.setAutoQuality | setAutoQuality(enabled: Bool) -> Bool | Engine::Settings::Graphics::setAutoQuality | setAutoQuality(enabled: bool) -> bool | Set Auto Quality | rename (moved here) (done, step 4c) | False + warning in the editor. Turning on drops the player's preset (single values stay); choosing a level turns it off. |
| settings.autoQualityLevel | autoQualityLevel() -> QualityLevel | Engine::Settings::Graphics::autoQualityLevel | autoQualityLevel() -> QualityLevel | Get Auto Quality Level | rename (moved here) (done, step 4c) | The level the governor currently runs at; Custom when auto quality is off. |
| hardware.recommendedPreset | recommendedPreset() -> String | Engine::Settings::Graphics::recommendedLevel | recommendedLevel() -> QualityLevel | Get Recommended Quality Preset | rename (moved here) (done, step 4c) | Hardware-based; never returns Custom. Row stays in Platform.md (Hardware). Was Rendering::Quality::recommendedLevel. |
| hardware.recommendedPresetReason | recommendedPresetReason() -> String | Engine::Settings::Graphics::recommendedLevelReason | recommendedLevelReason() -> String | Get Recommended Preset Reason | rename (moved here) (done, step 4c) | Explains the recommendation above. |
| settings.qualityPresetNames | qualityPresetNames() -> String[] | n/a | n/a | Quality Preset Names | remove (done, step 4c) | Obsolete: QualityLevel is an enum, languages enumerate it. |
| settings.qualityFields | qualityFields() -> String[] | n/a | n/a | Quality Fields | remove (done, step 4c) | Obsolete once QualityField is an enum. |
| settings.engine | engineSettings() -> Ref | n/a | n/a | Get Engine Settings | remove (done, step 4c) | Fake singleton handle (0xE5000001, value never inspected). `Settings` is a plain module namespace. |
| cpp:HE::api::settings::tickAutoQuality | tickAutoQuality(realFrameSeconds: float) | n/a | n/a | n/a | remove | Host glue called by GameApplication per frame; stays `HE::` internal. |

## Audio

The player's volume per audio bus.

**Bus type.** `AudioBus` is a handle. `AudioBus::Master` is built in; every other bus comes from the project's bus list (`AudioBusConfig`). `Settings::Audio::buses()` returns the project's buses as `List<AudioBus>` (Master first).

- HorizonCode: the pin is a dropdown fed from the project's bus list.
- Lua and Python: pass the bus name as a string. An unknown name logs a warning and does nothing.
- Today's empty name meaning "Master" goes away; use `AudioBus::Master` (kMaster = "Master").

**Three volume layers, multiplied together:**

1. the project's bus volume (the authored value in `AudioBusConfig`),
2. the player's setting, `Settings::Audio::setVolume`, saved by `Settings::save()` and cleared by `Settings::reset()`,
3. the game's runtime value, `Audio::Mixer::setVolume`, for ducking and fades. It is never saved and never touched by `reset()`.

Today layers 2 and 3 write the same value and overwrite each other (`settings.setVolume` and `audio.setBusVolume`); the three layers fix that. Only the bus whose player value changed is applied, so a runtime fade on another bus is left alone.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.setVolume | setVolume(bus: P::String, volume: P::Float) -> void (exec) | Engine::Settings::Audio::setVolume | setVolume(bus: AudioBus, volume: float) -> void | Set Bus Volume | rename (moved here) (done, step 4c) | Player layer only. Linear gain clamped 0..2 (1 = as authored, >1 boost); non-finite is refused with a warning. Applies live; persisted by `Settings::save()`. Log prefix "settings.setVolume:" must be renamed. Was Audio::Mixer::setVolume. |
| settings.volume | volume(bus: P::String) -> volume: P::Float (pure) | Engine::Settings::Audio::volume | volume(bus: AudioBus) -> float | Get Bus Volume | rename (moved here) (done, step 4c) | The player's value; 1 (as authored) when never set — the player layer is a factor, so the project's value would be counted twice (step 4c). Does not include the runtime layer. |
| n/a (new) | n/a | Engine::Settings::Audio::buses | buses() -> List<AudioBus> | Get Audio Buses | new (done, step 4c) | The project's buses from `AudioBusConfig`, Master first. Feeds menu sliders and the HorizonCode dropdown. |

## Display

The player's choice, not application-window control. `Platform::Window` keeps the window functions (size, title, minimise, maximise) and has no fullscreen function; the editor uses the HE-internal one.

`WindowMode` is `Windowed`, `Borderless`, `Fullscreen`. The resolution applies only in exclusive `Fullscreen`; in Windowed and Borderless it is ignored and `resolution()` reports the window's own size. Today the engine has no exclusive fullscreen: `Window.cpp:477` calls `SDL_SetWindowFullscreen` without a display mode (desktop fullscreen). Exclusive mode needs `SDL_SetWindowFullscreenMode` with the chosen mode.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.setVSync | setVSync(enabled: Bool) | Engine::Settings::Display::setVSync | setVSync(enabled: bool) -> void | Set VSync | rename (moved here) (done, step 4c) | Applied at once, persisted by `Settings::save()`; the editor preview only remembers it. Was Rendering::Display::setVSync. |
| app.vsync | vsync() -> Bool | Engine::Settings::Display::isVSyncEnabled | isVSyncEnabled() -> bool | Get VSync | rename (moved here) (done, step 4c) | Player's choice, else the exported project setting. |
| app.setFullscreen | setFullscreen(fullscreen: Bool) -> void, exec | Engine::Settings::Display::setWindowMode | setWindowMode(mode: WindowMode) -> void | Set Window Mode | rename (moved here) (done, step 4c) | `setFullscreen(bool)` merges here: true is `Fullscreen`, false is `Windowed`. Player choice, applied at once, persisted by `Settings::save()`; the editor preview only remembers it. Was Platform::Window::setFullscreen. |
| app.isFullscreen | isFullscreen() -> Bool | Engine::Settings::Display::windowMode | windowMode() -> WindowMode | Get Window Mode | rename (moved here) (done, step 4c) | Merged: `isFullscreen` is `windowMode() == WindowMode::Fullscreen`. Player's choice, else the application's own state. |
| new:Engine::Settings::Display::setResolution | n/a | Engine::Settings::Display::setResolution | setResolution(resolution: DisplayResolution) -> void | Set Resolution | new (owner) (done, step 4c) | Exclusive `Fullscreen` only (needs `SDL_SetWindowFullscreenMode`); ignored with a debug log in Windowed and Borderless. A value not in `availableResolutions()` is refused with a warning. Applied at once, persisted by `Settings::save()`. |
| new:Engine::Settings::Display::resolution | n/a | Engine::Settings::Display::resolution | resolution() -> DisplayResolution | Get Resolution | new (owner) (done, step 4c) | The chosen mode in `Fullscreen`; in Windowed and Borderless the window's own size (refresh rate of the display). |
| new:Engine::Settings::Display::availableResolutions | n/a | Engine::Settings::Display::availableResolutions | availableResolutions() -> List<DisplayResolution> | Available Resolutions | new (owner) (done, step 4c) | The display's modes (width, height, refresh rate) of the display the window is on. |
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float | n/a | n/a | n/a | remove | Renderer-internal host hook; stays in `HE::`. The player's render scale is `Graphics::setRenderScale` / `renderScale` (field `renderScale`, area `RenderResolution`). |

## Controls

The player's persisted stick choices. Each is optional in the store: unset means the project's value.

The mouse twins (owner follow-up, README "Follow-ups") are in since step 4c: the store's `mouseSensitivityScale` / `mouseInvertY`, read by `CameraRigController` beside the stick values.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.setStickDeadzone | setStickDeadzone(deadzone:Float) -> void, exec | Engine::Settings::Controls::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Set Stick Deadzone | rename (moved here) (done, step 4c) | 0..0.9 clamped, non-finite ignored, applied next frame, persisted by `Settings::save()`. Was Input::Gamepad::setStickDeadzone. |
| input.stickDeadzone | stickDeadzone() -> deadzone:Float, pure | Engine::Settings::Controls::stickDeadzone | stickDeadzone() -> float | Get Stick Deadzone | rename (moved here) (done, step 4c) | Player's value, else the project default (0.15). |
| camera.setStickSensitivityScale | setStickSensitivityScale(scale:Float) -> void, exec | Engine::Settings::Controls::setStickLookSensitivity | setStickLookSensitivity(scale: float) -> void | Set Stick Look Sensitivity | rename (moved here) (done, step 4c) | Multiplier on every camera rig's stick sensitivity, clamped 0.05..10, 1 = as designed. Persisted. |
| camera.stickSensitivityScale | stickSensitivityScale() -> scale:Float, pure | Engine::Settings::Controls::stickLookSensitivity | stickLookSensitivity() -> float | Get Stick Look Sensitivity | rename (moved here) (done, step 4c) | 1 when never chosen. |
| camera.setStickInvertY | setStickInvertY(invert:Bool) -> void, exec | Engine::Settings::Controls::setStickLookInvertY | setStickLookInvertY(invert: bool) -> void | Set Invert Stick Look | rename (moved here) (done, step 4c) | Overrides every rig's own Invert Stick Y once set; persisted. Separate from any mouse invert-Y. |
| camera.stickInvertY | stickInvertY() -> invert:Bool, pure | Engine::Settings::Controls::isStickLookInvertY | isStickLookInvertY() -> bool | Get Invert Stick Look | rename (moved here) (done, step 4c) | False until chosen; cannot tell unset from false. |
| new:Engine::Settings::Controls::setMouseLookSensitivity | n/a | Engine::Settings::Controls::setMouseLookSensitivity | setMouseLookSensitivity(scale: float) -> void | Set Mouse Look Sensitivity | new (owner follow-up) (done, step 4c) | Factor on every rig's own mouse sensitivity, 0.05..10, persisted. |
| new:Engine::Settings::Controls::mouseLookSensitivity | n/a | Engine::Settings::Controls::mouseLookSensitivity | mouseLookSensitivity() -> float | Get Mouse Look Sensitivity | new (owner follow-up) (done, step 4c) | 1 when never chosen. |
| new:Engine::Settings::Controls::setMouseLookInvertY | n/a | Engine::Settings::Controls::setMouseLookInvertY | setMouseLookInvertY(invert: bool) -> void | Set Invert Mouse Look | new (owner follow-up) (done, step 4c) | Flips the mouse's pitch; persisted. |
| new:Engine::Settings::Controls::isMouseLookInvertY | n/a | Engine::Settings::Controls::isMouseLookInvertY | isMouseLookInvertY() -> bool | Get Invert Mouse Look | new (owner follow-up) (done, step 4c) | False until chosen. |
| cabi:HeInputServices.setStickDeadzone | setStickDeadzone(host, float) -> void | Engine::Settings::Controls::setStickDeadzone | n/a | n/a | remove (done, item 13) | C ABI removed; merged into `Settings::Controls::setStickDeadzone`. Row stays in Input.md. |
| cabi:HeInputServices.stickDeadzone | stickDeadzone(host) -> float | Engine::Settings::Controls::stickDeadzone | n/a | n/a | remove (done, item 13) | C ABI removed; merged into `Settings::Controls::stickDeadzone`. |
| cabi:he::input::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Engine::Settings::Controls::setStickDeadzone | n/a | n/a | remove (done, item 13) | C ABI wrapper; merged. |
| cabi:he::input::stickDeadzone | stickDeadzone() -> float | Engine::Settings::Controls::stickDeadzone | n/a | n/a | remove (done, item 13) | C ABI wrapper; merged. |

## New enums

Public enums live in `Engine::Settings` (header of the owning submodule), PascalCase values.

- `QualityLevel` (Graphics): Low, Medium, High, Ultra, Custom (ints 0..4 as HE::QualityLevel; Custom is read-only, setters treat it as a no-op).
- `QualitySetting` (Graphics): Overall, Shadows, AntiAliasing, RenderResolution, AmbientOcclusion, Reflections, GlobalIllumination, RayTracedReflections, Textures, Materials, **VFX**.
  - **VFX is new** (owner decision): particles, weather particles and trails. It is a quality area like the others, with its own fields. It needs a new entry in `HE::QualitySetting` (QualitySettings.h:236) and a `kQualitySettingCount` bump to 11.
  - Its fields (particle budget and the like) are to be listed with the other `QualityField` members when the enum is generated; the old API has none for VFX, so it adds fields rather than renaming any.
  - (done, backlog C) One field, `particleDensity` (0.1..1, `ProjectGraphics`, EditorConfig `ParticleDensity`, appended to `QualityField`): the share of every emitter's and the weather's particles that is drawn (cap, rate and bursts scale) and of a ribbon trail's points (`TrailComponent`: spacing and cap); `ParticleSystem::setDensity`, set each frame by both applications. Rows Low 0.25, Medium 0.5, High and Ultra 1. A project file from before keeps its preset (the preset's density fills the missing key). The snow/sand trails (World.Trails) are ground deformation with a fixed clipmap, not an effect with a count to thin.
  - (done, backlog C) The pre-360 built-in enums `engine:QualityLevel` / `engine:QualitySetting` (TypeRegistry) are removed; these HE_ENGINE_ENUMs are the only ones.
- `QualityField` (Graphics): one value per `HE::qualityFieldName(i)` (QualitySettings.h:202), generated 1:1; known members include textureQuality, shadowResolution, antiAliasing, renderScale, giEnabled. The full list is dumped at implementation time.
- `WindowMode` (Display): Windowed, Borderless, Fullscreen.
- `DisplayResolution` (Display): struct `{ width: int, height: int, refreshRate: float }`, taken from the display's modes.
- `AudioBus` (Audio): handle, not an enum. `AudioBus::Master` built in, plus the project's buses from `AudioBusConfig`. In HorizonCode it is a dropdown over the project's bus list.

## Handles (member functions)

- `AudioBus`: `bus.name()` (see Audio.md), `bus.setVolume(volume)` ⇐ `Settings::Audio::setVolume(bus, volume)`; `bus.volume()` ⇐ `Settings::Audio::volume(bus)`. `Settings::Audio::buses()` and `AudioBus::Master` stay static.

No other function in this module takes a handle as its first parameter.

## Open questions for the owner

None open. Recommendations applied: `QualityField` is generated 1:1 (including the VFX fields), the game's fullscreen goes only through `Settings::Display` (Window has no fullscreen setter), and the read of the product of the three bus layers is `Audio::Mixer::effectiveVolume(bus)` in the Audio module, not here.

## Owner answers (2026-12-01)

The tables above carry these answers.

- **Mouse look sensitivity and invert Y:** yes, as a follow-up after the rework (README "Follow-ups"). See the note under "Controls".
- **Window mode and resolution:** `Display::setWindowMode(WindowMode)` / `windowMode()`, `setResolution(DisplayResolution)`, `resolution()`, `availableResolutions()`; `setFullscreen(bool)` merged into `setWindowMode`. Details under "Display".
- **Render scale:** own functions `Graphics::setRenderScale(float)` / `renderScale()`; the field `renderScale` stays the storage. The output resolution counts as 100 %, the render resolution is the output resolution × `renderScale`.
