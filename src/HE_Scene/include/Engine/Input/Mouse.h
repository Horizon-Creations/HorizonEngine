#pragma once
// Engine::Input::Mouse (Input.md): buttons, pointer and wheel of this frame.
#include <Engine/EngineTypes.h>

namespace Engine::Input {

// X1/X2 are the side buttons (back/forward).
HE_ENGINE_ENUM(MouseButton, "Input", Left, Right, Middle, X1, X2)

namespace Mouse {

bool isDown(MouseButton button);
// Window pixels from the top-left. Keeps answering under UIOnly routing.
Vec2 position();
// Movement since the last frame in pixels: what mouse look reads (the position
// stops changing once the cursor is captured).
Vec2 delta();
// The wheel's travel this frame: x horizontal, y vertical (positive away from
// the user).
Vec2 scrollDelta();

} // namespace Mouse

} // namespace Engine::Input
