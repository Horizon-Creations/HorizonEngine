# Engine::Rendering — API inventory (Thema 360)

Inventory of every old script/registry/host function that lands in the Rendering module: Camera, Material, Effects, Quality, Upscaling, FrameGeneration, LowLatency, Display. C++ is `Engine::Rendering::<Submodule>::fn`, header `<Engine/Rendering/<Submodule>.h>`, Lua/Python `horizon.rendering.<submodule>.fn`.

Conventions applied in this module: getters are plain nouns or is/has (no `get`), setters `setX`; every closed string/int set is an enum; the "settings.*" group is split by topic and disappears; upscalers, particle emitters and camera shakes are object handles; host-only hooks (`cpp:HE::api::settings::*For`, `tickAutoQuality`, ...) stay engine-internal in `HE::` and are not part of `Engine::`. Where the same old id appears in several rows (Lua/Python/C++ twins), each row is one proposal; all merge into the registry survivor.

## Camera

All functions act on the world's main camera (isMain, else first CameraComponent); rig functions are silent no-ops / zero getters without a CameraRigComponent. Pose is the camera entity's LOCAL transform, rotation Euler degrees.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| camera.getPosition | getPosition() -> Vec3 | Engine::Rendering::Camera::position | position() -> Vec3 | Get Camera Position | rename | Local, parent-relative position of the main camera. |
| camera.setPosition | setPosition(position: Vec3) | Engine::Rendering::Camera::setPosition | setPosition(position: Vec3) -> void | Set Camera Position | keep | Overridden by the rig while a rig is active. |
| camera.getRotation | getRotation() -> Vec3 | Engine::Rendering::Camera::rotation | rotation() -> Vec3 | Get Camera Rotation | rename | Euler degrees, local. |
| camera.setRotation | setRotation(rotation: Vec3) | Engine::Rendering::Camera::setRotation | setRotation(rotation: Vec3) -> void | Set Camera Rotation | keep | Euler degrees; overridden by the rig. |
| camera.getFov | getFov() -> degrees: float | Engine::Rendering::Camera::fov | fov() -> float | Get Camera FOV | rename | Vertical FOV, degrees; 0 without camera. kickFov does not change it. |
| camera.setFov | setFov(degrees: float) | Engine::Rendering::Camera::setFov | setFov(degrees: float) -> void | Set Camera FOV | keep | Not clamped (as today). |
| camera.setRigMode | setRigMode(mode: Int) | Engine::Rendering::Camera::setRigMode | setRigMode(mode: CameraRigMode) -> void | Set Camera Mode | rename | Old impl: 0 FirstPerson, any other int ThirdPerson. Enum removes the fallback. |
| camera.getRigMode | getRigMode() -> Int | Engine::Rendering::Camera::rigMode | rigMode() -> CameraRigMode | Get Camera Mode | rename | FirstPerson without a rig (ambiguous; see open questions). |
| camera.setRigTarget | setRigTarget(entity: Int) | Engine::Rendering::Camera::setRigTarget | setRigTarget(entity: Entity) -> void | Set Camera Target | rename | Null/invalid Entity resets to "follow the possessed player". No getter exists: add `rigTarget() -> Entity`. |
| camera.setArmLength | setArmLength(length: float) | Engine::Rendering::Camera::setArmLength | setArmLength(length: float) -> void | Set Camera Distance | keep | Metres, not clamped; third person only. |
| camera.getArmLength | getArmLength() -> length: float | Engine::Rendering::Camera::armLength | armLength() -> float | Get Camera Distance | rename | 0 without a rig. |
| camera.setTargetYawMode | setTargetYawMode(mode: Int) | Engine::Rendering::Camera::setTargetYawMode | setTargetYawMode(mode: CameraTargetYawMode) -> void | Set Target Rotation Mode | rename | Old impl: 0 Free, 2 FollowSmoothed, else Follow. CameraRigComponent::TargetYaw is serialized as uint8_t, append-only: keep value order Free=0, Follow=1, FollowSmoothed=2. |
| camera.getTargetYawMode | getTargetYawMode() -> Int | Engine::Rendering::Camera::targetYawMode | targetYawMode() -> CameraTargetYawMode | Get Target Rotation Mode | rename | Free without a rig. |
| camera.getRigYaw | getRigYaw() -> degrees: float | Engine::Rendering::Camera::rigYaw | rigYaw() -> float | Get Camera Yaw | rename | Degrees; 0 without a rig. |
| camera.getRigPitch | getRigPitch() -> degrees: float | Engine::Rendering::Camera::rigPitch | rigPitch() -> float | Get Camera Pitch | rename | Degrees; 0 without a rig. |
| camera.addYawPitch | addYawPitch(deltaYaw: float, deltaPitch: float) | Engine::Rendering::Camera::addYawPitch | addYawPitch(deltaYaw: float, deltaPitch: float) -> void | Turn Camera | keep | Adds degrees; yaw unclamped, pitch clamped to rig limits. |
| camera.setLagEnabled | setLagEnabled(enabled: bool) | Engine::Rendering::Camera::setLagEnabled | setLagEnabled(enabled: bool) -> void | Set Camera Lag | keep | Runtime only, not saved. Default off. |
| camera.getLagEnabled | getLagEnabled() -> bool | Engine::Rendering::Camera::isLagEnabled | isLagEnabled() -> bool | Get Camera Lag | rename | is-prefix for the bool getter. |
| camera.setLagSpeeds | setLagSpeeds(position: float, rotation: float) | Engine::Rendering::Camera::setLagSpeeds | setLagSpeeds(position: float, rotation: float) -> void | Set Camera Lag Speeds | keep | Both clamped >= 0; 0 = never catches up. |
| camera.snapRig | snapRig() | Engine::Rendering::Camera::snapRig | snapRig() -> void | Snap Camera | keep | Next frame placed exactly (teleport/respawn/cut). |
| camera.playShake | playShake(positionAmplitude, rotationAmplitude, frequency, duration: float) -> handle: Int | Engine::Rendering::Camera::playShake | playShake(positionAmplitude: float, rotationAmplitude: float, frequency: float, duration: float) -> CameraShake | Play Camera Shake | keep | Returns a CameraShake handle instead of an int (invalid handle when no rig). duration <= 0 runs until stopped. |
| camera.stopShake | stopShake(handle: Int) | Engine::Rendering::Camera::CameraShake::stop | CameraShake.stop() -> void | Stop Camera Shake | merge | merge into the CameraShake handle method `stop()`; no free stopShake(int). Handle also gets `isPlaying() -> bool`. |
| camera.stopAllShakes | stopAllShakes() | Engine::Rendering::Camera::stopAllShakes | stopAllShakes() -> void | Stop All Camera Shakes | keep | Ends every shake. |
| camera.kickFov | kickFov(degrees, attack, hold, decay: float) | Engine::Rendering::Camera::kickFov | kickFov(degrees: float, attack: float, hold: float, decay: float) -> void | Kick Camera FOV | keep | Additive, negative zooms in; never touches fovDegrees. |
| camera.blendTo | blendTo(camera: Int, seconds: float, curve: Int) | Engine::Rendering::Camera::blendTo | blendTo(camera: Entity, seconds: float, curve: CameraBlendCurve) -> void | Blend To Camera | keep | Param type Entity; curve enum replaces magic int (old fallback for unknown int was SmoothStep). seconds <= 0 is a cut; target needs its own rig or it is a cut. |
| camera.isBlending | isBlending() -> bool | Engine::Rendering::Camera::isBlending | isBlending() -> bool | Is Camera Blending | keep | World-wide, not per rig. |

## Material

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| material.getParam | getParam(entity: Int, name: String) -> Color | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | keep | Survivor for all getMaterialParam rows. Scalars/Vec3 travel as Color (vec4). Reads the material ASSET value, not the entity's Details override. Zero vec4 on failure (cannot tell missing from zero). |
| material.setParam | setParam(entity: Int, name: String, value: Color) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | keep | Survivor for all setMaterialParam rows. Writes the SHARED material asset (all entities using it); false when no material / undeclared param. Group `material` must be script-exposed (not in isScriptGroup today). |
| lua:setMaterialParam | horizon.setMaterialParam(id, name, x, y=0, z=0, w=0) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge | merge into Material::setParam. Lua loses the optional 1..3 component form unless the Color reader defaults missing components to 0. |
| lua:getMaterialParam | horizon.getMaterialParam(id, name) -> x,y,z,w | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge | merge into Material::param. |
| lua:setMaterialParam | horizon.setMaterialParam(entityId, name, x, y?, z?, w?) -> bool (ScriptContext.cpp 641-1280) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge | Same duplicate as the row above, second occurrence; merge into Material::setParam. |
| lua:getMaterialParam | horizon.getMaterialParam(entityId, name) -> x,y,z,w (ScriptContext.cpp 641-1280) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge | Second occurrence; merge into Material::param. |
| python:setMaterialParam | setMaterialParam(entity, name, x, y=0, z=0, w=0) -> bool (PyScriptBackend.cpp 1-580) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge | merge into Material::setParam; the flat shim is the only Python door today, so the `material` group must be exposed. |
| python:getMaterialParam | getMaterialParam(entity, name) -> (x,y,z,w) (PyScriptBackend.cpp 1-580) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge | merge into Material::param. |
| python:setMaterialParam | setMaterialParam(entity, name, x[, y,z,w]) -> bool (PyScriptBackend.cpp 581-1160) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge | Second occurrence; merge into Material::setParam. |
| python:getMaterialParam | getMaterialParam(entity, name) -> (x,y,z,w) (PyScriptBackend.cpp 581-1160) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge | Second occurrence; merge into Material::param. |
| cpp:ScriptApi::setMaterialParam | setMaterialParam(world, content, entityId: uint32_t, name, value: vec4) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge | Internal helper behind the registry row; world/content come from the engine scope, not the signature. Vec4 becomes Color for one signature. |
| cpp:ScriptApi::getMaterialParam | getMaterialParam(world, content, entityId, name) -> vec4 | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge | Internal helper; merge into Material::param. |

## Effects

Four particle rows become one handle `Engine::Rendering::Effects::ParticleEmitter`, obtained with the new `Effects::particleEmitter(entity: Entity) -> ParticleEmitter` (no old row). The handle avoids the ambiguity with trails (`play` would collide) and avoids prefixed free-function names.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| particle.play | play(entity: Int) | Engine::Rendering::Effects::ParticleEmitter::play | ParticleEmitter.play() -> void | Play Effect | rename | Restarts (emitted=0, stopping=false); live particles are kept. |
| particle.stop | stop(entity: Int) | Engine::Rendering::Effects::ParticleEmitter::stop | ParticleEmitter.stop() -> void | Stop Effect | rename | Soft stop: no new emission, live particles finish. |
| particle.burst | burst(entity: Int, count: Int) -> Int | Engine::Rendering::Effects::ParticleEmitter::burst | ParticleEmitter.burst(count: int) -> int | Burst Particles | rename | Returns the number actually emitted (<= count, pool limit); count <= 0 returns 0. A burst un-stops the emitter. |
| particle.isPlaying | isPlaying(entity: Int) -> Bool | Engine::Rendering::Effects::ParticleEmitter::isPlaying | ParticleEmitter.isPlaying() -> bool | Is Effect Playing | rename | True while emitting or particles alive. Stays silent without an emitter. |

## Display

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.setVSync | setVSync(enabled: Bool) | Engine::Rendering::Display::setVSync | setVSync(enabled: bool) -> void | Set VSync | rename | Moved out of App. Player setting applied at once; persisted by Quality::saveSettings; editor preview only remembers. |
| app.vsync | vsync() -> Bool | Engine::Rendering::Display::isVSyncEnabled | isVSyncEnabled() -> bool | Get VSync | rename | Player's choice, else exported setting. |
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float (EngineApi.h 2176-2610) | Engine::Rendering::Display::effectiveRenderScale | n/a | n/a | remove | Renderer-internal host hook; stays in `HE::` (not public). Script-facing renderScale()/setRenderScale are not in this inventory. |
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float (PlayerSettings.cpp) | Engine::Rendering::Display::effectiveRenderScale | n/a | n/a | remove | Same function, implementation row; engine-internal. |

## Quality

`settings.qualityPreset` equals `QualityLevel` of `QualitySetting::Overall`, so the preset rows merge into `level`/`setLevel`. The by-name regulator pair stays as typed `QualityField`. `settings.save/load/resetToDefaults` cover volume + quality + stick values; kept here as `saveSettings`/`loadSettings`/`resetSettings` (NEW-SUBMODULE alternative: Storage::PlayerSettings, see open questions).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.save | save() -> Bool | Engine::Rendering::Quality::saveSettings | saveSettings() -> bool | Save Settings | keep | NEW-SUBMODULE: Storage::PlayerSettings candidate (also persists volume, vsync, stick values). Writes prefs key "settings"; false without sandbox; removes the key when nothing is chosen. |
| settings.resetToDefaults | resetToDefaults() | Engine::Rendering::Quality::resetSettings | resetSettings() -> void | Reset Settings | rename | NEW-SUBMODULE: Storage::PlayerSettings candidate. Back to project values, applied at once, not saved until saveSettings(). |
| cpp:HE::api::settings::load | load() -> bool (host) | Engine::Rendering::Quality::loadSettings | loadSettings() -> bool | n/a | rename | Counterpart of saveSettings; host calls it at startup. Same placement question as save. Bad JSON logs a warning and starts from project values (false). |
| settings.setQualityPreset | setQualityPreset(preset: String) -> Bool | Engine::Rendering::Quality::setLevel | setLevel(QualitySetting::Overall, level: QualityLevel) -> bool | Set Quality Preset | merge | merge into Quality::setLevel(Overall, level). Side effects kept: clears single values, turns auto quality off, restarts the governor. Custom is a no-op returning true. |
| settings.qualityPreset | qualityPreset() -> String | Engine::Rendering::Quality::level | level(QualitySetting::Overall) -> QualityLevel | Get Quality Preset | merge | merge into Quality::level(Overall). Custom when single values deviate. |
| settings.qualityPresetNames | qualityPresetNames() -> String[] | n/a | n/a | Quality Preset Names | remove | Obsolete: QualityLevel is an enum, languages enumerate it. |
| settings.setQualityValue | setQualityValue(field: String, value: float) -> Bool | Engine::Rendering::Quality::setValue | setValue(field: QualityField, value: float) -> bool | Set Quality Value | keep | Normalised and clamped per field, bools 0/1; non-finite rejected. Applies at once; does not clear preset/auto. Fine-grained complement to setLevel. |
| settings.qualityValue | qualityValue(field: String) -> float | Engine::Rendering::Quality::value | value(field: QualityField) -> float | Get Quality Value | keep | Effective value; the enum removes the "unknown field returns 0" case. |
| settings.qualityFields | qualityFields() -> String[] | n/a | n/a | Quality Fields | remove | Obsolete once QualityField is an enum. |
| settings.engine | engineSettings() -> Ref | n/a | n/a | Get Engine Settings | remove | Fake singleton handle (0xE5000001, value never inspected). Quality is a plain module namespace. |
| settings.qualityLevel | qualityLevel(setting: QualitySetting) -> QualityLevel | Engine::Rendering::Quality::level | level(setting: QualitySetting) -> QualityLevel | Get Quality Level | keep | Survivor of qualityOf and qualityPreset. Promote HE::QualitySetting/QualityLevel to public enums. Out-of-range setting: warn, Custom. |
| settings.setQualityLevel | setQualityLevel(setting: QualitySetting, level: QualityLevel) -> Bool | Engine::Rendering::Quality::setLevel | setLevel(setting: QualitySetting, level: QualityLevel) -> bool | Set Quality Level | keep | Survivor of setQualityOf and setQualityPreset. Non-Overall copies only that area's fields; Custom is a no-op true. |
| settings.qualityOf | qualityOf(settings: Ref, setting: QualitySetting) -> QualityLevel | Engine::Rendering::Quality::level | n/a | Get Quality Of | merge | merge into Quality::level; duplicate with a dummy Ref first argument. |
| settings.setQualityOf | setQualityOf(settings: Ref, setting, level) -> Bool | Engine::Rendering::Quality::setLevel | n/a | Set Quality Of | merge | merge into Quality::setLevel; same dummy Ref. |
| settings.autoQuality | autoQuality() -> Bool | Engine::Rendering::Quality::isAutoEnabled | isAutoEnabled() -> bool | Get Auto Quality | rename | Governor holding target fps is active; only in the exported game. |
| settings.setAutoQuality | setAutoQuality(enabled: Bool) -> Bool | Engine::Rendering::Quality::setAutoEnabled | setAutoEnabled(enabled: bool) -> bool | Set Auto Quality | rename | False + warning in the editor. Turning on drops the player's preset (single values stay); choosing a preset turns it off. |
| settings.autoQualityLevel | autoQualityLevel() -> QualityLevel | Engine::Rendering::Quality::autoLevel | autoLevel() -> QualityLevel | Get Auto Quality Level | rename | Custom when auto quality is off. |
| cpp:HE::api::settings::tickAutoQuality | tickAutoQuality(realFrameSeconds: float) (EngineApi.h) | n/a | n/a | n/a | remove | Host glue called by GameApplication per frame; stays `HE::` internal, not `Engine::`. |
| cpp:HE::api::settings::tickAutoQuality | tickAutoQuality(realFrameSeconds: float) (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Same function (implementation row); engine-internal. |

## Upscaling

Per-feature handles `Engine::Rendering::Upscaling::{DLSS, FSR, XeSS, MetalFX}`, each: `isAvailable() -> bool`, `availableModes() -> <X>Mode[]`, `setMode(<X>Mode)`, `mode() -> <X>Mode`, `availableFrameGenerationModes() -> FrameGenerationMode[]`. Handles are obtained as `Upscaling::dlss()`, `fsr()`, `xess()`, `metalFX()` (new, no old row). Which upscaler is active is `Upscaling::active()` / `setActive(Upscaler)` (`Upscaler` is a selection enum, not a mode enum). No shared mode enum.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.upscalers | upscalers() -> String[] | Engine::Rendering::Upscaling::availableUpscalers | availableUpscalers() -> Upscaler[] | Available Upscalers | rename | Off first, then the supported ones. |
| settings.isUpscalerAvailable | isUpscalerAvailable(name: String) -> Bool | Engine::Rendering::Upscaling::{DLSS,FSR,XeSS,MetalFX}::isAvailable | isAvailable() -> bool | Is Upscaler Available | merge | merge into the handles' isAvailable(). HorizonCode keeps a node taking Upscaler (Off always available). |
| settings.setUpscaler | setUpscaler(name: String) | Engine::Rendering::Upscaling::setActive | setActive(upscaler: Upscaler) -> void | Set Upscaler | rename | Unavailable choice ignored with a warning. Persisted; switching can lower the effective frame generation maximum. |
| settings.upscaler | upscaler() -> String | Engine::Rendering::Upscaling::active | active() -> Upscaler | Get Upscaler | rename | The EFFECTIVE upscaler (Off when the stored choice cannot run here). |
| settings.upscalerModes | upscalerModes() -> String[] | Engine::Rendering::Upscaling::{DLSS,FSR,XeSS,MetalFX}::availableModes | availableModes() -> DLSSMode[] / FSRMode[] / XeSSMode[] / MetalFXMode[] | Available Upscaler Modes | merge | merge into the handles' availableModes(). Backends without render scale offer only NativeAA. |
| settings.setUpscalerMode | setUpscalerMode(mode: String) | Engine::Rendering::Upscaling::{DLSS,FSR,XeSS,MetalFX}::setMode | setMode(mode: DLSSMode / FSRMode / XeSSMode / MetalFXMode) -> void | Set Upscaler Mode | merge | merge into handle setMode(). Changes render scale; persisted. Needs per-upscaler mode storage (today ONE string shared by all). |
| settings.upscalerMode | upscalerMode() -> String | Engine::Rendering::Upscaling::{DLSS,FSR,XeSS,MetalFX}::mode | mode() -> DLSSMode / FSRMode / XeSSMode / MetalFXMode | Get Upscaler Mode | merge | merge into handle mode(). Default: mode nearest the project render scale. |
| cpp:HE::api::settings::aaMethodFor | aaMethodFor(configuredMethod: int) -> int (EngineApi.h) | n/a | n/a | n/a | remove | Renderer-internal (HE::AAMethod); stays `HE::`. Not scripted. |
| cpp:HE::api::settings::upscalerNameOf | upscalerNameOf(aaMethod: int) -> const char* (EngineApi.h) | n/a | n/a | n/a | remove | Internal AAMethod to Upscaler mapping; disappears with the Upscaler enum, stays `HE::`. |
| cpp:HE::api::settings::aaMethodFor | aaMethodFor(configuredMethod: int) -> int (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Implementation row of the same hook; engine-internal. |
| cpp:HE::api::settings::upscalerNameOf | upscalerNameOf(aaMethod: int) -> const char* (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Implementation row of the same hook; engine-internal. |

## FrameGeneration

Frame generation depends on the active upscaler (FSR/MetalFX/DLSS/XeSS); set the upscaler first. `Upscaling::<X>::availableFrameGenerationModes()` delegates to the same limits. Dynamic multi frame generation is DLSS-only but stays here as flags.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.frameGenerationModes | frameGenerationModes() -> Int[] | Engine::Rendering::FrameGeneration::availableModes | availableModes() -> FrameGenerationMode[] | Available Frame Generation Modes | rename | X2..max of the active upscaler (kFrameGenMax = 6); excludes Off; empty when upscaler is Off. |
| settings.isFrameGenerationAvailable | isFrameGenerationAvailable() -> Bool | Engine::Rendering::FrameGeneration::isAvailable | isAvailable() -> bool | Is Frame Generation Available | rename | True when availableModes() is non-empty. |
| settings.setFrameGeneration | setFrameGeneration(multiplier: Int) | Engine::Rendering::FrameGeneration::setMode | setMode(mode: FrameGenerationMode) -> void | Set Frame Generation | rename | Mode above the available maximum is ignored with a warning. Persisted. |
| settings.frameGeneration | frameGeneration() -> Int | Engine::Rendering::FrameGeneration::mode | mode() -> FrameGenerationMode | Get Frame Generation | rename | Effective mode; Off when the stored one exceeds the current maximum. |
| settings.isFrameGenerationDynamicAvailable | isFrameGenerationDynamicAvailable() -> Bool | Engine::Rendering::FrameGeneration::isDynamicAvailable | isDynamicAvailable() -> bool | Is Dynamic Frame Generation Available | rename | DLSS active and the GPU reports dynamic MFG (RTX 50). |
| settings.setFrameGenerationDynamic | setFrameGenerationDynamic(dynamic: Bool) | Engine::Rendering::FrameGeneration::setDynamic | setDynamic(dynamic: bool) -> void | Set Dynamic Frame Generation | rename | Chosen mode is the per-frame maximum. Ignored with a warning when unavailable. |
| settings.frameGenerationDynamic | frameGenerationDynamic() -> Bool | Engine::Rendering::FrameGeneration::isDynamic | isDynamic() -> bool | Get Dynamic Frame Generation | rename | False where unavailable even if stored true. |

## LowLatency

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.lowLatencyModes | lowLatencyModes() -> String[] | Engine::Rendering::LowLatency::availableModes | availableModes() -> LowLatencyMode[] | Available Low Latency Modes | rename | Reflex GPU: Off/On/OnBoost; Anti-Lag 2 GPU: Off/On; otherwise empty. |
| settings.isLowLatencyAvailable | isLowLatencyAvailable() -> Bool | Engine::Rendering::LowLatency::isAvailable | isAvailable() -> bool | Is Low Latency Available | rename | Reflex or Anti-Lag 2 can run. |
| settings.setLowLatency | setLowLatency(mode: String) | Engine::Rendering::LowLatency::setMode | setMode(mode: LowLatencyMode) -> void | Set Low Latency | rename | Modes outside availableModes() ignored with a warning. With DLSS frame generation Reflex stays at least On. |
| settings.lowLatency | lowLatency() -> String | Engine::Rendering::LowLatency::mode | mode() -> LowLatencyMode | Get Low Latency | rename | Off where unsupported; default On where available; stored OnBoost reads On without Reflex. |
| cpp:HE::api::settings::lowLatencyModeFor | lowLatencyModeFor() -> int (EngineApi.h) | Engine::Rendering::LowLatency::mode | n/a | n/a | merge | merge into LowLatency::mode(); the renderer takes LowLatencyMode directly (no 0/1/2 int). Host-internal. |
| cpp:HE::api::settings::lowLatencyModeFor | lowLatencyModeFor() -> int (PlayerSettings.cpp) | Engine::Rendering::LowLatency::mode | n/a | n/a | merge | Implementation row of the same hook; merge into LowLatency::mode(). |

## New enums

All public enums live in `Engine::Rendering` (header of the owning submodule), PascalCase values.

- QualityLevel: Low, Medium, High, Ultra, Custom (ints 0..4 as HE::QualityLevel; Custom is read-only, setters treat it as a no-op)
- QualitySetting: Overall, Shadows, AntiAliasing, RenderResolution, AmbientOcclusion, Reflections, GlobalIllumination, RayTracedReflections, Textures, Materials
- QualityField: one value per HE::qualityFieldName(i) (QualitySettings.h:202), generated 1:1; known members include textureQuality, shadowResolution, antiAliasing, renderScale, giEnabled (full list to be dumped at implementation time)
- Upscaler: Off, FSR, DLSS, XeSS, MetalFX (selection only)
- DLSSMode: NativeAA, Quality, Balanced, Performance, UltraPerformance
- FSRMode: NativeAA, Quality, Balanced, Performance, UltraPerformance
- XeSSMode: NativeAA, Quality, Balanced, Performance, UltraPerformance
- MetalFXMode: NativeAA, Quality, Balanced, Performance, UltraPerformance
  (four separate enums, no shared one; today all share these five strings, scale per axis 1, 1/1.5, 1/1.7, 1/2, 1/3; trim per SDK where a mode does not exist)
- FrameGenerationMode: Off, X2, X3, X4, X5, X6 (Off = old multiplier 1; X3..X6 only DLSS multi frame generation; max from GraphicsSupport per upscaler, ceiling kFrameGenMax = 6)
- LowLatencyMode: Off, On, OnBoost (OnBoost NVIDIA Reflex only)
- CameraRigMode: FirstPerson, ThirdPerson
- CameraTargetYawMode: Free, Follow, FollowSmoothed (values 0, 1, 2; serialized uint8_t, append-only)
- CameraBlendCurve: Linear, SmoothStep, EaseOut (mirrors HE::BlendCurve)

New handle types: Camera::CameraShake (stop, isPlaying), Effects::ParticleEmitter (play, stop, burst, isPlaying), Upscaling::DLSS / FSR / XeSS / MetalFX.

## Moved to other modules

None. Rows that only touch Rendering from outside this inventory (not proposals here, listed so nobody loses them): `camera.setStickSensitivityScale`, `stickSensitivityScale`, `setStickInvertY`, `stickInvertY` (player look settings, better in Input::Gamepad), `app.setFullscreen` / `isFullscreen` (Platform::Window), `settings.setVolume` / `volume` (Audio::Mixer), `hardware.recommendedPreset*` (Rendering::Quality candidates).

## Open questions for the owner

1. Placement of `saveSettings` / `loadSettings` / `resetSettings`: they persist volume, vsync, fullscreen and stick values as well. Kept in Rendering::Quality; alternative is a NEW-SUBMODULE Storage::PlayerSettings (or Storage::Prefs). Which one?
2. Material::setParam mutates the shared material asset, while the Lua/Python flat shims suggest per-entity overrides and `param` reads the asset. Keep (document) or add a per-entity override pair? Also: should Color readers default missing components to 0 so Lua/Python `setParam(entity, name, x)` keeps working, or add Float/Vec2/Vec3 overloads?
3. Dynamic frame generation is DLSS-only; keep on FrameGeneration (`setDynamic`) or move to `DLSS::setDynamicFrameGeneration`?
4. Does every upscaler really support all five modes (NativeAA is DLAA / FSR native AA)? Per-vendor trimming of DLSSMode, FSRMode, XeSSMode, MetalFXMode must be checked in the renderer; per-upscaler mode storage replaces today's single shared mode string.
5. QualityField: confirm generating the enum 1:1 from HE::qualityFieldName, or drop setValue/value in favour of setLevel per area.
6. `Camera::rigMode()` returns FirstPerson without a rig (ambiguous). Add `Camera::hasRig() -> bool`? Also add `rigTarget() -> Entity` getter?
7. Camera functions all use the main camera. Add an explicit `Entity` overload / `Camera::main()` later?
8. Stick look settings (`camera.*Stick*`) were not in this module's proposals; confirm they go to Input::Gamepad.
9. `Display`: fullscreen (Platform::Window vs Display) and `renderScale`/`setRenderScale` script rows are not inventoried here; confirm the owner of fullscreen.
