// The flat water beyond the water region of a tile landscape (LandscapeFarWater): the map read from every tile, the block meshes with the
// region's tiles left out, what stays out, edits, and the entities LandscapeWorldProxies makes of it. No GPU, no timing.
#include "doctest.h"
#include <ContentManager/ContentManager.h>
#include <HorizonRendering/GIProbeGrid.h>
#include <HorizonRendering/RenderSorter.h>
#include <HorizonRendering/WaterClip.h>
#include <HorizonScene/Components/LandscapeProxyComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeEdit.h>
#include <HorizonScene/LandscapeExport.h>
#include <HorizonScene/LandscapeFarWater.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/LandscapeWorldProxies.h>

#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <random>
#include <thread>

using namespace HE;

namespace
{
constexpr int kCells = 16, kTexels = 64, kPer = kTexels / kCells;   // a 512 m tile: cells of 32 m, water texels of 8 m

// A world whose water is a function of the 32 m cell (every texel of it, but for `ragged` ones: a single texel).
class CellSource final : public LandscapeTileSource
{
public:
	CellSource(int tiles, std::function<uint16_t(int, int)> owner) : m_tiles(tiles), ownerAt(std::move(owner)) { m_g.hCells = 32; m_g.wTexels = kTexels; m_g.channels = 4; }
	const LandscapeGeometry& geometry() const override { return m_g; }
	int  tilesX() const override { return m_tiles; }
	int  tilesZ() const override { return m_tiles; }
	bool load(LandscapeTileKey key, int, LandscapeTile& out) const override
	{
		out = LandscapeTile{};
		out.geometry = m_g;
		out.waterCoverage.assign(static_cast<size_t>(kTexels) * kTexels, 0);
		out.waterOwner.assign(static_cast<size_t>(kTexels) * kTexels, 0);
		for (int z = 0; z < kTexels; ++z)
			for (int x = 0; x < kTexels; ++x)
			{
				const int cx = key.x * kCells + x / kPer, cz = key.z * kCells + z / kPer;
				const uint16_t id = ownerAt(cx, cz);
				if (id == 0 || (ragged(cx, cz) && (x % kPer || z % kPer))) continue;
				out.waterCoverage[static_cast<size_t>(z) * kTexels + x] = 255;
				out.waterOwner[static_cast<size_t>(z) * kTexels + x] = id;
			}
		return true;
	}
	static bool ragged(int cx, int cz) { return (cx * 7 + cz * 13) % 11 == 0; }
	std::function<uint16_t(int, int)> ownerAt;

private:
	LandscapeGeometry m_g;
	int m_tiles;
};

// 1 a sea with a crooked coast, 2 a lake above it, 3 a stream, 4 a pond too small to be drawn far.
uint16_t coast(int x, int z)
{
	if (x >= 500 && x < 520 && z >= 90 && z < 121) return 2;
	if (x >= 560 && x < 600 && z == 200) return 3;
	if (x >= 560 && x < 563 && z >= 300 && z < 303) return 4;
	return x < 270 + 60.0 * std::sin(z * 0.05) + 9.0 * std::sin(z * 0.9) ? 1 : 0;
}

LandscapeWaterTable bodies()
{
	LandscapeWaterTable t;
	for (const auto& [id, level] : std::initializer_list<std::pair<uint16_t, float>>{ { 1, 0.0f }, { 2, 120.0f }, { 3, 50.0f }, { 4, 60.0f } })
	{
		LandscapeWaterBody b;
		b.id = id;
		b.level = level;
		b.stream = id == 3;
		t.bodies.push_back(b);
	}
	return t;
}

bool ready(LandscapeFarWater& far, const std::shared_ptr<const LandscapeTileSource>& src, const LandscapeWaterTable* table)
{
	for (int i = 0; i < 30000 && far.revision() == 0; ++i)
	{
		far.update(src, table);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return far.revision() != 0;
}

using Point = std::array<int, 3>;   // cell x, cell z, level

struct Sheets
{
	std::map<int, double> area;                         // level -> cells
	std::map<std::pair<Point, Point>, int> edges;       // directed
	bool facingUp = true;
};

Sheets allBlocks(const LandscapeFarWater& far, const LandscapeFarWaterHole& hole)
{
	Sheets s;
	for (int bz = 0; bz < far.blocksZ(); ++bz)
		for (int bx = 0; bx < far.blocksX(); ++bx)
		{
			StaticMeshAsset m;
			glm::dvec3 c;
			if (!far.blockMesh(bx, bz, hole, m, c)) continue;
			REQUIRE(m.normals.size() == m.vertices.size());
			REQUIRE(m.uvs.size() / 2 == m.vertices.size() / 3);
			for (size_t i = 0; i + 2 < m.indices.size(); i += 3)
			{
				Point p[3];
				for (int k = 0; k < 3; ++k)
				{
					const float* v = &m.vertices[m.indices[i + k] * 3];
					p[k] = { static_cast<int>(std::lround((c.x + v[0]) / 32.0)), static_cast<int>(std::lround((c.z + v[2]) / 32.0)), static_cast<int>(std::lround(c.y + v[1])) };
				}
				const double up = 0.5 * ((p[1][1] - p[0][1]) * double(p[2][0] - p[0][0]) - (p[1][0] - p[0][0]) * double(p[2][1] - p[0][1]));
				s.facingUp = s.facingUp && up > 0.0;
				s.area[p[0][2]] += up;
				for (int k = 0; k < 3; ++k) ++s.edges[{ p[k], p[(k + 1) % 3] }];
			}
		}
	return s;
}
} // namespace

TEST_CASE("far water: the block meshes cover exactly the wet cells outside the hole, once, and close on each other across blocks")
{
	constexpr int tiles = 40, cells = tiles * kCells;   // three blocks a side, the last one cut
	const auto src = std::make_shared<CellSource>(tiles, coast);
	const LandscapeWaterTable table = bodies();
	LandscapeFarWater far;
	REQUIRE(ready(far, src, &table));
	CHECK(far.blocksX() == 3);

	for (const LandscapeFarWaterHole& hole : { LandscapeFarWaterHole{}, LandscapeFarWaterHole{ { 14, 14 }, 4 }, LandscapeFarWaterHole{ { 0, 36 }, 4 } })
	{
		const auto wet = [&](int x, int z) -> int {   // the level drawn in a cell, or -1
			if (x < 0 || z < 0 || x >= cells || z >= cells || hole.contains(x / kCells, z / kCells)) return -1;
			const uint16_t id = coast(x, z);
			return id == 1 ? 0 : id == 2 ? 120 : -1;   // the stream and the pond stay out
		};
		std::map<int, double> want;
		for (int z = 0; z < cells; ++z)
			for (int x = 0; x < cells; ++x)
				if (const int l = wet(x, z); l >= 0) want[l] += 1.0;

		const Sheets s = allBlocks(far, hole);
		CHECK(s.facingUp);
		CHECK(s.area == want);
		size_t twice = 0, open = 0;
		for (const auto& [e, n] : s.edges)
		{
			twice += n > 1;
			if (s.edges.count({ e.second, e.first })) continue;
			// An edge with one triangle has to be a border of the water: along the grid, nothing of the same level on its other side.
			const Point a = e.first, b = e.second;
			if (a[0] != b[0] && a[1] != b[1]) { ++open; continue; }
			for (int k = 0, n2 = std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]); k < n2; ++k)
			{
				const int x = std::min(a[0], b[0]) + (a[1] == b[1] ? k : 0), z = std::min(a[1], b[1]) + (a[0] == b[0] ? k : 0);
				const bool one = wet(x, z) == a[2], other = (a[0] == b[0] ? wet(x - 1, z) : wet(x, z - 1)) == a[2];
				open += one && other;
			}
		}
		CHECK(twice == 0);
		CHECK(open == 0);
	}
}

TEST_CASE("far water: edited tiles and levels show up, an edit that changes no water does not, a world the region covers is not read")
{
	const auto src = std::make_shared<CellSource>(8, coast);
	const LandscapeWaterTable table = bodies();
	LandscapeFarWater far;
	REQUIRE(ready(far, src, &table));
	const double before = allBlocks(far, {}).area[0];
	uint64_t rev = far.revision();

	far.tilesChanged({ { 3, 3 } });
	far.update(src, &table);
	CHECK(far.revision() == rev);

	src->ownerAt = [](int x, int z) { return x / kCells == 3 && z / kCells == 3 ? uint16_t(0) : coast(x, z); };   // (the scan is over: no worker reads this)
	far.tilesChanged({ { 3, 3 }, { -1, 0 }, { 99, 0 } });
	far.update(src, &table);
	CHECK(far.revision() != rev);
	CHECK(allBlocks(far, {}).area[0] == before - kCells * kCells);

	rev = far.revision();
	const LandscapeWaterTable same = table;
	far.update(src, &same);
	CHECK(far.revision() == rev);
	LandscapeWaterTable raised = table;
	raised.bodies[0].level = 7.0f;
	far.update(src, &raised);
	CHECK(far.revision() != rev);
	CHECK(allBlocks(far, {}).area.count(7) == 1);
	far.update(src, nullptr);
	CHECK(allBlocks(far, {}).area.empty());

	LandscapeFarWater small;
	const auto tiny = std::make_shared<CellSource>(4, coast);
	for (int i = 0; i < 20; ++i) small.update(tiny, &table);
	CHECK(small.revision() == 0);
	CHECK(tiny.use_count() == 1);   // not even held
}

TEST_CASE("far water: a tile's water alone is what the whole tile says, from its stored bytes and through the edit overlay")
{
	ProceduralLandscapeParams p;
	p.geometry.hCells = 32;
	p.geometry.wTexels = 16;
	p.geometry.channels = 4;
	p.tilesX = p.tilesZ = 4;
	p.seaLevelM = 1500.0f;
	const auto sea = std::make_shared<ProceduralLandscapeSource>(p);
	const LandscapeTile whole = sea->generate({ 1, 2 });
	REQUIRE(whole.hasWater());
	const std::vector<uint8_t> blob = encodeLandscapeTile(whole);
	LandscapeTile water;
	REQUIRE(decodeLandscapeTile(blob.data(), blob.size(), water, kLandscapeWaterOnly));
	CHECK(water.waterCoverage == whole.waterCoverage);
	CHECK(water.waterOwner == whole.waterOwner);
	CHECK(water.heights.empty());
	CHECK_FALSE(decodeLandscapeTile(blob.data(), blob.size() / 2, water, kLandscapeWaterOnly));   // cut short: refused, not read past

	LandscapeTile dry = whole;
	dry.waterCoverage.clear();
	dry.waterOwner.clear();
	const std::vector<uint8_t> dryBlob = encodeLandscapeTile(dry);
	REQUIRE(decodeLandscapeTile(dryBlob.data(), dryBlob.size(), water, kLandscapeWaterOnly));
	CHECK_FALSE(water.hasWater());

	LandscapeEditSource edits(sea);
	edits.set({ { { 1, 2 }, std::make_shared<const LandscapeTile>(dry) } });
	REQUIRE(edits.loadWater({ 1, 2 }, water));
	CHECK_FALSE(water.hasWater());
	REQUIRE(edits.loadWater({ 0, 0 }, water));
	CHECK(water.waterOwner == sea->generate({ 0, 0 }).waterOwner);
}

TEST_CASE("far water: its entities leave out the region that is drawn, in the same sync that swaps it")
{
	ProceduralLandscapeParams p;
	p.tilesX = p.tilesZ = 8;
	p.seaLevelM = 1500.0f;
	LandscapeRuntime rt;
	REQUIRE(rt.begin(std::make_shared<ProceduralLandscapeSource>(p), {}));
	HorizonWorld world;
	ContentManager cm{ "." };
	LandscapeWorldProxies proxies;
	auto& reg = world.registry();

	const auto t0 = std::chrono::steady_clock::now();
	uint64_t seen = 0;
	int swaps = 0;
	bool overlap = false, farDrawn = false;
	glm::dvec3 cam(1200.0, 1700.0, 1200.0);
	while (swaps < 3 && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(60))
	{
		rt.updateAt(cam, glm::vec3(0.0f), 5.0);
		proxies.sync(world, rt, cm, nullptr);
		const auto region = rt.waterRegion();
		if (!region || rt.farWater().revision() == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
		if (region->revision == seen) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
		seen = region->revision;
		++swaps;
		const double half = region->n * 256.0;
		for (auto [e, proxy] : reg.view<LandscapeProxyComponent>().each())
		{
			if (proxy.kind != LandscapeProxyComponent::Kind::FarWater) continue;
			farDrawn = true;
			CHECK_FALSE(reg.get<MeshComponent>(e).castsShadow);
			const StaticMeshAsset* m = cm.getStaticMesh(proxy.meshId);
			REQUIRE(m);
			for (size_t i = 0; i + 2 < m->indices.size(); i += 3)
			{
				double x = proxy.centre.x, z = proxy.centre.z;
				for (int k = 0; k < 3; ++k) { x += m->vertices[m->indices[i + k] * 3] / 3.0; z += m->vertices[m->indices[i + k] * 3 + 2] / 3.0; }
				overlap = overlap || (std::abs(x - region->centre.x) < half && std::abs(z - region->centre.z) < half);
			}
		}
		cam = swaps == 1 ? glm::dvec3(2900.0, 1700.0, 1200.0) : glm::dvec3(2900.0, 1700.0, 2900.0);
	}
	CHECK(swaps == 3);
	CHECK(farDrawn);
	CHECK_FALSE(overlap);

	rt.reset();
	proxies.sync(world, rt, cm, nullptr);
	CHECK(proxies.stats().farWaterEntities == 0);
	CHECK(reg.view<LandscapeProxyComponent>().size() == 0);
}

TEST_CASE("far water: a backdrop does not stretch the GI probe grid")
{
	std::vector<RenderObject> objects(2);
	objects[0].worldBounds.expand(glm::vec3(-5.0f));
	objects[0].worldBounds.expand(glm::vec3(5.0f));
	objects[1].worldBounds.expand(glm::vec3(-50000.0f));
	objects[1].worldBounds.expand(glm::vec3(50000.0f));
	objects[1].backdrop = true;
	CHECK(GIProbeSceneBounds(objects).max.x == 5.0f);
}

TEST_CASE("far water: from a mountain the sheet's depth stays in front of a shallow bed, in the float steps the GPU makes")
{
	// 1000 m up, 1.4 km from the origin, the game camera's near plane: the bed is 2 m under the sheet, 2 to 20 km away.
	const glm::vec3 cam(900.0f, 1000.0f, 1200.0f);
	const glm::mat4 vp = glm::perspective(glm::radians(60.0f), 1.9f, 0.15f, 60000.0f) * glm::lookAt(cam, cam + glm::vec3(-0.49f, -0.14f, -0.86f), glm::vec3(0, 1, 0));
	const glm::mat4 plain(1.0f);
	const auto bedInFront = [&](const UUID& material) {
		int wrong = 0;
		for (int block = 0; block < 6; ++block)
		{
			const glm::vec3 centre = glm::floor((cam + glm::vec3(-0.49f, 0.0f, -0.86f) * (2000.0f + block * 3600.0f)) / 32.0f) * 32.0f * glm::vec3(1, 0, 1);
			const glm::mat4 sheet = drawClip(vp, glm::translate(plain, centre), material);
			for (int i = 0; i < 400; ++i)
			{
				const glm::vec3 a(i % 20 * 16.0f, 0.0f, i / 20 * 16.0f), b((i * 7) % 20 * 16.0f + 3.0f, -2.0f, (i * 3) % 20 * 16.0f + 5.0f);
				const glm::vec4 s = sheet * glm::vec4(a, 1.0f), g = vp * glm::vec4(centre + b, 1.0f);
				// The bed's depth brought to the sheet's point of view: both planes are level, so compare at the same distance.
				const double exactS = glm::dvec4(glm::dmat4(vp) * glm::dvec4(glm::dvec3(centre + a), 1.0)).w, exactG = glm::dvec4(glm::dmat4(vp) * glm::dvec4(glm::dvec3(centre + b), 1.0)).w;
				const double drop = 2.0 / (1000.0 / exactS);   // metres along the ray the bed lies behind the sheet
				const float bed = static_cast<float>(static_cast<double>(g.z / g.w) + 0.3 / (exactS + drop) * -1.0 + 0.3 / exactG);
				wrong += s.z / s.w >= bed;
			}
		}
		return wrong;
	};
	CHECK(bedInFront(kEngineWaterMaterialId) == 0);
	CHECK(bedInFront(UUID{}) > 100);   // without the offset it does not
	CHECK(drawClip(vp, plain, UUID{}) == vp * plain);
}

namespace
{
// The same world with a stored map; counts what is still read from its tiles.
class MappedSource final : public LandscapeTileSource
{
public:
	MappedSource(std::shared_ptr<const CellSource> base, std::vector<uint8_t> map) : m_base(std::move(base)), m_map(std::move(map)) {}
	const LandscapeGeometry& geometry() const override { return m_base->geometry(); }
	int  tilesX() const override { return m_base->tilesX(); }
	int  tilesZ() const override { return m_base->tilesZ(); }
	bool load(LandscapeTileKey key, int levels, LandscapeTile& out) const override { ++loads; return m_base->load(key, levels, out); }
	const std::vector<uint8_t>* farWaterMap() const override { return &m_map; }
	mutable std::atomic<int> loads{ 0 };

private:
	std::shared_ptr<const CellSource> m_base;
	std::vector<uint8_t> m_map;
};

// A world with a table, which bakeMap asks for.
class TableSource final : public LandscapeTileSource
{
public:
	explicit TableSource(std::shared_ptr<const CellSource> base) : m_base(std::move(base)), m_table(bodies()) {}
	const LandscapeGeometry& geometry() const override { return m_base->geometry(); }
	int  tilesX() const override { return m_base->tilesX(); }
	int  tilesZ() const override { return m_base->tilesZ(); }
	bool load(LandscapeTileKey key, int levels, LandscapeTile& out) const override { return m_base->load(key, levels, out); }
	const LandscapeWaterTable* water() const override { return &m_table; }

private:
	std::shared_ptr<const CellSource> m_base;
	LandscapeWaterTable m_table;
};
} // namespace

TEST_CASE("far water: a stored map is the read one, is there at the first update, and a map that does not fit is not trusted")
{
	const LandscapeWaterTable table = bodies();
	const auto cells = std::make_shared<CellSource>(40, coast);
	const std::vector<uint8_t> map = LandscapeFarWater::bakeMap(TableSource(cells));
	REQUIRE_FALSE(map.empty());
	CHECK(LandscapeFarWater::bakeMap(*cells).empty());                                          // a world without bodies
	CHECK(LandscapeFarWater::bakeMap(TableSource(std::make_shared<CellSource>(4, coast))).empty());   // the region covers it

	LandscapeFarWater read, stored;
	REQUIRE(ready(read, cells, &table));
	const auto mapped = std::make_shared<MappedSource>(cells, map);
	stored.update(mapped, &table);
	REQUIRE(stored.revision() != 0);
	CHECK(mapped->loads == 0);
	const LandscapeFarWaterHole hole{ { 6, 20 }, 4 };
	const Sheets a = allBlocks(read, hole), b = allBlocks(stored, hole);
	CHECK(a.area == b.area);
	CHECK(a.edges == b.edges);

	std::vector<uint8_t> cut(map.begin(), map.end() - 3), other = map, longer = map;
	other[4] = 41;   // tilesX
	longer.push_back(0);
	for (const std::vector<uint8_t>& bad : { cut, other, longer, std::vector<uint8_t>{ 1, 2, 3 } })
	{
		LandscapeFarWater far;
		const auto src = std::make_shared<MappedSource>(cells, bad);
		REQUIRE(ready(far, src, &table));
		CHECK(src->loads == 40 * 40);
		CHECK(allBlocks(far, hole).area == a.area);
	}
}

TEST_CASE("far water: an export puts the map of the shipped tiles into its copy, beside the other sections")
{
	const std::filesystem::path root = std::filesystem::temp_directory_path() / ("he_far_water_" + std::to_string(std::random_device{}()));
	std::filesystem::create_directories(root);
	const std::filesystem::path own = root / "world.pack", copy = root / "shipped.pack";
	ProceduralLandscapeParams p;
	p.geometry.hCells = 32;
	p.geometry.wTexels = 16;
	p.geometry.channels = 4;
	p.tilesX = p.tilesZ = 8;
	p.seaLevelM = 1500.0f;
	const ProceduralLandscapeSource sea(p);
	std::string err;
	{
		LandscapePackWriter w;
		REQUIRE(w.begin(own.string(), p.geometry, 8, 8, 4, 0.0f, 3000.0f));
		for (int i = 0; i < 64; ++i) REQUIRE(w.add({ i % 8, i / 8 }, encodeLandscapeTile(sea.generate({ i % 8, i / 8 }))));
		w.setWaterTable(*sea.water());
		REQUIRE(w.finish());
	}
	const auto open = [&](const std::filesystem::path& f) { auto s = LandscapePackSource::open(f.string(), &err); REQUIRE_MESSAGE(s, err); return s; };
	const std::vector<uint8_t> map = LandscapeFarWater::bakeMap(sea);
	REQUIRE_FALSE(map.empty());
	CHECK(open(own)->farWaterMap() == nullptr);

	LandscapeExportPack pack;
	pack.source = own;
	std::filesystem::copy_file(own, copy);
	const uint64_t identity = open(own)->identity();
	REQUIRE_MESSAGE(finishExportedPack(pack, copy, &err), err);
	REQUIRE(open(copy)->farWaterMap());
	CHECK(*open(copy)->farWaterMap() == map);
	CHECK(open(copy)->identity() == identity);
	CHECK(open(own)->farWaterMap() == nullptr);   // the author's file is untouched
	LandscapeTile t;
	CHECK(open(copy)->load({ 7, 7 }, -1, t));
	CHECK(open(copy)->coarse() != nullptr);

	// Finished again (the section is replaced, not doubled); taken out, the plain pack is back.
	const auto size = std::filesystem::file_size(copy);
	REQUIRE(finishExportedPack(pack, copy, &err));
	CHECK(std::filesystem::file_size(copy) == size);
	REQUIRE(landscapePackSetTails(copy.string(), nullptr, nullptr, &err));
	CHECK(open(copy)->farWaterMap() != nullptr);
	const std::vector<uint8_t> none;
	REQUIRE(landscapePackSetTails(copy.string(), nullptr, nullptr, &err, &none));
	CHECK(std::filesystem::file_size(copy) == std::filesystem::file_size(own));

	// An edit beside the project's pack dries a tile: the shipped map is of the edited tiles.
	{
		LandscapeEditSource edits(open(own));
		edits.setWorldId(identity);
		LandscapeTile dry = sea.generate({ 5, 5 });
		dry.waterCoverage.clear();
		dry.waterOwner.clear();
		edits.set({ { { 5, 5 }, std::make_shared<const LandscapeTile>(dry) } });
		pack.editsFile = landscapeEditsFile(own);
		REQUIRE_MESSAGE(edits.save(pack.editsFile, &err), err);
	}
	std::filesystem::copy_file(own, copy, std::filesystem::copy_options::overwrite_existing);
	REQUIRE_MESSAGE(finishExportedPack(pack, copy, &err), err);
	REQUIRE(open(copy)->farWaterMap());
	CHECK(*open(copy)->farWaterMap() != map);
	CHECK(*open(copy)->farWaterMap() == LandscapeFarWater::bakeMap(*open(copy)));
	std::filesystem::remove_all(root);
}

TEST_CASE("far water: a backdrop is blended before what stands in front of it, however near its middle is")
{
	DrawCall sea, smoke, glass;
	sea.backdrop = true;                                                        // its block's middle is beside the camera
	sea.transform = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -2));
	smoke.transform = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -500));
	glass.transform = glm::translate(glm::mat4(1.0f), glm::vec3(0, 0, -20));
	std::vector<const DrawCall*> v = { &glass, &sea, &smoke };
	RenderSorter::sortBackToFront(v, glm::vec3(0.0f));
	CHECK(v[0] == &sea);
	CHECK(v[1] == &smoke);
	CHECK(v[2] == &glass);
}
