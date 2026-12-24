#include "HorizonScene/LandscapeSource.h"
#include "HorizonScene/TerrainMeshGenerator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <random>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

namespace HE
{
namespace
{
void put16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
void put64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }
uint64_t get64(const uint8_t* p) { return static_cast<uint64_t>(get32(p)) | (static_cast<uint64_t>(get32(p + 4)) << 32); }

bool inWorld(const LandscapeTileSource& s, LandscapeTileKey k) { return k.x >= 0 && k.z >= 0 && k.x < s.tilesX() && k.z < s.tilesZ(); }

// A tail section at `pos`: the bytes, then the 20-byte trailer that names them. Returns what was written.
uint64_t writeTail(std::ofstream& out, uint64_t pos, const std::vector<uint8_t>& bytes, uint32_t magic)
{
	uint8_t trailer[kLandscapePackHlodTrailerBytes];
	put64(trailer, pos);
	put64(trailer + 8, bytes.size());
	put32(trailer + 16, magic);
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	out.write(reinterpret_cast<const char*>(trailer), sizeof(trailer));
	return bytes.size() + sizeof(trailer);
}
} // namespace

// ── coarse world ─────────────────────────────────────────────────────────────
LandscapeCoarseLayout LandscapeCoarseLayout::forGeometry(const LandscapeGeometry& g, int firstCoarseLevel)
{
	LandscapeCoarseLayout l;
	l.heightLevel = std::clamp(firstCoarseLevel, 0, std::max(0, g.heightLevels() - 1));
	l.weightLevel = std::max(0, g.weightLevels() - 1);
	return l;
}

LandscapeCoarseSample landscapeCoarseSampleOf(const LandscapeTile& tile, const LandscapeCoarseLayout& layout)
{
	LandscapeCoarseSample s;
	if (layout.heightLevel < static_cast<int>(tile.heights.size())) s.heights = tile.heights[layout.heightLevel];
	if (layout.weightLevel < static_cast<int>(tile.weights.size())) s.weights = tile.weights[layout.weightLevel];
	return s;
}

namespace
{
void initCoarse(LandscapeCoarseWorld& c, const LandscapeGeometry& g, int tilesX, int tilesZ, const LandscapeCoarseLayout& layout)
{
	c = LandscapeCoarseWorld{};
	c.tilesX = tilesX;
	c.tilesZ = tilesZ;
	c.tileM = g.tileM;
	c.heightLevel = layout.heightLevel;
	c.cellsPerTile = g.hCells >> layout.heightLevel;
	c.weightLevel = layout.weightLevel;
	c.texelsPerTile = g.wTexels >> layout.weightLevel;
	c.channels = g.channels;
	LandscapeGrid16 g0;
	g0.w = tilesX * c.cellsPerTile + 1;
	g0.h = tilesZ * c.cellsPerTile + 1;
	g0.v.assign(static_cast<size_t>(g0.w) * g0.h, 0);
	c.heights.push_back(std::move(g0));
	c.weightsW = tilesX * c.texelsPerTile;
	c.weightsH = tilesZ * c.texelsPerTile;
	c.weights.assign(static_cast<size_t>(c.weightsW) * c.weightsH * c.channels, 0);
}

// Lays one tile's share into grid 0 and the weights. Edge samples are shared with the neighbour (identical values).
void placeCoarse(LandscapeCoarseWorld& c, LandscapeTileKey key, const LandscapeCoarseSample& s)
{
	const int n = c.cellsPerTile + 1;
	LandscapeGrid16& g0 = c.heights[0];
	if (s.heights.size() == static_cast<size_t>(n) * n)
		for (int z = 0; z < n; ++z)
			for (int x = 0; x < n; ++x)
				g0.v[static_cast<size_t>(key.z * c.cellsPerTile + z) * g0.w + key.x * c.cellsPerTile + x] = s.heights[static_cast<size_t>(z) * n + x];
	const int t = c.texelsPerTile, C = c.channels;
	if (s.weights.size() == static_cast<size_t>(t) * t * C)
		for (int z = 0; z < t; ++z)
			std::memcpy(&c.weights[(static_cast<size_t>(key.z * t + z) * c.weightsW + key.x * t) * C], &s.weights[static_cast<size_t>(z) * t * C], static_cast<size_t>(t) * C);
}

// The grids above grid 0: point-sampled by 2 each, one per quadtree level the world has, down to a few samples (about 26 MB
// in all for 100 km). The quadtree draws levels up to its top one; each needs a grid of its own cell size.
void buildCoarseChain(LandscapeCoarseWorld& c)
{
	c.heights.resize(1);
	for (;;)
	{
		const LandscapeGrid16& src = c.heights.back();
		LandscapeGrid16 dst;
		dst.w = (src.w - 1) / 2 + 1;
		dst.h = (src.h - 1) / 2 + 1;
		if (dst.w < 2 || dst.h < 2) break;
		dst.v.resize(static_cast<size_t>(dst.w) * dst.h);
		for (int z = 0; z < dst.h; ++z)
			for (int x = 0; x < dst.w; ++x) dst.v[static_cast<size_t>(z) * dst.w + x] = src.at(2 * x, 2 * z);
		c.heights.push_back(std::move(dst));
	}
}
} // namespace

LandscapeCoarseWorld landscapeCoarseCrop(const LandscapeCoarseWorld& c, LandscapeTileKey origin, int tilesX, int tilesZ)
{
	LandscapeCoarseWorld out;
	if (!c.valid()) return out;
	origin.x = std::clamp(origin.x, 0, std::max(0, c.tilesX - 1));
	origin.z = std::clamp(origin.z, 0, std::max(0, c.tilesZ - 1));
	tilesX = std::clamp(tilesX, 1, c.tilesX - origin.x);
	tilesZ = std::clamp(tilesZ, 1, c.tilesZ - origin.z);
	out.tilesX = tilesX;
	out.tilesZ = tilesZ;
	out.tileM = c.tileM;
	out.heightLevel = c.heightLevel;
	out.cellsPerTile = c.cellsPerTile;
	out.weightLevel = c.weightLevel;
	out.texelsPerTile = c.texelsPerTile;
	out.channels = c.channels;
	const LandscapeGrid16& src = c.heights[0];
	LandscapeGrid16 g0;
	g0.w = tilesX * c.cellsPerTile + 1;
	g0.h = tilesZ * c.cellsPerTile + 1;
	g0.v.resize(static_cast<size_t>(g0.w) * g0.h);
	for (int z = 0; z < g0.h; ++z)
		std::memcpy(&g0.v[static_cast<size_t>(z) * g0.w],
		            &src.v[static_cast<size_t>(origin.z * c.cellsPerTile + z) * src.w + static_cast<size_t>(origin.x * c.cellsPerTile)],
		            static_cast<size_t>(g0.w) * sizeof(uint16_t));
	out.heights.push_back(std::move(g0));
	out.weightsW = tilesX * c.texelsPerTile;
	out.weightsH = tilesZ * c.texelsPerTile;
	const size_t row = static_cast<size_t>(out.weightsW) * static_cast<size_t>(c.channels);
	out.weights.resize(row * static_cast<size_t>(out.weightsH));
	if (c.weights.size() == static_cast<size_t>(c.weightsW) * c.weightsH * c.channels)
		for (int z = 0; z < out.weightsH; ++z)
			std::memcpy(&out.weights[static_cast<size_t>(z) * row],
			            &c.weights[(static_cast<size_t>(origin.z * c.texelsPerTile + z) * c.weightsW + static_cast<size_t>(origin.x * c.texelsPerTile)) * c.channels], row);
	buildCoarseChain(out);
	return out;
}

std::shared_ptr<const LandscapeCoarseWorld> LandscapeTileSource::coarseWindow(LandscapeTileKey origin, int tx, int tz) const
{
	const LandscapeCoarseWorld* c = coarse();
	if (!c || !c->valid()) return nullptr;
	// The whole world: the source's own, not a copy (it lives as long as the source, which the caller holds).
	if (origin.x == 0 && origin.z == 0 && tx >= c->tilesX && tz >= c->tilesZ) return std::shared_ptr<const LandscapeCoarseWorld>(c, [](const LandscapeCoarseWorld*) {});
	return std::make_shared<const LandscapeCoarseWorld>(landscapeCoarseCrop(*c, origin, tx, tz));
}

void landscapeCoarsePatch(LandscapeCoarseWorld& coarse,const std::vector<std::pair<LandscapeTileKey, std::shared_ptr<const LandscapeTile>>>& tiles)
{
	if (!coarse.valid()) return;
	const LandscapeCoarseLayout layout{ coarse.heightLevel, coarse.weightLevel };
	bool any = false;
	for (const auto& [key, tile] : tiles)
	{
		if (!tile || key.x < 0 || key.z < 0 || key.x >= coarse.tilesX || key.z >= coarse.tilesZ) continue;
		placeCoarse(coarse, key, landscapeCoarseSampleOf(*tile, layout));
		any = true;
	}
	// shortcut: the whole chain again (a few ms for 100 km), patch the touched cells of each grid when edits get frequent.
	if (any) buildCoarseChain(coarse);
}

const LandscapeCoarseWorld* ProceduralLandscapeSource::coarse() const
{
	std::call_once(m_coarseOnce, [this] {
		const LandscapeCoarseLayout layout = LandscapeCoarseLayout::forGeometry(m_p.geometry, landscapeFirstCoarseLevel(m_p.geometry));
		initCoarse(m_coarse, m_p.geometry, m_p.tilesX, m_p.tilesZ, layout);
		for (int z = 0; z < m_p.tilesZ; ++z)
			for (int x = 0; x < m_p.tilesX; ++x) placeCoarse(m_coarse, { x, z }, landscapeCoarseSampleOf(generate({ x, z }), layout));
		buildCoarseChain(m_coarse);
	});
	return &m_coarse;
}

// ── Procedural ───────────────────────────────────────────────────────────────
ProceduralLandscapeSource::ProceduralLandscapeSource(ProceduralLandscapeParams p) : m_p(p)
{
	if (m_p.seaLevelM > -1.0e8f)
	{
		LandscapeWaterBody sea;
		sea.id = 1;
		sea.level = m_p.seaLevelM;
		m_water.bodies.push_back(sea);
	}
}

LandscapeTile ProceduralLandscapeSource::generate(LandscapeTileKey key) const
{
	const LandscapeGeometry& g = m_p.geometry;
	LandscapeTile t;
	t.geometry = g;
	const double worldM = static_cast<double>(std::max(m_p.tilesX, m_p.tilesZ)) * g.tileM;
	const double x0 = key.x * static_cast<double>(g.tileM), z0 = key.z * static_cast<double>(g.tileM);
	const double rasterH = g.tileM / g.hCells, rasterW = g.tileM / g.wTexels;
	const auto fbmAt = [&](double wx, double wz, int seed, int octaves, float freq) {
		return terrainFbm(seed, static_cast<float>(wx / worldM), static_cast<float>(wz / worldM), octaves, freq, 2.0f, 0.5f);
	};

	const int n = g.heightDim(0);
	std::vector<uint16_t> h0(static_cast<size_t>(n) * n);
	std::mt19937 rng(static_cast<uint32_t>(key.x * 73856093u ^ key.z * 19349663u));
	for (int z = 0; z < n; ++z)
		for (int x = 0; x < n; ++x)
		{
			const float f = fbmAt(x0 + x * rasterH, z0 + z * rasterH, m_p.seed, m_p.octaves, m_p.baseFrequency);
			int v = static_cast<int>(std::lround(f * 65535.0f));
			if (m_p.roughLsb > 0) v += static_cast<int>(rng() % (2u * m_p.roughLsb + 1u)) - m_p.roughLsb;
			h0[static_cast<size_t>(z) * n + x] = static_cast<uint16_t>(std::clamp(v, 0, 65535));
		}
	t.heights.push_back(std::move(h0));

	// Weights: height bands x slope x per-layer noise, normalised to 255.
	const int W = g.wTexels, C = g.channels, step = std::max(1, static_cast<int>(std::lround(rasterW / rasterH)));
	std::vector<uint8_t> w0(static_cast<size_t>(W) * W * C);
	std::vector<float>   s(C);
	const auto& H = t.heights[0];
	for (int z = 0; z < W; ++z)
		for (int x = 0; x < W; ++x)
		{
			const int hx = std::min(x * step, n - 1), hz = std::min(z * step, n - 1);
			const int hx1 = std::min(hx + 1, n - 1), hz1 = std::min(hz + 1, n - 1);
			const float hv = H[static_cast<size_t>(hz) * n + hx] / 65535.0f;
			const float dx = (H[static_cast<size_t>(hz) * n + hx1] - H[static_cast<size_t>(hz) * n + hx]) / 65535.0f;
			const float dz = (H[static_cast<size_t>(hz1) * n + hx] - H[static_cast<size_t>(hz) * n + hx]) / 65535.0f;
			const float slope = std::min(1.0f, std::sqrt(dx * dx + dz * dz) * m_p.heightScale / static_cast<float>(rasterH));
			float sum = 0.0f;
			for (int k = 0; k < C; ++k)
			{
				const float center = (k + 0.5f) / C;
				const float band   = std::max(0.0f, 1.0f - std::abs(hv - center) * C * 0.7f);
				const float nz     = fbmAt(x0 + x * rasterW, z0 + z * rasterW, 100 + k, 3, 400.0f);
				s[k] = band * (k % 3 == 0 ? 1.0f - slope : 0.4f + 0.6f * slope) + 0.25f * nz;
				sum += s[k];
			}
			int acc = 0, best = 0;
			uint8_t* p = &w0[(static_cast<size_t>(z) * W + x) * C];
			for (int k = 0; k < C; ++k)
			{
				p[k] = static_cast<uint8_t>(std::lround(255.0f * s[k] / std::max(sum, 1e-6f)));
				acc += p[k];
				if (p[k] > p[best]) best = k;
			}
			p[best] = static_cast<uint8_t>(std::clamp(p[best] + 255 - acc, 0, 255));
		}
	t.weights.push_back(std::move(w0));
	if (m_p.seaLevelM > -1.0e8f)
	{
		// A cell is water where the ground at its corner (the sample the weights use for it too) is below the sea. Heights are in metres from 0 (heightRange).
		t.waterCoverage.assign(static_cast<size_t>(W) * W, 0);
		t.waterOwner.assign(static_cast<size_t>(W) * W, 0);
		for (int z = 0; z < W; ++z)
			for (int x = 0; x < W; ++x)
			{
				const int hx = std::min(x * step, n - 1), hz = std::min(z * step, n - 1);
				const float metres = H[static_cast<size_t>(hz) * n + hx] / 65535.0f * m_p.heightScale;
				if (metres < m_p.seaLevelM) { t.waterCoverage[static_cast<size_t>(z) * W + x] = 255; t.waterOwner[static_cast<size_t>(z) * W + x] = 1; }
			}
	}
	t.buildMips();
	return t;
}

bool ProceduralLandscapeSource::load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const
{
	if (!inWorld(*this, key) || !m_p.geometry.valid()) return false;
	out = generate(key);
	if (maxLevels >= 0)
	{
		out.heights.resize(std::min<size_t>(out.heights.size(), static_cast<size_t>(maxLevels)));
		out.weights.resize(std::min<size_t>(out.weights.size(), static_cast<size_t>(maxLevels)));
	}
	return true;
}

// ── Pack writer ──────────────────────────────────────────────────────────────
LandscapePackWriter::~LandscapePackWriter()
{
	if (m_open) m_out.close();
}

bool LandscapePackWriter::begin(const std::string& path, const LandscapeGeometry& geometry, int tilesX, int tilesZ, int firstCoarseLevel,
                                float heightMinM, float heightScaleM)
{
	m_heightMinM = heightMinM;
	m_heightScaleM = heightScaleM;
	if (!geometry.valid() || tilesX <= 0 || tilesZ <= 0) return false;
	m_geometry = geometry;
	m_tilesX = tilesX;
	m_tilesZ = tilesZ;
	const size_t n = static_cast<size_t>(tilesX) * tilesZ;
	m_offset.assign(n, 0);
	m_size.assign(n, 0);
	m_written = 0;
	m_withCoarse = firstCoarseLevel >= 0;
	if (m_withCoarse)
	{
		m_layout = LandscapeCoarseLayout::forGeometry(geometry, firstCoarseLevel);
		initCoarse(m_coarse, geometry, tilesX, tilesZ, m_layout);
		m_coarseSeen.assign(n, 0);
	}
	m_out.open(path, std::ios::binary | std::ios::trunc);
	if (!m_out) return false;
	m_open = true;
	// The header and the index are written by finish(); leave their room now.
	const uint64_t room = kLandscapePackHeaderBytes + n * kLandscapePackIndexEntryBytes;
	std::vector<char> zeros(1 << 16, 0);
	for (uint64_t left = room; left;)
	{
		const size_t c = static_cast<size_t>(std::min<uint64_t>(left, zeros.size()));
		m_out.write(zeros.data(), static_cast<std::streamsize>(c));
		left -= c;
	}
	m_pos = room;
	return static_cast<bool>(m_out);
}

bool LandscapePackWriter::add(LandscapeTileKey key, const std::vector<uint8_t>& blob, const LandscapeCoarseSample* coarse)
{
	if (!m_open || key.x < 0 || key.z < 0 || key.x >= m_tilesX || key.z >= m_tilesZ || blob.empty() || blob.size() > 0xFFFFFFFFull) return false;
	LandscapeGeometry g;
	if (!peekLandscapeTile(blob.data(), blob.size(), g) || g != m_geometry) return false;
	const size_t idx = static_cast<size_t>(key.z) * m_tilesX + key.x;
	if (m_size[idx] != 0) return false;   // each tile once
	if (m_withCoarse)
	{
		LandscapeCoarseSample own;
		if (!coarse)
		{
			LandscapeTile t;
			if (!decodeLandscapeTile(blob.data(), blob.size(), t)) return false;
			own = landscapeCoarseSampleOf(t, m_layout);
			coarse = &own;
		}
		placeCoarse(m_coarse, key, *coarse);
		m_coarseSeen[idx] = 1;
	}
	m_out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
	m_offset[idx] = m_pos;
	m_size[idx]   = static_cast<uint32_t>(blob.size());
	m_pos += blob.size();
	++m_written;
	return static_cast<bool>(m_out);
}

bool LandscapePackWriter::finish()
{
	if (!m_open) return false;
	uint64_t coarseOffset = 0;
	uint32_t heightSize = 0, weightSize = 0;
	// A world larger than a render window keeps its coarse world in regions (below, after the water table), read window by window;
	// a smaller one keeps it whole, as every pack before did.
	const int regionTiles = !m_withCoarse ? 0 : m_coarseRegionTiles >= 0 ? m_coarseRegionTiles
	                        : (m_tilesX > kLandscapePackWholeCoarseMaxTiles || m_tilesZ > kLandscapePackWholeCoarseMaxTiles) ? kLandscapeCoarseRegionTiles : 0;
	if (m_withCoarse && regionTiles == 0)
	{
		const auto hb = encodeLandscapeHeightGrid(m_coarse.heights[0].v, m_coarse.heights[0].w, m_coarse.heights[0].h);
		const auto wb = encodeLandscapeWeightGrid(m_coarse.weights, m_coarse.weightsW, m_coarse.weightsH, m_coarse.channels);
		if (hb.empty() || wb.empty()) return false;
		coarseOffset = m_pos;
		heightSize = static_cast<uint32_t>(hb.size());
		weightSize = static_cast<uint32_t>(wb.size());
		m_out.write(reinterpret_cast<const char*>(hb.data()), static_cast<std::streamsize>(hb.size()));
		m_out.write(reinterpret_cast<const char*>(wb.data()), static_cast<std::streamsize>(wb.size()));
		m_pos += hb.size() + wb.size();
	}
	uint64_t waterOffset = 0;
	if (m_hasWater)
	{
		const std::vector<uint8_t> tb = encodeLandscapeWaterTable(m_water);
		waterOffset = m_pos;
		m_out.write(reinterpret_cast<const char*>(tb.data()), static_cast<std::streamsize>(tb.size()));
		m_pos += tb.size();
	}
	// The coarse world in regions (LandscapeSource.h, "Pack file"): a 20-byte head, the index, then each region's two grid blobs, written
	// as they are encoded (the section can be gigabytes) and the index filled in afterwards.
	if (regionTiles > 0)
	{
		const int rxN = (m_tilesX + regionTiles - 1) / regionTiles, rzN = (m_tilesZ + regionTiles - 1) / regionTiles;
		const uint64_t sectionAt = m_pos;
		std::vector<uint8_t> head(20 + static_cast<size_t>(rxN) * rzN * 16, 0);
		put32(&head[0], kLandscapePackCoarseRegionMagic);
		put32(&head[4], 1);
		put32(&head[8], static_cast<uint32_t>(regionTiles));
		put32(&head[12], static_cast<uint32_t>(rxN));
		put32(&head[16], static_cast<uint32_t>(rzN));
		m_out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
		m_pos += head.size();
		for (int rz = 0; rz < rzN; ++rz)
			for (int rx = 0; rx < rxN; ++rx)
			{
				const LandscapeCoarseWorld part = landscapeCoarseCrop(m_coarse, { rx * regionTiles, rz * regionTiles }, regionTiles, regionTiles);
				const auto hb = encodeLandscapeHeightGrid(part.heights[0].v, part.heights[0].w, part.heights[0].h);
				const auto wb = encodeLandscapeWeightGrid(part.weights, part.weightsW, part.weightsH, part.channels);
				if (hb.empty() || wb.empty()) return false;
				uint8_t* e = &head[20 + (static_cast<size_t>(rz) * rxN + rx) * 16];
				put64(e, m_pos);
				put32(e + 8, static_cast<uint32_t>(hb.size()));
				put32(e + 12, static_cast<uint32_t>(wb.size()));
				m_out.write(reinterpret_cast<const char*>(hb.data()), static_cast<std::streamsize>(hb.size()));
				m_out.write(reinterpret_cast<const char*>(wb.data()), static_cast<std::streamsize>(wb.size()));
				m_pos += hb.size() + wb.size();
			}
		m_out.seekp(static_cast<std::streamoff>(sectionAt));
		m_out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
		m_out.seekp(static_cast<std::streamoff>(m_pos));
		uint8_t trailer[kLandscapePackHlodTrailerBytes];
		put64(trailer, sectionAt);
		put64(trailer + 8, m_pos - sectionAt);
		put32(trailer + 16, kLandscapePackCoarseRegionMagic);
		m_out.write(reinterpret_cast<const char*>(trailer), sizeof(trailer));
		m_pos += sizeof(trailer);
	}
	// The tail sections: the far image first, the cell HLOD table last (LandscapeSource.h, "Pack file").
	if (!m_far.empty()) m_pos += writeTail(m_out, m_pos, m_far.encode(), kLandscapeFarMagic);
	if (m_hlod.cellCount() > 0) m_pos += writeTail(m_out, m_pos, m_hlod.encode(), kLandscapePackHlodMagic);
	std::vector<uint8_t> head(kLandscapePackHeaderBytes + m_offset.size() * kLandscapePackIndexEntryBytes, 0);
	put64(&head[56], waterOffset);
	put32(&head[0], kLandscapePackMagic);
	put32(&head[4], kLandscapePackVersion);
	put32(&head[8], static_cast<uint32_t>(m_tilesX));
	put32(&head[12], static_cast<uint32_t>(m_tilesZ));
	uint32_t bits;
	std::memcpy(&bits, &m_geometry.tileM, 4);
	put32(&head[16], bits);
	put16(&head[20], m_geometry.hCells);
	put16(&head[22], m_geometry.wTexels);
	head[24] = m_geometry.channels;
	head[25] = m_withCoarse ? static_cast<uint8_t>(m_layout.heightLevel) : 255;
	head[26] = m_withCoarse ? static_cast<uint8_t>(m_layout.weightLevel) : 255;
	put64(&head[32], coarseOffset);
	put32(&head[40], heightSize);
	put32(&head[44], weightSize);
	std::memcpy(&bits, &m_heightMinM, 4);
	put32(&head[48], bits);
	std::memcpy(&bits, &m_heightScaleM, 4);
	put32(&head[52], bits);
	for (size_t i = 0; i < m_offset.size(); ++i)
	{
		put64(&head[kLandscapePackHeaderBytes + i * kLandscapePackIndexEntryBytes], m_offset[i]);
		put32(&head[kLandscapePackHeaderBytes + i * kLandscapePackIndexEntryBytes + 8], m_size[i]);
	}
	m_out.seekp(0);
	m_out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
	m_out.close();
	m_open = false;
	return !m_out.fail();
}

// ── Pack source ──────────────────────────────────────────────────────────────
LandscapePackSource::~LandscapePackSource()
{
#ifndef _WIN32
	if (m_fd >= 0) ::close(m_fd);
#else
	if (m_handle) ::CloseHandle(reinterpret_cast<HANDLE>(m_handle));
#endif
}

bool LandscapePackSource::readAt(uint64_t offset, uint8_t* dst, size_t n) const
{
#ifndef _WIN32
	size_t done = 0;
	while (done < n)
	{
		const ssize_t r = ::pread(m_fd, dst + done, n - done, static_cast<off_t>(offset + done));
		if (r <= 0) return false;
		done += static_cast<size_t>(r);
	}
	return true;
#else
	std::lock_guard<std::mutex> lock(m_mutex);
	const HANDLE h = reinterpret_cast<HANDLE>(m_handle);
	LARGE_INTEGER pos;
	pos.QuadPart = static_cast<LONGLONG>(offset);
	if (!::SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) return false;
	size_t done = 0;
	while (done < n)
	{
		DWORD got = 0;
		if (!::ReadFile(h, dst + done, static_cast<DWORD>(n - done), &got, nullptr) || got == 0) return false;
		done += static_cast<size_t>(got);
	}
	return true;
#endif
}

std::shared_ptr<LandscapePackSource> LandscapePackSource::open(const std::string& path, std::string* error)
{
	const auto fail = [&](const char* why) -> std::shared_ptr<LandscapePackSource> {
		if (error) *error = why;
		return nullptr;
	};
	std::error_code ec;
	const uint64_t fileSize = std::filesystem::file_size(path, ec);
	if (ec) return fail("pack file not found");
	if (fileSize < kLandscapePackHeaderBytesV1) return fail("pack file shorter than its header");

	std::shared_ptr<LandscapePackSource> src(new LandscapePackSource());
	src->m_fileSize = fileSize;
#ifndef _WIN32
	src->m_fd = ::open(path.c_str(), O_RDONLY);
	if (src->m_fd < 0) return fail("pack file cannot be opened");
#else
	// FILE_SHARE_DELETE: a rebuild of this pack (LandscapePackBuild.cpp) removes/renames the target
	// while a reader may still have it open, same as the POSIX fd above surviving an unlink.
	src->m_handle = ::CreateFileW(std::filesystem::path(path).c_str(), GENERIC_READ,
	                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
	                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (src->m_handle == INVALID_HANDLE_VALUE)
	{
		src->m_handle = nullptr;
		return fail("pack file cannot be opened");
	}
#endif
	uint8_t head[kLandscapePackHeaderBytes] = {};
	if (!src->readAt(0, head, kLandscapePackHeaderBytesV1)) return fail("pack header cannot be read");
	if (get32(head) != kLandscapePackMagic) return fail("not a landscape pack (bad magic)");
	const uint32_t version = get32(head + 4);
	if (version != 1 && version != 2) return fail("unknown landscape pack version");
	src->m_version = static_cast<int>(version);
	const size_t headerBytes = version == 1 ? kLandscapePackHeaderBytesV1 : kLandscapePackHeaderBytes;
	if (fileSize < headerBytes) return fail("pack file shorter than its header");
	if (version == 2 && !src->readAt(kLandscapePackHeaderBytesV1, head + kLandscapePackHeaderBytesV1, kLandscapePackHeaderBytes - kLandscapePackHeaderBytesV1))
		return fail("pack header cannot be read");
	const uint32_t tx = get32(head + 8), tz = get32(head + 12);
	if (tx == 0 || tz == 0 || tx > 65536 || tz > 65536) return fail("pack world size is not valid");
	uint32_t bits = get32(head + 16);
	std::memcpy(&src->m_geometry.tileM, &bits, 4);
	src->m_geometry.hCells   = get16(head + 20);
	src->m_geometry.wTexels  = get16(head + 22);
	src->m_geometry.channels = head[24];
	if (!src->m_geometry.valid()) return fail("pack geometry is not valid");
	src->m_tilesX = static_cast<int>(tx);
	src->m_tilesZ = static_cast<int>(tz);

	const size_t n = static_cast<size_t>(tx) * tz;
	const uint64_t indexEnd = headerBytes + static_cast<uint64_t>(n) * kLandscapePackIndexEntryBytes;
	if (indexEnd > fileSize) return fail("pack index runs past the end of the file");
	std::vector<uint8_t> index(n * kLandscapePackIndexEntryBytes);
	if (!src->readAt(headerBytes, index.data(), index.size())) return fail("pack index cannot be read");
	src->m_offset.resize(n);
	src->m_size.resize(n);
	for (size_t i = 0; i < n; ++i)
	{
		src->m_offset[i] = get64(&index[i * kLandscapePackIndexEntryBytes]);
		src->m_size[i]   = get32(&index[i * kLandscapePackIndexEntryBytes + 8]);
		if (src->m_size[i] && (src->m_offset[i] < indexEnd || src->m_offset[i] + src->m_size[i] > fileSize))
			return fail("pack index points outside the file");
	}
	{
		// identity(): the header's first 32 bytes (size, geometry) and the index. Tail sections and the coarse world are derived, not part of it.
		uint64_t h = 1469598103934665603ull;
		for (size_t i = 0; i < kLandscapePackHeaderBytesV1; ++i) h = (h ^ head[i]) * 1099511628211ull;
		for (const uint8_t b : index) h = (h ^ b) * 1099511628211ull;
		src->m_identity = h ? h : 1;
	}

	if (version == 2)
	{
		bits = get32(head + 48);
		std::memcpy(&src->m_heightMinM, &bits, 4);
		bits = get32(head + 52);
		std::memcpy(&src->m_heightScaleM, &bits, 4);
		if (!std::isfinite(src->m_heightMinM) || !std::isfinite(src->m_heightScaleM) || src->m_heightScaleM < 0.0f) src->m_heightMinM = src->m_heightScaleM = 0.0f;
	}
	if (version == 2)
	{
		const uint64_t wOff = get64(head + 56);
		if (wOff != 0)
		{
			if (wOff < indexEnd || wOff + kLandscapeWaterHeaderBytes > fileSize) return fail("pack water table points outside the file");
			uint8_t wh[kLandscapeWaterHeaderBytes];
			if (!src->readAt(wOff, wh, sizeof(wh))) return fail("pack water table cannot be read");
			const uint32_t wSize = get32(wh + 8);
			if (wSize < kLandscapeWaterHeaderBytes || wOff + wSize > fileSize) return fail("pack water table points outside the file");
			std::vector<uint8_t> tb(wSize);
			if (!src->readAt(wOff, tb.data(), tb.size())) return fail("pack water table cannot be read");
			std::string err;
			if (!decodeLandscapeWaterTable(tb.data(), tb.size(), src->m_water, &err)) return fail("pack water table is damaged");
			src->m_hasWater = true;
		}
	}
	// The cell HLOD table: a trailer at the end of the file names it (LandscapeSource.h, "Pack file"). No magic: a pack without one.
	// `tailEnd` is where the next tail section (towards the front) would end: the far image sits in front of the HLOD table.
	uint64_t tailEnd = fileSize;
	if (version == 2 && tailEnd >= indexEnd + kLandscapePackHlodTrailerBytes)
	{
		uint8_t tr[kLandscapePackHlodTrailerBytes];
		if (src->readAt(tailEnd - sizeof(tr), tr, sizeof(tr)) && get32(tr + 16) == kLandscapePackHlodMagic)
		{
			const uint64_t off = get64(tr), size = get64(tr + 8);
			if (off < indexEnd || size == 0 || off + size + sizeof(tr) != tailEnd) return fail("pack HLOD table points outside the file");
			std::vector<uint8_t> hb(static_cast<size_t>(size));
			if (!src->readAt(off, hb.data(), hb.size())) return fail("pack HLOD table cannot be read");
			if (!LandscapeHlodTable::decode(hb, src->m_hlod)) return fail("pack HLOD table is damaged");
			tailEnd = off;
		}
	}
	// The baked far image, the same way.
	if (version == 2 && tailEnd >= indexEnd + kLandscapePackHlodTrailerBytes)
	{
		uint8_t tr[kLandscapePackHlodTrailerBytes];
		if (src->readAt(tailEnd - sizeof(tr), tr, sizeof(tr)) && get32(tr + 16) == kLandscapeFarMagic)
		{
			const uint64_t off = get64(tr), size = get64(tr + 8);
			if (off < indexEnd || size == 0 || off + size + sizeof(tr) != tailEnd) return fail("pack far image points outside the file");
			std::vector<uint8_t> fb(static_cast<size_t>(size));
			if (!src->readAt(off, fb.data(), fb.size())) return fail("pack far image cannot be read");
			if (!LandscapeFarTable::decode(fb, src->m_far)) return fail("pack far image is damaged");
			if (src->m_far.layout.tilesX != src->m_tilesX || src->m_far.layout.tilesZ != src->m_tilesZ) return fail("pack far image is of another world");
			tailEnd = off;
		}
	}
	// The far water's map, the same way. Its bytes are only kept: whoever draws the far water reads them, or the tiles if they do not fit.
	if (version == 2 && tailEnd >= indexEnd + kLandscapePackHlodTrailerBytes)
	{
		uint8_t tr[kLandscapePackHlodTrailerBytes];
		if (src->readAt(tailEnd - sizeof(tr), tr, sizeof(tr)) && get32(tr + 16) == kLandscapePackFarWaterMagic)
		{
			const uint64_t off = get64(tr), size = get64(tr + 8);
			if (off < indexEnd || size == 0 || size > tailEnd || off + size + sizeof(tr) != tailEnd) return fail("pack far water map points outside the file");
			src->m_farWater.resize(static_cast<size_t>(size));
			if (!src->readAt(off, src->m_farWater.data(), src->m_farWater.size())) return fail("pack far water map cannot be read");
			tailEnd = off;
		}
	}
	src->m_coreSize = tailEnd;   // the coarse regions below belong to the core: a rewrite of the tail sections keeps them
	// The coarse world in regions: only the index is read now, a region when a window asks for it (coarseWindow).
	if (version == 2 && tailEnd >= indexEnd + kLandscapePackHlodTrailerBytes)
	{
		uint8_t tr[kLandscapePackHlodTrailerBytes];
		if (src->readAt(tailEnd - sizeof(tr), tr, sizeof(tr)) && get32(tr + 16) == kLandscapePackCoarseRegionMagic)
		{
			const uint64_t off = get64(tr), size = get64(tr + 8);
			if (off < indexEnd || size < 20 || off + size + sizeof(tr) != tailEnd) return fail("pack coarse regions point outside the file");
			uint8_t rh[20];
			if (!src->readAt(off, rh, sizeof(rh)) || get32(rh) != kLandscapePackCoarseRegionMagic || get32(rh + 4) != 1) return fail("pack coarse regions are damaged");
			CoarseRegions& r = src->m_regions;
			const uint32_t rt = get32(rh + 8), rx = get32(rh + 12), rz = get32(rh + 16);
			if (rt == 0 || rt > 4096 || rx != (tx + rt - 1) / rt || rz != (tz + rt - 1) / rt || size < 20 + static_cast<uint64_t>(rx) * rz * 16)
				return fail("pack coarse regions do not fit the world");
			r.regionTiles = static_cast<int>(rt);
			r.regionsX = static_cast<int>(rx);
			r.regionsZ = static_cast<int>(rz);
			std::vector<uint8_t> idx(static_cast<size_t>(rx) * rz * 16);
			if (!src->readAt(off + 20, idx.data(), idx.size())) return fail("pack coarse regions cannot be read");
			r.offset.resize(static_cast<size_t>(rx) * rz);
			r.heightSize.resize(r.offset.size());
			r.weightSize.resize(r.offset.size());
			for (size_t i = 0; i < r.offset.size(); ++i)
			{
				r.offset[i] = get64(&idx[i * 16]);
				r.heightSize[i] = get32(&idx[i * 16 + 8]);
				r.weightSize[i] = get32(&idx[i * 16 + 12]);
				if (r.heightSize[i] == 0 || r.weightSize[i] == 0 || r.offset[i] < off || r.offset[i] + r.heightSize[i] + r.weightSize[i] > off + size)
					return fail("pack coarse regions point outside their section");
			}
		}
	}
	if (version == 2 && head[25] != 255 && !src->m_regions.offset.empty())
	{
		src->m_regions.heightLevel = head[25];
		src->m_regions.weightLevel = head[26];
		if (src->m_regions.heightLevel >= src->m_geometry.heightLevels() || src->m_regions.weightLevel >= src->m_geometry.weightLevels())
			return fail("pack coarse levels do not fit its geometry");
	}
	// The coarse world kept whole (version 2, every pack up to a render window's size): both grids are decoded now and stay in memory.
	else if (version == 2 && head[25] != 255)
	{
		const uint64_t off = get64(head + 32);
		const uint32_t hSize = get32(head + 40), wSize = get32(head + 44);
		if (off < indexEnd || off + hSize + wSize > fileSize || hSize == 0 || wSize == 0) return fail("pack coarse section points outside the file");
		LandscapeCoarseLayout layout;
		layout.heightLevel = head[25];
		layout.weightLevel = head[26];
		if (layout.heightLevel >= src->m_geometry.heightLevels() || layout.weightLevel >= src->m_geometry.weightLevels())
			return fail("pack coarse levels do not fit its geometry");
		initCoarse(src->m_coarse, src->m_geometry, src->m_tilesX, src->m_tilesZ, layout);
		std::vector<uint8_t> blob(hSize);
		if (!src->readAt(off, blob.data(), blob.size())) return fail("pack coarse heights cannot be read");
		std::vector<uint16_t> hv;
		int w = 0, h = 0;
		std::string err;
		if (!decodeLandscapeHeightGrid(blob.data(), blob.size(), hv, w, h, &err)) return fail("pack coarse heights are damaged");
		if (w != src->m_coarse.heights[0].w || h != src->m_coarse.heights[0].h) return fail("pack coarse heights have the wrong size");
		src->m_coarse.heights[0].v = std::move(hv);
		blob.resize(wSize);
		if (!src->readAt(off + hSize, blob.data(), blob.size())) return fail("pack coarse weights cannot be read");
		int ch = 0;
		std::vector<uint8_t> wv;
		if (!decodeLandscapeWeightGrid(blob.data(), blob.size(), wv, w, h, ch, &err)) return fail("pack coarse weights are damaged");
		if (w != src->m_coarse.weightsW || h != src->m_coarse.weightsH || ch != src->m_coarse.channels) return fail("pack coarse weights have the wrong size");
		src->m_coarse.weights = std::move(wv);
		buildCoarseChain(src->m_coarse);
	}
	return src;
}

bool LandscapePackSource::has(LandscapeTileKey key) const { return storedSize(key) != 0; }

uint32_t LandscapePackSource::storedSize(LandscapeTileKey key) const
{
	return inWorld(*this, key) ? m_size[static_cast<size_t>(key.z) * m_tilesX + key.x] : 0;
}

uint64_t LandscapePackSource::storedOffset(LandscapeTileKey key) const
{
	return inWorld(*this, key) ? m_offset[static_cast<size_t>(key.z) * m_tilesX + key.x] : 0;
}

std::shared_ptr<const LandscapeCoarseWorld> LandscapePackSource::coarseWindow(LandscapeTileKey origin, int tx, int tz) const
{
	if (m_regions.offset.empty()) return LandscapeTileSource::coarseWindow(origin, tx, tz);   // kept whole: a crop of it
	origin.x = std::clamp(origin.x, 0, m_tilesX - 1);
	origin.z = std::clamp(origin.z, 0, m_tilesZ - 1);
	tx = std::clamp(tx, 1, m_tilesX - origin.x);
	tz = std::clamp(tz, 1, m_tilesZ - origin.z);
	// The window, assembled from the regions it touches. Each is read and decoded here, on the caller's thread: a window move is rare
	// (every 32 km) and a region is two small blobs.
	LandscapeCoarseWorld win;
	initCoarse(win, m_geometry, tx, tz, LandscapeCoarseLayout{ m_regions.heightLevel, m_regions.weightLevel });
	const int cpt = win.cellsPerTile, tpt = win.texelsPerTile, C = win.channels, rt = m_regions.regionTiles;
	std::vector<uint8_t> blob;
	std::vector<uint16_t> hv;
	std::vector<uint8_t> wv;
	for (int rz = origin.z / rt; rz < m_regions.regionsZ && rz * rt < origin.z + tz; ++rz)
		for (int rx = origin.x / rt; rx < m_regions.regionsX && rx * rt < origin.x + tx; ++rx)
		{
			const size_t i = static_cast<size_t>(rz) * m_regions.regionsX + rx;
			const int regX = std::min(rt, m_tilesX - rx * rt), regZ = std::min(rt, m_tilesZ - rz * rt);   // tiles this region holds
			int w = 0, h = 0, ch = 0;
			blob.resize(m_regions.heightSize[i]);
			if (!readAt(m_regions.offset[i], blob.data(), blob.size()) || !decodeLandscapeHeightGrid(blob.data(), blob.size(), hv, w, h)
			    || w != regX * cpt + 1 || h != regZ * cpt + 1)
				return nullptr;
			// The tiles of the region inside the window, in cells: [x0, x1] x [z0, z1] of the world, edge samples included.
			const int tx0 = std::max(rx * rt, origin.x), tx1 = std::min(rx * rt + regX, origin.x + tx);
			const int tz0 = std::max(rz * rt, origin.z), tz1 = std::min(rz * rt + regZ, origin.z + tz);
			for (int z = tz0 * cpt; z <= tz1 * cpt; ++z)
				std::memcpy(&win.heights[0].v[static_cast<size_t>(z - origin.z * cpt) * win.heights[0].w + static_cast<size_t>(tx0 - origin.x) * cpt],
				            &hv[static_cast<size_t>(z - rz * rt * cpt) * w + static_cast<size_t>(tx0 - rx * rt) * cpt],
				            (static_cast<size_t>(tx1 - tx0) * cpt + 1) * sizeof(uint16_t));
			blob.resize(m_regions.weightSize[i]);
			if (!readAt(m_regions.offset[i] + m_regions.heightSize[i], blob.data(), blob.size()) || !decodeLandscapeWeightGrid(blob.data(), blob.size(), wv, w, h, ch)
			    || w != regX * tpt || h != regZ * tpt || ch != C)
				return nullptr;
			for (int z = tz0 * tpt; z < tz1 * tpt; ++z)
				std::memcpy(&win.weights[(static_cast<size_t>(z - origin.z * tpt) * win.weightsW + static_cast<size_t>(tx0 - origin.x) * tpt) * C],
				            &wv[(static_cast<size_t>(z - rz * rt * tpt) * w + static_cast<size_t>(tx0 - rx * rt) * tpt) * C],
				            static_cast<size_t>(tx1 - tx0) * tpt * C);
		}
	buildCoarseChain(win);
	return std::make_shared<const LandscapeCoarseWorld>(std::move(win));
}

bool LandscapePackSource::readStored(LandscapeTileKey key, std::vector<uint8_t>& blob) const
{
	const uint32_t size = storedSize(key);
	if (size == 0) return false;
	blob.resize(size);
	return readAt(storedOffset(key), blob.data(), blob.size());
}

uint64_t LandscapePackSource::storedHash(LandscapeTileKey key) const
{
	const uint32_t size = storedSize(key);
	if (size == 0) return 0;
	std::vector<uint8_t> blob(size);
	if (!readAt(storedOffset(key), blob.data(), blob.size())) return 0;
	uint64_t h = 1469598103934665603ull;
	for (const uint8_t b : blob) h = (h ^ b) * 1099511628211ull;
	return h ? h : 1;   // 0 means "no tile"
}

bool landscapePackSetTails(const std::string& packPath, const LandscapeHlodTable* hlod, const LandscapeFarTable* farTable, std::string* error,
                           const std::vector<uint8_t>* farWater)
{
	const auto fail = [&](const char* why) { if (error) *error = why; return false; };
	// What the pack has now: a section the caller did not name is kept.
	LandscapeHlodTable keptHlod;
	LandscapeFarTable  keptFar;
	std::vector<uint8_t> water;
	uint64_t           core = 0;
	{
		auto pack = LandscapePackSource::open(packPath);
		if (!pack) return fail("not a landscape pack");
		if (!hlod && pack->hlod()) keptHlod = *pack->hlod();
		if (!farTable && pack->farImage()) keptFar = *pack->farImage();
		if (farWater) water = *farWater;
		else if (pack->farWaterMap()) water = *pack->farWaterMap();
		core = pack->coreSize();
	}   // closed: the file is renamed over below (Windows)
	const LandscapeHlodTable& h = hlod ? *hlod : keptHlod;
	const LandscapeFarTable&  f = farTable ? *farTable : keptFar;

	// Written to a sibling and renamed over the pack: a crash leaves either the old or the new file, never half of one.
	const std::string tmp = packPath + ".tail.tmp";
	std::error_code ec;
	{
		std::ifstream in(packPath, std::ios::binary);
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!in || !out) return fail("cannot write next to the pack");
		constexpr size_t kChunk = 1u << 20;
		std::vector<char> buf(kChunk);
		for (uint64_t left = core; left > 0;)
		{
			const size_t n = static_cast<size_t>(std::min<uint64_t>(left, kChunk));
			in.read(buf.data(), static_cast<std::streamsize>(n));
			if (static_cast<size_t>(in.gcount()) != n) { out.close(); std::filesystem::remove(tmp, ec); return fail("pack read failed"); }
			out.write(buf.data(), static_cast<std::streamsize>(n));
			left -= n;
		}
		uint64_t pos = core;
		if (!water.empty()) pos += writeTail(out, pos, water, kLandscapePackFarWaterMagic);
		if (!f.empty()) pos += writeTail(out, pos, f.encode(), kLandscapeFarMagic);
		if (h.cellCount() > 0) pos += writeTail(out, pos, h.encode(), kLandscapePackHlodMagic);
		out.flush();
		if (!out) { out.close(); std::filesystem::remove(tmp, ec); return fail("pack write failed"); }
	}
	std::filesystem::rename(tmp, packPath, ec);
	if (ec) { std::filesystem::remove(tmp, ec); return fail("cannot replace the pack"); }
	return true;
}

bool LandscapePackSource::load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const
{
	if (!inWorld(*this, key)) return false;
	const size_t idx = static_cast<size_t>(key.z) * m_tilesX + key.x;
	if (m_size[idx] == 0) return false;
	std::vector<uint8_t> blob(m_size[idx]);
	if (!readAt(m_offset[idx], blob.data(), blob.size())) return false;
	if (!decodeLandscapeTile(blob.data(), blob.size(), out, maxLevels)) return false;
	return out.geometry == m_geometry;
}

} // namespace HE
