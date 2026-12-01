#pragma once
// Engine::Input::Actions (Input.md): the project's input actions, by the name of
// their InputAction asset ("Jump"), and the player's own bindings for them.
// Every function belongs to one local player, the last argument: none (the
// default) is local player 1, Gameplay::Player::localPlayer(0). The events are
// onInputPressed(player, action) and friends (Scripting::Object); these are the
// polling twins. An unknown action reads false / 0; a silenced one (the game
// paused, the UI holding the input) reads as released.
#include <Engine/EngineTypes.h>
#include <Engine/Gameplay/Player.h>
#include <string>
#include <vector>

namespace Engine::Input {

// Keyboard covers the keys and every mouse button.
HE_ENGINE_ENUM(InputDevice, "Input", Keyboard, Gamepad)

namespace Actions {

// Held this frame.
bool  isDown(const std::string& action, ::Engine::Player player = {});
// One frame per press / release, the same moment as the event.
bool  wasPressed(const std::string& action, ::Engine::Player player = {});
bool  wasReleased(const std::string& action, ::Engine::Player player = {});
// -1..1 for keys and sticks, a displacement for the mouse.
float axis(const std::string& action, ::Engine::Player player = {});
Vec2  axis2D(const std::string& action, ::Engine::Player player = {});

// Listen for the player's next press on `device` and bind it to `action` (button
// actions only), replacing that device's half of its bindings. Escape or the
// pad's Start cancels; gameplay actions are silent while it listens. False for
// an axis, an unknown action or outside a running game.
bool  beginRebind(const std::string& action, InputDevice device, ::Engine::Player player = {});
// shortcut: cancel, isRebinding and save act on every local player at once
// (PlayerHost keeps them shared); per player when couch co-op needs it.
void  cancelRebind(::Engine::Player player = {});
bool  isRebinding(::Engine::Player player = {});
// After a capture: the other actions the new input also triggers (the binding
// is made anyway). Empty when none.
std::vector<std::string> rebindConflicts(::Engine::Player player = {});
// Readable ("Space", "A (South)", "Left Mouse Button"), several joined with
// " / ", empty when unbound.
std::string bindingName(const std::string& action, InputDevice device, ::Engine::Player player = {});
// Back to the project's bindings; saveBindings makes it stick.
void  resetBindings(::Engine::Player player = {});
// Into the preferences, loaded again at the next start.
bool  saveBindings(::Engine::Player player = {});

} // namespace Actions

} // namespace Engine::Input
