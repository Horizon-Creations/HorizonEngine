#include "Diagnostics/StartupTimes.h"
#include <algorithm>
#include <cstdio>

#ifdef _WIN32
#  include <windows.h>   // GetProcessTimes
#endif

namespace HE
{
namespace
{
	// shortcut: other systems count from this library's load, a few ms late; read the
	// process's own start time there once somebody measures on one.
	const std::chrono::steady_clock::time_point g_libraryLoaded = std::chrono::steady_clock::now();

	constexpr double kSmallestPartMs = 2.0;   // less is not worth a line

	thread_local StartupPart* t_innermost = nullptr;
}

double msSinceProcessStart()
{
#ifdef _WIN32
	FILETIME created{}, exited{}, kernel{}, user{}, now{};
	if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
	{
		GetSystemTimePreciseAsFileTime(&now);
		const auto ticks = [](const FILETIME& f) {
			return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
		return static_cast<double>(ticks(now) - ticks(created)) * 1e-4;
	}
#endif
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_libraryLoaded).count();
}

StartupTimes& StartupTimes::instance()
{
	static StartupTimes times;
	return times;
}

void StartupTimes::start(const std::string& firstStep)
{
	std::lock_guard<std::mutex> lock(m_lock);
	m_thread = std::this_thread::get_id();
	m_steps.assign(1, Step{ firstStep, 0.0, {} });
	m_running.store(true, std::memory_order_relaxed);
}

void StartupTimes::step(const std::string& name, double now)
{
	if (!running() || std::this_thread::get_id() != m_thread) return;
	std::lock_guard<std::mutex> lock(m_lock);
	m_steps.push_back(Step{ name, now, {} });
}

void StartupTimes::part(const char* name, double ms)
{
	if (!running()) return;
	const bool beside = std::this_thread::get_id() != m_thread;
	std::lock_guard<std::mutex> lock(m_lock);
	std::vector<Part>& parts = m_steps.back().parts;
	auto it = std::find_if(parts.begin(), parts.end(), [&](const Part& p) { return p.beside == beside && p.name == name; });
	if (it == parts.end()) it = parts.insert(parts.end(), Part{ name, 0.0, 0, beside });
	it->ms += ms;
	++it->count;
}

std::vector<std::string> StartupTimes::rows(double now)
{
	std::lock_guard<std::mutex> lock(m_lock);
	std::vector<std::string> out;
	char line[256];
	for (size_t i = 0; i < m_steps.size(); ++i)
	{
		Step& s = m_steps[i];
		const double to = i + 1 < m_steps.size() ? m_steps[i + 1].from : now;
		std::snprintf(line, sizeof(line), "%7.0f %7.0f  %s", s.from, to - s.from, s.name.c_str());
		out.emplace_back(line);
		std::stable_sort(s.parts.begin(), s.parts.end(), [](const Part& a, const Part& b) { return a.ms > b.ms; });
		for (const Part& p : s.parts)
		{
			if (p.ms < kSmallestPartMs) continue;
			std::snprintf(line, sizeof(line), "%7s %7s  %8.0f %s (%u)%s", "", "", p.ms, p.name.c_str(), p.count,
			              p.beside ? ", on other threads" : "");
			out.emplace_back(line);
		}
	}
	// The running step goes on: the next table has only what it still takes.
	if (!m_steps.empty()) m_steps.assign(1, Step{ m_steps.back().name, now, {} });
	return out;
}

StartupPart::StartupPart(const char* name)
	: m_name(StartupTimes::instance().running() ? name : nullptr)
{
	if (!m_name) return;
	m_outer     = t_innermost;
	t_innermost = this;
	m_from      = std::chrono::steady_clock::now();
}

StartupPart::~StartupPart()
{
	if (!m_name) return;
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_from).count();
	t_innermost = m_outer;
	if (m_outer) m_outer->m_inside += ms;
	StartupTimes::instance().part(m_name, ms - m_inside);
}

void StartupPart::took(const char* name, double ms)
{
	if (!StartupTimes::instance().running()) return;
	if (t_innermost) t_innermost->m_inside += ms;
	StartupTimes::instance().part(name, ms);
}
}
