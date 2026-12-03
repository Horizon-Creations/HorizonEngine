#pragma once
// Engine::Audio::Playback (docs/engine-api-inventory/Audio.md): play a sound
// asset and steer the playing instance through its Sound handle. A gone sound
// (finished, stopped, never started) is harmless: setters do nothing, getters
// answer the neutral value (false, 0, pitch 1).
#include <Engine/Content/Asset.h>
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine {

// A playing (or finished) sound. 0 is "did not start": isValid() false.
class Sound
{
public:
    constexpr Sound() = default;
    constexpr Sound(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    void  stop() const;
    void  pause() const;
    void  resume() const;
    bool  isPlaying() const;
    bool  isPaused() const;
    void  setVolume(float volume) const;
    float volume() const;
    void  setPitch(float pitch) const;
    float pitch() const;
    void  setLooping(bool loop) const;
    bool  isLooping() const;
    void  setPosition(Vec3 position) const;
    Vec3  position() const;
    void  seek(float seconds) const;
    float time() const;
    float length() const;

private:
    uint32_t m_id = 0;
};

namespace Audio::Playback {

// What play/playAt answer: the sound, and whether it started. It does not start
// while playback is held (the editor outside Play), without an audio device, or
// when the asset does not load or holds no audio.
struct PlayResult
{
    ::Engine::Sound sound;
    bool success = false;
};

// 2D, at `volume` (1 as authored) and `pitch` (1 as recorded, 2 = an octave up).
PlayResult play(const Content::SoundAsset& asset, float volume = 1.0f, float pitch = 1.0f, bool loop = false);
// 3D at `position`: full volume inside minDistance, silent past maxDistance,
// heard from the level's Audio Listener.
PlayResult playAt(const Content::SoundAsset& asset, Vec3 position, float volume = 1.0f, float pitch = 1.0f,
                  bool loop = false, float minDistance = 1.0f, float maxDistance = 20.0f);
void stopAll();

namespace Sound {
// Gone for good; play again for a new one. Pause keeps the place.
void  stop(::Engine::Sound sound);
void  pause(::Engine::Sound sound);
void  resume(::Engine::Sound sound);
// False while paused as well; isPaused tells the two apart.
bool  isPlaying(::Engine::Sound sound);
bool  isPaused(::Engine::Sound sound);
// Its own gain (1 as played), not the bus volume (Audio::Mixer).
void  setVolume(::Engine::Sound sound, float volume);
float volume(::Engine::Sound sound);
void  setPitch(::Engine::Sound sound, float pitch);
float pitch(::Engine::Sound sound);
// Switching it off lets the current pass finish.
void  setLooping(::Engine::Sound sound, bool loop);
bool  isLooping(::Engine::Sound sound);
// Where a 3D sound is in the world; zero for a 2D one.
void  setPosition(::Engine::Sound sound, Vec3 position);
Vec3  position(::Engine::Sound sound);
// Seconds of the clip (pitch does not stretch them), clamped to 0..length.
void  seek(::Engine::Sound sound, float seconds);
float time(::Engine::Sound sound);
float length(::Engine::Sound sound);
} // namespace Sound

} // namespace Audio::Playback

inline void  Sound::stop() const   { Audio::Playback::Sound::stop(*this); }
inline void  Sound::pause() const  { Audio::Playback::Sound::pause(*this); }
inline void  Sound::resume() const { Audio::Playback::Sound::resume(*this); }
inline bool  Sound::isPlaying() const { return Audio::Playback::Sound::isPlaying(*this); }
inline bool  Sound::isPaused() const  { return Audio::Playback::Sound::isPaused(*this); }
inline void  Sound::setVolume(float v) const { Audio::Playback::Sound::setVolume(*this, v); }
inline float Sound::volume() const    { return Audio::Playback::Sound::volume(*this); }
inline void  Sound::setPitch(float p) const { Audio::Playback::Sound::setPitch(*this, p); }
inline float Sound::pitch() const     { return Audio::Playback::Sound::pitch(*this); }
inline void  Sound::setLooping(bool l) const { Audio::Playback::Sound::setLooping(*this, l); }
inline bool  Sound::isLooping() const { return Audio::Playback::Sound::isLooping(*this); }
inline void  Sound::setPosition(Vec3 p) const { Audio::Playback::Sound::setPosition(*this, p); }
inline Vec3  Sound::position() const  { return Audio::Playback::Sound::position(*this); }
inline void  Sound::seek(float s) const { Audio::Playback::Sound::seek(*this, s); }
inline float Sound::time() const      { return Audio::Playback::Sound::time(*this); }
inline float Sound::length() const    { return Audio::Playback::Sound::length(*this); }

} // namespace Engine
