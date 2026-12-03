// Engine::Core::{Log, Time, Timer, Math, Random, String, Json, DateTime, Debug}
// (Thema 360, Core.md). Each forwards to the HE::impl function that does the work;
// most of them need no caller context at all.
#include <Engine/Core/Log.h>
#include <Engine/Core/Time.h>
#include <Engine/Core/Timer.h>
#include <Engine/Core/Math.h>
#include <Engine/Core/Random.h>
#include <Engine/Core/String.h>
#include <Engine/Core/Json.h>
#include <Engine/Core/DateTime.h>
#include <Engine/Core/Debug.h>
#include "EngineImpl.h"
#include <HorizonScene/ScriptApi.h>
#include <Diagnostics/Logger.h>
#include <Scripting/ScriptTypes.h>

namespace Engine::Core {

namespace Log {
// One tag for every script frontend (HE::scriptLogLine), whatever the level.
void info(const std::string& message)    { ScriptApi::log(message.c_str()); }
void warning(const std::string& message) { HE_LOG_WARN(Script, "%s", HE::scriptLogLine(message).c_str()); }
void error(const std::string& message)   { HE_LOG_ERROR(Script, "%s", HE::scriptLogLine(message).c_str()); }
} // namespace Log

namespace Time {
namespace t = HE::impl::time;
float  deltaTime()              { return t::deltaTime(); }
float  unscaledDeltaTime()      { return t::unscaledDeltaTime(); }
double elapsed()                { return t::elapsed(); }
double unscaledElapsed()        { return t::unscaledElapsed(); }
int    frameCount()             { return t::frameCount(); }
void   setTimeScale(float s)    { t::setTimeScale(s); }
float  timeScale()              { return t::timeScale(); }
float  effectiveScale()         { return t::effectiveScale(); }
void   pause()                  { t::pause(); }
void   resume()                 { t::resume(); }
bool   isPaused()               { return t::isPaused(); }
void   hitStop(float seconds)   { t::hitStop(seconds); }
bool   isFrozen()               { return t::isFrozen(); }
} // namespace Time

namespace Timer {
namespace tmr = HE::impl::timer;
::Engine::Timer after(float seconds) { return ::Engine::Timer(static_cast<uint32_t>(tmr::after(seconds))); }
::Engine::Timer every(float seconds) { return ::Engine::Timer(static_cast<uint32_t>(tmr::every(seconds))); }
bool cancel(::Engine::Timer timer)   { return tmr::cancel(static_cast<int>(timer.id())); }
bool isActive(::Engine::Timer timer) { return tmr::active(static_cast<int>(timer.id())); }
void cancelAll()                     { tmr::cancelAll(); }
} // namespace Timer

namespace Math {
namespace m = HE::impl::math;
float sin(float x)                      { return m::sin(x); }
float cos(float x)                      { return m::cos(x); }
float tan(float x)                      { return m::tan(x); }
float atan2(float y, float x)           { return m::atan2(y, x); }
float sqrt(float x)                     { return m::sqrt(x); }
float abs(float x)                      { return m::abs(x); }
float floor(float x)                    { return m::floor(x); }
float ceil(float x)                     { return m::ceil(x); }
float round(float x)                    { return m::round(x); }
float sign(float x)                     { return m::sign(x); }
float radians(float degrees)            { return m::radians(degrees); }
float degrees(float radians)            { return m::degrees(radians); }
float pow(float base, float exp)        { return m::pow(base, exp); }
float mod(float a, float b)             { return m::mod(a, b); }
float min(float a, float b)             { return m::min(a, b); }
float max(float a, float b)             { return m::max(a, b); }
float clamp(float x, float lo, float hi){ return m::clamp(x, lo, hi); }
float lerp(float a, float b, float t)   { return m::lerp(a, b, t); }
int   bitAnd(int a, int b)              { return m::bitAnd(a, b); }
int   bitOr(int a, int b)               { return m::bitOr(a, b); }
int   bitXor(int a, int b)              { return m::bitXor(a, b); }
int   bitNot(int x)                     { return m::bitNot(x); }
int   shiftLeft(int x, int count)       { return m::shiftLeft(x, count); }
int   shiftRight(int x, int count)      { return m::shiftRight(x, count); }
float length(Vec2 v)                    { return m::length(v); }
float length(Vec3 v)                    { return m::length3(v); }
float distance(Vec2 a, Vec2 b)          { return m::distance(a, b); }
float distance(Vec3 a, Vec3 b)          { return m::distance3(a, b); }
float length3(Vec3 v)                   { return m::length3(v); }
float distance3(Vec3 a, Vec3 b)         { return m::distance3(a, b); }
Vec3  normalize(Vec3 v)                 { return m::normalize3(v); }
float dot(Vec3 a, Vec3 b)               { return m::dot3(a, b); }
Vec3  cross(Vec3 a, Vec3 b)             { return m::cross(a, b); }
} // namespace Math

namespace Random {
namespace r = HE::impl::random;
void  setSeed(int seed)                 { r::seed(static_cast<uint32_t>(seed)); }
float value()                           { return r::value(); }
float range(float min, float max)       { return r::range(min, max); }
int   rangeInt(int min, int max)        { return r::rangeInt(min, max); }
bool  chance(float probability)         { return r::chance(probability); }
} // namespace Random

namespace String {
namespace s = HE::impl::str;
using Str = std::string;
int  length(const Str& v)                          { return s::length(v); }
int  byteLength(const Str& v)                      { return s::byteLength(v); }
bool equals(const Str& a, const Str& b)            { return s::equals(a, b); }
Str  substring(const Str& v, int start, int count) { return s::substring(v, start, count); }
bool contains(const Str& v, const Str& needle)     { return s::contains(v, needle); }
int  find(const Str& v, const Str& needle)         { return s::find(v, needle); }
Str  replace(const Str& v, const Str& from, const Str& to) { return s::replace(v, from, to); }
Str  toUpper(const Str& v)                         { return s::toUpper(v); }
Str  toLower(const Str& v)                         { return s::toLower(v); }
Str  trim(const Str& v)                            { return s::trim(v); }
bool startsWith(const Str& v, const Str& prefix)   { return s::startsWith(v, prefix); }
bool endsWith(const Str& v, const Str& suffix)     { return s::endsWith(v, suffix); }
float toNumber(const Str& v)                       { return s::toNumber(v); }
} // namespace String

namespace Json {
namespace j = HE::impl::json;
using Str = std::string;
Str   string(const Str& text, const Str& path, const Str& fallback) { return j::getString(detail::ctx(), text, path, fallback); }
float number(const Str& text, const Str& path, float fallback)
{
    return static_cast<float>(j::getNumber(detail::ctx(), text, path, fallback));
}
bool  boolean(const Str& text, const Str& path, bool fallback)       { return j::getBool(detail::ctx(), text, path, fallback); }
bool  has(const Str& text, const Str& path)                          { return j::has(detail::ctx(), text, path); }
int   count(const Str& text, const Str& path)                        { return j::count(detail::ctx(), text, path); }
Str   withString(const Str& text, const Str& path, const Str& value) { return j::setString(detail::ctx(), text, path, value); }
Str   withNumber(const Str& text, const Str& path, float value)      { return j::setNumber(detail::ctx(), text, path, value); }
Str   withBoolean(const Str& text, const Str& path, bool value)      { return j::setBool(detail::ctx(), text, path, value); }
} // namespace Json

namespace DateTime {
namespace d = HE::impl::datetime;
double now() { return d::now(detail::ctx()); }

std::string format(double s, const std::string& pattern)    { return d::format(detail::ctx(), s, pattern); }
int     year(double s)    { return d::year(detail::ctx(), s); }
int     month(double s)   { return d::month(detail::ctx(), s); }
int     day(double s)     { return d::day(detail::ctx(), s); }
int     hour(double s)    { return d::hour(detail::ctx(), s); }
int     minute(double s)  { return d::minute(detail::ctx(), s); }
int     second(double s)  { return d::second(detail::ctx(), s); }
// The entries are in tm_wday order, so the number is the value.
Weekday weekday(double s) { return static_cast<Weekday>(d::weekday(detail::ctx(), s)); }

std::string utcFormat(double s, const std::string& pattern) { return d::format(detail::ctx(), s, pattern, true); }
int     utcYear(double s)    { return d::year(detail::ctx(), s, true); }
int     utcMonth(double s)   { return d::month(detail::ctx(), s, true); }
int     utcDay(double s)     { return d::day(detail::ctx(), s, true); }
int     utcHour(double s)    { return d::hour(detail::ctx(), s, true); }
int     utcMinute(double s)  { return d::minute(detail::ctx(), s, true); }
int     utcSecond(double s)  { return d::second(detail::ctx(), s, true); }
Weekday utcWeekday(double s) { return static_cast<Weekday>(d::weekday(detail::ctx(), s, true)); }
} // namespace DateTime

namespace Debug {
namespace dbg = HE::impl::debug;
// The draw queue keeps an opaque RGB colour; alpha has nowhere to go.
void drawLine(Vec3 from, Vec3 to, Color color, float seconds)     { dbg::line(from, to, Vec3(color), seconds); }
void drawSphere(Vec3 center, float radius, Color color, float seconds) { dbg::sphere(center, radius, Vec3(color), seconds); }
void drawBox(Vec3 min, Vec3 max, Color color, float seconds)      { dbg::box(min, max, Vec3(color), seconds); }
void clearDrawings()  { dbg::clear(); }
int  trailPageCount() { return HE::impl::trail::pageCount(detail::ctx()); }
} // namespace Debug

} // namespace Engine::Core
