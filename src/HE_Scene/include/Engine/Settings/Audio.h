#pragma once
// Engine::Settings::Audio: the player's volume per bus (Settings.md). One of
// three layers that multiply: the project's bus volume × this × the game's
// runtime value (Audio::Mixer, never saved).
#include <Engine/Audio/AudioBus.h>
#include <vector>

namespace Engine::Settings::Audio {

using ::Engine::Audio::AudioBus;

// Linear gain 0..2 (1 = as authored, above boosts), applied at once. A bus the
// project does not have, or a non-finite value, warns and changes nothing.
void  setVolume(const AudioBus& bus, float volume);
// The player's value; 1 when never set.
float volume(const AudioBus& bus);
// Master, then the project's buses.
std::vector<AudioBus> buses();

} // namespace Engine::Settings::Audio
