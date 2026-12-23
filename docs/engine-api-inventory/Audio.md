# Engine::Audio — API inventory (Thema 360)

Audio has two submodules. `Playback` plays clips and returns a `Sound` object handle (replacing the old `int` handle), so every per-instance row becomes a `Sound` method. `Mixer` is the runtime bus-volume layer (ducking, fades; never saved). The player's saved bus volumes (old `settings.setVolume` / `settings.volume`) moved to `Engine::Settings::Audio`. Getters have no `get` prefix; HorizonCode display names keep "Get X" / "Set X".

Conventions: C++ `Engine::Audio::Playback::Sound::pause()`, Lua/Python `horizon.audio.playback.Sound` methods (`sound:pause()`). Unknown or finished handles stay a no-op / neutral value (false, 0, pitch 1). Audio uninitialized = no-op.

## Playback

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| audio.play | play(asset: String, volume: Float, pitch: Float, loop: Bool) -> handle: Int (exec) | Engine::Audio::Playback::play | play(asset: Asset<AudioClip>, volume: float = 1, pitch: float = 1, loop: bool = false) -> (sound: Sound, success: bool) | Play Sound | keep (done, step 7a) | Owner answer 39: returns the `Sound` handle and a `bool` success (two HC output pins; Lua/Python return two values). On failure the Sound is invalid (`isValid()` false, methods are no-ops) and success is false (was handle 0). Failure: playback held, no audio engine, asset not loadable or empty audioData. Asset is loaded synchronously on first use. 2D, non-spatial. |
| audio.playAt | playAt(asset: String, position: Vec3, volume: Float, pitch: Float, loop: Bool, minDist: Float, maxDist: Float) -> handle: Int (exec) | Engine::Audio::Playback::playAt | playAt(asset: Asset<AudioClip>, position: Vec3, volume: float = 1, pitch: float = 1, loop: bool = false, minDistance: float = 1, maxDistance: float = 20) -> (sound: Sound, success: bool) | Play Sound At | keep (done, step 7a) | Same return as play (owner answer 39). 3D: full volume inside minDistance, silent past maxDistance, measured from the scene Audio Listener (the main camera if none). Params renamed minDist/maxDist -> minDistance/maxDistance, order kept. Kept separate from play (different semantics). |
| audio.stopAll | stopAll() -> void (exec) | Engine::Audio::Playback::stopAll | stopAll() -> void | Stop All Sounds | keep (done, step 7a) | Free function; stops every playing sound. |
| audio.stop | stop(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::stop | stop() -> void | Stop Sound | keep (done, step 7a) | Method on Sound; finished handle is harmless. |
| audio.pause | pause(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::pause | pause() -> void | Pause Sound | keep (done, step 7a) | Keeps the play position; the sound stays alive (unlike stop). |
| audio.resume | resume(handle: Int) -> void (exec) | Engine::Audio::Playback::Sound::resume | resume() -> void | Resume Sound | keep (done, step 7a) | Harmless on a not-paused sound. |
| audio.isPlaying | isPlaying(handle: Int) -> playing: Bool (pure) | Engine::Audio::Playback::Sound::isPlaying | isPlaying() -> bool | Is Sound Playing | keep (done, step 7a) | False once finished/stopped and also while paused. |
| audio.isPaused | isPaused(handle: Int) -> paused: Bool (pure) | Engine::Audio::Playback::Sound::isPaused | isPaused() -> bool | Is Sound Paused | keep (done, step 7a) | Disambiguates paused from finished. |
| audio.setVolume | setVolume(handle: Int, volume: Float) -> void (exec) | Engine::Audio::Playback::Sound::setVolume | setVolume(volume: float) -> void | Set Sound Volume | keep (done, step 7a) | Per-sound gain (1 as played, 0 silent); distinct from Mixer bus volume. Old row defaulted a missing arg to 1; the new signature requires it. |
| audio.getVolume | getVolume(handle: Int) -> volume: Float (pure) | Engine::Audio::Playback::Sound::volume | volume() -> float | Get Sound Volume | rename (done, step 7a) | No get prefix. 0 for a gone handle. |
| audio.setPitch | setPitch(handle: Int, pitch: Float) -> void (exec) | Engine::Audio::Playback::Sound::setPitch | setPitch(pitch: float) -> void | Set Sound Pitch | keep (done, step 7a) | 1 as recorded, 2 = octave up and twice as fast, 0.5 = octave down. Old row defaulted a missing arg to 1. |
| audio.getPitch | getPitch(handle: Int) -> pitch: Float (pure) | Engine::Audio::Playback::Sound::pitch | pitch() -> float | Get Sound Pitch | rename (done, step 7a) | No get prefix. 1 for a gone handle. |
| audio.setLooping | setLooping(handle: Int, loop: Bool) -> void (exec) | Engine::Audio::Playback::Sound::setLooping | setLooping(loop: bool) -> void | Set Sound Looping | keep (done, step 7a) | Switching off lets the current pass finish. The getter `isLooping()` is added (owner answer 40, row below). |
| audio.setSoundPosition | setSoundPosition(handle: Int, position: Vec3) -> void (exec) | Engine::Audio::Playback::Sound::setPosition | setPosition(position: Vec3) -> void | Set Sound Position | rename (done, step 7a) | Drops redundant "Sound". World-space position of a spatial sound. The getter `position()` is added (owner answer 40, row below). |
| new:Engine::Audio::Playback::Sound::isLooping | n/a | Engine::Audio::Playback::Sound::isLooping | isLooping() -> bool | Is Sound Looping | new (owner) (done, step 7a) | Owner answer 40. Reads back the loop flag set by `play`/`setLooping`. False for a gone handle. |
| new:Engine::Audio::Playback::Sound::position | n/a | Engine::Audio::Playback::Sound::position | position() -> Vec3 | Get Sound Position | new (owner) (done, step 7a) | Owner answer 40. World-space position of a spatial sound (last `playAt`/`setPosition`). Zero vector for a gone handle or a 2D sound. |
| audio.seek | seek(handle: Int, seconds: Float) -> void (exec) | Engine::Audio::Playback::Sound::seek | seek(seconds: float) -> void | Seek Sound | keep (done, step 7a) | Seconds from clip start; negative clamps to 0, past-end clamps to length. Works on paused sounds. Length/seek caveat for Vorbis pull-mode. |
| audio.getTime | getTime(handle: Int) -> seconds: Float (pure) | Engine::Audio::Playback::Sound::time | time() -> float | Get Sound Time | rename (done, step 7a) | Playhead in clip seconds (not stretched by pitch). 0 for a gone handle. May lag a just-issued seek until the mixer thread processes it. |
| audio.getLength | getLength(handle: Int) -> seconds: Float (pure) | Engine::Audio::Playback::Sound::length | length() -> float | Get Sound Length | rename (done, step 7a) | Clip length in seconds; 0 for a gone handle. |
| (new) | | Engine::Audio::Playback::playLayers | playLayers(layers: List<Asset<AudioClip>>, volume: float = 1, loop: bool = false) -> sounds: List<Sound> | Play Sound Layers | add (audio gaps) | All start on the same sample. One Sound per asset, in order; one that does not start is invalid (0). Lua and Python get the ids. |
| (new) | | Engine::Audio::Playback::Sound::fadeTo | fadeTo(volume: float, seconds: float) -> void | Fade Sound | add (audio gaps) | From the current volume; `volume()` follows. `setVolume` or another fade takes over. Row defaults 1 and 1. |
| (new) | | Engine::Audio::Playback::Sound::fadeOut | fadeOut(seconds: float) -> void | Fade Out Sound | add (audio gaps) | Ends the sound at silence; 0 stops at once. Row default 1. |
| (new) | | Engine::Audio::Playback::Sound::setLowPass | setLowPass(hz: float) -> void | Set Sound Low Pass | add (audio gaps) | 12 dB/octave, glides; 0 = off. Row default 800. |
| (new) | | Engine::Audio::Playback::Sound::setBus | setBus(bus: AudioBus) -> void | Set Sound Bus | add (audio gaps) | Also while it plays. An unknown bus warns and changes nothing. |
| cpp:HE::api::audio::setPlaybackHeld | setPlaybackHeld(held: bool) -> void (no Ctx, process-global) | (internal) | remove from public API; keep as HE-internal editor hook | n/a | remove | No registry row. Editor sets it each frame (EditorApplication.cpp:3363) so UI preview is silent when not playing; while held play/playAt return an invalid Sound and success false. If scripts ever need it: `Engine::Audio::Playback::setHeld(bool)`. |

## Mixer

Bus volumes come in three layers, multiplied together: the project's bus volume (`AudioBusConfig`) x the player's setting (`Engine::Settings::Audio::setVolume`, saved) x the game's runtime value (`Audio::Mixer::setVolume`). `Mixer::setVolume` is the runtime layer only: for ducking, fades and script-driven mixing. It is never saved by `Engine::Settings::save()` and does not overwrite the player's value (today both rows write the same value and overwrite each other). The `bus` parameter is the `AudioBus` handle (`Master` built in, project buses by name).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| settings.setVolume | setVolume(bus: P::String, volume: P::Float) -> void (exec) | Engine::Settings::Audio::setVolume | setVolume(bus: AudioBus, volume: float) -> void | Set Bus Volume | moved to Settings (done, step 4c) | The player's saved bus volume. Empty bus = "Master" becomes `AudioBus::Master`. Linear gain clamped 0..2, non-finite refused with a warning. Persisted by `Engine::Settings::save()`. Specified in Settings.md. Log prefix "settings.setVolume:" must be renamed. |
| settings.volume | volume(bus: P::String) -> volume: P::Float (pure) | Engine::Settings::Audio::volume | volume(bus: AudioBus) -> float | Get Bus Volume | moved to Settings (done, step 4c) | The player's value for the bus. `Settings::Audio::buses() -> List<AudioBus>` is new (the project's bus list, feeds the HC dropdown). Specified in Settings.md. |
| audio.setBusVolume | setBusVolume(bus: String, volume: Float) -> void (exec) | Engine::Audio::Mixer::setVolume | setVolume(bus: AudioBus, volume: float) -> void | Set Bus Volume (Runtime) | rename (done, step 7a) | Survivor of the Mixer layer: runtime value multiplied with project and player values, never saved. Keeps the 0..2 clamp; no-op if audio uninitialized. Old row created a missing bus on demand; the `AudioBus` handle makes an unknown name a logged warning instead (Lua/Python pass the name). |
| (new) | n/a | Engine::Audio::Mixer::volume | volume(bus: AudioBus) -> float | Get Bus Volume (Runtime) | new (done, step 7a) | Reads back the runtime layer (1 if never set), so fades can start from the current value. Not the player's value (that is `Settings::Audio::volume`). |
| (new) | | Engine::Audio::Mixer::setLowPass | setLowPass(bus: AudioBus, hz: float) -> void | Set Bus Low Pass (Runtime) | add (audio gaps) | On top of the project's bus EQ; Master = the whole mix. 0 = off. Never saved, off again when Play stops. Row default 800. |

`AudioBus` is a handle, not an enum: buses are a project-authored open set. In HorizonCode it is a dropdown fed from the project's bus list; Lua and Python pass the name. Well-known names (Master, Music, Sfx, Voice) may be offered as constants.

## Moved to other modules

- `settings.setVolume`, `settings.volume` to `Engine::Settings::Audio` (R1, see the Mixer table).

### Additions the examples need (owner: add them)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::Audio::AudioBus::name | - | Engine::Audio::AudioBus::name | AudioBus.name() -> String | Get Bus Name | new (owner) (done, backlog A) | Wraps `AudioBusConfig::buses` (AudioBusConfig.h:66; each `AudioBusDef` has a name, unique). `Master` is "Master" (EngineApi.h:2434 `kMaster`). |
| new:Engine::Audio::AudioBus::AudioBus | - | Engine::Audio::AudioBus::AudioBus | AudioBus(name: String)  (constructor; Python/Lua `Engine.Audio.AudioBus(name)`) | Make Audio Bus | new (owner) (done, backlog A) | Builds the handle from a bus name; an unknown name gives an invalid handle (`isValid()` false) and logs a warning, as for Lua/Python string pins (README decision 2). Wraps the string-keyed lookup the registry does today for `settings.setVolume`. HorizonCode uses the project-bus dropdown instead. |

`Asset<AudioClip>` is the sound asset type (engine `AssetType::Audio`, Types/Enums.h:94); there is no separate `SoundAsset` type. `Sound` is the playing instance (handle), `AudioClip` the asset.

## New enums

None. New handle types: `Sound` (`Engine::Audio::Playback`) and `AudioBus` (project bus handle). `Asset<AudioClip>` replaces path strings.

## Handles (member functions)

- `Sound`: `sound.stop()` <= `Sound::stop(handle)`; likewise `pause()`, `resume()`, `isPlaying()`, `isPaused()`, `setVolume(v)`, `volume()`, `setPitch(p)`, `pitch()`, `setLooping(b)`, `isLooping()`, `setPosition(p)`, `position()`, `seek(s)`, `time()`, `length()`, `fadeTo(v, s)`, `fadeOut(s)`, `setLowPass(hz)`, `setBus(bus)`. These are the only door for per-instance rows (the old int handle is gone). The free functions `Playback::play`, `playAt`, `playLayers`, `stopAll` return/act on `Sound` and stay free.
- `AudioBus`: `bus.name()`, `bus.isValid()`, constructor `AudioBus(name)`; `bus.setVolume(v)` <= `Mixer::setVolume(bus, v)`, `bus.volume()` <= `Mixer::volume(bus)`, `bus.setLowPass(hz)` <= `Mixer::setLowPass(bus, hz)`. The free functions stay.

## Open questions for the owner

None. Answered by the owner: `play`/`playAt` return the `Sound` and a success `bool` (39); `isLooping()` and `position()` added (40). Recommendations that stand: no `Sound`-taking `stop` overload, `setHeld` stays HE-internal, `time()` + `seek()` kept.
