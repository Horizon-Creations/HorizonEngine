#pragma once
// Engine::Input::Routing (Input.md): whose input this frame is, the game's or
// the UI's. The cursor is a separate decision (UI::Cursor).
#include <Engine/EngineTypes.h>

namespace Engine::Input {

// GameOnly: the UI draws but receives nothing; the cursor is captured and hidden.
// GameAndUI (the default): a pointer over the UI belongs to it, everything else
// reaches the game. UIOnly: the game reads nothing (a pause menu); only actions
// marked "run while paused" still fire.
HE_ENGINE_ENUM(InputMode, "Input", GameOnly, GameAndUI, UIOnly)

namespace Routing {

void      setMode(InputMode mode);
InputMode mode();

} // namespace Routing

} // namespace Engine::Input
