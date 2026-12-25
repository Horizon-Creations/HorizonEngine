// Engine::Audio::{Playback, Mixer} (Thema 360, Audio.md). Each forwards to the
// HE::impl::audio function that does the work, in the caller's context.
#include <Engine/Audio/Playback.h>
#include <Engine/Audio/Mixer.h>
#include <Engine/Settings/Audio.h>
#include "EngineImpl.h"
#include "HorizonScene/AudioEngine.h"
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cmath>

namespace Engine::Audio {

namespace au = HE::impl::audio;

namespace {
// The app's mixer, or null where there is none (every call is a no-op then).
AudioEngine* mixer()
{
    AudioEngine* a = detail::ctx().audio;
    return a && a->isInitialized() ? a : nullptr;
}
bool isMaster(const AudioBus& bus) { return bus.name().empty() || bus.name() == "Master"; }
// Whether the running mixer has the bus; warns with the caller's name when not.
bool knownBus(AudioEngine& a, const AudioBus& bus, const char* what)
{
    if (isMaster(bus) || a.hasBus(bus.name())) return true;
    HE_LOG_WARN(Script, "%s: \"%s\" is not one of the project's audio buses — ignored", what, bus.name().c_str());
    return false;
}
} // namespace

bool AudioBus::isValid() const
{
    const std::vector<AudioBus> all = Settings::Audio::buses();
    return std::find(all.begin(), all.end(), *this) != all.end();
}

AudioBus::AudioBus(std::string name) : m_name(std::move(name))
{
    if (!isValid())
        HE_LOG_WARN(Script, "Audio.AudioBus: \"%s\" is not one of the project's audio buses",
                    m_name.c_str());
}
AudioBus::AudioBus(const char* name) : AudioBus(std::string(name ? name : "")) {}

namespace Playback {

PlayResult play(const Content::SoundAsset& asset, float volume, float pitch, bool loop)
{
    const int h = au::play(detail::ctx(), asset.path(), volume, pitch, loop);
    return { ::Engine::Sound(static_cast<uint32_t>(h)), h != 0 };
}
PlayResult playAt(const Content::SoundAsset& asset, Vec3 position, float volume, float pitch,
                  bool loop, float minDistance, float maxDistance)
{
    const int h = au::playAt(detail::ctx(), asset.path(), position, volume, pitch, loop, minDistance, maxDistance);
    return { ::Engine::Sound(static_cast<uint32_t>(h)), h != 0 };
}
std::vector<::Engine::Sound> playLayers(const SoundAssetList& layers, float volume, bool loop)
{
    std::vector<::Engine::Sound> sounds(layers.size());
    AudioEngine*    a       = mixer();
    ContentManager* content = detail::ctx().content;
    if (!a || !content || au::playbackHeld()) return sounds;
    // All loaded before a pointer is taken: a load may move the assets already there.
    std::vector<HE::UUID> ids;
    for (const Content::SoundAsset& l : layers)
        ids.push_back(l.isValid() ? content->localized(content->loadAsset(l.path())) : HE::UUID{});
    std::vector<const AudioAsset*> clips;
    for (const HE::UUID& id : ids)
    {
        const AudioAsset* clip = content->getAudio(id);
        clips.push_back(clip && !clip->audioData.empty() ? clip : nullptr);
    }
    const std::vector<uint64_t> handles = a->playLayers(clips, volume, loop);
    for (size_t i = 0; i < handles.size(); ++i) sounds[i] = ::Engine::Sound(static_cast<uint32_t>(handles[i]));
    return sounds;
}
void stopAll() { au::stopAll(detail::ctx()); }

namespace Sound {
namespace { int h(::Engine::Sound s) { return static_cast<int>(s.id()); } }
void  stop(::Engine::Sound s)      { au::stop(detail::ctx(), h(s)); }
void  pause(::Engine::Sound s)     { au::pause(detail::ctx(), h(s)); }
void  resume(::Engine::Sound s)    { au::resume(detail::ctx(), h(s)); }
bool  isPlaying(::Engine::Sound s) { return au::isPlaying(detail::ctx(), h(s)); }
bool  isPaused(::Engine::Sound s)  { return au::isPaused(detail::ctx(), h(s)); }
void  setVolume(::Engine::Sound s, float v) { au::setVolume(detail::ctx(), h(s), v); }
float volume(::Engine::Sound s)    { return au::getVolume(detail::ctx(), h(s)); }
void  fadeTo(::Engine::Sound s, float volume, float seconds)
{
    if (!std::isfinite(volume))
    {
        HE_LOG_WARN(Script, "%s", "Audio.Playback.Sound.fadeTo: the volume is not a number — ignored");
        return;
    }
    if (AudioEngine* a = mixer()) a->fadeSound(s.id(), volume, seconds);
}
void  fadeOut(::Engine::Sound s, float seconds) { if (AudioEngine* a = mixer()) a->fadeOutSound(s.id(), seconds); }
void  setLowPass(::Engine::Sound s, float hz)   { if (AudioEngine* a = mixer()) a->setSoundLowPass(s.id(), hz); }
void  setBus(::Engine::Sound s, const AudioBus& bus)
{
    AudioEngine* a = mixer();
    if (a && knownBus(*a, bus, "Audio.Playback.Sound.setBus"))
        a->setSoundBus(s.id(), isMaster(bus) ? std::string() : bus.name());
}
void  setPitch(::Engine::Sound s, float p)  { au::setPitch(detail::ctx(), h(s), p); }
float pitch(::Engine::Sound s)     { return au::getPitch(detail::ctx(), h(s)); }
void  setLooping(::Engine::Sound s, bool l) { au::setLooping(detail::ctx(), h(s), l); }
bool  isLooping(::Engine::Sound s) { return au::isLooping(detail::ctx(), h(s)); }
void  setPosition(::Engine::Sound s, Vec3 p) { au::setSoundPosition(detail::ctx(), h(s), p); }
Vec3  position(::Engine::Sound s)  { return au::soundPosition(detail::ctx(), h(s)); }
void  seek(::Engine::Sound s, float t) { au::seek(detail::ctx(), h(s), t); }
float time(::Engine::Sound s)      { return au::getTime(detail::ctx(), h(s)); }
float length(::Engine::Sound s)    { return au::getLength(detail::ctx(), h(s)); }
} // namespace Sound

} // namespace Playback

namespace Mixer {
void  setVolume(const AudioBus& bus, float volume) { au::setRuntimeBusVolume(detail::ctx(), bus.name(), volume); }
float volume(const AudioBus& bus) { return au::runtimeBusVolume(detail::ctx(), bus.name()); }
void  setLowPass(const AudioBus& bus, float hz)
{
    AudioEngine* a = mixer();
    if (!a || !knownBus(*a, bus, "Audio.Mixer.setLowPass")) return;
    if (isMaster(bus)) a->setMasterRuntimeLowPass(hz);
    else               a->setBusRuntimeLowPass(bus.name(), hz);
}
} // namespace Mixer

void  AudioBus::setVolume(float v) const { Mixer::setVolume(*this, v); }
float AudioBus::volume() const          { return Mixer::volume(*this); }
void  AudioBus::setLowPass(float hz) const { Mixer::setLowPass(*this, hz); }

} // namespace Engine::Audio
