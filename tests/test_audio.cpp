#include "doctest.h"
#include <HorizonScene/HorizonScene.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/AudioEngine.h>
#include <HorizonScene/AudioSystem.h>
#include <ContentManager/ContentManager.h>
#include <Types/UUID.h>
#include <Audio/AudioBusConfig.h>
#include <Engine/Audio/Mixer.h>
#include <Engine/Audio/Playback.h>
#include <Engine/Context.h>
#include <HorizonEngine/HorizonEngineApi.h>
#include <HorizonScene/EngineApi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

// ─── Helpers ─────────────────────────────────────────────────────────────────

// Generate N frames of silence as int16 PCM
static std::vector<uint8_t> makeSilence(int frames, int channels)
{
    return std::vector<uint8_t>(static_cast<size_t>(frames * channels) * 2, 0);
}

// ─── AudioSourceComponent ──────────────────────────────────────────────────────

TEST_CASE("AudioSourceComponent has sane defaults")
{
    AudioSourceComponent a;
    CHECK(a.volume == doctest::Approx(1.0f));
    CHECK(a.pitch  == doctest::Approx(1.0f));
    CHECK(a.range  == doctest::Approx(20.0f));
    CHECK(!a.loop);
    CHECK(!a.playOnStart);
    CHECK(!a.spatial);
    CHECK(a.assetId == HE::UUID{}); // default-constructed = null
}

TEST_CASE("AudioSourceComponent can be attached to an entity")
{
    HorizonWorld world;
    auto e = world.createEntity("Speaker");
    auto& reg = world.registry();

    HE::UUID assetId = HE::UUID::generate();
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.volume      = 0.75f;
    src.loop        = true;
    src.playOnStart = true;
    src.spatial     = true;
    src.range       = 50.0f;
    reg.emplace<AudioSourceComponent>(e, src);

    const auto& stored = reg.get<AudioSourceComponent>(e);
    CHECK(stored.assetId     == assetId);
    CHECK(stored.volume      == doctest::Approx(0.75f));
    CHECK(stored.loop        == true);
    CHECK(stored.playOnStart == true);
    CHECK(stored.spatial     == true);
    CHECK(stored.range       == doctest::Approx(50.0f));
}

// ─── AudioListenerComponent ───────────────────────────────────────────────────

TEST_CASE("AudioListenerComponent has sane defaults")
{
    AudioListenerComponent l;
    CHECK(l.masterVolume == doctest::Approx(1.0f));
}

TEST_CASE("AudioListenerComponent can be attached to an entity")
{
    HorizonWorld world;
    auto e = world.createEntity("Player");
    auto& reg = world.registry();

    AudioListenerComponent l;
    l.masterVolume = 0.8f;
    reg.emplace<AudioListenerComponent>(e, l);

    CHECK(reg.get<AudioListenerComponent>(e).masterVolume == doctest::Approx(0.8f));
}

// ─── SceneSerializer round-trip ───────────────────────────────────────────────

TEST_CASE("AudioSourceComponent serializes and deserializes via memory snapshot")
{
    HorizonWorld world;
    auto e = world.createEntity("Speaker");
    auto& reg = world.registry();

    HE::UUID assetId = HE::UUID::generate();
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.volume      = 0.6f;
    src.pitch       = 1.2f;
    src.range       = 30.0f;
    src.loop        = true;
    src.playOnStart = false;
    src.spatial     = true;
    reg.emplace<AudioSourceComponent>(e, src);

    // Round-trip through the binary memory snapshot (same path as play-in-editor)
    SceneSerializer serializer;
    std::vector<uint8_t> snapshot;
    REQUIRE(serializer.saveToMemory(world, snapshot));
    CHECK(!snapshot.empty());

    HorizonWorld world2;
    REQUIRE(serializer.loadFromMemory(world2, snapshot));

    bool found = false;
    for (auto [ent, name] : world2.registry().view<NameComponent>().each())
    {
        if (name.name != "Speaker") continue;
        found = true;
        const auto* a = world2.registry().try_get<AudioSourceComponent>(ent);
        REQUIRE(a != nullptr);
        CHECK(a->assetId     == assetId);
        CHECK(a->volume      == doctest::Approx(0.6f));
        CHECK(a->pitch       == doctest::Approx(1.2f));
        CHECK(a->range       == doctest::Approx(30.0f));
        CHECK(a->loop        == true);
        CHECK(a->playOnStart == false);
        CHECK(a->spatial     == true);
        break;
    }
    CHECK(found);
}

TEST_CASE("AudioListenerComponent serializes and deserializes via memory snapshot")
{
    HorizonWorld world;
    auto e = world.createEntity("MainCamera");
    auto& reg = world.registry();

    AudioListenerComponent l;
    l.masterVolume = 0.5f;
    reg.emplace<AudioListenerComponent>(e, l);

    SceneSerializer serializer;
    std::vector<uint8_t> snapshot;
    REQUIRE(serializer.saveToMemory(world, snapshot));

    HorizonWorld world2;
    REQUIRE(serializer.loadFromMemory(world2, snapshot));

    bool found = false;
    for (auto [ent, name] : world2.registry().view<NameComponent>().each())
    {
        if (name.name != "MainCamera") continue;
        found = true;
        const auto* lp = world2.registry().try_get<AudioListenerComponent>(ent);
        REQUIRE(lp != nullptr);
        CHECK(lp->masterVolume == doctest::Approx(0.5f));
        break;
    }
    CHECK(found);
}

TEST_CASE("AudioSourceComponent round-trip preserves null assetId")
{
    HorizonWorld world;
    auto e = world.createEntity("SilentSource");
    world.registry().emplace<AudioSourceComponent>(e); // all defaults, null UUID

    SceneSerializer serializer;
    std::vector<uint8_t> snapshot;
    REQUIRE(serializer.saveToMemory(world, snapshot));

    HorizonWorld world2;
    REQUIRE(serializer.loadFromMemory(world2, snapshot));

    for (auto [ent, name] : world2.registry().view<NameComponent>().each())
    {
        if (name.name != "SilentSource") continue;
        const auto* a = world2.registry().try_get<AudioSourceComponent>(ent);
        REQUIRE(a != nullptr);
        CHECK(a->assetId == HE::UUID{}); // should still be null
        break;
    }
}

// ─── AudioEngine (noDevice / headless) ───────────────────────────────────────

TEST_CASE("AudioEngine: init/shutdown in noDevice mode")
{
    AudioEngine engine;
    CHECK(engine.init(true));   // noDevice=true
    CHECK(engine.isInitialized());
    engine.shutdown();
    CHECK(!engine.isInitialized());
}

TEST_CASE("AudioEngine: double-init is safe")
{
    AudioEngine engine;
    CHECK(engine.init(true));
    CHECK(engine.init(true)); // second call is a no-op
    engine.shutdown();
}

TEST_CASE("AudioEngine: play silence returns valid handle")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(1024, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    CHECK(h != 0);
    engine.shutdown();
}

TEST_CASE("AudioEngine: play empty data returns 0")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    std::vector<uint8_t> empty;
    CHECK(engine.play(empty, 48000, 2) == 0);
    engine.shutdown();
}

TEST_CASE("AudioEngine: stop handle is safe")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(1024, 1);
    uint64_t h = engine.play(pcm, 44100, 1);
    REQUIRE(h != 0);
    engine.stop(h);
    engine.stop(h);   // double-stop is safe
    engine.stop(9999); // unknown handle is safe
    engine.shutdown();
}

TEST_CASE("AudioEngine: stopAll clears all sounds")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(512, 2);
    uint64_t h1 = engine.play(pcm, 48000, 2);
    uint64_t h2 = engine.play(pcm, 48000, 2);
    CHECK(h1 != 0);
    CHECK(h2 != 0);
    engine.stopAll();
    CHECK(!engine.isPlaying(h1));
    CHECK(!engine.isPlaying(h2));
    engine.shutdown();
}

TEST_CASE("AudioEngine: play with volume and pitch")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(2048, 2);
    uint64_t h = engine.play(pcm, 48000, 2, 0.5f, 1.5f, false);
    CHECK(h != 0);
    engine.shutdown();
}

// ─── AudioSystem::playOnStart ─────────────────────────────────────────────────

TEST_CASE("AudioSystem: playOnStart skips entities without flag")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));

    auto e = world.createEntity("Speaker");
    AudioSourceComponent src;
    src.playOnStart = false;
    world.registry().emplace<AudioSourceComponent>(e, src);

    // No ContentManager and playOnStart=false — should not crash
    AudioSystem::playOnStart(world, engine, nullptr);
    engine.shutdown();
}

TEST_CASE("AudioSystem: playOnStart calls engine when asset is present")
{
    HorizonWorld    world;
    ContentManager  content;
    AudioEngine     engine;
    REQUIRE(engine.init(true));

    // Register an audio asset with silence PCM
    AudioAsset asset;
    asset.name       = "test_tone";
    asset.sampleRate = 44100;
    asset.channels   = 1;
    asset.audioData  = makeSilence(4410, 1); // 0.1 s mono
    HE::UUID assetId = content.registerAudio(std::move(asset));

    // Entity with playOnStart=true
    auto e = world.createEntity("SpeakerEntity");
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.playOnStart = true;
    src.volume      = 0.8f;
    world.registry().emplace<AudioSourceComponent>(e, src);

    // Should not crash, engine.play() should succeed
    AudioSystem::playOnStart(world, engine, &content);
    engine.shutdown();
}

// ─── 4c.2 Spatialization ─────────────────────────────────────────────────────

TEST_CASE("AudioSourceComponent: new spatial fields have sane defaults")
{
    AudioSourceComponent a;
    CHECK(a.innerRange    == doctest::Approx(1.0f));
    CHECK(a.rolloffFactor == doctest::Approx(1.0f));
    CHECK(a.handle        == 0u);
}

TEST_CASE("AudioEngine: playSpatial returns valid handle")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4410, 1);
    uint64_t h = engine.playSpatial(pcm, 44100, 1,
                                     1.0f, 1.0f, false,
                                     0.0f, 0.0f, 0.0f,
                                     1.0f, 20.0f);
    CHECK(h != 0);
    engine.shutdown();
}

TEST_CASE("AudioEngine: playSpatial empty data returns 0")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    uint64_t h = engine.playSpatial({}, 44100, 1, 1.0f, 1.0f, false, 0, 0, 0, 1, 20);
    CHECK(h == 0);
    engine.shutdown();
}

TEST_CASE("AudioEngine: setSoundPosition does not crash")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4410, 1);
    uint64_t h = engine.playSpatial(pcm, 44100, 1, 1.0f, 1.0f, false, 0, 0, 0, 1, 20);
    REQUIRE(h != 0);

    CHECK_NOTHROW(engine.setSoundPosition(h, 5.0f, 0.0f, 3.0f));
    CHECK_NOTHROW(engine.setSoundPosition(99999, 1.0f, 0.0f, 0.0f)); // unknown handle
    engine.shutdown();
}

TEST_CASE("AudioEngine: setListenerTransform does not crash")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    // Default forward=-Z, up=+Y
    CHECK_NOTHROW(engine.setListenerTransform(
        1.0f, 2.0f, 3.0f,
        0.0f, 0.0f, -1.0f,
        0.0f, 1.0f,  0.0f));
    engine.shutdown();
}

TEST_CASE("AudioSystem: updateSpatial with no listener or sources does not crash")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));
    CHECK_NOTHROW(AudioSystem::updateSpatial(world, engine));
    engine.shutdown();
}

TEST_CASE("AudioSystem: playOnStart plays spatial source and stores handle")
{
    HorizonWorld    world;
    ContentManager  content;
    AudioEngine     engine;
    REQUIRE(engine.init(true));

    AudioAsset asset;
    asset.name       = "boom";
    asset.sampleRate = 44100;
    asset.channels   = 1;
    asset.audioData  = makeSilence(4410, 1);
    HE::UUID assetId = content.registerAudio(std::move(asset));

    auto e = world.createEntity("SpatialSource");
    TransformComponent t; t.position = { 5.0f, 0.0f, 0.0f };
    world.registry().emplace<TransformComponent>(e, t);
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.playOnStart = true;
    src.spatial     = true;
    src.range       = 30.0f;
    world.registry().emplace<AudioSourceComponent>(e, src);

    AudioSystem::playOnStart(world, engine, &content);

    // handle should have been written back into the component
    const auto& stored = world.registry().get<AudioSourceComponent>(e);
    CHECK(stored.handle != 0);
    engine.shutdown();
}

TEST_CASE("AudioSystem: updateSpatial updates listener and source positions")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));

    // Listener entity
    auto listener = world.createEntity("Listener");
    TransformComponent lt; lt.position = { 0, 0, 0 }; lt.rotation = {};
    world.registry().emplace<TransformComponent>(listener, lt);
    world.registry().emplace<AudioListenerComponent>(listener, AudioListenerComponent{});

    // Spatial source (already playing — simulate by storing a handle)
    auto speaker = world.createEntity("Speaker");
    TransformComponent st; st.position = { 5, 0, 0 };
    world.registry().emplace<TransformComponent>(speaker, st);
    AudioSourceComponent src;
    src.spatial = true;
    src.handle  = engine.playSpatial(makeSilence(4410, 1), 44100, 1,
                                      1.0f, 1.0f, true, 5.0f, 0.0f, 0.0f, 1.0f, 30.0f);
    world.registry().emplace<AudioSourceComponent>(speaker, src);

    CHECK_NOTHROW(AudioSystem::updateSpatial(world, engine));
    engine.shutdown();
}

TEST_CASE("AudioSourceComponent: new fields round-trip through serializer")
{
    HorizonWorld src_world;
    auto e = src_world.createEntity("Speaker");
    AudioSourceComponent src;
    src.innerRange    = 2.5f;
    src.rolloffFactor = 3.0f;
    src.spatial       = true;
    src_world.registry().emplace<AudioSourceComponent>(e, src);

    // Save / load via memory snapshot
    const auto snapshotPath = std::filesystem::temp_directory_path() / "he_audio_spatial_test.hescene";
    SceneSerializer serializer;
    REQUIRE(serializer.save(src_world, snapshotPath, SerializeFormat::JSON));

    HorizonWorld dst_world;
    REQUIRE(serializer.load(dst_world, snapshotPath, SerializeFormat::JSON));

    auto view = dst_world.registry().view<AudioSourceComponent>();
    REQUIRE(!view.empty());
    const auto& loaded = dst_world.registry().get<AudioSourceComponent>(*view.begin());
    CHECK(loaded.innerRange    == doctest::Approx(2.5f));
    CHECK(loaded.rolloffFactor == doctest::Approx(3.0f));
    CHECK(loaded.spatial       == true);
    CHECK(loaded.handle        == 0u); // runtime field, not serialized
}

// ─── 4c.3 Mixer/Bus ──────────────────────────────────────────────────────────

TEST_CASE("AudioEngine: createBus returns true and bus exists")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    CHECK(engine.createBus("SFX", 0.8f));
    CHECK(engine.hasBus("SFX"));
    CHECK_FALSE(engine.hasBus("Music")); // not created
    engine.shutdown();
}

TEST_CASE("AudioEngine: createBus is idempotent")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    CHECK(engine.createBus("SFX"));
    CHECK(engine.createBus("SFX")); // second call should not crash
    engine.shutdown();
}

TEST_CASE("AudioEngine: getBusVolume returns set value")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    engine.createBus("Music", 0.5f);
    CHECK(engine.getBusVolume("Music") == doctest::Approx(0.5f).epsilon(0.01f));
    engine.shutdown();
}

TEST_CASE("AudioEngine: setBusVolume changes volume")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    engine.createBus("SFX", 1.0f);
    engine.setBusVolume("SFX", 0.25f);
    CHECK(engine.getBusVolume("SFX") == doctest::Approx(0.25f).epsilon(0.01f));
    engine.shutdown();
}

TEST_CASE("AudioEngine: getBusVolume returns 1.0 for unknown bus")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    CHECK(engine.getBusVolume("NonExistent") == doctest::Approx(1.0f));
    engine.shutdown();
}

TEST_CASE("AudioEngine: play through named bus routes correctly")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    engine.createBus("SFX", 1.0f);
    auto pcm = makeSilence(4410, 1);
    uint64_t h = engine.play(pcm, 44100, 1, 1.0f, 1.0f, false, "SFX");
    CHECK(h != 0);
    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: play through non-existent bus still plays on master")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4410, 1);
    uint64_t h = engine.play(pcm, 44100, 1, 1.0f, 1.0f, false, "NonExistentBus");
    CHECK(h != 0); // should fall back to master, not fail
    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: bus volume 0 mutes sounds on that bus")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    engine.createBus("Quiet", 0.0f);
    CHECK(engine.getBusVolume("Quiet") == doctest::Approx(0.0f));
    engine.shutdown();
}

TEST_CASE("AudioSourceComponent: busName field defaults to empty")
{
    AudioSourceComponent a;
    CHECK(a.busName.empty());
    CHECK(a.attenuation == AudioAttenuation::Linear);
}

// ─── The mixer's view of the engine ──────────────────────────────────────────

TEST_CASE("AudioEngine: busNames lists every bus, sorted, and removeBus takes its voices with it")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    CHECK(engine.busNames().empty());

    REQUIRE(engine.createBus("Voice"));
    REQUIRE(engine.createBus("Music"));
    REQUIRE(engine.createBus("SFX"));
    const std::vector<std::string> names = engine.busNames();
    REQUIRE(names.size() == 3);
    CHECK(names[0] == "Music");
    CHECK(names[1] == "SFX");
    CHECK(names[2] == "Voice");

    auto pcm = makeSilence(48000, 1);   // a second: still playing when counted
    const uint64_t onSfx1  = engine.play(pcm, 48000, 1, 1.0f, 1.0f, true, "SFX");
    const uint64_t onSfx2  = engine.play(pcm, 48000, 1, 1.0f, 1.0f, true, "SFX");
    const uint64_t onMaster = engine.play(pcm, 48000, 1, 1.0f, 1.0f, true);
    // A bus that does not exist counts as master — that is where the voice went.
    const uint64_t onGhost = engine.play(pcm, 48000, 1, 1.0f, 1.0f, true, "Ghost");
    REQUIRE(onSfx1 != 0); REQUIRE(onSfx2 != 0); REQUIRE(onMaster != 0); REQUIRE(onGhost != 0);
    CHECK(engine.busVoiceCount("SFX")   == 2);
    CHECK(engine.busVoiceCount("")      == 2);
    CHECK(engine.busVoiceCount("Music") == 0);
    CHECK(engine.busVoiceCount("Ghost") == 0);

    CHECK(engine.removeBus("SFX"));
    CHECK_FALSE(engine.removeBus("SFX"));
    CHECK_FALSE(engine.hasBus("SFX"));
    CHECK(engine.busNames().size() == 2);
    // The voices on it are gone; the others are untouched.
    CHECK_FALSE(engine.isPlaying(onSfx1));
    CHECK_FALSE(engine.isPlaying(onSfx2));
    CHECK(engine.isPlaying(onMaster));
    CHECK(engine.busVoiceCount("") == 2);

    engine.shutdown();
}

TEST_CASE("AudioEngine: mute keeps the fader's volume, master volume is its own gain")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.createBus("Music", 0.7f));

    CHECK_FALSE(engine.isBusMuted("Music"));
    engine.setBusMuted("Music", true);
    CHECK(engine.isBusMuted("Music"));
    // The remembered volume, not the 0 the group carries — a fader must not
    // jump to silence when M lights up.
    CHECK(engine.getBusVolume("Music") == doctest::Approx(0.7f));
    // A volume set while muted is what unmute restores.
    engine.setBusVolume("Music", 0.4f);
    CHECK(engine.getBusVolume("Music") == doctest::Approx(0.4f));
    engine.setBusMuted("Music", false);
    CHECK_FALSE(engine.isBusMuted("Music"));
    CHECK(engine.getBusVolume("Music") == doctest::Approx(0.4f));
    // Unknown bus: no-op, not muted.
    engine.setBusMuted("Nope", true);
    CHECK_FALSE(engine.isBusMuted("Nope"));

    CHECK(engine.getMasterVolume() == doctest::Approx(1.0f));
    engine.setMasterVolume(0.25f);
    CHECK(engine.getMasterVolume() == doctest::Approx(0.25f));
    engine.setMasterVolume(-3.0f);
    CHECK(engine.getMasterVolume() == doctest::Approx(0.0f));

    // Master mutes like a bus: the fader value survives, a volume set while
    // muted is what unmute restores — and a config applied meanwhile (which
    // is every frame in the mixer, and play start) cannot un-mute it.
    engine.setMasterVolume(0.8f);
    CHECK_FALSE(engine.isMasterMuted());
    engine.setMasterMuted(true);
    CHECK(engine.isMasterMuted());
    CHECK(engine.getMasterVolume() == doctest::Approx(0.8f));
    HE::AudioBusConfig cfg;
    cfg.masterVolume = 0.6f;
    engine.applyBusConfig(cfg);
    CHECK(engine.isMasterMuted());
    CHECK(engine.getMasterVolume() == doctest::Approx(0.6f));
    engine.setMasterMuted(false);
    CHECK_FALSE(engine.isMasterMuted());
    CHECK(engine.getMasterVolume() == doctest::Approx(0.6f));

    engine.shutdown();
}

TEST_CASE("AudioEngine: applyBusConfig creates what is missing and leaves the rest alone")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    // A bus a script made before the project's list arrived.
    REQUIRE(engine.createBus("Scripted", 0.3f));
    REQUIRE(engine.createBus("Music", 1.0f));
    engine.setBusMuted("Music", true);

    HE::AudioBusConfig cfg;
    cfg.masterVolume = 0.5f;
    REQUIRE(cfg.add("Music", 0.6f));
    REQUIRE(cfg.add("SFX", 0.8f));
    engine.applyBusConfig(cfg);

    CHECK(engine.getMasterVolume() == doctest::Approx(0.5f));
    CHECK(engine.hasBus("SFX"));
    CHECK(engine.getBusVolume("SFX")   == doctest::Approx(0.8f));
    CHECK(engine.getBusVolume("Music") == doctest::Approx(0.6f));   // existing: volume follows
    CHECK(engine.isBusMuted("Music"));                                // …but mute is the session's
    CHECK(engine.hasBus("Scripted"));                                 // not in the config, kept
    CHECK(engine.getBusVolume("Scripted") == doctest::Approx(0.3f));
    CHECK(engine.busNames().size() == 3);

    engine.shutdown();
}

// ─── Attenuation curves ──────────────────────────────────────────────────────

TEST_CASE("attenuationGain: the three curves and the degenerate cases")
{
    using A = AudioAttenuation;
    // Full volume inside the inner range, whatever the model.
    for (A m : { A::Linear, A::Inverse, A::Exponential, A::None })
    {
        CHECK(attenuationGain(m, 0.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(1.0f));
        CHECK(attenuationGain(m, 1.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(1.0f));
    }
    // Linear: straight to silence at the range, half way at half the distance.
    CHECK(attenuationGain(A::Linear, 20.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(0.0f));
    CHECK(attenuationGain(A::Linear, 10.5f, 1.0f, 20.0f, 1.0f) == doctest::Approx(0.5f));
    // Rolloff 2 reaches silence half way and is clamped there, not negative.
    CHECK(attenuationGain(A::Linear, 10.5f, 1.0f, 20.0f, 2.0f) == doctest::Approx(0.0f));
    CHECK(attenuationGain(A::Linear, 19.0f, 1.0f, 20.0f, 2.0f) == doctest::Approx(0.0f));
    // Beyond the range the distance is clamped: no quieter than at the range.
    CHECK(attenuationGain(A::Inverse, 500.0f, 1.0f, 20.0f, 1.0f) ==
          doctest::Approx(attenuationGain(A::Inverse, 20.0f, 1.0f, 20.0f, 1.0f)));
    // Inverse: 1/d with the inner range as unity — at 2 m it is half.
    CHECK(attenuationGain(A::Inverse, 2.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(0.5f));
    // Exponential with rolloff 1 is the same 1/d; rolloff 2 is 1/d².
    CHECK(attenuationGain(A::Exponential, 2.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(0.5f));
    CHECK(attenuationGain(A::Exponential, 2.0f, 1.0f, 20.0f, 2.0f) == doctest::Approx(0.25f));
    // Every curve is monotone falling between the two ranges.
    for (A m : { A::Linear, A::Inverse, A::Exponential })
    {
        float last = 1.0f;
        for (float d = 1.0f; d <= 20.0f; d += 0.5f)
        {
            const float g = attenuationGain(m, d, 1.0f, 20.0f, 1.0f);
            CHECK(g <= last + 1e-6f);
            last = g;
        }
    }
    // None never attenuates; a degenerate range attenuates nothing either.
    CHECK(attenuationGain(A::None,   20.0f, 1.0f, 20.0f, 1.0f) == doctest::Approx(1.0f));
    CHECK(attenuationGain(A::Linear, 20.0f, 5.0f,  5.0f, 1.0f) == doctest::Approx(1.0f));

    // The scene-file spelling survives a round trip and an unknown word is linear.
    for (A m : { A::Linear, A::Inverse, A::Exponential, A::None })
        CHECK(audioAttenuationFromName(audioAttenuationName(m)) == m);
    CHECK(audioAttenuationFromName("banana") == A::Linear);
    CHECK(audioAttenuationFromName(nullptr)  == A::Linear);
}

TEST_CASE("AudioEngine: a spatial voice carries the attenuation it was started with")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    auto pcm = makeSilence(48000, 1);

    const uint64_t h = engine.playSpatial(pcm, 48000, 1, 1.0f, 1.0f, true,
                                          0.0f, 0.0f, 0.0f, 1.0f, 20.0f, "",
                                          AudioAttenuation::Inverse, 1.5f);
    REQUIRE(h != 0);
    CHECK(engine.getSoundAttenuation(h) == AudioAttenuation::Inverse);

    // Live edit from the Details panel while playing.
    engine.setSoundAttenuation(h, AudioAttenuation::Exponential, 2.0f, 30.0f, 2.0f);
    CHECK(engine.getSoundAttenuation(h) == AudioAttenuation::Exponential);

    // A 2D voice ignores it, and an unknown handle answers the default.
    const uint64_t flat = engine.play(pcm, 48000, 1);
    engine.setSoundAttenuation(flat, AudioAttenuation::None, 1.0f, 2.0f, 1.0f);
    CHECK(engine.getSoundAttenuation(flat) == AudioAttenuation::Linear);
    CHECK(engine.getSoundAttenuation(12345) == AudioAttenuation::Linear);

    // The old callers, with the trailing defaults, still start a linear voice.
    const uint64_t legacy = engine.playSpatial(pcm, 48000, 1, 1.0f, 1.0f, false,
                                               1.0f, 2.0f, 3.0f);
    REQUIRE(legacy != 0);
    CHECK(engine.getSoundAttenuation(legacy) == AudioAttenuation::Linear);

    engine.stopAll();
    engine.shutdown();
}

TEST_CASE("AudioSystem: playOnStart hands the component's curve to the voice")
{
    HorizonWorld   world;
    ContentManager content;
    AudioAsset clip;
    clip.sampleRate = 48000;
    clip.channels   = 1;
    clip.audioData  = makeSilence(48000, 1);
    const HE::UUID assetId = content.registerAudio(clip);

    auto e = world.createEntity("Speaker");
    AudioSourceComponent src;
    src.assetId       = assetId;
    src.playOnStart   = true;
    src.loop          = true;
    src.spatial       = true;
    src.attenuation   = AudioAttenuation::Exponential;
    src.rolloffFactor = 2.0f;
    world.registry().emplace<AudioSourceComponent>(e, src);
    world.registry().emplace<TransformComponent>(e);

    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioSystem::playOnStart(world, engine, &content);
    const uint64_t h = world.registry().get<AudioSourceComponent>(e).handle;
    REQUIRE(h != 0);
    CHECK(engine.getSoundAttenuation(h) == AudioAttenuation::Exponential);
    engine.stopAll();
    engine.shutdown();
}

TEST_CASE("SceneSerializer: the attenuation model round-trips and an old scene reads linear")
{
    HorizonWorld world;
    auto e = world.createEntity("Speaker");
    AudioSourceComponent src;
    src.spatial     = true;
    src.attenuation = AudioAttenuation::Inverse;
    world.registry().emplace<AudioSourceComponent>(e, src);

    const auto path = std::filesystem::temp_directory_path() / "he_audio_attenuation_test.hescene";
    SceneSerializer serializer;
    REQUIRE(serializer.save(world, path, SerializeFormat::JSON));
    std::string text;
    {
        std::ifstream in(path);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    CHECK(text.find("\"attenuation\"") != std::string::npos);
    CHECK(text.find("\"inverse\"")     != std::string::npos);

    HorizonWorld back;
    REQUIRE(serializer.load(back, path, SerializeFormat::JSON));
    bool found = false;
    for (auto [ent, a] : back.registry().view<AudioSourceComponent>().each())
    {
        found = true;
        CHECK(a.attenuation == AudioAttenuation::Inverse);
    }
    CHECK(found);

    // A scene written before the key existed: no "attenuation" at all. The
    // key is a JSON object member, so cutting from its name through the comma
    // that follows its value leaves a valid object behind.
    const size_t at = text.find("\"attenuation\"");
    REQUIRE(at != std::string::npos);
    const size_t comma = text.find(',', at);
    REQUIRE(comma != std::string::npos);
    text.erase(at, comma - at + 1);
    {
        std::ofstream out(path);
        out << text;
    }
    HorizonWorld legacy;
    REQUIRE(serializer.load(legacy, path, SerializeFormat::JSON));
    found = false;
    for (auto [ent, a] : legacy.registry().view<AudioSourceComponent>().each())
    {
        found = true;
        CHECK(a.attenuation == AudioAttenuation::Linear);
    }
    CHECK(found);
    std::filesystem::remove(path);
}

// ─── Sample-rate handling ────────────────────────────────────────────────────
// Regression: play()/playSpatial() validated the sampleRate argument but never
// wrote it into the ma_audio_buffer_config, which leaves miniaudio's default of 0.
// A zero rate makes the sound inherit the engine rate (48 kHz here) and skip the
// resampler, so 44.1 kHz assets — what the WAV importer produces verbatim, it does
// not resample — played back ~9% too fast and a pitch too high.

TEST_CASE("AudioEngine: play keeps the clip's sample rate instead of the engine's")
{
    AudioEngine engine;
    REQUIRE(engine.init(true)); // noDevice mode runs the engine at 48000 Hz

    auto pcm = makeSilence(4410, 1);
    uint64_t h = engine.play(pcm, 44100, 1);
    REQUIRE(h != 0);
    CHECK(engine.getSoundSampleRate(h) == 44100); // was 0 (-> silently 48000) before the fix

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: playSpatial keeps the clip's sample rate")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(2205, 2);
    uint64_t h = engine.playSpatial(pcm, 22050, 2,
                                     1.0f, 1.0f, false,
                                     0.0f, 0.0f, 0.0f,
                                     1.0f, 20.0f);
    REQUIRE(h != 0);
    CHECK(engine.getSoundSampleRate(h) == 22050);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: sample rate matching the engine still reports correctly")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4800, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    REQUIRE(h != 0);
    CHECK(engine.getSoundSampleRate(h) == 48000);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: getSoundSampleRate returns 0 for unknown handle")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    CHECK(engine.getSoundSampleRate(0)     == 0);
    CHECK(engine.getSoundSampleRate(99999) == 0);
    engine.shutdown();
}

TEST_CASE("AudioSystem: playOnStart forwards the asset's sample rate to the engine")
{
    HorizonWorld    world;
    ContentManager  content;
    AudioEngine     engine;
    REQUIRE(engine.init(true));

    AudioAsset asset;
    asset.name       = "cd_quality";
    asset.sampleRate = 44100; // what AudioImporter writes for a stock 44.1 kHz WAV
    asset.channels   = 1;
    asset.audioData  = makeSilence(4410, 1);
    HE::UUID assetId = content.registerAudio(std::move(asset));

    auto e = world.createEntity("SpeakerEntity");
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.playOnStart = true;
    world.registry().emplace<AudioSourceComponent>(e, src);

    AudioSystem::playOnStart(world, engine, &content);

    const auto& stored = world.registry().get<AudioSourceComponent>(e);
    REQUIRE(stored.handle != 0);
    CHECK(engine.getSoundSampleRate(stored.handle) == 44100);
    engine.shutdown();
}

TEST_CASE("AudioSourceComponent: busName serializes and deserializes")
{
    HorizonWorld src_world;
    auto e = src_world.createEntity("Speaker");
    AudioSourceComponent src;
    src.busName = "Music";
    src_world.registry().emplace<AudioSourceComponent>(e, src);

    const auto snapshotPath = std::filesystem::temp_directory_path() / "he_audio_bus_test.hescene";
    SceneSerializer serializer;
    REQUIRE(serializer.save(src_world, snapshotPath, SerializeFormat::JSON));

    HorizonWorld dst_world;
    REQUIRE(serializer.load(dst_world, snapshotPath, SerializeFormat::JSON));

    auto view = dst_world.registry().view<AudioSourceComponent>();
    REQUIRE(!view.empty());
    const auto& loaded = dst_world.registry().get<AudioSourceComponent>(*view.begin());
    CHECK(loaded.busName == "Music");
}

// ─── Transport (editor preview / audio tab) ──────────────────────────────────
// All of these run in noDevice mode, where nothing pulls frames through the
// mixer — so a sound never ADVANCES on its own here. That is exactly why the
// tests below drive the cursor with seekSound() and read it back rather than
// waiting for playback to move it.

TEST_CASE("AudioEngine: getSoundLengthFrames reports the buffer length")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4800, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 4800);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: seekSound moves the cursor and it reads back")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(48000, 1);
    uint64_t h = engine.play(pcm, 48000, 1);
    REQUIRE(h != 0);
    CHECK(engine.getSoundCursorFrames(h) == 0);

    engine.seekSound(h, 12000);
    CHECK(engine.getSoundCursorFrames(h) == 12000);

    engine.seekSound(h, 0);
    CHECK(engine.getSoundCursorFrames(h) == 0);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: cursor is in SOURCE frames, unaffected by pitch")
{
    // The audio tab maps cursor/sampleRate straight to seconds. That only holds
    // if the cursor counts frames of the clip rather than of the mixer's output,
    // which resampling at a non-1.0 pitch would otherwise skew.
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(48000, 1);
    uint64_t h = engine.play(pcm, 48000, 1, 1.0f, 2.0f);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 48000);

    engine.seekSound(h, 24000);
    CHECK(engine.getSoundCursorFrames(h) == 24000);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: pause keeps the voice and the cursor, resume restarts it")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(48000, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    REQUIRE(h != 0);
    engine.seekSound(h, 9000);

    engine.pauseSound(h);
    CHECK(!engine.isPlaying(h));           // paused reads as not-playing …
    CHECK(engine.getSoundCursorFrames(h) == 9000); // … but the voice is still there

    engine.resumeSound(h);
    CHECK(engine.isPlaying(h));
    CHECK(engine.getSoundCursorFrames(h) == 9000);

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: isPaused tells a paused voice from a finished or unknown one")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(48000, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    REQUIRE(h != 0);
    CHECK(!engine.isPaused(h));            // playing

    engine.pauseSound(h);
    CHECK(engine.isPaused(h));
    CHECK(!engine.isPlaying(h));           // both false is the ambiguity isPaused resolves

    engine.resumeSound(h);
    CHECK(!engine.isPaused(h));
    CHECK(engine.isPlaying(h));

    engine.pauseSound(h);
    engine.stop(h);                        // stopped voice is gone: not paused, not playing
    CHECK(!engine.isPaused(h));
    CHECK(!engine.isPaused(99999));        // unknown handle

    // A voice that has already run out is finished, not paused — pausing it
    // must not turn "finished" into "waiting" for whoever reaps on isPaused.
    auto tiny = makeSilence(480, 2);       // 10 ms
    uint64_t f = engine.play(tiny, 48000, 2);
    REQUIRE(f != 0);
    std::vector<float> mix(4800 * 2);
    engine.readMixedFrames(mix.data(), 4800);   // pull well past the end …
    engine.readMixedFrames(mix.data(), 4800);   // … miniaudio stops the node one period later
    REQUIRE(!engine.isPlaying(f));
    engine.pauseSound(f);
    CHECK(!engine.isPaused(f));
    engine.stop(f);
    engine.shutdown();
}

TEST_CASE("AudioEngine: getSoundVolume/getSoundPitch read back what play and the setters left")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4800, 2);
    uint64_t h = engine.play(pcm, 48000, 2, 0.6f, 1.25f);
    REQUIRE(h != 0);
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.6f));
    CHECK(engine.getSoundPitch(h)  == doctest::Approx(1.25f));

    engine.setSoundVolume(h, 0.3f);
    engine.setSoundPitch(h, 0.5f);
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.3f));
    CHECK(engine.getSoundPitch(h)  == doctest::Approx(0.5f));

    // Unknown handle: the neutral value of each, so a UI bound to a dead
    // handle shows "silent" and "unchanged" rather than garbage.
    CHECK(engine.getSoundVolume(99999) == doctest::Approx(0.0f));
    CHECK(engine.getSoundPitch(99999)  == doctest::Approx(1.0f));

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: live looping/volume/pitch changes are safe on a playing voice")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4800, 2);
    uint64_t h = engine.play(pcm, 48000, 2);
    REQUIRE(h != 0);

    engine.setSoundLooping(h, true);
    engine.setSoundVolume(h, 0.25f);
    engine.setSoundPitch(h, 1.5f);
    CHECK(engine.isPlaying(h));

    engine.stop(h);
    engine.shutdown();
}

TEST_CASE("AudioEngine: transport calls on an unknown handle are no-ops")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    CHECK(engine.getSoundCursorFrames(0)     == 0);
    CHECK(engine.getSoundLengthFrames(0)     == 0);
    CHECK(engine.getSoundCursorFrames(99999) == 0);
    CHECK(engine.getSoundLengthFrames(99999) == 0);

    // None of these may touch anything for a handle that does not exist.
    engine.seekSound(99999, 100);
    engine.pauseSound(99999);
    engine.resumeSound(99999);
    engine.setSoundLooping(99999, true);
    engine.setSoundVolume(99999, 0.5f);
    engine.setSoundPitch(99999, 2.0f);

    engine.shutdown();
}

TEST_CASE("AudioEngine: stop after pause releases the voice")
{
    // The audio tab reaps finished voices to give multi-megabyte PCM copies back;
    // a paused voice has to survive that path and still be stoppable.
    AudioEngine engine;
    REQUIRE(engine.init(true));

    auto pcm = makeSilence(4800, 1);
    uint64_t h = engine.play(pcm, 48000, 1);
    REQUIRE(h != 0);

    engine.pauseSound(h);
    engine.stop(h);
    CHECK(!engine.isPlaying(h));
    CHECK(engine.getSoundCursorFrames(h) == 0); // handle is gone entirely

    engine.shutdown();
}

// ─── Ogg Vorbis: compressed clips, decoded as they play ──────────────────────
// The fixture is the only Vorbis stream the tests own (no encoder is linked in):
// 0.25 s of a 440 Hz sine, 22050 Hz mono, 5512 frames. Everything below runs in
// noDevice mode, like the transport tests above — the decoder is exercised by
// init/seek/length and by the offline decode, not by the mixer pulling frames.

#include "fixtures/tone_vorbis.h"

static AudioAsset makeVorbisClip()
{
    AudioAsset a;
    a.type       = HE::AssetType::Audio;
    a.name       = "tone";
    a.encoding   = AudioEncoding::Vorbis;
    a.sampleRate = he_test::kToneVorbisSampleRate;
    a.channels   = he_test::kToneVorbisChannels;
    a.audioData.assign(he_test::kToneVorbisOgg,
                       he_test::kToneVorbisOgg + he_test::kToneVorbisOggSize);
    return a;
}

TEST_CASE("AudioEngine::decodeToPcm16 turns a Vorbis clip into the right amount of int16 PCM")
{
    const AudioAsset clip = makeVorbisClip();
    std::vector<uint8_t> pcm;
    REQUIRE(AudioEngine::decodeToPcm16(clip, pcm));

    const size_t frames = pcm.size() / (sizeof(int16_t) * he_test::kToneVorbisChannels);
    CHECK(frames == he_test::kToneVorbisFrames);

    // A -6 dBFS sine has to come back as one: the peak lands in a narrow band,
    // which is what tells silence, garbage and a wrong sample format apart.
    const auto* s = reinterpret_cast<const int16_t*>(pcm.data());
    int peak = 0;
    for (size_t i = 0; i < frames; ++i) peak = std::max(peak, std::abs(static_cast<int>(s[i])));
    CHECK(peak >= he_test::kToneVorbisPeakMin);
    CHECK(peak <= he_test::kToneVorbisPeakMax);
}

TEST_CASE("AudioEngine::decodeToPcm16 copies a PCM clip and refuses garbage")
{
    AudioAsset pcmClip;
    pcmClip.sampleRate = 8000; pcmClip.channels = 1;
    pcmClip.audioData  = makeSilence(10, 1);
    std::vector<uint8_t> out;
    REQUIRE(AudioEngine::decodeToPcm16(pcmClip, out));
    CHECK(out == pcmClip.audioData);

    AudioAsset junk = makeVorbisClip();
    junk.audioData.assign(512, 0x5A);   // not an Ogg page in sight
    CHECK_FALSE(AudioEngine::decodeToPcm16(junk, out));
    CHECK(out.empty());

    AudioAsset empty = makeVorbisClip();
    empty.audioData.clear();
    CHECK_FALSE(AudioEngine::decodeToPcm16(empty, out));
}

TEST_CASE("AudioEngine: a Vorbis clip plays as a streamed voice with the stream's own length and rate")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    const AudioAsset clip = makeVorbisClip();
    const uint64_t h = engine.play(clip);
    REQUIRE(h != 0);
    // Length and rate come from the decoder (pull mode over memory), in SOURCE
    // frames — the same contract the PCM path has.
    CHECK(engine.getSoundLengthFrames(h) == he_test::kToneVorbisFrames);
    CHECK(engine.getSoundSampleRate(h)   == he_test::kToneVorbisSampleRate);
    CHECK(engine.getSoundCursorFrames(h) == 0);

    engine.seekSound(h, 3000);
    CHECK(engine.getSoundCursorFrames(h) == 3000);

    engine.pauseSound(h);
    CHECK(!engine.isPlaying(h));
    engine.resumeSound(h);
    CHECK(engine.isPlaying(h));
    engine.setSoundLooping(h, true);
    engine.setSoundVolume(h, 0.5f);
    engine.setSoundPitch(h, 1.5f);

    engine.stop(h);
    CHECK(!engine.isPlaying(h));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a Vorbis clip plays spatially and through a bus")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.createBus("Music", 0.8f));

    const AudioAsset clip = makeVorbisClip();
    const uint64_t h = engine.playSpatial(clip, 1.0f, 1.0f, true, 1.0f, 2.0f, 3.0f, 1.0f, 10.0f, "Music");
    REQUIRE(h != 0);
    engine.setSoundPosition(h, 4.0f, 5.0f, 6.0f);
    CHECK(engine.getSoundLengthFrames(h) == he_test::kToneVorbisFrames);

    engine.stopAll();
    CHECK(!engine.isPlaying(h));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a Vorbis clip the decoder rejects returns 0 instead of a voice")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    AudioAsset junk = makeVorbisClip();
    junk.audioData.assign(512, 0x5A);
    CHECK(engine.play(junk) == 0);

    // A stream cut off in the middle of its headers must not get through either.
    AudioAsset cut = makeVorbisClip();
    cut.audioData.resize(40);
    CHECK(engine.play(cut) == 0);

    engine.shutdown();
}

TEST_CASE("AudioSystem: playOnStart plays a Vorbis asset from the ContentManager")
{
    // A game reaches a clip through ContentManager and AudioSystem — the whole
    // chain, not just the engine, has to hand a compressed asset through intact.
    HorizonWorld   world;
    ContentManager content;
    const HE::UUID assetId = content.registerAudio(makeVorbisClip());

    auto e = world.createEntity("Speaker");
    AudioSourceComponent src;
    src.assetId     = assetId;
    src.playOnStart = true;
    world.registry().emplace<AudioSourceComponent>(e, src);

    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioSystem::playOnStart(world, engine, &content);

    const auto& stored = world.registry().get<AudioSourceComponent>(e);
    REQUIRE(stored.handle != 0);
    CHECK(engine.getSoundSampleRate(stored.handle)   == he_test::kToneVorbisSampleRate);
    CHECK(engine.getSoundLengthFrames(stored.handle) == he_test::kToneVorbisFrames);

    engine.shutdown();
}

TEST_CASE("AudioEngine: the mixer decodes a Vorbis voice as it pulls frames")
{
    // Everything above only sets a voice up. This is the streaming path itself:
    // no PCM exists anywhere until the mixer asks, and what it asks for has to
    // come out as the tone — resampled 22050 → 48000 and spread to stereo — not
    // as silence, and not as a burst of garbage.
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const int ch = engine.outputChannels();
    REQUIRE(ch >= 1);

    const AudioAsset clip = makeVorbisClip();
    const uint64_t h = engine.play(clip);
    REQUIRE(h != 0);

    // 0.1 s at 48 kHz, well inside the 0.25 s clip.
    const uint64_t frames = 4800;
    std::vector<float> mix(static_cast<size_t>(frames) * ch, 0.0f);
    const uint64_t got = engine.readMixedFrames(mix.data(), frames);
    CHECK(got == frames);

    float peak = 0.0f; size_t nonFinite = 0;
    for (float v : mix)
    {
        if (!std::isfinite(v)) { ++nonFinite; continue; }
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(nonFinite == 0);
    // -6 dBFS sine through a unity chain: the peak sits near 0.5 (the resampler
    // and the mixer's own headroom move it by a few percent at most).
    CHECK(peak > 0.35f);
    CHECK(peak < 0.70f);

    // And the cursor moved by what was pulled, in SOURCE frames: 4800 engine
    // frames at 48 kHz are 2205 clip frames at 22050 Hz, plus the few hundred
    // the resampler reads ahead (it pulls input in whole chunks) — but nowhere
    // near 4800, which is what a cursor counting engine frames would show.
    const uint64_t cursor = engine.getSoundCursorFrames(h);
    CHECK(cursor >= 2100);
    CHECK(cursor <= 3200);

    engine.stop(h);
    engine.shutdown();
}

// ─── An asset's trim (Audio Editor, Thema 168) ───────────────────────────────
// play(const AudioAsset&) plays only the asset's trim, through the data
// source's range: length, cursor and seek all count from the trim's start.

TEST_CASE("AudioEngine: a clip asset's trim is the voice's range")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    AudioAsset clip;
    clip.type = HE::AssetType::Audio;
    clip.sampleRate = 48000;
    clip.channels   = 2;
    clip.encoding   = AudioEncoding::PCM16;
    clip.audioData  = makeSilence(4800, 2);

    // Untrimmed: exactly as before.
    uint64_t h = engine.play(clip);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 4800);
    engine.stop(h);

    // [1000, 3000): 2000 frames, and seeking is relative to the trim's start.
    clip.edit.trim = HE::AudioTrim::fromRange(1000, 3000, 4800);
    h = engine.play(clip, 1.0f, 1.0f, true);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 2000);
    CHECK(engine.getSoundCursorFrames(h) == 0);
    engine.seekSound(h, 500);
    CHECK(engine.getSoundCursorFrames(h) == 500);
    engine.stop(h);

    // A head cut runs to the end ("endFrame 0"), spatial voices too.
    clip.edit.trim = HE::AudioTrim::fromRange(1800, 4800, 4800);
    h = engine.playSpatial(clip, 1.0f, 1.0f, false, 0.0f, 0.0f, 0.0f);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 3000);
    engine.stop(h);

    // A trim that leaves nothing plays the whole clip, never silence.
    clip.edit.trim.startFrame = 9000;
    clip.edit.trim.endFrame   = 0;
    h = engine.play(clip);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 4800);
    engine.stop(h);

    // The raw-PCM overload knows nothing of trims.
    h = engine.play(clip.audioData, 48000, 2);
    REQUIRE(h != 0);
    CHECK(engine.getSoundLengthFrames(h) == 4800);
    engine.stop(h);

    engine.shutdown();
}

// ─── An asset's volume curve (Audio Editor, Thema 168 step 4) ────────────────
// The curve is applied in the voice (a data-source stage in front of the PCM
// buffer / the Vorbis decoder), against frames of the ORIGINAL clip, by the
// same AudioEnvelope::apply the editor and Extract use. In noDevice mode at the
// engine's own rate the mixer passes a 2D voice through unscaled, so what comes
// out can be held against the samples times the curve, frame by frame — with
// one property of miniaudio's sound node that holds with or without a curve
// (measured on the raw-PCM path, which has never known about curves): the
// linear resampler delays the voice by exactly ONE frame (mix[i] is source
// frame i-1, mix[0] is silence), and so holds back the clip's very last frame,
// which is never flushed. Hence the comparison starts at the voice's frame 0
// one frame late and ends one frame short. (Until Thema 172 a voice also lost
// everything after its last full 512-frame chunk — see the vendored
// miniaudio.h, HE-PATCH(sound-tail) — and the comparison had to skip that tail.)

namespace
{
    constexpr int kCurveRate = 48000;

    AudioAsset patternClip(int frames)
    {
        AudioAsset a;
        a.type       = HE::AssetType::Audio;
        a.sampleRate = kCurveRate;
        a.channels   = 2;
        a.encoding   = AudioEncoding::PCM16;
        a.audioData.resize(static_cast<size_t>(frames) * 2 * sizeof(int16_t));
        auto* s = reinterpret_cast<int16_t*>(a.audioData.data());
        for (int f = 0; f < frames; ++f)
            for (int c = 0; c < 2; ++c)
                s[f * 2 + c] = static_cast<int16_t>(((f * 37 + c * 1000) % 20000) - 10000);
        return a;
    }

    float sampleOf(const AudioAsset& a, uint64_t frame, int c)
    {
        const auto* s = reinterpret_cast<const int16_t*>(a.audioData.data());
        return static_cast<float>(s[frame * 2 + static_cast<uint64_t>(c)]) / 32768.0f;
    }

    // What the output device would pull, in uneven pieces (the mixer's period
    // is not the curve's grid, and must not need to be).
    std::vector<float> pullMix(AudioEngine& engine, uint64_t frames, uint64_t piece = 441)
    {
        std::vector<float> out(static_cast<size_t>(frames) * 2, 0.0f);
        uint64_t done = 0;
        while (done < frames)
        {
            const uint64_t n = std::min(piece, frames - done);
            const uint64_t got = engine.readMixedFrames(out.data() + done * 2, n);
            if (got == 0) break;
            done += got;
        }
        return out;
    }

    // Worst difference between the mix and, one frame later (see above), the
    // clip's frame `frameOf(i)` — i counting the frames the voice was fed —
    // times the curve's gain there. Runs up to the last frame the voice puts
    // out (`frames` - 1), so a voice that stops early shows up as a difference.
    constexpr uint64_t kMixDelay = 1;
    template <typename FrameOf>
    double worstAgainstCurve(const std::vector<float>& mix, const AudioAsset& clip,
                             const HE::AudioEnvelope& curve, uint64_t frames, FrameOf frameOf)
    {
        double worst = 0.0;
        for (uint64_t i = 0; i + kMixDelay < frames; ++i)
        {
            const uint64_t f = frameOf(i);
            const float    g = curve.rampedGain(f, kCurveRate);
            const uint64_t m = i + kMixDelay;
            for (int c = 0; c < 2; ++c)
                worst = std::max(worst, std::fabs(double(mix[m * 2 + c]) - double(sampleOf(clip, f, c) * g)));
        }
        return worst;
    }

    HE::AudioEnvelope testCurve()
    {
        HE::AudioEnvelope e;
        e.points = { { 0.0,  0.0f,  HE::AudioCurveInterp::Linear },
                     { 0.05, 1.0f,  HE::AudioCurveInterp::Smooth },
                     { 0.1,  0.25f, HE::AudioCurveInterp::Hold },
                     { 0.15, 2.0f,  HE::AudioCurveInterp::Exponential },
                     { 0.19, 0.5f,  HE::AudioCurveInterp::Linear } };
        return e;
    }
}

TEST_CASE("AudioEngine: an asset's volume curve is what the mixer puts out, sample for sample")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.outputChannels() == 2);

    AudioAsset clip = patternClip(9600);   // 0.2 s
    clip.edit.envelope = testCurve();

    SUBCASE("the whole clip")
    {
        const uint64_t h = engine.play(clip);
        REQUIRE(h != 0);
        CHECK(engine.hasSoundEnvelope(h));
        const std::vector<float> mix = pullMix(engine, 9600);
        CHECK(worstAgainstCurve(mix, clip, clip.edit.envelope, 9600, [](uint64_t i) { return i; }) < 1e-6);
        // Negative control: the same mix against the samples WITHOUT the curve
        // is far off (the fade-in alone starts at silence).
        CHECK(worstAgainstCurve(mix, clip, HE::AudioEnvelope{}, 9600, [](uint64_t i) { return i; }) > 0.1);
        engine.stop(h);
    }
    SUBCASE("trimmed and looping: the curve stays on the original's frames, also after the wrap")
    {
        clip.edit.trim = HE::AudioTrim::fromRange(2000, 4000, 9600);
        const uint64_t h = engine.play(clip, 1.0f, 1.0f, true);
        REQUIRE(h != 0);
        const std::vector<float> mix = pullMix(engine, 5000);   // two and a half laps
        CHECK(worstAgainstCurve(mix, clip, clip.edit.envelope, 5000,
                                [](uint64_t i) { return 2000 + i % 2000; }) < 1e-6);
        CHECK(engine.getSoundLengthFrames(h) == 2000);   // the trim contract still holds
        engine.stop(h);
    }
    SUBCASE("spatial voices carry it too")
    {
        const uint64_t h = engine.playSpatial(clip, 1.0f, 1.0f, false, 0.0f, 0.0f, 0.0f);
        REQUIRE(h != 0);
        CHECK(engine.hasSoundEnvelope(h));
        engine.stop(h);
    }
    engine.shutdown();
}

TEST_CASE("AudioEngine: an asset without a curve sounds exactly as before")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = patternClip(4800);

    // The reference: the raw-PCM path, which has never known about curves.
    uint64_t h = engine.play(clip.audioData, kCurveRate, 2);
    REQUIRE(h != 0);
    const std::vector<float> raw = pullMix(engine, 4800);
    engine.stop(h);

    // An asset with no curve takes no extra stage at all …
    h = engine.play(clip);
    REQUIRE(h != 0);
    CHECK_FALSE(engine.hasSoundEnvelope(h));
    const std::vector<float> asset = pullMix(engine, 4800);
    engine.stop(h);
    const bool sameAsRaw = asset == raw;
    CHECK(sameAsRaw);

    // … and the editor's preview, which always has the stage in (so a curve can
    // be drawn while it plays), is bit-identical with an empty curve as well,
    // to the last frame, and it must still END like any voice (the editor reaps
    // a preview by it).
    h = engine.play(clip.audioData, kCurveRate, 2, HE::AudioEnvelope{}, 0);
    REQUIRE(h != 0);
    CHECK(engine.hasSoundEnvelope(h));
    const std::vector<float> staged = pullMix(engine, 4800);
    const bool sameThroughStage = staged == raw;
    CHECK(sameThroughStage);
    pullMix(engine, 4800);
    CHECK_FALSE(engine.isPlaying(h));
    engine.stop(h);

    // And all of them are the clip's own samples.
    CHECK(worstAgainstCurve(raw, clip, HE::AudioEnvelope{}, 4800, [](uint64_t i) { return i; }) < 1e-6);
    engine.shutdown();
}

// ─── A voice plays to its end (Thema 172) ────────────────────────────────────
// miniaudio's sound node reads a non-f32 source (the PCM16 buffer) in chunks of
// 512 frames, and used to drop the part after the last FULL chunk: a 4800-frame
// clip went silent at frame 4608, a clip under 512 frames played nothing, and a
// voice with a curve (whose stage reads as f32) played longer than one without.
// Fixed in the vendored miniaudio.h, HE-PATCH(sound-tail). The voice still comes
// out one frame late and the resampler keeps the clip's last frame (see above),
// so a clip of N frames of non-zero samples puts out exactly the frames 1 .. N-1.

namespace
{
    AudioAsset constantClip(int frames)
    {
        AudioAsset a;
        a.type       = HE::AssetType::Audio;
        a.sampleRate = kCurveRate;
        a.channels   = 2;
        a.encoding   = AudioEncoding::PCM16;
        a.audioData.resize(static_cast<size_t>(frames) * 2 * sizeof(int16_t));
        auto* s = reinterpret_cast<int16_t*>(a.audioData.data());
        for (int i = 0; i < frames * 2; ++i) s[i] = 8192;
        return a;
    }

    // Frames [first, last] of `mix` are non-zero and everything outside is
    // silent, in either channel. Returns {first, last}, or {~0, 0} for silence.
    std::pair<uint64_t, uint64_t> soundingSpan(const std::vector<float>& mix, uint64_t& holes)
    {
        uint64_t first = ~uint64_t(0), last = 0;
        const uint64_t frames = mix.size() / 2;
        for (uint64_t i = 0; i < frames; ++i)
            if (mix[i * 2] != 0.0f || mix[i * 2 + 1] != 0.0f)
            {
                if (first == ~uint64_t(0)) first = i;
                last = i;
            }
        holes = 0;
        if (first != ~uint64_t(0))
            for (uint64_t i = first; i <= last; ++i)
                if (mix[i * 2] == 0.0f || mix[i * 2 + 1] == 0.0f) ++holes;
        return { first, last };
    }
}

namespace
{
    // Pull a voice past its end in pieces off the chunk grid and check it came
    // out as the frames 1 .. expectedLast, without a hole, and then ended.
    void checkPlaysToEnd(AudioEngine& engine, uint64_t h, uint64_t expectedLast, uint64_t pull)
    {
        REQUIRE(h != 0);
        const std::vector<float> mix = pullMix(engine, pull, 331);
        uint64_t holes = 0;
        const auto span = soundingSpan(mix, holes);
        CHECK(span.first == 1);                  // the one-frame delay
        CHECK(span.second == expectedLast);
        CHECK(holes == 0);
        CHECK_FALSE(engine.isPlaying(h));        // and it ended
        engine.stop(h);
    }
}

TEST_CASE("AudioEngine: a PCM voice plays to its last frame, whatever its length")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));

    // Around the cache size (512), below it, a multiple of it, and the 4800 of
    // the original finding. The pull pieces (331) keep off the chunk grid.
    for (int n : { 2, 100, 511, 512, 513, 1000, 1024, 4800, 9600 })
    {
        INFO("clip of " << n << " frames");
        const AudioAsset clip = constantClip(n);
        const uint64_t last   = static_cast<uint64_t>(n) - 1;
        const uint64_t pull   = static_cast<uint64_t>(n) + 2048;

        // raw PCM
        checkPlaysToEnd(engine, engine.play(clip.audioData, kCurveRate, 2), last, pull);

        // an asset without a curve takes the same path
        const uint64_t plain = engine.play(clip);
        REQUIRE(plain != 0);
        CHECK_FALSE(engine.hasSoundEnvelope(plain));
        checkPlaysToEnd(engine, plain, last, pull);

        // through the curve stage (reads as f32): the same length as without
        const uint64_t staged = engine.play(clip.audioData, kCurveRate, 2, HE::AudioEnvelope{}, 0);
        REQUIRE(staged != 0);
        CHECK(engine.hasSoundEnvelope(staged));
        checkPlaysToEnd(engine, staged, last, pull);
    }

    SUBCASE("a trimmed voice ends where the trim ends")
    {
        AudioAsset clip = constantClip(9600);
        clip.edit.trim  = HE::AudioTrim::fromRange(1000, 3700, 9600);   // 2700 frames: 140 past a chunk
        const uint64_t h = engine.play(clip);
        REQUIRE(h != 0);
        CHECK(engine.getSoundLengthFrames(h) == 2700);
        checkPlaysToEnd(engine, h, 2699, 6000);
    }

    SUBCASE("a looping voice is untouched: no gap at the wrap, no end")
    {
        const AudioAsset clip = constantClip(1000);   // 488 frames past a chunk
        const uint64_t h = engine.play(clip.audioData, kCurveRate, 2, 1.0f, 1.0f, true);
        REQUIRE(h != 0);
        const std::vector<float> mix = pullMix(engine, 3500, 331);
        uint64_t holes = 0;
        const auto span = soundingSpan(mix, holes);
        CHECK(span.first == 1);
        CHECK(span.second == 3499);
        CHECK(holes == 0);
        CHECK(engine.isPlaying(h));
        engine.stop(h);
    }
    engine.shutdown();
}

TEST_CASE("AudioEngine: the preview's curve lands at its offset and can change while it plays")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioAsset clip = patternClip(9600);
    const HE::AudioEnvelope curve = testCurve();

    // A selection [3000, 6000) played as a copy, the curve offset to 3000, is
    // the same signal as the asset trimmed to that range.
    const size_t bpf = 2 * sizeof(int16_t);
    const std::vector<uint8_t> slice(clip.audioData.begin() + 3000 * bpf, clip.audioData.begin() + 6000 * bpf);
    uint64_t h = engine.play(slice, kCurveRate, 2, curve, 3000);
    REQUIRE(h != 0);
    const std::vector<float> preview = pullMix(engine, 3000);
    engine.stop(h);
    CHECK(worstAgainstCurve(preview, clip, curve, 3000, [](uint64_t i) { return 3000 + i; }) < 1e-6);

    clip.edit.envelope = curve;
    clip.edit.trim     = HE::AudioTrim::fromRange(3000, 6000, 9600);
    h = engine.play(clip);
    REQUIRE(h != 0);
    const std::vector<float> trimmed = pullMix(engine, 3000);
    engine.stop(h);
    const bool same = preview == trimmed;
    CHECK(same);

    // Live edit: the curve swapped mid-play is heard once the frames miniaudio
    // had already pulled ahead are out — measured 65 frames (1.4 ms) at 48 kHz;
    // allowed up to 256 — and from then on exactly.
    h = engine.play(clip.audioData, kCurveRate, 2, HE::AudioEnvelope{}, 0);
    REQUIRE(h != 0);
    const std::vector<float> before = pullMix(engine, 960);
    HE::AudioEnvelope half;
    half.points = { { 0.0, 0.5f, HE::AudioCurveInterp::Linear } };
    CHECK(engine.setSoundEnvelope(h, half));
    const std::vector<float> after = pullMix(engine, 960);
    CHECK(worstAgainstCurve(before, clip, HE::AudioEnvelope{}, 960, [](uint64_t i) { return i; }) < 1e-6);
    // after[i] is source frame 959 + i (the one-frame delay).
    uint64_t sw = 960;
    for (uint64_t i = 0; i < 960 && sw == 960; ++i)
        if (std::fabs(after[i * 2] - sampleOf(clip, 959 + i, 0)) > 1e-6) sw = i;
    CHECK(sw <= 256);
    double worst = 0.0;
    for (uint64_t i = sw; i < 960; ++i)
        worst = std::max(worst, std::fabs(double(after[i * 2]) - 0.5 * double(sampleOf(clip, 959 + i, 0))));
    CHECK(worst < 1e-6);
    engine.stop(h);

    // A voice without the stage refuses (nothing to swap into), as does a dead handle.
    h = engine.play(clip.audioData, kCurveRate, 2);
    REQUIRE(h != 0);
    CHECK_FALSE(engine.setSoundEnvelope(h, half));
    engine.stop(h);
    CHECK_FALSE(engine.setSoundEnvelope(h, half));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a Vorbis voice is curved after decoding, before the resampler")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioAsset clip = makeVorbisClip();   // 22050 Hz mono: resampled and spread to stereo

    uint64_t h = engine.play(clip);
    REQUIRE(h != 0);
    const std::vector<float> plain = pullMix(engine, 4800);
    engine.stop(h);

    clip.edit.envelope.points = { { 0.0, 0.5f, HE::AudioCurveInterp::Linear } };
    h = engine.play(clip);
    REQUIRE(h != 0);
    CHECK(engine.hasSoundEnvelope(h));
    const std::vector<float> curved = pullMix(engine, 4800);
    engine.stop(h);

    // A flat -6 dB curve: everything downstream is linear, so the mix is the
    // plain one halved.
    double worst = 0.0, peak = 0.0;
    for (size_t i = 0; i < plain.size(); ++i)
    {
        worst = std::max(worst, std::fabs(double(curved[i]) - 0.5 * double(plain[i])));
        peak  = std::max(peak, std::fabs(double(plain[i])));
    }
    CHECK(peak > 0.3);
    CHECK(worst < 1e-5);
    engine.shutdown();
}

TEST_CASE("AudioSystem: a source playing an asset with a curve hears it, one without takes the old path")
{
    // The whole runtime chain — component, ContentManager, AudioSystem — not
    // just the engine: what an Audio Source plays in the game is the asset as
    // loaded, edit and all.
    HorizonWorld   world;
    ContentManager content;
    AudioAsset curved = patternClip(4800);
    curved.edit.envelope = testCurve();
    const HE::UUID curvedId = content.registerAudio(curved);
    const HE::UUID plainId  = content.registerAudio(patternClip(4800));

    auto a = world.createEntity("Curved");
    auto b = world.createEntity("Plain");
    AudioSourceComponent src;
    src.playOnStart = true;
    src.assetId = curvedId;
    world.registry().emplace<AudioSourceComponent>(a, src);
    src.assetId = plainId;
    world.registry().emplace<AudioSourceComponent>(b, src);

    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioSystem::playOnStart(world, engine, &content);

    const uint64_t ha = world.registry().get<AudioSourceComponent>(a).handle;
    const uint64_t hb = world.registry().get<AudioSourceComponent>(b).handle;
    REQUIRE(ha != 0);
    REQUIRE(hb != 0);
    CHECK(engine.hasSoundEnvelope(ha));
    CHECK_FALSE(engine.hasSoundEnvelope(hb));
    engine.shutdown();
}

// ─── Finished voices are freed ───────────────────────────────────────────────
// A voice holds a copy of its clip. One that has played out goes on the next
// start or the next AudioSystem::updateSpatial, and nothing else does.

TEST_CASE("AudioEngine: a finished voice is freed, a paused or looping one is not")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = constantClip(1000);

    const uint64_t done   = engine.play(clip);
    const uint64_t paused = engine.play(clip);
    const uint64_t loop   = engine.play(clip, 1.0f, 1.0f, true);
    pullMix(engine, 200);
    engine.pauseSound(paused);
    pullMix(engine, 4000);
    REQUIRE_FALSE(engine.isPlaying(done));
    CHECK(engine.busVoiceCount("") == 3);

    SUBCASE("by the next sound that starts")
    {
        const uint64_t next = engine.play(clip);
        CHECK(engine.busVoiceCount("") == 3);   // paused, loop, next
        CHECK(engine.isPlaying(next));
    }
    SUBCASE("by the frame, when nothing starts any more")
    {
        HorizonWorld world;
        AudioSystem::updateSpatial(world, engine);
        CHECK(engine.busVoiceCount("") == 2);
    }

    // What everyone who still holds the handle reads: a sound that is over.
    CHECK(engine.getSoundLengthFrames(done) == 0);
    CHECK(engine.getSoundCursorFrames(done) == 0);
    CHECK_FALSE(engine.isPlaying(done));
    CHECK_FALSE(engine.isPaused(done));
    engine.resumeSound(done);
    CHECK_FALSE(engine.isPlaying(done));

    CHECK(engine.isPlaying(loop));
    CHECK(engine.isPaused(paused));
    CHECK(engine.getSoundLengthFrames(paused) == 1000);
    engine.stop(loop);
    engine.resumeSound(paused);
    const std::vector<float> rest = pullMix(engine, 400);
    CHECK(rest[399 * 2] != 0.0f);   // and it goes on where it was
    engine.shutdown();
}

TEST_CASE("AudioEngine: freeing finished voices never cuts a tail")
{
    // The frame call between every pull, as in a running game; the pieces keep
    // off the 512-frame chunk grid (Thema 172).
    HorizonWorld world;
    for (int n : { 100, 512, 1000, 4800 })
    {
        INFO("clip of " << n << " frames");
        AudioEngine engine;
        REQUIRE(engine.init(true));
        REQUIRE(engine.play(constantClip(n)) != 0);
        std::vector<float> mix;
        for (int pulled = 0; pulled < n + 2048; pulled += 331)
        {
            const std::vector<float> piece = pullMix(engine, 331);
            mix.insert(mix.end(), piece.begin(), piece.end());
            AudioSystem::updateSpatial(world, engine);
        }
        uint64_t holes = 0;
        const auto span = soundingSpan(mix, holes);
        CHECK(span.first == 1);
        CHECK(span.second == static_cast<uint64_t>(n) - 1);
        CHECK(holes == 0);
        CHECK(engine.busVoiceCount("") == 0);
        engine.shutdown();
    }
}

// ─── Sources and listeners on child entities, and no listener at all ─────────

namespace
{
    entt::entity spawnAt(HorizonWorld& world, const char* name, glm::vec3 position,
                         glm::vec3 rotation = glm::vec3(0.0f), entt::entity parent = entt::null)
    {
        const entt::entity e = world.createEntity(name);
        TransformComponent t;
        t.position = position;
        t.rotation = rotation;
        world.registry().emplace<TransformComponent>(e, t);
        if (parent != entt::null) REQUIRE(world.reparentEntity(e, parent));
        return e;
    }

    // Mean level of one channel, past the spatializer's own smoothing.
    double levelOf(const std::vector<float>& mix, int channel)
    {
        double sum = 0.0;
        const size_t frames = mix.size() / 2, from = frames / 2;
        for (size_t i = from; i < frames; ++i) sum += std::fabs(double(mix[i * 2 + channel]));
        return sum / double(frames - from);
    }
}

TEST_CASE("AudioSystem: a source on a child entity sounds where the child is in the world")
{
    HorizonWorld   world;
    ContentManager content;
    AudioEngine    engine;
    REQUIRE(engine.init(true));

    // A quarter turn to the left puts the child's local +X at the world's -Z.
    const entt::entity parent = spawnAt(world, "Ship", { 100.0f, 0.0f, 0.0f }, { 0.0f, 90.0f, 0.0f });
    const entt::entity child  = spawnAt(world, "Engine", { 2.0f, 0.0f, 0.0f }, glm::vec3(0.0f), parent);
    AudioSourceComponent src;
    src.assetId     = content.registerAudio(constantClip(4800));
    src.playOnStart = src.spatial = src.loop = true;
    world.registry().emplace<AudioSourceComponent>(child, src);

    // Nothing has propagated a world matrix yet.
    AudioSystem::playOnStart(world, engine, &content);
    const uint64_t h = world.registry().get<AudioSourceComponent>(child).handle;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    REQUIRE(engine.getSoundPosition(h, x, y, z));
    CHECK(x == doctest::Approx(100.0f));
    CHECK(z == doctest::Approx(-2.0f));

    // The parent moves, the child's own transform does not change.
    world.registry().get<TransformComponent>(parent).position = { 0.0f, 5.0f, 0.0f };
    AudioSystem::updateSpatial(world, engine);
    REQUIRE(engine.getSoundPosition(h, x, y, z));
    CHECK(x == doctest::Approx(0.0f).epsilon(0.001));
    CHECK(y == doctest::Approx(5.0f));
    CHECK(z == doctest::Approx(-2.0f));
    engine.shutdown();
}

TEST_CASE("AudioSystem: a listener on a child entity hears from the child's place and facing")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));

    // The parent has turned round, so the world's +X is on the listener's left.
    const entt::entity body = spawnAt(world, "Body", { 200.0f, 0.0f, 0.0f }, { 0.0f, 180.0f, 0.0f });
    const entt::entity head = spawnAt(world, "Head", { 0.0f, 0.0f, 0.0f }, glm::vec3(0.0f), body);
    world.registry().emplace<AudioListenerComponent>(head);

    const AudioAsset clip = constantClip(4800);
    REQUIRE(engine.playSpatial(clip, 1.0f, 1.0f, true, 202.0f, 0.0f, 0.0f, 1.0f, 20.0f) != 0);
    AudioSystem::updateSpatial(world, engine);
    const std::vector<float> mix = pullMix(engine, 9600);
    CHECK(levelOf(mix, 0) > 0.02);                    // 2 m away, not 202
    CHECK(levelOf(mix, 0) > 1.5 * levelOf(mix, 1));   // on the left
    engine.shutdown();
}

TEST_CASE("AudioSystem: without a listener the main camera hears, a listener always wins")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));

    const entt::entity other = spawnAt(world, "Security camera", { -500.0f, 0.0f, 0.0f });
    world.registry().emplace<CameraComponent>(other);
    const entt::entity rig = spawnAt(world, "Rig", { 300.0f, 0.0f, 0.0f });
    const entt::entity cam = spawnAt(world, "Camera", { 0.0f, 2.0f, 0.0f }, glm::vec3(0.0f), rig);
    world.registry().emplace<CameraComponent>(cam).isMain = true;

    const AudioAsset clip = constantClip(4800);
    REQUIRE(engine.playSpatial(clip, 1.0f, 1.0f, true, 302.0f, 2.0f, 0.0f, 1.0f, 20.0f) != 0);
    AudioSystem::updateSpatial(world, engine);
    CHECK(levelOf(pullMix(engine, 9600), 1) > 0.02);   // 2 m to the camera's right

    const entt::entity ear = spawnAt(world, "Ear", { 0.0f, 0.0f, 0.0f });
    world.registry().emplace<AudioListenerComponent>(ear);
    AudioSystem::updateSpatial(world, engine);
    CHECK(levelOf(pullMix(engine, 9600), 1) == doctest::Approx(0.0));   // 302 m from the listener
    engine.shutdown();
}

TEST_CASE("AudioSystem: without a listener the camera in the picture hears, not a switched-off main one")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));

    const entt::entity off = spawnAt(world, "Intro camera", { -500.0f, 0.0f, 0.0f });
    world.registry().emplace<CameraComponent>(off).isMain = true;
    HE::setEntityActive(world.registry(), off, false);
    const entt::entity on = spawnAt(world, "Camera", { 300.0f, 0.0f, 0.0f });
    world.registry().emplace<CameraComponent>(on);

    REQUIRE(engine.playSpatial(constantClip(4800), 1.0f, 1.0f, true, 302.0f, 0.0f, 0.0f, 1.0f, 20.0f) != 0);
    AudioSystem::updateSpatial(world, engine);
    CHECK(levelOf(pullMix(engine, 9600), 1) > 0.02);
    engine.shutdown();
}

// ─── Fades ───────────────────────────────────────────────────────────────────
// Heard on a clip of one constant value (0.25), where the mix IS the gain.

namespace
{
    // The biggest jump from one frame to the next, the frame before `mix` included.
    double biggestStep(const std::vector<float>& mix, double before)
    {
        double worst = 0.0;
        for (size_t i = 0; i < mix.size() / 2; ++i)
        {
            worst  = std::max(worst, std::fabs(double(mix[i * 2]) - before));
            before = mix[i * 2];
        }
        return worst;
    }
}

TEST_CASE("AudioEngine: a voice fades to a volume in a straight line, whatever kind of voice it is")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    AudioAsset clip = constantClip(1000);
    uint64_t h = 0;
    SUBCASE("2D")            { h = engine.play(clip, 1.0f, 1.0f, true); }
    SUBCASE("pitched up")    { h = engine.play(clip, 1.0f, 2.0f, true); }
    SUBCASE("spatial")       { h = engine.playSpatial(clip, 1.0f, 1.0f, true, 0.0f, 0.0f, 0.0f, 1.0f, 20.0f, {},
                                                      AudioAttenuation::None); }
    SUBCASE("with an envelope")
    {
        clip.edit.envelope.points = { { 0.0, 1.0f, HE::AudioCurveInterp::Linear } };
        h = engine.play(clip, 1.0f, 1.0f, true);
        REQUIRE(engine.hasSoundEnvelope(h));
    }
    REQUIRE(h != 0);
    const double full = pullMix(engine, 2000).back();
    REQUIRE(full > 0.1);

    engine.fadeSound(h, 0.5f, 0.1f);   // 4800 frames
    CHECK(engine.getSoundVolume(h) == doctest::Approx(1.0f));
    std::vector<float> mix = pullMix(engine, 2400);
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.75f));
    CHECK(mix.back() == doctest::Approx(full * 0.75).epsilon(0.001));
    CHECK(biggestStep(mix, full) < full * 0.5 / 4800 * 1.1);
    CHECK(pullMix(engine, 2400).back() == doctest::Approx(full * 0.5).epsilon(0.001));
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.5f));
    CHECK(pullMix(engine, 1000).back() == doctest::Approx(full * 0.5).epsilon(0.001));   // and stays

    // A second fade takes over where the first one is.
    engine.fadeSound(h, 0.0f, 0.1f);
    pullMix(engine, 2400);
    engine.fadeSound(h, 1.0f, 0.1f);
    mix = pullMix(engine, 4800);
    CHECK(mix[0] == doctest::Approx(full * 0.25).epsilon(0.01));
    CHECK(mix.back() == doctest::Approx(full).epsilon(0.001));

    // setSoundVolume ends a fade.
    engine.fadeSound(h, 0.0f, 0.1f);
    pullMix(engine, 1200);
    engine.setSoundVolume(h, 0.9f);
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.9f));
    CHECK(pullMix(engine, 4800).back() == doctest::Approx(full * 0.9).epsilon(0.001));
    CHECK(engine.isPlaying(h));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a fade in starts from silence, also from a volume set in the same frame")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = constantClip(1000);
    uint64_t h = 0;
    SUBCASE("started at 0")
    {
        h = engine.play(clip, 0.0f, 1.0f, true);
        CHECK(engine.getSoundVolume(h) == 0.0f);
    }
    SUBCASE("set to 0 and faded in one go")
    {
        h = engine.play(clip, 1.0f, 1.0f, true);
        engine.setSoundVolume(h, 0.0f);
    }
    SUBCASE("the same on a voice that has been faded before")
    {
        h = engine.play(clip, 1.0f, 1.0f, true);
        engine.fadeSound(h, 0.5f, 0.01f);
        pullMix(engine, 2000);
        engine.setSoundVolume(h, 0.0f);
        pullMix(engine, 2000);
        engine.setSoundVolume(h, 1.0f);
        engine.setSoundVolume(h, 0.0f);
    }
    engine.fadeSound(h, 1.0f, 0.1f);
    const std::vector<float> mix = pullMix(engine, 6000);
    // Two steps of the line: a voice comes out a frame late (see above), so the
    // first frame to be heard is the fade's second.
    CHECK(biggestStep(mix, 0.0) < 0.25 / 4800 * 2.1);
    CHECK(mix.back() == doctest::Approx(0.25).epsilon(0.001));
    CHECK(engine.getSoundVolume(h) == doctest::Approx(1.0f));

    // Far above the volume it was started with, and nothing clips on the way.
    const uint64_t quiet = engine.play(clip, 0.05f, 1.0f, true);
    engine.stop(h);
    engine.fadeSound(quiet, 1.0f, 0.05f);
    CHECK(pullMix(engine, 4800).back() == doctest::Approx(0.25).epsilon(0.001));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a volume that is not a number for one frame does not cost a voice, or a muffled mix, its sound")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = constantClip(1000);
    const uint64_t h = engine.play(clip, 1.0f, 1.0f, true);

    SUBCASE("on a voice that has been faded")
    {
        engine.fadeSound(h, 0.5f, 0.01f);
        pullMix(engine, 2000);
        engine.setSoundVolume(h, std::nanf(""));
        pullMix(engine, 2000);
        engine.setSoundVolume(h, 1.0f);
    }
    SUBCASE("on a voice that is then faded")
    {
        engine.setSoundVolume(h, std::nanf(""));
        engine.fadeSound(h, 1.0f, 0.01f);
    }
    SUBCASE("under a low pass on the whole mix")
    {
        engine.setMasterRuntimeLowPass(5000.0f);
        pullMix(engine, 2000);
        engine.setSoundVolume(h, std::nanf(""));
        pullMix(engine, 2000);
        engine.setSoundVolume(h, 1.0f);
    }
    pullMix(engine, 4000);
    CHECK(pullMix(engine, 1000).back() == doctest::Approx(0.25).epsilon(0.001));
    engine.shutdown();
}

TEST_CASE("AudioEngine: a fade out ends in silence and frees the voice, a pause holds it")
{
    HorizonWorld world;
    AudioEngine  engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = constantClip(1000);
    const uint64_t h = engine.play(clip, 1.0f, 1.0f, true);
    pullMix(engine, 1000);

    engine.fadeOutSound(h, 0.1f);
    pullMix(engine, 2400);
    engine.pauseSound(h);
    pullMix(engine, 48000);   // ten times what the fade has left
    AudioSystem::updateSpatial(world, engine);
    REQUIRE(engine.isPaused(h));
    CHECK(engine.getSoundVolume(h) == doctest::Approx(0.5f));

    SUBCASE("resumed, it fades on and is gone")
    {
        engine.resumeSound(h);
        const std::vector<float> rest = pullMix(engine, 4800);
        CHECK(rest[0] == doctest::Approx(0.125).epsilon(0.01));
        CHECK(biggestStep(rest, 0.125) < 0.25 / 4800 * 1.1);
        CHECK(rest.back() == 0.0f);
        CHECK_FALSE(engine.isPlaying(h));   // over, even before anybody frees it
        AudioSystem::updateSpatial(world, engine);
        CHECK(engine.busVoiceCount("") == 0);
        CHECK(engine.getSoundVolume(h) == 0.0f);
    }
    SUBCASE("a new volume takes the fade out back")
    {
        engine.setSoundVolume(h, 1.0f);
        CHECK(engine.getSoundVolume(h) == doctest::Approx(1.0f));
        engine.resumeSound(h);
        CHECK(pullMix(engine, 9600).back() == doctest::Approx(0.25).epsilon(0.001));
        AudioSystem::updateSpatial(world, engine);
        CHECK(engine.isPlaying(h));
    }
    engine.shutdown();
}

// ─── Layers ──────────────────────────────────────────────────────────────────

TEST_CASE("AudioEngine: layers start on the same sample, one that fails does not hold up the others")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    pullMix(engine, 777);   // not on a round engine time

    // A signal and its negative: together they are silence, a sample apart they are not.
    const AudioAsset plus = patternClip(4800);
    AudioAsset minus = plus;
    auto* s = reinterpret_cast<int16_t*>(minus.audioData.data());
    for (size_t i = 0; i < minus.audioData.size() / 2; ++i) s[i] = static_cast<int16_t>(-s[i]);

    const std::vector<uint64_t> layers = engine.playLayers({ &plus, nullptr, &minus }, 1.0f, true);
    REQUIRE(layers.size() == 3);
    CHECK(layers[1] == 0);
    REQUIRE(layers[0] != 0);
    REQUIRE(layers[2] != 0);
    CHECK(engine.isPlaying(layers[0]));   // before the mixer has got to it
    CHECK(engine.isSoundLooping(layers[2]));

    const std::vector<float> both = pullMix(engine, 9600);
    CHECK(*std::max_element(both.begin(), both.end()) < 1e-6f);

    engine.stop(layers[2]);
    const std::vector<float> one = pullMix(engine, 4800);
    CHECK(*std::max_element(one.begin(), one.end()) > 0.1f);   // it was not just silent
    engine.shutdown();
}

TEST_CASE("AudioEngine: a layer can be paused and faded before it has started")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    const AudioAsset clip = constantClip(1000);

    const std::vector<uint64_t> layers = engine.playLayers({ &clip, &clip }, 0.0f, true);
    REQUIRE(layers.size() == 2);
    engine.pauseSound(layers[0]);
    CHECK(engine.isPaused(layers[0]));
    engine.fadeSound(layers[1], 1.0f, 0.1f);
    const std::vector<float> mix = pullMix(engine, 9600);
    uint64_t holes = 0;
    CHECK(soundingSpan(mix, holes).first > 2300);           // the 50 ms ahead
    CHECK(biggestStep(mix, 0.0) < 0.25 / 4800 * 1.1);       // no blip at the start
    CHECK(mix.back() == doctest::Approx(0.25).epsilon(0.001));
    CHECK(engine.isPaused(layers[0]));
    engine.shutdown();
}

// ─── Moving a voice to another bus ───────────────────────────────────────────

TEST_CASE("AudioEngine: a playing voice moves to another bus and back")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.createBus("Half", 0.5f));
    const uint64_t h = engine.play(constantClip(1000), 1.0f, 1.0f, true);
    pullMix(engine, 1000);

    CHECK(engine.setSoundBus(h, "Half"));
    CHECK(engine.getSoundBus(h) == "Half");
    CHECK(engine.busVoiceCount("Half") == 1);
    CHECK(pullMix(engine, 1000).back() == doctest::Approx(0.125));

    CHECK_FALSE(engine.setSoundBus(h, "Nope"));
    CHECK(engine.getSoundBus(h) == "Half");
    CHECK_FALSE(engine.setSoundBus(99999, "Half"));

    CHECK(engine.setSoundBus(h, ""));
    CHECK(pullMix(engine, 1000).back() == doctest::Approx(0.25));
    CHECK(engine.removeBus("Half"));   // takes nothing with it any more
    CHECK(engine.isPlaying(h));
    engine.shutdown();
}

// ─── With the mixer running ──────────────────────────────────────────────────

TEST_CASE("AudioEngine: voices come, fade in, move and go under a running mixer, without a blip")
{
    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.createBus("Music"));
    HorizonWorld world;

    // The device thread, only far busier, so the calls below land inside its blocks.
    std::atomic<bool>  stop{ false };
    std::atomic<float> loudest{ 0.0f };
    std::thread mixer([&] {
        std::vector<float> mix(64 * 2);
        while (!stop)
        {
            engine.readMixedFrames(mix.data(), 64);
            for (float v : mix) if (std::fabs(v) > loudest) loudest = std::fabs(v);
        }
    });

    const AudioAsset loop = constantClip(1000), brief = constantClip(3);
    for (int i = 0; i < 3000; ++i)
    {
        // Silent, and on its way up so slowly that it stays so. The brief one ends by itself.
        const uint64_t h = (i % 2) ? engine.play(loop, 0.0f, 1.0f, true)
                                   : engine.playSpatial(loop, 0.0f, 1.0f, true, 0.0f, 0.0f, 0.0f);
        engine.fadeSound(h, 1.0f, 80000.0f);
        engine.setSoundBus(h, "Music");
        engine.setSoundLowPass(h, 500.0f);
        engine.setBusRuntimeLowPass("Music", static_cast<float>(i % 3) * 400.0f);
        engine.play(brief, 0.0f);
        if (i % 5 == 0) { engine.pauseSound(h); engine.resumeSound(h); }
        AudioSystem::updateSpatial(world, engine);
        if (i % 2) engine.stop(h);
        else       engine.fadeOutSound(h, 0.001f);
    }
    for (int i = 0; i < 2000 && engine.busVoiceCount("") + engine.busVoiceCount("Music") > 0; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        AudioSystem::updateSpatial(world, engine);
    }
    CHECK(engine.busVoiceCount("") == 0);        // every brief one
    CHECK(engine.busVoiceCount("Music") == 0);   // every faded one
    stop = true;
    mixer.join();
    CHECK(loudest < 0.01f);
    engine.shutdown();
}

// ─── The script API ──────────────────────────────────────────────────────────

TEST_CASE("Engine::Audio: fades, layers, low pass and bus from a script")
{
    namespace Pb = Engine::Audio::Playback;
    ContentManager cm;
    cm.setEngineContentRoot((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
    const std::string clip = "Engine/Audio/Weather/Thunder.hasset";

    // Without an app behind the call nothing happens, and nothing breaks.
    CHECK(Pb::playLayers({ clip, clip }).size() == 2);
    Engine::Sound(1).fadeTo(1.0f, 1.0f);
    Engine::Sound(1).setLowPass(500.0f);
    Engine::Audio::Mixer::setLowPass(Engine::Audio::AudioBus::Master, 500.0f);

    AudioEngine engine;
    REQUIRE(engine.init(true));
    REQUIRE(engine.createBus("Music"));
    HE::impl::Ctx c{};
    c.audio = &engine; c.content = &cm;
    Engine::detail::CallerScope scope(c);

    std::vector<Engine::Sound> layers = Pb::playLayers({ clip, "Sounds/NotThere.hasset", clip }, 0.0f, true);
    REQUIRE(layers.size() == 3);
    CHECK(layers[0].isPlaying());
    CHECK(layers[0].isLooping());
    CHECK_FALSE(layers[1].isValid());
    CHECK(layers[2].isPlaying());

    layers[0].fadeTo(1.0f, 0.1f);
    layers[0].setBus("Music");
    CHECK(engine.getSoundBus(layers[0].id()) == "Music");
    layers[0].setBus("Nope");                              // warned, not moved
    CHECK(engine.getSoundBus(layers[0].id()) == "Music");
    layers[0].setBus(Engine::Audio::AudioBus::Master);
    CHECK(engine.getSoundBus(layers[0].id()) == "");
    layers[2].fadeOut(0.05f);
    pullMix(engine, 9600);
    CHECK(layers[0].volume() == doctest::Approx(1.0f));
    CHECK_FALSE(layers[2].isPlaying());
    layers[0].fadeTo(std::nanf(""), 1.0f);                 // warned, ignored
    CHECK(layers[0].volume() == doctest::Approx(1.0f));
    layers[0].fadeOut(0.0f);                               // no time at all: stopped
    CHECK_FALSE(layers[0].isPlaying());

    // A list built up at run time, and one of plain paths.
    CHECK(Pb::playLayers(std::vector<Engine::Content::SoundAsset>(2, clip)).size() == 2);
    CHECK(Pb::playLayers({ "Sounds/NotThere.hasset", "Engine/Audio/Weather/Thunder.hasset" })[1].isPlaying());
    // As generated code calls it: its String list in, its Int list out.
    const std::vector<std::string> paths{ clip };
    CHECK(Engine::detail::pin::asInt(Pb::playLayers(paths))[0] != 0);

    HE::impl::audio::setPlaybackHeld(true);
    layers = Pb::playLayers({ clip });
    HE::impl::audio::setPlaybackHeld(false);
    REQUIRE(layers.size() == 1);
    CHECK_FALSE(layers[0].isValid());
    engine.shutdown();
}
