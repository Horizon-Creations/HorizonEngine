// The headless dump's witnesses that stand on a landscape (HE_DUMP_AUTOLAND, _WATERLAKE, …).
//
// They are back from before topic 355 step 11 with the same switches, cameras and scenarios. Each authors its ground as it did
// then, as a TerrainComponent, and the end of buildDumpGroundWitnesses turns that into a tile world with the editor's own
// scene conversion; dumpFrameHeadless then streams it in. The conversion moves the scene so the pack starts at 0,0, and the
// camera moves with it, so every witness keeps its HE_DUMP_CAM* views (positions in the log are the moved ones).
//
// Not brought back, because a tile ground has nothing for them to show:
//   HE_DUMP_TRAILTESS, TRAILDRAG's refine / LOD / seam timings and chunk fingerprints: tiles carry no tessellated trails.
//   HE_DUMP_WATERTESS, the spray (HE_DUMP_PARTICLESECS) and its fall logs, the per-sheet material and vertex logs: tile water
//   has one material and raises no spray.
//   HE_DUMP_SAVESCENE / _AUTOLANDSAVE: they wrote a scene for perf captures, not a picture of their own.
//   FOLIAGETEST's scatter time: the tiles scatter on jobs.
#include "EditorApplication.h"

#include <Diagnostics/Log.h>
#include <Diagnostics/Logger.h>
#include <ContentManager/Assets.h>
#include <ContentManager/DefaultAssets.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <HorizonRendering/GiLandscape.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/LandscapeProxyComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/MeshComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/WaterObstacleComponent.h>
#include <HorizonScene/LandscapePackBuild.h>
#include <HorizonScene/LayerMeshPresets.h>
#include <HorizonScene/TerrainGenerate.h>
#include <HorizonScene/TerrainMeshGenerator.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/TrailSystem.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/WaterBrush.h>
#include <HorizonScene/WaterLake.h>
#include <HorizonScene/WaterQuery.h>
#include <HorizonScene/WaterRipples.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <functional>
#include <sstream>
#include <thread>

namespace
{
float envFloat(const char* name, float def)
{
	const char* v = std::getenv(name);
	return v && *v ? static_cast<float>(std::atof(v)) : def;
}

bool envOn(const char* name)
{
	const char* v = std::getenv(name);
	return v && *v && *v != '0';
}

TerrainComponent flatGround(float size, uint32_t resolution)
{
	TerrainComponent tc;
	tc.sizeX = tc.sizeZ = size;
	tc.resolution  = resolution;
	tc.heightScale = 0.0f;
	tc.seed        = 0;
	return tc;
}

// A node graph as a material of the content manager (codegen, textures, GI fold).
HE::UUID graphMaterial(ContentManager& cm, const char* name, const HE::MaterialGraph& g)
{
	MaterialAsset am;
	am.type = HE::AssetType::Material;
	am.name = name;
	am.nodeGraphJson = HE::materialGraphToJson(g);
	const HE::UUID id = cm.registerMaterial(std::move(am));
	cm.regenerateMaterialFromGraph(id);
	return id;
}

HE::UUID flatColorMaterial(ContentManager& cm, const char* name, float r, float g, float b)
{
	HE::MaterialGraph graph;
	const int out = graph.addNode(HE::MatNodeType::Output);
	const int col = graph.addNode(HE::MatNodeType::ConstColor);
	graph.findNode(col)->p[0] = r; graph.findNode(col)->p[1] = g; graph.findNode(col)->p[2] = b;
	graph.connect(col, 0, out, HE::kMatOutputBaseColorPin);
	return graphMaterial(cm, name, graph);
}

HE::UUID mirrorMaterial(ContentManager& cm, const char* name, float roughness)
{
	MaterialAsset mirror;
	mirror.type = HE::AssetType::Material;
	mirror.name = name;
	mirror.baseColor[0] = mirror.baseColor[1] = mirror.baseColor[2] = 0.9f;
	mirror.metallic  = 1.0f;
	mirror.roughness = roughness;
	return cm.registerMaterial(std::move(mirror));
}

Entity addCube(HorizonWorld& world, const char* name, glm::vec3 pos, float yawDeg, glm::vec3 scale, HE::UUID material = {})
{
	auto& reg = world.registry();
	const Entity e = world.createEntity(name);
	TransformComponent tf;
	tf.position = pos;
	tf.rotation = glm::vec3(0.0f, yawDeg, 0.0f);
	tf.scale    = scale;
	reg.emplace<TransformComponent>(e, tf);
	reg.emplace<MeshComponent>(e, MeshComponent{ HE::kDefaultCubeMeshId });
	if (material != HE::UUID{}) reg.emplace<MaterialComponent>(e, MaterialComponent{ material });
	return e;
}

// The texture group HE_DUMP_AUTOLANDGROUP names (default Mountains).
const HE::AutoLandscapeGroup& witnessGroup()
{
	if (const char* gn = std::getenv("HE_DUMP_AUTOLANDGROUP"); gn && *gn)
		for (const HE::AutoLandscapeGroup& g : HE::kAutoLandscapeGroups)
			if (std::string_view(gn) == g.name) return g;
	return HE::autoLandscapeGroup(HE::AutoLandscapeGroupId::Mountains);
}
}

void EditorApplication::buildDumpGroundWitnesses(IRenderer* r)
{
	if (!m_editorWorld) return;
	auto& reg = m_editorWorld->registry();
	std::function<void(glm::vec3)> stampTrails;   // HE_DUMP_TRAILTEST, run once the conversion has said where the ground went
	auto placeGround = [&](const char* name, glm::vec3 at, const TerrainComponent& tc, HE::UUID material = {})
	{
		m_dumpTileGround = true;
		const Entity land = m_editorWorld->createEntity(name);
		TransformComponent tf;
		tf.position = at;
		reg.emplace<TransformComponent>(land, tf);
		reg.emplace<TerrainComponent>(land, tc);
		if (material != HE::UUID{}) reg.emplace<MaterialComponent>(land, MaterialComponent{ material });
		return land;
	};

	// ── GI heightfield (HE_DUMP_GIHFTEST=1): 300 m of hills and a ridge with three crates standing on them.
	if (const char* hw = std::getenv("HE_DUMP_GIHFTEST"); hw && *hw)
	{
		TerrainComponent ltc = flatGround(300.0f, 257);
		ltc.sculptHeights.resize(static_cast<size_t>(ltc.resolution) * ltc.resolution);
		auto hillAt = [](float x, float z) {
			auto bump = [](float x, float z, float cx, float cz, float r, float h) {
				const float d = std::sqrt((x - cx) * (x - cx) + (z - cz) * (z - cz)) / r;
				return d >= 1.0f ? 0.0f : h * 0.5f * (1.0f + std::cos(d * 3.14159265f));
			};
			float h = 1.5f * std::sin(x * 0.05f) * std::cos(z * 0.04f);
			h += bump(x, z, -40.0f, -30.0f, 70.0f, 28.0f);
			h += bump(x, z,  50.0f,  40.0f, 45.0f, 16.0f);
			// a ridge along X at z = 60
			h += 22.0f * std::exp(-((z - 60.0f) * (z - 60.0f)) / (2.0f * 8.0f * 8.0f)) * (0.5f + 0.5f * std::cos(x * 0.03f));
			return h;
		};
		for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
			for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
			{
				const float x = -150.0f + 300.0f * float(xi) / float(ltc.resolution - 1);
				const float z = -150.0f + 300.0f * float(zi) / float(ltc.resolution - 1);
				ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] = hillAt(x, z);
			}
		placeGround("GiHfLandscape", glm::vec3(0.0f), ltc);
		const glm::vec2 crates[3] = { { -100.0f, 20.0f }, { 20.0f, -60.0f }, { 90.0f, 80.0f } };
		for (const glm::vec2& c : crates)
			addCube(*m_editorWorld, "GiHfCrate", glm::vec3(c.x, hillAt(c.x, c.y) + 2.0f, c.y), 0.0f, glm::vec3(4.0f));
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_GIHFTEST landscape with hills and three crates added");
	}

	// ── Texture arrays (HE_DUMP_TEXARRAY=1, Thema 158) and texture bombing (HE_DUMP_TEXBOMB=1) ──
	// A flat landscape with an UNLIT graph material: five stripes across U = slices 0..4 of the engine arrays (Grass, Dirt,
	// Rock, Snow, WetGround), four bands across V. Unlit, so the frame IS the sampled texels.
	// The ground is one tile (128 m: the tile ground's UV spans the world, so the stripes span the ground), 1.28 times the
	// 100 m it was, and 1.28 times as far below the repro scripts' camera at y = 392: the same picture on screen.
	constexpr float kArraySize = 128.0f, kArrayY = 392.0f - 1.28f * 92.0f;
	// TEXARRAY bands: Albedo array / Normal array / Mask array / the 2D Rock albedo. =slice2 is the negative control (every
	// stripe reads Rock); =fallback drives every MISMATCH path instead: band 1 a missing array (the white array), band 2 a 2D
	// asset through an array slot (one slice, Rock), band 3 the real albedo array, band 4 that array through a 2D slot (Grass).
	if (const char* ta = std::getenv("HE_DUMP_TEXARRAY"); ta && *ta)
	{
		const bool fixedSlice = std::string_view(ta) == "slice2";
		const bool fallback = std::string_view(ta) == "fallback";
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		g.findNode(out)->p[0] = 0.0f; // unlit
		const int raw = g.addNode(HE::MatNodeType::UV);           // 0..1 over the terrain
		const int uvT = g.addNode(HE::MatNodeType::UV);           // the texture's tiling
		g.findNode(uvT)->p[0] = g.findNode(uvT)->p[1] = 10.0f;
		const int split = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(raw, 0, split, 0);
		auto constF = [&](float v) {
			const int c = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(c)->p[0] = v;
			return c;
		};
		// slice = u * 5 - 0.5: rounded to the nearest layer by the node, that is floor(u * 5).
		int slice = -1;
		if (fixedSlice)
			slice = constF(2.0f);
		else
		{
			const int mul = g.addNode(HE::MatNodeType::Multiply);
			g.connect(split, 0, mul, 0);
			g.connect(constF(5.0f), 0, mul, 1);
			slice = g.addNode(HE::MatNodeType::Subtract);
			g.connect(mul, 0, slice, 0);
			g.connect(constF(0.5f), 0, slice, 1);
		}
		const char* kArrays[3] = { "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset",
		                           "Engine/Textures/Landscape/T_Landscape_Normal_Array.hasset",
		                           "Engine/Textures/Landscape/T_Landscape_Mask_Array.hasset" };
		if (fallback)
		{
			kArrays[0] = "Engine/Textures/Landscape/T_Landscape_Missing_Array.hasset";
			kArrays[1] = "Engine/Textures/Landscape/T_Landscape_Rock_Albedo.hasset";
			kArrays[2] = "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset";
		}
		int band[4];
		for (int i = 0; i < 3; ++i)
		{
			band[i] = g.addNode(HE::MatNodeType::TextureArraySample);
			g.findNode(band[i])->s = kArrays[i];
			g.connect(uvT, 0, band[i], 0);
			g.connect(slice, 0, band[i], 1);
		}
		band[3] = g.addNode(HE::MatNodeType::TextureSample);
		g.findNode(band[3])->s = fallback ? "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset"
		                                  : "Engine/Textures/Landscape/T_Landscape_Rock_Albedo.hasset";
		g.connect(uvT, 0, band[3], 0);
		// Normal Map Array on the Normal pin: compiled and bound on every backend even though an unlit frame does not show it.
		const int nrm = g.addNode(HE::MatNodeType::NormalMapArraySample);
		g.findNode(nrm)->s = kArrays[1];
		g.connect(uvT, 0, nrm, 0);
		g.connect(slice, 0, nrm, 1);
		g.connect(nrm, 0, out, HE::kMatOutputNormalPin);
		// Bands across V: v < 0.25 → Albedo, < 0.5 → Normal, < 0.75 → Mask, else 2D.
		int pick = band[3];
		for (int i = 2; i >= 0; --i)
		{
			const int less = g.addNode(HE::MatNodeType::Less);
			g.connect(split, 1, less, 0);
			g.connect(constF(0.25f * static_cast<float>(i + 1)), 0, less, 1);
			const int sel = g.addNode(HE::MatNodeType::If);
			g.connect(less, 0, sel, 0);
			g.connect(band[i], 0, sel, 1);
			g.connect(pick, 0, sel, 2);
			pick = sel;
		}
		g.connect(pick, 0, out, HE::kMatOutputBaseColorPin);
		const HE::UUID amId = graphMaterial(contentManager(), "TextureArrayWitness", g);
		placeGround("TextureArrayLandscape", glm::vec3(0.0f, kArrayY, 0.0f), flatGround(kArraySize, 33), amId);
		const MaterialAsset* ma = contentManager().getMaterial(amId);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TEXARRAY witness landscape added (%s, %zu graph textures, array mask %u)",
			fallback ? "fallback paths" : fixedSlice ? "slice 2 everywhere" : "slices 0..4",
			ma ? ma->graphTexturePaths.size() : size_t(0), ma ? HE::matGlslTextureArrayMask(ma->customShaderFragGlsl) : 0u);
	}
	// TEXBOMB bands: the PLAIN Albedo array read (the reference); the Albedo array through Texture Array Bombing; (N.x, height,
	// N.z) = the bombed normal's world X/Z around the bombed Mask's height, whose gradient must follow them in every hex; the Mask
	// array bombed. =off reads bands 2..4 plainly (the control), =seed7 moves every hex, =mismatch reads the normal on another seed.
	if (const char* tb = std::getenv("HE_DUMP_TEXBOMB"); tb && *tb)
	{
		const std::string_view mode(tb);
		const bool off      = mode == "off";
		const float seed    = mode == "seed7" ? 7.0f : 0.0f;
		const float nrmSeed = mode == "mismatch" ? seed + 1.0f : seed;

		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		g.findNode(out)->p[0] = 0.0f; // unlit
		const int raw = g.addNode(HE::MatNodeType::UV);
		const int uvT = g.addNode(HE::MatNodeType::UV);
		g.findNode(uvT)->p[0] = g.findNode(uvT)->p[1] = 10.0f;
		const int split = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(raw, 0, split, 0);
		auto constF = [&](float v) {
			const int c = g.addNode(HE::MatNodeType::ConstFloat);
			g.findNode(c)->p[0] = v;
			return c;
		};
		// slice = u * 5 - 0.5 → floor(u * 5) after the node's rounding.
		const int mul5 = g.addNode(HE::MatNodeType::Multiply);
		g.connect(split, 0, mul5, 0);
		g.connect(constF(5.0f), 0, mul5, 1);
		const int slice = g.addNode(HE::MatNodeType::Subtract);
		g.connect(mul5, 0, slice, 0);
		g.connect(constF(0.5f), 0, slice, 1);
		auto read = [&](HE::MatNodeType bombed, HE::MatNodeType plain, const char* path, float s) {
			const int n = g.addNode(off ? plain : bombed);
			g.findNode(n)->s = path;
			if (!off) g.findNode(n)->p[2] = s;
			g.connect(uvT, 0, n, 0);
			g.connect(slice, 0, n, 1);
			return n;
		};
		const char* kAlb = "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset";
		const char* kNrm = "Engine/Textures/Landscape/T_Landscape_Normal_Array.hasset";
		const char* kMsk = "Engine/Textures/Landscape/T_Landscape_Mask_Array.hasset";
		int band[4];
		band[0] = g.addNode(HE::MatNodeType::TextureArraySample);
		g.findNode(band[0])->s = kAlb;
		g.connect(uvT, 0, band[0], 0);
		g.connect(slice, 0, band[0], 1);
		band[1] = read(HE::MatNodeType::TextureArrayBombSample, HE::MatNodeType::TextureArraySample, kAlb, seed);
		band[3] = read(HE::MatNodeType::TextureArrayBombSample, HE::MatNodeType::TextureArraySample, kMsk, seed);
		const int nrm = read(HE::MatNodeType::NormalMapArrayBombSample, HE::MatNodeType::NormalMapArraySample, kNrm, nrmSeed);
		// Band 3: (N.x * 0.5 + 0.5, height, N.z * 0.5 + 0.5).
		const int nSplit = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(nrm, 0, nSplit, 0);
		const int mSplit = g.addNode(HE::MatNodeType::SplitRGBA);
		g.connect(band[3], 0, mSplit, 0);
		auto toUnit = [&](int pin) {
			const int m = g.addNode(HE::MatNodeType::Multiply);
			g.connect(nSplit, pin, m, 0);
			g.connect(constF(0.5f), 0, m, 1);
			const int a = g.addNode(HE::MatNodeType::Add);
			g.connect(m, 0, a, 0);
			g.connect(constF(0.5f), 0, a, 1);
			return a;
		};
		band[2] = g.addNode(HE::MatNodeType::Combine3);
		g.connect(toUnit(0), 0, band[2], 0);
		g.connect(mSplit, 2, band[2], 1);
		g.connect(toUnit(2), 0, band[2], 2);
		int pick = band[3];
		for (int i = 2; i >= 0; --i)
		{
			const int less = g.addNode(HE::MatNodeType::Less);
			g.connect(split, 1, less, 0);
			g.connect(constF(0.25f * static_cast<float>(i + 1)), 0, less, 1);
			const int sel = g.addNode(HE::MatNodeType::If);
			g.connect(less, 0, sel, 0);
			g.connect(band[i], 0, sel, 1);
			g.connect(pick, 0, sel, 2);
			pick = sel;
		}
		g.connect(pick, 0, out, HE::kMatOutputBaseColorPin);
		const HE::UUID amId = graphMaterial(contentManager(), "TextureBombWitness", g);
		placeGround("TextureBombLandscape", glm::vec3(0.0f, kArrayY, 0.0f), flatGround(kArraySize, 33), amId);
		const MaterialAsset* ma = contentManager().getMaterial(amId);
		size_t grids = 0;
		if (ma)
			for (size_t at = ma->customShaderFragGlsl.find("heBombGrid(n"); at != std::string::npos;
			     at = ma->customShaderFragGlsl.find("heBombGrid(n", at + 1)) ++grids;
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TEXBOMB witness landscape added (mode %s, %zu graph textures, array mask %u, %zu hex grid(s))",
			tb, ma ? ma->graphTexturePaths.size() : size_t(0), ma ? HE::matGlslTextureArrayMask(ma->customShaderFragGlsl) : 0u, grids);
	}

	// ── Foliage (HE_DUMP_FOLIAGETEST=<N>, Thema 163) ─────────────────────────
	// A flat landscape with ONE foliage layer of about N instances of a built-in mesh: a repeatable subject for the cost of
	// scattered vegetation. The tiles scatter it, so the side is rounded up to whole tiles (the field is the world) and the
	// log line after the stream-in carries the count that was placed.
	//   HE_DUMP_FOLIAGESIZE=<m>        terrain side, default 400 m (→ 512), centred on 0,0,0
	//   HE_DUMP_FOLIAGEDIST=<m>        drawDistance, default 1e6
	//   HE_DUMP_FOLIAGEMESH=cube|sphere  default cube
	//   HE_DUMP_FOLIAGESCALE=<min>,<max> instance scale, default 0.5,1.0
	//   HE_DUMP_FOLIAGESEED=<n>        scatter seed, default 42
	//   HE_DUMP_FOLIAGELOD=<from>[:mesh[:density]],...  detail levels, see below
	// A view over the middle of the field is CAMX=0 CAMY=40 CAMZ=-120 PITCH=-20.
	if (const char* ft = std::getenv("HE_DUMP_FOLIAGETEST"); ft && *ft)
	{
		const long  want = std::max(1L, std::atol(ft));
		float side = std::max(10.0f, envFloat("HE_DUMP_FOLIAGESIZE", 400.0f));
		const float tileM = HE::landscapeGeometryForTerrain(side, 129).tileM;
		side = std::ceil(side / tileM) * tileM;
		const bool  sphere = [] { const char* m = std::getenv("HE_DUMP_FOLIAGEMESH");
		                          return m && std::string_view(m) == "sphere"; }();
		float scaleMin = 0.5f, scaleMax = 1.0f;
		if (const char* sc = std::getenv("HE_DUMP_FOLIAGESCALE"); sc && *sc)
		{
			const char* comma = std::strchr(sc, ',');
			scaleMin = static_cast<float>(std::atof(sc));
			scaleMax = comma ? static_cast<float>(std::atof(comma + 1)) : scaleMin;
		}
		FoliageComponent fol;
		FoliageLayer&    fl = fol.layers[0];
		fl.meshAssetId  = sphere ? HE::UUID{ 257ULL, 1ULL } : HE::kDefaultCubeMeshId;
		// +0.5 per tile: the scatter takes int(area * density), and float rounding must not cost the last instance.
		fl.density      = (static_cast<float>(want) + 0.5f * (side / tileM) * (side / tileM)) / (side * side);
		fl.seed         = static_cast<int>(envFloat("HE_DUMP_FOLIAGESEED", 42.0f));
		fl.minScale     = scaleMin;
		fl.maxScale     = scaleMax;
		fl.drawDistance = envFloat("HE_DUMP_FOLIAGEDIST", 1.0e6f);
		// HE_DUMP_FOLIAGEMAT=graph: a node-graph material (flat magenta) instead of the built-in PBR; =wind adds a Wind Sway
		// node on the WPO pin (pin it with HE_DUMP_WINDSPEED and HE_SKY_TIME, A/B against HE_GRAPH_INSTANCING=0); =displace
		// puts a constant height (HE_DUMP_DISPCONST metres, default 0.1) on the Displacement pin (A/B against HE_TESSELLATION=0);
		// =masked cuts every other cell of a checker out of each face (the alpha-cut velocity witness, HE_TAA_STATICVEL).
		const char* fm = std::getenv("HE_DUMP_FOLIAGEMAT");
		const bool  windMat = fm && std::string_view(fm) == "wind";
		const bool  dispMat = fm && std::string_view(fm) == "displace";
		const bool  maskMat = fm && std::string_view(fm) == "masked";
		if (fm && (std::string_view(fm) == "graph" || windMat || dispMat || maskMat))
		{
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			g.findNode(col)->p[0] = 0.9f; g.findNode(col)->p[1] = 0.1f; g.findNode(col)->p[2] = 0.8f;
			g.connect(col, 0, out, 0);
			if (windMat)
				g.connect(g.addNode(HE::MatNodeType::WindSway), 0, out, HE::kMatOutputWPOPin);
			if (maskMat)
			{
				g.findNode(out)->p[1] = static_cast<float>(HE::MatBlendMode::Masked);
				g.findNode(out)->p[2] = 0.5f;
				const int uv = g.addNode(HE::MatNodeType::UV);   // explicit: an unwired UV pin may read zero
				const int ck = g.addNode(HE::MatNodeType::Checker);
				g.connect(uv, 0, ck, 0);
				g.connect(ck, 0, out, HE::kMatOutputOpacityPin);
			}
			if (dispMat)
			{
				const int height = g.addNode(HE::MatNodeType::ConstFloat);
				g.findNode(height)->p[0] = envFloat("HE_DUMP_DISPCONST", 0.1f);
				g.connect(height, 0, out, HE::kMatOutputDisplacementPin);
				HE::MatTessSettings& t = g.findNode(out)->tess;
				t.maxFactor = 8.0f; t.fadeNear = 20.0f; t.fadeFar = 60.0f; t.maxDisplacement = 1.0f;
			}
			fl.materialAssetId = graphMaterial(contentManager(),
				windMat ? "FoliageWindTest" : dispMat ? "FoliageDisplaceTest" : maskMat ? "FoliageMaskedTest" : "FoliageGraphTest", g);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGEMAT=%s", fm);
		}
		// HE_DUMP_FOLIAGELOD=<from>[:cube|sphere|card[:density]],... adds detail levels (Thema 182): e.g. "30:sphere,60:card:0.5".
		// A level without a mesh only thins the layer's. "card" is the engine's cross-card FILE, loaded here.
		if (const char* fd = std::getenv("HE_DUMP_FOLIAGELOD"); fd && *fd)
		{
			const std::string spec(fd);
			for (size_t at = 0; at < spec.size() && fl.lods.size() < FoliageLayer::kMaxLods;)
			{
				const size_t end = std::min(spec.find(',', at), spec.size());
				const std::string item = spec.substr(at, end - at);
				at = end + 1;
				FoliageLod d;
				d.distance = static_cast<float>(std::atof(item.c_str()));
				const size_t c1 = item.find(':');
				if (c1 != std::string::npos)
				{
					const size_t c2 = item.find(':', c1 + 1);
					const std::string mesh = item.substr(c1 + 1, c2 == std::string::npos ? std::string::npos : c2 - c1 - 1);
					if (mesh == "cube")   d.meshAssetId = HE::kDefaultCubeMeshId;
					if (mesh == "sphere")   // an engine FILE too: not resident until loaded
						d.meshAssetId = contentManager().loadAsset("Engine/Meshes/Sphere.hasset");
					if (mesh == "card")
					{
						const HE::UUID card = contentManager().loadAsset("Engine/Meshes/CrossCard.hasset");
						HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGELOD cross card %s",
						            card == HE::kEngineCrossCardMeshId ? "loaded with its engine UUID" : "NOT loaded");
						d.meshAssetId = HE::kEngineCrossCardMeshId;
					}
					if (c2 != std::string::npos) d.density = std::clamp(static_cast<float>(std::atof(item.c_str() + c2 + 1)), 0.0f, 1.0f);
				}
				fl.lods.push_back(d);
			}
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGELOD %zu level(s) from '%s'", fl.lods.size(), fd);
		}
		// HE_DUMP_FOLIAGEIMPOSTOR=<from>:<card path>:<material path> adds a baked impostor level (Thema 331): project files,
		// so the dump needs the project in the config (LastProjectPath).
		if (const char* ip = std::getenv("HE_DUMP_FOLIAGEIMPOSTOR"); ip && *ip && fl.lods.size() < FoliageLayer::kMaxLods)
		{
			const std::string spec(ip);
			const size_t c1 = spec.find(':'), c2 = c1 == std::string::npos ? c1 : spec.find(':', c1 + 1);
			if (c2 != std::string::npos)
			{
				FoliageLod d;
				d.distance = static_cast<float>(std::atof(spec.c_str()));
				d.meshAssetId     = contentManager().loadAsset(spec.substr(c1 + 1, c2 - c1 - 1));
				d.materialAssetId = contentManager().loadAsset(spec.substr(c2 + 1));
				const MaterialAsset* im = contentManager().getMaterial(d.materialAssetId);
				const std::string atlas = im && !im->texturePaths.empty() ? im->texturePaths[0] : std::string{};
				const HE::UUID atlasId = atlas.empty() ? HE::UUID{} : contentManager().loadAsset(atlas);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGEIMPOSTOR card %s, material %s, atlas '%s' %s",
				            d.meshAssetId == HE::UUID{} ? "NOT loaded" : "loaded",
				            d.materialAssetId == HE::UUID{} ? "NOT loaded" : "loaded", atlas.c_str(),
				            atlasId == HE::UUID{} ? "NOT loaded" : "loaded");
				fl.lods.push_back(d);
			}
		}
		const Entity land = placeGround("FoliageTestField", glm::vec3(0.0f), flatGround(side, 129));
		reg.emplace<FoliageComponent>(land, fol);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_FOLIAGETEST witness field added (%ld instances asked, %s, %.0f m square, scale %.2f-%.2f, drawDistance %.0f)",
			want, sphere ? "sphere" : "cube", side, scaleMin, scaleMax, fl.drawDistance);
	}

	// ── Auto landscape material (HE_DUMP_AUTOLAND, Thema 158) ────────────────
	// A 128 m landscape at y=300 whose relief is ANALYTIC: a flat plain (x < -24), a smoothstep ramp up to a 40 m plateau
	// (-24..8, slope 0 → ~62° → 0), the plateau (x > 8). Constant along Z. Snow Height is moved to y=320, so snow covers the
	// plateau and the upper ramp, rock the steep middle, grass/dirt and puddles the plain.
	//   =1 / lit    the SHIPPED asset through a Material Instance overriding Snow Height
	//   =nobomb     the same with the "Texture Bombing" switch off
	//   =masks / ground / normal / surface / basecolor   unlit views of the builder graph
	//   =builtin    the default terrain material;  =plaingraph a lit constant grey;  =rawconst the oracle of HE_DUMP_RAWTEST
	// HE_DUMP_AUTOLANDGROUP, _AUTOLANDHEIGHT / _AUTOLANDRAMP (metres), _AUTOLANDMIX=1 (the mix material, Forest left, Desert
	// right), _AUTOLANDX=<m> (the ground that far along X, Thema 357), _AUTOLANDSIZE=<m, 128..2048>.
	if (const char* al = std::getenv("HE_DUMP_AUTOLAND"); al && *al)
	{
		const std::string_view mode(al);
		const bool masks   = mode == "masks";
		const bool ground  = mode == "ground";
		const bool noBomb  = mode == "nobomb";
		const bool builtin = mode == "builtin";
		const bool normalV = mode == "normal";
		const bool surface = mode == "surface";
		const bool baseCol = mode == "basecolor";
		const HE::AutoLandscapeGroup& group = witnessGroup();
		constexpr float kBaseY = 300.0f;
		auto envMetres = [](const char* name, float def) { const float f = envFloat(name, def); return f > 0.0f ? f : def; };
		const float kPlateau = envMetres("HE_DUMP_AUTOLANDHEIGHT", 40.0f);
		const float kRamp    = envMetres("HE_DUMP_AUTOLANDRAMP", 32.0f);
		const bool mixWitness = envOn("HE_DUMP_AUTOLANDMIX");
		const float snowHeight = kBaseY + (mixWitness ? 400.0f : 20.0f);   // the mix witness shows ground, not snow
		HE::UUID amId{};
		std::string what;
		if (builtin)
			what = "default terrain material";
		else if (mode == "plaingraph" || mode == "rawconst")
		{
			HE::MaterialGraph g;
			const int out = g.addNode(HE::MatNodeType::Output);
			const int col = g.addNode(HE::MatNodeType::ConstColor);
			if (mode == "rawconst")
			{
				g.findNode(out)->p[0] = 0.0f;
				g.findNode(col)->p[0] = 0.2f; g.findNode(col)->p[1] = 0.4f; g.findNode(col)->p[2] = 0.6f;
			}
			g.connect(col, 0, out, HE::kMatOutputBaseColorPin);
			amId = graphMaterial(contentManager(), "AutoLandscapePlainGraph", g);
			what = "plain graph material";
		}
		else if (masks || ground || normalV || surface || baseCol)
		{
			HE::AutoLandscapeGraph built = HE::buildAutoLandscapeGraph(
				masks   ? HE::AutoLandscapeView::MasksRockSnowWater :
				ground  ? HE::AutoLandscapeView::MasksDirtWet :
				baseCol ? HE::AutoLandscapeView::BaseColor :
				normalV ? HE::AutoLandscapeView::Normal : HE::AutoLandscapeView::Surface, group.id,
				false, false, /*seasons=*/true);   // the shipped arrays hold the season blocks (Thema 330)
			for (HE::MatGraphNode& n : built.graph.nodes)
				if (n.type == HE::MatNodeType::ParamFloat && n.s == HE::kAutoLandscapeParamSnowHeight)
					n.p[0] = snowHeight;
			amId = graphMaterial(contentManager(), "AutoLandscapeMaskWitness", built.graph);
			what = masks ? "masks rock/snow/water" : ground ? "masks dirt/wet/flat"
			     : baseCol ? "unlit albedo" : normalV ? "final normal" : "AO/roughness";
		}
		else
		{
			const char* parentPath = mixWitness ? HE::kAutoLandscapeMixMaterialPath : group.materialPath;
			const HE::UUID parentId = mixWitness ? HE::kAutoLandscapeMixMaterialId : group.materialId;
			const HE::UUID parent = contentManager().loadAsset(parentPath);
			MaterialAsset inst;
			inst.type = HE::AssetType::Material;
			inst.name = "AutoLandscapeWitness";
			inst.parentMaterialPath       = parentPath;
			inst.graphParamNames          = { HE::kAutoLandscapeParamSnowHeight };
			inst.shaderParamData          = { snowHeight, 0.0f, 0.0f, 0.0f };
			inst.instanceOverriddenParams = { HE::kAutoLandscapeParamSnowHeight };
			if (noBomb)
			{
				inst.instanceSwitchNames  = { HE::kAutoLandscapeSwitchBombing };
				inst.instanceSwitchValues = { 0 };
			}
			amId = contentManager().registerMaterial(std::move(inst));
			contentManager().syncMaterialInstance(amId);
			what = std::string(parent == parentId ? "shipped asset" : "ASSET NOT FOUND")
			     + (mixWitness ? " (mix)" : std::string(" (") + group.name + ")")
			     + (noBomb ? ", bombing off" : ", bombing on");
		}

		const float landSize = std::clamp(envFloat("HE_DUMP_AUTOLANDSIZE", 128.0f), 128.0f, 2048.0f);
		TerrainComponent ltc = flatGround(landSize, static_cast<uint32_t>(landSize) + 1);   // one vertex per metre
		ltc.sculptHeights.resize(static_cast<size_t>(ltc.resolution) * ltc.resolution);
		for (uint32_t zi = 0; zi < ltc.resolution; ++zi)
			for (uint32_t xi = 0; xi < ltc.resolution; ++xi)
			{
				const float x = -0.5f * landSize + static_cast<float>(xi);
				const float t = std::clamp((x + 24.0f) / kRamp, 0.0f, 1.0f);
				ltc.sculptHeights[static_cast<size_t>(zi) * ltc.resolution + xi] = kPlateau * t * t * (3.0f - 2.0f * t);
			}
		if (mixWitness)
		{
			ltc.weightRes = 256;
			TerrainPaint::ensureWeightmap(ltc);
			TerrainPaint::enableGroupMix(ltc, static_cast<int>(HE::AutoLandscapeGroupId::Mountains));
			TerrainPaint::paintGroup(ltc, -34.0f, 0.0f, static_cast<int>(HE::AutoLandscapeGroupId::Forest),    26.0f, 8.0f, 1.0f);
			TerrainPaint::paintGroup(ltc,  34.0f, 0.0f, static_cast<int>(HE::AutoLandscapeGroupId::Desert),    26.0f, 8.0f, 1.0f);
			TerrainPaint::paintGroup(ltc,   0.0f, 44.0f, static_cast<int>(HE::AutoLandscapeGroupId::Grassland), 16.0f, 8.0f, 1.0f);
		}
		// HE_DUMP_AUTOLANDPAINT=1 (Thema 329): the two paint-only layers on the plain, carried into the tiles by the conversion:
		// Path (layer 6) as a 4 m wide track along z = -6 from x = -60 to -30, Water (layer 7, the river-bed pebbles) as a disc of
		// 8 m (+4 m falloff) at (-45, 14). HE_DUMP_AUTOLANDPAINTLAYER=<n>: the track in layer n instead and no disc (the control).
		// Camera: CAMX=-20 CAMY=315 CAMZ=0 PITCH=-20 YAW=-90. With RVT on give it HE_DUMP_FRAMES=90 (after 8 frames the plain
		// still showed without its sand and puddles, with a track in an older layer too).
		if (envOn("HE_DUMP_AUTOLANDPAINT"))
		{
			if (ltc.layerWeights.empty()) ltc.weightRes = 256;
			TerrainPaint::ensureWeightmap(ltc);
			const char* tl = std::getenv("HE_DUMP_AUTOLANDPAINTLAYER");
			const bool trackOnly = tl && *tl;
			const int pathLayer = trackOnly ? std::atoi(tl) : static_cast<int>(HE::AutoLandscapePaintLayer::Path);
			for (float x = -60.0f; x <= -30.0f; x += 1.0f)
				TerrainPaint::paint(ltc, x, -6.0f, pathLayer, 2.0f, 1.0f, 1.0f);
			if (!trackOnly)
				TerrainPaint::paint(ltc, -45.0f, 14.0f, static_cast<int>(HE::AutoLandscapePaintLayer::Water), 8.0f, 4.0f, 1.0f);
		}
		const Entity land = placeGround("AutoLandscape", glm::vec3(envFloat("HE_DUMP_AUTOLANDX", 0.0f), kBaseY, 0.0f), ltc, amId);
		// HE_DUMP_SEASON=<0..4> with the landscape witness (Thema 330 step 5): the Sky's season, a Sky added if the scene has
		// none (HE_DUMP_SKYTEST sets it the same way). With a --seasons material the ground follows it.
		if (const char* sv = std::getenv("HE_DUMP_SEASON"); sv && *sv)
		{
			if (m_editorWorld->environmentEntity() == entt::null) m_editorWorld->addSky();
			if (auto* e = reg.try_get<EnvironmentComponent>(m_editorWorld->environmentEntity()))
				e->season = wrapSeason(static_cast<float>(std::atof(sv)));
		}
		// HE_DUMP_TRAILTEST=1 (Thema 328): over the snow plateau (x 12..60) and the plain (x -100..-30, sand) footprints along
		// parallel lines (a press), two tracks DRAGGED through (z = -8 and z = -16: a groove with a heap on both sides) and a
		// set-down tyre line (z = -22). The pose looks toward -Z.
		if (envOn("HE_DUMP_TRAILTEST"))
			stampTrails = [this](glm::vec3 at)
			{
				HE::TrailField& tf = TrailSystem::runtime(*m_editorWorld).field;
				auto walk = [&](float x0, float x1, float z, HE::TrailSurface kind) {
					int i = 0;
					for (float x = x0; x < x1; x += 0.8f, ++i)
						tf.stampEllipse(at.x + x, at.z + z + ((i & 1) ? 0.25f : -0.25f), 0.4f, 0.17f, 0.0f, 0.9f, kind);
				};
				auto drag = [&](float x0, float x1, float z, HE::TrailSurface kind) {
					for (float x = x0; x < x1; x += 0.35f)   // one short segment per "frame", as gameplay calls it
						tf.plowCapsule(at.x + x, at.z + z, at.x + x + 0.35f, at.z + z, 0.35f, 0.7f, 0.55f, 0.55f, kind);
				};
				for (float z = -16.0f; z <= 16.0f; z += 4.0f)
				{
					if (z == -8.0f || z == -16.0f)
					{
						drag(12.0f, 60.0f, z, HE::TrailSurface::Snow);
						drag(-100.0f, -30.0f, z, HE::TrailSurface::Sand);
						continue;
					}
					walk(12.0f, 60.0f, z, HE::TrailSurface::Snow);
					walk(-100.0f, -30.0f, z, HE::TrailSurface::Sand);
				}
				tf.stampCapsule(at.x + 12.0f, at.z - 22.0f, at.x + 60.0f, at.z - 22.0f, 0.3f, 0.8f, HE::TrailSurface::Snow);
				tf.stampCapsule(at.x - 100.0f, at.z - 22.0f, at.x - 30.0f, at.z - 22.0f, 0.3f, 0.8f, HE::TrailSurface::Sand);
				HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILTEST stamped %zu texels on %zu pages", tf.activeTexels(), tf.pageCount());
			};
		const MaterialAsset* ma = contentManager().getMaterial(amId);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLAND witness landscape added "
			"(mode %s, %s, %zu graph textures, array mask %u, %zu params, snow at y=%.0f)",
			al, what.c_str(), ma ? ma->graphTexturePaths.size() : size_t(0),
			ma ? HE::matGlslTextureArrayMask(ma->customShaderFragGlsl) : 0u,
			ma ? ma->graphParamNames.size() : size_t(0), snowHeight);

		// HE_DUMP_AUTOLANDMESHES=tuft,pebble,rocka,..,snowdrift,fern,.. (Thema 180): a Foliage component on this landscape with
		// one layer per named kind, filled by its preset. Every level file is loaded here (a mesh the extractor cannot read gets
		// no box); the log says how many came with their engine UUID. Snow Drift's heightMin moves up with the snow line.
		//   HE_DUMP_AUTOLANDMESHDENS=<f> multiplies every density; _MESHSHADOW=0|1 no / every layer casts and counts for AO;
		//   _MESHRULES=0 drops the placement rules. Camera: CAMX=-30 CAMY=312 CAMZ=-50 PITCH=-18 YAW=30.
		if (const char* lm = std::getenv("HE_DUMP_AUTOLANDMESHES"); lm && *lm)
		{
			const float densMul = std::max(0.0f, envFloat("HE_DUMP_AUTOLANDMESHDENS", 1.0f));
			FoliageComponent fol;
			const std::string spec(lm);
			int made = 0, levelsAsked = 0, levelsLoaded = 0;
			for (size_t at = 0; at < spec.size();)
			{
				const size_t end = std::min(spec.find(',', at), spec.size());
				std::string item = spec.substr(at, end - at);
				at = end + 1;
				for (char& ch : item) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				const HE::LayerMeshKind kind = HE::layerMeshKindOfStem(item);   // a kind's file stem, any case
				if (kind == HE::LayerMeshKind::Count) continue;
				FoliageLayer* layer = made == 0 ? &fol.layers[0] : fol.addLayer();
				if (!layer) break;
				++made;
				HE::applyLayerMeshPreset(*layer, kind, group.id);
				layer->density *= densMul;
				if (const char* ru = std::getenv("HE_DUMP_AUTOLANDMESHRULES"); ru && *ru && std::atoi(ru) == 0)
				{
					layer->slopeMin = 0.0f; layer->slopeMax = 1.0f;
					layer->heightMin = -FoliageLayer::kNoHeightLimit; layer->heightMax = FoliageLayer::kNoHeightLimit;
				}
				if (const char* sh = std::getenv("HE_DUMP_AUTOLANDMESHSHADOW"); sh && *sh)
				{
					const bool on = std::atoi(sh) != 0;
					layer->castsShadow = on; layer->contributesAO = on;
					if (on && layer->shadowDistance <= 0.0f) layer->shadowDistance = 60.0f;
				}
				if (kind == HE::LayerMeshKind::SnowDrift)
					layer->heightMin = snowHeight + 6.0f;
				for (int n = 0; n < HE::layerMeshLevelCount(kind); ++n)
				{
					++levelsAsked;
					if (contentManager().loadAsset(HE::layerMeshLevelPath(kind, n)) == HE::layerMeshLevelId(kind, n)) ++levelsLoaded;
				}
			}
			reg.emplace<FoliageComponent>(land, fol);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMESHES %d layer(s), %d of %d level mesh(es) loaded with their engine UUID, density x%.2f",
				made, levelsLoaded, levelsAsked, densMul);
		}

		// HE_DUMP_AUTOLANDMIRROR=1 (Thema 173): two mirrors on the plain, for "does a mirror show the sky and the auto
		// material?". The camera-facing one (x -40, z -14) reflects the plain and the sky; the one yawed 45° (x -54, z -10)
		// throws its rays onto the rock slope and the snow plateau. Camera: CAMX=-40 CAMY=304 CAMZ=14 PITCH=-4.
		if (const char* mm = std::getenv("HE_DUMP_AUTOLANDMIRROR"); mm && *mm)
		{
			const HE::UUID mirrorId = mirrorMaterial(contentManager(), "AutoLandscapeMirror", 0.05f);
			addCube(*m_editorWorld, "AutoLandscapeMirror", glm::vec3(-40.0f, kBaseY + 5.0f, -14.0f), 0.0f, glm::vec3(14.0f, 10.0f, 0.4f), mirrorId);
			addCube(*m_editorWorld, "AutoLandscapeMirrorAngled", glm::vec3(-54.0f, kBaseY + 4.0f, -10.0f), 45.0f, glm::vec3(10.0f, 8.0f, 0.4f), mirrorId);
			// What a GI hit on this landscape is shaded with: the CPU fold of the material and its GI landscape entry
			// (GiLandscape.h), the numeric oracle for the mirror's colours. Re-fetched: registerMaterial may move the table.
			const MaterialAsset* lma = contentManager().getMaterial(amId);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMIRROR mirrors added (landscape GI fold: approxBaseColor %.3f %.3f %.3f, approxLayerCount %d)",
				lma ? lma->approxBaseColor[0] : -1.0f, lma ? lma->approxBaseColor[1] : -1.0f,
				lma ? lma->approxBaseColor[2] : -1.0f, lma ? lma->approxLayerCount : -1);
			HE::GiLandscape gl;
			HE::UUID    texId{};
			std::string texPath;
			const int slot = lma ? HE::giAutoLandscapeParams(*lma, {}, gl) : -1;
			if (slot >= 0)
			{
				if (static_cast<size_t>(slot) < lma->graphTextureIds.size())   texId   = lma->graphTextureIds[slot];
				if (static_cast<size_t>(slot) < lma->graphTexturePaths.size()) texPath = lma->graphTexturePaths[slot];
			}
			const TextureAsset* arr = slot >= 0 ? contentManager().resolveTextureRef(texId, texPath) : nullptr;
			const bool means = arr && HE::giAutoLandscapeSliceMeans(*arr, gl);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDMIRROR GI auto entry: slot %d, means %s "
				"(grass %.3f %.3f %.3f, dirt %.3f %.3f %.3f, rock %.3f %.3f %.3f, snow %.3f %.3f %.3f, "
				"puddle %.3f %.3f %.3f share %.2f), rock %.2f+%.2f, dirt %.2f, snow y %.0f+%.1f max slope %.2f, "
				"puddle max slope %.3f", slot, means ? "yes" : "NO",
				gl.layerColor[0].x, gl.layerColor[0].y, gl.layerColor[0].z,
				gl.layerColor[1].x, gl.layerColor[1].y, gl.layerColor[1].z,
				gl.layerColor[2].x, gl.layerColor[2].y, gl.layerColor[2].z,
				gl.layerColor[3].x, gl.layerColor[3].y, gl.layerColor[3].z,
				gl.autoWet.x, gl.autoWet.y, gl.autoWet.z, gl.autoWet.w,
				gl.autoSlope.x, gl.autoSlope.y, gl.autoSlope.z,
				gl.autoSnow.x, gl.autoSnow.y, gl.autoSnow.z, gl.autoSlope.w);
		}
	}

	// ── Landscape in a mirror (HE_DUMP_GIREFLLANDSCAPE=1) ────────────────────
	// A painted landscape with a Landscape Layer Blend material and upright mirrors on it: green × FBM everywhere, a red BAND
	// across the middle. The mirror must show green with a red band at the same place the ground has it; =2 floods the red
	// layer over everything. A GI hit that samples no paint shows one colour for the whole ground.
	if (const char* lw = std::getenv("HE_DUMP_GIREFLLANDSCAPE"); lw && *lw)
	{
		const bool paintRed = std::atoi(lw) >= 2;
		HE::MaterialGraph g;
		const int out = g.addNode(HE::MatNodeType::Output);
		const int lb  = g.addNode(HE::MatNodeType::LandscapeLayerBlend);
		g.findNode(lb)->s = "Grass\nClay";
		const int green = g.addNode(HE::MatNodeType::ConstColor);
		g.findNode(green)->p[0] = 0.07f; g.findNode(green)->p[1] = 0.92f; g.findNode(green)->p[2] = 0.33f;
		const int fbm = g.addNode(HE::MatNodeType::Fbm);
		const int mul = g.addNode(HE::MatNodeType::Multiply);
		g.connect(green, 0, mul, 0);
		g.connect(fbm,   0, mul, 1);
		g.connect(mul,   0, lb,  0);
		const int red = g.addNode(HE::MatNodeType::ConstColor);
		g.findNode(red)->p[0] = 0.95f; g.findNode(red)->p[1] = 0.10f; g.findNode(red)->p[2] = 0.05f;
		g.connect(red, 0, lb, 1);
		g.connect(lb,  0, out, HE::kMatOutputBaseColorPin);
		const HE::UUID lmId = graphMaterial(contentManager(), "GIReflLandscape", g);

		TerrainComponent ltc = flatGround(120.0f, 33);
		ltc.weightRes = 128;
		TerrainPaint::ensureWeightmap(ltc);       // every texel on layer 0 (grass)
		if (paintRed)
			TerrainPaint::paint(ltc, 0.0f, 0.0f, /*Clay*/1, 200.0f, 1.0f, 1.0f);
		else
			// A band, not a disc: a straight edge in the mirror is unmistakable, and its POSITION proves the sample follows the hit.
			for (float z = -60.0f; z <= 60.0f; z += 3.0f)
				TerrainPaint::paint(ltc, 0.0f, z, /*Clay*/1, 9.0f, 2.0f, 1.0f);
		placeGround("GIReflLandscape", glm::vec3(0.0f, 300.0f, 0.0f), ltc, lmId);

		// HE_DUMP_GIREFLROUGH overrides the mirror roughness (0.3–0.5 opens the glossy cone). The camera-facing mirror's rays run
		// back at the eye, which only the ray-traced reflection can answer; the yawed one's run across the frame, for SSR too.
		const HE::UUID mirrorId = mirrorMaterial(contentManager(), "GIReflLandscapeMirror", envFloat("HE_DUMP_GIREFLROUGH", 0.05f));
		addCube(*m_editorWorld, "GIReflLandscapeMirror", glm::vec3(0.0f, 306.0f, -22.0f), 0.0f, glm::vec3(24.0f, 12.0f, 0.4f), mirrorId);
		addCube(*m_editorWorld, "GIReflLandscapeMirrorAngled", glm::vec3(-24.0f, 305.0f, -12.0f), 55.0f, glm::vec3(18.0f, 10.0f, 0.4f), mirrorId);
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_GIREFLLANDSCAPE witness scene added");
	}

	// ── Mountain (HE_DUMP_MOUNTAINTEST=before|after) ─────────────────────────
	// A gently rolling 240 m landscape at y=300; "after" grows one TerrainGenerate::mountain around its centre. The frames may
	// differ only over the footprint (and its shadow). HE_DUMP_MTRADIUS / MTHEIGHT / MTFALLOFF / MTROUGH / MTSEED; HE_DUMP_LANDY
	// moves the ground off y=300. The log carries the height the op ADDED along +X.
	if (const char* mt = std::getenv("HE_DUMP_MOUNTAINTEST"); mt && *mt)
	{
		TerrainComponent ltc = flatGround(240.0f, 257);
		ltc.heightScale = 4.0f;  // low rolling base the formation must sit ON
		ltc.seed        = 7;
		if (std::string_view(mt) == "after")
		{
			TerrainSculpt::ensureHeights(ltc);
			const std::vector<float> base = ltc.sculptHeights;
			TerrainGenerate::Area area;
			area.radiusX = area.radiusZ = envFloat("HE_DUMP_MTRADIUS", 60.0f);
			TerrainGenerate::Params p;
			p.maxHeight = envFloat("HE_DUMP_MTHEIGHT", 40.0f);
			p.falloff   = envFloat("HE_DUMP_MTFALLOFF", 30.0f);
			p.roughness = envFloat("HE_DUMP_MTROUGH", 0.5f);
			p.seed      = static_cast<int>(envFloat("HE_DUMP_MTSEED", 1.0f));
			const TerrainGenerate::Result res = TerrainGenerate::mountain(ltc, area, p);
			const uint32_t n    = ltc.resolution;
			const float    step = ltc.sizeX / static_cast<float>(n - 1);
			auto addedAt = [&](float x) {
				const uint32_t xi = static_cast<uint32_t>(std::lround((x + ltc.sizeX * 0.5f) / step));
				const size_t   i  = static_cast<size_t>(n / 2) * n + std::min(xi, n - 1);
				return ltc.sculptHeights[i] - base[i];
			};
			const float rad = area.radiusX;
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_MOUNTAINTEST ok=%d changed=%u peakAdded=%.2f min=%.2f max=%.2f | added "
				"along +X: centre=%.2f r/2=%.2f mid-falloff=%.2f rim-1m=%.3f rim+2m=%.3f",
				res.ok ? 1 : 0, res.changed, res.peakAdded, res.minHeight, res.maxHeight,
				addedAt(0.0f), addedAt(rad * 0.5f), addedAt(rad - p.falloff * 0.5f), addedAt(rad - 1.0f), addedAt(rad + 2.0f));
		}
		placeGround("MountainLandscape", glm::vec3(0.0f, envFloat("HE_DUMP_LANDY", 300.0f), 0.0f), ltc);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_MOUNTAINTEST landscape added (%s)", mt);
	}

	// ── Water drop (HE_DUMP_WATERDROP=<s>, Thema 179) ────────────────────────
	// A 128 m landscape at y = 300 with a lake 3 m deep and a one-metre crate of half the water's density 3 m above it; once the
	// tiles are in, a REAL PhysicsWorld is stepped until it has landed and <s> seconds more (finishDumpGround). Frame with SKYTEST
	// CAMY=305 CAMZ=6 PITCH=-18. HE_DUMP_WATERDROPRINGS=0 leaves the rings out; HE_DUMP_WATERDROPDENSITIES="300,600,900,1200,2500"
	// drops one crate of each density, 2.5 m apart.
	if (const char* wd = std::getenv("HE_DUMP_WATERDROP"); wd && *wd)
	{
		contentManager().scanContentDirectory();   // the dump runs before the editor's own scan: the water's assets by UUID
		TerrainComponent ltc = flatGround(128.0f, 65);
		ltc.water.res = 128;
		const uint16_t lake = ltc.water.createBody(3.0f);
		const bool lakeOk = HE::water::addPolygon(ltc, lake, { { -60, -60 }, { 60, -60 }, { 60, 60 }, { -60, 60 } }).ok;
		placeGround("WaterDropLandscape", glm::vec3(0.0f, 300.0f, 0.0f), ltc);
		std::vector<float> densities{ 500.0f };   // half the water's: it floats half out
		if (const char* dl = std::getenv("HE_DUMP_WATERDROPDENSITIES"); dl && *dl)
		{
			densities.clear();
			std::stringstream list(dl);
			for (std::string item; std::getline(list, item, ',') && densities.size() < 8;)
				if (const float d = static_cast<float>(std::atof(item.c_str())); d > 0.0f)
					densities.push_back(d);
			if (densities.empty()) densities.push_back(500.0f);
		}
		for (size_t i = 0; i < densities.size(); ++i)
		{
			const float x = 2.5f * (static_cast<float>(i) - 0.5f * static_cast<float>(densities.size() - 1));
			const Entity crate = addCube(*m_editorWorld, "WaterDropCrate", glm::vec3(x, 306.0f, -2.0f), 0.0f, glm::vec3(1.0f));
			RigidBodyComponent crb;
			crb.type    = RigidBodyType::Dynamic;
			crb.mass    = densities[i];   // a metre cube: kg = kg/m3
			crb.density = densities[i];
			reg.emplace<RigidBodyComponent>(crate, crb);
			ColliderComponent ccol;
			ccol.shape       = ColliderShape::Box;
			ccol.halfExtents = glm::vec3(0.5f);
			reg.emplace<ColliderComponent>(crate, ccol);
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERDROP lake %s, %zu crate(s)", lakeOk ? "ok" : "FAILED", densities.size());
	}

	// ── Water surface (HE_DUMP_WATERLAKE=<shape>, Thema 174 / 232) ───────────
	// A 128 m landscape at y=300 and water drawn into its water field the way the lake tool does:
	//   =l an L, =star a five-pointed star, =ring a lake with an island and a pond on it, =two two bodies 0.8 m apart in level,
	//   =slope a lake over a bank, =bowl one bigger than its hollow, =brush painted by dabs, =none no water (the control),
	//   =cascade / hill / join / fall / crest / river: a stroke dragged down a slope with Follow Slope on.
	// HE_DUMP_WATERLEVEL, _WATERRES, _WATERSLOPE, _WATERROUGH, _CRESTLEDGE=1, _WATERCLIP=0, _WATEROVERSHOOT, _WATERDEPTH,
	// _WATERDIG=<m> (+ _WATERDIGSLOPE), _UWFOG, _UWCAUSTICS, _WATERFLOW, _WATERLANDMAT, _WATEROBSTACLE, _WATERHIDEGROUND=1,
	// _WATERHIDEWATER=1. Camera: CAMY=375 CAMZ=48 PITCH=-60.
	if (const char* wl = std::getenv("HE_DUMP_WATERLAKE"); wl && *wl)
	{
		namespace water = HE::water;
		contentManager().scanContentDirectory();
		const std::string_view mode(wl);
		const bool stream = mode == "cascade" || mode == "hill" || mode == "join" || mode == "fall" || mode == "crest" || mode == "river";
		const bool bank = stream || mode == "slope" || mode == "bowl" || mode == "brush";
		const float level = envFloat("HE_DUMP_WATERLEVEL", bank ? 2.0f : 0.4f);
		TerrainComponent ltc = flatGround(128.0f, 65);
		// HE_DUMP_WATERRES=<cells per side>: the water grid (33 here is the 3.9 m cell of a 1000 m landscape at 256).
		ltc.water.res = 256;
		if (const char* res = std::getenv("HE_DUMP_WATERRES"); res && *res)
			ltc.water.res = static_cast<uint32_t>(std::clamp(std::atoi(res), 8, 1024));
		if (bank)
		{
			// The ground as a sculpted height field (terrain-local metres). HE_DUMP_WATERSLOPE=<m per m>, _WATERROUGH=<m> a
			// per-vertex jitter (a gentle noisy beach makes the shoreline jagged). "crest": a rounded crest with a pool at its
			// foot, HE_DUMP_CRESTLEDGE=1 cuts a shelf into its face.
			const uint32_t hr = 129;
			const float bankSlope = envFloat("HE_DUMP_WATERSLOPE", 0.12f);
			const float bankRough = envFloat("HE_DUMP_WATERROUGH", 0.0f);
			const bool crestLedge = envOn("HE_DUMP_CRESTLEDGE");
			auto crestHeight = [crestLedge](float x, float z) {
				auto profile = [z](float px) { return 14.0f * (0.5f - 0.5f * std::tanh((px - (-2.0f + 0.025f * z * z)) / 3.5f)); };
				float h = profile(x);
				if (crestLedge && x > -0.5f && x < 2.5f)
					h += (profile(-0.5f) - h) * (0.5f - 0.5f * std::tanh((z - 1.0f) / 0.5f));
				return h - 1.6f * std::exp(-((x - 14.0f) * (x - 14.0f) + z * z) / 40.0f) + 0.15f * std::sin(0.7f * z);
			};
			auto hashNoise = [](uint32_t a, uint32_t b) {
				uint32_t h = a * 374761393u + b * 668265263u;
				h = (h ^ (h >> 13)) * 1274126177u;
				h ^= h >> 16;
				return static_cast<float>(h & 0xffffu) / 32767.5f - 1.0f;   // -1..1
			};
			ltc.resolution = hr;
			ltc.sculptHeights.assign(static_cast<size_t>(hr) * hr, 0.0f);
			for (uint32_t zi = 0; zi < hr; ++zi)
				for (uint32_t xi = 0; xi < hr; ++xi)
				{
					const float x = -64.0f + 128.0f * static_cast<float>(xi) / static_cast<float>(hr - 1);
					const float z = -64.0f + 128.0f * static_cast<float>(zi) / static_cast<float>(hr - 1);
					ltc.sculptHeights[static_cast<size_t>(zi) * hr + xi] =
						mode == "bowl" ? 0.004f * (x * x + z * z) - 6.0f
						// a waterfall: a plateau 14 m up, a cliff (2.5 m/m) down to the plain, a pool below it
						: mode == "fall" ? (x < 4.0f ? 14.0f : x < 9.6f ? 14.0f - (x - 4.0f) * 2.5f : 0.0f)
						                   - 1.6f * std::exp(-((x - 15.0f) * (x - 15.0f) + z * z) / 30.0f)
						                   + 0.15f * std::sin(0.7f * z)
						: mode == "crest" ? crestHeight(x, z)
						// a modelled hill: a gaussian mound 24 m high with a ridged undulation
						: (mode == "hill" || mode == "join") ? 24.0f * std::exp(-(x * x + z * z) / (2.0f * 18.0f * 18.0f))
						                     + 0.6f * std::sin(0.35f * x + 0.5f * z) + 0.4f * std::sin(0.23f * z - 0.2f * x)
						: mode == "cascade" ? bankSlope * x     // a plain ramp, rising toward +X
						: bankSlope * x + 10.0f * bankSlope * std::sin(0.15f * z) + bankRough * hashNoise(xi, zi);
				}
		}
		if (const char* c = std::getenv("HE_DUMP_WATERCLIP"); c && *c)
			ltc.water.clipToGround = std::atoi(c) != 0;
		if (const char* o = std::getenv("HE_DUMP_WATEROVERSHOOT"); o && *o)
			ltc.water.shoreOvershoot = std::clamp(static_cast<float>(std::atof(o)), 0.0f, water::kMaxShoreOvershoot);

		auto rect = [](float x0, float z0, float x1, float z1) {
			return std::vector<glm::vec2>{ { x0, z0 }, { x1, z0 }, { x1, z1 }, { x0, z1 } };
		};
		auto polygon = [&](float at, const std::vector<glm::vec2>& points) {
			return water::addPolygon(ltc, ltc.water.createBody(at), points).ok;
		};
		bool ok = true;
		if (mode == "l")
			ok = polygon(level, { { -44, -30 }, { 30, -30 }, { 30, -8 }, { -12, -8 }, { -12, 40 }, { -44, 40 } });
		else if (mode == "star")
		{
			std::vector<glm::vec2> star;
			for (int i = 0; i < 10; ++i)
			{
				const float a = 3.14159265f * static_cast<float>(i) / 5.0f - 1.5707963f;
				const float rad = (i & 1) ? 19.0f : 46.0f;
				star.emplace_back(2.3f + rad * std::cos(a), 3.1f + rad * std::sin(a));
			}
			ok = polygon(level, star);
		}
		else if (mode == "ring")
		{
			const uint16_t b = ltc.water.createBody(level);
			ok = water::addPolygon(ltc, b, rect(-48, -40, 48, 40)).ok
			  && water::removePolygon(ltc, { { -22, -16 }, { 20, -22 }, { 26, 14 }, { -14, 20 } }).ok   // a slanted island
			  && water::addPolygon(ltc, b, { { -6, -4 }, { 6, -4 }, { 8, 4 }, { -4, 6 } }).ok;           // a pond on it
		}
		else if (mode == "slope")
			ok = polygon(level, { { -60, -46 }, { 20, -52 }, { 58, -30 }, { 60, 44 }, { 6, 52 }, { -58, 40 } });
		else if (mode == "bowl")   // the hollow's rim stands 45 m out at level 2: inside the polygon
			ok = polygon(level, { { -54, -50 }, { 50, -56 }, { 58, 40 }, { -48, 52 } });
		else if (mode == "two")
			ok = polygon(level, { { -50, -36 }, { -8, -42 }, { -2, 10 }, { -44, 18 } })
			  && polygon(level + 0.8f, { { 8, -6 }, { 52, -14 }, { 56, 38 }, { 20, 44 }, { 12, 20 } });
		else if (mode == "brush")
		{
			const uint16_t b = ltc.water.createBody(level);
			for (int i = 0; i < 9; ++i)       // a trail of dabs across the bank, like a stroke
			{
				const float t = static_cast<float>(i) / 8.0f;
				ok = ok && water::addCircle(ltc, b, -34.0f + 62.0f * t, -26.0f + 50.0f * std::sin(t * 3.0f), 17.0f, 6.0f).ok;
			}
		}
		else if (stream)
		{
			// Through the brush's own begin/dab/end, so the witness shows what the tool makes: a stream that lies on the
			// ground and runs down it, and a pond where it flattens out (levels come from the ground).
			namespace brush = HE::water::brush;
			brush::Params p;
			p.radius = 2.5f; p.falloff = 1.0f; p.amount = 1.0f;
			p.levelFromGround = true; p.levelOffset = envFloat("HE_DUMP_WATERDEPTH", 0.3f);
			p.followSlope = true; p.autoFlow = true;
			if (const float dig = envFloat("HE_DUMP_WATERDIG", 0.0f); dig > 0.0f)
			{
				p.dig = true;
				p.digDepth = dig;
				p.bedSlope = envFloat("HE_DUMP_WATERDIGSLOPE", p.bedSlope);
			}
			// "hill": from near the crest down the +X flank with a gentle meander; "river": three bends on the gentle default bank.
			const bool hill  = mode == "hill" || mode == "join";
			const bool fall  = mode == "fall";
			const bool crest = mode == "crest";
			const bool river = mode == "river";
			const float x0 = crest ? -16.0f : fall ? -14.0f : hill ? 3.0f : river ? 48.0f : 22.0f;
			const float x1 = crest ? 26.0f : fall ? 28.0f : hill ? 46.0f : river ? -48.0f : -12.0f;
			if (fall) p.radius = 3.0f;
			if (crest) p.radius = 5.0f;   // a broad stroke, as on a valley wall
			auto zAt = [hill, river](float t) { return hill ? 5.0f * std::sin(t * 4.0f) : river ? 18.0f * std::sin(t * 9.42478f) : 0.0f; };
			const std::vector<float> groundBefore = ltc.sculptHeights;
			const int steps = (hill || river) ? 200 : 120;
			auto drag = [&](const brush::Params& bp, float zOff) {
				brush::Stroke st;
				brush::begin(st, ltc, x0, zAt(0.0f) + zOff, bp);
				for (int i = 0; i <= steps; ++i)
				{
					const float t = static_cast<float>(i) / static_cast<float>(steps);
					brush::dab(st, ltc, x0 + (x1 - x0) * t, zAt(t) + zOff, bp);
				}
				const size_t bodies = st.bodies.size();
				brush::end(st, ltc);
				return bodies;
			};
			const size_t bodies = drag(p, 0.0f);
			float deepestCut = 0.0f;
			uint32_t movedVertices = 0;
			for (size_t i = 0; i < ltc.sculptHeights.size() && i < groundBefore.size(); ++i)
				if (ltc.sculptHeights[i] != groundBefore[i]) { ++movedVertices; deepestCut = std::max(deepestCut, groundBefore[i] - ltc.sculptHeights[i]); }
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE=%s: %zu bodies, dig %s: %u vertices moved, deepest cut %.2f m",
			            wl, bodies, p.dig ? "on" : "off", movedVertices, deepestCut);
			// "join": two lakes at ONE level beside the stream's end, and a second, deeper stream touching the first.
			if (mode == "join")
			{
				brush::Params lp = p;
				lp.followSlope = false; lp.dig = false;
				lp.radius = 3.0f; lp.falloff = 0.5f;
				lp.levelFromGround = false;
				lp.level = terrainHeightAt(ltc, 47.0f, 0.0f) + 0.4f;
				for (const float zc : { -3.2f, 3.2f })
				{
					brush::Stroke ls;
					brush::begin(ls, ltc, 47.0f, zc, lp);
					for (int i = 0; i <= 12; ++i) brush::dab(ls, ltc, 47.0f + 4.0f * static_cast<float>(i) / 12.0f, zc, lp);
					brush::end(ls, ltc);
				}
				brush::Params sp = p;
				sp.levelOffset = p.levelOffset + 0.3f;
				drag(sp, 1.3f);
			}
		}

		// HE_DUMP_UWFOG="density[,falloff]", HE_DUMP_UWCAUSTICS="intensity[,scale[,speed[,depth]]]" (underwater post pass, Thema
		// 185) and HE_DUMP_WATERFLOW="x,z" (m/s) on EVERY body, through the setters the Water tab uses.
		// Camera under water: CAMY = surface (302 for bank shapes at the default level) - depth.
		auto envFloats = [](const char* name, float* out, int n) {
			const char* v = std::getenv(name);
			if (!v || !*v) return false;
			char* end = nullptr;
			for (int i = 0; i < n; ++i)
			{
				const float val = std::strtof(v, &end);
				if (end == v) break;   // fewer numbers than knobs: the rest keep their defaults
				out[i] = val;
				v = end;
				if (*v == ',') ++v;
			}
			return true;
		};
		water::UnderwaterFogParams fog{};
		water::UnderwaterCausticsParams cau{};
		float f[2] = { fog.density, fog.falloff };
		float c[4] = { cau.intensity, cau.scale, cau.speed, cau.depth };
		float flow[2] = { 0.0f, 0.0f };
		const bool haveFog = envFloats("HE_DUMP_UWFOG", f, 2);
		const bool haveCau = envFloats("HE_DUMP_UWCAUSTICS", c, 4);
		const bool haveFlow = envFloats("HE_DUMP_WATERFLOW", flow, 2);
		fog.density = f[0]; fog.falloff = f[1];
		cau.intensity = c[0]; cau.scale = c[1]; cau.speed = c[2]; cau.depth = c[3];
		for (const water::Body& body : std::vector<water::Body>(ltc.water.bodies))
		{
			if (haveFog) water::setUnderwaterFog(ltc, body.id, fog);
			if (haveCau) water::setUnderwaterCaustics(ltc, body.id, cau);
			if (haveFlow)
			{
				water::BodyPhysics ph = body.physics;
				ph.flow = glm::vec2(flow[0], flow[1]);
				water::setPhysics(ltc, body.id, ph);
			}
		}
		if (haveFog || haveCau || haveFlow)
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_UWFOG/UWCAUSTICS/WATERFLOW applied to %zu body(ies): fog %.3f %.2f, "
				"caustics %.2f %.2f %.2f %.1f, flow %.2f %.2f", ltc.water.bodies.size(), fog.density, fog.falloff,
				cau.intensity, cau.scale, cau.speed, cau.depth, flow[0], flow[1]);
		const Entity land = placeGround("WaterLakeLandscape", glm::vec3(0.0f, 300.0f, 0.0f), ltc);
		// HE_DUMP_WATERLANDMAT=<content path> | rock: the landscape's material (default: the engine's plain terrain).
		if (const char* lm = std::getenv("HE_DUMP_WATERLANDMAT"); lm && *lm)
		{
			const HE::UUID landMat = std::string_view(lm) == "rock"
				? flatColorMaterial(contentManager(), "WaterWitnessRock", 0.30f, 0.27f, 0.24f)
				: contentManager().loadAsset(lm);
			if (landMat != HE::UUID{}) reg.emplace_or_replace<MaterialComponent>(land, MaterialComponent{ landMat });
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLANDMAT %s %s", lm, landMat != HE::UUID{} ? "set" : "NOT FOUND");
		}
		// HE_DUMP_WATEROBSTACLE=x,z,size[;x,z,size...] (world X/Z): a dark block with a WaterObstacleComponent standing in the
		// water there, so the foam the running water gathers around it shows (WaterObstacle.h). Still water must show none.
		if (const char* wo = std::getenv("HE_DUMP_WATEROBSTACLE"); wo && *wo)
		{
			HE::propagateTransforms(*m_editorWorld);
			const water::WaterIndex idx = water::WaterIndex::build(*m_editorWorld);
			const HE::UUID rockMat = flatColorMaterial(contentManager(), "WaterObstacleWitnessRock", 0.22f, 0.21f, 0.20f);
			const std::string spec(wo);
			for (size_t at = 0; at < spec.size();)
			{
				const size_t end = std::min(spec.find(';', at), spec.size());
				float ox = 0.0f, oz = 0.0f, osz = 1.0f;
				if (std::sscanf(spec.substr(at, end - at).c_str(), "%f,%f,%f", &ox, &oz, &osz) >= 2)
				{
					water::Surface ws;
					const bool wet = idx.surfaceAt(ox, oz, 0.0, ws) && ws.wet;
					float y = wet ? ws.level : 300.0f;
					for (int k = 0; k < 8 && !wet; ++k)
					{
						const float th = 0.785398f * static_cast<float>(k);
						water::Surface s2;
						if (idx.surfaceAt(ox + std::cos(th) * osz, oz + std::sin(th) * osz, 0.0, s2) && s2.wet) y = s2.level;
					}
					const Entity rock = addCube(*m_editorWorld, "WaterObstacleWitness", glm::vec3(ox, y, oz), 0.0f,
					                            glm::vec3(osz, osz * 2.0f, osz), rockMat);
					reg.emplace<WaterObstacleComponent>(rock);
					HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATEROBSTACLE block at (%.1f, %.2f, %.1f) size %.1f, water %s, flow (%.2f, %.2f)",
					            ox, y, oz, osz, wet ? "here" : "beside it", ws.flow.x, ws.flow.z);
				}
				at = end + 1;
			}
		}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERLAKE witness landscape added (mode %s, polygons %s, level %.2f, clip %d, overshoot %.2f)",
			wl, ok ? "ok" : "FAILED", level, ltc.water.clipToGround ? 1 : 0, ltc.water.shoreOvershoot);
	}

	// HE_DUMP_GIREFIT: off Metal the GI probe grid is fitted to mesh objects only (the tile ground is not in its box), so two
	// crates on opposite ground corners stand in for it: the first grid spans the ground, and dumpGroundMidRun's slab leaves it.
	if (const char* gf = std::getenv("HE_DUMP_GIREFIT"); gf && *gf && m_dumpTileGround)
		for (const glm::vec3 at : { glm::vec3(-62.0f, 300.5f, -62.0f), glm::vec3(62.0f, 340.5f, 62.0f) })
			addCube(*m_editorWorld, "RefitCorner", at, 0.0f, glm::vec3(1.0f));

	// ── Surfaces seen from behind (HE_DUMP_LEAFTEST=below|wall): one row per material, one column per shape. Columns: the back of a
	// quad; the same mirrored (scale x = -1); the same with its triangles wound the other way; its FRONT; a coarse closed sphere.
	// Columns 1 to 3 have to look alike and must not mirror the sky, 4 and 5 are the controls that no back-face rule may change.
	// below: the quads lie at y = 6 over a camera that looks up (CAMY=-9.5 CAMZ=0 PITCH=89). wall: they stand at z = -8 with their backs to a
	// camera that looks along -Z (CAMY=6 CAMZ=6 PITCH=0), so a sun behind that camera shines ON the backs.
	if (const char* lt = std::getenv("HE_DUMP_LEAFTEST"); lt && *lt)
	{
		using T = HE::MatNodeType;
		const bool wall = std::string_view(lt) == "wall";
		TextureAsset bumps;   // a tangent-space normal map: 4 x 4 round bumps
		bumps.type = HE::AssetType::Texture;
		bumps.name = "LeafTestBumps";
		bumps.width = bumps.height = 128; bumps.channels = 4; bumps.srgb = false; bumps.mipLevels = 1;
		for (int y = 0; y < 128; ++y)
			for (int x = 0; x < 128; ++x)
			{
				const glm::vec2 d = glm::vec2(float(x % 32) - 15.5f, float(y % 32) - 15.5f) / 16.0f;
				const glm::vec3 n = glm::normalize(glm::vec3(glm::length(d) < 0.9f ? d * 0.8f : glm::vec2(0.0f), 1.0f)) * 0.5f + 0.5f;
				bumps.data.insert(bumps.data.end(), { uint8_t(n.x * 255.0f), uint8_t(n.y * 255.0f), uint8_t(n.z * 255.0f), 255 });
			}
		const HE::UUID bumpsId = contentManager().registerTexture(std::move(bumps));

		std::vector<HE::UUID> mats;
		MaterialAsset builtIn;
		builtIn.type = HE::AssetType::Material;
		builtIn.name = "LeafBuiltIn";
		builtIn.baseColor[0] = 0.15f; builtIn.baseColor[1] = 0.40f; builtIn.baseColor[2] = 0.08f;
		mats.push_back(contentManager().registerMaterial(std::move(builtIn)));
		for (const char* kind : { "Plain", "NormalMap", "NormalWS", "Masked", "TurnedByGraph", "Authored", "Fresnel" })
		{
			const std::string_view k(kind);
			HE::MaterialGraph g;
			const int out = g.addNode(T::Output);
			const int col = g.addNode(T::ConstColor);
			g.findNode(col)->p[0] = 0.15f; g.findNode(col)->p[1] = 0.40f; g.findNode(col)->p[2] = 0.08f;
			int base = col, normal = 0;
			auto op = [&](T t, std::initializer_list<int> in) { const int n = g.addNode(t); int pin = 0; for (int i : in) g.connect(i, 0, n, pin++); return n; };
			auto num = [&](float v) { const int n = g.addNode(T::ConstFloat); g.findNode(n)->p[0] = v; return n; };
			auto bend = [&](float x, float y, float z) { const int n = g.addNode(T::ConstColor); g.findNode(n)->p[0] = x; g.findNode(n)->p[1] = y; g.findNode(n)->p[2] = z; return n; };
			if (k == "NormalMap" || k == "Masked" || k == "TurnedByGraph")
			{
				normal = op(T::NormalMapSample, { g.addNode(T::UV) });
				g.findNode(normal)->s = "LeafTestBumps.tex";
			}
			if (k == "NormalWS") normal = op(T::Normalize3, { op(T::Add, { g.addNode(T::NormalWS), bend(0.2f, 0.0f, 0.0f) }) });
			if (k == "Authored") normal = bend(0.0f, 1.0f, 0.0f);
			if (k == "TurnedByGraph")   // what a project did before the engine turned the normal itself: must not be turned twice
				normal = op(T::Multiply, { normal, op(T::If, { op(T::Less, { op(T::DotProduct, { g.addNode(T::NormalWS), g.addNode(T::ViewDir) }), num(0.0f) }), num(-1.0f), num(1.0f) }) });
			if (k == "Fresnel") base = op(T::Lerp, { col, bend(0.9f, 0.05f, 0.05f), g.addNode(T::Fresnel) });
			if (k == "Masked")
			{
				g.findNode(out)->p[1] = static_cast<float>(HE::MatBlendMode::Masked);
				g.findNode(out)->p[2] = 0.5f;
				g.connect(op(T::Checker, { g.addNode(T::UV) }), 0, out, HE::kMatOutputOpacityPin);
			}
			g.connect(base, 0, out, HE::kMatOutputBaseColorPin);
			if (normal) g.connect(normal, 0, out, HE::kMatOutputNormalPin);
			mats.push_back(graphMaterial(contentManager(), kind, g));
			if (k == "NormalMap" || k == "Masked" || k == "TurnedByGraph") contentManager().getMaterialMutable(mats.back())->graphTextureIds = { bumpsId };
		}

		auto quad = [&](const char* name, bool reversed)
		{
			StaticMeshAsset m;
			m.type = HE::AssetType::StaticMesh; m.name = name;
			m.vertices = { -0.8f, -0.8f, 0.0f, 0.8f, -0.8f, 0.0f, 0.8f, 0.8f, 0.0f, -0.8f, 0.8f, 0.0f };
			m.normals  = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
			m.uvs      = { 0, 0, 1, 0, 1, 1, 0, 1 };
			m.indices  = reversed ? std::vector<uint32_t>{ 0, 2, 1, 0, 3, 2 } : std::vector<uint32_t>{ 0, 1, 2, 0, 2, 3 };
			return contentManager().registerStaticMesh(std::move(m));
		};
		StaticMeshAsset ball;   // coarse on purpose: its smooth normals lean far out of its facets at the outline
		ball.type = HE::AssetType::StaticMesh; ball.name = "LeafTestBall";
		for (int y = 0; y <= 6; ++y)
			for (int x = 0; x <= 10; ++x)
			{
				const float phi = float(y) / 6.0f * glm::pi<float>(), th = float(x) / 10.0f * glm::two_pi<float>();
				const glm::vec3 n(std::sin(phi) * std::cos(th), std::cos(phi), std::sin(phi) * std::sin(th));
				ball.vertices.insert(ball.vertices.end(), { n.x * 0.8f, n.y * 0.8f, n.z * 0.8f });
				ball.normals.insert(ball.normals.end(), { n.x, n.y, n.z });
				ball.uvs.insert(ball.uvs.end(), { float(x) / 10.0f, float(y) / 6.0f });
				if (y < 6 && x < 10)
				{
					const uint32_t a = uint32_t(y * 11 + x), b = a + 11;
					ball.indices.insert(ball.indices.end(), { a, b, a + 1, a + 1, b, b + 1 });
				}
			}
		const HE::UUID plain = quad("LeafTestQuad", false), reversed = quad("LeafTestQuadReversed", true), ballId = contentManager().registerStaticMesh(std::move(ball));
		for (size_t row = 0; row < mats.size(); ++row)
			for (int column = 0; column < 5; ++column)
			{
				const Entity e = m_editorWorld->createEntity("LeafTest");
				TransformComponent tf;
				const float x = 2.0f * float(column) - 4.0f, v = 2.0f * float(row) - 7.0f;
				tf.position = wall ? glm::vec3(x, 6.0f - v, -8.0f) : glm::vec3(x, 6.0f, v);
				const bool front = column == 3;
				tf.rotation = wall ? glm::vec3(0.0f, front ? 0.0f : 180.0f, 0.0f) : glm::vec3(front ? 90.0f : -90.0f, 0.0f, 0.0f);
				tf.scale.x  = column == 1 ? -1.0f : 1.0f;
				reg.emplace<TransformComponent>(e, tf);
				reg.emplace<MeshComponent>(e, MeshComponent{ column == 4 ? ballId : column == 2 ? reversed : plain });
				reg.emplace<MaterialComponent>(e, MaterialComponent{ mats[row] });
			}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_LEAFTEST=%s added (%zu materials x 5 shapes)", lt, mats.size());
	}

	// ── The ground becomes tiles ─────────────────────────────────────────────
	if (!m_dumpTileGround) return;
	for (auto e : reg.view<TerrainComponent>())   // no material = the default terrain one, as the single landscape had
		if (!reg.all_of<MaterialComponent>(e))
			reg.emplace<MaterialComponent>(e, MaterialComponent{ HE::kDefaultTerrainMaterialId });
	HE::LandscapeSceneMigration plan = HE::planSceneLandscapeMigration(*m_editorWorld);
	const std::string pack = m_dumpPath + ".ground.hlp";
	HE::LandscapeBuildResult br;
	if (plan.ok()) br = HE::migrateTerrainToPack(*plan.terrainCopy, pack, plan.params);
	if (br.ok)
	{
		// The scene moves so that the pack starts at 0,0, as a user's converted scene does (a floating origin instead would
		// part the trails and ripples from the materials, which read absolute positions). What is no entity moves by hand.
		HE::applySceneLandscapeMigration(*m_editorWorld, plan, br, pack);
		m_dumpGroundShift = glm::vec3(plan.shift);
		m_editorCamera.moveBy(m_dumpGroundShift);
		if (r) r->SetEditorCamera(m_editorCamera.makeOverride());   // the pose it was handed before the move
		if (stampTrails) stampTrails(m_dumpGroundShift);
	}
	HE_LOG_INFO(Editor, "EditorApplication: witness ground as tiles: %s",
		br.ok ? br.summary().c_str() : (plan.ok() ? br.error : plan.error).c_str());
}

void EditorApplication::finishDumpGround(IRenderer* r)
{
	auto& reg = m_editorWorld->registry();
	// The sheet alone / the ground alone.
	if (envOn("HE_DUMP_WATERHIDEGROUND")) r->SetLandscapeProvider({});
	if (envOn("HE_DUMP_WATERHIDEWATER"))
		for (auto [e, proxy, mesh] : reg.view<LandscapeProxyComponent, MeshComponent>().each())
			mesh.visible = false;

	// The dump renders without scene ticks, so the trail clipmap (HE_DUMP_TRAILTEST's footprints) is brought in line with the
	// camera's final pose here, once.
	const glm::vec3 camPos = m_editorCamera.position();
	if (envOn("HE_DUMP_TRAILTEST"))
		TrailSystem::update(*m_editorWorld, contentManager(), r, camPos, 0.0f, nullptr);

	// HE_DUMP_TRAILDRAG=<frames> (Thema 328, the cost witness): a snow plough is dragged along the plateau, one segment per frame
	// at HE_DUMP_TRAILDRAGSPEED metres (default 0.25), and every frame runs TrailSystem::update and renders.
	// HE_DUMP_TRAILDRAGOFF=1 runs the same frames without dragging; HE_DUMP_TRAILDRAGPRE=1 stamps the whole track first.
	if (envOn("HE_DUMP_TRAILDRAG"))
	{
		using Clock = std::chrono::steady_clock;
		const int frames = std::max(1, std::atoi(std::getenv("HE_DUMP_TRAILDRAG")));
		const float speed = envFloat("HE_DUMP_TRAILDRAGSPEED", 0.25f);
		const bool idle = envOn("HE_DUMP_TRAILDRAGOFF"), pre = envOn("HE_DUMP_TRAILDRAGPRE");
		TrailSystem::Runtime& rt = TrailSystem::runtime(*m_editorWorld);
		const float x0 = 12.0f + m_dumpGroundShift.x, z = camPos.z - 6.0f;
		auto plough = [&](int i) {
			const float xa = x0 + static_cast<float>(i) * speed;
			rt.field.plowCapsule(xa, z, xa + speed, z, 0.35f, 0.7f, 0.55f, 0.55f, HE::TrailSurface::Snow);
		};
		if (pre)
			for (int i = 0; i < frames; ++i) plough(i);
		std::vector<double> tTrail, tRender;
		auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
		for (int i = 0; i < frames; ++i)
		{
			if (!idle && !pre) plough(i);
			const auto a = Clock::now();
			TrailSystem::update(*m_editorWorld, contentManager(), r, camPos, 1.0f / 60.0f, nullptr);
			const auto b = Clock::now();
			r->Render();
			const auto c = Clock::now();
			if (i >= 8) { tTrail.push_back(ms(a, b)); tRender.push_back(ms(b, c)); }   // first frames: warm-up
		}
		// A fingerprint of the clipmap's pixels: a dragged track and the same track stamped at once must give the same number.
		uint64_t h = 1469598103934665603ull;
		if (const TextureAsset* ct = contentManager().getTexture(rt.clipmap.textureId()))
			for (const uint8_t byte : ct->data) { h ^= byte; h *= 1099511628211ull; }
		auto stat = [](std::vector<double> v) {
			std::sort(v.begin(), v.end());
			double sum = 0.0; for (double x : v) sum += x;
			const double mean = v.empty() ? 0.0 : sum / static_cast<double>(v.size());
			return std::array<double, 3>{ mean, v.empty() ? 0.0 : v[static_cast<size_t>(static_cast<double>(v.size() - 1) * 0.95)], v.empty() ? 0.0 : v.back() };
		};
		const auto st = stat(tTrail), sr = stat(tRender);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_TRAILDRAG %d frames, %s, %.2f m/frame: trails %.3f/%.3f/%.3f ms, render "
			"%.3f/%.3f/%.3f ms (mean/p95/max), %zu pages, clipmap fingerprint %016llx", frames, idle ? "idle (no drag)" : "dragging",
			speed, st[0], st[1], st[2], sr[0], sr[1], sr[2], rt.field.pageCount(), static_cast<unsigned long long>(h));
	}

	// HE_DUMP_WATERDROP: the crates fall into the tile water with a real PhysicsWorld, standing on the tiles' ground fields.
	if (const char* wd = std::getenv("HE_DUMP_WATERDROP"); wd && *wd)
	{
		const float after = std::clamp(static_cast<float>(std::atof(wd)), 0.0f, 6.0f);
		PhysicsWorld pw;
		pw.initialize(*m_editorWorld);
		pw.setThreadCount(1);
		m_landscape.setPhysics(&pw);
		const glm::dvec3 eye = glm::dvec3(camPos) + m_editorWorld->origin();
		for (int i = 0; i < 200; ++i)   // the ground fields under the crates are built a few per update
		{
			m_landscape.update(*m_editorWorld, 0.016f, 5.0, &eye);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		constexpr float dt = 1.0f / 60.0f;
		int landedAt = -1, steps = 0;
		for (int i = 1; i <= 900 && (landedAt < 0 || static_cast<float>(i - landedAt) * dt <= after + 0.5f * dt); ++i)
		{
			pw.step(*m_editorWorld, dt);
			steps = i;
			if (landedAt < 0 && pw.waterRipples().count() > 0) landedAt = i;
		}
		const bool ringsOn = [] { const char* v = std::getenv("HE_DUMP_WATERDROPRINGS"); return !(v && std::atoi(v) == 0); }();
		if (ringsOn) pw.waterRipples().pack(m_dumpRipples);
		m_dumpRipplesOn = true;   // the block as it is: nothing in the dump ages it further
		r->SetWaterRipples(m_dumpRipples);
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERDROP landed at step %d of %d, %d ring(s) on the water, rings %s",
			landedAt, steps, pw.waterRipples().count(), ringsOn ? "on" : "left out");
		for (auto [e, rb, tf] : reg.view<RigidBodyComponent, TransformComponent>().each())
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_WATERDROP crate density %.0f at (%.2f, %.2f, %.2f), height over the bed %.2f m, "
				"share under water %.2f", rb.density, tf.position.x, tf.position.y, tf.position.z, tf.position.y - 300.0f,
				pw.submergedFraction(static_cast<uint32_t>(e)));
		m_landscape.setPhysics(nullptr);   // before pw dies
	}
}

void EditorApplication::dumpGroundMidRun(bool beforeScene)
{
	// HE_DUMP_SEASONTO=<0..4> (Thema 330 step 6): halfway through the settle frames the Sky's season jumps there, the way a
	// script switches it in a running game. The first half paints the RVT pages in HE_DUMP_SEASON's season; the capture
	// shows whether they were painted again (compare it with a run that starts in the new season).
	if (const char* st = std::getenv("HE_DUMP_SEASONTO"); st && *st && !beforeScene && m_editorWorld)
		if (auto* e = m_editorWorld->registry().try_get<EnvironmentComponent>(m_editorWorld->environmentEntity()))
		{
			e->season = wrapSeason(static_cast<float>(std::atof(st)));
			pushEnvironment(0.0f);
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_SEASONTO switched the season to %.2f mid-run", e->season);
		}

	// HE_DUMP_AUTOLANDARRIVE=<dir> (Thema 210): the auto material's three texture arrays arrive LATE, the way a download lands
	// them in the per-user cache: copied from <dir> and loaded before the scene (HE_DUMP_AUTOLANDARRIVEAT=early) or halfway
	// through the settle frames (=mid, the default). Needs a private cache without them; never overwrites a file.
	const char* arriveDir = std::getenv("HE_DUMP_AUTOLANDARRIVE");
	const char* arriveAt  = std::getenv("HE_DUMP_AUTOLANDARRIVEAT");
	if (arriveDir && *arriveDir && beforeScene == (arriveAt && std::string_view(arriveAt) == "early"))
	{
		namespace fs = std::filesystem;
		for (const char* rel : witnessGroup().arrayPaths)
		{
			const std::string relPath(rel);
			const std::string leaf = fs::path(relPath).filename().string();
			const fs::path dst = GlobalState::engineContentCacheDir() / fs::path(relPath.substr(std::strlen("Engine/")));
			std::error_code ec;
			const bool before = fs::exists(contentManager().resolveAbsolutePath(relPath), ec);
			if (!before)
			{
				fs::create_directories(dst.parent_path(), ec);
				fs::copy_file(fs::path(arriveDir) / leaf, dst, fs::copy_options::skip_existing, ec);
			}
			const TextureAsset* t = contentManager().getTexture(contentManager().loadAsset(relPath));
			HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_AUTOLANDARRIVE (%s) %s: %s, loaded %s (%ux%u, %u layers, %u mips)",
				beforeScene ? "early" : "mid", leaf.c_str(), before ? "WAS ALREADY THERE" : (ec ? "copy FAILED" : "copied"),
				t ? "yes" : "NO", t ? t->width : 0u, t ? t->height : 0u, t ? t->layers : 0u, t ? t->mipLevels : 0u);
		}
		contentManager().noteContentChanged();
	}

	// HE_DUMP_GIREFIT (with HE_DUMP_GI): the DDGI probe-grid refit witness. Halfway through the settle frames a 100 m slab appears
	// beside the scene, so the scene box leaves the fitted grid and the backend must refit and recreate its probe atlases mid-run
	// (GIProbeGrid.h): the log shows "GI probe grid" twice, validation / the debug layer stay quiet.
	if (const char* gf = std::getenv("HE_DUMP_GIREFIT"); gf && *gf && !beforeScene && m_editorWorld)
	{
		addCube(*m_editorWorld, "RefitSlab", glm::vec3(170.0f, 300.0f, 0.0f) + m_dumpGroundShift, 0.0f, glm::vec3(100.0f, 0.2f, 100.0f));
		HE_LOG_INFO(Editor, "%s", "EditorApplication: HE_DUMP_GIREFIT slab added halfway through the settle frames");
	}
}

void EditorApplication::dumpGroundRawTest(IRenderer* r)
{
	// HE_DUMP_RAWTEST=1 (with HE_DUMP_AUTOLAND=rawconst): the oracle of EditorCameraOverride::rawOutput. The landscape is an
	// unlit constant (0.2, 0.4, 0.6); a raw orthographic capture from above has to give 51 102 153 in every pixel, and the
	// ordinary capture of the same view does not (tonemap).
	if (!envOn("HE_DUMP_RAWTEST")) return;
	for (int pass = 0; pass < 3; ++pass)
	{
		EditorCameraOverride cam;
		cam.active = true; cam.orthographic = true; cam.rawOutput = (pass >= 1); cam.rawSrgb = (pass == 2);
		cam.editorIcons = false;
		cam.orthoHalfHeight = 20.0f;
		cam.position = glm::vec3(-40.0f, 450.0f, 0.0f) + m_dumpGroundShift;
		cam.view = glm::lookAt(cam.position, cam.position + glm::vec3(0, -1, 0), glm::vec3(0, 0, -1));
		cam.farPlane = 300.0f;
		std::vector<uint8_t> img;
		const bool ok = r->RenderSceneImage(cam, 64, 64, img) && img.size() == 64u * 64u * 4u;
		unsigned lo[3] = { 255, 255, 255 }, hi[3] = { 0, 0, 0 };
		for (size_t i = 0; ok && i < 64u * 64u; ++i)
			for (int c = 0; c < 3; ++c)
			{
				lo[c] = std::min<unsigned>(lo[c], img[i * 4 + size_t(c)]);
				hi[c] = std::max<unsigned>(hi[c], img[i * 4 + size_t(c)]);
			}
		HE_LOG_INFO(Editor, "EditorApplication: HE_DUMP_RAWTEST %s: %s r %u..%u g %u..%u b %u..%u (expected %s)",
		            pass == 0 ? "ordinary" : pass == 1 ? "raw" : "raw sRGB", ok ? "ok" : "FAILED",
		            lo[0], hi[0], lo[1], hi[1], lo[2], hi[2],
		            pass == 2 ? "124 169 203 (the sRGB curve of 0.2 0.4 0.6)" : "51 102 153 when raw");
	}
}
