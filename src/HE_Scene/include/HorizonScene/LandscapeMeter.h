#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace HE
{

// ── What the tile landscape's streaming costs and how late it is (topic 355) ──
// The store's counters say how many tiles came and went. This says what a frame paid for it on the main thread and how
// long the ground waited: the numbers a change to the streaming is judged by. Kept by LandscapeRuntime (meter()), reset
// by whoever measures (a flight resets it when its recording starts) and printed with report().
struct LandscapeSeries
{
	// The last `kKeep` samples: a ring, so a long session does not grow it and the report is about now.
	static constexpr size_t kKeep = 4096;
	std::vector<float> v;
	size_t             next = 0;
	uint64_t           total = 0;

	void add(float x)
	{
		if (v.size() < kKeep) v.push_back(x);
		else { v[next] = x; next = (next + 1) % kKeep; }
		++total;
	}
	void clear() { v.clear(); next = 0; total = 0; }
	// The sample added last (v.back() is that only until the ring is full); 0 without one.
	float last() const { return v.empty() ? 0.0f : (v.size() < kKeep ? v.back() : v[(next + kKeep - 1) % kKeep]); }
	// Quantile of what is kept (0.5 = the median); 0 without a sample.
	float at(double q) const
	{
		if (v.empty()) return 0.0f;
		std::vector<float> s = v;
		const size_t i = std::min(s.size() - 1, static_cast<size_t>(q * static_cast<double>(s.size() - 1) + 0.5));
		std::nth_element(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(i), s.end());
		return s[i];
	}
	float max() const { return v.empty() ? 0.0f : *std::max_element(v.begin(), v.end()); }
};

struct LandscapeMeter
{
	// Main-thread milliseconds, one sample a frame (update() to update()).
	LandscapeSeries storeMs;      // LandscapeStore::update: the plan, the finished loads taken in
	LandscapeSeries atlasMs;      // LandscapeAtlas::sync and the relief of edited tiles
	LandscapeSeries selectMs;     // every quadtree selection of the frame together (one a pass that draws the ground)
	LandscapeSeries packMs;       // tiles put into the layout the renderer uploads (0 when the load job did it)
	LandscapeSeries selections;   // how many selections the frame ran
	LandscapeSeries uploads;      // tiles handed to the renderer that frame
	// How late the ground is.
	LandscapeSeries waitMs;       // a tile: from its load being scheduled to its upload (one sample a tile)
	LandscapeSeries starvedPct;   // per frame: share of the area that wanted a finer level and was drawn from the coarse
	                              // world because a tile was not there yet (of the area within the tile levels' range)
	uint64_t frames = 0;

	void reset() { *this = LandscapeMeter{}; }
	std::string report() const
	{
		char b[640];
		std::snprintf(b, sizeof(b),
		              "%llu frames; main thread ms p50/p95/max: store %.2f/%.2f/%.2f, atlas %.2f/%.2f/%.2f, select %.2f/%.2f/%.2f (%.1f a frame), "
		              "pack %.2f/%.2f/%.2f; uploads a frame p95 %.0f max %.0f; tile wait ms p50/p95/max %.0f/%.0f/%.0f (%llu tiles); "
		              "starved ground %% p50/p95/max %.2f/%.2f/%.2f",
		              static_cast<unsigned long long>(frames), double(storeMs.at(0.5)), double(storeMs.at(0.95)), double(storeMs.max()),
		              double(atlasMs.at(0.5)), double(atlasMs.at(0.95)), double(atlasMs.max()), double(selectMs.at(0.5)), double(selectMs.at(0.95)),
		              double(selectMs.max()), double(selections.at(0.5)), double(packMs.at(0.5)), double(packMs.at(0.95)), double(packMs.max()),
		              double(uploads.at(0.95)), double(uploads.max()), double(waitMs.at(0.5)), double(waitMs.at(0.95)), double(waitMs.max()),
		              static_cast<unsigned long long>(waitMs.total), double(starvedPct.at(0.5)), double(starvedPct.at(0.95)), double(starvedPct.max()));
		return b;
	}
};

} // namespace HE
