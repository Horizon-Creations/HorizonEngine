// Engine::Audio::{Playback, Mixer} (Thema 360, Audio.md). Each forwards to the
// HE::impl::audio function that does the work, in the caller's context.
#include <Engine/Audio/Playback.h>
#include <Engine/Audio/Mixer.h>
#include <Engine/Settings/Audio.h>
#include "EngineImpl.h"
#include <Diagnostics/Logger.h>
#include <algorithm>

namespace Engine::Audio {

namespace au = HE::impl::audio;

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
} // namespace Mixer

void  AudioBus::setVolume(float v) const { Mixer::setVolume(*this, v); }
float AudioBus::volume() const          { return Mixer::volume(*this); }

} // namespace Engine::Audio
