# Engine::Input — API inventory (Thema 360)

Input polling and routing for scripts: keyboard, mouse, gamepad, and project-defined input actions.
Header `<Engine/Input/<Submodule>.h>`, Lua/Python `horizon.input.<submodule>.<fn>`. All input rows are pure getters or host-gated execs.
Conventions used: bool getters are `isX`; the submodule carries the device name (no `mouse*`/`gamepad*` prefixes); one `isDown(<enum>)` per device; one survivor per concept, the three old C-ABI layers (`cabi:HeInputServices.*`, `cabi:he::input::*`) are removed and point at the registry survivor.
`HE::api::input::set*/push*/clear*` host hooks stay engine-internal in `HE::` and get no script path.

Duplicates resolved: `input.*` registry rows, `cpp:HE::api::input::*`, `cabi:HeInputServices.*` and `cabi:he::input::*` all describe the same functions; the registry id is the survivor.

## Keyboard

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.keyDown | keyDown(key:String) -> down:Bool, pure | Engine::Input::Keyboard::isDown | isDown(key: Key) -> bool | Key Down | rename | `isDown` (not `isKeyDown`): submodule says Keyboard. Key enum generated from the SDL scancode name table; old string names (exact SDL spelling, "Space", "Left Shift") map 1:1. Held state; one-shot presses belong to Actions. |
| cpp:HE::api::input::setKeysDown | setKeysDown(downKeyNames: const std::vector<std::string>&) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | App hook, no row. Not exposed to Lua/Python/HC. |
| cpp:HE::api::input::clear | clear() -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | App hook, no row. |
| cabi:HeInputServices.keyDown | keyDown(host, const char* name) -> bool | Engine::Input::Keyboard::isDown | isDown(key: Key) -> bool | Key Down | remove | C ABI removed; merge into Engine::Input::Keyboard::isDown. |
| cabi:he::input::available | available() -> bool | (none) | (none) | n/a | remove | C ABI "service present" probe; no meaning once the C ABI is gone. |
| cabi:he::input::keyDown | keyDown(name: const std::string&) -> bool | Engine::Input::Keyboard::isDown | isDown(key: Key) -> bool | Key Down | remove | C ABI wrapper; merge into Engine::Input::Keyboard::isDown. |

## Mouse

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.mouseButton | mouseButton(button:Int) -> down:Bool, pure | Engine::Input::Mouse::isDown | isDown(button: MouseButton) -> bool | Mouse Button | rename | Magic int (0 left, 1 right, 2 middle; impl accepts 0..31 as bitmask index) becomes MouseButton. Out-of-range int no longer possible. pushSdlSnapshot only fills bits 0..2 today, so X1/X2 read false until the snapshot fills bits 3/4. |
| input.mousePosition | mousePosition() -> position:Vec2, pure | Engine::Input::Mouse::position | position() -> Vec2 | Mouse Position | rename | Window pixels, origin top-left. |
| input.mouseDelta | mouseDelta() -> delta:Vec2, pure | Engine::Input::Mouse::delta | delta() -> Vec2 | Mouse Delta | rename | Pixel movement since last frame; the one to read for mouse look (position freezes while captured). |
| input.scrollDelta | scrollDelta() -> scroll:Float, pure | Engine::Input::Mouse::scrollDelta | scrollDelta() -> float | Scroll Delta | keep | Wheel turn this frame, positive away from the user. Kept as `scrollDelta` to pair with `delta`. Caveat: pushSdlSnapshot zeroes scroll every frame, so it is only non-zero if setMouse is called with it; verify the app actually feeds it. |
| cpp:HE::api::input::setMouse | setMouse(pos, delta, buttonMask, scroll) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | No row. |
| cpp:HE::api::input::pushSdlSnapshot | pushSdlSnapshot(dx=0, dy=0) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | No row. |
| cabi:HeInputServices.mouseButton | mouseButton(host, int index) -> bool | Engine::Input::Mouse::isDown | isDown(button: MouseButton) -> bool | Mouse Button | remove | C ABI removed; merge into Engine::Input::Mouse::isDown. |
| cabi:HeInputServices.mousePosition | mousePosition(host, float out[2]) -> void | Engine::Input::Mouse::position | position() -> Vec2 | Mouse Position | remove | C ABI removed; merge into Engine::Input::Mouse::position. |
| cabi:HeInputServices.mouseDelta | mouseDelta(host, float out[2]) -> void | Engine::Input::Mouse::delta | delta() -> Vec2 | Mouse Delta | remove | C ABI removed; merge into Engine::Input::Mouse::delta. |
| cabi:HeInputServices.scrollDelta | scrollDelta(host) -> float | Engine::Input::Mouse::scrollDelta | scrollDelta() -> float | Scroll Delta | remove | C ABI removed; merge into Engine::Input::Mouse::scrollDelta (C ABI had no better name: `scroll` dropped). |
| cabi:he::input::mouseButton | mouseButton(index: int) -> bool | Engine::Input::Mouse::isDown | isDown(button: MouseButton) -> bool | Mouse Button | remove | C ABI wrapper; merge into Engine::Input::Mouse::isDown. |
| cabi:he::input::mousePosition | mousePosition() -> Vec2 | Engine::Input::Mouse::position | position() -> Vec2 | Mouse Position | remove | C ABI wrapper; merge into Engine::Input::Mouse::position. |
| cabi:he::input::mouseDelta | mouseDelta() -> Vec2 | Engine::Input::Mouse::delta | delta() -> Vec2 | Mouse Delta | remove | C ABI wrapper; merge into Engine::Input::Mouse::delta. |
| cabi:he::input::scrollDelta | scrollDelta() -> float | Engine::Input::Mouse::scrollDelta | scrollDelta() -> float | Scroll Delta | remove | C ABI wrapper; merge into Engine::Input::Mouse::scrollDelta. |

## Gamepad

Single gamepad only (one snapshot). Axis values: sticks -1..1 with Y positive downward, triggers 0..1, deadzone already applied (see `Engine::Settings::Controls::stickDeadzone`, which moved to Settings).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.gamepadConnected | gamepadConnected() -> connected:Bool, pure | Engine::Input::Gamepad::isConnected | isConnected() -> bool | Gamepad Connected | rename | True while any pad is connected; check before showing button prompts. |
| input.gamepadButton | gamepadButton(button:String) -> down:Bool, pure | Engine::Input::Gamepad::isDown | isDown(button: GamepadButton) -> bool | Gamepad Button | rename | Same verb as Keyboard/Mouse. SDL names (a,b,x,y,leftshoulder,dpup...) become the layout-neutral GamepadButton (South/East/West/North...). Unknown name used to be silently false; impossible with the enum. |
| input.gamepadAxis | gamepadAxis(axis:String) -> value:Float, pure | Engine::Input::Gamepad::axis | axis(axis: GamepadAxis) -> float | Gamepad Axis | rename | SDL names (leftx, righttrigger...) become GamepadAxis. Deadzone applied (conflicting reader note said raw; the services header and docs say filtered). |
| input.rumble | rumble(low:Float, high:Float, duration:Float) -> ok:Bool, exec | Engine::Input::Gamepad::rumble | rumble(low: float, high: float, duration: float) -> bool | Rumble Gamepad | keep | low = heavy motor, high = light motor, 0..1; duration in seconds, <=0 runs until stopRumble; replaces a running effect; false without a pad or while host-gated (play mode only, stopped on pause). Names low/high kept (registry pins), not spelled out. |
| input.rumbleTriggers | rumbleTriggers(left:Float, right:Float, duration:Float) -> ok:Bool, exec | Engine::Input::Gamepad::rumbleTriggers | rumbleTriggers(left: float, right: float, duration: float) -> bool | Rumble Gamepad Triggers | keep | Only Xbox One/Series and DualSense; false elsewhere. Independent of main motors. |
| input.stopRumble | stopRumble() -> void, exec | Engine::Input::Gamepad::stopRumble | stopRumble() -> void | Stop Gamepad Rumble | keep | Stops motors and triggers on every pad; ungated. |
| input.setStickDeadzone | setStickDeadzone(deadzone:Float) -> void, exec | Engine::Settings::Controls::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Set Stick Deadzone | moved to Settings | 0..0.9 clamped, non-finite ignored, applied next frame, saved by `Engine::Settings::save()`. |
| input.stickDeadzone | stickDeadzone() -> deadzone:Float, pure | Engine::Settings::Controls::stickDeadzone | stickDeadzone() -> float | Get Stick Deadzone | moved to Settings | Player's value, else project default (0.15). |
| camera.setStickSensitivityScale | setStickSensitivityScale(scale:Float) -> void, exec | Engine::Settings::Controls::setStickLookSensitivity | setStickLookSensitivity(scale: float) -> void | Set Stick Look Sensitivity | moved to Settings | Moved out of Camera: it is a persisted player setting, not rig data. Multiplier on every rig's stick sensitivity, clamped 0.05..10, 1 = as designed. Persisted by the settings save. |
| camera.stickSensitivityScale | stickSensitivityScale() -> scale:Float, pure | Engine::Settings::Controls::stickLookSensitivity | stickLookSensitivity() -> float | Get Stick Look Sensitivity | moved to Settings | 1 when never chosen. |
| camera.setStickInvertY | setStickInvertY(invert:Bool) -> void, exec | Engine::Settings::Controls::setStickLookInvertY | setStickLookInvertY(invert: bool) -> void | Set Invert Stick Look | moved to Settings | Overrides every rig's own Invert Stick Y once set; saved by `Engine::Settings::save()`. Separate from any mouse invert-Y. |
| camera.stickInvertY | stickInvertY() -> invert:Bool, pure | Engine::Settings::Controls::isStickLookInvertY | isStickLookInvertY() -> bool | Get Invert Stick Look | moved to Settings | False until chosen; cannot tell unset from false. |
| cpp:HE::api::input::setGamepad | setGamepad(connected, axes, axisCount, buttons, buttonCount) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | No row. |
| cpp:HE::api::input::setRumbleSink | setRumbleSink(sink: RumbleSink) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | RumbleSink struct stays internal. |
| cpp:HE::api::input::setRumbleGate | setRumbleGate(allowed, gamePaused) -> void (app hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | Called every frame by the host. |
| cabi:HeInputServices.gamepadConnected | gamepadConnected(host) -> bool | Engine::Input::Gamepad::isConnected | isConnected() -> bool | Gamepad Connected | remove | C ABI removed; merge into Engine::Input::Gamepad::isConnected. |
| cabi:HeInputServices.gamepadButton | gamepadButton(host, const char* name) -> bool | Engine::Input::Gamepad::isDown | isDown(button: GamepadButton) -> bool | Gamepad Button | remove | C ABI removed; merge into Engine::Input::Gamepad::isDown. |
| cabi:HeInputServices.gamepadAxis | gamepadAxis(host, const char* name) -> float | Engine::Input::Gamepad::axis | axis(axis: GamepadAxis) -> float | Gamepad Axis | remove | C ABI removed; merge into Engine::Input::Gamepad::axis. |
| cabi:HeInputServices.rumble | rumble(host, low, high, duration) -> bool | Engine::Input::Gamepad::rumble | rumble(low: float, high: float, duration: float) -> bool | Rumble Gamepad | remove | C ABI removed; merge into Engine::Input::Gamepad::rumble. |
| cabi:HeInputServices.rumbleTriggers | rumbleTriggers(host, left, right, duration) -> bool | Engine::Input::Gamepad::rumbleTriggers | rumbleTriggers(left: float, right: float, duration: float) -> bool | Rumble Gamepad Triggers | remove | C ABI removed; merge into Engine::Input::Gamepad::rumbleTriggers. |
| cabi:HeInputServices.stopRumble | stopRumble(host) -> void | Engine::Input::Gamepad::stopRumble | stopRumble() -> void | Stop Gamepad Rumble | remove | C ABI removed; merge into Engine::Input::Gamepad::stopRumble. |
| cabi:HeInputServices.setStickDeadzone | setStickDeadzone(host, float) -> void | Engine::Settings::Controls::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Set Stick Deadzone | moved to Settings | C ABI removed; survivor is Engine::Settings::Controls::setStickDeadzone. |
| cabi:HeInputServices.stickDeadzone | stickDeadzone(host) -> float | Engine::Settings::Controls::stickDeadzone | stickDeadzone() -> float | Get Stick Deadzone | moved to Settings | C ABI removed; survivor is Engine::Settings::Controls::stickDeadzone. |
| cabi:he::input::gamepadConnected | gamepadConnected() -> bool | Engine::Input::Gamepad::isConnected | isConnected() -> bool | Gamepad Connected | remove | C ABI wrapper; merge into Engine::Input::Gamepad::isConnected. |
| cabi:he::input::gamepadButton | gamepadButton(name: const std::string&) -> bool | Engine::Input::Gamepad::isDown | isDown(button: GamepadButton) -> bool | Gamepad Button | remove | C ABI wrapper; merge into Engine::Input::Gamepad::isDown. |
| cabi:he::input::gamepadAxis | gamepadAxis(name: const std::string&) -> float | Engine::Input::Gamepad::axis | axis(axis: GamepadAxis) -> float | Gamepad Axis | remove | C ABI wrapper; merge into Engine::Input::Gamepad::axis. |
| cabi:he::input::rumble | rumble(low, high, duration) -> bool | Engine::Input::Gamepad::rumble | rumble(low: float, high: float, duration: float) -> bool | Rumble Gamepad | remove | C ABI wrapper; merge into Engine::Input::Gamepad::rumble. |
| cabi:he::input::rumbleTriggers | rumbleTriggers(left, right, duration) -> bool | Engine::Input::Gamepad::rumbleTriggers | rumbleTriggers(left: float, right: float, duration: float) -> bool | Rumble Gamepad Triggers | remove | C ABI wrapper; merge into Engine::Input::Gamepad::rumbleTriggers. |
| cabi:he::input::stopRumble | stopRumble() -> void | Engine::Input::Gamepad::stopRumble | stopRumble() -> void | Stop Gamepad Rumble | remove | C ABI wrapper; merge into Engine::Input::Gamepad::stopRumble. |
| cabi:he::input::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Engine::Settings::Controls::setStickDeadzone | setStickDeadzone(deadzone: float) -> void | Set Stick Deadzone | moved to Settings | C ABI wrapper removed; survivor is Engine::Settings::Controls::setStickDeadzone. |
| cabi:he::input::stickDeadzone | stickDeadzone() -> float | Engine::Settings::Controls::stickDeadzone | stickDeadzone() -> float | Get Stick Deadzone | moved to Settings | C ABI wrapper removed; survivor is Engine::Settings::Controls::stickDeadzone. |

## Actions

Actions are addressed by InputAction asset name ("Jump"). Unknown action reads false/0/(0,0); reads are silenced (false/0) while the game is paused or UI has input. The snapshot is pushed after text-script onUpdate, so onUpdate polls see the previous frame.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.actionDown | actionDown(action:String) -> down:Bool, pure | Engine::Input::Actions::isDown | isDown(action: String) -> bool | Input Action Down | rename | Same verb as the device submodules. Polling twin of the Input.<Action>.Pressed event. |
| input.actionPressed | actionPressed(action:String) -> pressed:Bool, pure | Engine::Input::Actions::wasPressed | wasPressed(action: String) -> bool | Input Action Pressed | rename | True for one frame, same moment as the Pressed event. `was` marks the edge (isPressed would read as "held"); see open questions. |
| input.actionReleased | actionReleased(action:String) -> released:Bool, pure | Engine::Input::Actions::wasReleased | wasReleased(action: String) -> bool | Input Action Released | rename | One-frame edge, same moment as the Released event. |
| input.actionAxis | actionAxis(action:String) -> value:Float, pure | Engine::Input::Actions::axis | axis(action: String) -> float | Input Action Axis | rename | 1D, -1..1 for keys/sticks, displacement for mouse. |
| input.actionAxis2D | actionAxis2D(action:String) -> value:Vec2, pure | Engine::Input::Actions::axis2D | axis2D(action: String) -> Vec2 | Input Action Axis 2D | rename | Vec2 value. |
| input.rebindBegin | rebindBegin(action:String, device:String) -> ok:Bool, exec | Engine::Input::Actions::beginRebind | beginRebind(action: String, device: InputDevice) -> bool | Rebind Input Action | rename | Verb first, groups beginRebind/cancelRebind/isRebinding. device "keyboard"|"gamepad" becomes InputDevice (keyboard covers keys and mouse buttons). Replaces only that device half of the action's bindings. Escape / pad Start cancels. Button actions only; false for axis actions, unknown action, or outside a running game. Gameplay actions and menu nav stay silent while listening. |
| input.rebindCancel | rebindCancel() -> void, exec | Engine::Input::Actions::cancelRebind | cancelRebind() -> void | Cancel Rebind | rename | Stops a pending capture without change. |
| input.isRebinding | isRebinding() -> rebinding:Bool, pure | Engine::Input::Actions::isRebinding | isRebinding() -> bool | Is Rebinding | keep | True from beginRebind until the chosen button is released or cancelled; poll to refresh labels. |
| input.rebindConflict | rebindConflict() -> actions:String, pure | Engine::Input::Actions::rebindConflicts | rebindConflicts() -> List<String> | Rebind Conflict | rename | Comma-separated string becomes a list of action names (empty = none); the binding is made anyway. Plural name matches the list. |
| input.bindingName | bindingName(action:String, device:String) -> name:String, pure | Engine::Input::Actions::bindingName | bindingName(action: String, device: InputDevice) -> String | Input Binding Name | keep | Readable label ("Space", "A (South)", "Left Mouse Button"); several joined with " / "; empty if unbound. Keys follow the player's keyboard layout. |
| input.resetBindings | resetBindings() -> void, exec | Engine::Input::Actions::resetBindings | resetBindings() -> void | Reset Input Bindings | keep | Back to the project's mapping contexts; needs saveBindings to persist. |
| input.saveBindings | saveBindings() -> ok:Bool, exec | Engine::Input::Actions::saveBindings | saveBindings() -> bool | Save Input Bindings | keep | Writes player bindings to prefs (key input.overrides.0). Unsaved rebinds last until the game ends. |
| cpp:HE::api::input::setBindingService | setBindingService(service: BindingService) -> void (host hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | Set once per session by PlayerHost; BindingService struct stays internal. With no service every call is no-op/false/empty. |
| cpp:HE::api::input::setActions | setActions(states: std::vector<ActionState>) -> void (PlayerHost hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | ActionState{name, down, pressed, released, x, y} stays internal. |
| cpp:HE::api::input::clearActions | clearActions() -> void (host hook) | (none) | stays in HE:: (internal) | n/a | keep (internal) | No row. |
| cabi:HeInputServices.rebindBegin | rebindBegin(host, action, device) -> bool | Engine::Input::Actions::beginRebind | beginRebind(action: String, device: InputDevice) -> bool | Rebind Input Action | remove | C ABI removed; merge into Engine::Input::Actions::beginRebind. |
| cabi:HeInputServices.rebindCancel | rebindCancel(host) -> void | Engine::Input::Actions::cancelRebind | cancelRebind() -> void | Cancel Rebind | remove | C ABI removed; merge into Engine::Input::Actions::cancelRebind. |
| cabi:HeInputServices.isRebinding | isRebinding(host) -> bool | Engine::Input::Actions::isRebinding | isRebinding() -> bool | Is Rebinding | remove | C ABI removed; merge into Engine::Input::Actions::isRebinding. |
| cabi:HeInputServices.rebindConflict | rebindConflict(host, buf, cap) -> int (two-call) | Engine::Input::Actions::rebindConflicts | rebindConflicts() -> List<String> | Rebind Conflict | remove | C ABI removed (two-call buffer artefact gone); merge into Engine::Input::Actions::rebindConflicts. |
| cabi:HeInputServices.bindingName | bindingName(host, action, device, buf, cap) -> int | Engine::Input::Actions::bindingName | bindingName(action: String, device: InputDevice) -> String | Input Binding Name | remove | C ABI removed; merge into Engine::Input::Actions::bindingName. |
| cabi:HeInputServices.resetBindings | resetBindings(host) -> void | Engine::Input::Actions::resetBindings | resetBindings() -> void | Reset Input Bindings | remove | C ABI removed; merge into Engine::Input::Actions::resetBindings. |
| cabi:HeInputServices.saveBindings | saveBindings(host) -> bool | Engine::Input::Actions::saveBindings | saveBindings() -> bool | Save Input Bindings | remove | C ABI removed; merge into Engine::Input::Actions::saveBindings. |
| cabi:he::input::rebindBegin | rebindBegin(action, device: const std::string&) -> bool | Engine::Input::Actions::beginRebind | beginRebind(action: String, device: InputDevice) -> bool | Rebind Input Action | remove | C ABI wrapper; merge into Engine::Input::Actions::beginRebind. |
| cabi:he::input::rebindCancel | rebindCancel() -> void | Engine::Input::Actions::cancelRebind | cancelRebind() -> void | Cancel Rebind | remove | C ABI wrapper; merge into Engine::Input::Actions::cancelRebind. |
| cabi:he::input::isRebinding | isRebinding() -> bool | Engine::Input::Actions::isRebinding | isRebinding() -> bool | Is Rebinding | remove | C ABI wrapper; merge into Engine::Input::Actions::isRebinding. |
| cabi:he::input::rebindConflict | rebindConflict() -> std::string (comma-separated) | Engine::Input::Actions::rebindConflicts | rebindConflicts() -> List<String> | Rebind Conflict | remove | C ABI wrapper; merge into Engine::Input::Actions::rebindConflicts. |
| cabi:he::input::bindingName | bindingName(action, device) -> std::string | Engine::Input::Actions::bindingName | bindingName(action: String, device: InputDevice) -> String | Input Binding Name | remove | C ABI wrapper; merge into Engine::Input::Actions::bindingName. |
| cabi:he::input::resetBindings | resetBindings() -> void | Engine::Input::Actions::resetBindings | resetBindings() -> void | Reset Input Bindings | remove | C ABI wrapper; merge into Engine::Input::Actions::resetBindings. |
| cabi:he::input::saveBindings | saveBindings() -> bool | Engine::Input::Actions::saveBindings | saveBindings() -> bool | Save Input Bindings | remove | C ABI wrapper; merge into Engine::Input::Actions::saveBindings. |

## Routing

NEW-SUBMODULE: Input::Routing. How input is routed between game and UI fits none of Keyboard/Mouse/Gamepad/Actions (proposals called it Mode, Routing, or Actions; Routing chosen so the call reads `Engine::Input::Routing::setMode(InputMode::UIOnly)`). Cursor visibility is deliberately not part of the mode. Fallback if the owner refuses a new submodule: Input::Actions (see open questions).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| input.setModeGameOnly | setModeGameOnly() -> void, exec | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode (was Set Input Mode: Game Only) | merge | merge into Engine::Input::Routing::setMode(InputMode::GameOnly). Cursor captured and hidden, mouse look, UI not clickable. |
| input.setModeGameAndUI | setModeGameAndUI() -> void, exec | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode (was Set Input Mode: Game and UI) | merge | merge into Engine::Input::Routing::setMode(InputMode::GameAndUI). Default; cursor visible, UI clickable, game still reads keys. |
| input.setModeUIOnly | setModeUIOnly() -> void, exec | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode (was Set Input Mode: UI Only) | merge | merge into Engine::Input::Routing::setMode(InputMode::UIOnly). Game sees nothing (pause menu); actions flagged "run while paused" still fire. The three-row split existed only for HC palette naming; one node with an enum pin replaces it. |
| input.mode | mode() -> mode:String, pure (cppCall modeName) | Engine::Input::Routing::mode | mode() -> InputMode | Input Mode | rename | Survivor getter. Returns the enum instead of "GameOnly"/"GameAndUI"/"UIOnly". |
| cpp:HE::api::input::setMode | setMode(m: Mode) -> void; mode() -> Mode (EngineApi.cpp:5881 view, C++ only) | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | merge | Duplicate listing of the header entry below; merge into Engine::Input::Routing::setMode. |
| cpp:HE::api::input::setMode | setMode(m: Mode) -> void (exec, C++ only; Mode : uint8_t {GameOnly=0, GameAndUI=1, UIOnly=2}), EngineApi.h:3046 view | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | rename | Survivor setter. Enum Mode renamed InputMode to avoid clashes. |
| cpp:HE::api::input::mode | mode() -> Mode (pure, C++ only) | Engine::Input::Routing::mode | mode() -> InputMode | Input Mode | merge | merge into Engine::Input::Routing::mode (this and input.mode become one function). |
| cpp:HE::api::input::modeName | modeName() -> std::string (pure) | Engine::Input::Routing::mode | mode() -> InputMode | Input Mode | merge | merge into Engine::Input::Routing::mode; the string wrapper is removed, enum-to-string comes from the enum registry. |
| cabi:HeInputServices.setMode | setMode(host, int m) -> void (range-checked 0..2) | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | remove | C ABI removed; merge into Engine::Input::Routing::setMode (int cast and range check disappear). |
| cabi:HeInputServices.mode | mode(host) -> int | Engine::Input::Routing::mode | mode() -> InputMode | Input Mode | remove | C ABI removed; merge into Engine::Input::Routing::mode. |
| cabi:he::input::Mode | enum class Mode : int {GameOnly=0, GameAndUI=1, UIOnly=2} | Engine::Input::InputMode | enum class InputMode { GameOnly, GameAndUI, UIOnly } | Input Mode (enum) | rename | Enum moves to the Engine namespace under the new name; values and their order (0,1,2) are kept. |
| cabi:he::input::mode | mode() -> Mode | Engine::Input::Routing::mode | mode() -> InputMode | Input Mode | remove | C ABI wrapper; merge into Engine::Input::Routing::mode. Default GameAndUI. |
| cabi:he::input::setModeGameOnly | setModeGameOnly() -> void | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | remove | C ABI wrapper; merge into Engine::Input::Routing::setMode(InputMode::GameOnly). |
| cabi:he::input::setModeGameAndUI | setModeGameAndUI() -> void | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | remove | C ABI wrapper; merge into Engine::Input::Routing::setMode(InputMode::GameAndUI). |
| cabi:he::input::setModeUIOnly | setModeUIOnly() -> void | Engine::Input::Routing::setMode | setMode(mode: InputMode) -> void | Set Input Mode | remove | C ABI wrapper; merge into Engine::Input::Routing::setMode(InputMode::UIOnly). |

## New enums

- Key: one value per SDL scancode name the app's key table accepts (generated from that table, not hand-written). Core values: A..Z, Num0..Num9, F1..F24, Space, Enter, Escape, Tab, Backspace, LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt, Up, Down, Left, Right, plus the remaining SDL scancodes. The old string names were exact SDL spellings ("Left Shift").
- MouseButton: Left, Right, Middle, X1, X2 (old ints 0, 1, 2 keep their meaning; X1/X2 = 3, 4, not yet fed by the snapshot).
- GamepadButton: South, East, West, North, Back, Guide, Start, LeftStick, RightStick, LeftShoulder, RightShoulder, DPadUp, DPadDown, DPadLeft, DPadRight, Misc1, RightPaddle1, LeftPaddle1, RightPaddle2, LeftPaddle2, Touchpad (maps to SDL_GAMEPAD_BUTTON_*; old a/b/x/y = South/East/West/North; exact SDL3 list to verify).
- GamepadAxis: LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger.
- InputDevice: Keyboard (keys and mouse buttons), Gamepad.
- InputMode: GameOnly (0), GameAndUI (1, default), UIOnly (2).

## Moved to other modules

- To `Engine::Settings::Controls` (owner decision R1, the persisted player choice; rows stay above with Action "moved to Settings"): stickDeadzone, setStickDeadzone, stickLookSensitivity, setStickLookSensitivity, isStickLookInvertY, setStickLookInvertY (including the `cabi:` twins of the deadzone pair). Loading is automatic at start; saving is `Engine::Settings::save()`, reset is `Engine::Settings::reset()`. `Gamepad::axis` keeps applying the deadzone.
- The four `camera.*` stick rows left Rendering::Camera (the Camera inventory should list them as moved to Settings).
- Internal-only host hooks (`cpp:HE::api::input::set*`, `clear*`, `pushSdlSnapshot`) stay in `HE::`.

## Events (replacing polling)

No `poll*`/drain-once function exists in Input. The `wasPressed`/`wasReleased`/`isRebinding` getters are plain state reads, not drains, and the Pressed/Released events already exist (`Input.<Action>.Pressed`). Nothing in this file is "replaced by event".

## Handles (member functions)

No function in this file takes a handle (Entity, Widget, Sound, Joint, Zone, ...) as its first parameter: Input is global per player, so there are no member forms to add.

## Open questions for the owner

1. Routing placement: new submodule Input::Routing (chosen), or fold setMode/mode into Input::Actions, or put it in UI::Cursor? Changing it only changes the path. **Recommendation:** keep Input::Routing; the path is the only thing that changes if you disagree.
2. Should `saveBindings`/`resetBindings` stay in Input::Actions, or fold into `Engine::Settings::save()`/`reset()`, which now cover the stick settings too? **Recommendation:** keep them in Actions for now, since bindings go to a different prefs key (`input.overrides.0`) and a rebind screen often saves bindings alone; revisit if Settings::save should be the single "Apply" button.
3. Action parameters are plain `String` today (InputAction asset stem). Make them `Asset<InputAction>` to match the typed-parameter rule? This breaks string-literal call sites. **Recommendation:** keep `String` in Lua/Python/C++ and use a typed asset dropdown only in HorizonCode.
4. `wasPressed`/`wasReleased` break the strict is/has getter rule; alternatives `isPressed`/`isReleased` read as "held". **Recommendation:** keep `wasPressed`/`wasReleased`.
5. Only one gamepad is addressable. Should Gamepad become a handle with a player index (`Engine::Input::Gamepad::at(i)`) now, or later? **Recommendation:** later; the free functions stay valid as "pad 0" when a handle is added.
6. Mouse X1/X2 and scrollDelta: pushSdlSnapshot never fills bits 3/4 and zeroes scroll each frame. Fix the host feed before exposing, or ship the enum values as-is? **Recommendation:** fix the feed first, it is a few lines in the host.
7. Should Mouse look sensitivity / invert-Y exist (`Settings::Controls::setMouseLookSensitivity`, parallel to the stick rows)? None exists today. **Recommendation:** yes, add them to Settings::Controls later, not in this rework.
8. Key and GamepadButton enum value lists must be generated and verified against the SDL3 tables; names above are best-effort. **Recommendation:** generate them from the tables at build time.
