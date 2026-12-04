#include "HorizonScene/LandscapeGi.h"

#include <Diagnostics/Log.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace HE
{
namespace
{
int clampi(int v, int lo, int hi) { return std::max(lo, std::min(v, hi)); }
} // namespace

LandscapeGi::LandscapeGi(LandscapeGiConfig config, ThreadPool* pool)
    : m_config(config), m_pool(pool ? pool : &globalPool()), m_shared(std::make_shared<Shared>()), m_token(CancelToken::create())
{
}

LandscapeGi::~LandscapeGi()
{
	m_shared->closed.store(true);
	quiesce();
}

void LandscapeGi::quiesce()
{
	m_token.cancel();
	m_job.cancel();
	const auto t0 = std::chrono::steady_clock::now();
	while (m_shared->running.load() > 0)
	{
		if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() > 5000.0)
		{
			HE_LOG_WARN(World, "LandscapeGi: a clipmap build is still running after 5 s");
			break;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
}

void LandscapeGi::clear()
{
	quiesce();
	m_token = CancelToken::create();
	m_job = JobHandle();
	m_hf = LandscapeGiHeightfield{};
	m_far = LandscapeGiHeightfield{};
	m_farOf = nullptr;
	m_lastOrigin = { -1, -1 };
	m_lastN = 0;
	m_building = false;
	m_wantOrigin = { -1, -1 };
	m_wantN = 0;
	std::lock_guard<std::mutex> lock(m_shared->mutex);
	m_shared->done.clear();
}

void LandscapeGi::update(const LandscapeStore& store, const glm::dvec3& camera, const LandscapeTileTerrainParams& params)
{
	// 1. a finished clipmap replaces the current one, if it is still the one asked for
	std::vector<Result> done;
	{
		std::lock_guard<std::mutex> lock(m_shared->mutex);
		done.swap(m_shared->done);
	}
	for (Result& r : done)
	{
		if (m_building && r.ticket == m_ticket)
		{
			m_building = false;   // the build the clipmap in flight was waiting for is over, whatever it brought
			if (r.ok)
			{
				m_hf = std::move(r.hf);
				m_lastOrigin = m_wantOrigin;
				m_lastN = m_wantN;
				++m_stats.finished;
			}
			// A build that could not make a terrain of its tiles leaves the old clipmap (one frame
			// behind rather than dark); m_wantOrigin already names it, so it is not retried every frame.
		}
		else ++m_stats.discarded;
	}
	m_stats.building = m_building;

	const LandscapeTileSource& src = store.source();
	const double tileM = src.geometry().tileM;
	// tilesPerSide counts 512 m tiles: smaller tiles cover the same ground with more of them. A TerrainComponent holds
	// kTerrainMaxResolution samples a side, so tiles finer than 2 m are read at the mip that fits: the window keeps its 2 km.
	const int n = std::min({ landscapeRegionTiles(src.geometry(), static_cast<float>(m_config.tilesPerSide) * 512.0f), src.tilesX(), src.tilesZ() });
	if (n < 1) return;
	const int level = landscapeRegionLevel(src.geometry(), n);
	const int cx = clampi(static_cast<int>(std::floor(camera.x / tileM)), 0, src.tilesX() - 1);
	const int cz = clampi(static_cast<int>(std::floor(camera.z / tileM)), 0, src.tilesZ() - 1);
	const LandscapeTileKey desired{ clampi(cx - n / 2, 0, src.tilesX() - n), clampi(cz - n / 2, 0, src.tilesZ() - n) };

	// 2. where the window should be: where it is, until the camera leaves its inner tiles (half a
	// kilometre of play either way at n = 4) — the same hysteresis LandscapeWater uses for its region.
	const bool have = m_building || m_hf.active();
	const LandscapeTileKey current = m_building ? m_wantOrigin : (m_hf.active() ? m_lastOrigin : LandscapeTileKey{ -1, -1 });
	const int currentN = m_building ? m_wantN : (m_hf.active() ? m_lastN : 0);
	bool inner = false;
	if (have && currentN == n && n >= 3)
		inner = cx >= current.x + 1 && cx <= current.x + n - 2 && cz >= current.z + 1 && cz <= current.z + n - 2;
	LandscapeTileKey target = desired;
	if (have && currentN == n && (inner || desired == current)) target = current;
	if (have && target == current && currentN == n) return;   // nothing to do: the clipmap (built or in flight) is the right one

	// 3. start the build for `target`, if every tile of it is in memory
	std::vector<std::shared_ptr<const LandscapeTile>> tiles(static_cast<size_t>(n) * n);
	for (int j = 0; j < n; ++j)
		for (int i = 0; i < n; ++i)
		{
			tiles[static_cast<size_t>(j) * n + i] = store.tile({ target.x + i, target.z + j });
			if (!tiles[static_cast<size_t>(j) * n + i]) { ++m_stats.deferred; return; }
		}

	m_job.cancel();   // a build for an older window that has not started never does
	m_ticket = m_nextVersion++;
	m_wantOrigin = target;
	m_wantN = n;
	m_building = true;
	m_stats.building = true;
	++m_stats.started;

	const uint64_t ticket = m_ticket;
	const uint64_t version = ticket;
	std::shared_ptr<Shared> shared = m_shared;
	JobDesc desc;
	desc.name = "LandscapeGiHeightfield";
	desc.priority = JobPriority::Low;
	desc.cancel = m_token.child();
	m_job = m_pool->scheduleFn([shared, tiles, params, target, n, level, ticket, version]() mutable {
		shared->running.fetch_add(1);
		Result out; out.ticket = ticket;
		if (!shared->closed.load())
		{
			LandscapeRegionTerrain rt;
			const auto tileAt = [&](LandscapeTileKey k) -> std::shared_ptr<const LandscapeTile> {
				const int i = k.x - target.x, j = k.z - target.z;
				return (i >= 0 && j >= 0 && i < n && j < n) ? tiles[static_cast<size_t>(j) * n + i] : nullptr;
			};
			if (landscapeRegionTerrain(tileAt, target, n, params, nullptr, rt, level))
			{
				LandscapeGiHeightfield hf;
				hf.res = rt.terrain.resolution;
				hf.data = std::make_shared<const std::vector<float>>(std::move(rt.terrain.sculptHeights));
				hf.version = version;
				hf.centreAbsolute = rt.centre;
				hf.sizeX = rt.terrain.sizeX;
				hf.sizeZ = rt.terrain.sizeZ;
				out.hf = std::move(hf);
				out.ok = true;
			}
		}
		tiles.clear();   // the clipmap keeps only the flattened heights; the tiles are the store's
		{
			std::lock_guard<std::mutex> lock(shared->mutex);
			shared->done.push_back(std::move(out));
		}
		shared->running.fetch_sub(1);
	}, std::move(desc));
}

bool landscapeGiFarHeightfield(const LandscapeCoarseWorld& c, LandscapeTileKey windowTile, int originX, int originZ, int cells,
                               const LandscapeTileTerrainParams& params, LandscapeGiHeightfield& out)
{
	if (!c.valid() || cells < 2 || originX < 0 || originZ < 0) return false;
	const LandscapeGrid16& g = c.heights[0];
	if (originX + cells >= g.w || originZ + cells >= g.h) return false;
	const size_t res = static_cast<size_t>(cells) + 1;
	std::vector<float> h(res * res);
	const float k = params.heightScaleM / 65535.0f;
	for (size_t j = 0; j < res; ++j)
	{
		const uint16_t* row = &g.v[(static_cast<size_t>(originZ) + j) * static_cast<size_t>(g.w) + static_cast<size_t>(originX)];
		for (size_t i = 0; i < res; ++i) h[j * res + i] = params.heightMinM + static_cast<float>(row[i]) * k;
	}
	const double cell = static_cast<double>(c.cellM(0));
	out.res = static_cast<uint32_t>(res);
	out.data = std::make_shared<const std::vector<float>>(std::move(h));
	out.centreAbsolute = { (static_cast<double>(windowTile.x) * c.cellsPerTile + originX + cells * 0.5) * cell, 0.0,
	                       (static_cast<double>(windowTile.z) * c.cellsPerTile + originZ + cells * 0.5) * cell };
	out.sizeX = out.sizeZ = static_cast<float>(cells * cell);
	return true;
}

void LandscapeGi::updateFar(const LandscapeCoarseWorld* c, LandscapeTileKey windowTile, uint64_t revision, const glm::dvec3& camera,
                            const LandscapeTileTerrainParams& params)
{
	const int cells = c && c->valid() ? std::min({ m_config.farCells, c->heights[0].w - 1, c->heights[0].h - 1 }) : 0;
	if (cells < 2) { m_far = LandscapeGiHeightfield{}; m_farOf = nullptr; return; }
	const LandscapeGrid16& g = c->heights[0];
	const double cell = static_cast<double>(c->cellM(0));
	// The camera on grid 0.
	const double cx = camera.x / cell - static_cast<double>(windowTile.x) * c->cellsPerTile;
	const double cz = camera.z / cell - static_cast<double>(windowTile.z) * c->cellsPerTile;
	const bool same = m_far.active() && m_farOf == c && m_farWindow == windowTile && static_cast<int>(m_far.res) == cells + 1;
	// Where it is, until the camera leaves its inner half: a move makes a backend build its mesh again.
	if (same && std::abs(cx - (m_farX + cells * 0.5)) <= cells * 0.25 && std::abs(cz - (m_farZ + cells * 0.5)) <= cells * 0.25)
	{
		if (revision == m_farRevision) return;
	}
	else
	{
		// In whole tiles, as the clipmap moves.
		const int step = std::max(1, c->cellsPerTile);
		m_farX = clampi(static_cast<int>(std::floor((cx - cells * 0.5) / step + 0.5)) * step, 0, g.w - 1 - cells);
		m_farZ = clampi(static_cast<int>(std::floor((cz - cells * 0.5) / step + 0.5)) * step, 0, g.h - 1 - cells);
	}
	LandscapeGiHeightfield hf;
	if (!landscapeGiFarHeightfield(*c, windowTile, m_farX, m_farZ, cells, params, hf)) { m_far = LandscapeGiHeightfield{}; m_farOf = nullptr; return; }
	hf.version = m_nextVersion++;
	m_far = std::move(hf);
	m_farOf = c;
	m_farWindow = windowTile;
	m_farRevision = revision;
}

} // namespace HE
