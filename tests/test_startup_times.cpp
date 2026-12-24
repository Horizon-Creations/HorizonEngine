#include "doctest.h"
#include <Diagnostics/StartupTimes.h>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

// The table of start times: one row per step, each step's parts under it, nothing twice.

namespace
{
	std::string joined(const std::vector<std::string>& rows)
	{
		std::string all;
		for (const std::string& r : rows) all += r + "\n";
		return all;
	}
	bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
}

TEST_CASE("Start times: steps follow one another from the process's start, parts are summed under theirs")
{
	HE::StartupTimes t;
	t.part("before the start", 50.0);          // not running yet: nothing to write to
	t.start("Settings");
	t.step("Renderer", 100.0);
	t.part("pipelines", 30.0);
	t.part("shaders", 200.0);
	t.part("pipelines", 12.0);
	t.part("crumbs", 0.5);                     // not worth a line
	std::thread([&] { t.part("shaders", 70.0); }).join();
	t.step("Frame 1", 400.0);

	const std::vector<std::string> rows = t.rows(450.0);
	const std::string all = joined(rows);
	INFO(all);
	REQUIRE(rows.size() == 6);
	CHECK(rows[0] == "      0     100  Settings");
	CHECK(rows[1] == "    100     300  Renderer");
	CHECK(has(rows[2], "200 shaders (1)"));    // the largest first
	CHECK(has(rows[3], "70 shaders (1), on other threads"));
	CHECK(has(rows[4], "42 pipelines (2)"));
	CHECK(rows[5] == "    400      50  Frame 1");
	CHECK_FALSE(has(all, "crumbs"));
	CHECK_FALSE(has(all, "before the start"));

	// The next table goes on where this one ended.
	t.part("textures", 20.0);
	t.step("Frame 2", 480.0);
	const std::vector<std::string> more = t.rows(500.0);
	REQUIRE(more.size() == 3);
	CHECK(more[0] == "    450      30  Frame 1");
	CHECK(has(more[1], "20 textures (1)"));
	CHECK(more[2] == "    480      20  Frame 2");

	// A step belongs to the thread that started the clock.
	std::thread([&] { t.step("somebody else's", 510.0); }).join();
	t.stop();
	t.step("after the end", 520.0);
	CHECK_FALSE(has(joined(t.rows(530.0)), "else's"));
	CHECK_FALSE(has(joined(t.rows(530.0)), "after the end"));
}

TEST_CASE("Start times: a part inside another is counted once, as the inner one")
{
	HE::StartupTimes& t = HE::StartupTimes::instance();
	REQUIRE_FALSE(t.running());
	{ const HE::StartupPart idle("not started"); }   // costs nothing and writes nothing
	t.start("Test");
	{
		const HE::StartupPart outer("outer");
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		{
			const HE::StartupPart inner("inner");
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
		}
		HE::StartupPart::took("measured elsewhere", 5.0);
	}
	const std::vector<std::string> rows = t.rows(1000.0);
	t.stop();
	INFO(joined(rows));
	REQUIRE(rows.size() == 4);
	double outer = -1.0, inner = -1.0;
	for (const std::string& r : rows)
	{
		if (has(r, " outer (1)")) outer = std::stod(r);
		if (has(r, " inner (1)")) inner = std::stod(r);
	}
	CHECK(inner >= 55.0);
	CHECK(outer >= 10.0);
	CHECK(outer < inner);        // 20 ms of its own, not the 80 it lasted
	CHECK_FALSE(has(joined(rows), "not started"));
}

TEST_CASE("Start times: the process has been running for a while, and goes on doing so")
{
	const double a = HE::msSinceProcessStart();
	std::this_thread::sleep_for(std::chrono::milliseconds(5));
	const double b = HE::msSinceProcessStart();
	CHECK(a > 0.0);
	CHECK(b > a);
	CHECK(b - a < 5000.0);
}
