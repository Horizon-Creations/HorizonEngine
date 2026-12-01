# Engine::Core — API inventory (Thema 360)

Core holds the language-level utilities every game uses: Log, Time, Timer, Math, Random, String, Json, DateTime, Debug (debug draw). C++ `Engine::Core::<Submodule>::fn`, header `<Engine/Core/<Submodule>.h>`, Lua/Python `horizon.core.<submodule>.fn`. All names lowerCamelCase, getters are plain nouns or is/has, no compatibility aliases, `HE::api` is gone (`HE::` stays internal).

Conventions applied in this module: units are seconds (float) unless noted; angles in `Math` trig are radians, engine rotations stay degrees; `Ctx&` disappears from all signatures; the numeric `Timer` int handle becomes an object handle; pure JSON "setters" that return a new document are named `withX` (they do not mutate), the getters keep the type name (`string`, `number`, `boolean`); host-only plumbing (clock advance, timer pump, settings install, debug collect) is not part of `Engine::` and stays in `HE::`.

## Log

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| log | log(message: String) -> void (exec, Debug) | Engine::Core::Log::info | info(message: String) -> void | Log | rename | Survivor of all `log` rows. Writes to the editor Console and HorizonEngine.log. Level family `warning`/`error` proposed, see open questions. |
| lua:log | horizon.log(message: string) -> void [ScriptApi::log] | Engine::Core::Log::info | info(message: String) -> void | - | merge | merge into Engine::Core::Log::info (Lua twin, flat only today; becomes `horizon.core.log.info`). |
| lua:log | horizon.log(message: string) -> void (ScriptApi::log; exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge | merge into Engine::Core::Log::info (second inventory of the same Lua binding). |
| python:log | log(message: str) -> None (ScriptApi::log; exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge | merge into Engine::Core::Log::info (Python twin). |
| python:log | log(message: str) -> None (PyArg "s", ScriptApi::log); exec | Engine::Core::Log::info | info(message: String) -> void | - | merge | merge into Engine::Core::Log::info (second inventory of the same Python binding). |
| cpp:ScriptApi::log | log(const char* message) -> void (exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge | merge into Engine::Core::Log::info. Shared exit via HE_LOG_INFO(Script, ...); helper stays HE-internal. |

## Time

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| time.deltaTime | deltaTime() -> Float, pure | Engine::Core::Time::deltaTime | deltaTime() -> float | Delta Time | keep | Scaled; 0 while paused/hit-stopped. |
| time.elapsed | elapsed() -> Float, pure | Engine::Core::Time::elapsed | elapsed() -> float | Elapsed Time | keep | Scaled seconds since start. Float loses precision at long uptimes (open question). |
| time.frameCount | frameCount() -> Int, pure | Engine::Core::Time::frameCount | frameCount() -> int | Frame Count | keep | |
| time.setTimeScale | setTimeScale(scale: Float) -> void, exec | Engine::Core::Time::setTimeScale | setTimeScale(scale: float) -> void | Set Time Scale | keep | Clamped to [0, 5]. Stores the requested scale; pause/hit-stop override without erasing it. |
| time.timeScale | timeScale() -> Float, pure | Engine::Core::Time::timeScale | timeScale() -> float | Get Time Scale | keep | Requested scale; `effectiveScale()` is the applied one. |
| time.unscaledDeltaTime | unscaledDeltaTime() -> Float, pure | Engine::Core::Time::unscaledDeltaTime | unscaledDeltaTime() -> float | Unscaled Delta Time | keep | |
| time.unscaledElapsed | unscaledElapsed() -> Float, pure | Engine::Core::Time::unscaledElapsed | unscaledElapsed() -> float | Unscaled Elapsed Time | keep | |
| time.pause | pause() -> void, exec | Engine::Core::Time::pause | pause() -> void | Pause Game | keep | Survivor. Script reason only; PauseReason is not exposed so a script cannot lift the FocusLost pause. |
| time.resume | resume() -> void, exec | Engine::Core::Time::resume | resume() -> void | Resume Game | keep | Survivor. Lifts only the Script reason. |
| time.isPaused | isPaused() -> Bool, pure | Engine::Core::Time::isPaused | isPaused() -> bool | Is Paused | keep | Any pause reason set; false during hit-stop. Also decides whether input is heard. |
| time.hitStop | hitStop(seconds: Float) -> void, exec | Engine::Core::Time::hitStop | hitStop(seconds: float) -> void | Hit Stop | keep | Real-time window; re-trigger keeps the longer remaining one; seconds <= 0 is a no-op. |
| time.isFrozen | isFrozen() -> Bool, pure | Engine::Core::Time::isFrozen | isFrozen() -> bool | Is Frozen | keep | Paused or hit-stopped. |
| time.effectiveScale | effectiveScale() -> Float, pure | Engine::Core::Time::effectiveScale | effectiveScale() -> float | Effective Time Scale | keep | 0 during pause/hit-stop, else the authored scale. |
| cpp:HE::api::time::pause(PauseReason) | pause(reason: PauseReason = Script) -> void | Engine::Core::Time::pause | pause() -> void | - | merge | merge into Engine::Core::Time::pause. The reason overload stays HE-internal (`HE::Time::pause(PauseReason)`) for the window/menu/debug pauses. |
| cpp:HE::api::time::resume(PauseReason) | resume(reason: PauseReason = Script) -> void | Engine::Core::Time::resume | resume() -> void | - | merge | merge into Engine::Core::Time::resume. Reason overload HE-internal. |
| cpp:HE::api::time::advance | advance(dtSeconds: float) -> void | (none) | internal HE:: | - | remove | App hook, once per frame with raw dt. Not public. |
| cpp:HE::api::time::reset | reset() -> void | (none) | internal HE:: | - | remove | App hook at play start. Not public. |
| cpp:HE::api::time::resetControls | resetControls() -> void | (none) | internal HE:: | - | remove | Scene-swap hook; keeps FocusLost pause. Not public. |

## Timer

`after`/`every` return a `Timer::Handle` object (C++ `Engine::Core::Timer::Handle`); 0 / refusal becomes an invalid handle (`isValid()`-style check is open question). Timers are process-global, max 64, min interval 0.001 s, repeating timers do not catch up after a stall.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| timer.after | after(seconds: Float) -> Int handle, exec | Engine::Core::Timer::after | after(seconds: float) -> Handle | Timer After | rename | Return type int -> Handle. Fires the OnTimer event carrying the handle. |
| timer.every | every(seconds: Float) -> Int handle, exec | Engine::Core::Timer::every | every(seconds: float) -> Handle | Timer Every | rename | Same handle shape. |
| timer.cancel | cancel(handle: Int) -> Bool, exec | Engine::Core::Timer::Handle::cancel | cancel() -> bool | Cancel Timer | rename | Method on Handle; also purges a queued fired event. |
| timer.active | active(handle: Int) -> Bool, pure | Engine::Core::Timer::Handle::isActive | isActive() -> bool | Timer Is Running | rename | is-prefix for bool getter. |
| timer.cancelAll | cancelAll() -> void, exec | Engine::Core::Timer::cancelAll | cancelAll() -> void | Cancel All Timers | keep | |
| cpp:HE::api::timer::nextDueSeconds | nextDueSeconds() -> double (host-only) | (none) | internal HE:: | - | remove | Idle-wait shortening for GameApplication; not public. Row 1 of 2 (EngineApi.cpp inventory). |
| cpp:HE::api::timer::nextDueSeconds | nextDueSeconds() -> double (host-only, EngineApi.h) | (none) | internal HE:: | - | remove | Duplicate of the row above (EngineApi.h inventory). Not public. |
| cpp:HE::api::timer::poll | poll(dtSeconds: double) -> void | (none) | internal HE:: | - | remove | Host frame pump. Not public. |
| cpp:HE::api::timer::takeFired | takeFired(handle: int&) -> bool | Engine::Scripting::Events::onTimer | onTimer(element: int, timer: Timer::Handle) -> void | On Timer | replaced by event | Drain-once poll; scripts get the existing onTimer event instead. The drain itself stays HE-internal. |

## Math

Pure, deterministic. Trig takes radians; engine rotations are degrees (use `radians`/`degrees`). Vec2/Vec3 families collapse into overload sets.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| math.sin | sin(x: Float) -> Float | Engine::Core::Math::sin | sin(x: float) -> float | Sine | keep | Radians. |
| math.cos | cos(x: Float) -> Float | Engine::Core::Math::cos | cos(x: float) -> float | Cosine | keep | |
| math.tan | tan(x: Float) -> Float | Engine::Core::Math::tan | tan(x: float) -> float | Tangent | keep | |
| math.sqrt | sqrt(x: Float) -> Float | Engine::Core::Math::sqrt | sqrt(x: float) -> float | Square Root | keep | Negative gives NaN. |
| math.abs | abs(x: Float) -> Float | Engine::Core::Math::abs | abs(x: float) -> float | Absolute | keep | |
| math.floor | floor(x: Float) -> Float | Engine::Core::Math::floor | floor(x: float) -> float | Floor | keep | |
| math.ceil | ceil(x: Float) -> Float | Engine::Core::Math::ceil | ceil(x: float) -> float | Ceil | keep | |
| math.round | round(x: Float) -> Float | Engine::Core::Math::round | round(x: float) -> float | Round | keep | Halves away from zero. |
| math.sign | sign(x: Float) -> Float | Engine::Core::Math::sign | sign(x: float) -> float | Sign | keep | -1/0/1. |
| math.radians | radians(x: Float) -> Float | Engine::Core::Math::radians | radians(degrees: float) -> float | Degrees to Radians | keep | Param renamed for clarity. |
| math.degrees | degrees(x: Float) -> Float | Engine::Core::Math::degrees | degrees(radians: float) -> float | Radians to Degrees | keep | Param renamed. |
| math.pow | pow(base: Float, exp: Float) -> Float | Engine::Core::Math::pow | pow(base: float, exp: float) -> float | Power | keep | |
| math.mod | mod(a: Float, b: Float) -> Float | Engine::Core::Math::mod | mod(a: float, b: float) -> float | Modulo | keep | Sign of a; b == 0 logs an error, returns 0. |
| math.bitAnd | bitAnd(a: Int, b: Int) -> Int | Engine::Core::Math::bitAnd | bitAnd(a: int, b: int) -> int | Bitwise AND | keep | 32-bit via uint32. |
| math.bitOr | bitOr(a: Int, b: Int) -> Int | Engine::Core::Math::bitOr | bitOr(a: int, b: int) -> int | Bitwise OR | keep | |
| math.bitXor | bitXor(a: Int, b: Int) -> Int | Engine::Core::Math::bitXor | bitXor(a: int, b: int) -> int | Bitwise XOR | keep | |
| math.bitNot | bitNot(x: Int) -> Int | Engine::Core::Math::bitNot | bitNot(x: int) -> int | Bitwise NOT | keep | |
| math.shiftLeft | shiftLeft(x: Int, count: Int) -> Int | Engine::Core::Math::shiftLeft | shiftLeft(x: int, count: int) -> int | Shift Left | keep | count >= 32 gives 0; negative shifts the other way. |
| math.shiftRight | shiftRight(x: Int, count: Int) -> Int | Engine::Core::Math::shiftRight | shiftRight(x: int, count: int) -> int | Shift Right | keep | Arithmetic. |
| math.atan2 | atan2(y: Float, x: Float) -> Float | Engine::Core::Math::atan2 | atan2(y: float, x: float) -> float | Atan2 | keep | Radians. |
| math.min | min(a: Float, b: Float) -> Float | Engine::Core::Math::min | min(a: float, b: float) -> float | Min | keep | |
| math.max | max(a: Float, b: Float) -> Float | Engine::Core::Math::max | max(a: float, b: float) -> float | Max | keep | |
| math.clamp | clamp(x: Float, lo: Float, hi: Float) -> Float | Engine::Core::Math::clamp | clamp(x: float, lo: float, hi: float) -> float | Clamp | keep | Does not swap lo > hi. |
| math.lerp | lerp(a: Float, b: Float, t: Float) -> Float | Engine::Core::Math::lerp | lerp(a: float, b: float, t: float) -> float | Lerp | keep | t unclamped. |
| math.length | length(v: Vec2) -> Float | Engine::Core::Math::length | length(v: Vec2) -> float | Length (Vec2) | keep | Survivor; Vec2/Vec3 overload set. |
| math.length3 | length3(v: Vec3) -> Float | Engine::Core::Math::length | length(v: Vec3) -> float | Length (Vec3) | merge | merge into Engine::Core::Math::length (Vec3 overload). |
| math.distance | distance(a: Vec2, b: Vec2) -> Float | Engine::Core::Math::distance | distance(a: Vec2, b: Vec2) -> float | Distance (Vec2) | keep | Survivor; overload set. |
| math.distance3 | distance3(a: Vec3, b: Vec3) -> Float | Engine::Core::Math::distance | distance(a: Vec3, b: Vec3) -> float | Distance (Vec3) | merge | merge into Engine::Core::Math::distance (Vec3 overload). |
| math.normalize3 | normalize3(v: Vec3) -> Vec3 | Engine::Core::Math::normalize | normalize(v: Vec3) -> Vec3 | Normalize (Vec3) | rename | Zero vector stays zero. |
| math.dot3 | dot3(a: Vec3, b: Vec3) -> Float | Engine::Core::Math::dot | dot(a: Vec3, b: Vec3) -> float | Dot Product | rename | |
| math.cross | cross(a: Vec3, b: Vec3) -> Vec3 | Engine::Core::Math::cross | cross(a: Vec3, b: Vec3) -> Vec3 | Cross Product | keep | |

## Random

Single process-global mt19937, fixed default seed (reproducible unless `setSeed`). All rows stay exec (stateful) so HorizonCode caches one draw per run.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| random.seed | seed(seed: Int) -> void | Engine::Core::Random::setSeed | setSeed(seed: int) -> void | Seed Random | rename | Setter naming; cast to uint32. |
| random.value | value() -> Float | Engine::Core::Random::value | value() -> float | Random Value | keep | [0, 1). |
| random.range | range(min: Float, max: Float) -> Float | Engine::Core::Random::range | range(min: float, max: float) -> float | Random Range | keep | Swaps if min > max. Kept next to rangeInt (distinct types). |
| random.rangeInt | rangeInt(min: Int, max: Int) -> Int | Engine::Core::Random::rangeInt | rangeInt(min: int, max: int) -> int | Random Range (Int) | keep | Both ends inclusive. |
| random.chance | chance(p: Float) -> Bool | Engine::Core::Random::chance | chance(probability: float) -> bool | Random Chance | keep | p clamped to [0,1]. |

## String

Byte-based, ASCII case mapping, no UTF-8 awareness. Result pin names are inconsistent today (length, result, contains, index, number); HC pins are serialized in graphs, so leave until a deliberate pin migration.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| string.length | length(s: String) -> Int | Engine::Core::String::length | length(s: String) -> int | String Length | keep | Bytes. |
| string.equals | equals(a: String, b: String) -> Bool | Engine::Core::String::equals | equals(a: String, b: String) -> bool | String Equals | keep | Case-sensitive. HC Equals node is numeric only, so this stays its own row. |
| string.substring | substring(s: String, start: Int, count: Int) -> String | Engine::Core::String::substring | substring(s: String, start: int, count: int) -> String | Substring | keep | (start, count), clamped; negative start eats into count. |
| string.contains | contains(s: String, needle: String) -> Bool | Engine::Core::String::contains | contains(s: String, needle: String) -> bool | String Contains | keep | Empty needle is true. |
| string.find | find(s: String, needle: String) -> Int | Engine::Core::String::find | find(s: String, needle: String) -> int | String Find | keep | 0-based index, -1 when absent. |
| string.replace | replace(s: String, from: String, to: String) -> String | Engine::Core::String::replace | replace(s: String, from: String, to: String) -> String | String Replace | keep | All occurrences; empty `from` returns s. |
| string.toUpper | toUpper(s: String) -> String | Engine::Core::String::toUpper | toUpper(s: String) -> String | To Upper | keep | ASCII only. |
| string.toLower | toLower(s: String) -> String | Engine::Core::String::toLower | toLower(s: String) -> String | To Lower | keep | ASCII only. |
| string.trim | trim(s: String) -> String | Engine::Core::String::trim | trim(s: String) -> String | Trim | keep | |
| string.startsWith | startsWith(s: String, prefix: String) -> Bool | Engine::Core::String::startsWith | startsWith(s: String, prefix: String) -> bool | Starts With | keep | |
| string.endsWith | endsWith(s: String, suffix: String) -> Bool | Engine::Core::String::endsWith | endsWith(s: String, suffix: String) -> bool | Ends With | keep | |
| string.toNumber | toNumber(s: String) -> Float | Engine::Core::String::toNumber | toNumber(s: String) -> float | To Number | keep | strtof; 0 on failure (indistinguishable from "0"). |

## Json

Pure text-in/text-out. Path syntax: dotted keys with `[i]` indices; empty path = whole document. Getters return the fallback on parse failure, missing path or wrong type. `with*` return the new document text, or the input unchanged on failure; missing objects are created, arrays never grown.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| json.getString | getString(text, path, fallback: String) -> String | Engine::Core::Json::string | string(text: String, path: String, fallback: String) -> String | JSON Get String | rename | No `get` prefix. |
| json.getNumber | getNumber(text, path, fallback: Float) -> Float | Engine::Core::Json::number | number(text: String, path: String, fallback: float) -> float | JSON Get Number | rename | Impl is double, narrowed to float. |
| json.getBool | getBool(text, path, fallback: Bool) -> Bool | Engine::Core::Json::boolean | boolean(text: String, path: String, fallback: bool) -> bool | JSON Get Bool | rename | `bool` is a C++ keyword. |
| json.has | has(text, path) -> Bool | Engine::Core::Json::has | has(text: String, path: String) -> bool | JSON Has | keep | True even for null values. |
| json.count | count(text, path) -> Int | Engine::Core::Json::count | count(text: String, path: String) -> int | JSON Array Count | keep | 0 for non-arrays (objects too). |
| json.setString | setString(text, path, value: String) -> String | Engine::Core::Json::withString | withString(text: String, path: String, value: String) -> String | JSON Set String | rename | Pure, does not mutate; `set` would mislead (deviates from proposal, see open questions). |
| json.setNumber | setNumber(text, path, value: Float) -> String | Engine::Core::Json::withNumber | withNumber(text: String, path: String, value: float) -> String | JSON Set Number | rename | Written as double, may serialise as 5.0. |
| json.setBool | setBool(text, path, value: Bool) -> String | Engine::Core::Json::withBoolean | withBoolean(text: String, path: String, value: bool) -> String | JSON Set Bool | rename | Pairs with `boolean`. |

## DateTime

Wall clock, local time only (not the game clock; pausing does not stop it). `now()` stays double: float steps ~128 s at today's epoch.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| datetime.now | now() -> Double | Engine::Core::DateTime::now | now() -> double | Now | keep | Whole seconds since 1970. |
| datetime.format | format(epochSeconds: Double, format: String) -> String | Engine::Core::DateTime::format | format(epochSeconds: double, pattern: String) -> String | Format Time | keep | strftime, 512-byte buffer; empty on overflow. Param renamed `pattern`. |
| datetime.year | year(epochSeconds: Double) -> Int | Engine::Core::DateTime::year | year(epochSeconds: double) -> int | Year | keep | |
| datetime.month | month(epochSeconds: Double) -> Int | Engine::Core::DateTime::month | month(epochSeconds: double) -> int | Month | keep | 1..12. |
| datetime.day | day(epochSeconds: Double) -> Int | Engine::Core::DateTime::day | day(epochSeconds: double) -> int | Day | keep | 1..31. |
| datetime.hour | hour(epochSeconds: Double) -> Int | Engine::Core::DateTime::hour | hour(epochSeconds: double) -> int | Hour | keep | 0..23. |
| datetime.minute | minute(epochSeconds: Double) -> Int | Engine::Core::DateTime::minute | minute(epochSeconds: double) -> int | Minute | keep | |
| datetime.second | second(epochSeconds: Double) -> Int | Engine::Core::DateTime::second | second(epochSeconds: double) -> int | Second | keep | 0..60. |
| datetime.weekday | weekday(epochSeconds: Double) -> Int | Engine::Core::DateTime::weekday | weekday(epochSeconds: double) -> Weekday | Weekday | keep | Magic int 0..6 becomes enum `Weekday`. |

## Debug

Process-global timed queue, main thread; `seconds = 0` draws exactly one frame. Packaged game draws too. Registry mistyped positions as Color; real type is Vec3.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| debug.line | line(from: Color, to: Color, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawLine | drawLine(from: Vec3, to: Vec3, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Line | rename | from/to retyped Vec3. Parameter order kept; color before seconds. |
| debug.sphere | sphere(center: Color, radius: Float, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawSphere | drawSphere(center: Vec3, radius: float = 1, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Sphere | rename | center retyped Vec3. |
| debug.box | box(min: Color, max: Color, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawBox | drawBox(min: Vec3, max: Vec3, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Box | rename | World-space AABB corners. |
| debug.clear | clear() -> void | Engine::Core::Debug::clearDrawings | clearDrawings() -> void | Clear Debug Draw | rename | Removes all pending shapes. |
| cpp:HE::api::debug::collect | collect(dt: float, out: vector<DebugLine>&) -> void | (none) | internal HE:: | - | remove | App frame drain into the renderer. Not public. |

## Internal (not public API)

Host plumbing of the player-settings store. It stays in `HE::PlayerSettings`; the script-facing settings rows are split into other modules (Audio::Mixer, Rendering::Quality, Upscaling, ...) by those inventories.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cpp:HE::api::settings::toJson | toJson(v: const Values&) -> std::string | (none) | internal HE::PlayerSettings | - | remove | Prefs blob serializer (listed twice in source as settingsToJson proposal; not a Json API). |
| cpp:HE::api::settings::fromJson | fromJson(json, out: Values&) -> bool | (none) | internal HE::PlayerSettings | - | remove | Prefs blob parser. |
| cpp:HE::api::settings::install | install(host: Host) -> void | (none) | internal HE::PlayerSettings | - | remove | Host wiring. |
| cpp:HE::api::settings::uninstall | uninstall() -> void | (none) | internal HE::PlayerSettings | - | remove | |
| cpp:HE::api::settings::installed | installed() -> bool | (none) | internal HE::PlayerSettings | - | remove | |
| cpp:HE::api::settings::values | values() -> const Values& | (none) | internal HE::PlayerSettings | - | remove | |
| cpp:HE::api::settings::set | set(const Values&) -> void | (none) | internal HE::PlayerSettings | - | remove | |

## Moved to other modules

| Old id | Target | Notes |
|---|---|---|
| event:OnTimer | Engine::Scripting::Events::onTimer | `onTimer(element: int, timer: Timer::Handle) -> void`, HC "On Timer". Payload int becomes `Engine::Core::Timer::Handle`. Event hook names stay lowerCamelCase. |

## New enums

- Weekday: Sunday, Monday, Tuesday, Wednesday, Thursday, Friday, Saturday (value = tm_wday, 0 = Sunday).
- PauseReason (engine-internal, `HE::`, not exposed to scripts): Menu = 1, FocusLost = 2, Debug = 4, Script = 8 (uint32 bitmask).
- LogLevel (only if a level parameter is added, see open questions): Info, Warning, Error.

New handle type: `Engine::Core::Timer::Handle` (cancel(), isActive()).

## Handles (member functions)

- **Timer::Handle**: `handle.cancel()` ⇐ `Timer::cancel(handle)`; `handle.isActive()` ⇐ `Timer::active(handle)`. `after`/`every` stay free functions that return the handle (`auto t = Timer::after(2.0)`). `cancelAll()` stays free.
- **Json document** (a JSON text value, `Json` type wrapping the text; free functions keep taking `text: String`): `doc.string(path, fallback)` ⇐ `Json::string(text, path, fallback)`; likewise `number`, `boolean`, `has(path)`, `count(path)`; `doc.withString(path, value)` ⇐ `Json::withString(text, path, value)`, likewise `withNumber`, `withBoolean`. The `with*` methods return a new `Json`, the receiver is unchanged. Chaining: `doc.withNumber("a.b", 1).withString("c", "x")`.

## Open questions for the owner

1. Log levels: only `info` exists today. Add `Engine::Core::Log::warning` and `error` (separate functions, no level param, so no LogLevel enum needed)? **Recommendation:** Yes, add both as separate functions; scripts need them and the cost is two one-line wrappers.
2. Json naming: `with*` (pure, returns new document) vs `set*`, and getters `string/number/boolean` vs `stringAt/numberAt/booleanAt`. **Recommendation:** Keep `with*` and `string/number/boolean`; as methods (`doc.string(path, fallback)`) the short names read naturally and `with*` signals non-mutation.
3. Refused timer start (invalid interval, 64 timers): how is it signalled by `Timer::Handle`? **Recommendation:** Return an invalid handle (`isActive()` false, `cancel()` a no-op) and log a warning; no optional needed.
4. Math overloads (`length/distance` on Vec2 and Vec3): if overloads are unwanted in script bindings, keep `length3`/`distance3` as script-only names? **Recommendation:** Keep the overloads; Lua and Python resolve by argument type.
5. `Time::elapsed`/`unscaledElapsed` return float; precision degrades at long uptimes. Switch to double? **Recommendation:** Switch to double (HC float pin converts), same reasoning as `DateTime::now`.
6. Should scripts ever be allowed to name a PauseReason? **Recommendation:** No; keeps the window's FocusLost pause unliftable.
7. DateTime has only local time and whole seconds; add UTC variants and sub-second `now`? **Recommendation:** Not now; add `utc*` variants only when a game asks for them.
8. `String` functions are byte-based and ASCII-only; accept, or add UTF-8-aware variants? **Recommendation:** Accept for now and document it; add UTF-8 `length`/`substring` variants when localization needs them.
