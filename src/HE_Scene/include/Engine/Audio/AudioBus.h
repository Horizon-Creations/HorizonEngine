#pragma once
// Engine::Audio::AudioBus: a mixer bus of the project (AudioBusConfig), by name
// (docs/engine-api-inventory/Audio.md). Master is built in. HorizonCode offers
// the project's buses in a dropdown; Lua and Python pass the name.
#include <string>

namespace Engine::Audio {

class AudioBus
{
public:
    AudioBus() = default;   // Master
    // A name that is no bus of the project warns, as the row and the Lua/Python
    // constructors do; the handle stays invalid (isValid()).
    AudioBus(std::string name);
    AudioBus(const char* name);
    // The engine's own construction from a name it already knows (buses()), or
    // only asks about (isValid of a pin): no warning.
    struct Unchecked {};
    AudioBus(std::string name, Unchecked) : m_name(std::move(name)) {}

    static const AudioBus Master;

    const std::string& name() const { return m_name; }
    // Master, or one of the project's buses (Settings::Audio::buses()).
    bool isValid() const;
    // The runtime layer (Audio::Mixer::setVolume / volume / setLowPass).
    void  setVolume(float volume) const;
    float volume() const;
    void  setLowPass(float hz) const;
    bool operator==(const AudioBus& o) const { return m_name == o.m_name; }

private:
    std::string m_name = "Master";
};

inline const AudioBus AudioBus::Master{};

} // namespace Engine::Audio
