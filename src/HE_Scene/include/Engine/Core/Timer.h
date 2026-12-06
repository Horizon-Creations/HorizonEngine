#pragma once
// Engine::Core::Timer (Core.md): after/every hand back a Timer handle; each time
// it comes due the On Timer event fires with its id. Process-global, at most 64.
#include <cstdint>

namespace Engine {

// A running (or finished) timer. 0 is "did not start" (too many timers, or an
// interval that is not a real length of time): isActive() false, cancel() a no-op.
class Timer
{
public:
    constexpr Timer() = default;
    constexpr Timer(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    bool cancel() const;
    bool isActive() const;

private:
    uint32_t m_id = 0;
};

namespace Core::Timer {

// Once, `seconds` from now.
::Engine::Timer after(float seconds);
// Every `seconds`, measured from when it fired (no catching up after a stall).
::Engine::Timer every(float seconds);
// False for a timer that already fired (a one-shot), was cancelled or never ran.
bool cancel(::Engine::Timer timer);
bool isActive(::Engine::Timer timer);
void cancelAll();

} // namespace Core::Timer

inline bool Timer::cancel() const   { return Core::Timer::cancel(*this); }
inline bool Timer::isActive() const { return Core::Timer::isActive(*this); }

} // namespace Engine
