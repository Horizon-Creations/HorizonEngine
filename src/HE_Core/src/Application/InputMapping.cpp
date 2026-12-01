#include "Application/InputMapping.h"
#include <algorithm>
#include "Application/Input.h"

void InputMapping::mapAction(std::string name, std::vector<ActionBinding> bindings)
{
    m_actions[name].bindings = std::move(bindings);
}

void InputMapping::mapAxis(std::string name, std::vector<AxisBinding> bindings)
{
    AxisEntry& e = m_axes[name];
    e.bindings = std::move(bindings);
    e.yBindings.clear();
    e.is2D = false;
}

void InputMapping::mapAxis2D(std::string name, std::vector<AxisBinding> xBindings,
                             std::vector<AxisBinding> yBindings)
{
    AxisEntry& e = m_axes[name];
    e.bindings  = std::move(xBindings);
    e.yBindings = std::move(yBindings);
    e.is2D      = true;
}

namespace
{
// Field by field: the structs are aggregates meant to stay brace-initialisable,
// so they get no operator== of their own.
bool sameBinding(const ActionBinding& a, const ActionBinding& b)
{
    return a.key == b.key && a.gamepadButton == b.gamepadButton &&
           a.mouseButton == b.mouseButton;
}

bool sameBinding(const AxisBinding& a, const AxisBinding& b)
{
    return a.positiveKey == b.positiveKey && a.negativeKey == b.negativeKey &&
           a.scale == b.scale && a.source == b.source &&
           a.positiveButton == b.positiveButton && a.negativeButton == b.negativeButton;
}

template <class B>
void appendNew(std::vector<B>& into, const std::vector<B>& from)
{
    for (const B& b : from)
        if (std::none_of(into.begin(), into.end(),
                         [&](const B& have) { return sameBinding(have, b); }))
            into.push_back(b);
}
} // namespace

void InputMapping::addAction(const std::string& name, const std::vector<ActionBinding>& bindings)
{
    appendNew(m_actions[name].bindings, bindings);
}

void InputMapping::addAxis(const std::string& name, const std::vector<AxisBinding>& bindings)
{
    AxisEntry& e = m_axes[name];
    if (e.is2D)
    {
        e.bindings.clear();
        e.yBindings.clear();
        e.is2D = false;
    }
    appendNew(e.bindings, bindings);
}

void InputMapping::addAxis2D(const std::string& name, const std::vector<AxisBinding>& xBindings,
                             const std::vector<AxisBinding>& yBindings)
{
    AxisEntry& e = m_axes[name];
    if (!e.is2D)
    {
        e.bindings.clear();   // a fresh entry is 1D by default and empty anyway
        e.yBindings.clear();
        e.is2D = true;
    }
    appendNew(e.bindings,  xBindings);
    appendNew(e.yBindings, yBindings);
}

void InputMapping::clear()
{
    m_actions.clear();
    m_axes.clear();
}

void InputMapping::tick(const Input& input, const MouseFrame& deskMouse, InputDevices devices)
{
    // Without the desk, no key reads as down and the mouse did nothing — the
    // same answer a player gets whose keyboard is on someone else's lap.
    const MouseFrame mouse = devices.keyboardMouse ? deskMouse : MouseFrame{};
    auto keyDown = [&](SDL_Scancode k)
    { return devices.keyboardMouse && k != SDL_SCANCODE_UNKNOWN && input.IsKeyDown(k); };
    auto padDown = [&](SDL_GamepadButton b)
    { return b != SDL_GAMEPAD_BUTTON_INVALID && input.isGamepadButtonDown(b, devices.gamepadSlot); };
    auto padAxis = [&](SDL_GamepadAxis a)
    { return input.gamepadAxisFiltered(a, devices.gamepadSlot); };

    for (auto& [name, entry] : m_actions)
    {
        bool prev = entry.state.isPressed;
        bool cur  = false;
        for (auto& b : entry.bindings)
        {
            cur = cur || keyDown(b.key);
            cur = cur || padDown(b.gamepadButton);
            cur = cur || (b.mouseButton >= 0 && b.mouseButton < kMouseButtonCount &&
                          (mouse.buttons & (1u << b.mouseButton)) != 0);
        }

        entry.state.isPressed    = cur;
        entry.state.justPressed  = cur  && !prev;
        entry.state.justReleased = !cur && prev;
    }

    // One axis component from its bindings.
    //
    // The keys are summed and clamped; the delta sources are added on top,
    // UNCLAMPED. Clamping the total would cap a fast mouse flick at one held
    // key's worth of turn, which is the whole reason mouse look could not be
    // expressed as an axis before. Clamping the keys on their own keeps the old
    // guarantee where it belonged: two key bindings on one axis cannot push a
    // held direction past full deflection.
    auto component = [&](const std::vector<AxisBinding>& binds)
    {
        float keys = 0.0f, delta = 0.0f;
        for (const AxisBinding& b : binds)
        {
            switch (b.source)
            {
            case AxisSource::Key:
                if (keyDown(b.positiveKey))    keys += b.scale;
                if (keyDown(b.negativeKey))    keys -= b.scale;
                if (padDown(b.positiveButton)) keys += b.scale;
                if (padDown(b.negativeButton)) keys -= b.scale;
                break;
            case AxisSource::MouseX:     delta += mouse.dx    * b.scale; break;
            case AxisSource::MouseY:     delta += mouse.dy    * b.scale; break;
            case AxisSource::MouseWheel: delta += mouse.wheel * b.scale; break;
            case AxisSource::MouseWheelX: delta += mouse.wheelX * b.scale; break;
            // Held states like the keys: they join the clamped sum, so a stick
            // plus a key bound to the same axis cannot exceed full deflection.
            case AxisSource::GamepadLeftX:
                keys += padAxis(SDL_GAMEPAD_AXIS_LEFTX) * b.scale; break;
            case AxisSource::GamepadLeftY:
                keys += padAxis(SDL_GAMEPAD_AXIS_LEFTY) * b.scale; break;
            case AxisSource::GamepadRightX:
                keys += padAxis(SDL_GAMEPAD_AXIS_RIGHTX) * b.scale; break;
            case AxisSource::GamepadRightY:
                keys += padAxis(SDL_GAMEPAD_AXIS_RIGHTY) * b.scale; break;
            case AxisSource::GamepadLeftTrigger:
                keys += padAxis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER) * b.scale; break;
            case AxisSource::GamepadRightTrigger:
                keys += padAxis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) * b.scale; break;
            }
        }
        return std::clamp(keys, -1.0f, 1.0f) + delta;
    };

    for (auto& [name, entry] : m_axes)
    {
        if (entry.is2D)
        {
            entry.state.x = component(entry.bindings);
            entry.state.y = component(entry.yBindings);
            entry.state.value = 0.0f;   // a 2D axis has no single value
        }
        else
        {
            entry.state.value = component(entry.bindings);
            entry.state.x = entry.state.y = 0.0f;
        }
    }
}

const InputActionState* InputMapping::getAction(const std::string& name) const
{
    auto it = m_actions.find(name);
    return it != m_actions.end() ? &it->second.state : nullptr;
}

const InputAxisState* InputMapping::getAxis(const std::string& name) const
{
    auto it = m_axes.find(name);
    return it != m_axes.end() ? &it->second.state : nullptr;
}

bool InputMapping::isPressed(const std::string& name) const
{
    auto* s = getAction(name);
    return s && s->isPressed;
}

bool InputMapping::justPressed(const std::string& name) const
{
    auto* s = getAction(name);
    return s && s->justPressed;
}

bool InputMapping::justReleased(const std::string& name) const
{
    auto* s = getAction(name);
    return s && s->justReleased;
}

float InputMapping::axisValue(const std::string& name) const
{
    auto* s = getAxis(name);
    return s ? s->value : 0.0f;
}

void InputMapping::axis2DValue(const std::string& name, float& x, float& y) const
{
    const InputAxisState* s = getAxis(name);
    x = s ? s->x : 0.0f;
    y = s ? s->y : 0.0f;
}

const std::vector<ActionBinding>* InputMapping::actionBindings(const std::string& name) const
{
    auto it = m_actions.find(name);
    return it != m_actions.end() ? &it->second.bindings : nullptr;
}

const std::vector<AxisBinding>* InputMapping::axisBindings(const std::string& name) const
{
    auto it = m_axes.find(name);
    return it != m_axes.end() ? &it->second.bindings : nullptr;
}

const std::vector<AxisBinding>* InputMapping::axisYBindings(const std::string& name) const
{
    auto it = m_axes.find(name);
    return it != m_axes.end() ? &it->second.yBindings : nullptr;
}

bool InputMapping::axisIs2D(const std::string& name) const
{
    auto it = m_axes.find(name);
    return it != m_axes.end() && it->second.is2D;
}

std::vector<std::string> InputMapping::actionNames() const
{
    std::vector<std::string> out;
    out.reserve(m_actions.size());
    for (const auto& [name, e] : m_actions) out.push_back(name);
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<std::string> InputMapping::axisNames() const
{
    std::vector<std::string> out;
    out.reserve(m_axes.size());
    for (const auto& [name, e] : m_axes) out.push_back(name);
    std::sort(out.begin(), out.end());
    return out;
}
