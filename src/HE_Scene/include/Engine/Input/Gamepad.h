#pragma once
// Engine::Input::Gamepad (Input.md): every connected pad merged into one.
// Buttons are named by position (South is A on Xbox, Cross on PlayStation).
#include <Engine/EngineTypes.h>

namespace Engine::Input {

// SDL3's order (Input.cpp checks it): the number is SDL's button index.
HE_ENGINE_ENUM(GamepadButton, "Input",
    South, East, West, North, Back, Guide, Start, LeftStick, RightStick,
    LeftShoulder, RightShoulder, DPadUp, DPadDown, DPadLeft, DPadRight,
    Misc1, RightPaddle1, LeftPaddle1, RightPaddle2, LeftPaddle2, Touchpad)
HE_ENGINE_ENUM(GamepadAxis, "Input", LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger)

namespace Gamepad {

// Check before showing button prompts.
bool  isConnected();
bool  isDown(GamepadButton button);
// Sticks -1..1 (Y positive DOWNWARD), triggers 0..1, the deadzone
// (Settings::Controls::stickDeadzone) already applied.
float axis(GamepadAxis axis);
// `low` the heavy motor, `high` the light one, 0..1; `duration` in seconds, <= 0
// until stopRumble. Replaces a running rumble. False without a pad or outside a
// running game; stopped when the game pauses.
bool  rumble(float low, float high, float duration);
// The trigger motors (Xbox One/Series, DualSense); false on other pads.
bool  rumbleTriggers(float left, float right, float duration);
// Motors and triggers, every pad.
void  stopRumble();

} // namespace Gamepad

} // namespace Engine::Input
