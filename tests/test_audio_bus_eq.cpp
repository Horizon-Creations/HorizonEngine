#include "doctest.h"
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/AudioSystem.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/HorizonWorld.h>
#include <ContentManager/ContentManager.h>
#include <Audio/AudioBusConfig.h>
#include <Audio/AudioEdit.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// ─── Bus routing and EQ of an audio asset (Audio Editor, Thema 168 step 5) ───
// What the Audio Editor sets on an asset — the mixer bus it plays through and
// its EQ — as the engine plays it. Routing is checked by where the voice lands
// (getSoundBus, busVoiceCount); the EQ by what comes out of the mixer: a sine
// played with and without the EQ, the level ratio held against the response
// AudioEq::responseDb promises at the rate the filter runs at (the clip's).
// All in noDevice mode, where readMixedFrames is the output device.

namespace
{
	constexpr double kPi = 3.14159265358979323846;

	// A looping stereo sine: `cycles` whole periods in `frames`, so the loop
	// seam is seamless and the steady state is a pure tone.
	AudioAsset sineClip(int rate, int frames, int cycles, double amp = 0.25)
	{
		AudioAsset a;
		a.type       = HE::AssetType::Audio;
		a.name       = "Sine";
		a.sampleRate = rate;
		a.channels   = 2;
		a.encoding   = AudioEncoding::PCM16;
		a.audioData.resize(static_cast<size_t>(frames) * 2 * sizeof(int16_t));
		auto* s = reinterpret_cast<int16_t*>(a.audioData.data());
		for (int f = 0; f < frames; ++f)
		{
			const double v = amp * std::sin(2.0 * kPi * double(cycles) * double(f) / double(frames));
			s[f * 2 + 0] = s[f * 2 + 1] = static_cast<int16_t>(std::lround(v * 32767.0));
		}
		return a;
	}

	AudioAsset silentClip(int frames = 4800)
	{
		AudioAsset a;
		a.type = HE::AssetType::Audio; a.name = "Click";
		a.sampleRate = 48000; a.channels = 2; a.encoding = AudioEncoding::PCM16;
		a.audioData.assign(static_cast<size_t>(frames) * 4, 0);
		return a;
	}

	std::vector<float> pull(AudioEngine& engine, uint64_t frames)
	{
		std::vector<float> out(static_cast<size_t>(frames) * 2, 0.0f);
		uint64_t done = 0;
		while (done < frames)
		{
			const uint64_t n   = std::min<uint64_t>(480, frames - done);
			const uint64_t got = engine.readMixedFrames(out.data() + done * 2, n);
			if (got == 0) break;
			done += got;
		}
		return out;
	}

	// RMS of the left channel over [from, to) of a pulled mix.
	double rmsOf(const std::vector<float>& mix, size_t from, size_t to)
	{
		double acc = 0.0;
		for (size_t i = from; i < to; ++i) acc += double(mix[i * 2]) * double(mix[i * 2]);
		return std::sqrt(acc / double(to - from));
	}

	// Level of `clip` through the engine, in dB relative to the same clip with
	// no EQ. The filter's start-up transient is skipped (the first 0.1 s).
	double measuredEqDb(const AudioAsset& plain, const HE::AudioEq& eq)
	{
		auto levelOf = [](const AudioAsset& clip) {
			AudioEngine engine;
			REQUIRE(engine.init(true));
			const uint64_t h = engine.play(clip, 1.0f, 1.0f, /*loop=*/true);
			REQUIRE(h != 0);
			const std::vector<float> mix = pull(engine, 24000);
			engine.shutdown();
			return rmsOf(mix, 4800, 24000);
		};
		AudioAsset withEq = plain;
		withEq.edit.eq    = eq;
		return 20.0 * std::log10(levelOf(withEq) / levelOf(plain));
	}

	HE::AudioEqBand band(HE::AudioEqBandType type, float freq, float gainDb, float q)
	{
		HE::AudioEqBand b;
		b.type = type; b.freqHz = freq; b.gainDb = gainDb; b.q = q;
		return b;
	}
}

TEST_CASE("AudioEngine: an asset plays on its own bus, a source's bus overrides it, a missing one falls through")
{
	AudioEngine engine;
	REQUIRE(engine.init(true));
	REQUIRE(engine.createBus("Music"));
	REQUIRE(engine.createBus("SFX"));

	AudioAsset clip = silentClip();
	clip.edit.bus = "Music";

	SUBCASE("the asset's bus when the source names none")
	{
		const uint64_t h = engine.play(clip);
		REQUIRE(h != 0);
		CHECK(engine.getSoundBus(h) == "Music");
		CHECK(engine.busVoiceCount("Music") == 1);
		CHECK(engine.busVoiceCount("") == 0);
	}
	SUBCASE("the source's own bus wins over the asset's")
	{
		const uint64_t h = engine.play(clip, 1.0f, 1.0f, false, "SFX");
		CHECK(engine.getSoundBus(h) == "SFX");
		CHECK(engine.busVoiceCount("SFX") == 1);
		CHECK(engine.busVoiceCount("Music") == 0);
	}
	SUBCASE("a source naming a bus that does not exist gets the asset's, not master")
	{
		const uint64_t h = engine.play(clip, 1.0f, 1.0f, false, "Gone");
		CHECK(engine.getSoundBus(h) == "Music");
	}
	SUBCASE("an asset naming a deleted bus plays on master — and is heard")
	{
		clip.edit.bus = "Ambience";   // never created: a bus removed or renamed in the mixer
		const uint64_t h = engine.play(clip);
		REQUIRE(h != 0);
		CHECK(engine.getSoundBus(h) == "");
		CHECK(engine.busVoiceCount("") == 1);
		CHECK(engine.isPlaying(h));
	}
	SUBCASE("a bus removed while the project runs: the next voice falls back to master")
	{
		REQUIRE(engine.removeBus("Music"));
		const uint64_t h = engine.play(clip);
		CHECK(engine.getSoundBus(h) == "");
		CHECK(engine.busVoiceCount("") == 1);
	}
	SUBCASE("spatial voices route the same way")
	{
		const uint64_t a = engine.playSpatial(clip, 1.0f, 1.0f, false, 0.0f, 0.0f, 0.0f);
		const uint64_t b = engine.playSpatial(clip, 1.0f, 1.0f, false, 0.0f, 0.0f, 0.0f,
		                                      1.0f, 20.0f, "SFX");
		CHECK(engine.getSoundBus(a) == "Music");
		CHECK(engine.getSoundBus(b) == "SFX");
	}
	SUBCASE("routeFor is the same rule, for the editor's preview")
	{
		CHECK(engine.routeFor("", "Music") == "Music");
		CHECK(engine.routeFor("SFX", "Music") == "SFX");
		CHECK(engine.routeFor("Gone", "Music") == "Music");
		CHECK(engine.routeFor("", "Gone") == "");
		CHECK(engine.routeFor("", "") == "");
	}
	engine.shutdown();
}

TEST_CASE("AudioSystem: a source with no bus of its own plays on its asset's bus, one with a bus keeps it")
{
	HorizonWorld   world;
	ContentManager content;
	AudioAsset clip = silentClip();
	clip.edit.bus = "Music";
	const HE::UUID id = content.registerAudio(clip);

	AudioSourceComponent src;
	src.playOnStart = true;
	src.assetId     = id;
	auto plain = world.createEntity("Plain");
	world.registry().emplace<AudioSourceComponent>(plain, src);
	src.busName = "Voice";
	auto over = world.createEntity("Override");
	world.registry().emplace<AudioSourceComponent>(over, src);
	src.busName = "Deleted";
	auto stale = world.createEntity("Stale");
	world.registry().emplace<AudioSourceComponent>(stale, src);

	AudioEngine engine;
	REQUIRE(engine.init(true));
	HE::AudioBusConfig cfg;
	cfg.add("Music"); cfg.add("Voice");
	engine.applyBusConfig(cfg);
	AudioSystem::playOnStart(world, engine, &content);

	auto& reg = world.registry();
	CHECK(engine.getSoundBus(reg.get<AudioSourceComponent>(plain).handle) == "Music");
	CHECK(engine.getSoundBus(reg.get<AudioSourceComponent>(over).handle)  == "Voice");
	CHECK(engine.getSoundBus(reg.get<AudioSourceComponent>(stale).handle) == "Music");
	engine.shutdown();
}

TEST_CASE("AudioEngine: an asset's EQ is what the mixer puts out, at the response it promises")
{
	// 1 s at 48 kHz (the engine's own rate). Each tone gets an integer number of
	// cycles in the clip so the loop is seamless: 100, 1000 and 6000 Hz.
	HE::AudioEq eq;
	eq.bands = { band(HE::AudioEqBandType::HighPass, 250.0f, 0.0f, 0.7071f),
	             band(HE::AudioEqBandType::Peak,     1000.0f, 9.0f, 1.4f) };
	for (const int f : { 100, 1000, 6000 })
	{
		CAPTURE(f);
		const AudioAsset clip = sineClip(48000, 48000, f);
		const double want = eq.responseDb(f, 48000.0);
		const double got  = measuredEqDb(clip, eq);
		CHECK(std::fabs(got - want) < 0.2);
	}
	// What the numbers above are: the high-pass takes 100 Hz down by ~12 dB, the
	// bell lifts 1 kHz by its 9 dB (the high-pass costs it a hair), and 6 kHz
	// is all but untouched. Checked so the comparison cannot pass on two flat lines.
	CHECK(eq.responseDb(100.0, 48000.0)  < -10.0);
	CHECK(eq.responseDb(1000.0, 48000.0) > 8.5);
	CHECK(std::fabs(eq.responseDb(6000.0, 48000.0)) < 0.6);
}

TEST_CASE("AudioEngine: the EQ runs at the clip's rate, before the resampler")
{
	// A 24 kHz clip on the 48 kHz engine. Near the clip's Nyquist the bilinear
	// transform warps a band a lot, so the response at the clip's rate and at
	// the mixer's are far apart at 9 kHz — the measurement must match the first.
	HE::AudioEq eq;
	eq.bands = { band(HE::AudioEqBandType::HighShelf, 6000.0f, -12.0f, 0.7071f) };
	const AudioAsset clip = sineClip(24000, 24000, 9000);
	const double atClipRate  = eq.responseDb(9000.0, 24000.0);
	const double atMixerRate = eq.responseDb(9000.0, 48000.0);
	REQUIRE(std::fabs(atClipRate - atMixerRate) > 1.0);
	const double got = measuredEqDb(clip, eq);
	CHECK(std::fabs(got - atClipRate) < 0.3);
	CHECK(std::fabs(got - atMixerRate) > 0.7);
}

TEST_CASE("AudioEngine: a neutral EQ takes the untouched path, bit for bit")
{
	AudioAsset clip = sineClip(48000, 4800, 100);
	clip.edit.eq.bands = { band(HE::AudioEqBandType::Peak, 1000.0f, 0.0f, 1.0f),
	                       band(HE::AudioEqBandType::LowShelf, 200.0f, 6.0f, 0.7f) };
	clip.edit.eq.bands[1].enabled = false;
	REQUIRE(clip.edit.eq.isNeutral());

	AudioAsset bypassed = clip;
	bypassed.edit.eq.bands[1].enabled = true;
	bypassed.edit.eq.enabled = false;   // the bypass switch: bands kept, nothing run
	REQUIRE(bypassed.edit.eq.isNeutral());

	std::vector<float> ref;
	{
		AudioEngine engine;
		REQUIRE(engine.init(true));
		AudioAsset none = clip;
		none.edit.eq = HE::AudioEq{};
		REQUIRE(engine.play(none) != 0);
		ref = pull(engine, 4000);
		engine.shutdown();
	}
	for (const AudioAsset* a : { &clip, &bypassed })
	{
		AudioEngine engine;
		REQUIRE(engine.init(true));
		const uint64_t h = engine.play(*a);
		REQUIRE(h != 0);
		CHECK_FALSE(engine.hasSoundEnvelope(h));   // no stage at all
		CHECK_FALSE(engine.hasSoundEq(h));
		CHECK(pull(engine, 4000) == ref);
		engine.shutdown();
	}

	// Negative control: the same clip with the shelf live does change the output.
	AudioEngine engine;
	REQUIRE(engine.init(true));
	clip.edit.eq.bands[1].enabled = true;
	const uint64_t h = engine.play(clip);
	CHECK(engine.hasSoundEq(h));
	CHECK(pull(engine, 4000) != ref);
	engine.shutdown();
}

TEST_CASE("AudioEngine: the preview's EQ can be switched in while it plays, and out again")
{
	AudioEngine engine;
	REQUIRE(engine.init(true));
	const AudioAsset clip = sineClip(48000, 48000, 1000);
	const uint64_t h = engine.play(clip.audioData, clip.sampleRate, clip.channels,
	                               HE::AudioEnvelope{}, 0, 1.0f, 1.0f, true, {});
	REQUIRE(h != 0);
	CHECK(engine.hasSoundEnvelope(h));   // the stage is in for a preview, curve or not
	CHECK_FALSE(engine.hasSoundEq(h));

	const double before = rmsOf(pull(engine, 9600), 2400, 9600);

	HE::AudioEq eq;
	eq.bands = { band(HE::AudioEqBandType::Peak, 1000.0f, -12.0f, 1.0f) };
	REQUIRE(engine.setSoundEq(h, eq));
	CHECK(engine.hasSoundEq(h));
	const double cut = rmsOf(pull(engine, 9600), 2400, 9600);
	CHECK(20.0 * std::log10(cut / before) == doctest::Approx(-12.0).epsilon(0.02));

	REQUIRE(engine.setSoundEq(h, HE::AudioEq{}));
	CHECK_FALSE(engine.hasSoundEq(h));
	const double after = rmsOf(pull(engine, 9600), 2400, 9600);
	CHECK(20.0 * std::log10(after / before) == doctest::Approx(0.0).scale(1.0).epsilon(0.05));

	// An asset voice without a curve or an EQ has no stage to put one in.
	const uint64_t plain = engine.play(clip);
	CHECK_FALSE(engine.setSoundEq(plain, eq));
	CHECK_FALSE(engine.setSoundEq(987654, eq));
	engine.shutdown();
}

// ─── A mixer bus's EQ ────────────────────────────────────────────────────────
// The same AudioEq on AudioBusDef, run by a node between the bus's group and
// the output, at the mixer's rate, on everything the bus plays.

namespace
{
	// Level of a looping 48 kHz sine played on bus "Music", whose EQ is `eq`.
	double busLevel(const AudioAsset& clip, const HE::AudioEq* eq)
	{
		AudioEngine engine;
		REQUIRE(engine.init(true));
		HE::AudioBusConfig cfg;
		cfg.add("Music");
		if (eq) cfg.buses[0].eq = *eq;
		engine.applyBusConfig(cfg);
		CHECK(engine.hasBusEq("Music") == (eq && !eq->isNeutral()));
		const uint64_t h = engine.play(clip, 1.0f, 1.0f, true, "Music");
		REQUIRE(h != 0);
		const std::vector<float> mix = pull(engine, 24000);
		engine.shutdown();
		return rmsOf(mix, 4800, 24000);
	}
}

TEST_CASE("AudioEngine: a bus's EQ shapes what the bus plays, at the response it promises")
{
	HE::AudioEq eq;
	eq.bands = { band(HE::AudioEqBandType::Peak, 1000.0f, -12.0f, 1.0f),
	             band(HE::AudioEqBandType::LowShelf, 150.0f, 6.0f, 0.7071f) };
	for (const int f : { 80, 1000, 8000 })
	{
		CAPTURE(f);
		const AudioAsset clip = sineClip(48000, 48000, f);
		const double got  = 20.0 * std::log10(busLevel(clip, &eq) / busLevel(clip, nullptr));
		const double want = eq.responseDb(f, 48000.0);   // the mixer's rate
		CHECK(std::fabs(got - want) < 0.2);
	}
	CHECK(eq.responseDb(1000.0, 48000.0) < -11.0);
	CHECK(eq.responseDb(80.0, 48000.0) > 4.0);
}

TEST_CASE("AudioEngine: a bus EQ is live, and neutral is bit-identical whether or not it ever filtered")
{
	const AudioAsset clip = sineClip(48000, 48000, 440);
	std::vector<float> ref;
	{
		AudioEngine engine;
		REQUIRE(engine.init(true));
		REQUIRE(engine.createBus("Music"));
		REQUIRE(engine.play(clip, 1.0f, 1.0f, true, "Music") != 0);
		ref = pull(engine, 9600);
		engine.shutdown();
	}

	AudioEngine engine;
	REQUIRE(engine.init(true));
	REQUIRE(engine.createBus("Music"));
	HE::AudioEq flat;
	flat.bands = { band(HE::AudioEqBandType::Peak, 440.0f, 0.0f, 1.0f) };
	REQUIRE(engine.setBusEq("Music", flat));       // neutral: nothing inserted
	CHECK_FALSE(engine.hasBusEq("Music"));
	const uint64_t h = engine.play(clip, 1.0f, 1.0f, true, "Music");
	REQUIRE(h != 0);
	CHECK(pull(engine, 9600) == ref);

	// Switched in while the bus plays: the tone at its centre drops by the band.
	HE::AudioEq cut = flat;
	cut.bands[0].gainDb = -12.0f;
	REQUIRE(engine.setBusEq("Music", cut));
	CHECK(engine.hasBusEq("Music"));
	const double cutLevel = rmsOf(pull(engine, 9600), 2400, 9600);
	const double refLevel = rmsOf(ref, 2400, 9600);
	CHECK(20.0 * std::log10(cutLevel / refLevel) == doctest::Approx(-12.0).epsilon(0.02));

	// …and back to neutral: the node stays in, copying — the output is the
	// reference again, sample for sample, once the filter has rung out.
	REQUIRE(engine.setBusEq("Music", flat));
	CHECK_FALSE(engine.hasBusEq("Music"));
	pull(engine, 4800);
	engine.stop(h);
	const uint64_t h2 = engine.play(clip, 1.0f, 1.0f, true, "Music");
	REQUIRE(h2 != 0);
	// From frame 1 on: frame 0 still carries the stopped voice's last sample out
	// of the bus group's own one-frame resampler delay — the group's, not the
	// EQ's (it is there without an EQ node too).
	const std::vector<float> again = pull(engine, 9600);
	CHECK(std::equal(again.begin() + 2, again.end(), ref.begin() + 2));
	{
		// The control for that frame: the same pulls, stop and restart on a bus
		// that never had an EQ leave the very same sample in frame 0.
		AudioEngine plain;
		REQUIRE(plain.init(true));
		REQUIRE(plain.createBus("Music"));
		const uint64_t p1 = plain.play(clip, 1.0f, 1.0f, true, "Music");
		pull(plain, 9600); pull(plain, 9600); pull(plain, 4800);
		plain.stop(p1);
		REQUIRE(plain.play(clip, 1.0f, 1.0f, true, "Music") != 0);
		const std::vector<float> ctl = pull(plain, 9600);
		CHECK(ctl[0] == again[0]);
		CHECK(ctl[0] != 0.0f);
		plain.shutdown();
	}

	// Removing a bus that has an EQ node stops its voices and tears both down.
	CHECK(engine.removeBus("Music"));
	CHECK_FALSE(engine.isPlaying(h2));
	CHECK_FALSE(engine.setBusEq("Music", cut));     // gone
	engine.shutdown();
}

// ─── The runtime low pass ────────────────────────────────────────────────────
// What a game sets on a voice, a bus or the whole mix, over the project's EQ.

namespace
{
	enum class Where { Voice, Bus, Master };

	void setLowPass(AudioEngine& engine, Where where, uint64_t voice, float hz)
	{
		switch (where)
		{
		case Where::Voice:  engine.setSoundLowPass(voice, hz); break;
		case Where::Bus:    engine.setBusRuntimeLowPass("Music", hz); break;
		case Where::Master: engine.setMasterRuntimeLowPass(hz); break;
		}
	}

	HE::AudioEq lowPassAt(float hz)
	{
		HE::AudioEq eq;
		eq.bands = { band(HE::AudioEqBandType::LowPass, hz, 0.0f, 0.7071f) };
		return eq;
	}
}

TEST_CASE("AudioEngine: a low pass on a voice, a bus or the whole mix muffles it, and off is off bit for bit")
{
	for (const Where where : { Where::Voice, Where::Bus, Where::Master })
	{
		CAPTURE(static_cast<int>(where));
		for (const int f : { 100, 600, 3000 })
		{
			CAPTURE(f);
			AudioEngine engine;
			REQUIRE(engine.init(true));
			REQUIRE(engine.createBus("Music"));
			const uint64_t h = engine.play(sineClip(48000, 48000, f), 1.0f, 1.0f, true, "Music");
			REQUIRE(h != 0);
			const std::vector<float> plain = pull(engine, 48000);   // one whole lap of the clip

			setLowPass(engine, where, h, 600.0f);
			pull(engine, 24000);
			const double got = 20.0 * std::log10(rmsOf(pull(engine, 24000), 0, 24000) / rmsOf(plain, 24000, 48000));
			CHECK(std::fabs(got - lowPassAt(600.0f).responseDb(f, 48000.0)) < 0.2);

			setLowPass(engine, where, h, 0.0f);
			pull(engine, 48000);
			const std::vector<float> after = pull(engine, 48000);
			// From frame 2 on: voice and bus delay by a frame each, and at the very
			// start there is no lap before this one to fill them.
			CHECK(std::equal(after.begin() + 4, after.end(), plain.begin() + 4));
			engine.shutdown();
		}
	}
}

TEST_CASE("Engine::Audio: the low pass rows muffle a sound, a bus and the whole mix, at 800 Hz when left off")
{
	using HorizonCode::Value;
	AudioEngine engine;
	REQUIRE(engine.init(true));
	REQUIRE(engine.createBus("Music"));
	const uint64_t h = engine.play(sineClip(48000, 48000, 3000), 1.0f, 1.0f, true, "Music");
	REQUIRE(h != 0);
	HE::impl::Ctx c{};
	c.audio = &engine;
	auto level = [&] { pull(engine, 24000); return rmsOf(pull(engine, 24000), 0, 24000); };
	const double plain = level();
	const struct { const char* row; Value who; } rows[] = {
		{ "Audio.Playback.Sound.setLowPass", Value::ofInt(static_cast<int>(h)) },
		{ "Audio.Mixer.setLowPass", Value::ofString("Music") },
		{ "Audio.Mixer.setLowPass", Value::ofString("Master") },
	};
	for (const auto& r : rows)
	{
		CAPTURE(std::string(r.row) + " " + r.who.s);
		const HE::impl::ApiFn* fn = HE::impl::find(r.row);
		REQUIRE(fn != nullptr);
		fn->invoke(c, { r.who });
		CHECK(std::fabs(20.0 * std::log10(level() / plain) - lowPassAt(800.0f).responseDb(3000.0, 48000.0)) < 0.2);
		fn->invoke(c, { r.who, Value::ofFloat(0.0f) });
		CHECK(level() == doctest::Approx(plain).epsilon(0.001));
	}
	engine.shutdown();
}

TEST_CASE("AudioEngine: switching and sweeping a low pass does not click")
{
	for (const Where where : { Where::Voice, Where::Bus, Where::Master })
	{
		CAPTURE(static_cast<int>(where));
		AudioEngine engine;
		REQUIRE(engine.init(true));
		REQUIRE(engine.createBus("Music"));
		// 100 Hz, well below every cutoff used here: nothing to hear but a click.
		const uint64_t h = engine.play(sineClip(48000, 48000, 100), 1.0f, 1.0f, true, "Music");
		REQUIRE(h != 0);
		pull(engine, 100);   // the clip's own start out of silence

		std::vector<float> mix = pull(engine, 4800);
		for (const float hz : { 800.0f, 5000.0f, 1000.0f, 0.0f, 800.0f, 0.0f })
		{
			setLowPass(engine, where, h, hz);
			const std::vector<float> part = pull(engine, 3111);
			mix.insert(mix.end(), part.begin(), part.end());
		}
		// Every frame, a script's own ramp.
		for (int i = 0; i < 60; ++i)
		{
			setLowPass(engine, where, h, 6000.0f - 80.0f * i);
			const std::vector<float> part = pull(engine, 800);
			mix.insert(mix.end(), part.begin(), part.end());
		}
		// A click is a bend in the line, the second difference: 4e-5 for this sine,
		// 0.03 for a cutoff that jumps instead of gliding.
		double worst = 0.0;
		for (size_t i = 2; i < mix.size() / 2; ++i)
			worst = std::max(worst, std::fabs(double(mix[i * 2]) - 2.0 * mix[(i - 1) * 2] + mix[(i - 2) * 2]));
		CHECK(worst < 0.002);
		engine.shutdown();
	}
}

TEST_CASE("AudioEngine: a low pass set together with the start muffles the sound from its first sample")
{
	auto attack = [](bool muffled) {
		AudioEngine engine;
		REQUIRE(engine.init(true));
		const uint64_t h = engine.play(sineClip(48000, 48000, 6000), 1.0f, 1.0f, true);
		if (muffled) engine.setSoundLowPass(h, 300.0f);
		const double level = rmsOf(pull(engine, 480), 0, 480);   // 10 ms
		engine.shutdown();
		return level;
	};
	CHECK(attack(true) < 0.02 * attack(false));
}

TEST_CASE("AudioEngine: a bus's runtime low pass sits on top of the project's EQ and is reset with the gains")
{
	AudioEngine engine;
	REQUIRE(engine.init(true));
	HE::AudioBusConfig cfg;
	cfg.add("Music");
	cfg.buses[0].eq.bands = { band(HE::AudioEqBandType::Peak, 1000.0f, -12.0f, 1.0f) };
	engine.applyBusConfig(cfg);
	const uint64_t h = engine.play(sineClip(48000, 48000, 1000), 1.0f, 1.0f, true, "Music");
	REQUIRE(h != 0);
	pull(engine, 24000);
	const double eqOnly = rmsOf(pull(engine, 24000), 0, 24000);

	engine.setBusRuntimeLowPass("Music", 500.0f);
	engine.applyBusConfig(cfg);   // the mixer panel re-applies the project every frame
	pull(engine, 24000);
	const double both = rmsOf(pull(engine, 24000), 0, 24000);
	CHECK(20.0 * std::log10(both / eqOnly) == doctest::Approx(lowPassAt(500.0f).responseDb(1000.0, 48000.0)).epsilon(0.02));

	// And without the EQ only the low pass is left: neither is part of the other.
	REQUIRE(engine.setBusEq("Music", HE::AudioEq{}));
	CHECK_FALSE(engine.hasBusEq("Music"));
	pull(engine, 24000);
	CHECK(20.0 * std::log10(rmsOf(pull(engine, 24000), 0, 24000) / both) == doctest::Approx(12.0).epsilon(0.02));
	REQUIRE(engine.setBusEq("Music", cfg.buses[0].eq));

	engine.setMasterRuntimeLowPass(300.0f);
	engine.resetRuntimeGains();
	pull(engine, 24000);
	CHECK(rmsOf(pull(engine, 24000), 0, 24000) == doctest::Approx(eqOnly).epsilon(0.001));
	CHECK(engine.hasBusEq("Music"));
	engine.setBusRuntimeLowPass("Nope", 500.0f);   // unknown: nothing, and no new bus
	CHECK_FALSE(engine.hasBus("Nope"));
	engine.shutdown();
}

TEST_CASE("AudioBusConfig: a bus's EQ round-trips, and a bus without one writes no key")
{
	HE::AudioBusConfig cfg;
	cfg.add("Music", 0.5f);
	cfg.add("SFX");
	cfg.buses[0].eq.bands = { band(HE::AudioEqBandType::HighShelf, 8000.0f, -3.5f, 0.8f) };

	nlohmann::json j;
	cfg.toJson(j);
	REQUIRE(j["buses"].size() == 2);
	CHECK(j["buses"][0].contains("eq"));
	CHECK_FALSE(j["buses"][1].contains("eq"));   // a project without bus EQs reads as before

	HE::AudioBusConfig back;
	back.fromJson(j);
	REQUIRE(back.buses.size() == 2);
	REQUIRE(back.buses[0].eq.bands.size() == 1);
	CHECK(back.buses[0].eq.bands[0].type == HE::AudioEqBandType::HighShelf);
	CHECK(back.buses[0].eq.bands[0].freqHz == doctest::Approx(8000.0f));
	CHECK(back.buses[0].eq.bands[0].gainDb == doctest::Approx(-3.5f));
	CHECK(back.buses[0].eq.bands[0].q == doctest::Approx(0.8f));
	CHECK(back.buses[0].volume == doctest::Approx(0.5f));
	CHECK(back.buses[1].eq.bands.empty());

	// A bypassed EQ with no bands is still something somebody set.
	cfg.buses[1].eq.enabled = false;
	cfg.toJson(j);
	CHECK(j["buses"][1].contains("eq"));
	back.fromJson(j);
	CHECK_FALSE(back.buses[1].eq.enabled);

	// The file a project wrote before bus EQs existed.
	back.fromJson(nlohmann::json::parse(R"({"master":1.0,"buses":[{"name":"Music","volume":0.8}]})"));
	REQUIRE(back.buses.size() == 1);
	CHECK(back.buses[0].eq.bands.empty());
	CHECK(back.buses[0].eq.enabled);
}
