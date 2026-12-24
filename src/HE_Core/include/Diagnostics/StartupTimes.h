#pragma once
#include "Types/Defines.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace HE
{
	// Milliseconds since the operating system started this process: the wait the player
	// has, loading the engine's libraries included.
	HE_API double msSinceProcessStart();

	// Where the time of a start goes, as one table in the log ("[startup]" lines): at the
	// first frame on the screen, and what came after it when the loading picture goes.
	//
	// A start is a row of steps on one thread, one after the other: Application::Run and
	// splashStatus() name them, then every early frame is one. What a step spends its time
	// on often comes in many small pieces all over the engine (a shader here, a texture
	// there); those are its parts, timed where they happen with StartupPart.
	//
	// Costs an atomic load per part once the start is over.
	class HE_API StartupTimes
	{
	public:
		static StartupTimes& instance();   // the application's own; a test makes its own

		// Times are in ms since the process started. start()'s step reaches back to 0. The
		// thread that calls start() is the one the steps belong to.
		void start(const std::string& firstStep);
		void step(const std::string& name, double now);
		// Any thread. A part of another thread does not hold the step up; the table says so.
		void part(const char* name, double ms);
		void stop() { m_running.store(false, std::memory_order_relaxed); }
		bool running() const { return m_running.load(std::memory_order_relaxed); }

		// The table's rows since the last call, the running step up to `now`.
		std::vector<std::string> rows(double now);

	private:
		struct Part { std::string name; double ms = 0.0; uint32_t count = 0; bool beside = false; };
		struct Step { std::string name; double from = 0.0; std::vector<Part> parts; };
		std::atomic<bool> m_running{ false };
		std::mutex        m_lock;
		std::thread::id   m_thread;
		std::vector<Step> m_steps;       // the last one is running
	};

	// One piece of a part of the application's start, from here to the end of the scope.
	// `name` is a literal. Inside one another the inner one's time is not the outer one's:
	// every millisecond is in the table once.
	class HE_API StartupPart
	{
	public:
		explicit StartupPart(const char* name);
		~StartupPart();
		StartupPart(const StartupPart&)            = delete;
		StartupPart& operator=(const StartupPart&) = delete;

		// The same for a time somebody measured already.
		static void took(const char* name, double ms);

	private:
		const char*                           m_name;
		StartupPart*                          m_outer  = nullptr;
		double                                m_inside = 0.0;   // ms of the parts in this one
		std::chrono::steady_clock::time_point m_from;
	};
}
