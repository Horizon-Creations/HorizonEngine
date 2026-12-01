# Engine::Audio — API inventory (Thema 360)

Audio has two submodules. `Playback` plays clips and returns a `Sound` object handle (replacing the old `int` handle), so every per-instance row becomes a `Sound` method. `Mixer` owns bus volumes, including the old `settings.setVolume` / `settings.volume` rows. Getters have no `get` prefix; HorizonCode display names keep "Get X" / "Set X".

Conventions: C++ `Engine::Audio::Playback::Sound::pause()`, Lua/Python `horizon.audio.playback.Sound` methods (`sound:pause()`). Unknown or finished handles stay a no-op / neutral value (false, 0, pitch 1). Audio uninitialized = no-op.

## Playback

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| audio.play | play(asset: String, volume: Float, pitch: Float, loop: Bool) -> handle: Int (exec) | Engine::Audio::Playback::play | play(asset: Asset<AudioClip>, volume: float = 1, pitch: float = 1, loop: bool = false) -> Sound | Play Sound | keep | Returns `Sound` (invalid/empty Sound on failure, was 0). Failure: playback held, no audio engine, asset not loadable or empty audioData. Asset is loaded synchronously on first use. 2D, non-spatial. |
| audio.playAt | playAt(asset: String, position: Vec3, volume: Float, pitch: Float, loop: Bool, minDist: Float, maxDist: Float) -> handle: Int (exec) | Engine::Audio::Playback::playAt | playAt(asset: Asset<AudioClip>, position: Vec3, volume: float = 1, pitch: float = 1, loop: bool = false, minDistance: float = 1, maxDistance: float = 20) -> Sound | Play Sound At | keep | 3D: full volume inside minDistance, silent past maxDistance, measured from the scene Audio Listener (world origin if none). Params renamed minDist/maxDist -> minDistance/maxDistance, order kept. Kept separate from play (different semantics). |
| audio.stopAll | stopAll() -> void (exec) | Engine::Audio::Playback::stopAll | stopAll() -> void | Stop All Sounds | keep | Free function; stops every playing sound. |
| audio.stop | stop(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::stop | stop() -> void | Stop Sound | keep | Method on Sound; finished handle is harmless. |
| audio.pause | pause(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::pause | pause() -> void | Pause Sound | keep | Keeps the play position; the sound stays alive (unlike stop). |
| audio.resume | resume(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::resume | resume() -> void | Resume Sound | keep | Harmless on a not-paused sound. |
| audio.isPlaying | isPlaying(handle: Int) -> playing: Bool (pure) | Engine::Audio::Playback::Sound::isPlaying | isPlaying() -> bool | Is Sound Playing | keep | False once finished/stopped and also while paused. |
| audio.isPaused | isPaused(handle: Int) -> paused: Bool (pure) | Engine::Audio::Playback::Sound::isPaused | isPaused() -> bool | Is Sound Paused | keep | Disambiguates paused from finished. |
| audio.setVolume | setVolume(handle: Int, volume: Float) -> void (exec) | Engine::Audio::Playback::Sound::setVolume | setVolume(volume: float) -> void | Set Sound Volume | keep | Per-sound gain (1 as played, 0 silent); distinct from Mixer bus volume. Old row defaulted a missing arg to 1; the new signature requires it. |
| audio.getVolume | getVolume(handle: Int) -> volume: Float (pure) | Engine::Audio::Playback::Sound::volume | volume() -> float | Get Sound Volume | rename | No get prefix. 0 for a gone handle. |
| audio.setPitch | setPitch(handle: Int, pitch: Float) -> void (exec) | Engine::Audio::Playback::Sound::setPitch | setPitch(pitch: float) -> void | Set Sound Pitch | keep | 1 as recorded, 2 = octave up and twice as fast, 0.5 = octave down. Old row defaulted a missing arg to 1. |
| audio.getPitch | getPitch(handle: Int) -> pitch: Float (pure) | Engine::Audio::Playback::Sound::pitch | pitch() -> float | Get Sound Pitch | rename | No get prefix. 1 for a gone handle. |
| audio.setLooping | setLooping(handle: Int, loop: Bool) -> void (exec) | Engine::Audio::Playback::Sound::setLooping | setLooping(loop: bool) -> void | Set Sound Looping | keep | Switching off lets the current pass finish. NEW companion `isLooping() -> bool` is proposed (no getter exists today; owner decides). |
| audio.setSoundPosition | setSoundPosition(handle: Int, position: Vec3) -> void (exec) | Engine::Audio::Playback::Sound::setPosition | setPosition(position: Vec3) -> void | Set Sound Position | rename | Drops redundant "Sound". World-space position of a spatial sound. Optional getter `position()` not proposed. |
| audio.seek | seek(handle: Int, seconds: Float) -> void (exec) | Engine::Audio::Playback::Sound::seek | seek(seconds: float) -> void | Seek Sound | keep | Seconds from clip start; negative clamps to 0, past-end clamps to length. Works on paused sounds. Length/seek caveat for Vorbis pull-mode. |
| audio.getTime | getTime(handle: Int) -> seconds: Float (pure) | Engine::Audio::Playback::Sound::time | time() -> float | Get Sound Time | rename | Playhead in clip seconds (not stretched by pitch). 0 for a gone handle. May lag a just-issued seek until the mixer thread processes it. |
| audio.getLength | getLength(handle: Int) -> seconds: Float (pure) | Engine::Audio::Playback::Sound::length | length() -> float | Get Sound Length | rename | Clip length in seconds; 0 for a gone handle. |
| cpp:HE::api::audio::setPlaybackHeld | setPlaybackHeld(held: bool) -> void (no Ctx, process-global) | (internal) | remove from public API; keep as HE-internal editor hook | n/a | remove | No registry row. Editor sets it each frame (EditorApplication.cpp:3363) so UI preview is silent when not playing; while held play/playAt return an invalid Sound. If scripts ever need it: `Engine::Audio::Playback::setHeld(bool)`. |

## Mixer

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.setVolume | setVolume(bus: P::String, volume: P::Float) -> void (exec) | Engine::Audio::Mixer::setVolume | setVolume(bus: String, volume: float) -> void | Set Bus Volume | keep | Survivor for both bus-volume rows. Empty bus = "Master". Linear gain clamped 0..2 (1 = as authored, >1 boost); non-finite is refused with a warning. Applies live and is the player-override layer persisted by the settings save (see open questions). Log prefix "settings.setVolume:" must be renamed. |
| audio.setBusVolume | setBusVolume(bus: String, volume: Float) -> void (exec) | Engine::Audio::Mixer::setVolume | (see Mixer::setVolume) | Set Bus Volume | merge into Engine::Audio::Mixer::setVolume | Same intent. Differences to settle: setBusVolume creates a missing bus on demand and does not clamp; no-op if audio uninitialized. Merged function keeps the clamp and creates the bus. |
| settings.volume | volume(bus: P::String) -> volume: P::Float (pure) | Engine::Audio::Mixer::volume | volume(bus: String) -> float | Get Bus Volume | keep | Empty bus = "Master". Player's value, else the bus's live value, else 1 if unknown. Add constant `Mixer::masterBus = "Master"` (kMaster). |

Bus names are a project-authored open set, so the bus parameter stays `String` (no `AudioBus` enum). Well-known names (Master, Music, Sfx, Voice) may be offered as string constants only.

## Moved to other modules

None.

## New enums

None. (`Sound` is a new handle type in `Engine::Audio::Playback`; bus names stay `String`; `Asset<AudioClip>` replaces path strings.)

## Open questions for the owner

1. Mixer volume layers: `settings.setVolume` is the persisted player override (via `settings.save`), `audio.setBusVolume` is a plain script volume. The proposal merges both into `Mixer::setVolume`. Should script-set volumes then also be persisted by save, or do we keep a separate `Mixer::setPlayerVolume`? Also, `settings.save` / `resetToDefaults` have no Audio home (proposed in Rendering::Quality or a NEW Storage submodule by other inventories); Mixer may need a `resetVolumes()`.
2. Should failed `play`/`playAt` return an invalid `Sound` (with `isValid()`), or an optional/null? The old API returned handle 0.
3. Add `Sound::isLooping()`, `Sound::position()` and `Playback::stop(Sound)` static overload? Not required by existing rows.
4. Add `Playback::setHeld(bool)` publicly, or keep it HE-internal (proposed)?
5. `Sound::time()` / `seek()` naming vs `setTime()`; kept as old seek for parity.
