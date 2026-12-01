Inventory of the player settings, the new module `Engine::Settings`, laid out like an options menu (owner decision 2 of 2026-12-01, variant B). C++ is `Engine::Settings::<Submodule>::fn`, header `<Engine/Settings/<Submodule>.h>`, Lua/Python `horizon.settings.<submodule>.fn`.

Every row here moved in from another module's file. The old id stays in the first column so it stays traceable; the source file keeps the row too, with Action "moved to Settings". Getters have no `get` prefix, setters are `setX`, closed sets are enums. The store behind all of it is `HE::api::settings::Values` (EngineApi.h, namespace `settings`): every value is optional, and "never chosen" means the project's own value, so a project that changes its defaults still reaches every player who did not override them.

Shape of the module:

| Submodule | Holds |
|---|---|
| `Settings` (module itself) | `save()`, `reset()` |
| `Graphics` | quality level per area (including VFX), single quality values, automatic quality, recommendation |
| `Audio` | the player's bus volumes |
| `Display` | VSync, fullscreen |
| `Controls` | stick deadzone, stick look sensitivity, stick look invert Y |

The upscaler technologies (DLSS, FSR, XeSS, MetalFX; `Engine::Rendering::<Tech>::<Upscaling|FrameGen|LowLatency>`) stay under Rendering (owner decision 6). Their choices are still part of the player settings: `save()` writes them and `reset()` clears them. Their rows are in Rendering.md.

## Settings

`save()` writes one prefs key (`"settings"`, a JSON object) holding every player choice of all submodules, including the upscaler technologies. Nothing is written before `save()`, so a menu slider does not hit the disk on every step of a drag (same contract as `input.saveBindings`).

The engine loads the saved settings automatically at start and applies them before the first frame. There is no public `load()`. Bad JSON logs a warning and starts from the project's values. `reset()` returns every setting to the project's values, applied at once; it is not saved until `save()`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.save | save() -> Bool | Engine::Settings::save | save() -> bool | Save Settings | moved to Settings | Persists graphics, audio, display, controls and the upscaler choices in one go. Was Rendering::Quality::saveSettings. False without a sandbox (no prefs); removes the key when nothing is chosen. |
| settings.resetToDefaults | resetToDefaults() | Engine::Settings::reset | reset() -> void | Reset Settings | moved to Settings | Back to the project's values (graphics, bus volumes, VSync, fullscreen, stick values, upscaler choices), applied at once, not saved until `save()`. Was Rendering::Quality::resetSettings. |
| cpp:HE::api::settings::load | load() -> bool (host) | n/a | n/a | n/a | remove | Removed: the engine loads automatically at start (the host calls it itself). Stays `HE::api::settings::load`, engine-internal, not `Engine::`. Empty prefs applies nothing; bad JSON logs a warning and starts from the project's values. Was Rendering::Quality::loadSettings. |
| cpp:HE::api::settings::load | load() -> bool (reads prefs key "settings", sanitizes, applies) (Storage) | n/a | n/a | n/a | remove | Storage-side row of the same function, see above. |

## Graphics

`Graphics` is the old `Rendering::Quality`. Levels are per area (`QualitySetting`); `Overall` is the preset. `settings.qualityPreset` equals the `QualityLevel` of `QualitySetting::Overall`, so the preset rows merge into `level` / `setLevel`. The by-name regulator pair stays as typed `QualityField`.

Side effects kept from today: choosing a level turns automatic quality off; single values (`setValue`) apply at once and do not clear the level; a level chosen after single values replaces them. `Custom` is what the values read as once a single value has moved off a preset; it is never stored and setters treat it as a no-op returning true.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.qualityLevel | qualityLevel(setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | level(area: QualitySetting) -> QualityLevel | Get Quality Level | moved to Settings | Survivor of qualityOf and qualityPreset. Promote HE::QualitySetting / QualityLevel to public enums. Out-of-range area: warn, Custom. Was Rendering::Quality::level. |
| settings.setQualityLevel | setQualityLevel(setting: QualitySetting, level: QualityLevel) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(area: QualitySetting, level: QualityLevel) -> bool | Set Quality Level | moved to Settings | Survivor of setQualityOf and setQualityPreset. A non-Overall area copies only that area's fields. Was Rendering::Quality::setLevel. |
| settings.qualityPreset | qualityPreset() -> String | Engine::Settings::Graphics::level | level(QualitySetting::Overall) -> QualityLevel | Get Quality Preset | moved to Settings | Merged into `level(Overall)`. Custom when single values deviate. |
| settings.setQualityPreset | setQualityPreset(preset: String) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(QualitySetting::Overall, level: QualityLevel) -> bool | Set Quality Preset | moved to Settings | Merged into `setLevel(Overall, level)`. Side effects kept: clears single values, turns auto quality off, restarts the governor. |
| settings.qualityOf | qualityOf(settings: Ref, setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | n/a | Get Quality Of | moved to Settings | Merged into `level`; duplicate with a dummy Ref first argument. |
| settings.setQualityOf | setQualityOf(settings: Ref, setting, level) -> Bool | Engine::Settings::Graphics::setLevel | n/a | Set Quality Of | moved to Settings | Merged into `setLevel`; same dummy Ref. |
| settings.setQualityValue | setQualityValue(field: String, value: float) -> Bool | Engine::Settings::Graphics::setValue | setValue(field: QualityField, value: float) -> bool | Set Quality Value | moved to Settings | Normalised and clamped per field, bools 0/1; non-finite rejected. Applies at once; does not clear the level or auto quality. Fine-grained complement to `setLevel`. |
| settings.qualityValue | qualityValue(field: String) -> float | Engine::Settings::Graphics::value | value(field: QualityField) -> float | Get Quality Value | moved to Settings | Effective value; the enum removes the "unknown field returns 0" case. |
| settings.autoQuality | autoQuality() -> Bool | Engine::Settings::Graphics::isAutoQuality | isAutoQuality() -> bool | Get Auto Quality | moved to Settings | The governor holding the target fps is active; only in the exported game, false in the editor. |
| settings.setAutoQuality | setAutoQuality(enabled: Bool) -> Bool | Engine::Settings::Graphics::setAutoQuality | setAutoQuality(enabled: bool) -> bool | Set Auto Quality | moved to Settings | False + warning in the editor. Turning on drops the player's preset (single values stay); choosing a level turns it off. |
| settings.autoQualityLevel | autoQualityLevel() -> QualityLevel | Engine::Settings::Graphics::autoQualityLevel | autoQualityLevel() -> QualityLevel | Get Auto Quality Level | moved to Settings | The level the governor currently runs at; Custom when auto quality is off. |
| hardware.recommendedPreset | recommendedPreset() -> String | Engine::Settings::Graphics::recommendedLevel | recommendedLevel() -> QualityLevel | Get Recommended Quality Preset | moved to Settings | Hardware-based; never returns Custom. Row stays in Platform.md (Hardware). Was Rendering::Quality::recommendedLevel. |
| hardware.recommendedPresetReason | recommendedPresetReason() -> String | Engine::Settings::Graphics::recommendedLevelReason | recommendedLevelReason() -> String | Get Recommended Preset Reason | moved to Settings | Explains the recommendation above. |
| settings.qualityPresetNames | qualityPresetNames() -> String[] | n/a | n/a | Quality Preset Names | remove | Obsolete: QualityLevel is an enum, languages enumerate it. |
| settings.qualityFields | qualityFields() -> String[] | n/a | n/a | Quality Fields | remove | Obsolete once QualityField is an enum. |
| settings.engine | engineSettings() -> Ref | n/a | n/a | Get Engine Settings | remove | Fake singleton handle (0xE5000001, value never inspected). `Settings` is a plain module namespace. |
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
| settings.setVolume | setVolume(bus: P::String, volume: P::Float) -> void (exec) | Engine::Settings::Audio::setVolume | setVolume(bus: AudioBus, volume: float) -> void | Set Bus Volume | moved to Settings | Player layer only. Linear gain clamped 0..2 (1 = as authored, >1 boost); non-finite is refused with a warning. Applies live; persisted by `Settings::save()`. Log prefix "settings.setVolume:" must be renamed. Was Audio::Mixer::setVolume. |
| settings.volume | volume(bus: P::String) -> volume: P::Float (pure) | Engine::Settings::Audio::volume | volume(bus: AudioBus) -> float | Get Bus Volume | moved to Settings | The player's value, else the project's own value for that bus (1 if unknown). Does not include the runtime layer. |
| n/a (new) | n/a | Engine::Settings::Audio::buses | buses() -> List<AudioBus> | Get Audio Buses | new | The project's buses from `AudioBusConfig`, Master first. Feeds menu sliders and the HorizonCode dropdown. |

## Display

The player's choice, not application-window control. `Platform::Window` keeps the window functions (size, title, minimise, maximise) and the editor's own fullscreen handling.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.setVSync | setVSync(enabled: Bool) | Engine::Settings::Display::setVSync | setVSync(enabled: bool) -> void | Set VSync | moved to Settings | Applied at once, persisted by `Settings::save()`; the editor preview only remembers it. Was Rendering::Display::setVSync. |
| app.vsync | vsync() -> Bool | Engine::Settings::Display::isVSyncEnabled | isVSyncEnabled() -> bool | Get VSync | moved to Settings | Player's choice, else the exported project setting. |
| app.setFullscreen | setFullscreen(fullscreen: Bool) -> void, exec | Engine::Settings::Display::setFullscreen | setFullscreen(fullscreen: bool) -> void | Set Fullscreen | moved to Settings | Player choice, applied at once, persisted by `Settings::save()`; the editor preview only remembers it. Was Platform::Window::setFullscreen. |
| app.isFullscreen | isFullscreen() -> Bool | Engine::Settings::Display::isFullscreen | isFullscreen() -> bool | Is Fullscreen | moved to Settings | Player's choice, else the application's own state. |
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float | n/a | n/a | n/a | remove | Renderer-internal host hook; stays in `HE::`. The player's render scale is the `RenderResolution` area / `renderScale` field in Graphics. |

## Controls

The player's persisted stick choices. Each is optional in the store: unset means the project's value.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.setStickDeadzone | setStickDeadzone(deadzone:Float) -> void, exec | Engine::Settings::Controls::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Set Stick Deadzone | moved to Settings | 0..0.9 clamped, non-finite ignored, applied next frame, persisted by `Settings::save()`. Was Input::Gamepad::setStickDeadzone. |
| input.stickDeadzone | stickDeadzone() -> deadzone:Float, pure | Engine::Settings::Controls::stickDeadzone | stickDeadzone() -> float | Get Stick Deadzone | moved to Settings | Player's value, else the project default (0.15). |
| camera.setStickSensitivityScale | setStickSensitivityScale(scale:Float) -> void, exec | Engine::Settings::Controls::setStickLookSensitivity | setStickLookSensitivity(scale: float) -> void | Set Stick Look Sensitivity | moved to Settings | Multiplier on every camera rig's stick sensitivity, clamped 0.05..10, 1 = as designed. Persisted. |
| camera.stickSensitivityScale | stickSensitivityScale() -> scale:Float, pure | Engine::Settings::Controls::stickLookSensitivity | stickLookSensitivity() -> float | Get Stick Look Sensitivity | moved to Settings | 1 when never chosen. |
| camera.setStickInvertY | setStickInvertY(invert:Bool) -> void, exec | Engine::Settings::Controls::setStickLookInvertY | setStickLookInvertY(invert: bool) -> void | Set Invert Stick Look | moved to Settings | Overrides every rig's own Invert Stick Y once set; persisted. Separate from any mouse invert-Y. |
| camera.stickInvertY | stickInvertY() -> invert:Bool, pure | Engine::Settings::Controls::isStickLookInvertY | isStickLookInvertY() -> bool | Get Invert Stick Look | moved to Settings | False until chosen; cannot tell unset from false. |
| cabi:HeInputServices.setStickDeadzone | setStickDeadzone(host, float) -> void | Engine::Settings::Controls::setStickDeadzone | n/a | n/a | remove | C ABI removed; merged into `Settings::Controls::setStickDeadzone`. Row stays in Input.md. |
| cabi:HeInputServices.stickDeadzone | stickDeadzone(host) -> float | Engine::Settings::Controls::stickDeadzone | n/a | n/a | remove | C ABI removed; merged into `Settings::Controls::stickDeadzone`. |
| cabi:he::input::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Engine::Settings::Controls::setStickDeadzone | n/a | n/a | remove | C ABI wrapper; merged. |
| cabi:he::input::stickDeadzone | stickDeadzone() -> float | Engine::Settings::Controls::stickDeadzone | n/a | n/a | remove | C ABI wrapper; merged. |

## New enums

Public enums live in `Engine::Settings` (header of the owning submodule), PascalCase values.

- `QualityLevel` (Graphics): Low, Medium, High, Ultra, Custom (ints 0..4 as HE::QualityLevel; Custom is read-only, setters treat it as a no-op).
- `QualitySetting` (Graphics): Overall, Shadows, AntiAliasing, RenderResolution, AmbientOcclusion, Reflections, GlobalIllumination, RayTracedReflections, Textures, Materials, **VFX**.
  - **VFX is new** (owner decision): particles, weather particles and trails. It is a quality area like the others, with its own fields. It needs a new entry in `HE::QualitySetting` (QualitySettings.h:236) and a `kQualitySettingCount` bump to 11.
  - Its fields (particle budget and the like) are to be listed with the other `QualityField` members when the enum is generated; the old API has none for VFX, so it adds fields rather than renaming any.
- `QualityField` (Graphics): one value per `HE::qualityFieldName(i)` (QualitySettings.h:202), generated 1:1; known members include textureQuality, shadowResolution, antiAliasing, renderScale, giEnabled. The full list is dumped at implementation time.
- `AudioBus` (Audio): handle, not an enum. `AudioBus::Master` built in, plus the project's buses from `AudioBusConfig`. In HorizonCode it is a dropdown over the project's bus list.

## Handles (member functions)

- `AudioBus`: `bus.setVolume(volume)` ⇐ `Settings::Audio::setVolume(bus, volume)`; `bus.volume()` ⇐ `Settings::Audio::volume(bus)`. `Settings::Audio::buses()` and `AudioBus::Master` stay static.

No other function in this module takes a handle as its first parameter.

## Open questions for the owner

1. `QualityField`: confirm generating the enum 1:1 from `HE::qualityFieldName` (including the new VFX fields), or drop `setValue` / `value` and keep only `setLevel` per area. **Recommendation:** generate it 1:1, because the single values are what a custom options menu sliders need and the generator costs nothing.
2. Fullscreen has two doors: `Settings::Display::setFullscreen` (the player's saved choice) and the `Platform::Window` window functions. Should `Window` keep a fullscreen setter for non-player use (editor, tools)? **Recommendation:** keep `Window` without fullscreen for games; the game's fullscreen goes only through `Settings::Display`, and the editor uses the HE-internal function.
3. Mouse look sensitivity and invert Y do not exist today. Add `Settings::Controls::setMouseLookSensitivity` / `setMouseLookInvertY` parallel to the stick rows? **Recommendation:** yes, as a follow-up after step 3, since every shipped game needs them and the store already has the pattern.
4. Display has no render-scale row of its own (it is `QualityField::renderScale` / `RenderResolution`). Add `Display::setResolution` / window size or keep it out? **Recommendation:** keep it out; window size stays `Platform::Window`, render scale stays in Graphics.
5. `Settings::Audio::volume(bus)` returns the player layer only. Should there also be a read of the product of the three layers (what the player hears)? **Recommendation:** add `Audio::Mixer::effectiveVolume(bus)` in the Audio module rather than here.

## Owner answers (2026-12-01)

- **Q3 (mouse look sensitivity and invert Y):** yes, as a follow-up after the rework. It is recorded in README "Follow-ups" so it is not forgotten.
- **Q4 (resolution):** add `Settings::Display::setWindowMode(WindowMode {Windowed, Borderless, Fullscreen})` / `windowMode()`.
  - Also add `setResolution(DisplayResolution)`, `resolution()` and `availableResolutions() -> List<DisplayResolution>`. A `DisplayResolution` is width, height and refresh rate, taken from the display's modes.
  - The resolution applies only in exclusive `Fullscreen`. In Windowed and Borderless it is ignored and `resolution()` reports the window's own size.
  - The output resolution counts as 100 %. The render resolution is the output resolution × `renderScale`.
  - Today the engine has no exclusive fullscreen: `Window.cpp:477` uses `SDL_SetWindowFullscreen` without a display mode, which is desktop fullscreen. Exclusive mode needs `SDL_SetWindowFullscreenMode` with the chosen mode.
  - `setFullscreen(bool)` merges into `setWindowMode`.
- **Q11 (render scale):** own functions `Settings::Graphics::setRenderScale(float)` / `renderScale()` instead of going through `setValue(QualityField::renderScale)`. The field stays the storage underneath.
