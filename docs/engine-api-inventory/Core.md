# Engine::Core — API inventory (Thema 360)

Core holds the language-level utilities every game uses: Log, Time, Timer, Math, Random, String, Json, DateTime, Debug (debug draw). C++ `Engine::Core::<Submodule>::fn`, header `<Engine/Core/<Submodule>.h>`, Lua/Python `horizon.core.<submodule>.fn`. All names lowerCamelCase, getters are plain nouns or is/has, no compatibility aliases, `HE::api` is gone (`HE::` stays internal).

Conventions applied in this module: units are seconds (float) unless noted; angles in `Math` trig are radians, engine rotations stay degrees; `Ctx&` disappears from all signatures; the numeric `Timer` int handle becomes an object handle; pure JSON "setters" that return a new document are named `withX` (they do not mutate), the getters keep the type name (`string`, `number`, `boolean`); host-only plumbing (clock advance, timer pump, settings install, debug collect) is not part of `Engine::` and stays in `HE::`.

## Log

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| log | log(message: String) -> void (exec, Debug) | Engine::Core::Log::info | info(message: String) -> void | Log | rename (done, step 5a) | Survivor of all `log` rows. Writes to the editor Console and HorizonEngine.log. `warning` and `error` are separate functions (rows at the end of this table), no level parameter. |
| lua:log | horizon.log(message: string) -> void [ScriptApi::log] | Engine::Core::Log::info | info(message: String) -> void | - | merge (done, step 5a) | merge into Engine::Core::Log::info (Lua twin, flat only today; becomes `horizon.core.log.info`). |
| lua:log | horizon.log(message: string) -> void (ScriptApi::log; exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge (done, step 5a) | merge into Engine::Core::Log::info (second inventory of the same Lua binding). |
| python:log | log(message: str) -> None (ScriptApi::log; exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge (done, step 5a) | merge into Engine::Core::Log::info (Python twin). |
| python:log | log(message: str) -> None (PyArg "s", ScriptApi::log); exec | Engine::Core::Log::info | info(message: String) -> void | - | merge (done, step 5a) | merge into Engine::Core::Log::info (second inventory of the same Python binding). |
| cpp:ScriptApi::log | log(const char* message) -> void (exec) | Engine::Core::Log::info | info(message: String) -> void | - | merge (done, step 5a) | merge into Engine::Core::Log::info. Shared exit via HE_LOG_INFO(Script, ...); helper stays HE-internal. |
| new:Engine::Core::Log::warning | (none) | Engine::Core::Log::warning | warning(message: String) -> void | Log Warning | new (owner) (done, step 5a) | Same sinks as `info`, warning level. Separate function, no LogLevel enum. |
| new:Engine::Core::Log::error | (none) | Engine::Core::Log::error | error(message: String) -> void | Log Error | new (owner) (done, step 5a) | Same sinks as `info`, error level. |

## Time

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| time.deltaTime | deltaTime() -> Float, pure | Engine::Core::Time::deltaTime | deltaTime() -> float | Delta Time | keep (done, step 5a) | Scaled; 0 while paused/hit-stopped. |
| time.elapsed | elapsed() -> Float, pure | Engine::Core::Time::elapsed | elapsed() -> double | Elapsed Time | rename (done, step 5a) | Scaled seconds since start. Returns double so precision holds at long uptimes (HC float pin converts). |
| time.frameCount | frameCount() -> Int, pure | Engine::Core::Time::frameCount | frameCount() -> int | Frame Count | keep (done, step 5a) |  |
| time.setTimeScale | setTimeScale(scale: Float) -> void, exec | Engine::Core::Time::setTimeScale | setTimeScale(scale: float) -> void | Set Time Scale | keep (done, step 5a) | Clamped to [0, 5]. Stores the requested scale; pause/hit-stop override without erasing it. |
| time.timeScale | timeScale() -> Float, pure | Engine::Core::Time::timeScale | timeScale() -> float | Get Time Scale | keep (done, step 5a) | Requested scale; `effectiveScale()` is the applied one. |
| time.unscaledDeltaTime | unscaledDeltaTime() -> Float, pure | Engine::Core::Time::unscaledDeltaTime | unscaledDeltaTime() -> float | Unscaled Delta Time | keep (done, step 5a) |  |
| time.unscaledElapsed | unscaledElapsed() -> Float, pure | Engine::Core::Time::unscaledElapsed | unscaledElapsed() -> double | Unscaled Elapsed Time | rename (done, step 5a) | Double, same reason as `elapsed`. |
| time.pause | pause() -> void, exec | Engine::Core::Time::pause | pause() -> void | Pause Game | keep (done, step 5a) | Survivor. Script reason only; PauseReason is not exposed so a script cannot lift the FocusLost pause. |
| time.resume | resume() -> void, exec | Engine::Core::Time::resume | resume() -> void | Resume Game | keep (done, step 5a) | Survivor. Lifts only the Script reason. |
| time.isPaused | isPaused() -> Bool, pure | Engine::Core::Time::isPaused | isPaused() -> bool | Is Paused | keep (done, step 5a) | Any pause reason set; false during hit-stop. Also decides whether input is heard. |
| time.hitStop | hitStop(seconds: Float) -> void, exec | Engine::Core::Time::hitStop | hitStop(seconds: float) -> void | Hit Stop | keep (done, step 5a) | Real-time window; re-trigger keeps the longer remaining one; seconds <= 0 is a no-op. |
| time.isFrozen | isFrozen() -> Bool, pure | Engine::Core::Time::isFrozen | isFrozen() -> bool | Is Frozen | keep (done, step 5a) | Paused or hit-stopped. |
| time.effectiveScale | effectiveScale() -> Float, pure | Engine::Core::Time::effectiveScale | effectiveScale() -> float | Effective Time Scale | keep (done, step 5a) | 0 during pause/hit-stop, else the authored scale. |
| cpp:HE::api::time::pause(PauseReason) | pause(reason: PauseReason = Script) -> void | Engine::Core::Time::pause | pause() -> void | - | merge | merge into Engine::Core::Time::pause. The reason overload stays HE-internal (`HE::Time::pause(PauseReason)`) for the window/menu/debug pauses. |
| cpp:HE::api::time::resume(PauseReason) | resume(reason: PauseReason = Script) -> void | Engine::Core::Time::resume | resume() -> void | - | merge | merge into Engine::Core::Time::resume. Reason overload HE-internal. |
| cpp:HE::api::time::advance | advance(dtSeconds: float) -> void | (none) | internal HE:: | - | remove | App hook, once per frame with raw dt. Not public. |
| cpp:HE::api::time::reset | reset() -> void | (none) | internal HE:: | - | remove | App hook at play start. Not public. |
| cpp:HE::api::time::resetControls | resetControls() -> void | (none) | internal HE:: | - | remove | Scene-swap hook; keeps FocusLost pause. Not public. |

## Timer

`after`/`every` return a `Timer` handle (C++ `::Engine::Timer`, like `CameraShake`; free functions in `Engine::Core::Timer`); a refused start (invalid interval, 64 timers) returns an invalid handle (`isActive()` false, `cancel()` a no-op) and logs a warning. Timers are process-global, max 64, min interval 0.001 s, repeating timers do not catch up after a stall.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| timer.after | after(seconds: Float) -> Int handle, exec | Engine::Core::Timer::after | after(seconds: float) -> Handle | Timer After | rename (done, step 5a) | Return type int -> Handle. Fires the OnTimer event carrying the handle. |
| timer.every | every(seconds: Float) -> Int handle, exec | Engine::Core::Timer::every | every(seconds: float) -> Handle | Timer Every | rename (done, step 5a) | Same handle shape. |
| timer.cancel | cancel(handle: Int) -> Bool, exec | Engine::Core::Timer::cancel | cancel(timer: Timer) -> bool | Cancel Timer | rename (done, step 5a) | Free function on the `::Engine::Timer` handle (member `timer.cancel()`); also purges a queued fired event. |
| timer.active | active(handle: Int) -> Bool, pure | Engine::Core::Timer::isActive | isActive(timer: Timer) -> bool | Timer Is Running | rename (done, step 5a) | is-prefix for bool getter; member `timer.isActive()`. |
| timer.cancelAll | cancelAll() -> void, exec | Engine::Core::Timer::cancelAll | cancelAll() -> void | Cancel All Timers | keep (done, step 5a) |  |
| cpp:HE::api::timer::nextDueSeconds | nextDueSeconds() -> double (host-only) | (none) | internal HE:: | - | remove | Idle-wait shortening for GameApplication; not public. Row 1 of 2 (EngineApi.cpp inventory). |
| cpp:HE::api::timer::nextDueSeconds | nextDueSeconds() -> double (host-only, EngineApi.h) | (none) | internal HE:: | - | remove | Duplicate of the row above (EngineApi.h inventory). Not public. |
| cpp:HE::api::timer::poll | poll(dtSeconds: double) -> void | (none) | internal HE:: | - | remove | Host frame pump. Not public. |
| cpp:HE::api::timer::takeFired | takeFired(handle: int&) -> bool | Engine::Core::Timer::onTimer | onTimer(element: int, timer: Timer::Handle) -> void | On Timer | replaced by event | Drain-once poll; scripts get the existing onTimer event instead. The drain itself stays HE-internal. |

## Math

Pure, deterministic. Trig takes radians; engine rotations are degrees (use `radians`/`degrees`). Vec2/Vec3 families collapse into overload sets.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| math.sin | sin(x: Float) -> Float | Engine::Core::Math::sin | sin(x: float) -> float | Sine | keep (done, step 5a) | Radians. |
| math.cos | cos(x: Float) -> Float | Engine::Core::Math::cos | cos(x: float) -> float | Cosine | keep (done, step 5a) |  |
| math.tan | tan(x: Float) -> Float | Engine::Core::Math::tan | tan(x: float) -> float | Tangent | keep (done, step 5a) |  |
| math.sqrt | sqrt(x: Float) -> Float | Engine::Core::Math::sqrt | sqrt(x: float) -> float | Square Root | keep (done, step 5a) | Negative gives NaN. |
| math.abs | abs(x: Float) -> Float | Engine::Core::Math::abs | abs(x: float) -> float | Absolute | keep (done, step 5a) |  |
| math.floor | floor(x: Float) -> Float | Engine::Core::Math::floor | floor(x: float) -> float | Floor | keep (done, step 5a) |  |
| math.ceil | ceil(x: Float) -> Float | Engine::Core::Math::ceil | ceil(x: float) -> float | Ceil | keep (done, step 5a) |  |
| math.round | round(x: Float) -> Float | Engine::Core::Math::round | round(x: float) -> float | Round | keep (done, step 5a) | Halves away from zero. |
| math.sign | sign(x: Float) -> Float | Engine::Core::Math::sign | sign(x: float) -> float | Sign | keep (done, step 5a) | -1/0/1. |
| math.radians | radians(x: Float) -> Float | Engine::Core::Math::radians | radians(degrees: float) -> float | Degrees to Radians | keep (done, step 5a) | Param renamed for clarity. |
| math.degrees | degrees(x: Float) -> Float | Engine::Core::Math::degrees | degrees(radians: float) -> float | Radians to Degrees | keep (done, step 5a) | Param renamed. |
| math.pow | pow(base: Float, exp: Float) -> Float | Engine::Core::Math::pow | pow(base: float, exp: float) -> float | Power | keep (done, step 5a) |  |
| math.mod | mod(a: Float, b: Float) -> Float | Engine::Core::Math::mod | mod(a: float, b: float) -> float | Modulo | keep (done, step 5a) | Sign of a; b == 0 logs an error, returns 0. |
| math.bitAnd | bitAnd(a: Int, b: Int) -> Int | Engine::Core::Math::bitAnd | bitAnd(a: int, b: int) -> int | Bitwise AND | keep (done, step 5a) | 32-bit via uint32. |
| math.bitOr | bitOr(a: Int, b: Int) -> Int | Engine::Core::Math::bitOr | bitOr(a: int, b: int) -> int | Bitwise OR | keep (done, step 5a) |  |
| math.bitXor | bitXor(a: Int, b: Int) -> Int | Engine::Core::Math::bitXor | bitXor(a: int, b: int) -> int | Bitwise XOR | keep (done, step 5a) |  |
| math.bitNot | bitNot(x: Int) -> Int | Engine::Core::Math::bitNot | bitNot(x: int) -> int | Bitwise NOT | keep (done, step 5a) |  |
| math.shiftLeft | shiftLeft(x: Int, count: Int) -> Int | Engine::Core::Math::shiftLeft | shiftLeft(x: int, count: int) -> int | Shift Left | keep (done, step 5a) | count >= 32 gives 0; negative shifts the other way. |
| math.shiftRight | shiftRight(x: Int, count: Int) -> Int | Engine::Core::Math::shiftRight | shiftRight(x: int, count: int) -> int | Shift Right | keep (done, step 5a) | Arithmetic. |
| math.atan2 | atan2(y: Float, x: Float) -> Float | Engine::Core::Math::atan2 | atan2(y: float, x: float) -> float | Atan2 | keep (done, step 5a) | Radians. |
| math.min | min(a: Float, b: Float) -> Float | Engine::Core::Math::min | min(a: float, b: float) -> float | Min | keep (done, step 5a) |  |
| math.max | max(a: Float, b: Float) -> Float | Engine::Core::Math::max | max(a: float, b: float) -> float | Max | keep (done, step 5a) |  |
| math.clamp | clamp(x: Float, lo: Float, hi: Float) -> Float | Engine::Core::Math::clamp | clamp(x: float, lo: float, hi: float) -> float | Clamp | keep (done, step 5a) | Does not swap lo > hi. |
| math.lerp | lerp(a: Float, b: Float, t: Float) -> Float | Engine::Core::Math::lerp | lerp(a: float, b: float, t: float) -> float | Lerp | keep (done, step 5a) | t unclamped. |
| math.length | length(v: Vec2) -> Float | Engine::Core::Math::length | length(v: Vec2) -> float | Length (Vec2) | keep (done, step 5a) | Survivor; Vec2/Vec3 overload set. |
| math.length3 | length3(v: Vec3) -> Float | Engine::Core::Math::length3 | length3(v: Vec3) -> float | Length (Vec3) | rename (done, step 5a) | C++ also has the `length(Vec3)` overload; a row names one function, so the row is its `length3` twin (as `playShakeAsset`). |
| math.distance | distance(a: Vec2, b: Vec2) -> Float | Engine::Core::Math::distance | distance(a: Vec2, b: Vec2) -> float | Distance (Vec2) | keep (done, step 5a) | Survivor; overload set. |
| math.distance3 | distance3(a: Vec3, b: Vec3) -> Float | Engine::Core::Math::distance3 | distance3(a: Vec3, b: Vec3) -> float | Distance (Vec3) | rename (done, step 5a) | C++ also has the `distance(Vec3, Vec3)` overload; the row is its `distance3` twin. |
| math.normalize3 | normalize3(v: Vec3) -> Vec3 | Engine::Core::Math::normalize | normalize(v: Vec3) -> Vec3 | Normalize (Vec3) | rename (done, step 5a) | Zero vector stays zero. |
| math.dot3 | dot3(a: Vec3, b: Vec3) -> Float | Engine::Core::Math::dot | dot(a: Vec3, b: Vec3) -> float | Dot Product | rename (done, step 5a) |  |
| math.cross | cross(a: Vec3, b: Vec3) -> Vec3 | Engine::Core::Math::cross | cross(a: Vec3, b: Vec3) -> Vec3 | Cross Product | keep (done, step 5a) |  |

## Random

Single process-global mt19937, fixed default seed (reproducible unless `setSeed`). All rows stay exec (stateful) so HorizonCode caches one draw per run.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| random.seed | seed(seed: Int) -> void | Engine::Core::Random::setSeed | setSeed(seed: int) -> void | Seed Random | rename (done, step 5a) | Setter naming; cast to uint32. |
| random.value | value() -> Float | Engine::Core::Random::value | value() -> float | Random Value | keep (done, step 5a) | [0, 1). |
| random.range | range(min: Float, max: Float) -> Float | Engine::Core::Random::range | range(min: float, max: float) -> float | Random Range | keep (done, step 5a) | Swaps if min > max. Kept next to rangeInt (distinct types). |
| random.rangeInt | rangeInt(min: Int, max: Int) -> Int | Engine::Core::Random::rangeInt | rangeInt(min: int, max: int) -> int | Random Range (Int) | keep (done, step 5a) | Both ends inclusive. |
| random.chance | chance(p: Float) -> Bool | Engine::Core::Random::chance | chance(probability: float) -> bool | Random Chance | keep (done, step 5a) | p clamped to [0,1]. |

## String

UTF-8-aware (owner answer 95): strings are UTF-8, `length`, `substring` and `find` count code points (not bytes), case mapping covers Unicode letters, `byteLength` gives the byte count. Invalid UTF-8 bytes count as one character each. Result pin names are inconsistent today (length, result, contains, index, number); HC pins are serialized in graphs, so leave until a deliberate pin migration.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| string.length | length(s: String) -> Int | Engine::Core::String::length | length(s: String) -> int | String Length | keep (done, step 5a) | Code points (UTF-8 aware). |
| string.equals | equals(a: String, b: String) -> Bool | Engine::Core::String::equals | equals(a: String, b: String) -> bool | String Equals | keep (done, step 5a) | Case-sensitive. HC Equals node is numeric only, so this stays its own row. |
| string.substring | substring(s: String, start: Int, count: Int) -> String | Engine::Core::String::substring | substring(s: String, start: int, count: int) -> String | Substring | keep (done, step 5a) | (start, count) in code points, clamped; negative start eats into count. Never cuts inside a multi-byte character. |
| string.contains | contains(s: String, needle: String) -> Bool | Engine::Core::String::contains | contains(s: String, needle: String) -> bool | String Contains | keep (done, step 5a) | Empty needle is true. |
| string.find | find(s: String, needle: String) -> Int | Engine::Core::String::find | find(s: String, needle: String) -> int | String Find | keep (done, step 5a) | 0-based code-point index, -1 when absent. |
| string.replace | replace(s: String, from: String, to: String) -> String | Engine::Core::String::replace | replace(s: String, from: String, to: String) -> String | String Replace | keep (done, step 5a) | All occurrences; empty `from` returns s. |
| string.toUpper | toUpper(s: String) -> String | Engine::Core::String::toUpper | toUpper(s: String) -> String | To Upper | keep (done, step 5a) | Unicode simple case mapping (UTF-8 aware). |
| string.toLower | toLower(s: String) -> String | Engine::Core::String::toLower | toLower(s: String) -> String | To Lower | keep (done, step 5a) | Unicode simple case mapping (UTF-8 aware). |
| string.trim | trim(s: String) -> String | Engine::Core::String::trim | trim(s: String) -> String | Trim | keep (done, step 5a) |  |
| string.startsWith | startsWith(s: String, prefix: String) -> Bool | Engine::Core::String::startsWith | startsWith(s: String, prefix: String) -> bool | Starts With | keep (done, step 5a) |  |
| string.endsWith | endsWith(s: String, suffix: String) -> Bool | Engine::Core::String::endsWith | endsWith(s: String, suffix: String) -> bool | Ends With | keep (done, step 5a) |  |
| string.toNumber | toNumber(s: String) -> Float | Engine::Core::String::toNumber | toNumber(s: String) -> float | To Number | keep (done, step 5a) | strtof; 0 on failure (indistinguishable from "0"). |
| new:Engine::Core::String::byteLength | (none) | Engine::Core::String::byteLength | byteLength(s: String) -> int | String Byte Length | new (owner) (done, step 5a) | UTF-8 byte count; the old byte-based `length` behaviour, for buffer sizes and file formats. |

## Json

Pure text-in/text-out. Path syntax: dotted keys with `[i]` indices; empty path = whole document. Getters return the fallback on parse failure, missing path or wrong type. `with*` return the new document text, or the input unchanged on failure; missing objects are created, arrays never grown.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| json.getString | getString(text, path, fallback: String) -> String | Engine::Core::Json::string | string(text: String, path: String, fallback: String) -> String | JSON Get String | rename (done, step 5a) | No `get` prefix. |
| json.getNumber | getNumber(text, path, fallback: Float) -> Float | Engine::Core::Json::number | number(text: String, path: String, fallback: float) -> float | JSON Get Number | rename (done, step 5a) | Impl is double, narrowed to float. |
| json.getBool | getBool(text, path, fallback: Bool) -> Bool | Engine::Core::Json::boolean | boolean(text: String, path: String, fallback: bool) -> bool | JSON Get Bool | rename (done, step 5a) | `bool` is a C++ keyword. |
| json.has | has(text, path) -> Bool | Engine::Core::Json::has | has(text: String, path: String) -> bool | JSON Has | keep (done, step 5a) | True even for null values. |
| json.count | count(text, path) -> Int | Engine::Core::Json::count | count(text: String, path: String) -> int | JSON Array Count | keep (done, step 5a) | 0 for non-arrays (objects too). |
| json.setString | setString(text, path, value: String) -> String | Engine::Core::Json::withString | withString(text: String, path: String, value: String) -> String | JSON Set String | rename (done, step 5a) | Pure, does not mutate; `set` would mislead (deviates from proposal, see open questions). |
| json.setNumber | setNumber(text, path, value: Float) -> String | Engine::Core::Json::withNumber | withNumber(text: String, path: String, value: float) -> String | JSON Set Number | rename (done, step 5a) | Written as double, may serialise as 5.0. |
| json.setBool | setBool(text, path, value: Bool) -> String | Engine::Core::Json::withBoolean | withBoolean(text: String, path: String, value: bool) -> String | JSON Set Bool | rename (done, step 5a) | Pairs with `boolean`. |

### Value accessors (the watch-event payload)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::Core::Value::number | - | Engine::Core::Value::number | Value.number(fallback: float = 0) -> float | Value as Number | new (owner) (done, step 12: C++/Lua/Python; no HC node) | Wraps the typed fields of `HE::Value` (HorizonCode.h:98: `f`/`d`, `s`, `b`, with `type`). Wrong type returns the fallback, like `Json::number`. Used by `onChanged_<name>` payloads. |
| new:Engine::Core::Value::string | - | Engine::Core::Value::string | Value.string(fallback: String = "") -> String | Value as String | new (owner) (done, step 12: C++/Lua/Python; no HC node) | Wraps the typed fields of `HE::Value` (HorizonCode.h:98: `f`/`d`, `s`, `b`, with `type`). Wrong type returns the fallback, like `Json::string`. Used by `onChanged_<name>` payloads. |
| new:Engine::Core::Value::boolean | - | Engine::Core::Value::boolean | Value.boolean(fallback: bool = false) -> bool | Value as Boolean | new (owner) (done, step 12: C++/Lua/Python; no HC node) | Wraps the typed fields of `HE::Value` (HorizonCode.h:98: `f`/`d`, `s`, `b`, with `type`). Wrong type returns the fallback, like `Json::boolean`. Used by `onChanged_<name>` payloads. |

## DateTime

Wall clock (not the game clock; pausing does not stop it). The plain functions use local time, the `utc*` functions use UTC (owner answer 94). `now()` is double with sub-second precision (float steps ~128 s at today's epoch); `now()` is the same instant in both zones, only the decomposition differs.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| datetime.now | now() -> Double | Engine::Core::DateTime::now | now() -> double | Now | rename (done, step 5a) | Seconds since 1970 with the fractional part (was whole seconds). Rename = behaviour change only, the path stays. |
| datetime.format | format(epochSeconds: Double, format: String) -> String | Engine::Core::DateTime::format | format(epochSeconds: double, pattern: String) -> String | Format Time | keep (done, step 5a) | strftime, 512-byte buffer; empty on overflow. Param renamed `pattern`. |
| datetime.year | year(epochSeconds: Double) -> Int | Engine::Core::DateTime::year | year(epochSeconds: double) -> int | Year | keep (done, step 5a) |  |
| datetime.month | month(epochSeconds: Double) -> Int | Engine::Core::DateTime::month | month(epochSeconds: double) -> int | Month | keep (done, step 5a) | 1..12. |
| datetime.day | day(epochSeconds: Double) -> Int | Engine::Core::DateTime::day | day(epochSeconds: double) -> int | Day | keep (done, step 5a) | 1..31. |
| datetime.hour | hour(epochSeconds: Double) -> Int | Engine::Core::DateTime::hour | hour(epochSeconds: double) -> int | Hour | keep (done, step 5a) | 0..23. |
| datetime.minute | minute(epochSeconds: Double) -> Int | Engine::Core::DateTime::minute | minute(epochSeconds: double) -> int | Minute | keep (done, step 5a) |  |
| datetime.second | second(epochSeconds: Double) -> Int | Engine::Core::DateTime::second | second(epochSeconds: double) -> int | Second | keep (done, step 5a) | 0..60. |
| datetime.weekday | weekday(epochSeconds: Double) -> Int | Engine::Core::DateTime::weekday | weekday(epochSeconds: double) -> Weekday | Weekday | keep (done, step 5a) | Magic int 0..6 becomes enum `Weekday`. |
| new:Engine::Core::DateTime::utcFormat | (none) | Engine::Core::DateTime::utcFormat | utcFormat(epochSeconds: double, pattern: String) -> String | Format Time UTC | new (owner) (done, step 5a) | Like `format`, in UTC. |
| new:Engine::Core::DateTime::utcYear | (none) | Engine::Core::DateTime::utcYear | utcYear(epochSeconds: double) -> int | Year UTC | new (owner) (done, step 5a) |  |
| new:Engine::Core::DateTime::utcMonth | (none) | Engine::Core::DateTime::utcMonth | utcMonth(epochSeconds: double) -> int | Month UTC | new (owner) (done, step 5a) | 1..12. |
| new:Engine::Core::DateTime::utcDay | (none) | Engine::Core::DateTime::utcDay | utcDay(epochSeconds: double) -> int | Day UTC | new (owner) (done, step 5a) | 1..31. |
| new:Engine::Core::DateTime::utcHour | (none) | Engine::Core::DateTime::utcHour | utcHour(epochSeconds: double) -> int | Hour UTC | new (owner) (done, step 5a) | 0..23. |
| new:Engine::Core::DateTime::utcMinute | (none) | Engine::Core::DateTime::utcMinute | utcMinute(epochSeconds: double) -> int | Minute UTC | new (owner) (done, step 5a) |  |
| new:Engine::Core::DateTime::utcSecond | (none) | Engine::Core::DateTime::utcSecond | utcSecond(epochSeconds: double) -> int | Second UTC | new (owner) (done, step 5a) | 0..60. |
| new:Engine::Core::DateTime::utcWeekday | (none) | Engine::Core::DateTime::utcWeekday | utcWeekday(epochSeconds: double) -> Weekday | Weekday UTC | new (owner) (done, step 5a) |  |

## Debug

Process-global timed queue, main thread; `seconds = 0` draws exactly one frame. Packaged game draws too. Registry mistyped positions as Color; real type is Vec3.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| debug.line | line(from: Color, to: Color, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawLine | drawLine(from: Vec3, to: Vec3, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Line | rename (done, step 5a) | from/to retyped Vec3. Parameter order kept; color before seconds. |
| debug.sphere | sphere(center: Color, radius: Float, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawSphere | drawSphere(center: Vec3, radius: float = 1, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Sphere | rename (done, step 5a) | center retyped Vec3. |
| debug.box | box(min: Color, max: Color, color: Color, seconds: Float) -> void | Engine::Core::Debug::drawBox | drawBox(min: Vec3, max: Vec3, color: Color = yellow, seconds: float = 0) -> void | Draw Debug Box | rename (done, step 5a) | World-space AABB corners. |
| debug.clear | clear() -> void | Engine::Core::Debug::clearDrawings | clearDrawings() -> void | Clear Debug Draw | rename (done, step 5a) | Removes all pending shapes. |
| cpp:HE::api::debug::collect | collect(dt: float, out: vector<DebugLine>&) -> void | (none) | internal HE:: | - | remove | App frame drain into the renderer. Not public. |
| trail.pageCount | `pageCount() -> int` (pure) | Engine::Core::Debug::trailPageCount | trailPageCount() -> int | Get Trail Page Count | rename (moved here from World::Trails) (done, step 5a) | Diagnostic: resident trail pages. |

## Internal (not public API)

Host plumbing of the player-settings store. It stays in `HE::PlayerSettings`; the script-facing settings rows live in `Engine::Settings` (Graphics, Audio, Display, Controls) and in Audio::Mixer, see Settings.md.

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
| event:OnTimer | Engine::Core::Timer::onTimer | `onTimer(element: int, timer: Timer::Handle) -> void`, HC "On Timer". Payload int becomes `Engine::Core::Timer::Handle`. Event hook names stay lowerCamelCase. (done, backlog C: the handle is `::Engine::Timer`; native `Scripting::Object::onTimer(const Timer&)`, HC pin `handle:Timer`, Lua/Python `Engine.Timer`.) |

## New enums

- Weekday: Sunday, Monday, Tuesday, Wednesday, Thursday, Friday, Saturday (value = tm_wday, 0 = Sunday).
- PauseReason (engine-internal, `HE::`, not exposed to scripts): Menu = 1, FocusLost = 2, Debug = 4, Script = 8 (uint32 bitmask).
- No LogLevel enum: `info`, `warning` and `error` are separate functions.

New handle type: `::Engine::Timer` (cancel(), isActive()); its own path is `Core.Timer`. Done in step 5a.

## Handles (member functions)

- **Timer::Handle**: `handle.cancel()` ⇐ `Timer::cancel(handle)`; `handle.isActive()` ⇐ `Timer::active(handle)`. `after`/`every` stay free functions that return the handle (`auto t = Timer::after(2.0)`). `cancelAll()` stays free.
- **Json document** (a JSON text value, `Json` type wrapping the text; free functions keep taking `text: String`): `doc.string(path, fallback)` ⇐ `Json::string(text, path, fallback)`; likewise `number`, `boolean`, `has(path)`, `count(path)`; `doc.withString(path, value)` ⇐ `Json::withString(text, path, value)`, likewise `withNumber`, `withBoolean`. The `with*` methods return a new `Json`, the receiver is unchanged. Chaining: `doc.withNumber("a.b", 1).withString("c", "x")`. (Done, step 12: C++ `::Engine::Json`, Lua `Engine.Json(text)`, Python `Engine.Json` (a `str`); HorizonCode keeps the String pin and the free rows.)

## Lua/Python handler arguments (backlog C; tested)

- `onTimer(self, timer)`: `timer` an `Engine.Timer` (`timer:isActive()`, `timer == mine` compares by id). It was the bare number before backlog C, and Python's hook was `on_timer`; it is `onTimer` now, like every public event, delivered through `callRpc` (the `IScriptBackend::callOnTimer` chain is gone).
- HorizonCode's On Timer has a `Timer` pin (`handle:Timer`) at the old Value pin's index; native classes override `Object::onTimer(const Engine::Timer&)`.

Tests: `test_player_host.cpp` (Lua + HorizonCode through TimerSystem), `test_python_scripting.cpp`, `test_engine_native_classes.cpp`.

## Open questions for the owner

None. Former questions 1-6 (Log levels, Json naming, refused timer start, Math overloads, `Time::elapsed` double, PauseReason not scriptable) are decided as recommended and folded into the tables; 7 (UTC and sub-second DateTime) and 8 (UTF-8 String) were answered by the owner (94, 95).
