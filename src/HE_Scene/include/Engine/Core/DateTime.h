#pragma once
// Engine::Core::DateTime (Core.md): the wall clock, not the game clock (a pause
// does not stop it). Plain functions decompose in local time, utc* in UTC; the
// instant (epoch seconds) is the same in both.
#include <Engine/EngineTypes.h>

namespace Engine::Core::DateTime {

HE_ENGINE_ENUM(Weekday, "Core.DateTime", Sunday, Monday, Tuesday, Wednesday, Thursday, Friday, Saturday)

// Seconds since 1970, with the fraction.
double now();

// strftime pattern ("%Y-%m-%d %H:%M:%S"); "" when the result passes 512 bytes.
std::string format(double epochSeconds, const std::string& pattern);
int     year(double epochSeconds);
int     month(double epochSeconds);    // 1..12
int     day(double epochSeconds);      // 1..31
int     hour(double epochSeconds);     // 0..23
int     minute(double epochSeconds);
int     second(double epochSeconds);   // 0..60 (leap second)
Weekday weekday(double epochSeconds);

std::string utcFormat(double epochSeconds, const std::string& pattern);
int     utcYear(double epochSeconds);
int     utcMonth(double epochSeconds);
int     utcDay(double epochSeconds);
int     utcHour(double epochSeconds);
int     utcMinute(double epochSeconds);
int     utcSecond(double epochSeconds);
Weekday utcWeekday(double epochSeconds);

} // namespace Engine::Core::DateTime
