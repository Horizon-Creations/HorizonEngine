#pragma once
// Engine::Input::Keyboard (docs/engine-api-inventory/Input.md): held keys. A key
// is the physical position (an SDL scancode), so W is where W is on a US board
// whatever the layout prints on it. One-shot presses belong to Input::Actions.
#include <Engine/EngineTypes.h>

namespace Engine::Input {

// Saved graphs keep the number: new keys go at the END, never in between.
HE_ENGINE_ENUM(Key, "Input",
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    F13, F14, F15, F16, F17, F18, F19, F20, F21, F22, F23, F24,
    Enter, Escape, Backspace, Tab, Space,
    Minus, Equals, LeftBracket, RightBracket, Backslash, Semicolon, Apostrophe, Grave,
    Comma, Period, Slash, CapsLock, PrintScreen, ScrollLock, Pause,
    Insert, Home, PageUp, Delete, End, PageDown, Right, Left, Down, Up,
    NumLock, KeypadDivide, KeypadMultiply, KeypadMinus, KeypadPlus, KeypadEnter,
    Keypad0, Keypad1, Keypad2, Keypad3, Keypad4, Keypad5, Keypad6, Keypad7, Keypad8, Keypad9,
    KeypadPeriod, Menu,
    LeftCtrl, LeftShift, LeftAlt, LeftGui, RightCtrl, RightShift, RightAlt, RightGui)

namespace Keyboard {

// Held this frame. False while the game is paused for the UI (Routing UIOnly).
bool isDown(Key key);

} // namespace Keyboard

} // namespace Engine::Input
