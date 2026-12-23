#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include <string>
#include <ContentManager/Assets.h>   // AudioAsset, AudioEncoding
#include <HorizonScene/AudioAttenuation.h>
#include <Audio/AudioBusConfig.h>   // AudioSpatialBackend

namespace HE { struct AudioBusConfig; }

// Wraps miniaudio's ma_engine to play AudioAsset clips: int16 PCM straight from
// a buffer, Ogg Vorbis decoded on the fly by the mixer (a voice holds the
// compressed bytes and never the whole PCM — see play(const AudioAsset&)).
// Supports headless/no-device mode for tests (init(true)).
// Sounds are identified by opaque uint64_t handles.
class AudioEngine
{
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&)            = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // noDevice=true: skip hardware device (test/headless mode).
    bool init(bool noDevice = false);
    void shutdown();
    bool isInitialized() const { return m_initialized; }

    // ─── Bus (mixer group) management ─────────────────────────────────────────

    // Create a named bus (idempotent — re-creating is safe). Returns false on error.
    bool  createBus(const std::string& name, float volume = 1.0f);
    void  setBusVolume(const std::string& name, float volume);
    float getBusVolume(const std::string& name) const; // returns 1.0 if bus not found
    bool  hasBus(const std::string& name) const;

    // Tear a bus down. Every voice still routed through it is stopped first —
    // miniaudio would otherwise leave those sounds attached to a group that no
    // longer exists. Returns false for an unknown name.
    bool  removeBus(const std::string& name);

    // The buses that exist, sorted by name so a caller drawing them gets a
    // stable order across frames (the table behind it is unordered).
    std::vector<std::string> busNames() const;

    // Mute keeps the bus's volume and silences its group; unmute puts the
    // volume back. getBusVolume() keeps answering the REMEMBERED volume while
    // muted, so a fader does not jump to zero when its M lights up. No-op for
    // an unknown bus; isBusMuted() is false for one.
    void  setBusMuted(const std::string& name, bool muted);
    bool  isBusMuted(const std::string& name) const;

    // Gain in front of every bus and every voice — the mixer's master fader.
    // 1 when nothing was set; get returns 1 when not initialised. Same mute
    // contract as a bus: while muted the engine runs at 0 and get() keeps
    // answering the remembered fader value, which is what unmute restores.
    void  setMasterVolume(float volume);
    float getMasterVolume() const;
    void  setMasterMuted(bool muted);
    bool  isMasterMuted() const;

    // The PLAYER's volume (Engine::Settings::Audio), a factor on top of the
    // fader above: the bus plays at fader × player gain. The getters keep
    // answering the fader alone, so the mixer panel and a script's fade read
    // what they set. No-op for an unknown bus. resetPlayerGains puts every
    // factor back to 1 (the editor's Play stop).
    void  setBusPlayerGain(const std::string& name, float gain);
    void  setMasterPlayerGain(float gain);
    void  resetPlayerGains();

    // The GAME's runtime value (Engine::Audio::Mixer), the third factor: the
    // bus plays at fader × player gain × runtime gain. For ducking and fades,
    // never saved; the getters answer this factor alone (1 when unset or for an
    // unknown bus). resetRuntimeGains puts every one back to 1 (Play stop).
    void  setBusRuntimeGain(const std::string& name, float gain);
    float getBusRuntimeGain(const std::string& name) const;
    void  setMasterRuntimeGain(float gain);
    float getMasterRuntimeGain() const;
    void  resetRuntimeGains();
    // The runtime layer's low pass: everything the bus (or the whole mix) plays
    // is cut above `hz`, 0 = off. On top of the bus's EQ, which it neither
    // changes nor is changed by; resetRuntimeGains takes it off again. The cutoff
    // glides to a new value, so neither a change nor switching it clicks.
    void  setBusRuntimeLowPass(const std::string& name, float hz);
    void  setMasterRuntimeLowPass(float hz);

    // Voices alive on a bus right now ("" = the ones on master). A finished
    // voice is still counted until reapFinished() or a stop frees it; it is what
    // the mixer shows as activity, not an exact "audible now".
    int   busVoiceCount(const std::string& name) const;

    // Bring the engine in line with a project's bus list: create what is
    // missing, set every listed volume and the master. Buses that exist here
    // but not in the config are LEFT ALONE — a script may have made them, and
    // this is called on project load and before play, not as a reset. Muting
    // is untouched too; it belongs to the editor session, not the project.
    // (It also sets every listed bus's EQ — setBusEq, a compare when unchanged.)
    void  applyBusConfig(const HE::AudioBusConfig& config);

    // The EQ of a bus (AudioBusDef::eq): filters everything the bus plays, at
    // the mixer's rate, after the voices are summed; a neutral EQ leaves the bus
    // bit for bit as it is. Live: a change is picked up on the mixer's next
    // read, the filter memory kept. False for an unknown bus. hasBusEq: whether
    // it is filtering right now.
    bool  setBusEq(const std::string& name, const HE::AudioEq& eq);
    bool  hasBusEq(const std::string& name) const;

    // The mixer's rate in Hz — what a bus EQ runs at, and so what its graph is
    // drawn for. 0 when not initialised.
    int   outputSampleRate() const;

    // Which bus a voice asked to play on `requestedBus` (a source's own
    // choice, "" = none) of a clip whose asset names `assetBus` actually plays
    // through: the request if this engine has that bus, else the asset's if it
    // has that one, else "" — master (AudioEdit::resolveBus against the live
    // list). What the asset overloads below route by, and what the Audio
    // Editor's preview asks so it plays where the game will.
    std::string routeFor(const std::string& requestedBus, const std::string& assetBus) const;

    // ─── Spatial backend ─────────────────────────────────────────────────────

    // Who spatialises 3D voices: miniaudio's own pan + distance gain (the
    // default, always available) or Steam Audio's HRTF (an optional, build-time
    // included library — see SteamAudio.h). Switchable at any time, also while
    // sounds play; applyBusConfig() passes the project's choice on.
    //
    // Returns whether the REQUESTED backend is now the active one. Asking for
    // Steam Audio in a build without it, or when libphonon cannot be loaded,
    // leaves the engine on miniaudio (false) with spatialBackendStatus() saying
    // why — it never fails a game. requestedSpatialBackend() keeps the ask, so a
    // settings UI can show "wanted, unavailable" instead of silently resetting.
    bool setSpatialBackend(HE::AudioSpatialBackend backend);
    HE::AudioSpatialBackend spatialBackend() const;            // what is active
    HE::AudioSpatialBackend requestedSpatialBackend() const;   // what was asked for
    // One line for the UI/log: "Steam Audio 4.8.1 active", "Steam Audio not in
    // this build", "libphonon could not be loaded: …", or "miniaudio".
    std::string spatialBackendStatus() const;
    // The extra Steam Audio features (air absorption, occlusion, reflections, pathing).
    // Kept as asked even while the backend is off or missing; they act on voices started
    // while the backend is active. applyBusConfig() passes the project's choice on.
    // How much of a Steam Audio voice gets through the geometry between it and the listener
    // (HorizonScene/AudioOcclusion.h): `visibility` 1 = clear, 0 = blocked; `transmission`
    // the three band gains (low / mid / high) of what a blocker passes. No effect on a voice
    // that was not started with the occlusion option on, or is not on the Steam Audio backend.
    void setSoundOcclusion(uint64_t handle, float visibility, const float transmission[3]);
    // Where a Steam Audio voice is HEARD from while its sound arrives by a detour (round a
    // corner, through a door: HorizonScene/AudioPath.h): the direction and distance the HRTF and
    // the falloff use instead of the source's own position. `active` false = hear it where it is.
    void setSoundPath(uint64_t handle, bool active, float x, float y, float z);
    // The reverb of the room the listener is in (HorizonScene/AudioRoom.h): RT60 seconds per band
    // (low / mid / high) and how much of it to mix in, 0..1. Heard on Steam Audio voices started
    // with the reflections option on.
    void setRoomReverb(const float reverbTimes[3], float wet);
    void setSteamOptions(const HE::AudioSteamOptions& options);
    const HE::AudioSteamOptions& steamOptions() const;
    // Whether this binary contains the Steam Audio backend at all.
    static bool steamAudioCompiledIn();

    // ─── Playback ────────────────────────────────────────────────────────────

    // Play a clip asset, whatever its encoding. The asset's trim (edit.trim, set
    // in the Audio Editor) is honoured: the voice plays — and loops — only that
    // range, and its cursor, length and seek count from the trim's start, so
    // "frames of what was played" (see getSoundCursorFrames) stays true. The
    // samples themselves are not cut; an untrimmed clip plays exactly as before.
    // So is its volume curve (edit.envelope): the voice's samples are multiplied
    // by AudioEnvelope::apply on the mixer thread, against frames of the
    // ORIGINAL clip, so a trimmed voice hears the curve where it was drawn. A
    // clip without a curve gets no extra stage at all and plays bit-identical
    // to before. PCM16 copies the samples into
    // the voice (as the raw overload below); Vorbis copies only the Ogg bytes
    // and decodes them as the mixer pulls frames, so a five-minute track costs
    // its compressed size per voice, not its PCM size. Both copy because the
    // asset lives in ContentManager's dense storage, which the next loadAsset()
    // may relocate under a playing voice. Returns 0 on failure (empty data,
    // bad format, or an Ogg stream the decoder rejects).
    // The clip's EQ (edit.eq) runs in the same stage as the curve, after it, at
    // the clip's own rate; a neutral EQ adds nothing, so a clip with neither
    // still takes the untouched path.
    // busName: the source's own bus choice, "" = none. The voice plays through
    // routeFor(busName, edit.bus): the source's bus, else the clip's (set in
    // the Audio Editor), else master — a bus that was renamed or removed falls
    // through, with a warning in the log, and never silences the sound.
    uint64_t play(const AudioAsset& clip,
                  float volume = 1.0f, float pitch = 1.0f, bool loop = false,
                  const std::string& busName = {});
    // attenuation/rolloff: the curve between minDist and maxDist — see
    // AudioAttenuation.h. Trailing with defaults so every caller that only
    // knew the linear model keeps compiling and keeps sounding the same.
    uint64_t playSpatial(const AudioAsset& clip,
                         float volume, float pitch, bool loop,
                         float x, float y, float z,
                         float minDist = 1.0f, float maxDist = 20.0f,
                         const std::string& busName = {},
                         AudioAttenuation attenuation = AudioAttenuation::Linear,
                         float rolloff = 1.0f);

    // Play non-spatial int16 interleaved PCM. Returns 0 on failure.
    // busName: route through a named bus ("" = master).
    uint64_t play(const std::vector<uint8_t>& pcmData, int sampleRate, int channels,
                  float volume = 1.0f, float pitch = 1.0f, bool loop = false,
                  const std::string& busName = {});

    // The same with a volume curve — the Audio Editor's preview, which plays a
    // copy of a selection rather than the asset. `envelopeFrameOffset` is the
    // frame of the original clip that pcmData's first frame is, so the curve
    // lands where it was drawn. Unlike the asset overloads this ALWAYS puts the
    // curve stage in, even for an empty curve, so setSoundEnvelope can change
    // the curve of the running voice while it is being edited — and setSoundEq
    // its EQ; `eq` (nullptr = none yet) is the one it starts with. busName is
    // taken as it is: the preview resolves it with routeFor first.
    uint64_t play(const std::vector<uint8_t>& pcmData, int sampleRate, int channels,
                  const HE::AudioEnvelope& envelope, uint64_t envelopeFrameOffset,
                  float volume = 1.0f, float pitch = 1.0f, bool loop = false,
                  const std::string& busName = {}, const HE::AudioEq* eq = nullptr);

    // Swap the curve of a running voice; the mixer picks it up on its next
    // read (the click guard keeps that seamless). Returns false — and changes
    // nothing — for an unknown handle or a voice started without a curve
    // stage (an asset without a curve, or a raw-PCM play).
    bool setSoundEnvelope(uint64_t handle, const HE::AudioEnvelope& envelope);
    // Whether the voice runs through a curve stage — what a test checks to
    // know a clip without a curve took the untouched path.
    bool hasSoundEnvelope(uint64_t handle) const;

    // Swap the EQ of a running voice, the same way and on the same voices as
    // setSoundEnvelope (false for one without the stage). A neutral EQ turns
    // the filtering off; the filter memory is kept across a change, so a band
    // dragged during playback does not click.
    bool setSoundEq(uint64_t handle, const HE::AudioEq& eq);
    // Whether the voice is filtering right now (a non-neutral EQ is set).
    bool hasSoundEq(uint64_t handle) const;

    // The bus the voice actually plays through ("" = master — also when the
    // bus it asked for did not exist). "" for an unknown handle.
    std::string getSoundBus(uint64_t handle) const;
    // Move a running voice to another bus ("" = master). False, and nothing
    // changed, for an unknown handle or bus.
    bool setSoundBus(uint64_t handle, const std::string& bus);

    // Start clips together, on the same sample: the layers of one piece of music,
    // faded in and out afterwards (fadeSound). 2D, each on its clip's own bus, about
    // 50 ms from now; until then they count as playing. One handle per clip, 0
    // where the clip is null or does not start — the others play all the same.
    std::vector<uint64_t> playLayers(const std::vector<const AudioAsset*>& clips,
                                     float volume = 1.0f, bool loop = false);

    // Play spatial sound at world-space position. minDist = full-volume radius,
    // maxDist = silence radius. Uses linear attenuation. Returns 0 on failure.
    // busName: route through a named bus ("" = master).
    uint64_t playSpatial(const std::vector<uint8_t>& pcmData, int sampleRate, int channels,
                         float volume, float pitch, bool loop,
                         float x, float y, float z,
                         float minDist = 1.0f, float maxDist = 20.0f,
                         const std::string& busName = {},
                         AudioAttenuation attenuation = AudioAttenuation::Linear,
                         float rolloff = 1.0f);

    // Update the world-space position of a playing spatial sound.
    void setSoundPosition(uint64_t handle, float x, float y, float z);

    // Re-shape the falloff of a spatial sound that is already running — the
    // Details panel edits a range during play and expects to hear it. No-op
    // for an unknown handle or a 2D voice; the same clamps startSound applies
    // (minDist > 0, maxDist > minDist) apply here.
    void setSoundAttenuation(uint64_t handle, AudioAttenuation model,
                             float minDist, float maxDist, float rolloff);
    // What the voice is currently attenuating with; Linear for an unknown
    // handle. Lets a test see the model landed without reaching into miniaudio.
    AudioAttenuation getSoundAttenuation(uint64_t handle) const;

    // Update the listener transform (call once per frame from AudioListener entity).
    // forward and up should be unit vectors.
    void setListenerTransform(float px, float py, float pz,
                              float fx, float fy, float fz,
                              float ux, float uy, float uz);

    void stop(uint64_t handle);
    void stopAll();
    bool isPlaying(uint64_t handle) const;

    // Free the voices that have played to their end or faded out, each with its
    // copy of the clip; their handles are unknown from then on. Paused, looping
    // and not yet started voices stay. Called by every start and once a frame
    // (AudioSystem::updateSpatial), on the game thread like everything here.
    void reapFinished();

    // ─── Transport / live parameters ─────────────────────────────────────────
    // Everything below is a no-op (or 0) for an unknown handle.

    // Playback position and total length, both in SOURCE PCM frames — i.e. frames
    // of the buffer that was handed to play() (for a trimmed asset: of the trimmed
    // range, from its start), not of the engine's output rate. So
    // `cursor / asset.sampleRate` is the position in seconds no matter what pitch
    // the sound is running at, and no resampler compensation is needed anywhere.
    uint64_t getSoundCursorFrames(uint64_t handle) const;
    uint64_t getSoundLengthFrames(uint64_t handle) const;

    // Jump to `frame` (source frames, clamped by miniaudio to the buffer length).
    void seekSound(uint64_t handle, uint64_t frame);

    // Pause keeping the cursor and the decoded buffer, resume from where it left
    // off. Distinct from stop(), which tears the voice down — for a long clip
    // that difference is a multi-megabyte PCM copy per press. isPlaying() reports
    // false while paused, so a caller that reaps finished voices has to remember
    // it paused this one. Resuming a voice that is not paused does nothing.
    void pauseSound(uint64_t handle);
    void resumeSound(uint64_t handle);
    // Stops / restarts the output device with every voice where it is (the app
    // going to the background and back). No-op without an engine or a device.
    void setDeviceRunning(bool running);
    // True between pauseSound() and resumeSound()/stop(). A script needs this to
    // tell a paused voice from one that has finished — isPlaying() says false
    // for both, and only one of them should be reaped.
    bool isPaused(uint64_t handle) const;

    // Change what play() set up, on a sound that is already running.
    void setSoundLooping(uint64_t handle, bool loop);
    bool isSoundLooping(uint64_t handle) const;
    // Where a spatial sound is (its last play/setSoundPosition); false, and the
    // outputs untouched, for an unknown handle or a 2D voice.
    bool getSoundPosition(uint64_t handle, float& x, float& y, float& z) const;
    void setSoundVolume(uint64_t handle, float volume);
    void setSoundPitch(uint64_t handle, float pitch);
    // Move the voice's volume to `volume` over `seconds`, in a straight line from
    // where it is now (a running fade is taken over there). setSoundVolume ends a
    // fade. A paused voice's fade waits with it. fadeOutSound goes to silence and
    // then frees the voice. 0 seconds or less = at once.
    void fadeSound(uint64_t handle, float volume, float seconds);
    void fadeOutSound(uint64_t handle, float seconds);
    // Cut the voice above `hz`, 0 = off; glides like the buses' runtime low pass.
    void setSoundLowPass(uint64_t handle, float hz);
    // Read back what play()/the setters above left on the voice (during a fade the
    // volume it is at). Unknown handle: 0 for volume (silent), 1 for pitch
    // (unchanged) — the neutral value of each.
    float getSoundVolume(uint64_t handle) const;
    float getSoundPitch(uint64_t handle) const;

    // Sample rate the playing sound is actually being fed to the mixer with, in Hz.
    // Should equal the rate passed to play()/playSpatial(); 0 = unknown handle.
    int  getSoundSampleRate(uint64_t handle) const;

    // ─── Headless mix pull ───────────────────────────────────────────────────

    // Pull `frameCount` mixed frames (f32, interleaved, the engine's channel
    // count and rate) out of the mixer into `out`, as the output device would.
    // Only meaningful in noDevice mode — with a device its thread is the one
    // pulling — and there it is what makes the streamed decode observable at
    // all: a Vorbis voice decodes exactly when frames are asked for. Returns the
    // frames written (0 when not initialised).
    uint64_t readMixedFrames(float* out, uint64_t frameCount);
    int      outputChannels() const;   // 0 when not initialised

    // ─── Offline decode ──────────────────────────────────────────────────────

    // Decode a whole clip to interleaved int16 PCM at its own rate/channels —
    // for the editor's waveform and analysis, and for tests; NOT for playback,
    // which streams. A PCM16 clip is simply copied. Works without init(): it is
    // a pure function of the bytes. Returns false (and leaves outPcm empty) on
    // an empty clip or a stream the decoder rejects.
    static bool decodeToPcm16(const AudioAsset& clip, std::vector<uint8_t>& outPcm);

private:
    // Positional setup for a spatial sound — see playSpatial().
    struct SpatialParams
    {
        float x, y, z, minDist, maxDist;
        AudioAttenuation attenuation;
        float rolloff;
    };

    // Shared body of every play variant: they only differ in the spatialization
    // flag and in the positional setup applied before the sound starts.
    // spatial == nullptr ⇒ non-spatial (play()). `bytes` are interpreted by
    // `encoding` (PCM16 needs sampleRate/channels, Vorbis carries its own).
    // `trim`: the asset's AudioTrim (the asset overloads pass it, the raw-PCM
    // ones nullptr) — the voice plays only that range, see play(const AudioAsset&).
    // `eq`: the EQ in the same stage; nullptr = none. Either one puts the stage in.
    // `envelope`: the curve stage; nullptr = none. `envelopeOffset`: original-
    // clip frame of the bytes' first frame (0 for an asset, which is the whole clip).
    // `start` false: everything but the start, which playLayers gives them together.
    uint64_t startSound(const std::vector<uint8_t>& bytes, AudioEncoding encoding,
                        int sampleRate, int channels,
                        float volume, float pitch, bool loop, const std::string& busName,
                        const SpatialParams* spatial, const HE::AudioTrim* trim = nullptr,
                        const HE::AudioEnvelope* envelope = nullptr, uint64_t envelopeOffset = 0,
                        const HE::AudioEq* eq = nullptr, bool start = true);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
    uint64_t              m_nextHandle = 1;
    bool                  m_initialized = false;
};
