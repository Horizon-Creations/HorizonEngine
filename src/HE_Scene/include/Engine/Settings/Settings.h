#pragma once
// Engine::Settings: the player's settings, laid out like an options menu
// (docs/engine-api-inventory/Settings.md): Graphics, Audio, Display, Controls.
// The engine loads what was saved at start; nothing is written before save().
#include <Engine/Settings/Graphics.h>
#include <Engine/Settings/Audio.h>
#include <Engine/Settings/Display.h>
#include <Engine/Settings/Controls.h>

namespace Engine::Settings {

// Writes every player choice (all four submodules and the upscaler
// technologies under Rendering) to the prefs. False where there is nowhere to
// write (the editor outside Play, a test without a sandbox).
bool save();
// Back to the project's values, applied at once; not saved until save().
void reset();

} // namespace Engine::Settings
