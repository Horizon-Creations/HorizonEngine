#pragma once
// Engine::Settings::Display: the player's window mode, exclusive-fullscreen
// resolution and VSync (Settings.md). The game applies them at once; the
// editor's Play records them (the window is the editor's).
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Settings::Display {

// Borderless is an undecorated window at its own size, not fullscreen.
HE_ENGINE_ENUM(WindowMode, "Settings.Display", Windowed, Borderless, Fullscreen)

// One mode of the display, in pixels. In HorizonCode the struct
// Settings.Display.DisplayResolution; Lua and Python get a table / dict.
struct DisplayResolution
{
    int   width = 0;
    int   height = 0;
    float refreshRate = 0.0f;
};

void       setWindowMode(WindowMode mode);
WindowMode windowMode();
// Exclusive Fullscreen only: ignored (debug log) in Windowed and Borderless, a
// mode not in availableResolutions() warns. The render resolution is this × the
// render scale (Graphics::renderScale).
void setResolution(const DisplayResolution& resolution);
// The chosen mode in Fullscreen; else the window's own size and the display's rate.
DisplayResolution resolution();
// The modes of the display the window is on.
std::vector<DisplayResolution> availableResolutions();

void setVSync(bool enabled);
bool isVSyncEnabled();

} // namespace Engine::Settings::Display
