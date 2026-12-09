#include "HorizonScene/LandscapeStore.h"
#include "HorizonScene/LandscapeGpuLayout.h"
#include "HorizonScene/LandscapeRelief.h"

#include <Diagnostics/Log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace HE
{
namespace
{
using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

// Ground-plane distance from (px, pz) to the square [x0, x1] x [z0, z1], 0 inside it.
double distToSquare(double px, double pz, double x0, double z0, double x1, double z1)
{
	const double dx = std::max({ x0 - px, 0.0, px - x1 });
	const double dz = std::max({ z0 - pz, 0.0, pz - z1 });
	return std::sqrt(dx * dx + dz * dz);
}
} // namespace

LandscapeStore::LandscapeStore(std::shared_ptr<const LandscapeTileSource> source, LandscapeStoreConfig config, ThreadPool* pool)
    : m_source(std::move(source)), m_pool(pool ? pool : &globalPool()), m_shared(std::make_shared<Shared>()),
      m_storeToken(CancelToken::create())
{
	setConfig(config);
}

LandscapeStore::~LandscapeStore()
{
	// A load body that starts after this point does not touch the source; the ones running let go of it before the destructor returns.
	// So when a store is gone nothing of it holds the tile source, and a pack file can be deleted (Windows cannot delete an open file).
	m_shared->closed.store(true);
	quiesce();
}

// Cancels the jobs that have not started (the token is only looked at when a worker dequeues a job, a handle finishes it at once) and
// waits for the loads that are running. They are short (one tile), but a source that blocks would block this: it gives up after 5 s.
void LandscapeStore::quiesce()
{
	m_storeToken.cancel();
	for (auto& [k, e] : m_tiles)
		if (e.state == Entry::State::Loading) e.job.cancel();
	const auto t0 = Clock::now();
	while (m_shared->running.load() > 0)
	{
		if (msSince(t0) > 5000.0)
		{
			HE_LOG_WARN(World, "LandscapeStore: a tile load is still running after 5 s; the source stays open");
			break;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
}

void LandscapeStore::setConfig(const LandscapeStoreConfig& config)
{
	m_config = config;
	m_config.keepFactor = std::max(1.0f, m_config.keepFactor);
	m_config.loadRadius = std::max(0.0f, m_config.loadRadius);
	const LandscapeGeometry& g = m_source->geometry();
	m_tileBytes = std::max<size_t>(1, g.decodedBytes(m_config.maxLevels));
	// A world with water carries two more rasters per tile (coverage u8, owner u16, at the weights' level 0): three bytes a texel.
	if (m_source->water() && m_config.maxLevels != 0) m_tileBytes += static_cast<size_t>(g.weightDim(0)) * g.weightDim(0) * 3;
	// Without keepAll the budget decides, but never past the world nor past what a texture array holds: every resident tile is a layer
	// of the renderers' atlas. 128 m tiles made the budget 13 000 of them, and the atlas was then never created: no ground at all.
	const size_t world = static_cast<size_t>(m_source->tilesX()) * static_cast<size_t>(m_source->tilesZ());
	m_maxTiles  = m_config.keepAll ? world : std::min({ m_config.byteBudget / m_tileBytes, world, kLandscapeMaxAtlasLayers });
	m_stats.maxTiles = m_maxTiles;
	m_dirty = true;
}

void LandscapeStore::dropEntry(std::unordered_map<LandscapeTileKey, Entry, LandscapeTileKeyHash>::iterator it)
{
	switch (it->second.state)
	{
	case Entry::State::Loading:  --m_loading; break;
	case Entry::State::Resident:
		--m_resident;
		m_residentBytes -= it->second.tile ? it->second.tile->bytes() : 0;
		if (it->second.reloading) { it->second.job.cancel(); --m_reloading; }   // drain() discards its result: no entry holds the ticket
		break;
	case Entry::State::Failed:   --m_failed; break;
	}
	m_tiles.erase(it);
}

void LandscapeStore::clear()
{
	quiesce();
	m_storeToken = CancelToken::create();
	// A body that slipped past the cancel check finished by now; anything still arriving carries a ticket nobody holds.
	m_tiles.clear();
	m_keep.clear();
	m_wanted.clear();
	m_resident = m_residentBytes = m_loading = m_failed = 0;
	m_havePlan = false;
	m_dirty = true;
}

void LandscapeStore::invalidate(const std::vector<LandscapeTileKey>& keys)
{
	for (const LandscapeTileKey& key : keys)
	{
		const auto it = m_tiles.find(key);
		if (it == m_tiles.end()) continue;
		if (it->second.state == Entry::State::Loading) it->second.job.cancel();   // stops it if it has not started; drain() discards a stale result either way
		dropEntry(it);
	}
}

void LandscapeStore::replace(const std::vector<std::pair<LandscapeTileKey, TilePtr>>& tiles)
{
	for (const auto& [key, tile] : tiles)
	{
		const auto it = m_tiles.find(key);
		if (it == m_tiles.end() || !tile) continue;
		if (it->second.state == Entry::State::Resident)
		{
			Entry& e = it->second;
			m_residentBytes -= e.tile ? e.tile->bytes() : 0;
			if (e.reloading) { e.job.cancel(); e.reloading = false; --m_reloading; e.ticket = 0; }   // the old content, not wanted
			e.tile = tile;
			e.shed = false;
			e.serial = m_nextSerial++;   // other content: the atlas uploads it again
			m_residentBytes += tile->bytes();
		}
		else invalidate({ key });
	}
}

double LandscapeStore::sinceScheduledMs(LandscapeTileKey key) const
{
	const auto it = m_tiles.find(key);
	if (it == m_tiles.end() || it->second.scheduledAt.time_since_epoch().count() == 0) return -1.0;
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - it->second.scheduledAt).count();
}

LandscapeStore::TilePtr LandscapeStore::tile(LandscapeTileKey key) const
{
	const auto it = m_tiles.find(key);
	return (it != m_tiles.end() && it->second.state == Entry::State::Resident) ? it->second.tile : nullptr;   // null while shed
}

uint64_t LandscapeStore::serial(LandscapeTileKey key) const
{
	const auto it = m_tiles.find(key);
	return (it != m_tiles.end() && it->second.state == Entry::State::Resident) ? it->second.serial : 0;
}

bool LandscapeStore::isResident(LandscapeTileKey key) const
{
	const auto it = m_tiles.find(key);
	return it != m_tiles.end() && it->second.state == Entry::State::Resident;
}

bool LandscapeStore::isLoading(LandscapeTileKey key) const
{
	const auto it = m_tiles.find(key);
	return it != m_tiles.end() && it->second.state == Entry::State::Loading;
}

std::vector<LandscapeTileKey> LandscapeStore::residentKeys() const
{
	std::vector<LandscapeTileKey> out;
	out.reserve(m_resident);
	for (const auto& [k, e] : m_tiles)
		if (e.state == Entry::State::Resident) out.push_back(k);
	return out;
}

bool LandscapeStore::settled() const
{
	if (!m_havePlan || m_dirty || m_loading != 0 || m_reloading != 0) return false;   // before the first update nothing has been planned
	for (const auto& k : m_wanted)
		if (m_tiles.find(k) == m_tiles.end()) return false;
	return true;
}

// ── update ───────────────────────────────────────────────────────────────────
void LandscapeStore::update(const std::vector<LandscapeAnchor>& anchors, double budgetMs)
{
	const auto t0 = Clock::now();
	drain(budgetMs);
	if (needsPlan(anchors)) plan(anchors);
	pump();

	m_stats.resident = m_resident;
	m_stats.loading = m_loading;
	m_stats.failed = m_failed;
	m_stats.residentBytes = m_residentBytes;
	m_stats.peakBytes = std::max(m_stats.peakBytes, m_residentBytes + m_loading * m_tileBytes);
	m_stats.lastUpdateMs = msSince(t0);
	m_stats.maxUpdateMs = std::max(m_stats.maxUpdateMs, m_stats.lastUpdateMs);
	++m_stats.updates;
	m_stats.avgUpdateMs += (m_stats.lastUpdateMs - m_stats.avgUpdateMs) / static_cast<double>(m_stats.updates);
}

bool LandscapeStore::needsPlan(const std::vector<LandscapeAnchor>& anchors) const
{
	if (m_dirty || !m_havePlan || anchors.size() != m_planAnchors.size()) return true;
	const double limit = m_config.replanTiles * m_source->geometry().tileM;
	for (size_t i = 0; i < anchors.size(); ++i)
	{
		const LandscapeAnchor& a = anchors[i];
		const LandscapeAnchor& b = m_planAnchors[i];
		if (a.radiusScale != b.radiusScale) return true;
		const glm::dvec3 ahead  = a.position + glm::dvec3(a.velocity) * static_cast<double>(m_config.lookaheadSec);
		const glm::dvec3 aheadB = b.position + glm::dvec3(b.velocity) * static_cast<double>(m_config.lookaheadSec);
		if (std::hypot(a.position.x - b.position.x, a.position.z - b.position.z) >= limit) return true;
		if (std::hypot(ahead.x - aheadB.x, ahead.z - aheadB.z) >= limit) return true;
	}
	return false;
}

void LandscapeStore::plan(const std::vector<LandscapeAnchor>& anchors)
{
	++m_stats.plans;
	const LandscapeGeometry& g = m_source->geometry();
	const double tileM = g.tileM;
	const double R  = m_config.loadRadius;
	const double Rk = R * m_config.keepFactor;
	const int tx = m_source->tilesX(), tz = m_source->tilesZ();

	// Distance of every tile within the kept ring to its nearest anchor (scaled by that anchor's radiusScale).
	std::unordered_map<LandscapeTileKey, double, LandscapeTileKeyHash> cand;
	for (const LandscapeAnchor& a : anchors)
	{
		const double s = a.radiusScale > 0.0f ? a.radiusScale : 1.0;
		const double reach = Rk * s;
		const glm::dvec3 pts[2] = { a.position, a.position + glm::dvec3(a.velocity) * static_cast<double>(m_config.lookaheadSec) };
		for (const glm::dvec3& p : pts)
		{
			// keepAll: the whole world is the kept ring. The distance still orders the loads, nearest the anchors first.
			const bool all = m_config.keepAll;
			const int x0 = all ? 0 : std::max(0, static_cast<int>(std::floor((p.x - reach) / tileM)));
			const int x1 = all ? tx - 1 : std::min(tx - 1, static_cast<int>(std::floor((p.x + reach) / tileM)));
			const int z0 = all ? 0 : std::max(0, static_cast<int>(std::floor((p.z - reach) / tileM)));
			const int z1 = all ? tz - 1 : std::min(tz - 1, static_cast<int>(std::floor((p.z + reach) / tileM)));
			for (int z = z0; z <= z1; ++z)
				for (int x = x0; x <= x1; ++x)
				{
					const double d = distToSquare(p.x, p.z, x * tileM, z * tileM, (x + 1) * tileM, (z + 1) * tileM) / s;
					if (!all && d > Rk) continue;
					const auto [it, inserted] = cand.emplace(LandscapeTileKey{ x, z }, d);
					if (!inserted && d < it->second) it->second = d;
				}
		}
	}

	m_keep.clear();
	std::vector<std::pair<double, LandscapeTileKey>> wanted;
	for (const auto& [k, d] : cand)
	{
		m_keep.insert(k);
		if (m_config.keepAll || d <= R) wanted.emplace_back(d, k);
	}
	std::sort(wanted.begin(), wanted.end(), [](const auto& a, const auto& b) {
		if (a.first != b.first) return a.first < b.first;
		return a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x;
	});
	const bool wasClamped = m_stats.budgetClamped;
	m_stats.budgetClamped = wanted.size() > m_maxTiles;
	if (m_stats.budgetClamped)
	{
		if (!wasClamped)
			HE_LOG_WARN(World, "LandscapeStore: %zu tiles wanted within %.0f m but the budget holds %zu; the effective radius shrinks",
			            wanted.size(), R, m_maxTiles);
		wanted.resize(m_maxTiles);
	}
	m_wanted.clear();
	m_wanted.reserve(wanted.size());
	for (const auto& w : wanted) m_wanted.push_back(w.second);
	m_stats.wanted = m_wanted.size();

	// Entries that left the kept ring go; the rest learn their distance.
	for (auto it = m_tiles.begin(); it != m_tiles.end();)
	{
		const auto c = cand.find(it->first);
		if (c != cand.end())
		{
			it->second.dist = c->second;
			it->second.unwanted = false;
			++it;
			continue;
		}
		Entry& e = it->second;
		if (e.state == Entry::State::Loading)
		{
			e.job.cancel();                       // finishes a job that has not started, at once
			if (e.job.status() != JobStatus::Cancelled)
			{
				e.unwanted = true;                // running: let it finish, its tile is thrown away
				++it;
				continue;
			}
		}
		else if (e.state == Entry::State::Resident)
			++m_stats.evictions;
		const auto victim = it++;
		dropEntry(victim);
	}
	m_planAnchors = anchors;
	m_havePlan = true;
	m_dirty = false;
}

void LandscapeStore::pump()
{
	if (m_wanted.empty()) return;
	// Missing wanted tiles, nearest first.
	std::vector<LandscapeTileKey> need;
	for (const auto& k : m_wanted)
	{
		if (m_tiles.find(k) == m_tiles.end()) need.push_back(k);
		if (need.size() >= m_config.maxInFlight) break;
	}
	if (need.empty() || m_loading >= m_config.maxInFlight) return;
	size_t want = std::min(need.size(), m_config.maxInFlight - m_loading);

	// Room: free slots first, then the farthest resident tiles that are kept but no longer wanted.
	const size_t used = slotsUsed();
	size_t freeSlots = m_maxTiles > used ? m_maxTiles - used : 0;
	if (freeSlots < want)
	{
		std::vector<std::pair<double, LandscapeTileKey>> evictable;
		std::unordered_set<LandscapeTileKey, LandscapeTileKeyHash> wantedSet(m_wanted.begin(), m_wanted.end());
		for (const auto& [k, e] : m_tiles)
			if (e.state == Entry::State::Resident && !wantedSet.count(k)) evictable.emplace_back(e.dist, k);
		std::sort(evictable.begin(), evictable.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		for (const auto& [d, k] : evictable)
		{
			if (freeSlots >= want) break;
			dropEntry(m_tiles.find(k));
			++m_stats.evictions;
			++freeSlots;
		}
	}
	want = std::min(want, freeSlots);

	for (size_t i = 0; i < want; ++i)
	{
		const LandscapeTileKey key = need[i];
		Entry e;
		e.scheduledAt = std::chrono::steady_clock::now();
		e.state  = Entry::State::Loading;
		e.ticket = m_nextTicket++;
		e.cancel = m_storeToken.child();
		e.job = startLoad(key, e.ticket, e.cancel, /*derive=*/true);
		const auto c = m_tiles.emplace(key, std::move(e));
		(void)c;
		++m_loading;
		++m_stats.loadsStarted;
	}
}

// One tile's load on the pool. `derive`: also what is made beside a first load (the relief, the atlas layout); a tile that
// only gets its data back (reloadData) has both already.
JobHandle LandscapeStore::startLoad(LandscapeTileKey key, uint64_t ticket, const CancelToken& cancel, bool derive)
{
	const int maxLevels = m_config.maxLevels;
	// The job holds the source only WHILE it loads: a queued, cancelled or finished job keeps nothing alive. (A strong pointer in
	// the closure outlives the job until the pool lets go of it, which holds a pack file open after the store is gone: Windows
	// cannot delete it then.) A store destroyed before the job runs makes it a no-op.
	std::weak_ptr<const LandscapeTileSource> source = m_source;
	std::shared_ptr<Shared> shared = m_shared;

	JobDesc desc;
	desc.name     = "LandscapeTileLoad";
	desc.priority = JobPriority::Low;
	desc.cancel   = cancel;
	desc.onCancelled = [shared, key, ticket] {
		std::lock_guard<std::mutex> lock(shared->mutex);
		shared->done.push_back(Done{ key, ticket, Done::Kind::Cancelled, nullptr });
	};
	const int reliefLevels = derive ? m_config.reliefLevels : 0, reliefPatchCells = m_config.reliefPatchCells;
	const bool packForGpu = derive && m_config.packForGpu;
	return m_pool->scheduleFn([shared, source, key, ticket, maxLevels, reliefLevels, reliefPatchCells, packForGpu] {
		shared->running.fetch_add(1);
		auto tile = std::make_shared<LandscapeTile>();
		bool ok = false;
		if (!shared->closed.load())
		{
			if (auto src = source.lock())
			{
				try { ok = src->load(key, maxLevels, *tile); } catch (...) { ok = false; }
			}   // `src` is gone before the result is published: whoever sees the result can delete the file
		}
		if (ok && reliefLevels > 0)
			tile->relief = std::make_shared<const LandscapeTileRelief>(landscapeTileRelief(*tile, reliefPatchCells, reliefLevels));
		if (ok && packForGpu)
		{
			auto packed = std::make_shared<LandscapePackedTile>();
			landscapePackTile(*tile, LandscapeTileImageLayout::forGeometry(tile->geometry), packed->heights, packed->pages);
			tile->packed = std::move(packed);
		}
		{
			std::lock_guard<std::mutex> lock(shared->mutex);
			shared->done.push_back(Done{ key, ticket, ok ? Done::Kind::Loaded : Done::Kind::Failed, ok ? tile : nullptr });
		}
		shared->running.fetch_sub(1);
	}, std::move(desc));
}

// ── Tiles that keep their place and give up their data (topic 355) ───────────
// A resident tile is held twice once the renderer has it: decoded here and in the GPU atlas (350 + 394 MB on a 100 km
// world). What reads the decoded tile is all near an anchor: physics, foliage, the GI and water regions, navigation. So a
// tile farther than dataRadius * dataKeepFactor from every anchor given, and which `mayShed` (the atlas has it) lets go,
// drops its data and stays resident: tile() says null for it like for one not loaded, its serial stays, so the atlas does
// not upload it again. Within dataRadius, or when `mayShed` no longer holds (a new atlas needs it), it is loaded again.
void LandscapeStore::shedData(const std::vector<glm::dvec3>& anchors, float dataRadius, const std::function<bool(LandscapeTileKey)>& mayShed)
{
	if (dataRadius <= 0.0f || anchors.empty()) return;
	const double tileM = m_source->geometry().tileM;
	const double keepR = static_cast<double>(dataRadius) * std::max(1.0f, m_config.dataKeepFactor), loadR = dataRadius;
	m_stats.withoutData = 0;
	for (auto& [key, e] : m_tiles)
	{
		if (e.state != Entry::State::Resident) continue;
		double d = 1e300;   // from the nearest anchor to the tile's square
		for (const glm::dvec3& a : anchors)
		{
			const double dx = std::max({ key.x * tileM - a.x, 0.0, a.x - (key.x + 1) * tileM });
			const double dz = std::max({ key.z * tileM - a.z, 0.0, a.z - (key.z + 1) * tileM });
			d = std::min(d, std::sqrt(dx * dx + dz * dz));
		}
		const bool may = mayShed(key);
		if (!e.shed)
		{
			if (d > keepR && may && e.tile)
			{
				m_residentBytes -= e.tile->bytes();
				e.tile.reset();
				e.shed = true;
				++m_stats.shed;
			}
		}
		else if ((d < loadR || !may) && !e.reloading && !e.reloadFailed && m_reloading < m_config.maxInFlight)
		{
			e.reloading = true;
			e.ticket = m_nextTicket++;
			e.cancel = m_storeToken.child();
			// !may: an atlas that started empty (the window moved on a backend that cannot keep it) uploads this tile again,
			// so its relief and atlas layout are made in the job like a first load's, not on the main thread.
			e.job = startLoad(key, e.ticket, e.cancel, /*derive=*/!may);
			++m_reloading;
		}
		m_stats.withoutData += e.shed ? 1 : 0;
	}
	m_stats.residentBytes = m_residentBytes;   // update() wrote it before this ran
	// Measured on macOS (30.11., 100 km flight): the heap in use falls by 285 MB, the process footprint by 50: the zones keep
	// the freed pages for the next allocations of that size (the next tiles), and malloc_zone_pressure_relief gives back 0.
}

void LandscapeStore::drain(double budgetMs)
{
	std::vector<Done> done;
	{
		std::lock_guard<std::mutex> lock(m_shared->mutex);
		done.swap(m_shared->done);
	}
	if (done.empty()) return;
	const auto t0 = Clock::now();
	size_t i = 0;
	for (; i < done.size(); ++i)
	{
		// At least one tile per update, then while the budget lasts.
		if (i > 0 && msSince(t0) >= budgetMs) break;
		Done& d = done[i];
		const auto it = m_tiles.find(d.key);
		const bool mine = it != m_tiles.end() && it->second.ticket == d.ticket && it->second.state == Entry::State::Loading;
		// A shed tile's data coming back (shedData): the entry stays what it was, with its tile again.
		if (it != m_tiles.end() && it->second.ticket == d.ticket && it->second.state == Entry::State::Resident && it->second.reloading)
		{
			Entry& e = it->second;
			e.reloading = false;
			e.job = JobHandle();
			--m_reloading;
			if (d.kind == Done::Kind::Loaded && d.tile)
			{
				e.tile = std::move(d.tile);
				e.shed = false;
				m_residentBytes += e.tile->bytes();
				++m_stats.reloads;
			}
			else if (d.kind == Done::Kind::Failed) e.reloadFailed = true;   // not asked again; the tile is drawn, its readers wait
			continue;
		}
		if (d.kind == Done::Kind::Cancelled)
		{
			++m_stats.loadsCancelled;
			if (mine) dropEntry(it);
			continue;
		}
		if (!mine)
		{
			if (d.kind == Done::Kind::Loaded) ++m_stats.loadsDiscarded;
			continue;
		}
		if (d.kind == Done::Kind::Failed)
		{
			++m_stats.loadsFailed;
			if (it->second.unwanted) { dropEntry(it); continue; }
			--m_loading;
			++m_failed;
			it->second.state = Entry::State::Failed;
			it->second.job = JobHandle();
			continue;
		}
		if (it->second.unwanted || !m_keep.count(d.key))
		{
			++m_stats.loadsDiscarded;
			dropEntry(it);
			continue;
		}
		Entry& e = it->second;
		e.tile  = std::move(d.tile);
		e.state = Entry::State::Resident;
		e.serial = m_nextSerial++;
		e.job   = JobHandle();
		--m_loading;
		++m_resident;
		m_residentBytes += e.tile->bytes();
		++m_stats.loadsFinished;
	}
	if (i < done.size())
	{
		// Over budget: the rest go back in front of what arrived meanwhile.
		std::lock_guard<std::mutex> lock(m_shared->mutex);
		m_shared->done.insert(m_shared->done.begin(), std::make_move_iterator(done.begin() + static_cast<std::ptrdiff_t>(i)),
		                      std::make_move_iterator(done.end()));
	}
}

} // namespace HE
