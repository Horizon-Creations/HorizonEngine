#pragma once
// Engine::Settings::Controls: the player's stick and mouse look (Settings.md).
// Sensitivities are a scale on every camera rig's own (1 = as designed), so
// rigs keep their designed difference.

namespace Engine::Settings::Controls {

// 0..0.9, applied the next frame. Unset: the application's (0.15 in a game).
void  setStickDeadzone(float deadzone);
float stickDeadzone();
// 0.05..10, 1 when never chosen.
void  setStickLookSensitivity(float scale);
float stickLookSensitivity();
// Replaces every rig's own Invert Stick Y once chosen; false until then.
void  setStickLookInvertY(bool invert);
bool  isStickLookInvertY();
// The mouse's twin of the two above (invert flips the mouse's pitch only).
void  setMouseLookSensitivity(float scale);
float mouseLookSensitivity();
void  setMouseLookInvertY(bool invert);
bool  isMouseLookInvertY();

} // namespace Engine::Settings::Controls
