# Engine::Rendering — API inventory (Thema 360)

Inventory of every old script/registry/host function that lands in the Rendering module: Camera, Material, Effects, Display and the technologies DLSS, FSR, XeSS, MetalFX (each with Upscaling, FrameGen, LowLatency where it exists). The Quality rows and the player VSync rows moved to Engine::Settings and are kept under "Moved to Engine::Settings". C++ is `Engine::Rendering::<Submodule>::fn`, header `<Engine/Rendering/<Submodule>.h>`, Lua/Python `horizon.rendering.<submodule>.fn`.

Conventions applied in this module: getters are plain nouns or is/has (no `get`), setters `setX`; every closed string/int set is an enum; the "settings.*" group is split by topic and disappears; upscalers, particle emitters and camera shakes are object handles; host-only hooks (`cpp:HE::api::settings::*For`, `tickAutoQuality`, ...) stay engine-internal in `HE::` and are not part of `Engine::`. Where the same old id appears in several rows (Lua/Python/C++ twins), each row is one proposal; all merge into the registry survivor.

## Camera

All functions act on the world's main camera (isMain, else first CameraComponent); rig functions are silent no-ops / zero getters without a CameraRigComponent. Pose is the camera entity's LOCAL transform, rotation Euler degrees.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| camera.getPosition | getPosition() -> Vec3 | Engine::Rendering::Camera::position | position() -> Vec3 | Get Camera Position | rename (done, step 4b) | Local, parent-relative position of the main camera. |
| camera.setPosition | setPosition(position: Vec3) | Engine::Rendering::Camera::setPosition | setPosition(position: Vec3) -> void | Set Camera Position | keep (done, step 4b) | Overridden by the rig while a rig is active. |
| camera.getRotation | getRotation() -> Vec3 | Engine::Rendering::Camera::rotation | rotation() -> Vec3 | Get Camera Rotation | rename (done, step 4b) | Euler degrees, local. |
| camera.setRotation | setRotation(rotation: Vec3) | Engine::Rendering::Camera::setRotation | setRotation(rotation: Vec3) -> void | Set Camera Rotation | keep (done, step 4b) | Euler degrees; overridden by the rig. |
| camera.getFov | getFov() -> degrees: float | Engine::Rendering::Camera::fov | fov() -> float | Get Camera FOV | rename (done, step 4b) | Vertical FOV, degrees; 0 without camera. kickFov does not change it. |
| camera.setFov | setFov(degrees: float) | Engine::Rendering::Camera::setFov | setFov(degrees: float) -> void | Set Camera FOV | keep (done, step 4b) | Not clamped (as today). |
| camera.setRigMode | setRigMode(mode: Int) | Engine::Rendering::Camera::setRigMode | setRigMode(mode: CameraRigMode) -> void | Set Camera Mode | rename (done, step 4b) | Old impl: 0 FirstPerson, any other int ThirdPerson. Enum removes the fallback. |
| new:Engine::Rendering::Camera::hasRig | n/a | Engine::Rendering::Camera::hasRig | hasRig() -> bool | Has Camera Rig | new (done, step 4b) | True when the main camera has a CameraRigComponent; disambiguates `rigMode()` (FirstPerson without a rig). Recommendation applied. |
| camera.getRigMode | getRigMode() -> Int | Engine::Rendering::Camera::rigMode | rigMode() -> CameraRigMode | Get Camera Mode | rename (done, step 4b) | FirstPerson without a rig (ambiguous; use `hasRig()`). |
| camera.setRigTarget | setRigTarget(entity: Int) | Engine::Rendering::Camera::setRigTarget | setRigTarget(entity: Entity) -> void | Set Camera Target | rename (done, step 4b) | Null/invalid Entity resets to "follow the possessed player". Getter is the new `rigTarget()` row. |
| new:Engine::Rendering::Camera::rigTarget | n/a | Engine::Rendering::Camera::rigTarget | rigTarget() -> Entity | Get Camera Target | new (done, step 4b) | The rig's explicit target; null Entity when it follows the possessed player or there is no rig. Recommendation applied. |
| camera.setArmLength | setArmLength(length: float) | Engine::Rendering::Camera::setArmLength | setArmLength(length: float) -> void | Set Camera Distance | keep (done, step 4b) | Metres, not clamped; third person only. |
| camera.getArmLength | getArmLength() -> length: float | Engine::Rendering::Camera::armLength | armLength() -> float | Get Camera Distance | rename (done, step 4b) | 0 without a rig. |
| (new) | | Engine::Rendering::Camera::setArmOffset | setArmOffset(offset: Vec3) -> void | Set Camera Shoulder Offset | add (world gaps) | Metres in CAMERA space (x right, y up, z back); third person only. |
| (new) | | Engine::Rendering::Camera::armOffset | armOffset() -> Vec3 | Get Camera Shoulder Offset | add (world gaps) | Zero without a rig. |
| (new) | | Engine::Rendering::Camera::setPivotOffset | setPivotOffset(offset: Vec3) -> void | Set Camera Pivot Offset | add (world gaps) | Metres from the target's origin in WORLD axes; not turned by the target. |
| (new) | | Engine::Rendering::Camera::pivotOffset | pivotOffset() -> Vec3 | Get Camera Pivot Offset | add (world gaps) | Zero without a rig. |
| camera.setTargetYawMode | setTargetYawMode(mode: Int) | Engine::Rendering::Camera::setTargetYawMode | setTargetYawMode(mode: CameraTargetYawMode) -> void | Set Target Rotation Mode | rename (done, step 4b) | Old impl: 0 Free, 2 FollowSmoothed, else Follow. CameraRigComponent::TargetYaw is serialized as uint8_t, append-only: keep value order Free=0, Follow=1, FollowSmoothed=2. |
| camera.getTargetYawMode | getTargetYawMode() -> Int | Engine::Rendering::Camera::targetYawMode | targetYawMode() -> CameraTargetYawMode | Get Target Rotation Mode | rename (done, step 4b) | Free without a rig. |
| camera.getRigYaw | getRigYaw() -> degrees: float | Engine::Rendering::Camera::rigYaw | rigYaw() -> float | Get Camera Yaw | rename (done, step 4b) | Degrees; 0 without a rig. |
| camera.getRigPitch | getRigPitch() -> degrees: float | Engine::Rendering::Camera::rigPitch | rigPitch() -> float | Get Camera Pitch | rename (done, step 4b) | Degrees; 0 without a rig. |
| camera.addYawPitch | addYawPitch(deltaYaw: float, deltaPitch: float) | Engine::Rendering::Camera::addYawPitch | addYawPitch(deltaYaw: float, deltaPitch: float) -> void | Turn Camera | keep (done, step 4b) | Adds degrees; yaw unclamped, pitch clamped to rig limits. |
| (new) | | Engine::Rendering::Camera::setRigRoll | setRigRoll(degrees: float) -> void | Set Camera Roll | add (world gaps) | About the line of sight; positive tips the camera's top to its left. Look input and the target's coupling do not see it. Saved with the rig (`cameraRig.roll`). |
| (new) | | Engine::Rendering::Camera::rigRoll | rigRoll() -> float | Get Camera Roll | add (world gaps) | Degrees; 0 without a rig. |
| camera.setLagEnabled | setLagEnabled(enabled: bool) | Engine::Rendering::Camera::setLagEnabled | setLagEnabled(enabled: bool) -> void | Set Camera Lag | keep (done, step 4b) | Runtime only, not saved. Default off. |
| camera.getLagEnabled | getLagEnabled() -> bool | Engine::Rendering::Camera::isLagEnabled | isLagEnabled() -> bool | Get Camera Lag | rename (done, step 4b) | is-prefix for the bool getter. |
| camera.setLagSpeeds | setLagSpeeds(position: float, rotation: float) | Engine::Rendering::Camera::setLagSpeeds | setLagSpeeds(position: float, rotation: float) -> void | Set Camera Lag Speeds | keep (done, step 4b) | Both clamped >= 0; 0 = never catches up. |
| camera.snapRig | snapRig() | Engine::Rendering::Camera::snapRig | snapRig() -> void | Snap Camera | keep (done, step 4b) | Next frame placed exactly (teleport/respawn/cut). |
| camera.playShake | playShake(positionAmplitude, rotationAmplitude, frequency, duration: float) -> handle: Int | Engine::Rendering::Camera::playShake | playShake(preset: ShakePreset) -> CameraShake | Play Camera Shake | rename (owner, nicer forms) (done, step 4b) | Public form takes a `ShakePreset` (Small, Medium, Large, Explosion; strengths final, backlog C) instead of four raw numbers. Returns a CameraShake handle instead of an int (invalid handle when no rig). The raw-number form (position amplitude, rotation amplitude, Hz, seconds; duration <= 0 runs until stopped) stays HE-internal, see the HE:: row below; the presets map onto it. |
| new:Engine::Rendering::Camera::playShake(asset) | none | Engine::Rendering::Camera::playShake | playShake(shake: Asset<CameraShake>) -> CameraShake | Play Camera Shake Asset | new (owner) (done, step 4b) | Overload taking an authored shake asset. `HE::AssetType::CameraShake` (chunk CSHK) holds one `HE::ShakeInstance`'s authored fields as JSON: position/rotation amplitude per axis, frequency, duration, blend in/out, seed (no curve; the envelope is the blends). Created in the Content Browser (New > Rendering > Camera Shake), edited in its own tab (`CameraShakePanel`). Registry row `Rendering.Camera.playShakeAsset` (cppCall `Engine::Rendering::Camera::playShakeAsset`, the overload's twin, since rows need distinct callees; scripts: `Engine.Rendering.Camera.playShakeAsset(path)`), pin `assetP("shake", CameraShake)`. |
| new:HE::Camera::playShakeRaw | none | HE::Camera::playShakeRaw | playShakeRaw(positionAmplitude: float, rotationAmplitude: float, frequency: float, duration: float) -> CameraShake | n/a | keep (internal) | The old raw-number form, engine-internal; implements the presets and the shake asset. Not public API. |
| camera.stopShake | stopShake(handle: Int) | Engine::Rendering::Camera::CameraShake::stop | CameraShake.stop() -> void | Stop Camera Shake | merge (done, step 4b) | merge into the CameraShake handle method `stop()`; no free stopShake(int). Handle also gets `isPlaying() -> bool`. |
| camera.stopAllShakes | stopAllShakes() | Engine::Rendering::Camera::stopAllShakes | stopAllShakes() -> void | Stop All Camera Shakes | keep (done, step 4b) | Ends every shake. |
| camera.kickFov | kickFov(degrees, attack, hold, decay: float) | Engine::Rendering::Camera::kickFov | kickFov(degrees: float, attack: float, hold: float, decay: float) -> void | Kick Camera FOV | keep (done, step 4b) | Additive, negative zooms in; never touches fovDegrees. |
| camera.blendTo | blendTo(camera: Int, seconds: float, curve: Int) | Engine::Rendering::Camera::blendTo | blendTo(camera: Entity, seconds: float, curve: CameraBlendCurve) -> void | Blend To Camera | keep (done, step 4b) | Param type Entity; curve enum replaces magic int (old fallback for unknown int was SmoothStep). seconds <= 0 is a cut; target needs its own rig or it is a cut. |
| camera.isBlending | isBlending() -> bool | Engine::Rendering::Camera::isBlending | isBlending() -> bool | Is Camera Blending | keep (done, step 4b) | World-wide, not per rig. |
| (new) | | Engine::Rendering::Camera::worldToScreen | worldToScreen(position: Vec3) -> { position: Vec2, isInFront: bool, isOnScreen: bool } | World To Screen | add (world gaps) | C++ `ScreenPoint`. 0..1 from the top left, past 0 and 1 outside; behind the camera the numbers stay on the side the point is on. Through the shown camera, FOV kick and orthographic included. |
| (new) | | Engine::Rendering::Camera::screenToRay | screenToRay(position: Vec2) -> { origin: Vec3, direction: Vec3 } | Screen To Ray | add (world gaps) | C++ `ScreenRay`; direction has length 1, zero without a camera. |

## Material

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| material.getParam | getParam(entity: Int, name: String) -> Color | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | keep (done, step 4b) | Survivor for all getMaterialParam rows. Scalars/Vec3 travel as Color (vec4). Reads the material ASSET value, not the entity's Details override. Zero vec4 on failure (cannot tell missing from zero). |
| material.setParam | setParam(entity: Int, name: String, value: Color) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | keep (done, step 4b) | Survivor for all setMaterialParam rows. Writes the SHARED material asset (all entities using it); false when no material / undeclared param. Group `material` must be script-exposed (not in isScriptGroup today). |
| lua:setMaterialParam | horizon.setMaterialParam(id, name, x, y=0, z=0, w=0) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge (done, step 4b) | merge into Material::setParam. Backlog C: the 1..3 component form is kept: a Color that is a row's LAST parameter takes 1..4 numbers in Lua and Python (missing components 0, as before), and any Color takes a table `{r, g, b, a}` / `{1, 0.5, 0}` or a Python sequence. |
| lua:getMaterialParam | horizon.getMaterialParam(id, name) -> x,y,z,w | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge (done, step 4b) | merge into Material::param. |
| lua:setMaterialParam | horizon.setMaterialParam(entityId, name, x, y?, z?, w?) -> bool (ScriptContext.cpp 641-1280) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge (done, step 4b) | Same duplicate as the row above, second occurrence; merge into Material::setParam. |
| lua:getMaterialParam | horizon.getMaterialParam(entityId, name) -> x,y,z,w (ScriptContext.cpp 641-1280) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge (done, step 4b) | Second occurrence; merge into Material::param. |
| python:setMaterialParam | setMaterialParam(entity, name, x, y=0, z=0, w=0) -> bool (PyScriptBackend.cpp 1-580) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge (done, step 4b) | merge into Material::setParam; the flat shim is the only Python door today, so the `material` group must be exposed. |
| python:getMaterialParam | getMaterialParam(entity, name) -> (x,y,z,w) (PyScriptBackend.cpp 1-580) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge (done, step 4b) | merge into Material::param. |
| python:setMaterialParam | setMaterialParam(entity, name, x[, y,z,w]) -> bool (PyScriptBackend.cpp 581-1160) | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge (done, step 4b) | Second occurrence; merge into Material::setParam. |
| python:getMaterialParam | getMaterialParam(entity, name) -> (x,y,z,w) (PyScriptBackend.cpp 581-1160) | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge (done, step 4b) | Second occurrence; merge into Material::param. |
| cpp:ScriptApi::setMaterialParam | setMaterialParam(world, content, entityId: uint32_t, name, value: vec4) -> bool | Engine::Rendering::Material::setParam | setParam(entity: Entity, name: String, value: Color) -> bool | Set Material Param | merge (done, step 4b) | Internal helper behind the registry row; world/content come from the engine scope, not the signature. Vec4 becomes Color for one signature. |
| cpp:ScriptApi::getMaterialParam | getMaterialParam(world, content, entityId, name) -> vec4 | Engine::Rendering::Material::param | param(entity: Entity, name: String) -> Color | Get Material Param | merge (done, step 4b) | Internal helper; merge into Material::param. |

## Effects

Four particle rows become one handle `Engine::Rendering::Effects::ParticleEmitter`, obtained with the new `Effects::particleEmitter(entity: Entity) -> ParticleEmitter` (no old row). The handle avoids the ambiguity with trails (`play` would collide) and avoids prefixed free-function names.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| particle.play | play(entity: Int) | Engine::Rendering::Effects::ParticleEmitter::play | ParticleEmitter.play() -> void | Play Effect | rename (done, step 4b) | Restarts (emitted=0, stopping=false); live particles are kept. |
| particle.stop | stop(entity: Int) | Engine::Rendering::Effects::ParticleEmitter::stop | ParticleEmitter.stop() -> void | Stop Effect | rename (done, step 4b) | Soft stop: no new emission, live particles finish. |
| particle.burst | burst(entity: Int, count: Int) -> Int | Engine::Rendering::Effects::ParticleEmitter::burst | ParticleEmitter.burst(count: int) -> int | Burst Particles | rename (done, step 4b) | Returns the number actually emitted (<= count, pool limit); count <= 0 returns 0. A burst un-stops the emitter. |
| particle.isPlaying | isPlaying(entity: Int) -> Bool | Engine::Rendering::Effects::ParticleEmitter::isPlaying | ParticleEmitter.isPlaying() -> bool | Is Effect Playing | rename (done, step 4b) | True while emitting or particles alive. Stays silent without an emitter. |
| (new) | | Engine::Rendering::Effects::ParticleEmitter::setRateScale | ParticleEmitter.setRateScale(scale: float) -> void | Set Effect Rate Scale | add (world gaps) | Factor on the authored rate, for this emitter alone: 1 as authored, 0 pauses the emission without ending a one-shot, negative or not finite = 0. Not saved. The three below alike. |
| (new) | | Engine::Rendering::Effects::ParticleEmitter::setSpeedScale | ParticleEmitter.setSpeedScale(scale: float) -> void | Set Effect Speed Scale | add (world gaps) | Particles born from now on. |
| (new) | | Engine::Rendering::Effects::ParticleEmitter::setSizeScale | ParticleEmitter.setSizeScale(scale: float) -> void | Set Effect Size Scale | add (world gaps) | Every particle at once, the live ones included. |
| (new) | | Engine::Rendering::Effects::ParticleEmitter::setLifetimeScale | ParticleEmitter.setLifetimeScale(scale: float) -> void | Set Effect Lifetime Scale | add (world gaps) | Particles born from now on. |

## Display

Only renderer-internal hooks remain here. The player's render scale is `Settings::Graphics::setRenderScale` / `renderScale`. The player's VSync rows moved to Engine::Settings::Display (see "Moved to Engine::Settings").

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float (EngineApi.h 2176-2610) | Engine::Rendering::Display::effectiveRenderScale | n/a | n/a | remove | Renderer-internal host hook; stays in `HE::` (not public). The script-facing render scale is `Engine::Settings::Graphics::setRenderScale` / `renderScale` (Settings.md, owner answer), not part of Rendering. |
| cpp:HE::api::settings::renderScaleFor | renderScaleFor(configuredScale: float) -> float (PlayerSettings.cpp) | Engine::Rendering::Display::effectiveRenderScale | n/a | n/a | remove | Same function, implementation row; engine-internal. |

## Technologies: Upscaling, FrameGen, LowLatency

Rendering is grouped by vendor technology: `Engine::Rendering::<DLSS|FSR|XeSS|MetalFX>::<Upscaling|FrameGen|LowLatency>`. A feature a technology does not have does not exist on it. Every feature has the same four functions: `isAvailable() -> bool`, `availableModes() -> List<XMode>`, `setMode(mode: XMode) -> void`, `mode() -> XMode`, with one enum per technology and feature. Lua/Python: `horizon.rendering.dlss.upscaling.setMode(...)` and so on. The settings are saved with `Engine::Settings::save()`.

| Technology | Upscaling | FrameGen | LowLatency |
|---|---|---|---|
| DLSS | `DLSSUpscalingMode`: Off, DLAA, Quality, Balanced, Performance, UltraPerformance | `DLSSFrameGenMode`: Off, X2..X6; plus `isDynamicAvailable()`, `setDynamic(bool)`, `isDynamic()` | `DLSSLowLatencyMode`: Off, On, OnBoost (NVIDIA Reflex) |
| FSR | `FSRUpscalingMode`: Off, NativeAA, Quality, Balanced, Performance, UltraPerformance | `FSRFrameGenMode`: Off, X2 | `FSRLowLatencyMode`: Off, On (AMD Anti-Lag 2) |
| XeSS | `XeSSUpscalingMode`: Off, NativeAA, Quality, Balanced, Performance, UltraPerformance | `XeSSFrameGenMode`: Off, X2 | `XeSSLowLatencyMode`: Off, On (Intel XeLL alone: D3D12, Intel GPU) |
| MetalFX | `MetalFXUpscalingMode`: Off, NativeAA, Quality, Balanced, Performance, UltraPerformance | `MetalFXFrameGenMode`: Off, X2 | none |

Rules (owner decision 6):
- Choosing a technology: `<Tech>::Upscaling::setMode(m)` with any `m` other than Off makes that technology the active one and switches the other technologies' Upscaling off. `Engine::Rendering::activeUpscaler() -> Upscaler` (`Off, DLSS, FSR, XeSS, MetalFX`) is read-only; there is no `setUpscaler`.
- `<Tech>::FrameGen::isAvailable()` is false unless that technology's upscaler is the active one.
- The old `Rendering::Upscaling`, `Rendering::FrameGeneration` and `Rendering::LowLatency` paths disappear.
- LowLatency is independent of the active upscaler (Reflex and Anti-Lag 2 work without one); `LowLatency::isAvailable()` depends only on the GPU.
- Mode values for FSR, XeSS and MetalFX are provisional until checked in the renderer (open question 1).

### Upscaling (old rows)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.upscalers | upscalers() -> String[] | Engine::Rendering::availableUpscalers | availableUpscalers() -> List<Upscaler> | Available Upscalers | rename (done, step 4) | Off first, then the technologies whose `Upscaling::isAvailable()` is true. Derived convenience for a dropdown. |
| settings.isUpscalerAvailable | isUpscalerAvailable(name: String) -> Bool | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::Upscaling::isAvailable | isAvailable() -> bool | Is <Tech> Available | rename (done, step 4) | One per technology. HorizonCode keeps a node taking Upscaler (Off always available). |
| settings.setUpscaler | setUpscaler(name: String) | Engine::Rendering::setActiveUpscaler | setActiveUpscaler(upscaler: Upscaler) -> void | Set Active Upscaler | rename (done, step 4) | Replaced by the per-technology setMode: a mode other than Off activates that technology and switches the others off; Off on the active one leaves no upscaler. Unavailable technology ignored with a warning. Switching can lower the effective frame generation maximum. |
| settings.upscaler | upscaler() -> String | Engine::Rendering::activeUpscaler | activeUpscaler() -> Upscaler | Get Active Upscaler | rename (done, step 4) | The EFFECTIVE upscaler (Off when the stored choice cannot run here). Read-only. |
| settings.upscalerModes | upscalerModes() -> String[] | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::Upscaling::availableModes | availableModes() -> List<DLSSUpscalingMode> / List<FSRUpscalingMode> / List<XeSSUpscalingMode> / List<MetalFXUpscalingMode> | Available Upscaler Modes | merge | Backends without render scale offer only NativeAA (DLAA for DLSS). |
| settings.setUpscalerMode | setUpscalerMode(mode: String) | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::Upscaling::setMode | setMode(mode: DLSSUpscalingMode / FSRUpscalingMode / XeSSUpscalingMode / MetalFXUpscalingMode) -> void | Set Upscaler Mode | merge | Same function as the row above: mode and technology choice are one call now. Changes render scale; persisted. Needs per-technology mode storage (today ONE string shared by all). |
| settings.upscalerMode | upscalerMode() -> String | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::Upscaling::mode | mode() -> DLSSUpscalingMode / FSRUpscalingMode / XeSSUpscalingMode / MetalFXUpscalingMode | Get Upscaler Mode | merge | Off when that technology is not the active one. Default: mode nearest the project render scale. |
| cpp:HE::api::settings::aaMethodFor | aaMethodFor(configuredMethod: int) -> int (EngineApi.h) | n/a | n/a | n/a | remove | Renderer-internal (HE::AAMethod); stays `HE::`. Not scripted. |
| cpp:HE::api::settings::upscalerNameOf | upscalerNameOf(aaMethod: int) -> const char* (EngineApi.h) | n/a | n/a | n/a | remove | Internal AAMethod to Upscaler mapping; stays `HE::`. |
| cpp:HE::api::settings::aaMethodFor | aaMethodFor(configuredMethod: int) -> int (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Implementation row of the same hook; engine-internal. |
| cpp:HE::api::settings::upscalerNameOf | upscalerNameOf(aaMethod: int) -> const char* (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Implementation row of the same hook; engine-internal. |

### FrameGen (old rows)

Old frame generation took the active upscaler's limit (kFrameGenMax = 6 for DLSS multi frame generation; FSR/XeSS/MetalFX reach X2). Now each technology owns its own enum and limit.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.frameGenerationModes | frameGenerationModes() -> Int[] | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::FrameGen::availableModes | availableModes() -> List<DLSSFrameGenMode> / List<FSRFrameGenMode> / List<XeSSFrameGenMode> / List<MetalFXFrameGenMode> | Available Frame Generation Modes | merge | Modes above Off up to the technology's maximum; empty when its upscaler is not active. |
| settings.isFrameGenerationAvailable | isFrameGenerationAvailable() -> Bool | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::FrameGen::isAvailable | isAvailable() -> bool | Is Frame Generation Available | merge | False unless that technology's upscaler is the active one. |
| settings.setFrameGeneration | setFrameGeneration(multiplier: Int) | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::FrameGen::setMode | setMode(mode: DLSSFrameGenMode / FSRFrameGenMode / XeSSFrameGenMode / MetalFXFrameGenMode) -> void | Set Frame Generation | merge | Mode above the available maximum is ignored with a warning. Persisted. Old multiplier 1 is Off. |
| settings.frameGeneration | frameGeneration() -> Int | Engine::Rendering::{DLSS,FSR,XeSS,MetalFX}::FrameGen::mode | mode() -> DLSSFrameGenMode / FSRFrameGenMode / XeSSFrameGenMode / MetalFXFrameGenMode | Get Frame Generation | merge | Effective mode; Off when the stored one exceeds the current maximum. |
| settings.isFrameGenerationDynamicAvailable | isFrameGenerationDynamicAvailable() -> Bool | Engine::Rendering::DLSS::FrameGen::isDynamicAvailable | isDynamicAvailable() -> bool | Is Dynamic Frame Generation Available | rename | DLSS only: DLSS active and the GPU reports dynamic MFG (RTX 50). |
| settings.setFrameGenerationDynamic | setFrameGenerationDynamic(dynamic: Bool) | Engine::Rendering::DLSS::FrameGen::setDynamic | setDynamic(dynamic: bool) -> void | Set Dynamic Frame Generation | rename | Chosen mode is the per-frame maximum. Ignored with a warning when unavailable. |
| settings.frameGenerationDynamic | frameGenerationDynamic() -> Bool | Engine::Rendering::DLSS::FrameGen::isDynamic | isDynamic() -> bool | Get Dynamic Frame Generation | rename | False where unavailable even if stored true. |

### LowLatency (old rows)

Old low latency was one setting that picked Reflex or Anti-Lag 2 by GPU. Now NVIDIA Reflex is `DLSS::LowLatency`, AMD Anti-Lag 2 is `FSR::LowLatency`, Intel XeLL (without frame generation; D3D12 on an Intel GPU) is `XeSS::LowLatency`; MetalFX has none.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.lowLatencyModes | lowLatencyModes() -> String[] | Engine::Rendering::{DLSS,FSR}::LowLatency::availableModes | availableModes() -> List<DLSSLowLatencyMode> / List<FSRLowLatencyMode> | Available Low Latency Modes | merge | DLSS (Reflex GPU): Off/On/OnBoost; FSR (Anti-Lag 2 GPU): Off/On; empty otherwise. |
| settings.isLowLatencyAvailable | isLowLatencyAvailable() -> Bool | Engine::Rendering::{DLSS,FSR}::LowLatency::isAvailable | isAvailable() -> bool | Is Low Latency Available | merge | Reflex (DLSS) or Anti-Lag 2 (FSR) can run on this GPU. |
| settings.setLowLatency | setLowLatency(mode: String) | Engine::Rendering::{DLSS,FSR}::LowLatency::setMode | setMode(mode: DLSSLowLatencyMode / FSRLowLatencyMode) -> void | Set Low Latency | merge | Modes outside availableModes() ignored with a warning. With DLSS frame generation Reflex stays at least On. |
| settings.lowLatency | lowLatency() -> String | Engine::Rendering::{DLSS,FSR}::LowLatency::mode | mode() -> DLSSLowLatencyMode / FSRLowLatencyMode | Get Low Latency | merge | Off where unsupported; default On where available; stored OnBoost reads On without Reflex. |
| cpp:HE::api::settings::lowLatencyModeFor | lowLatencyModeFor() -> int (EngineApi.h) | Engine::Rendering::{DLSS,FSR}::LowLatency::mode | n/a | n/a | merge | Host-internal; the renderer reads the technology's LowLatencyMode directly (no 0/1/2 int). |
| cpp:HE::api::settings::lowLatencyModeFor | lowLatencyModeFor() -> int (PlayerSettings.cpp) | Engine::Rendering::{DLSS,FSR}::LowLatency::mode | n/a | n/a | merge | Implementation row of the same hook; merge into the same `mode()`. |

## Moved to Engine::Settings

Player settings that are saved leave Rendering (owner decision 2). The rows stay here so the old ids stay traceable; the functions are written up in Settings.md. `Rendering::Quality` no longer exists. `settings.qualityPreset` equals `QualityLevel` of `QualitySetting::Overall`, so the preset rows merge into `Graphics::level` / `setLevel`. The Settings enums (`QualityLevel`, `QualitySetting` with the new VFX area, `QualityField`) are defined in Settings.md.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.setVSync | setVSync(enabled: Bool) | Engine::Settings::Display::setVSync | setVSync(enabled: bool) -> void | Set VSync | moved to Settings (done, step 4c) | Player setting applied at once; persisted by Settings::save(); editor preview only remembers. |
| app.vsync | vsync() -> Bool | Engine::Settings::Display::isVSyncEnabled | isVSyncEnabled() -> bool | Get VSync | moved to Settings (done, step 4c) | Player's choice, else exported setting. |
| settings.save | save() -> Bool | Engine::Settings::save | save() -> bool | Save Settings | moved to Settings (done, step 4c) | Persists volume, quality, window mode, resolution, VSync, stick values and the upscaler choices. Writes prefs key "settings"; false without sandbox; removes the key when nothing is chosen. |
| settings.resetToDefaults | resetToDefaults() | Engine::Settings::reset | reset() -> void | Reset Settings | moved to Settings (done, step 4c) | Back to project values, applied at once, not saved until save(). |
| cpp:HE::api::settings::load | load() -> bool (host) | n/a | n/a | n/a | remove | `loadSettings` is gone: the engine loads the saved settings automatically at start. Bad JSON logs a warning and starts from project values. |
| settings.setQualityPreset | setQualityPreset(preset: String) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(area: QualitySetting::Overall, level: QualityLevel) -> bool | Set Quality Preset | moved to Settings (done, step 4c) | merge into Graphics::setLevel(Overall, level). Side effects kept: clears single values, turns auto quality off, restarts the governor. Custom is a no-op returning true. |
| settings.qualityPreset | qualityPreset() -> String | Engine::Settings::Graphics::level | level(area: QualitySetting::Overall) -> QualityLevel | Get Quality Preset | moved to Settings (done, step 4c) | merge into Graphics::level(Overall). Custom when single values deviate. |
| settings.qualityPresetNames | qualityPresetNames() -> String[] | n/a | n/a | Quality Preset Names | remove (done, step 4c) | Obsolete: QualityLevel is an enum, languages enumerate it. |
| settings.setQualityValue | setQualityValue(field: String, value: float) -> Bool | Engine::Settings::Graphics::setValue | setValue(field: QualityField, v: float) -> bool | Set Quality Value | moved to Settings (done, step 4c) | Normalised and clamped per field, bools 0/1; non-finite rejected. Applies at once; does not clear preset/auto. |
| settings.qualityValue | qualityValue(field: String) -> float | Engine::Settings::Graphics::value | value(field: QualityField) -> float | Get Quality Value | moved to Settings (done, step 4c) | Effective value; the enum removes the "unknown field returns 0" case. |
| settings.qualityFields | qualityFields() -> String[] | n/a | n/a | Quality Fields | remove (done, step 4c) | Obsolete once QualityField is an enum. |
| settings.engine | engineSettings() -> Ref | n/a | n/a | Get Engine Settings | remove (done, step 4c) | Fake singleton handle (0xE5000001, value never inspected). Settings is a plain module namespace. |
| settings.qualityLevel | qualityLevel(setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | level(area: QualitySetting) -> QualityLevel | Get Quality Level | moved to Settings (done, step 4c) | Survivor of qualityOf and qualityPreset. Out-of-range setting: warn, Custom. |
| settings.setQualityLevel | setQualityLevel(setting: QualitySetting, level: QualityLevel) -> Bool | Engine::Settings::Graphics::setLevel | setLevel(area: QualitySetting, level: QualityLevel) -> bool | Set Quality Level | moved to Settings (done, step 4c) | Survivor of setQualityOf and setQualityPreset. Non-Overall copies only that area's fields; Custom is a no-op true. |
| settings.qualityOf | qualityOf(settings: Ref, setting: QualitySetting) -> QualityLevel | Engine::Settings::Graphics::level | n/a | Get Quality Of | moved to Settings (done, step 4c) | merge into Graphics::level; duplicate with a dummy Ref first argument. |
| settings.setQualityOf | setQualityOf(settings: Ref, setting, level) -> Bool | Engine::Settings::Graphics::setLevel | n/a | Set Quality Of | moved to Settings (done, step 4c) | merge into Graphics::setLevel; same dummy Ref. |
| settings.autoQuality | autoQuality() -> Bool | Engine::Settings::Graphics::isAutoQuality | isAutoQuality() -> bool | Get Auto Quality | moved to Settings (done, step 4c) | Governor holding target fps is active; only in the exported game. |
| settings.setAutoQuality | setAutoQuality(enabled: Bool) -> Bool | Engine::Settings::Graphics::setAutoQuality | setAutoQuality(enabled: bool) -> bool | Set Auto Quality | moved to Settings (done, step 4c) | False + warning in the editor. Turning on drops the player's preset (single values stay); choosing a preset turns it off. |
| settings.autoQualityLevel | autoQualityLevel() -> QualityLevel | Engine::Settings::Graphics::autoQualityLevel | autoQualityLevel() -> QualityLevel | Get Auto Quality Level | moved to Settings (done, step 4c) | Custom when auto quality is off. |
| cpp:HE::api::settings::tickAutoQuality | tickAutoQuality(realFrameSeconds: float) (EngineApi.h) | n/a | n/a | n/a | remove | Host glue called by GameApplication per frame; stays `HE::` internal. |
| cpp:HE::api::settings::tickAutoQuality | tickAutoQuality(realFrameSeconds: float) (PlayerSettings.cpp) | n/a | n/a | n/a | remove | Same function (implementation row); engine-internal. |

## New enums

Public enums live in `Engine::Rendering` (header of the owning submodule), PascalCase values. The quality enums moved to Settings.md.

- ShakePreset (`Engine::Rendering::Camera::ShakePreset`): Small, Medium, Large, Explosion. Argument of `Camera::playShake(preset)`; each step roughly doubles the amplitude, lowers the frequency and lasts longer (values and reasons in `src/Engine/Rendering.cpp`, backlog C).
- Upscaler: Off, DLSS, FSR, XeSS, MetalFX (read-only result of `activeUpscaler()`)
- DLSSUpscalingMode: Off, DLAA, Quality, Balanced, Performance, UltraPerformance
- FSRUpscalingMode, XeSSUpscalingMode, MetalFXUpscalingMode: Off, NativeAA, Quality, Balanced, Performance, UltraPerformance (provisional; today all share these strings, scale per axis 1, 1/1.5, 1/1.7, 1/2, 1/3)
- DLSSFrameGenMode: Off, X2, X3, X4, X5, X6 (max from GraphicsSupport, ceiling kFrameGenMax = 6)
- FSRFrameGenMode, XeSSFrameGenMode, MetalFXFrameGenMode: Off, X2
- DLSSLowLatencyMode: Off, On, OnBoost (NVIDIA Reflex)
- FSRLowLatencyMode: Off, On (AMD Anti-Lag 2)
- XeSSLowLatencyMode: Off, On (Intel XeLL)
- CameraRigMode: FirstPerson, ThirdPerson
- CameraTargetYawMode: Free, Follow, FollowSmoothed (values 0, 1, 2; serialized uint8_t, append-only)
- CameraBlendCurve: Linear, SmoothStep, EaseOut (mirrors HE::BlendCurve)

New handle types: Camera::CameraShake (stop, isPlaying; `Asset<CameraShake>` is the authored shake asset, see playShake), Effects::ParticleEmitter (play, stop, burst, isPlaying).

## Moved to other modules

Rows that only touch Rendering from outside this inventory (not rows here): `camera.setStickSensitivityScale`, `stickSensitivityScale`, `setStickInvertY`, `stickInvertY` go to Engine::Settings::Controls; `app.setFullscreen` / `isFullscreen` go to Engine::Settings::Display (`setWindowMode` / `windowMode`, player choice); `settings.setVolume` / `volume` go to Engine::Settings::Audio; `hardware.recommendedPreset*` go to Engine::Settings::Graphics (`recommendedLevel`, `recommendedLevelReason`). The rows themselves live in their own module files.

## Handles (member functions)

The free functions stay; the methods are the second door in.

- Entity: `entity.material().param(name)` ⇐ `Material::param(entity, name)`; `entity.material().setParam(name, value)` ⇐ `Material::setParam(entity, name, value)`; `entity.particleEmitter()` ⇐ `Effects::particleEmitter(entity)`.
- ParticleEmitter: `emitter.play()`, `stop()`, `burst(count)`, `isPlaying()` (already methods; the old free `play(entity)` etc. map to them), `setRateScale(s)`, `setSpeedScale(s)`, `setSizeScale(s)`, `setLifetimeScale(s)`.
- CameraShake: `shake.stop()`, `shake.isPlaying()` ⇐ old `stopShake(handle)`.
- Camera functions act on the main camera and take no handle; no methods.

## Open questions for the owner

1. Which upscaling modes does each technology really support (NativeAA for FSR/XeSS/MetalFX, frame generation X2 on XeSS/MetalFX)? The provisional enum values must be checked in the renderer; per-technology mode storage replaces today's single shared mode string. **Recommendation:** trim each enum to what its SDK exposes when implementing, and store one mode per technology. (deferred, recommendation accepted)
