#pragma once
// Engine::Audio::Mixer (Audio.md "Mixer"): the game's runtime bus volume, for
// ducking, fades and script-driven mixing. One of three layers that multiply:
// the project's bus volume × the player's (Settings::Audio) × this. Never saved,
// and it overwrites neither of the other two.
#include <Engine/Audio/AudioBus.h>

namespace Engine::Audio::Mixer {

// Linear gain 0..2 (clamped), 1 = no change. A bus the project does not have,
// or a non-finite value, warns and changes nothing.
void  setVolume(const AudioBus& bus, float volume);
// This layer alone, so a fade can start where the last one ended; 1 when never set.
float volume(const AudioBus& bus);
// Muffles everything the bus plays (Master: the whole mix) above `hz`, 0 = off:
// under water, at low health, behind a pause menu. On top of the bus's EQ from
// the project, which stays as it is. An unknown bus warns and changes nothing.
void  setLowPass(const AudioBus& bus, float hz);

} // namespace Engine::Audio::Mixer
