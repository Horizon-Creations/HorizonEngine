// Engine::Input::{Keyboard, Mouse, Gamepad, Actions, Routing} (Thema 360,
// Input.md). Each forwards to HE::impl::input, the snapshot the apps push every
// frame; the enums become the SDL names that snapshot is keyed by.
#include <Engine/Input/Keyboard.h>
#include <Engine/Input/Mouse.h>
#include <Engine/Input/Touch.h>
#include <Engine/Input/Gamepad.h>
#include <Engine/Input/Actions.h>
#include <Engine/Input/Routing.h>
#include "EngineImpl.h"
#include <SDL3/SDL.h>
#include <iterator>

namespace Engine::Input {

namespace in = HE::impl::input;

namespace {

// Key's entries in order; sdlKeyName() and the test check it stays one to one.
constexpr SDL_Scancode kScancodes[] = {
    SDL_SCANCODE_A, SDL_SCANCODE_B, SDL_SCANCODE_C, SDL_SCANCODE_D, SDL_SCANCODE_E, SDL_SCANCODE_F,
    SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_I, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L,
    SDL_SCANCODE_M, SDL_SCANCODE_N, SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_Q, SDL_SCANCODE_R,
    SDL_SCANCODE_S, SDL_SCANCODE_T, SDL_SCANCODE_U, SDL_SCANCODE_V, SDL_SCANCODE_W, SDL_SCANCODE_X,
    SDL_SCANCODE_Y, SDL_SCANCODE_Z,
    SDL_SCANCODE_0, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
    SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9,
    SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5, SDL_SCANCODE_F6,
    SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F10, SDL_SCANCODE_F11, SDL_SCANCODE_F12,
    SDL_SCANCODE_F13, SDL_SCANCODE_F14, SDL_SCANCODE_F15, SDL_SCANCODE_F16, SDL_SCANCODE_F17, SDL_SCANCODE_F18,
    SDL_SCANCODE_F19, SDL_SCANCODE_F20, SDL_SCANCODE_F21, SDL_SCANCODE_F22, SDL_SCANCODE_F23, SDL_SCANCODE_F24,
    SDL_SCANCODE_RETURN, SDL_SCANCODE_ESCAPE, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_TAB, SDL_SCANCODE_SPACE,
    SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET,
    SDL_SCANCODE_BACKSLASH, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_GRAVE,
    SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD, SDL_SCANCODE_SLASH, SDL_SCANCODE_CAPSLOCK,
    SDL_SCANCODE_PRINTSCREEN, SDL_SCANCODE_SCROLLLOCK, SDL_SCANCODE_PAUSE,
    SDL_SCANCODE_INSERT, SDL_SCANCODE_HOME, SDL_SCANCODE_PAGEUP, SDL_SCANCODE_DELETE, SDL_SCANCODE_END,
    SDL_SCANCODE_PAGEDOWN, SDL_SCANCODE_RIGHT, SDL_SCANCODE_LEFT, SDL_SCANCODE_DOWN, SDL_SCANCODE_UP,
    SDL_SCANCODE_NUMLOCKCLEAR, SDL_SCANCODE_KP_DIVIDE, SDL_SCANCODE_KP_MULTIPLY, SDL_SCANCODE_KP_MINUS,
    SDL_SCANCODE_KP_PLUS, SDL_SCANCODE_KP_ENTER,
    SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_2, SDL_SCANCODE_KP_3, SDL_SCANCODE_KP_4,
    SDL_SCANCODE_KP_5, SDL_SCANCODE_KP_6, SDL_SCANCODE_KP_7, SDL_SCANCODE_KP_8, SDL_SCANCODE_KP_9,
    SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_APPLICATION,
    SDL_SCANCODE_LCTRL, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_LALT, SDL_SCANCODE_LGUI,
    SDL_SCANCODE_RCTRL, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_RALT, SDL_SCANCODE_RGUI,
};
static_assert(std::size(kScancodes) == static_cast<size_t>(Key::RightGui) + 1,
              "every Key needs its scancode, in the enum's order");

static_assert(static_cast<int>(GamepadButton::South) == SDL_GAMEPAD_BUTTON_SOUTH &&
              static_cast<int>(GamepadButton::Start) == SDL_GAMEPAD_BUTTON_START &&
              static_cast<int>(GamepadButton::DPadRight) == SDL_GAMEPAD_BUTTON_DPAD_RIGHT &&
              static_cast<int>(GamepadButton::Touchpad) == SDL_GAMEPAD_BUTTON_TOUCHPAD,
              "GamepadButton follows SDL_GamepadButton");
static_assert(static_cast<int>(GamepadAxis::LeftX) == SDL_GAMEPAD_AXIS_LEFTX &&
              static_cast<int>(GamepadAxis::RightTrigger) == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
              "GamepadAxis follows SDL_GamepadAxis");
static_assert(static_cast<int>(InputMode::GameOnly) == static_cast<int>(in::Mode::GameOnly) &&
              static_cast<int>(InputMode::GameAndUI) == static_cast<int>(in::Mode::GameAndUI) &&
              static_cast<int>(InputMode::UIOnly) == static_cast<int>(in::Mode::UIOnly),
              "InputMode follows HE::impl::input::Mode");

const char* sdlKeyName(Key key)
{
    const auto i = static_cast<size_t>(key);
    return i < std::size(kScancodes) ? SDL_GetScancodeName(kScancodes[i]) : "";
}

// The local player's index (none = player 1); -1 for a player that is not local.
int slotOf(::Engine::Player player)
{
    return player.id() == 0 ? 0 : Gameplay::Player::index(player);
}

const char* deviceName(InputDevice d) { return d == InputDevice::Gamepad ? "gamepad" : "keyboard"; }

} // namespace

namespace Keyboard {
bool isDown(Key key) { const char* n = sdlKeyName(key); return n && *n && in::keyDown(n); }
} // namespace Keyboard

namespace Mouse {
bool isDown(MouseButton button) { return in::mouseButton(static_cast<int>(button)); }
Vec2 position()    { return in::mousePosition(); }
Vec2 delta()       { return in::mouseDelta(); }
Vec2 scrollDelta() { return in::scrollDelta(); }
} // namespace Mouse

namespace Touch {
int count() { return static_cast<int>(in::touches().size()); }
Vec2 position(int index)
{
    const auto& t = in::touches();
    return index >= 0 && index < static_cast<int>(t.size()) ? t[static_cast<size_t>(index)].pos : Vec2(0.0f);
}
int id(int index)
{
    const auto& t = in::touches();
    return index >= 0 && index < static_cast<int>(t.size()) ? t[static_cast<size_t>(index)].id : 0;
}
} // namespace Touch

namespace Gamepad {
bool isConnected() { return in::gamepadConnected(); }
bool isDown(GamepadButton b)
{
    const char* n = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(b));
    return n && in::gamepadButton(n);
}
float axis(GamepadAxis a)
{
    const char* n = SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(a));
    return n ? in::gamepadAxis(n) : 0.0f;
}
bool rumble(float low, float high, float duration) { return in::rumble(low, high, duration); }
bool rumbleTriggers(float left, float right, float duration) { return in::rumbleTriggers(left, right, duration); }
void stopRumble() { in::stopRumble(); }
} // namespace Gamepad

namespace Actions {
bool isDown(const std::string& a, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 && in::actionDown(a, static_cast<size_t>(s)); }
bool wasPressed(const std::string& a, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 && in::actionPressed(a, static_cast<size_t>(s)); }
bool wasReleased(const std::string& a, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 && in::actionReleased(a, static_cast<size_t>(s)); }
float axis(const std::string& a, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 ? in::actionAxis(a, static_cast<size_t>(s)) : 0.0f; }
Vec2 axis2D(const std::string& a, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 ? in::actionAxis2D(a, static_cast<size_t>(s)) : Vec2(0.0f); }

bool beginRebind(const std::string& a, InputDevice d, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 && in::rebindBegin(a, deviceName(d), static_cast<size_t>(s)); }
void cancelRebind(::Engine::Player p) { if (const int s = slotOf(p); s >= 0) in::rebindCancel(static_cast<size_t>(s)); }
bool isRebinding(::Engine::Player p)  { const int s = slotOf(p); return s >= 0 && in::isRebinding(static_cast<size_t>(s)); }
std::vector<std::string> rebindConflicts(::Engine::Player p)
{
    std::vector<std::string> out;
    const int s = slotOf(p);
    if (s < 0) return out;
    // The host joins them with ", ".
    const std::string all = in::rebindConflict(static_cast<size_t>(s));
    for (size_t at = 0; at < all.size();)
    {
        size_t end = all.find(',', at);
        if (end == std::string::npos) end = all.size();
        std::string one = all.substr(at, end - at);
        one.erase(0, one.find_first_not_of(' '));
        if (!one.empty()) out.push_back(std::move(one));
        at = end + 1;
    }
    return out;
}
std::string bindingName(const std::string& a, InputDevice d, ::Engine::Player p)
{ const int s = slotOf(p); return s >= 0 ? in::bindingName(a, deviceName(d), static_cast<size_t>(s)) : std::string(); }
void resetBindings(::Engine::Player p) { if (const int s = slotOf(p); s >= 0) in::resetBindings(static_cast<size_t>(s)); }
bool saveBindings(::Engine::Player p)  { const int s = slotOf(p); return s >= 0 && in::saveBindings(static_cast<size_t>(s)); }
} // namespace Actions

namespace Routing {
void setMode(InputMode m) { in::setMode(static_cast<in::Mode>(static_cast<int>(m))); }
InputMode mode() { return static_cast<InputMode>(static_cast<int>(in::mode())); }
} // namespace Routing

} // namespace Engine::Input
