#include "HorizonScene/LandscapeFarWater.h"

#include "HorizonScene/LandscapeTileTerrain.h"

#include <Diagnostics/Log.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>
#include <thread>
#include <unordered_map>

namespace HE
{

LandscapeFarWater::Tile LandscapeFarWater::readTile(const LandscapeTileSource& source, LandscapeTileKey key, int cells)
{
	Tile out;
	LandscapeTile t;
	const int w = source.geometry().wTexels, per = w / cells;
	if (!source.loadWater(key, t) || !t.hasWater() || t.waterCoverage.size() != static_cast<size_t>(w) * w) return out;

	out.owner.resize(static_cast<size_t>(cells) * cells);
	std::vector<std::pair<uint16_t, int>> count;   // body, wet texels of it in the cell
	for (int cz = 0; cz < cells; ++cz)
		for (int cx = 0; cx < cells; ++cx)
		{
			count.clear();
			for (int z = cz * per; z < (cz + 1) * per; ++z)
				for (int x = cx * per; x < (cx + 1) * per; ++x)
				{
					const size_t i = static_cast<size_t>(z) * w + x;
					const uint16_t id = t.waterCoverage[i] >= 128 ? t.waterOwner[i] : 0;   // the near sheet's contour is at half
					if (id == 0) continue;
					auto it = std::find_if(count.begin(), count.end(), [id](const auto& c) { return c.first == id; });
					if (it == count.end()) count.emplace_back(id, 1);
					else ++it->second;
				}
			if (count.empty()) continue;
			const auto most = std::max_element(count.begin(), count.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
			out.owner[static_cast<size_t>(cz) * cells + cx] = most->first;
			if (most->second < per * per) continue;
			auto it = std::find_if(out.full.begin(), out.full.end(), [&](const auto& f) { return f.first == most->first; });
			if (it == out.full.end()) out.full.emplace_back(most->first, uint16_t(1));
			else ++it->second;
		}
	if (std::all_of(out.owner.begin(), out.owner.end(), [&](uint16_t id) { return id == out.owner[0]; }))
	{
		out.owner.resize(out.owner[0] ? 1 : 0);
		out.owner.shrink_to_fit();
	}
	return out;
}

bool LandscapeFarWater::needed(const LandscapeTileSource& source)
{
	const int region = landscapeRegionTiles(source.geometry(), 2048.0f);   // LandscapeWater's
	return source.tilesX() > region || source.tilesZ() > region;
}

int LandscapeFarWater::cellsPerTile(const LandscapeGeometry& g)
{
	return static_cast<int>(std::bit_floor(static_cast<uint32_t>(std::clamp(g.tileM / kFarWaterCellM, 1.0f, static_cast<float>(g.wTexels)))));
}

std::vector<uint8_t> LandscapeFarWater::bakeMap(const LandscapeTileSource& source)
{
	std::vector<uint8_t> out;
	const LandscapeWaterTable* table = source.water();
	if (!table || table->bodies.empty() || !needed(source)) return out;
	const int tx = source.tilesX(), tz = source.tilesZ(), cells = cellsPerTile(source.geometry());
	std::vector<Tile> tiles(static_cast<size_t>(tx) * tz);
	parallel_for(tiles.size(), [&](size_t i) { tiles[i] = readTile(source, { static_cast<int>(i % tx), static_cast<int>(i / tx) }, cells); }, "LandscapeFarWater", 64);
	const auto put16 = [&](uint16_t v) { out.push_back(static_cast<uint8_t>(v)); out.push_back(static_cast<uint8_t>(v >> 8)); };
	for (const uint32_t v : { 1u, static_cast<uint32_t>(tx), static_cast<uint32_t>(tz), static_cast<uint32_t>(cells) }) { put16(static_cast<uint16_t>(v)); put16(static_cast<uint16_t>(v >> 16)); }
	for (const Tile& t : tiles)
	{
		put16(static_cast<uint16_t>(t.owner.size()));
		for (const uint16_t id : t.owner) put16(id);
		put16(static_cast<uint16_t>(t.full.size()));
		for (const auto& [id, n] : t.full) { put16(id); put16(n); }
	}
	return out;
}

bool LandscapeFarWater::readMap(const std::vector<uint8_t>& bytes, const LandscapeTileSource& source, std::vector<Tile>& out)
{
	size_t at = 0;
	bool ok = true;
	const auto get16 = [&]() -> uint16_t {
		if (at + 2 > bytes.size()) { ok = false; return 0; }
		at += 2;
		return static_cast<uint16_t>(bytes[at - 2] | (bytes[at - 1] << 8));
	};
	const auto get32 = [&] { const uint32_t lo = get16(); return lo | (static_cast<uint32_t>(get16()) << 16); };
	const uint32_t tx = static_cast<uint32_t>(source.tilesX()), tz = static_cast<uint32_t>(source.tilesZ()), cells = static_cast<uint32_t>(cellsPerTile(source.geometry()));
	out.clear();
	if (get32() != 1u || get32() != tx || get32() != tz || get32() != cells) return false;
	std::vector<Tile> tiles(static_cast<size_t>(tx) * tz);
	for (Tile& t : tiles)
	{
		const uint32_t n = get16();
		if (!ok || (n > 1 && n != cells * cells)) return false;
		t.owner.resize(n);
		for (uint16_t& id : t.owner) id = get16();
		const uint32_t m = get16();
		if (!ok || m > cells * cells) return false;
		t.full.resize(m);
		for (auto& [id, count] : t.full) { id = get16(); count = get16(); }
	}
	if (!ok || at != bytes.size()) return false;
	out = std::move(tiles);
	return true;
}

void LandscapeFarWater::clear()
{
	if (m_scan)
	{
		m_token.cancel();
		m_scan->closed.store(true);
		while (m_scan->running.load() > 0) std::this_thread::sleep_for(std::chrono::microseconds(200));   // a tile or so
		m_scan->source.reset();   // a row still in the queue holds the scan, and must not hold the pack's file with it
		m_scan.reset();
	}
	m_source.reset();
	m_tiles.clear();
	m_dirty.clear();
	m_levels.clear();
	m_table = nullptr;
	m_ready = false;
	m_revision = 0;
}

void LandscapeFarWater::tilesChanged(const std::vector<LandscapeTileKey>& keys)
{
	if (m_source) m_dirty.insert(m_dirty.end(), keys.begin(), keys.end());
}

void LandscapeFarWater::update(const std::shared_ptr<const LandscapeTileSource>& source, const LandscapeWaterTable* table)
{
	if (source != m_source) clear();
	if (!source || (!m_source && (!table || table->bodies.empty()))) return;
	const int tx = source->tilesX(), tz = source->tilesZ();
	if (!m_source)
	{
		if (!needed(*source)) return;
		m_source = source;
		m_cells = cellsPerTile(source->geometry());

		m_scan = std::make_shared<Scan>();
		const std::vector<uint8_t>* stored = source->farWaterMap();
		const bool have = stored && readMap(*stored, *source, m_scan->tiles);
		if (stored && !have) HE_LOG_WARN(World, "LandscapeFarWater: the pack's water map does not fit its world, reading the tiles instead");
		m_scan->source = source;
		m_scan->tiles.resize(static_cast<size_t>(tx) * tz);
		m_scan->rowsLeft.store(have ? 0 : tz);
		m_token = CancelToken::create();
		for (int z = 0; z < tz && !have; ++z)
		{
			JobDesc desc;
			desc.name = "LandscapeFarWater";
			desc.priority = JobPriority::Low;
			desc.kind = JobKind::Io;
			desc.cancel = m_token.child();
			(void)m_pool->scheduleFn([scan = m_scan, z, tx, cells = m_cells]() {
				scan->running.fetch_add(1);
				for (int x = 0; x < tx && !scan->closed.load(); ++x)
					scan->tiles[static_cast<size_t>(z) * tx + x] = readTile(*scan->source, { x, z }, cells);
				scan->rowsLeft.fetch_sub(1);
				scan->running.fetch_sub(1);
			}, std::move(desc));
		}
	}

	bool changed = false;
	if (!m_ready)
	{
		if (m_scan->rowsLeft.load() > 0) return;
		m_tiles = std::move(m_scan->tiles);
		m_scan.reset();
		m_ready = changed = true;
	}
	for (const LandscapeTileKey& k : m_dirty)
	{
		if (k.x < 0 || k.z < 0 || k.x >= tx || k.z >= tz) continue;
		Tile now = readTile(*m_source, k, m_cells);
		Tile& was = m_tiles[static_cast<size_t>(k.z) * tx + k.x];
		if (now == was) continue;
		was = std::move(now);
		changed = true;
	}
	m_dirty.clear();
	if (!changed && table == m_table) return;

	m_table = table;
	const std::map<uint16_t, float> before = m_levels;
	refreshLevels();
	if (changed || before != m_levels) m_revision = m_nextRevision++;
}

void LandscapeFarWater::refreshLevels()
{
	m_levels.clear();
	if (!m_table) return;
	std::unordered_map<uint16_t, size_t> full;
	for (const Tile& t : m_tiles)
		for (const auto& [id, n] : t.full) full[id] += n;
	for (const LandscapeWaterBody& b : m_table->bodies)
		if (const auto it = full.find(b.id); !b.stream && it != full.end() && it->second >= kFarWaterMinCells) m_levels[b.id] = b.level;
}

bool LandscapeFarWater::blockMesh(int blockX, int blockZ, const LandscapeFarWaterHole& hole, StaticMeshAsset& out, glm::dvec3& centre) const
{
	out = StaticMeshAsset{};
	if (!m_ready || m_levels.empty()) return false;
	const int C = m_cells, N = kFarWaterBlockTiles * C, tx = m_source->tilesX(), tz = m_source->tilesZ();
	const int tileX0 = blockX * kFarWaterBlockTiles, tileZ0 = blockZ * kFarWaterBlockTiles;

	// Each tile's water as the largest squares of one body (a quadtree of its cells). The tiles around the block too, for their corners on
	// its border: a square that meets smaller ones has to have their corners in its own outline, or the two edges do not close.
	struct Square { int x, z, size; uint16_t id; };
	std::vector<Square> squares;
	std::vector<uint8_t> corner(static_cast<size_t>(N + 1) * (N + 1), 0);
	const auto mark = [&](int x, int z) { if (x >= 0 && z >= 0 && x <= N && z <= N) corner[static_cast<size_t>(z) * (N + 1) + x] = 1; };
	for (int j = -1; j <= kFarWaterBlockTiles; ++j)
		for (int i = -1; i <= kFarWaterBlockTiles; ++i)
		{
			const int wx = tileX0 + i, wz = tileZ0 + j;
			if (wx < 0 || wz < 0 || wx >= tx || wz >= tz || hole.contains(wx, wz)) continue;
			const Tile& t = m_tiles[static_cast<size_t>(wz) * tx + wx];
			if (t.owner.empty()) continue;
			const bool inside = i >= 0 && j >= 0 && i < kFarWaterBlockTiles && j < kFarWaterBlockTiles;
			const auto idAt = [&](int x, int z) -> uint16_t {
				const uint16_t id = t.owner.size() == 1 ? t.owner[0] : t.owner[static_cast<size_t>(z) * C + x];
				return m_levels.count(id) ? id : uint16_t(0);
			};
			const auto split = [&](const auto& self, int x, int z, int size) -> void {
				const uint16_t id = idAt(x, z);
				bool one = true;
				if (t.owner.size() > 1)
					for (int b = 0; b < size && one; ++b)
						for (int a = 0; a < size && one; ++a) one = idAt(x + a, z + b) == id;
				if (!one)
				{
					const int h = size / 2;
					self(self, x, z, h); self(self, x + h, z, h); self(self, x, z + h, h); self(self, x + h, z + h, h);
					return;
				}
				if (id == 0) return;
				const int bx = i * C + x, bz = j * C + z;
				mark(bx, bz); mark(bx + size, bz); mark(bx, bz + size); mark(bx + size, bz + size);
				if (inside) squares.push_back({ bx, bz, size, id });
			};
			split(split, 0, 0, C);
		}
	if (squares.empty()) return false;

	const double tileM = m_source->geometry().tileM, cellM = tileM / C, half = N * cellM * 0.5;
	centre = { tileX0 * tileM + half, 0.0, tileZ0 * tileM + half };
	out.type = AssetType::StaticMesh;
	out.name = "far_water";
	out.path = "mem://far_water";
	float yMin = 1e30f, yMax = -1e30f;
	int   xMin = N, xMax = 0, zMin = N, zMax = 0;
	std::unordered_map<uint64_t, uint32_t> index;   // (body, grid point) -> vertex: squares of one body share theirs
	const auto vertex = [&](int x, int z, uint16_t id) {
		const auto [it, made] = index.try_emplace((static_cast<uint64_t>(id) << 32) | (static_cast<uint64_t>(z) * (N + 1) + x), static_cast<uint32_t>(out.vertices.size() / 3));
		if (made)
		{
			const float y = m_levels.at(id);
			out.vertices.insert(out.vertices.end(), { static_cast<float>(x * cellM - half), y, static_cast<float>(z * cellM - half) });
			out.normals.insert(out.normals.end(), { 0.0f, 1.0f, 0.0f });   // no tilt: deep water (kShoreNormalGain)
			out.uvs.insert(out.uvs.end(), { static_cast<float>(centre.x + x * cellM - half), static_cast<float>(centre.z + z * cellM - half) });
			yMin = std::min(yMin, y); yMax = std::max(yMax, y);
			xMin = std::min(xMin, x); xMax = std::max(xMax, x);
			zMin = std::min(zMin, z); zMax = std::max(zMax, z);
		}
		return it->second;
	};
	std::vector<uint32_t> ring;
	for (const Square& q : squares)
	{
		// The outline, turning so that the triangles face up.
		ring.clear();
		const auto side = [&](int x, int z, int dx, int dz) {
			for (int k = 0; k < q.size; ++k)
				if (corner[static_cast<size_t>(z + dz * k) * (N + 1) + x + dx * k]) ring.push_back(vertex(x + dx * k, z + dz * k, q.id));
		};
		side(q.x, q.z, 0, 1);
		side(q.x, q.z + q.size, 1, 0);
		side(q.x + q.size, q.z + q.size, 0, -1);
		side(q.x + q.size, q.z, -1, 0);
		if (ring.size() == 4) { out.indices.insert(out.indices.end(), { ring[0], ring[1], ring[2], ring[0], ring[2], ring[3] }); continue; }
		const uint32_t mid = vertex(q.x + q.size / 2, q.z + q.size / 2, q.id);   // more than four: the square is at least two cells wide
		for (size_t k = 0; k < ring.size(); ++k) out.indices.insert(out.indices.end(), { mid, ring[k], ring[(k + 1) % ring.size()] });
	}
	const float lo[3] = { static_cast<float>(xMin * cellM - half), yMin - 0.05f, static_cast<float>(zMin * cellM - half) };   // a hair of thickness, as buildSurface
	const float hi[3] = { static_cast<float>(xMax * cellM - half), yMax + 0.05f, static_cast<float>(zMax * cellM - half) };
	std::memcpy(out.boundsMin, lo, sizeof(lo));
	std::memcpy(out.boundsMax, hi, sizeof(hi));
	return true;
}

} // namespace HE
