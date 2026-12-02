#pragma once
#include "Types/Defines.h"
#include "Application/Input.h"   // MouseFrame — tick() takes the frame's movement
#include <SDL3/SDL.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>

class Input;

// One key, gamepad button OR mouse button that triggers a named action. A
// binding row usually sets one of the three; any that are set trigger. Each
// new device is appended (not a tagged union) so `{ SDL_SCANCODE_SPACE }`
// keeps compiling and meaning what it meant.
//
// The mouse button is checked against the MouseFrame HANDED TO tick(), not
// against Input — so it obeys the same ownership gate as mouse movement: the
// editor passes a blank frame outside play capture, and a click on editor UI
// can never fire a game action.
struct ActionBinding
{
    SDL_Scancode      key           = SDL_SCANCODE_UNKNOWN;
    SDL_GamepadButton gamepadButton = SDL_GAMEPAD_BUTTON_INVALID;
    int               mouseButton   = -1;   // MouseButton index, -1 = none
};

// Where an axis binding takes its value from. Named so it extends — and the
// gamepad sources promised here since day one now exist.
enum class AxisSource
{
    Key,        // the key/button PAIR below — the original and still the default
    MouseX,     // this frame's mouse movement, horizontal
    MouseY,     // …and vertical
    MouseWheel, // this frame's wheel movement
    // Deadzone-filtered stick/trigger values (Input::gamepadAxisFiltered).
    // These are HELD STATES like keys — clamped with them, dt-scaled by the
    // consumer — not displacements. SDL sign convention: stick Y is positive
    // DOWNWARD; bind with a negative scale for up-positive axes.
    GamepadLeftX,
    GamepadLeftY,
    GamepadRightX,
    GamepadRightY,
    GamepadLeftTrigger,  // 0..1
    GamepadRightTrigger, // 0..1
    MouseWheelX,         // this frame's sideways wheel (tilt, trackpad)
};

// True for the sources that report a DISPLACEMENT rather than a held state.
// The difference decides two things: such a source is not clamped (see tick),
// and game code must not multiply it by delta time — it is already "how far",
// not "how fast". Sticks and triggers are on the HELD side of this line: a
// deflected stick is a held key with intensity, so it clamps and dt-scales
// exactly like one.
inline bool axisSourceIsDelta(AxisSource s)
{
    return s == AxisSource::MouseX || s == AxisSource::MouseY || s == AxisSource::MouseWheel ||
           s == AxisSource::MouseWheelX;
}

// One contribution to a named axis: a pair of keys/buttons producing
// +scale / -scale, or a mouse/gamepad source scaled by the same factor.
struct AxisBinding
{
    SDL_Scancode positiveKey = SDL_SCANCODE_UNKNOWN;
    SDL_Scancode negativeKey = SDL_SCANCODE_UNKNOWN;
    float        scale       = 1.0f;
    // Last on purpose: `{ SDL_SCANCODE_D, SDL_SCANCODE_A }` is how a key pair
    // was written before there was anything else to bind, and appending keeps
    // every one of those spellings valid AND meaning what it meant.
    AxisSource   source      = AxisSource::Key;
    // Button-as-axis (D-pad movement): evaluated with the Key source alongside
    // the keys, appended after `source` under the same backward-compat rule.
    SDL_GamepadButton positiveButton = SDL_GAMEPAD_BUTTON_INVALID;
    SDL_GamepadButton negativeButton = SDL_GAMEPAD_BUTTON_INVALID;
};

// MouseFrame comes from Input (the device stream). It is PASSED IN to tick()
// rather than read off the Input reference this class already has, because who
// is allowed to act on the mouse differs by caller: a running game always may,
// the editor only while play mode holds it. Handing it in makes that an explicit
// decision at each call site instead of a rule to remember.

// Per-frame state of a named action.
struct InputActionState
{
    bool isPressed    = false; // held this frame
    bool justPressed  = false; // went down this frame
    bool justReleased = false; // went up this frame
};

// Per-frame value of a named axis.
struct InputAxisState
{
    // Key contributions summed and clamped to [-1, 1], PLUS every delta source
    // unclamped. Clamping the total would cap a fast mouse flick at one pixel's
    // worth of turn; clamping only the keys keeps a held key at full deflection
    // where a second binding cannot push it past 1.
    float value = 0.0f;
    // The same for a TWO-dimensional axis (Axis2D): x and y, each built by the
    // rule above. A 1D axis leaves this at zero and a 2D one leaves `value` at
    // zero — which one is meant is the action's declared type, not a guess.
    float x = 0.0f, y = 0.0f;
};

// Maps logical action/axis names to one or more key bindings and maintains
// per-frame state. Call tick() once per frame after Input::ProcessEvent.
class HE_API InputMapping
{
public:
    void mapAction(std::string name, std::vector<ActionBinding> bindings);
    void mapAxis  (std::string name, std::vector<AxisBinding>   bindings);
    // A TWO-dimensional axis: one binding list per component. Kept apart from
    // mapAxis rather than folded into it because an action is 1D or 2D by
    // declaration, and a reader asking axisValue() of a 2D axis (or axis2D() of
    // a 1D one) has made a mistake worth seeing as a zero rather than a guess.
    void mapAxis2D(std::string name, std::vector<AxisBinding> xBindings,
                   std::vector<AxisBinding> yBindings);

    // The map* calls above REPLACE whatever a name had — the right thing for a
    // player's override of one action. The add* twins APPEND instead, which is
    // how several mapping contexts combine into one session: a binding the
    // name already has is skipped, not added twice (a second identical MouseX
    // row would double the look speed, since delta sources are not clamped).
    //
    // Shape: an axis is 1D or 2D. addAxis2D onto a 2D name appends per
    // component, so one context may supply X and another Y. Adding the OTHER
    // shape to a name is a contradiction between assets; the one added last
    // wins and the earlier bindings are dropped — the caller's order decides,
    // which is why PlayerHost applies the contexts sorted by path.
    void addAction(const std::string& name, const std::vector<ActionBinding>& bindings);
    void addAxis  (const std::string& name, const std::vector<AxisBinding>&   bindings);
    void addAxis2D(const std::string& name, const std::vector<AxisBinding>& xBindings,
                   const std::vector<AxisBinding>& yBindings);

    // Clear all mappings.
    void clear();

    // Update all action and axis states for this frame. `mouse` is what the
    // mouse did since the last tick; pass {} where there is no mouse to give
    // (a headless test, or an editor frame that is not playing).
    // `devices` is whose hands this mapping reads (Input.h): by default the
    // keyboard, the mouse and the merged pad; for one of several local players
    // one pad slot, with or without the desk.
    void tick(const Input& input, const MouseFrame& mouse = {}, InputDevices devices = {});

    // Returns nullptr if the action was never mapped.
    const InputActionState* getAction(const std::string& name) const;
    const InputAxisState*   getAxis  (const std::string& name) const;

    // Check without null-guard (returns default-constructed state for unknown names).
    bool isPressed   (const std::string& name) const;
    bool justPressed (const std::string& name) const;
    bool justReleased(const std::string& name) const;
    float axisValue  (const std::string& name) const;
    // The two components of a 2D axis (0,0 for an unknown or 1D one).
    void  axis2DValue(const std::string& name, float& x, float& y) const;

    size_t actionCount() const { return m_actions.size(); }
    size_t axisCount()   const { return m_axes.size(); }

    // The bindings behind a name, in the order they were added (nullptr for a
    // name never mapped). For a binding UI and for tests that need to see what
    // a merge produced, not only what it does on one frame. axisBindings()
    // answers a 1D axis's list or a 2D axis's X; axisYBindings() a 2D axis's Y
    // (empty for a 1D one). axisIs2D() is false for an unknown name.
    const std::vector<ActionBinding>* actionBindings(const std::string& name) const;
    const std::vector<AxisBinding>*   axisBindings  (const std::string& name) const;
    const std::vector<AxisBinding>*   axisYBindings (const std::string& name) const;
    bool                              axisIs2D      (const std::string& name) const;

    // Every mapped action / axis name, sorted — for a search across all of
    // them (a rebind asking "who else uses this key?") that must answer the
    // same on every machine, which the hash maps below would not.
    std::vector<std::string> actionNames() const;
    std::vector<std::string> axisNames() const;

private:
    struct ActionEntry { std::vector<ActionBinding> bindings; InputActionState state; };
    struct AxisEntry
    {
        std::vector<AxisBinding> bindings;    // the 1D axis, or a 2D axis's X
        std::vector<AxisBinding> yBindings;   // a 2D axis's Y (empty = 1D)
        bool                     is2D = false;
        InputAxisState           state;
    };

    std::unordered_map<std::string, ActionEntry> m_actions;
    std::unordered_map<std::string, AxisEntry>   m_axes;
};
