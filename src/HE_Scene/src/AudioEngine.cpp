// MP3 and FLAC use miniaudio's own embedded dr_mp3 / dr_flac (left enabled here).
// Ogg Vorbis comes from the vendored stb_vorbis.c (public domain). miniaudio
// only compiles its Vorbis backend when the stb_vorbis declarations are visible
// BEFORE its implementation (it keys on STB_VORBIS_INCLUDE_STB_VORBIS_H); the
// function bodies follow after it, once, in this translation unit. This must
// not define STB_VORBIS_NO_STDIO: miniaudio's file-path init names
// stb_vorbis_open_filename and would not compile without it.
#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

#define MA_IMPLEMENTATION
#define MA_NO_ENCODING
#include <miniaudio.h>

#undef STB_VORBIS_HEADER_ONLY
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wtautological-compare"
#endif
#include <stb_vorbis.c>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <cstdint>

#include "HorizonScene/AudioEngine.h"
#include "HorizonScene/SteamAudio.h"
#include <Audio/AudioBusConfig.h>
#include <Diagnostics/Log.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <cstring>
#include <string>

// A scene that keeps starting sounds without ever stopping them (a looping clip
// re-triggered every frame) leaks voices until the mixer chokes. Warn once the
// count gets unreasonable rather than letting the audio quietly fall apart.
static constexpr size_t kVoiceWarnThreshold = 128;

// The decoder miniaudio must be told to use for a compressed clip: the bytes
// carry no extension, and auto-detection would try every backend in turn.
static ma_encoding_format encodingFormatOf(AudioEncoding e)
{
    switch (e)
    {
    case AudioEncoding::Mp3:  return ma_encoding_format_mp3;
    case AudioEncoding::Flac: return ma_encoding_format_flac;
    default:                  return ma_encoding_format_vorbis;
    }
}

static const char* encodingName(AudioEncoding e)
{
    switch (e)
    {
    case AudioEncoding::Vorbis: return "Vorbis";
    case AudioEncoding::Mp3:    return "MP3";
    case AudioEncoding::Flac:   return "FLAC";
    default:                    return "PCM";
    }
}

// ─── Volume curve stage ──────────────────────────────────────────────────────
// A clip's volume curve (AudioEdit::envelope) as a miniaudio data source in
// front of the voice's own (the PCM buffer or the Vorbis decoder): it reads the
// inner source, converts to f32 and multiplies by AudioEnvelope::apply. The
// ma_sound reads this one instead, so everything miniaudio does on top — the
// resampler, pitch, volume, spatialisation, the bus — sees the curved signal.
//
// Range and looping stay on the INNER source: its range is the trim, and this
// stage reports its cursor and length unchanged, so the cursor/length/seek
// contract of the header holds with or without a curve. Looping is driven from
// out here (miniaudio's ma_data_source_read_pcm_frames seeks this source back
// to 0 at the inner's end, and onSeek passes that on), which is also why the
// gain must be a pure function of the frame: after the wrap the next read asks
// the inner cursor and lands on the curve's start again.
//
// The same stage runs the clip's EQ (AudioEdit::eq), after the curve: one
// stage in front of the voice rather than two, so a clip with either gets one
// extra read and a clip with neither gets none. It filters at the INNER
// source's rate — the clip's own, before miniaudio's resampler — so the
// coefficients are computed for that rate (AudioEdit.h says so), and a voice
// pitched up an octave hears its EQ an octave up with it, like a filter baked
// into the clip would be.

// The EQ as the mixer thread runs it: coefficients computed on the caller's
// thread (biquadCoefficients is trig — not for the audio thread), identity
// bands left out, so an EQ whose bands are all at 0 dB costs a copy of nothing.
struct EqChain
{
    std::vector<HE::BiquadCoeffs> bands;
};

static std::shared_ptr<const EqChain> makeEqChain(const HE::AudioEq& eq, double sampleRate)
{
    if (eq.isNeutral()) return nullptr;
    auto chain = std::make_shared<EqChain>();
    for (const HE::AudioEqBand& b : eq.bands)
    {
        if (chain->bands.size() >= HE::AudioEq::kMaxBands) break;
        const HE::BiquadCoeffs c = HE::biquadCoefficients(b, sampleRate);
        if (!c.isIdentity()) chain->bands.push_back(c);
    }
    if (chain->bands.empty()) return nullptr;
    return chain;
}

// Run `eq` over `frames` interleaved frames in place. `state` holds kMaxBands
// filters per channel, band-major; it is flushed of denormals afterwards — a
// filter ringing out into silence decays towards them, and they cost x86 a
// hundred times a normal multiply.
static void runEq(const EqChain& eq, std::vector<HE::BiquadState>& state, float* f,
                  uint64_t frames, uint32_t ch)
{
    for (size_t b = 0; b < eq.bands.size(); ++b)
    {
        const HE::BiquadCoeffs& c  = eq.bands[b];
        HE::BiquadState*        st = state.data() + b * ch;
        for (uint64_t i = 0; i < frames; ++i)
            for (uint32_t k = 0; k < ch; ++k)
                f[i * ch + k] = st[k].process(c, f[i * ch + k]);
    }
    for (HE::BiquadState& s : state)
    {
        if (std::fabs(s.z1) < 1.0e-20) s.z1 = 0.0;
        if (std::fabs(s.z2) < 1.0e-20) s.z2 = 0.0;
    }
}

static bool sameEq(const HE::AudioEq& a, const HE::AudioEq& b)
{
    if (a.enabled != b.enabled || a.bands.size() != b.bands.size()) return false;
    for (size_t i = 0; i < a.bands.size(); ++i)
    {
        const HE::AudioEqBand& x = a.bands[i];
        const HE::AudioEqBand& y = b.bands[i];
        if (x.type != y.type || x.freqHz != y.freqHz || x.gainDb != y.gainDb ||
            x.q != y.q || x.enabled != y.enabled)
            return false;
    }
    return true;
}

// ─── Runtime low pass ────────────────────────────────────────────────────────
// The muffling a game sets on a voice, a bus or the whole mix. The cutoff glides
// to a new value, and "off" is a glide up to where the filter passes everything,
// so neither a change nor switching it clicks. Not one more band of the EQ above
// for that reason: a biquad's memory belongs to its coefficients, and the output
// steps when they change under it. This is the same 12 dB per octave (Butterworth)
// as a state variable filter, whose memory is the signal and survives a change.
struct LowPass
{
    std::atomic<float> targetHz{ 0.0f };   // set by the game thread; 0 = off
    // 0 until init() is through: the device mixes before AudioEngine::init knows
    // what it got.
    std::atomic<uint32_t> channels{ 0 };

    // Mixer thread only from there on.
    struct State { double band = 0.0, low = 0.0; };
    std::vector<State> state;              // one per channel
    double             sampleRate = 0.0;
    double             hz         = 0.0;   // where the glide is; 0 = bypassed
    bool               used       = false; // something has passed through already
    double             g = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
    static constexpr double kDamping = 1.41421356237309505;   // 1/Q, Butterworth

    void init(ma_uint32 channelCount, ma_uint32 rate)
    {
        targetHz   = 0.0f;
        hz         = 0.0;
        used       = false;
        sampleRate = rate;
        state.assign(channelCount, State{});
        channels   = channelCount;
    }

    void tune(double toHz)
    {
        hz = toHz;
        g  = std::tan(3.14159265358979323846 * toHz / sampleRate);
        a1 = 1.0 / (1.0 + g * (g + kDamping));
        a2 = g * a1;
        a3 = g * a2;
    }

    void process(float* f, uint64_t frames)
    {
        const uint32_t ch = channels.load();
        if (ch == 0 || frames == 0) return;
        const double wanted = targetHz.load();
        const bool   first  = !used;
        used = true;
        if (wanted <= 0.0 && hz == 0.0) return;   // off: not a sample touched

        const double open   = std::min<double>(HE::AudioEqBand::kMaxFreqHz, 0.49 * sampleRate);
        const double target = wanted <= 0.0 ? open
                            : std::min(std::max<double>(wanted, HE::AudioEqBand::kMinFreqHz), open);
        // Set together with the start of a sound: muffled from its first sample.
        if (first) tune(target);
        else if (hz == 0.0)
        {
            // As if it had been running all along: settled on where the signal is
            // and where it is heading.
            tune(open);
            for (uint32_t k = 0; k < ch; ++k)
            {
                const double slope = frames > 1 ? double(f[ch + k]) - double(f[k]) : 0.0;
                state[k].band = slope / (2.0 * g);
                state[k].low  = f[k] - (kDamping + g) * state[k].band;
            }
        }
        constexpr uint64_t kGlideFrames = 32;    // ~0.7 ms: how often the cutoff moves
        constexpr double   kGlideShare  = 0.1;   // of the way left, so some 35 ms for the whole range
        for (uint64_t i = 0; i < frames;)
        {
            if (hz != target)
                tune(std::fabs(std::log2(target / hz)) < 0.02 ? target
                                                              : hz * std::pow(target / hz, kGlideShare));
            for (const uint64_t end = std::min(i + kGlideFrames, frames); i < end; ++i)
                for (uint32_t k = 0; k < ch; ++k)
                {
                    State&       s    = state[k];
                    const double x    = f[i * ch + k] - s.low;
                    const double band = a1 * s.band + a2 * x;
                    const double low  = s.low + a2 * s.band + a3 * x;
                    s.band = 2.0 * band - s.band;
                    s.low  = 2.0 * low - s.low;
                    f[i * ch + k] = static_cast<float>(low);
                }
        }
        // Denormals, as in runEq. Written so that it catches NaN too: one bad voice
        // would otherwise leave the filter, and with it the whole mix, silent for good.
        for (State& s : state)
        {
            if (!(std::fabs(s.band) >= 1.0e-20)) s.band = 0.0;
            if (!(std::fabs(s.low) >= 1.0e-20))  s.low  = 0.0;
        }
        if (wanted <= 0.0 && hz == open) hz = 0.0;
    }
};

// ─── The stage behind a voice or a bus ───────────────────────────────────────
// A node of miniaudio's graph every voice and every bus passes on its way out:
//   sound → [BinauralNode] → stage → bus group → stage → endpoint
// Wired in when the voice or the bus is made, because putting a node into a path
// that is playing can cost it a mixer block; at rest it copies its input. It runs
//   * a bus's EQ (AudioBusDef::eq), on the summed bus at the mixer's rate, after
//     every voice on it has been resampled, panned and mixed;
//   * the runtime low pass of a voice or a bus;
//   * a voice's fade, a gain behind the voice's own volume. miniaudio's fader
//     would need two stores for a fade-in from volume 0 (volume up, fader down),
//     and a mixer block between them plays at full level; it also hard-clips
//     every gain above 1.
struct StageNode
{
    ma_node_base                   base;     // first: miniaudio hands &base back
    bool                           nodeOk   = false;
    ma_uint32                      channels = 0;
    // Same handover as a voice's EQ (EnvelopeSource): the mixer thread swaps
    // `pending` in with try_lock and never frees a chain itself.
    std::shared_ptr<const EqChain> eq;
    std::shared_ptr<const EqChain> pending;
    std::mutex                     pendingMutex;   // for `pending` and `fade`
    std::atomic<bool>              hasPending{ false };
    std::vector<HE::BiquadState>   state;          // sized with the first EQ

    LowPass lowPass;

    // The fade. `sound` is the voice's; a bus has none and never fades.
    const ma_sound* sound = nullptr;
    struct Fade
    {
        float    to      = 1.0f;
        uint64_t frames  = 0;       // 0 = now (over the click guard's few frames)
        float    from    = 1.0f;    // where it starts, with hasFrom; else where the gain is
        bool     hasFrom = false;
    };
    Fade                  fade;     // the game thread's order, until hasFade drops
    std::atomic<bool>     hasFade{ false };
    // The gain is to drop to 0 first (fadeSound, for a voice at volume 0). Not part
    // of the order: a block that finds the order locked must know this all the same.
    std::atomic<bool>     fromSilence{ false };
    std::atomic<float>    gain{ 1.0f };      // written by the mixer thread …
    std::atomic<uint64_t> fadeLeft{ 0 };     // … in frames
    float                 fadeTo   = 1.0f;   // mixer thread only
    float                 fadeStep = 0.0f;

    ~StageNode() { if (nodeOk) ma_node_uninit(&base, nullptr); }

    // ── Game thread ──
    void orderFade(float to, uint64_t frames)
    {
        if (!std::isfinite(to)) return;   // the next fade would start from it, NaN to the end
        std::lock_guard<std::mutex> lock(pendingMutex);
        // A volume the mixer has not taken yet is where this one starts: volume 0
        // and a fade to 1 in one frame fade in from silence.
        if (!hasFade.load())       fade.hasFrom = false;
        else if (fade.frames == 0) { fade.from = fade.to; fade.hasFrom = true; }
        fade.to     = to;
        fade.frames = frames;
        hasFade.store(true);
    }
    float currentGain() const
    {
        if (hasFade.load() && fade.frames == 0) return fade.to;
        if (hasFade.load() && fade.hasFrom)     return fade.from;
        return fromSilence.load() ? 0.0f : gain.load();
    }
    bool fadeDone() const { return !hasFade.load() && fadeLeft.load() == 0; }

    // ── Mixer thread ──
    void applyFade(float* f, uint64_t frames)
    {
        // Paused, or not started yet: the fade waits with its voice. Not at its end,
        // where a Steam Audio voice still rings (reapFinished) and fades on.
        const bool running = ma_sound_is_playing(sound) == MA_TRUE || ma_sound_at_end(sound) == MA_TRUE;
        float      g       = gain.load();
        uint64_t   left    = fadeLeft.load();
        if (fromSilence.load())
        {
            g = 0.0f;
            gain.store(g);
            fromSilence.store(false);
        }
        if (hasFade.load())
        {
            std::unique_lock<std::mutex> lock(pendingMutex, std::try_to_lock);
            if (lock.owns_lock())
            {
                if (fade.hasFrom) g = fade.from;
                fadeTo = fade.to;
                if (fade.frames == 0 && !running) { g = fadeTo; left = 0; }
                else left = std::max(fade.frames, uint64_t{ HE::AudioEnvelope::kRampFrames });
                fadeStep = left > 0 ? (fadeTo - g) / static_cast<float>(left) : 0.0f;
                gain.store(g);
                fadeLeft.store(left);
                hasFade.store(false);
            }
        }
        if (left == 0 && g == 1.0f) return;
        for (uint64_t i = 0; i < frames; ++i)
        {
            if (running && left > 0) g = fadeTo - fadeStep * static_cast<float>(--left);
            for (ma_uint32 k = 0; k < channels; ++k) f[i * channels + k] *= g;
        }
        gain.store(g);
        fadeLeft.store(left);
    }
};

static void stageProcess(ma_node* node, const float** in, ma_uint32* /*inCount*/,
                         float** out, ma_uint32* outCount)
{
    StageNode& n = *reinterpret_cast<StageNode*>(node);
    if (n.hasPending.load(std::memory_order_acquire))
    {
        std::unique_lock<std::mutex> lock(n.pendingMutex, std::try_to_lock);
        if (lock.owns_lock())
        {
            std::swap(n.eq, n.pending);
            n.hasPending.store(false, std::memory_order_release);
        }
    }
    // Input and output run at one rate, so the output count is the frame count.
    const ma_uint32 frames = *outCount;
    std::memcpy(out[0], in[0], sizeof(float) * frames * n.channels);
    if (n.eq) runEq(*n.eq, n.state, out[0], frames, n.channels);
    n.lowPass.process(out[0], frames);
    if (n.sound) n.applyFade(out[0], frames);
}

static ma_node_vtable g_stageVtable = {
    stageProcess,
    nullptr,   // same rate in and out: no input-count callback
    1, 1,      // one bus in, one out
    0
};

// A stage attached to nothing yet; null when miniaudio cannot make the node.
static std::unique_ptr<StageNode> makeStage(ma_engine& engine)
{
    auto stage = std::make_unique<StageNode>();
    stage->channels = ma_engine_get_channels(&engine);
    stage->lowPass.init(stage->channels, ma_engine_get_sample_rate(&engine));
    ma_node_config cfg = ma_node_config_init();
    cfg.vtable          = &g_stageVtable;
    cfg.pInputChannels  = &stage->channels;
    cfg.pOutputChannels = &stage->channels;
    if (ma_node_init(ma_engine_get_node_graph(&engine), &cfg, nullptr, &stage->base) != MA_SUCCESS)
        return nullptr;
    stage->nodeOk = true;
    return stage;
}

struct EnvelopeSource;
struct EnvelopeNode
{
    ma_data_source_base base;     // first: miniaudio hands &base back to the callbacks
    EnvelopeSource*     owner;
};

struct EnvelopeSource
{
    EnvelopeNode     node{};
    bool             nodeOk      = false;
    ma_data_source*  inner       = nullptr;
    ma_format        innerFormat = ma_format_unknown;
    ma_uint32        channels    = 0;
    ma_uint32        sampleRate  = 0;
    // Original-clip frame of the inner source's frame 0: 0 for an asset (its
    // bytes ARE the clip), the selection's start for the editor's preview copy.
    uint64_t         frameOffset = 0;

    // The curve the mixer thread applies. Only the mixer thread touches
    // `curve`; setSoundEnvelope parks a new one in `pending` and the next read
    // takes it, without ever waiting for the lock (try_lock — a read that
    // misses it keeps the old curve for one more period).
    std::shared_ptr<const HE::AudioEnvelope> curve;
    std::mutex                               pendingMutex;
    std::shared_ptr<const HE::AudioEnvelope> pending;
    std::atomic<bool>                        hasPending{ false };

    // The EQ, handed over the same way as the curve (its own pending slot, so a
    // curve edit and an EQ edit in one frame do not overwrite each other).
    // `eqState` is the filter memory, kMaxBands per channel, band-major, sized
    // once at start: it is kept across a swap, so dragging a band while the
    // clip plays changes the sound without resetting the filter into a click.
    std::shared_ptr<const EqChain> eq;
    std::shared_ptr<const EqChain> eqPending;
    std::atomic<bool>              hasEqPending{ false };
    std::vector<HE::BiquadState>   eqState;

    // Inner-format frames for one chunk of a read; sized once at start so the
    // mixer thread never allocates. Unused when the inner source is already f32.
    static constexpr ma_uint64 kChunkFrames = 512;
    std::vector<uint8_t>       scratch;

    void release()
    {
        if (nodeOk) { ma_data_source_uninit(&node.base); nodeOk = false; }
    }
    ~EnvelopeSource() { release(); }
};

static EnvelopeSource& envOf(ma_data_source* ds)
{
    return *reinterpret_cast<EnvelopeNode*>(ds)->owner;
}

static ma_result envRead(ma_data_source* ds, void* out, ma_uint64 frameCount, ma_uint64* framesRead)
{
    EnvelopeSource& e = envOf(ds);
    if (framesRead) *framesRead = 0;

    if (e.hasPending.load(std::memory_order_acquire))
    {
        std::unique_lock<std::mutex> lock(e.pendingMutex, std::try_to_lock);
        if (lock.owns_lock())
        {
            // Swapped, not moved: the old curve stays parked in `pending` and is
            // freed by the next setSoundEnvelope on the caller's thread, so the
            // mixer thread never runs a deallocation.
            std::swap(e.curve, e.pending);
            e.hasPending.store(false, std::memory_order_release);
        }
    }
    if (e.hasEqPending.load(std::memory_order_acquire))
    {
        std::unique_lock<std::mutex> lock(e.pendingMutex, std::try_to_lock);
        if (lock.owns_lock())
        {
            std::swap(e.eq, e.eqPending);   // the old chain is freed by the caller, as above
            e.hasEqPending.store(false, std::memory_order_release);
        }
    }

    // Where in the ORIGINAL clip this read starts: the inner cursor counts from
    // its range (the trim), so the range's start goes back on.
    ma_uint64 cursor = 0, rangeBeg = 0, rangeEnd = 0;
    ma_data_source_get_cursor_in_pcm_frames(e.inner, &cursor);
    ma_data_source_get_range_in_pcm_frames(e.inner, &rangeBeg, &rangeEnd);
    const uint64_t first = e.frameOffset + rangeBeg + cursor;

    const HE::AudioEnvelope* curve = e.curve.get();
    const EqChain*           eq    = e.eq.get();
    float*    dst   = static_cast<float*>(out);
    ma_uint64 total = 0;
    ma_result rc    = MA_SUCCESS;
    while (total < frameCount)
    {
        const bool direct = e.innerFormat == ma_format_f32 || dst == nullptr;
        const ma_uint64 want = direct ? frameCount - total
                                      : std::min<ma_uint64>(frameCount - total, EnvelopeSource::kChunkFrames);
        ma_uint64 got = 0;
        void* target = dst == nullptr ? nullptr
                     : direct         ? static_cast<void*>(dst + total * e.channels)
                                      : static_cast<void*>(e.scratch.data());
        rc = ma_data_source_read_pcm_frames(e.inner, target, want, &got);
        if (dst && got > 0)
        {
            float* f = dst + total * e.channels;
            if (!direct)
                ma_pcm_convert(f, ma_format_f32, e.scratch.data(), e.innerFormat,
                               got * e.channels, ma_dither_mode_none);
            if (curve)
                curve->apply(f, got, static_cast<int>(e.channels), first + total,
                             static_cast<double>(e.sampleRate));
            if (eq)
                runEq(*eq, e.eqState, f, got, e.channels);
        }
        total += got;
        if (rc != MA_SUCCESS || got < want) break;
    }
    if (framesRead) *framesRead = total;
    if (rc == MA_SUCCESS && total == 0) rc = MA_AT_END;
    return rc;
}

static ma_result envSeek(ma_data_source* ds, ma_uint64 frame)
{
    return ma_data_source_seek_to_pcm_frame(envOf(ds).inner, frame);
}

static ma_result envFormat(ma_data_source* ds, ma_format* format, ma_uint32* channels,
                           ma_uint32* sampleRate, ma_channel* channelMap, size_t channelMapCap)
{
    EnvelopeSource& e = envOf(ds);
    if (format)     *format     = ma_format_f32;
    if (channels)   *channels   = e.channels;
    if (sampleRate) *sampleRate = e.sampleRate;
    if (channelMap && channelMapCap > 0)
        ma_data_source_get_data_format(e.inner, nullptr, nullptr, nullptr, channelMap, channelMapCap);
    return MA_SUCCESS;
}

static ma_result envCursor(ma_data_source* ds, ma_uint64* cursor)
{
    return ma_data_source_get_cursor_in_pcm_frames(envOf(ds).inner, cursor);
}

static ma_result envLength(ma_data_source* ds, ma_uint64* length)
{
    return ma_data_source_get_length_in_pcm_frames(envOf(ds).inner, length);
}

static ma_data_source_vtable g_envelopeVtable = {
    envRead, envSeek, envFormat, envCursor, envLength,
    nullptr,   // onSetLooping: the base keeps the flag, the read loop above acts on it
    0
};

// ─── Steam Audio voice node ─────────────────────────────────────────────────
// With the Steam Audio backend a spatial voice does not use miniaudio's
// spatializer (which only pans left/right): the sound is created without it and
// its output goes through this node instead, between the sound and its bus:
//   sound → BinauralNode → bus group (or endpoint)
// The node downmixes the voice to mono, applies the distance falloff with the
// same curves miniaudio would have used, and renders it through the HRTF for
// the source's direction in the listener's frame. Steam Audio works on whole
// blocks, so the node runs one block behind: it hands out the block it rendered
// last time while it collects the next (kSteamFrameSize frames, ~5 ms at 48 kHz).

// Block size Steam Audio renders in. A power of two near the mixer's own period.
static constexpr int kSteamFrameSize = 256;

// The listener as the mixer thread reads it. AudioEngine::setListenerTransform
// (game thread) writes the fields one by one; a block that sees a half-updated
// pose is wrong for 5 ms, which nobody hears.
struct SpatialListener
{
    std::atomic<float> pos[3];
    std::atomic<float> fwd[3];
    std::atomic<float> up[3];
    // The room's reverb (setRoomReverb), shared by every Steam Audio voice.
    std::atomic<float> reverbTimes[3] = { { 0.0f }, { 0.0f }, { 0.0f } };
    std::atomic<float> reverbWet{ 0.0f };
    SpatialListener()
    {
        const float p[3] = { 0.0f, 0.0f, 0.0f }, f[3] = { 0.0f, 0.0f, -1.0f }, u[3] = { 0.0f, 1.0f, 0.0f };
        for (int i = 0; i < 3; ++i) { pos[i] = p[i]; fwd[i] = f[i]; up[i] = u[i]; }
    }
};

// miniaudio's distance models (ma_attenuation_model_*), for the voices that no
// longer pass through miniaudio's spatializer.
static float spatialDistanceGain(AudioAttenuation model, float d, float lo, float hi, float rolloff)
{
    if (model == AudioAttenuation::None) return 1.0f;
    d = std::min(std::max(d, lo), hi);
    switch (model)
    {
    case AudioAttenuation::Inverse:
        return lo / (lo + rolloff * (d - lo));
    case AudioAttenuation::Exponential:
        return std::pow(d / lo, -rolloff);
    case AudioAttenuation::Linear:
    default:
        return 1.0f - rolloff * (d - lo) / (hi - lo);
    }
}

struct BinauralNode
{
    ma_node_base                             base;     // first: miniaudio hands &base back
    bool                                     nodeOk = false;
    std::unique_ptr<HE::SteamAudio::Binaural> fx;
    const SpatialListener*                   listener = nullptr;
    // The project's Steam Audio options as they were when the voice started.
    bool                                     airAbsorption = false;
    bool                                     occlusion     = false;
    bool                                     reflections   = false;
    // Where to hear the voice from while it arrives by a detour (setSoundPath).
    std::atomic<bool>                        pathActive{ false };
    std::atomic<float>                       pathPos[3] = { { 0.0f }, { 0.0f }, { 0.0f } };
    // From the game thread (setSoundOcclusion), read per block.
    std::atomic<float>                       visibility{ 1.0f };
    std::atomic<float>                       transmission[3] = { { 1.0f }, { 1.0f }, { 1.0f } };

    // Set by the game thread (setSoundPosition / setSoundAttenuation), read per block.
    std::atomic<float> src[3];
    std::atomic<float> minDist{ 1.0f }, maxDist{ 100.0f }, rolloff{ 1.0f };
    std::atomic<int>   model{ 0 };

    // Mixer thread only.
    float inBlock[kSteamFrameSize]     = {};
    float outBlock[2 * kSteamFrameSize] = {};
    int   fill     = 0;
    float gain     = 1.0f;
    bool  gainInit = false;

    BinauralNode() { for (auto& v : src) v = 0.0f; }

    void renderBlock()
    {
        const std::atomic<float>* at = pathActive.load(std::memory_order_relaxed) ? pathPos : src;
        const float sx = at[0].load(std::memory_order_relaxed) - listener->pos[0].load(std::memory_order_relaxed);
        const float sy = at[1].load(std::memory_order_relaxed) - listener->pos[1].load(std::memory_order_relaxed);
        const float sz = at[2].load(std::memory_order_relaxed) - listener->pos[2].load(std::memory_order_relaxed);
        const HE::SpatialDirection dir = HE::listenerRelativeDirection(
            sx, sy, sz,
            listener->fwd[0].load(std::memory_order_relaxed), listener->fwd[1].load(std::memory_order_relaxed),
            listener->fwd[2].load(std::memory_order_relaxed),
            listener->up[0].load(std::memory_order_relaxed), listener->up[1].load(std::memory_order_relaxed),
            listener->up[2].load(std::memory_order_relaxed));

        const float dist = std::sqrt(sx * sx + sy * sy + sz * sz);
        const float lo   = minDist.load(std::memory_order_relaxed);
        const float hi   = maxDist.load(std::memory_order_relaxed);
        float g = spatialDistanceGain(static_cast<AudioAttenuation>(model.load(std::memory_order_relaxed)),
                                      dist, lo, hi, rolloff.load(std::memory_order_relaxed));
        g = std::min(std::max(g, 0.0f), 1.0f);
        if (!gainInit) { gain = g; gainInit = true; }   // a new voice starts at its gain, no ramp up from 1
        // Ramp across the block so a moving source does not step the level.
        for (int i = 0; i < kSteamFrameSize; ++i)
            inBlock[i] *= gain + (g - gain) * (static_cast<float>(i + 1) / kSteamFrameSize);
        gain = g;

        HE::DirectParams direct;
        if (fx && airAbsorption)
        {
            direct.airAbsorption = true;
            fx->airAbsorption(at[0].load(std::memory_order_relaxed), at[1].load(std::memory_order_relaxed),
                              at[2].load(std::memory_order_relaxed),
                              listener->pos[0].load(std::memory_order_relaxed), listener->pos[1].load(std::memory_order_relaxed),
                              listener->pos[2].load(std::memory_order_relaxed), direct.airBands);
        }
        if (fx && occlusion)
        {
            direct.occlusion  = true;
            direct.visibility = visibility.load(std::memory_order_relaxed);
            for (int b = 0; b < 3; ++b) direct.transmission[b] = transmission[b].load(std::memory_order_relaxed);
        }
        if (fx && reflections)
        {
            direct.reflections = true;
            for (int b = 0; b < 3; ++b) direct.reverbTimes[b] = listener->reverbTimes[b].load(std::memory_order_relaxed);
            direct.reverbWet = listener->reverbWet.load(std::memory_order_relaxed);
        }
        if (!fx || !fx->process(inBlock, outBlock, kSteamFrameSize, dir, &direct))
            for (int i = 0; i < kSteamFrameSize; ++i)   // never leave the voice silent on a failed block
                outBlock[2 * i] = outBlock[2 * i + 1] = inBlock[i];
    }
};

static void binauralProcess(ma_node* node, const float** in, ma_uint32* /*inCount*/,
                            float** out, ma_uint32* outCount)
{
    BinauralNode& n = *reinterpret_cast<BinauralNode*>(node);
    const ma_uint32 frames = *outCount;   // one rate in and out, so also the input count
    const float* src = in[0];
    float*       dst = out[0];
    for (ma_uint32 i = 0; i < frames; ++i)
    {
        dst[2 * i]     = n.outBlock[2 * n.fill];
        dst[2 * i + 1] = n.outBlock[2 * n.fill + 1];
        n.inBlock[n.fill] = 0.5f * (src[2 * i] + src[2 * i + 1]);
        if (++n.fill == kSteamFrameSize)
        {
            n.renderBlock();
            n.fill = 0;
        }
    }
}

static ma_node_vtable g_binauralVtable = {
    binauralProcess,
    nullptr,   // same rate in and out
    1, 1,      // the sound in, the bus out
    0
};

// ─── PIMPL ────────────────────────────────────────────────────────────────────

struct ActiveSound
{
    // Owns the voice's bytes: int16 PCM for a PCM16 clip, the Ogg stream for a
    // Vorbis one. Exactly one of buffer/decoder is live, and `source` points at
    // it — everything after startSound() goes through the data-source interface
    // and never needs to know which.
    std::vector<uint8_t> bytes;
    ma_audio_buffer      buffer;
    ma_decoder           decoder;
    ma_data_source*      source   = nullptr;
    ma_sound             sound;
    bool                 bufferOk  = false;
    bool                 decoderOk = false;
    bool                 soundOk   = false;
    // Set by pauseSound(), cleared by resumeSound(). miniaudio itself has no
    // paused state: a paused voice and a finished one both answer "not playing".
    bool                 paused    = false;
    // The bus the voice was routed through ("" = master, also when the named
    // bus did not exist and the voice fell back). removeBus() stops the voices
    // on a bus before tearing the group down, and this is how it finds them.
    std::string          busName;
    // What the voice attenuates with; only meaningful for a spatial voice.
    AudioAttenuation     attenuation = AudioAttenuation::Linear;
    bool                 spatial     = false;
    // The volume-curve/EQ stage in front of `source`, when the voice has one
    // (EnvelopeSource above); the sound then reads from it instead.
    std::unique_ptr<EnvelopeSource> env;
    // Whether the stage runs a (non-neutral) EQ right now, as the caller last
    // set it — what hasSoundEq answers without touching the mixer's copy.
    bool                 eqActive    = false;

    // The Steam Audio stage between the sound and its bus (BinauralNode), when
    // the voice was started under that backend.
    std::unique_ptr<BinauralNode> bin;

    // The last node before the bus: fade and low pass (StageNode).
    std::unique_ptr<StageNode> stage;
    // Once a voice has been faded, the stage carries its volume and miniaudio's
    // own stays what it was: one value to change, so never half a change to hear.
    bool                 faded     = false;
    bool                 fadingOut = false;   // fadeOutSound(): gone when the fade is over
    // Engine time until which an ended Steam Audio voice still rings (reapFinished).
    uint64_t             tailEnd   = 0;

    ma_data_source* voiceSource() { return env ? &env->node.base : source; }

    bool fadedOut() const { return fadingOut && stage->fadeDone(); }
    // Nothing more to come, ever: at its end and stopped by the mixer (one period
    // after its last frame), or faded out. A paused, a looping and a voice that
    // waits for its start time are not at their end, however little they play.
    bool finished() const
    {
        return fadedOut() || (ma_sound_at_end(&sound) == MA_TRUE &&
                              ma_node_get_state(&sound) == ma_node_state_stopped);
    }

    // Order matters: out of the mix first, then from the sound down to what it
    // reads: the curve stage reads from the data source, so that goes last.
    void release()
    {
        if (stage)     ma_node_detach_output_bus(&stage->base, 0);
        if (soundOk)   { ma_sound_stop(&sound); ma_sound_uninit(&sound); soundOk = false; }
        // The node after the sound that feeds it, its effect before the node is gone.
        if (bin)       { if (bin->nodeOk) ma_node_uninit(&bin->base, nullptr); bin->fx.reset(); bin.reset(); }
        stage.reset();
        env.reset();
        if (bufferOk)  { ma_audio_buffer_uninit(&buffer); bufferOk = false; }
        if (decoderOk) { ma_decoder_uninit(&decoder);     decoderOk = false; }
        source = nullptr;
    }
    // A voice that startSound() gives up on half-built still hands its miniaudio
    // objects back; stop()/stopAll() release before erasing, so this is a no-op there.
    ~ActiveSound() { release(); }
};

struct BusData
{
    ma_sound_group group;
    bool           groupOk = false;
    // The volume the bus is meant to have. The group carries 0 while muted,
    // so the fader's value has to live here or a mute would forget it.
    float          volume  = 1.0f;
    bool           muted   = false;
    // The player's setting (Engine::Settings::Audio), a second factor on the
    // fader: a script's fade and the menu slider no longer overwrite each other.
    float          playerGain = 1.0f;
    // The game's runtime value (Engine::Audio::Mixer): ducking and fades, never
    // saved, a third factor so it overwrites neither the project nor the player.
    float          runtimeGain = 1.0f;
    float          effective() const { return muted ? 0.0f : volume * playerGain * runtimeGain; }
    // The bus's EQ as last set (setBusEq compares against it, so the mixer
    // re-applying the project every frame costs a compare), whether it is
    // filtering, and the node that runs it and the runtime low pass.
    HE::AudioEq                eq;
    bool                       eqActive = false;
    std::unique_ptr<StageNode> stage;

    // Group first — it is what feeds the node — then the node.
    void release()
    {
        if (groupOk) { ma_sound_group_uninit(&group); groupOk = false; }
        stage.reset();
    }
};

struct AudioEngine::Impl
{
    ma_engine                                        engine;
    bool                                             engineOk = false;
    std::unordered_map<uint64_t, std::unique_ptr<ActiveSound>> sounds;
    std::unordered_map<std::string, std::unique_ptr<BusData>>  buses;
    // The master fader, remembered for the same reason a bus's is: the engine
    // carries 0 while muted.
    float masterVolume = 1.0f;
    bool  masterMuted  = false;
    float masterPlayerGain = 1.0f;   // the player's master setting, as BusData::playerGain
    float masterRuntimeGain = 1.0f;  // the game's runtime master, as BusData::runtimeGain
    float masterEffective() const
    { return masterMuted ? 0.0f : masterVolume * masterPlayerGain * masterRuntimeGain; }
    // The runtime low pass of the master. The master is no node of the graph, so
    // it runs over the finished mix (ma_engine_config::onProcess, see init).
    LowPass masterLowPass;

    // The optional Steam Audio spatialiser (SteamAudio.h). `spatialRequested` is
    // what the project/UI asked for, `spatialActive` what is really running: they
    // differ when the build lacks the SDK or the library did not load.
    HE::SteamAudio          steam;
    SpatialListener         listener;
    HE::AudioSpatialBackend spatialRequested = HE::AudioSpatialBackend::Miniaudio;
    HE::AudioSpatialBackend spatialActive    = HE::AudioSpatialBackend::Miniaudio;
    std::string             spatialStatus    = "miniaudio";
    HE::AudioSteamOptions   steamOptions;
};

// ─── AudioEngine ─────────────────────────────────────────────────────────────

AudioEngine::AudioEngine() : m_impl(std::make_unique<Impl>()) {}

AudioEngine::~AudioEngine() { shutdown(); }

bool AudioEngine::init(bool noDevice)
{
    if (m_initialized) return true;

    ma_engine_config cfg = ma_engine_config_init();
    if (noDevice)
    {
        cfg.noDevice   = MA_TRUE;
        cfg.channels   = 2;
        cfg.sampleRate = 48000;
    }
    cfg.onProcess = [](void* lowPass, float* mix, ma_uint64 frames)
    { static_cast<LowPass*>(lowPass)->process(mix, frames); };
    cfg.pProcessUserData = &m_impl->masterLowPass;

    const ma_result rc = ma_engine_init(&cfg, &m_impl->engine);
    if (rc != MA_SUCCESS)
    {
        // Worth an error even in noDevice mode: without it the whole game is
        // silent and nothing anywhere says why.
        HE_LOG_ERROR(Audio, "miniaudio engine init failed (%s), result %d — audio disabled",
                     noDevice ? "no-device mode" : "device mode", static_cast<int>(rc));
        return false;
    }

    m_impl->engineOk     = true;
    m_impl->masterVolume = 1.0f;   // a fresh engine, whatever the last one was left at
    m_impl->masterMuted  = false;
    m_impl->masterLowPass.init(ma_engine_get_channels(&m_impl->engine),
                               ma_engine_get_sample_rate(&m_impl->engine));
    m_initialized        = true;
    HE_LOG_INFO(Audio, "Audio engine ready: %u Hz, %u channel(s)%s",
                ma_engine_get_sample_rate(&m_impl->engine),
                ma_engine_get_channels(&m_impl->engine),
                noDevice ? " (no output device — headless)" : "");
    // A request made before the engine existed (or kept across a shutdown).
    if (m_impl->spatialRequested == HE::AudioSpatialBackend::SteamAudio)
        setSpatialBackend(HE::AudioSpatialBackend::SteamAudio);
    return true;
}

void AudioEngine::setDeviceRunning(bool running)
{
    if (!m_initialized || !ma_engine_get_device(&m_impl->engine)) return;
    if (running) ma_engine_start(&m_impl->engine);
    else         ma_engine_stop(&m_impl->engine);
}

void AudioEngine::shutdown()
{
    if (!m_initialized) return;
    HE_LOG_INFO(Audio, "Audio engine shutting down (%zu active voice(s), %zu bus(es))",
                m_impl->sounds.size(), m_impl->buses.size());
    stopAll();
    // Uninit buses before engine teardown
    for (auto& [name, bus] : m_impl->buses)
        bus->release();
    m_impl->buses.clear();
    // Active falls back with the engine; the request stays, so the next init()
    // (a project reload) can honour it again.
    m_impl->steam.shutdown();
    m_impl->spatialActive = HE::AudioSpatialBackend::Miniaudio;
    m_impl->spatialStatus = "miniaudio";
    ma_engine_uninit(&m_impl->engine);
    m_impl->masterLowPass.channels = 0;
    m_impl->engineOk  = false;
    m_initialized     = false;
}

// ─── Bus management ────────────────────────────────────────────────────────────
bool AudioEngine::createBus(const std::string& name, float volume)
{
    if (!m_initialized || name.empty()) return false;
    if (m_impl->buses.count(name)) return true; // idempotent

    auto bus = std::make_unique<BusData>();
    bus->stage = makeStage(m_impl->engine);
    if (!bus->stage || ma_sound_group_init(&m_impl->engine, MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT,
                                           nullptr, &bus->group) != MA_SUCCESS)
    {
        HE_LOG_ERROR(Audio, "Failed to create audio bus '%s' — sounds routed to it "
                            "will fall back to the master bus", name.c_str());
        return false;
    }
    bus->groupOk = true;
    // Downstream first, so the group is never attached to a node that leads nowhere.
    ma_node_attach_output_bus(&bus->stage->base, 0, ma_engine_get_endpoint(&m_impl->engine), 0);
    ma_node_attach_output_bus(&bus->group, 0, &bus->stage->base, 0);
    bus->volume  = volume < 0.0f ? 0.0f : volume;
    ma_sound_group_set_volume(&bus->group, bus->volume);
    m_impl->buses.emplace(name, std::move(bus));
    HE_LOG_DEBUG(Audio, "Created audio bus '%s' at volume %.2f", name.c_str(), volume);
    return true;
}

void AudioEngine::setBusVolume(const std::string& name, float volume)
{
    if (!m_initialized) return;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return;
    BusData& bus = *it->second;
    bus.volume = volume < 0.0f ? 0.0f : volume;
    // A muted bus stays silent; the new value is what unmute restores.
    ma_sound_group_set_volume(&bus.group, bus.effective());
}

void AudioEngine::setBusPlayerGain(const std::string& name, float gain)
{
    if (!m_initialized) return;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return;
    it->second->playerGain = gain < 0.0f ? 0.0f : gain;
    ma_sound_group_set_volume(&it->second->group, it->second->effective());
}

void AudioEngine::setMasterPlayerGain(float gain)
{
    if (!m_initialized) return;
    m_impl->masterPlayerGain = gain < 0.0f ? 0.0f : gain;
    ma_engine_set_volume(&m_impl->engine, m_impl->masterEffective());
}

void AudioEngine::resetPlayerGains()
{
    if (!m_initialized) return;
    for (auto& [name, bus] : m_impl->buses)
        if (bus->groupOk) { bus->playerGain = 1.0f; ma_sound_group_set_volume(&bus->group, bus->effective()); }
    setMasterPlayerGain(1.0f);
}

void AudioEngine::setBusRuntimeGain(const std::string& name, float gain)
{
    if (!m_initialized) return;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return;
    it->second->runtimeGain = gain < 0.0f ? 0.0f : gain;
    ma_sound_group_set_volume(&it->second->group, it->second->effective());
}

float AudioEngine::getBusRuntimeGain(const std::string& name) const
{
    if (!m_initialized) return 1.0f;
    auto it = m_impl->buses.find(name);
    return it == m_impl->buses.end() || !it->second->groupOk ? 1.0f : it->second->runtimeGain;
}

void AudioEngine::setMasterRuntimeGain(float gain)
{
    if (!m_initialized) return;
    m_impl->masterRuntimeGain = gain < 0.0f ? 0.0f : gain;
    ma_engine_set_volume(&m_impl->engine, m_impl->masterEffective());
}

float AudioEngine::getMasterRuntimeGain() const
{
    return m_initialized ? m_impl->masterRuntimeGain : 1.0f;
}

void AudioEngine::setBusRuntimeLowPass(const std::string& name, float hz)
{
    auto it = m_impl->buses.find(name);
    if (it != m_impl->buses.end()) it->second->stage->lowPass.targetHz = hz > 0.0f ? hz : 0.0f;
}

void AudioEngine::setMasterRuntimeLowPass(float hz)
{
    if (m_initialized) m_impl->masterLowPass.targetHz = hz > 0.0f ? hz : 0.0f;
}

void AudioEngine::resetRuntimeGains()
{
    if (!m_initialized) return;
    for (auto& [name, bus] : m_impl->buses)
    {
        if (bus->groupOk) { bus->runtimeGain = 1.0f; ma_sound_group_set_volume(&bus->group, bus->effective()); }
        setBusRuntimeLowPass(name, 0.0f);
    }
    setMasterRuntimeGain(1.0f);
    setMasterRuntimeLowPass(0.0f);
}

float AudioEngine::getBusVolume(const std::string& name) const
{
    if (!m_initialized) return 1.0f;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return 1.0f;
    return it->second->volume;
}

bool AudioEngine::hasBus(const std::string& name) const
{
    return m_impl->buses.count(name) > 0;
}

bool AudioEngine::removeBus(const std::string& name)
{
    if (!m_initialized) return false;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end()) return false;

    // The voices first: a sound whose group is gone reads freed memory on the
    // next mix. release() detaches it from the graph before the group goes.
    size_t stopped = 0;
    for (auto s = m_impl->sounds.begin(); s != m_impl->sounds.end(); )
    {
        if (s->second->busName == name)
        {
            s->second->release();
            s = m_impl->sounds.erase(s);
            ++stopped;
        }
        else ++s;
    }
    it->second->release();
    m_impl->buses.erase(it);
    HE_LOG_DEBUG(Audio, "Removed audio bus '%s' (%zu voice(s) stopped)", name.c_str(), stopped);
    return true;
}

std::vector<std::string> AudioEngine::busNames() const
{
    std::vector<std::string> names;
    names.reserve(m_impl->buses.size());
    for (const auto& [name, bus] : m_impl->buses) names.push_back(name);
    std::sort(names.begin(), names.end());
    return names;
}

void AudioEngine::setBusMuted(const std::string& name, bool muted)
{
    if (!m_initialized) return;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return;
    BusData& bus = *it->second;
    if (bus.muted == muted) return;
    bus.muted = muted;
    ma_sound_group_set_volume(&bus.group, bus.effective());
}

bool AudioEngine::isBusMuted(const std::string& name) const
{
    auto it = m_impl->buses.find(name);
    return it != m_impl->buses.end() && it->second->muted;
}

void AudioEngine::setMasterVolume(float volume)
{
    if (!m_initialized) return;
    m_impl->masterVolume = volume < 0.0f ? 0.0f : volume;
    ma_engine_set_volume(&m_impl->engine, m_impl->masterEffective());
}

float AudioEngine::getMasterVolume() const
{
    if (!m_initialized) return 1.0f;
    return m_impl->masterVolume;
}

void AudioEngine::setMasterMuted(bool muted)
{
    if (!m_initialized || m_impl->masterMuted == muted) return;
    m_impl->masterMuted = muted;
    ma_engine_set_volume(&m_impl->engine, m_impl->masterEffective());
}

bool AudioEngine::isMasterMuted() const
{
    return m_initialized && m_impl->masterMuted;
}

int AudioEngine::busVoiceCount(const std::string& name) const
{
    int n = 0;
    for (const auto& [handle, snd] : m_impl->sounds)
        if (snd->busName == name) ++n;
    return n;
}

void AudioEngine::applyBusConfig(const HE::AudioBusConfig& config)
{
    if (!m_initialized) return;
    setMasterVolume(config.masterVolume);
    // Only on a change: a failed Steam Audio load must not be retried (and
    // logged) on every project reload and every Play.
    if (config.spatialBackend != m_impl->spatialRequested)
        setSpatialBackend(config.spatialBackend);
    setSteamOptions(config.steam);
    for (const HE::AudioBusDef& def : config.buses)
    {
        if (!createBus(def.name, def.volume)) continue;   // createBus logged it
        setBusVolume(def.name, def.volume);               // an existing bus: only the volume
        setBusEq(def.name, def.eq);                       // a compare when unchanged
    }
}

bool AudioEngine::steamAudioCompiledIn() { return HE::SteamAudio::compiledIn(); }

void AudioEngine::setSoundOcclusion(uint64_t handle, float visibility, const float transmission[3])
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->bin) return;
    BinauralNode& n = *it->second->bin;
    n.visibility.store(std::min(std::max(visibility, 0.0f), 1.0f), std::memory_order_relaxed);
    for (int b = 0; b < 3; ++b)
        n.transmission[b].store(std::min(std::max(transmission[b], 0.0f), 1.0f), std::memory_order_relaxed);
}

void AudioEngine::setSoundPath(uint64_t handle, bool active, float x, float y, float z)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->bin) return;
    BinauralNode& n = *it->second->bin;
    n.pathPos[0].store(x, std::memory_order_relaxed);
    n.pathPos[1].store(y, std::memory_order_relaxed);
    n.pathPos[2].store(z, std::memory_order_relaxed);
    n.pathActive.store(active, std::memory_order_relaxed);
}

void AudioEngine::setRoomReverb(const float reverbTimes[3], float wet)
{
    SpatialListener& l = m_impl->listener;
    for (int b = 0; b < 3; ++b)
        l.reverbTimes[b].store(std::min(std::max(reverbTimes[b], 0.0f), 4.0f), std::memory_order_relaxed);
    l.reverbWet.store(std::min(std::max(wet, 0.0f), 1.0f), std::memory_order_relaxed);
}

void AudioEngine::setSteamOptions(const HE::AudioSteamOptions& options) { m_impl->steamOptions = options; }
const HE::AudioSteamOptions& AudioEngine::steamOptions() const { return m_impl->steamOptions; }

HE::AudioSpatialBackend AudioEngine::spatialBackend() const          { return m_impl->spatialActive; }
HE::AudioSpatialBackend AudioEngine::requestedSpatialBackend() const { return m_impl->spatialRequested; }
std::string             AudioEngine::spatialBackendStatus() const    { return m_impl->spatialStatus; }

bool AudioEngine::setSpatialBackend(HE::AudioSpatialBackend backend)
{
    Impl& s = *m_impl;
    s.spatialRequested = backend;

    if (backend == HE::AudioSpatialBackend::Miniaudio)
    {
        // Voices already running keep their Steam Audio stage until they end (a
        // sound is not re-routed mid-flight); the library stays open for them and
        // closes with the engine. New voices use miniaudio from now on.
        bool inUse = false;
        for (const auto& [handle, snd] : s.sounds)
            if (snd->bin) { inUse = true; break; }
        if (!inUse) s.steam.shutdown();
        s.spatialActive = HE::AudioSpatialBackend::Miniaudio;
        s.spatialStatus = "miniaudio";
        return true;
    }

    // Steam Audio.
    s.spatialActive = HE::AudioSpatialBackend::Miniaudio;   // until proven otherwise
    if (!HE::SteamAudio::compiledIn())
    {
        s.spatialStatus = "Steam Audio is not in this build (HE_ENABLE_STEAM_AUDIO=OFF); using miniaudio";
        HE_LOG_WARN(Audio, "%s", s.spatialStatus.c_str());
        return false;
    }
    if (!m_initialized)
    {
        // Remembered; applied by the next applyBusConfig/setSpatialBackend after init.
        s.spatialStatus = "Steam Audio requested; waiting for the audio engine";
        return false;
    }
    if (!s.steam.init(static_cast<int>(ma_engine_get_sample_rate(&s.engine)), kSteamFrameSize))
    {
        s.spatialStatus = "Steam Audio unavailable: " + s.steam.lastError() + "; using miniaudio";
        HE_LOG_WARN(Audio, "%s", s.spatialStatus.c_str());
        return false;
    }
    s.spatialActive = HE::AudioSpatialBackend::SteamAudio;
    s.spatialStatus = std::string("Steam Audio ") + HE::SteamAudio::version() + " active";
    return true;
}

bool AudioEngine::setBusEq(const std::string& name, const HE::AudioEq& eq)
{
    if (!m_initialized) return false;
    auto it = m_impl->buses.find(name);
    if (it == m_impl->buses.end() || !it->second->groupOk) return false;
    BusData& bus = *it->second;
    if (sameEq(bus.eq, eq)) return true;
    bus.eq = eq;

    std::shared_ptr<const EqChain> chain =
        makeEqChain(eq, static_cast<double>(ma_engine_get_sample_rate(&m_impl->engine)));
    bus.eqActive = chain != nullptr;
    StageNode& n = *bus.stage;
    if (n.state.empty()) n.state.assign(HE::AudioEq::kMaxBands * n.channels, HE::BiquadState{});
    std::lock_guard<std::mutex> lock(n.pendingMutex);
    n.pending = std::move(chain);
    n.hasPending.store(true, std::memory_order_release);
    return true;
}

bool AudioEngine::hasBusEq(const std::string& name) const
{
    auto it = m_impl->buses.find(name);
    return it != m_impl->buses.end() && it->second->eqActive;
}

int AudioEngine::outputSampleRate() const
{
    return m_initialized ? static_cast<int>(ma_engine_get_sample_rate(&m_impl->engine)) : 0;
}

// The falloff of a spatial voice, from startSound() and setSoundAttenuation()
// alike so the two cannot clamp differently. minDist is kept above zero (the
// inverse and exponential curves divide by it) and maxDist above minDist (a
// degenerate pair makes miniaudio attenuate nothing, which is not what a range
// of 0 means to anybody).
static void applyAttenuation(ActiveSound& snd, AudioAttenuation model,
                             float minDist, float maxDist, float rolloff)
{
    ma_attenuation_model m = ma_attenuation_model_linear;
    switch (model)
    {
    case AudioAttenuation::Linear:      m = ma_attenuation_model_linear;      break;
    case AudioAttenuation::Inverse:     m = ma_attenuation_model_inverse;     break;
    case AudioAttenuation::Exponential: m = ma_attenuation_model_exponential; break;
    case AudioAttenuation::None:        m = ma_attenuation_model_none;        break;
    }
    const float lo = minDist > 0.0f ? minDist : 0.01f;
    const float hi = maxDist > lo   ? maxDist : lo + 1.0f;
    snd.attenuation = model;
    ma_sound_set_attenuation_model(&snd.sound, m);
    ma_sound_set_min_distance(&snd.sound, lo);
    ma_sound_set_max_distance(&snd.sound, hi);
    ma_sound_set_rolloff(&snd.sound, rolloff > 0.0f ? rolloff : 0.0f);
    if (snd.bin)   // the Steam Audio stage applies the falloff itself
    {
        snd.bin->model.store(static_cast<int>(model), std::memory_order_relaxed);
        snd.bin->minDist.store(lo, std::memory_order_relaxed);
        snd.bin->maxDist.store(hi, std::memory_order_relaxed);
        snd.bin->rolloff.store(rolloff > 0.0f ? rolloff : 0.0f, std::memory_order_relaxed);
    }
}

// Everything the play variants have in common — the byte copy, the data source
// (PCM buffer or Vorbis decoder), the bus routing and the start. Only the
// spatialization flag and the positional setup below differ, so this is
// written once.
uint64_t AudioEngine::startSound(const std::vector<uint8_t>& bytes, AudioEncoding encoding,
                                  int sampleRate, int channels,
                                  float volume, float pitch, bool loop,
                                  const std::string& busName,
                                  const SpatialParams* spatial,
                                  const HE::AudioTrim* trim,
                                  const HE::AudioEnvelope* envelope,
                                  uint64_t envelopeOffset,
                                  const HE::AudioEq* eq,
                                  bool start)
{
    reapFinished();
    if (!m_initialized)
    {
        HE_LOG_THROTTLE(Audio, Warning, 5.0, "%s",
                        "Sound requested but the audio engine is not initialised — ignored");
        return 0;
    }
    if (bytes.empty())
    {
        HE_LOG_WARN(Audio, "%s", "Sound requested with empty clip data — ignored "
                                 "(the clip asset probably failed to decode)");
        return 0;
    }

    auto snd = std::make_unique<ActiveSound>();
    snd->bytes = bytes;
    ma_uint64 frameCount = 0;   // for the trace line only; 0 = unknown (streamed)

    if (audioIsCompressed(encoding))
    {
        // The Ogg pages stay compressed in `bytes`; ma_decoder pulls and decodes
        // just the frames the mixer asks for, on the mixer thread. Output format
        // f32 (all stb_vorbis can produce, and what the engine mixes in), rate and
        // channels left at 0 = the stream's own: a resampler INSIDE the decoder
        // would make cursor/length count engine frames and break the source-frame
        // contract in the header — the sound's own resampler handles the rate.
        ma_decoder_config dcfg = ma_decoder_config_init(ma_format_f32, 0, 0);
        dcfg.encodingFormat = encodingFormatOf(encoding);
        const ma_result rc = ma_decoder_init_memory(snd->bytes.data(), snd->bytes.size(),
                                                    &dcfg, &snd->decoder);
        if (rc != MA_SUCCESS)
        {
            HE_LOG_ERROR(Audio, "%s decoder init failed (%zu bytes, result %d) — "
                                "the clip is not a playable stream of that format",
                         encodingName(encoding), snd->bytes.size(), static_cast<int>(rc));
            return 0;
        }
        snd->decoderOk = true;
        snd->source    = &snd->decoder;
        // Report what the stream says, not what the asset claims, so a stale
        // AUMI chunk cannot hide behind the numbers in the log.
        ma_uint32 rate = 0, ch = 0;
        ma_decoder_get_data_format(&snd->decoder, nullptr, &ch, &rate, nullptr, 0);
        sampleRate = static_cast<int>(rate);
        channels   = static_cast<int>(ch);
        ma_decoder_get_length_in_pcm_frames(&snd->decoder, &frameCount);
    }
    else
    {
        if (sampleRate <= 0 || channels <= 0)
        {
            HE_LOG_WARN(Audio, "Sound requested with invalid format (%d Hz, %d channel(s)) — ignored",
                        sampleRate, channels);
            return 0;
        }

        frameCount = snd->bytes.size() / (sizeof(int16_t) * static_cast<size_t>(channels));

        ma_audio_buffer_config bcfg = ma_audio_buffer_config_init(
            ma_format_s16,
            static_cast<ma_uint32>(channels),
            frameCount,
            snd->bytes.data(),
            nullptr);
        // ma_audio_buffer_config_init() hardcodes sampleRate = 0 (a documented
        // miniaudio TODO for 0.12), and a zero rate makes ma_sound_init_from_data_source()
        // fall back to the engine's rate and skip the resampler entirely — a 44.1 kHz
        // clip would then play back ~9% too fast on the 48 kHz engine. Set it explicitly.
        bcfg.sampleRate = static_cast<ma_uint32>(sampleRate);

        if (ma_audio_buffer_init(&bcfg, &snd->buffer) != MA_SUCCESS)
        {
            HE_LOG_ERROR(Audio, "Audio buffer init failed (%llu frames, %d Hz, %d channel(s))",
                         static_cast<unsigned long long>(frameCount), sampleRate, channels);
            return 0;
        }
        snd->bufferOk = true;
        snd->source   = &snd->buffer;
    }

    // The asset's trim: the data source's range, which miniaudio honours for the
    // PCM buffer and the Vorbis decoder alike — reading, looping (loop points are
    // relative to the range) and seeking all stay inside it, and cursor/length
    // count from its start. Set before the sound exists, so not a frame outside
    // the range is ever mixed. A Vorbis stream whose length the decoder cannot
    // tell (0) keeps "to the end" as an open end rather than resolving against 0.
    bool trimmed = false;
    if (trim && !trim->isDefault())
    {
        ma_uint64 beg = trim->startFrame;
        ma_uint64 end = trim->endFrame == 0 ? ~static_cast<ma_uint64>(0) : trim->endFrame;
        if (frameCount > 0)
        {
            const HE::AudioTrim::Range r = trim->resolve(frameCount);
            beg = r.begin;
            end = r.end;
        }
        trimmed = ma_data_source_set_range_in_pcm_frames(snd->source, beg, end) == MA_SUCCESS;
        if (!trimmed)
            HE_LOG_WARN(Audio, "Could not apply the clip's trim [%llu, %llu) — playing it whole",
                        static_cast<unsigned long long>(beg), static_cast<unsigned long long>(end));
    }

    // The volume curve and the EQ, as a stage the sound reads through
    // (EnvelopeSource). Built after the trim so it sees the trimmed inner source.
    if (envelope || eq)
    {
        auto env = std::make_unique<EnvelopeSource>();
        env->inner       = snd->source;
        env->frameOffset = envelopeOffset;
        ma_data_source_get_data_format(snd->source, &env->innerFormat, &env->channels,
                                       &env->sampleRate, nullptr, 0);
        if (envelope && !envelope->empty())
            env->curve = std::make_shared<const HE::AudioEnvelope>(*envelope);
        if (eq)
            env->eq = makeEqChain(*eq, static_cast<double>(env->sampleRate));
        env->eqState.assign(HE::AudioEq::kMaxBands * env->channels, HE::BiquadState{});
        env->scratch.resize(static_cast<size_t>(EnvelopeSource::kChunkFrames) * env->channels *
                            ma_get_bytes_per_sample(env->innerFormat));
        env->node.owner = env.get();
        ma_data_source_config dscfg = ma_data_source_config_init();
        dscfg.vtable = &g_envelopeVtable;
        if (env->channels == 0 || env->sampleRate == 0 ||
            ma_data_source_init(&dscfg, &env->node.base) != MA_SUCCESS)
        {
            HE_LOG_ERROR(Audio, "%s", "Could not set up the clip's volume curve — playing it without");
        }
        else
        {
            env->nodeOk   = true;
            snd->eqActive = env->eq != nullptr;
            snd->env      = std::move(env);
        }
    }

    // Route through bus if found, otherwise null (master)
    ma_sound_group* busGroup = nullptr;
    if (!busName.empty()) {
        auto it = m_impl->buses.find(busName);
        if (it != m_impl->buses.end() && it->second->groupOk)
        {
            busGroup     = &it->second->group;
            snd->busName = busName;   // recorded only when the routing took
        }
        else
            HE_LOG_WARN(Audio, "Sound routed to unknown bus '%s' — playing on the master bus "
                               "(bus volume/mute will not apply)", busName.c_str());
    }

    // Spatial sounds pass no flag — positioning enabled — unless Steam Audio is
    // the active backend and the mixer is stereo (the HRTF renders two channels):
    // then the sound skips miniaudio's spatializer and attaches to a BinauralNode
    // instead of the bus, which feeds the bus.
    const bool viaSteam = spatial && m_impl->spatialActive == HE::AudioSpatialBackend::SteamAudio &&
                          ma_engine_get_channels(&m_impl->engine) == 2;
    if (viaSteam)
    {
        auto bin = std::make_unique<BinauralNode>();
        bin->fx = m_impl->steam.createBinaural();
        ma_uint32 stereo = 2;
        ma_node_config ncfg = ma_node_config_init();
        ncfg.vtable          = &g_binauralVtable;
        ncfg.pInputChannels  = &stereo;
        ncfg.pOutputChannels = &stereo;
        if (!bin->fx)
            HE_LOG_WARN(Audio, "Steam Audio could not create a voice effect — this voice uses miniaudio: %s",
                        m_impl->steam.lastError().c_str());
        else if (ma_node_init(ma_engine_get_node_graph(&m_impl->engine), &ncfg, nullptr, &bin->base) != MA_SUCCESS)
            HE_LOG_WARN(Audio, "%s", "Could not add the Steam Audio stage to the mixer — this voice uses miniaudio");
        else
        {
            bin->nodeOk   = true;
            bin->listener      = &m_impl->listener;
            bin->airAbsorption = m_impl->steamOptions.airAbsorption;
            bin->occlusion     = m_impl->steamOptions.occlusion;
            bin->reflections   = m_impl->steamOptions.reflections;
            bin->src[0] = spatial->x; bin->src[1] = spatial->y; bin->src[2] = spatial->z;
            snd->bin = std::move(bin);
        }
    }

    snd->stage = makeStage(m_impl->engine);
    ma_uint32 flags = MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT;
    if (!spatial || snd->bin) flags |= MA_SOUND_FLAG_NO_SPATIALIZATION;
    if (!snd->stage ||
        ma_sound_init_from_data_source(&m_impl->engine, snd->voiceSource(), flags, nullptr,
                                       &snd->sound) != MA_SUCCESS)
    {
        HE_LOG_ERROR(Audio, "%s", "Sound init from data source failed");
        snd->release();
        return 0;
    }
    snd->soundOk = true;
    snd->stage->sound = &snd->sound;
    // Downstream first, as for a bus: a node leads somewhere before anything feeds it.
    ma_node* next = busGroup ? reinterpret_cast<ma_node*>(busGroup)
                             : ma_engine_get_endpoint(&m_impl->engine);
    ma_node_attach_output_bus(&snd->stage->base, 0, next, 0);
    next = &snd->stage->base;
    if (snd->bin)
    {
        ma_node_attach_output_bus(&snd->bin->base, 0, next, 0);
        next = &snd->bin->base;
    }
    ma_node_attach_output_bus(&snd->sound, 0, next, 0);

    ma_sound_set_volume(&snd->sound, volume);
    ma_sound_set_pitch(&snd->sound, pitch);
    ma_sound_set_looping(&snd->sound, loop ? MA_TRUE : MA_FALSE);
    if (spatial)
    {
        ma_sound_set_position(&snd->sound, spatial->x, spatial->y, spatial->z);
        snd->spatial = true;
        applyAttenuation(*snd, spatial->attenuation,
                         spatial->minDist, spatial->maxDist, spatial->rolloff);
    }

    if (start && ma_sound_start(&snd->sound) != MA_SUCCESS)
    {
        HE_LOG_ERROR(Audio, "%s", "ma_sound_start failed — sound will not be audible");
        snd->release();
        return 0;
    }

    uint64_t handle = m_nextHandle++;
    const bool snd_hasCurve = snd->env && snd->env->curve;
    const bool snd_hasEq    = snd->eqActive;
    m_impl->sounds.emplace(handle, std::move(snd));

    HE_LOG_TRACE(Audio, "Started %s %s%s sound #%llu: %llu frames%s, %d Hz, %d ch, vol %.2f, "
                        "pitch %.2f%s%s%s, bus '%s'",
                 spatial ? "spatial" : "2D",
                 encodingName(encoding), audioIsCompressed(encoding) ? " (streamed)" : "",
                 static_cast<unsigned long long>(handle),
                 static_cast<unsigned long long>(frameCount), trimmed ? " (trimmed)" : "",
                 sampleRate, channels,
                 volume, pitch, loop ? ", looping" : "",
                 snd_hasCurve ? ", volume curve" : "",
                 snd_hasEq ? ", EQ" : "",
                 busName.empty() ? "master" : busName.c_str());

    if (m_impl->sounds.size() >= kVoiceWarnThreshold)
        HE_LOG_THROTTLE(Audio, Warning, 10.0,
                        "%zu simultaneous voices are alive — sounds are being started "
                        "faster than they are stopped", m_impl->sounds.size());
    return handle;
}

uint64_t AudioEngine::play(const std::vector<uint8_t>& pcmData,
                            int sampleRate, int channels,
                            float volume, float pitch, bool loop,
                            const std::string& busName)
{
    return startSound(pcmData, AudioEncoding::PCM16, sampleRate, channels,
                      volume, pitch, loop, busName, nullptr);
}

std::string AudioEngine::routeFor(const std::string& requestedBus, const std::string& assetBus) const
{
    return HE::AudioEdit::resolveBus(requestedBus, assetBus,
                                     [this](const std::string& n) { return hasBus(n); });
}

// The bus an asset voice plays through, with the reason in the log when a name
// did not resolve — the fallback is silent in the mix, so it must not be in the
// log too. Throttled: a source re-triggered every frame would flood it.
static std::string routeAsset(const AudioEngine& engine, const std::string& requestedBus,
                              const AudioAsset& clip)
{
    const std::string bus = engine.routeFor(requestedBus, clip.edit.bus);
    if (!requestedBus.empty() && bus != requestedBus)
        HE_LOG_THROTTLE(Audio, Warning, 5.0, "Sound routed to unknown bus '%s' — playing on %s%s%s",
                        requestedBus.c_str(), bus.empty() ? "the master bus" : "the clip's bus '",
                        bus.c_str(), bus.empty() ? "" : "'");
    else if (requestedBus.empty() && !clip.edit.bus.empty() && bus.empty())
        HE_LOG_THROTTLE(Audio, Warning, 5.0, "Clip '%s' names bus '%s', which the mixer does not have "
                        "(renamed or removed?) — playing on the master bus",
                        clip.name.c_str(), clip.edit.bus.c_str());
    return bus;
}

uint64_t AudioEngine::play(const AudioAsset& clip,
                            float volume, float pitch, bool loop,
                            const std::string& busName)
{
    return startSound(clip.audioData, clip.encoding, clip.sampleRate, clip.channels,
                      volume, pitch, loop, routeAsset(*this, busName, clip), nullptr, &clip.edit.trim,
                      clip.edit.envelope.empty() ? nullptr : &clip.edit.envelope, 0,
                      clip.edit.eq.isNeutral() ? nullptr : &clip.edit.eq);
}

uint64_t AudioEngine::play(const std::vector<uint8_t>& pcmData, int sampleRate, int channels,
                           const HE::AudioEnvelope& envelope, uint64_t envelopeFrameOffset,
                           float volume, float pitch, bool loop, const std::string& busName,
                           const HE::AudioEq* eq)
{
    // The stage is always in (envelope non-null), the EQ in it when one is
    // given — setSoundEq can put one in later either way.
    return startSound(pcmData, AudioEncoding::PCM16, sampleRate, channels,
                      volume, pitch, loop, busName, nullptr, nullptr,
                      &envelope, envelopeFrameOffset, eq);
}

bool AudioEngine::setSoundEq(uint64_t handle, const HE::AudioEq& eq)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->env) return false;
    EnvelopeSource& e = *it->second->env;
    std::shared_ptr<const EqChain> next = makeEqChain(eq, static_cast<double>(e.sampleRate));
    it->second->eqActive = next != nullptr;
    std::lock_guard<std::mutex> lock(e.pendingMutex);
    e.eqPending = std::move(next);
    e.hasEqPending.store(true, std::memory_order_release);
    return true;
}

bool AudioEngine::hasSoundEq(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    return it != m_impl->sounds.end() && it->second->eqActive;
}

std::string AudioEngine::getSoundBus(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    return it == m_impl->sounds.end() ? std::string() : it->second->busName;
}

bool AudioEngine::setSoundEnvelope(uint64_t handle, const HE::AudioEnvelope& envelope)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->env) return false;
    EnvelopeSource& e = *it->second->env;
    std::shared_ptr<const HE::AudioEnvelope> next;
    if (!envelope.empty()) next = std::make_shared<const HE::AudioEnvelope>(envelope);
    std::lock_guard<std::mutex> lock(e.pendingMutex);
    e.pending = std::move(next);
    e.hasPending.store(true, std::memory_order_release);
    return true;
}

bool AudioEngine::hasSoundEnvelope(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    return it != m_impl->sounds.end() && it->second->env != nullptr;
}

std::vector<uint64_t> AudioEngine::playLayers(const std::vector<const AudioAsset*>& clips,
                                              float volume, bool loop)
{
    std::vector<uint64_t> handles;
    for (const AudioAsset* clip : clips)
        handles.push_back(!clip ? 0
            : startSound(clip->audioData, clip->encoding, clip->sampleRate, clip->channels,
                         volume, 1.0f, loop, routeAsset(*this, {}, *clip), nullptr, &clip->edit.trim,
                         clip->edit.envelope.empty() ? nullptr : &clip->edit.envelope, 0,
                         clip->edit.eq.isNeutral() ? nullptr : &clip->edit.eq, /*start=*/false));
    if (!m_initialized) return handles;

    // One moment for all of them, 50 ms ahead: started "now", a mixer block that
    // falls between two of the calls below would set the layers apart for good.
    const ma_uint64 at = ma_engine_get_time_in_pcm_frames(&m_impl->engine) +
                         ma_engine_get_sample_rate(&m_impl->engine) / 20;
    for (const uint64_t h : handles)
    {
        auto it = m_impl->sounds.find(h);
        if (it == m_impl->sounds.end()) continue;
        ma_sound_set_start_time_in_pcm_frames(&it->second->sound, at);
        ma_sound_start(&it->second->sound);
    }
    return handles;
}

void AudioEngine::reapFinished()
{
    if (!m_initialized) return;
    const uint64_t now  = ma_engine_get_time_in_pcm_frames(&m_impl->engine);
    const uint64_t rate = ma_engine_get_sample_rate(&m_impl->engine);
    for (auto it = m_impl->sounds.begin(); it != m_impl->sounds.end();)
    {
        ActiveSound& snd = *it->second;
        bool gone = snd.finished();
        if (gone && snd.bin && !snd.fadedOut())
        {
            // The Steam Audio stage runs a block behind, and with reflections the
            // room rings on: 4 s is the longest reverb setRoomReverb lets through.
            if (snd.tailEnd == 0)
                snd.tailEnd = now + 2 * kSteamFrameSize + (snd.bin->reflections ? 4 * rate : 0);
            gone = now >= snd.tailEnd;
        }
        if (gone) it = m_impl->sounds.erase(it);
        else      ++it;
    }
}

bool AudioEngine::setSoundBus(uint64_t handle, const std::string& bus)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end()) return false;
    ActiveSound& snd = *it->second;
    ma_node* next = ma_engine_get_endpoint(&m_impl->engine);
    if (!bus.empty())
    {
        auto b = m_impl->buses.find(bus);
        if (b == m_impl->buses.end()) return false;
        next = &b->second->group;
    }
    if (snd.busName == bus) return true;
    // Detached first and by itself: miniaudio's re-attach waits for the mixer on
    // the new input only, and it may still be reading this voice for the old one.
    // shortcut: a mixer block that falls between the two calls misses the voice,
    // give it a short fade around the move if that is ever heard.
    ma_node_detach_output_bus(&snd.stage->base, 0);
    ma_node_attach_output_bus(&snd.stage->base, 0, next, 0);
    snd.busName = bus;
    return true;
}

void AudioEngine::setSoundLowPass(uint64_t handle, float hz)
{
    auto it = m_impl->sounds.find(handle);
    if (it != m_impl->sounds.end()) it->second->stage->lowPass.targetHz = hz > 0.0f ? hz : 0.0f;
}

void AudioEngine::fadeSound(uint64_t handle, float volume, float seconds)
{
    if (!(seconds > 0.0f)) { setSoundVolume(handle, volume); return; }
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || it->second->fadedOut()) return;
    ActiveSound& snd = *it->second;
    // A day is more than any fade and keeps the cast in range.
    const uint64_t frames = static_cast<uint64_t>(std::min(seconds, 86400.0f) *
                                                  static_cast<float>(outputSampleRate()));
    if (!(ma_sound_get_volume(&snd.sound) > 1.0e-6f))   // also for one that is no number
    {
        // The stage multiplies the voice's own volume, so that must not stay 0. The
        // stage goes silent first: the mixer reads the volume and then the stage, so
        // it never plays the one without the other.
        snd.stage->fromSilence = true;
        ma_sound_set_volume(&snd.sound, 1.0f);
    }
    snd.stage->orderFade(std::max(volume, 0.0f) / ma_sound_get_volume(&snd.sound), frames);
    snd.faded     = true;
    snd.fadingOut = false;
}

void AudioEngine::fadeOutSound(uint64_t handle, float seconds)
{
    if (!(seconds > 0.0f)) { stop(handle); return; }
    fadeSound(handle, 0.0f, seconds);
    auto it = m_impl->sounds.find(handle);
    if (it != m_impl->sounds.end()) it->second->fadingOut = true;
}

void AudioEngine::stop(uint64_t handle)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end()) return;
    it->second->release();
    m_impl->sounds.erase(it);
}

void AudioEngine::stopAll()
{
    for (auto& [handle, snd] : m_impl->sounds)
        snd->release();
    m_impl->sounds.clear();
}

uint64_t AudioEngine::playSpatial(const std::vector<uint8_t>& pcmData,
                                   int sampleRate, int channels,
                                   float volume, float pitch, bool loop,
                                   float x, float y, float z,
                                   float minDist, float maxDist,
                                   const std::string& busName,
                                   AudioAttenuation attenuation, float rolloff)
{
    const SpatialParams sp{ x, y, z, minDist, maxDist, attenuation, rolloff };
    return startSound(pcmData, AudioEncoding::PCM16, sampleRate, channels,
                      volume, pitch, loop, busName, &sp);
}

uint64_t AudioEngine::playSpatial(const AudioAsset& clip,
                                   float volume, float pitch, bool loop,
                                   float x, float y, float z,
                                   float minDist, float maxDist,
                                   const std::string& busName,
                                   AudioAttenuation attenuation, float rolloff)
{
    const SpatialParams sp{ x, y, z, minDist, maxDist, attenuation, rolloff };
    return startSound(clip.audioData, clip.encoding, clip.sampleRate, clip.channels,
                      volume, pitch, loop, routeAsset(*this, busName, clip), &sp, &clip.edit.trim,
                      clip.edit.envelope.empty() ? nullptr : &clip.edit.envelope, 0,
                      clip.edit.eq.isNeutral() ? nullptr : &clip.edit.eq);
}

void AudioEngine::setSoundPosition(uint64_t handle, float x, float y, float z)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end()) return;
    if (it->second->soundOk)
        ma_sound_set_position(&it->second->sound, x, y, z);
    if (BinauralNode* bin = it->second->bin.get())
    {
        bin->src[0].store(x, std::memory_order_relaxed);
        bin->src[1].store(y, std::memory_order_relaxed);
        bin->src[2].store(z, std::memory_order_relaxed);
    }
}

void AudioEngine::setSoundAttenuation(uint64_t handle, AudioAttenuation model,
                                      float minDist, float maxDist, float rolloff)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk || !it->second->spatial) return;
    applyAttenuation(*it->second, model, minDist, maxDist, rolloff);
}

AudioAttenuation AudioEngine::getSoundAttenuation(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end()) return AudioAttenuation::Linear;
    return it->second->attenuation;
}

void AudioEngine::setListenerTransform(float px, float py, float pz,
                                        float fx, float fy, float fz,
                                        float ux, float uy, float uz)
{
    if (!m_initialized) return;
    ma_engine_listener_set_position(&m_impl->engine, 0, px, py, pz);
    ma_engine_listener_set_direction(&m_impl->engine, 0, fx, fy, fz);
    ma_engine_listener_set_world_up(&m_impl->engine, 0, ux, uy, uz);
    SpatialListener& l = m_impl->listener;   // the Steam Audio stages read their own copy
    l.pos[0] = px; l.pos[1] = py; l.pos[2] = pz;
    l.fwd[0] = fx; l.fwd[1] = fy; l.fwd[2] = fz;
    l.up[0]  = ux; l.up[1]  = uy; l.up[2]  = uz;
}

bool AudioEngine::isPlaying(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end()) return false;
    // The state and not ma_sound_is_playing, which says no to a layer that waits
    // for its start time (playLayers): it has started for everybody but the mixer.
    return ma_node_get_state(&it->second->sound) == ma_node_state_started && !it->second->fadedOut();
}

uint64_t AudioEngine::getSoundCursorFrames(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return 0;

    ma_uint64 cursor = 0;
    if (ma_sound_get_cursor_in_pcm_frames(&it->second->sound, &cursor) != MA_SUCCESS)
        return 0;
    return static_cast<uint64_t>(cursor);
}

uint64_t AudioEngine::getSoundLengthFrames(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return 0;

    ma_uint64 length = 0;
    if (ma_sound_get_length_in_pcm_frames(&it->second->sound, &length) != MA_SUCCESS)
        return 0;
    return static_cast<uint64_t>(length);
}

void AudioEngine::seekSound(uint64_t handle, uint64_t frame)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return;
    ma_sound_seek_to_pcm_frame(&it->second->sound, static_cast<ma_uint64>(frame));
}

void AudioEngine::pauseSound(uint64_t handle)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return;
    // A voice that is not running — finished, or already paused — has nothing
    // to hold; marking it paused would make isPaused() claim a finished sound
    // is merely waiting. at_end covers the one mixer period between the last
    // frame and miniaudio actually flipping the node to stopped.
    if (!isPlaying(handle) || ma_sound_at_end(&it->second->sound) == MA_TRUE) return;
    // ma_sound_stop only halts playback — the voice, its buffer and its cursor
    // all stay put, which is what makes resumeSound() free.
    ma_sound_stop(&it->second->sound);
    it->second->paused = true;
}

void AudioEngine::resumeSound(uint64_t handle)
{
    auto it = m_impl->sounds.find(handle);
    // Only a paused voice: ma_sound_start on one that has run out plays it again.
    if (it == m_impl->sounds.end() || !it->second->paused) return;
    ma_sound_start(&it->second->sound);
    it->second->paused = false;
}

bool AudioEngine::isPaused(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    return it != m_impl->sounds.end() && it->second->paused;
}

void AudioEngine::setSoundLooping(uint64_t handle, bool loop)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return;
    ma_sound_set_looping(&it->second->sound, loop ? MA_TRUE : MA_FALSE);
}

bool AudioEngine::isSoundLooping(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    return it != m_impl->sounds.end() && it->second->soundOk && ma_sound_is_looping(&it->second->sound);
}

bool AudioEngine::getSoundPosition(uint64_t handle, float& x, float& y, float& z) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk || !it->second->spatial) return false;
    // setSoundPosition writes the miniaudio sound in both paths (the binaural
    // node only mirrors it), so the sound is the one place to read it back.
    const ma_vec3f p = ma_sound_get_position(&it->second->sound);
    x = p.x; y = p.y; z = p.z;
    return true;
}

void AudioEngine::setSoundVolume(uint64_t handle, float volume)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk || it->second->fadedOut()) return;
    ActiveSound& snd = *it->second;
    snd.fadingOut = false;
    if (snd.faded) snd.stage->orderFade(volume / ma_sound_get_volume(&snd.sound), 0);
    else           ma_sound_set_volume(&snd.sound, volume);
}

void AudioEngine::setSoundPitch(uint64_t handle, float pitch)
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return;
    ma_sound_set_pitch(&it->second->sound, pitch);
}

float AudioEngine::getSoundVolume(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return 0.0f;
    return ma_sound_get_volume(&it->second->sound) * it->second->stage->currentGain();
}

float AudioEngine::getSoundPitch(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->soundOk) return 1.0f;
    return ma_sound_get_pitch(&it->second->sound);
}

int AudioEngine::getSoundSampleRate(uint64_t handle) const
{
    auto it = m_impl->sounds.find(handle);
    if (it == m_impl->sounds.end() || !it->second->source) return 0;

    // Query through the data-source interface — the exact same call miniaudio makes
    // internally in ma_sound_init_from_data_source() to pick the resampler ratio.
    ma_uint32 rate = 0;
    if (ma_data_source_get_data_format(it->second->source, nullptr, nullptr,
                                        &rate, nullptr, 0) != MA_SUCCESS)
        return 0;
    return static_cast<int>(rate);
}

// ─── Headless mix pull ─────────────────────────────────────────────────────────

uint64_t AudioEngine::readMixedFrames(float* out, uint64_t frameCount)
{
    if (!m_initialized || !out || frameCount == 0) return 0;
    ma_uint64 read = 0;
    if (ma_engine_read_pcm_frames(&m_impl->engine, out, frameCount, &read) != MA_SUCCESS)
        return 0;
    return static_cast<uint64_t>(read);
}

int AudioEngine::outputChannels() const
{
    return m_initialized ? static_cast<int>(ma_engine_get_channels(&m_impl->engine)) : 0;
}

// ─── Offline decode ────────────────────────────────────────────────────────────

bool AudioEngine::decodeToPcm16(const AudioAsset& clip, std::vector<uint8_t>& outPcm)
{
    outPcm.clear();
    if (clip.audioData.empty()) return false;

    if (clip.encoding == AudioEncoding::PCM16)
    {
        outPcm = clip.audioData;
        return true;
    }

    // Native rate/channels (0 = keep), s16 out: one allocation of the whole clip.
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 0, 0);
    cfg.encodingFormat = encodingFormatOf(clip.encoding);
    ma_uint64 frames = 0;
    void*     pcm    = nullptr;
    const ma_result rc = ma_decode_memory(clip.audioData.data(), clip.audioData.size(),
                                          &cfg, &frames, &pcm);
    if (rc != MA_SUCCESS || !pcm)
    {
        HE_LOG_ERROR(Audio, "%s decode of '%s' failed (%zu bytes, result %d)",
                     encodingName(clip.encoding), clip.name.c_str(), clip.audioData.size(), static_cast<int>(rc));
        if (pcm) ma_free(pcm, nullptr);
        return false;
    }
    // ma_decode_memory writes the stream's channel count back into cfg.
    const size_t bytes = static_cast<size_t>(frames) * cfg.channels * sizeof(int16_t);
    const auto* p = static_cast<const uint8_t*>(pcm);
    outPcm.assign(p, p + bytes);
    ma_free(pcm, nullptr);
    return true;
}
