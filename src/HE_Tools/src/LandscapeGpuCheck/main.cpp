// landscape_gpu_check — the world-scale landscape (Thema 326, step 2, part B) drawn by the real backend code, offscreen, and compared with
// geometry the checker knows.
//
//   landscape_gpu_check [--out <dir>] [--only gl|metal|d3d11|d3d12|vulkan] [--arrays <EngineContent root>] [--measure]
//
// Two layers per backend. (1) OFFSCREEN: the backend's landscape class (OpenGLLandscape, MetalLandscape) draws into a target of the tool's own,
// and colour and depth are compared with the plane, pixel by pixel. (2) ENGINE: the real renderer (RendererFactory, hidden window, the backend's
// scene pass, forward and deferred) draws the same world through IRenderer::SetLandscapeProvider and RenderSceneImage, and the picture is
// checked for ground where the plane is and sky where it is not (tone-mapped, so not for exact colours).
//
// Scene 1 ("ramp"): 32 x 32 tiles of the real geometry whose ground is the plane y = 600 + 0.1 * (x - 3072), all paint on layer 0. A plane is
// reproduced exactly at every level of detail, so the ground height at any pixel is known, and the quadtree's levels, the morph and the
// tile/coarse lookups cannot hide behind "close enough". Per pixel the checker intersects the camera ray with the plane and compares
//   * hole or extra: is something drawn where the plane is (within 5 km), nothing where it is not;
//   * depth: the distance to the drawn surface against the distance to the plane;
//   * colour: layer colour 0 times ambient + sun * n.l with the plane's normal.
// The camera then jumps 10 km, the store streams (the atlas holds ~190 of the 1024 tiles, so slots are released and reused) and the same
// checks run on the same images (the second frame's uploads and table updates are executed on top of the first). Scene 2 ("hills") is the engine's procedural fBm, drawn for the eye and checked only for "ground there".
// Writes landscape_<backend>_<scene>.png. Not a test: it needs a window system and a GPU, and it measures no time.
#include "EngineCheck.h"
#include "GpuCheck.h"

#include <ContentManager/ContentManager.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeEdit.h>
#include <HorizonScene/LandscapeFarBake.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/LandscapeWater.h>
#include <HorizonScene/LandscapeWorldProxies.h>
#include <HorizonScene/LandscapeSource.h>
#include <HorizonScene/LandscapeTile.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <thread>

#if defined(_WIN32) && defined(HE_CHECK_D3D12)
#include <Windows.h>
#undef far   // windef.h's legacy near/far keywords collide with the `far` distance-counter below
#undef near
#endif

using namespace HE;

namespace
{
constexpr float  kMin = 0.0f, kScale = 3000.0f;
constexpr double kSlope = 0.1, kBase = 600.0, kPivot = 3072.0;
constexpr int    kTiles = 32;                     // the ramp world: 16.4 km, more than the atlas holds, so moving evicts and reuses slots
constexpr int    kHillsTiles = 12;
constexpr int    kFarTiles = 24;                  // the far image scene: 12.3 km, most of it outside a small atlas
constexpr double kWorld = kTiles * 512.0;
constexpr int    kW = 480, kH = 270;

// --hcells <n>: every scene's world with n height cells a tile instead of 256 (512 m tiles as ever, so n = 1024 is 0.5 m between
// vertices and n = 64 is 8 m), the weights at half of it. The scenes are laid out in metres, so the same checks hold.
int g_hCells = 0;
ProceduralLandscapeParams worldParams()
{
	ProceduralLandscapeParams p;
	if (g_hCells > 0)
	{
		p.geometry.hCells  = static_cast<uint16_t>(g_hCells);
		p.geometry.wTexels = static_cast<uint16_t>(std::max(4, g_hCells / 2));
	}
	return p;
}
} // namespace

size_t gpucheck::checkBudgetMB(size_t mb)
{
	const double k = static_cast<double>(worldParams().geometry.decodedBytes()) / static_cast<double>(LandscapeGeometry{}.decodedBytes());
	return static_cast<size_t>(static_cast<double>(mb) * 1024.0 * 1024.0 * k);
}

namespace
{

// height(x) = kBase + kSlope * (x - kPivot); all paint on layer 0
class RampSource final : public LandscapeTileSource
{
public:
	RampSource()
	{
		ProceduralLandscapeParams p = worldParams();
		p.tilesX = p.tilesZ = kTiles;
		m_base = ProceduralLandscapeSource(p).generate({ 0, 0 });
		const int ch = m_base.geometry.channels;
		for (auto& level : m_base.weights)
			for (size_t t = 0; t + static_cast<size_t>(ch) <= level.size(); t += static_cast<size_t>(ch))
				for (int c = 0; c < ch; ++c) level[t + static_cast<size_t>(c)] = c == 0 ? 255 : 0;
	}
	const LandscapeGeometry& geometry() const override { return m_base.geometry; }
	int  tilesX() const override { return kTiles; }
	int  tilesZ() const override { return kTiles; }
	bool heightRange(float& minM, float& scaleM) const override { minM = kMin; scaleM = kScale; return true; }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override
	{
		if (key.x < 0 || key.z < 0 || key.x >= kTiles || key.z >= kTiles) return false;
		out = m_base;
		const int cells = out.geometry.hCells;
		const double spacing = out.geometry.tileM / cells;
		for (size_t level = 0; level < out.heights.size(); ++level)
		{
			const int dim = out.geometry.heightDim(static_cast<int>(level));
			for (int j = 0; j < dim; ++j)
				for (int i = 0; i < dim; ++i)
				{
					const double x = (static_cast<double>(key.x) * cells + static_cast<double>(i) * (1 << level)) * spacing;
					const double v = std::clamp((kBase + kSlope * (x - kPivot) - kMin) / kScale * 65535.0, 0.0, 65535.0);
					out.heights[level][static_cast<size_t>(j) * static_cast<size_t>(dim) + static_cast<size_t>(i)] = static_cast<uint16_t>(std::lround(v));
				}
		}
		if (maxLevels >= 0)
		{
			out.heights.resize(std::min<size_t>(out.heights.size(), static_cast<size_t>(maxLevels)));
			out.weights.resize(std::min<size_t>(out.weights.size(), static_cast<size_t>(maxLevels)));
		}
		return true;
	}

private:
	LandscapeTile m_base;
};

// The ramp again as a world that is NOT square (16 x 8 tiles) with paint that is not all layer 0: layer 1 in one 64 m square of
// ground and layer 5 (the second weight page) in another, layer 0 everywhere else. For the material check: a weight read from the
// wrong place, the wrong page or the wrong channel shows the wrong colour at a known pixel (gpucheck::kPaint*).
class PaintedSource final : public LandscapeTileSource
{
public:
	const LandscapeGeometry& geometry() const override { return m_ramp.geometry(); }
	int  tilesX() const override { return gpucheck::kPaintTilesX; }
	int  tilesZ() const override { return gpucheck::kPaintTilesZ; }
	bool heightRange(float& minM, float& scaleM) const override { return m_ramp.heightRange(minM, scaleM); }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override
	{
		if (key.x < 0 || key.z < 0 || key.x >= tilesX() || key.z >= tilesZ() || !m_ramp.load(key, -1, out)) return false;
		const int ch = out.geometry.channels;
		for (size_t level = 0; level < out.weights.size(); ++level)
		{
			const int dim = std::max(1, out.geometry.wTexels >> level);
			const double texel = out.geometry.tileM / dim;
			for (int j = 0; j < dim; ++j)
				for (int i = 0; i < dim; ++i)
				{
					const double x = key.x * static_cast<double>(out.geometry.tileM) + (i + 0.5) * texel, z = key.z * static_cast<double>(out.geometry.tileM) + (j + 0.5) * texel;
					const int layer = gpucheck::paintLayerAt(x, z);
					uint8_t* w = &out.weights[level][(static_cast<size_t>(j) * static_cast<size_t>(dim) + static_cast<size_t>(i)) * static_cast<size_t>(ch)];
					for (int c = 0; c < ch; ++c) w[c] = c == layer ? 255 : 0;
				}
		}
		if (maxLevels >= 0)
		{
			out.heights.resize(std::min<size_t>(out.heights.size(), static_cast<size_t>(maxLevels)));
			out.weights.resize(std::min<size_t>(out.weights.size(), static_cast<size_t>(maxLevels)));
		}
		return true;
	}

private:
	RampSource m_ramp;
};

// A world of any size for nothing (scene 6): heights are a formula of the absolute position, all paint on layer 0, and there is no
// coarse() at all, only coarseWindow() computed for the window asked for. What a pack too large for memory looks like to the runtime.
class FormulaSource final : public LandscapeTileSource
{
public:
	explicit FormulaSource(int tiles) : m_tiles(tiles)
	{
		ProceduralLandscapeParams p = worldParams();
		p.tilesX = p.tilesZ = 1;
		m_base = ProceduralLandscapeSource(p).generate({ 0, 0 });
		const int ch = m_base.geometry.channels;
		for (auto& level : m_base.weights)
			for (size_t t = 0; t + static_cast<size_t>(ch) <= level.size(); t += static_cast<size_t>(ch))
				for (int c = 0; c < ch; ++c) level[t + static_cast<size_t>(c)] = c == 0 ? 255 : 0;
	}
	static uint16_t heightAt(double x, double z) { return static_cast<uint16_t>(std::lround(30000.0 + 9000.0 * std::sin(x / 900.0) * std::cos(z / 1300.0))); }
	const LandscapeGeometry& geometry() const override { return m_base.geometry; }
	int  tilesX() const override { return m_tiles; }
	int  tilesZ() const override { return m_tiles; }
	bool heightRange(float& minM, float& scaleM) const override { minM = 0.0f; scaleM = 3000.0f; return true; }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override
	{
		if (key.x < 0 || key.z < 0 || key.x >= m_tiles || key.z >= m_tiles) return false;
		out = m_base;
		const double spacing = out.geometry.tileM / out.geometry.hCells;
		for (size_t level = 0; level < out.heights.size(); ++level)
		{
			const int dim = out.geometry.heightDim(static_cast<int>(level));
			for (int j = 0; j < dim; ++j)
				for (int i = 0; i < dim; ++i)
					out.heights[level][static_cast<size_t>(j) * static_cast<size_t>(dim) + static_cast<size_t>(i)] =
					    heightAt((static_cast<double>(key.x) * out.geometry.hCells + static_cast<double>(i) * (1 << level)) * spacing,
					             (static_cast<double>(key.z) * out.geometry.hCells + static_cast<double>(j) * (1 << level)) * spacing);
		}
		if (maxLevels >= 0)
		{
			out.heights.resize(std::min<size_t>(out.heights.size(), static_cast<size_t>(maxLevels)));
			out.weights.resize(std::min<size_t>(out.weights.size(), static_cast<size_t>(maxLevels)));
		}
		return true;
	}
	std::shared_ptr<const LandscapeCoarseWorld> coarseWindow(LandscapeTileKey origin, int tx, int tz) const override
	{
		const LandscapeGeometry& g = m_base.geometry;
		const LandscapeCoarseLayout layout = LandscapeCoarseLayout::forGeometry(g, landscapeFirstCoarseLevel(g));
		LandscapeCoarseWorld c;
		c.tilesX = tx;
		c.tilesZ = tz;
		c.tileM = g.tileM;
		c.heightLevel = layout.heightLevel;
		c.cellsPerTile = g.hCells >> layout.heightLevel;
		c.weightLevel = layout.weightLevel;
		c.texelsPerTile = g.wTexels >> layout.weightLevel;
		c.channels = g.channels;
		const double cell = g.tileM / c.cellsPerTile;
		LandscapeGrid16 g0;
		g0.w = tx * c.cellsPerTile + 1;
		g0.h = tz * c.cellsPerTile + 1;
		g0.v.resize(static_cast<size_t>(g0.w) * g0.h);
		for (int z = 0; z < g0.h; ++z)
			for (int x = 0; x < g0.w; ++x)
				g0.v[static_cast<size_t>(z) * g0.w + x] = heightAt((static_cast<double>(origin.x) * c.cellsPerTile + x) * cell, (static_cast<double>(origin.z) * c.cellsPerTile + z) * cell);
		c.heights.push_back(std::move(g0));
		c.weightsW = tx * c.texelsPerTile;
		c.weightsH = tz * c.texelsPerTile;
		c.weights.assign(static_cast<size_t>(c.weightsW) * c.weightsH * c.channels, 0);
		for (size_t t = 0; t < c.weights.size(); t += c.channels) c.weights[t] = 255;
		return std::make_shared<const LandscapeCoarseWorld>(landscapeCoarseCrop(c, { 0, 0 }, tx, tz));   // builds the grids above grid 0
	}

private:
	int           m_tiles;
	LandscapeTile m_base;
};

// A world with a baked far image on top of a source that has none (scene 4): everything else is the base's.
class FarSource final : public LandscapeTileSource
{
public:
	FarSource(std::shared_ptr<const LandscapeTileSource> base, std::shared_ptr<const LandscapeFarTable> table) : m_base(std::move(base)), m_table(std::move(table)) {}
	const LandscapeGeometry& geometry() const override { return m_base->geometry(); }
	int  tilesX() const override { return m_base->tilesX(); }
	int  tilesZ() const override { return m_base->tilesZ(); }
	bool load(LandscapeTileKey key, int maxLevels, LandscapeTile& out) const override { return m_base->load(key, maxLevels, out); }
	bool heightRange(float& minM, float& scaleM) const override { return m_base->heightRange(minM, scaleM); }
	const LandscapeCoarseWorld* coarse() const override { return m_base->coarse(); }
	std::shared_ptr<const LandscapeCoarseWorld> coarseWindow(LandscapeTileKey o, int tx, int tz) const override { return m_base->coarseWindow(o, tx, tz); }
	const LandscapeFarTable* farImage() const override { return m_table.get(); }

private:
	std::shared_ptr<const LandscapeTileSource> m_base;
	std::shared_ptr<const LandscapeFarTable>   m_table;
};

bool settle(LandscapeRuntime& rt, const glm::dvec3& cam, const glm::dvec3& origin, int ms = 120000)
{
	const auto t0 = std::chrono::steady_clock::now();
	for (;;)
	{
		rt.updateAt(cam, glm::vec3(0.0f), 5.0, origin);
		if (rt.store()->settled() && rt.atlas()->stats().used == rt.store()->residentKeys().size()) return true;
		if (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() > ms) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

struct Camera
{
	glm::dvec3 pos;       // absolute
	glm::dvec3 dir;
	glm::dvec3 origin;    // the floating origin the frame is relative to
};

gpucheck::RenderIn makeInput(const Camera& c, bool depthIsNdc, LandscapeRuntime& rt)
{
	gpucheck::RenderIn in;
	in.width = kW;
	in.height = kH;
	in.depthIsNdc = depthIsNdc;
	in.origin = c.origin;
	const glm::vec3 eye = glm::vec3(c.pos - c.origin);
	const glm::mat4 view = glm::lookAt(eye, eye + glm::vec3(glm::normalize(c.dir)), glm::vec3(0, 1, 0));
	const glm::mat4 proj = glm::perspective(glm::radians(70.0f), static_cast<float>(kW) / static_cast<float>(kH), 2.0f, 20000.0f);
	in.viewProj = proj * view;
	in.proj = proj;
	in.view = view;
	const glm::dvec3 origin = c.origin;
	in.provider = rt.renderProvider([origin]() { return origin; });
	return in;
}

// The ray through a pixel centre, in absolute space.
struct Ray { glm::dvec3 o, d; };
Ray pixelRay(const gpucheck::RenderIn& in, int px, int py)
{
	const glm::dmat4 inv = glm::inverse(glm::dmat4(in.viewProj));
	const double nx = (px + 0.5) / in.width * 2.0 - 1.0, ny = 1.0 - (py + 0.5) / in.height * 2.0;
	const double zNear = -1.0;   // the GL-convention matrix: ndc z of the near plane
	glm::dvec4 a = inv * glm::dvec4(nx, ny, zNear, 1.0), b = inv * glm::dvec4(nx, ny, 1.0, 1.0);
	const glm::dvec3 pa = glm::dvec3(a) / a.w + in.origin, pb = glm::dvec3(b) / b.w + in.origin;
	return { pa, glm::normalize(pb - pa) };
}

// What each backend drew, kept to be compared with the other (the morph, the lookups and the shading are the same maths in GLSL and MSL).
std::map<std::string, gpucheck::RenderOut>& drawn(const char* scene)
{
	static std::map<std::string, std::map<std::string, gpucheck::RenderOut>> all;
	return all[scene];
}

struct Tally
{
	int failures = 0;
	void check(bool ok, const char* what, const std::string& detail = {})
	{
		if (!ok) { ++failures; std::printf("    FAIL  %s %s\n", what, detail.c_str()); }
	}
};

void writePng(const std::string& path, const gpucheck::RenderOut& out)
{
	gpucheck::writePngFile(path, out.width, out.height, out.rgba.data());
}

// The checks of scene 1 on one image.
void checkRamp(const char* label, const gpucheck::RenderIn& in, const gpucheck::RenderOut& out, const Camera& cam, uint64_t atlasUploads, uint64_t atlasReleases, Tally& tally)
{
	const float sunLen = glm::length(in.sunDir);
	const glm::dvec3 n = glm::normalize(glm::dvec3(-kSlope, 1.0, 0.0));
	const double ndl = std::max(glm::dot(n, glm::dvec3(in.sunDir / sunLen)), 0.0);
	const glm::vec4 layer0 = LandscapeRuntimeConfig::defaultLayerColors()[0];
	const glm::vec3 expectColor = glm::vec3(layer0) * (in.ambient + in.sunColor * static_cast<float>(ndl));

	int expectedHit = 0, holes = 0, extras = 0, depthChecked = 0, depthBad = 0, colourChecked = 0, colourBad = 0;
	double worstDepth = 0.0;
	int worstColour = 0;
	for (int py = 0; py < in.height; ++py)
		for (int px = 0; px < in.width; ++px)
		{
			const Ray r = pixelRay(in, px, py);
			// plane: y - kSlope * x = kBase - kSlope * kPivot
			const double den = r.d.y - kSlope * r.d.x;
			double t = -1.0;
			if (std::abs(den) > 1e-9) t = (kBase - kSlope * kPivot - r.o.y + kSlope * r.o.x) / den;
			bool hit = t > 0.0;
			glm::dvec3 p(0.0);
			if (hit)
			{
				p = r.o + r.d * t;
				hit = p.x >= 0.0 && p.x <= kWorld && p.z >= 0.0 && p.z <= kWorld && t < 20000.0 - 1.0;
			}
			const float zw = out.depth[static_cast<size_t>(py) * static_cast<size_t>(in.width) + static_cast<size_t>(px)];
			const bool drawn = zw < 1.0f;
			if (hit && t < 5000.0)
			{
				++expectedHit;
				if (!drawn) { ++holes; continue; }
				// distance to the drawn surface
				const double ndcz = in.depthIsNdc ? zw : zw * 2.0 - 1.0;
				const double nx = (px + 0.5) / in.width * 2.0 - 1.0, ny = 1.0 - (py + 0.5) / in.height * 2.0;
				glm::dvec4 q = glm::inverse(glm::dmat4(in.viewProj)) * glm::dvec4(nx, ny, ndcz, 1.0);
				const glm::dvec3 P = glm::dvec3(q) / q.w + in.origin;
				const double tm = glm::length(P - r.o);
				const double te = glm::length(p - r.o);
				if (te < 4000.0)
				{
					++depthChecked;
					const double err = std::abs(tm - te), tol = 0.35 + 3e-4 * te;
					worstDepth = std::max(worstDepth, err - tol);
					if (err > tol) ++depthBad;
				}
				if (te < 5000.0)   // out to where the coarse world's weights are read, not only the tiles'
				{
					++colourChecked;
					const uint8_t* c = &out.rgba[(static_cast<size_t>(py) * static_cast<size_t>(in.width) + static_cast<size_t>(px)) * 4];
					int worst = 0;
					for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(c[k]) - static_cast<int>(std::lround(std::clamp(expectColor[k], 0.0f, 1.0f) * 255.0f))));
					worstColour = std::max(worstColour, worst);
					if (worst > 4) ++colourBad;
				}
			}
			else if (!hit && drawn)
				++extras;
		}
	std::printf("  %-26s patches %llu in %llu draws, uploads %llu (atlas %llu), expected-hit px %d: holes %d, extras %d | depth %d px, bad %d | colour %d px, bad %d (worst %d/255)\n",
	            label, static_cast<unsigned long long>(out.patches), static_cast<unsigned long long>(out.drawCalls), static_cast<unsigned long long>(out.uploads),
	            static_cast<unsigned long long>(atlasUploads), expectedHit, holes, extras, depthChecked, depthBad, colourChecked, colourBad, worstColour);
	(void)cam;
	std::printf("  %-26s atlas releases so far: %llu\n", "", static_cast<unsigned long long>(atlasReleases));
	tally.check(expectedHit > in.width * in.height / 10, "the camera sees the ground", std::to_string(expectedHit) + " px");
	tally.check(holes <= expectedHit / 500, "no holes in the ground", std::to_string(holes) + " px");
	tally.check(extras <= in.width * in.height / 500, "nothing drawn where there is no ground", std::to_string(extras) + " px");
	tally.check(depthBad <= depthChecked / 500 && depthChecked > 100, "the drawn surface is the plane", std::to_string(depthBad) + " of " + std::to_string(depthChecked) + " px, worst excess " + std::to_string(worstDepth) + " m");
	tally.check(colourBad <= colourChecked / 200 && colourChecked > 100, "the paint and the light are right", std::to_string(colourBad) + " of " + std::to_string(colourChecked) + " px");
	tally.check(out.uploads == atlasUploads, "every upload the runtime counted was executed");
	tally.check(out.rejected == 0, "no upload or table update was refused");
	tally.check(out.error.empty(), "no GL error", out.error);
}

int runBackend(gpucheck::Backend& be, const std::string& packPath, const std::filesystem::path& outDir)
{
	Tally tally;
	std::printf("[%s]\n", be.name());

	uint64_t lastUploads = 0;
	// ── scene 1: the ramp ──
	{
		LandscapeRuntime rt;
		LandscapeRuntimeConfig cfg;
		cfg.store.byteBudget = gpucheck::checkBudgetMB(80);     // about 190 slots, not the 836-slot default
		std::string err;
		if (!rt.beginFromPack(packPath, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
		const bool z1 = be.depthIsNdc();
		Camera a{ { 2600.0, 720.0, 3072.0 }, { 1.0, -0.12, 0.2 }, { 2048.0, 100.0, 1024.0 } };
		if (!settle(rt, a.pos, a.origin)) { std::printf("  the store did not settle\n"); return 1; }
		gpucheck::RenderIn in = makeInput(a, z1, rt);
		gpucheck::RenderOut out;
		if (!be.render(in, out)) { std::printf("  render failed: %s\n", out.error.c_str()); return 1; }
		const uint64_t baseline = out.uploads;   // 0 in the first scene; the backend counts across scenes
		checkRamp("ramp, first position", in, out, a, rt.atlas()->stats().uploads, rt.atlas()->stats().releases, tally);
		writePng((outDir / (std::string("landscape_") + be.name() + "_ramp.png")).string(), out);
		drawn("ramp")[be.name()] = out;

		// a tile and a half on: the store streams, the second frame's uploads go on top of the first's
		Camera b{ { 12000.0, 1640.0, 9000.0 }, { -0.8, -0.1, 0.5 }, { 11264.0, 1000.0, 8192.0 } };
		if (!settle(rt, b.pos, b.origin)) { std::printf("  the store did not settle (2)\n"); return 1; }
		in = makeInput(b, z1, rt);
		if (!be.render(in, out)) { std::printf("  render failed: %s\n", out.error.c_str()); return 1; }
		lastUploads = out.uploads;
		checkRamp("ramp, camera jumped 10 km", in, out, b, rt.atlas()->stats().uploads, rt.atlas()->stats().releases, tally);
		tally.check(rt.atlas()->stats().releases > 0, "the jump released slots (the streaming path ran)");
		(void)baseline;
	}

	// ── scene 2: hills, for the eye ──
	{
		const uint64_t uploadsBefore = lastUploads;
		ProceduralLandscapeParams p = worldParams();
		p.tilesX = p.tilesZ = kHillsTiles;
		auto src = std::make_shared<ProceduralLandscapeSource>(p);
		LandscapeRuntime rt;
		LandscapeRuntimeConfig cfg;
		cfg.store.byteBudget = gpucheck::checkBudgetMB(80);
		std::string err;
		if (!rt.begin(src, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
		Camera c{ { 1200.0, 2600.0, 1200.0 }, { 0.7, -0.22, 0.7 }, { 0.0, 0.0, 0.0 } };
		if (!settle(rt, c.pos, c.origin)) { std::printf("  the store did not settle (hills)\n"); return 1; }
		gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
		in.width = 960;
		in.height = 540;
		gpucheck::RenderOut out;
		if (!be.render(in, out)) { std::printf("  render failed: %s\n", out.error.c_str()); return 1; }
		int ground = 0;
		for (float d : out.depth) ground += d < 1.0f ? 1 : 0;
		std::printf("  %-26s patches %llu in %llu draws, uploads %llu, ground %.1f %% of the image\n", "hills", static_cast<unsigned long long>(out.patches),
		            static_cast<unsigned long long>(out.drawCalls), static_cast<unsigned long long>(out.uploads), 100.0 * ground / static_cast<double>(out.depth.size()));
		tally.check(ground > static_cast<int>(out.depth.size()) / 5, "the hills fill part of the image");
		tally.check(out.uploads - uploadsBefore == rt.atlas()->stats().uploads, "every upload the runtime counted was executed");
		writePng((outDir / (std::string("landscape_") + be.name() + "_hills.png")).string(), out);
		drawn("hills")[be.name()] = out;
	}
	// ── scene 3: the ground in world coordinates (the albedo array of a texture group) ──
	{
		// the ramp world: every texel is 100 % layer 0, so the ground shows slice 0 and nothing else
		LandscapeRuntime rt;
		LandscapeRuntimeConfig cfg;
		cfg.store.byteBudget = gpucheck::checkBudgetMB(80);
		cfg.textureGroup = 0;            // the frame then names the group's albedo array; what the backend binds is the tool's own
		cfg.textureMeters = 8.0f;
		std::string err;
		if (!rt.beginFromPack(packPath, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
		// slices 0-3: stripes (left half / right half of a tile) in colours nothing else in the picture has
		gpucheck::TexArray tex;
		tex.size = 64;
		tex.layers = 4;
		tex.rgba.resize(static_cast<size_t>(tex.size) * static_cast<size_t>(tex.size) * 4u * 4u);
		const uint8_t colours[4][2][3] = { { { 255, 0, 0 }, { 255, 255, 0 } }, { { 0, 255, 0 }, { 0, 255, 255 } }, { { 0, 0, 255 }, { 255, 0, 255 } }, { { 255, 255, 255 }, { 0, 0, 0 } } };
		for (int l = 0; l < 4; ++l)
			for (int y = 0; y < tex.size; ++y)
				for (int x = 0; x < tex.size; ++x)
				{
					uint8_t* px = &tex.rgba[((static_cast<size_t>(l) * static_cast<size_t>(tex.size) + static_cast<size_t>(y)) * static_cast<size_t>(tex.size) + static_cast<size_t>(x)) * 4u];
					const uint8_t* c = colours[l][x < tex.size / 2 ? 0 : 1];
					px[0] = c[0]; px[1] = c[1]; px[2] = c[2]; px[3] = 255;
				}
		Camera c{ { 2600.0, 720.0, 3072.0 }, { 1.0, -0.12, 0.2 }, { 2048.0, 100.0, 1024.0 } };
		if (!settle(rt, c.pos, c.origin)) { std::printf("  the store did not settle (world uv)\n"); return 1; }
		const auto shot = [&](const Camera& cam, const gpucheck::TexArray* array, gpucheck::RenderOut& out) {
			gpucheck::RenderIn in = makeInput(cam, be.depthIsNdc(), rt);
			in.albedo = array;
			return be.render(in, out);
		};
		gpucheck::RenderOut flat, textured, shifted;
		if (!shot(c, nullptr, flat) || !shot(c, &tex, textured)) { std::printf("  render failed (world uv)\n"); return 1; }
		size_t ground = 0, changed = 0, red = 0, yellow = 0, flatGreen = 0;
		for (size_t i = 0; i < flat.depth.size(); ++i)
		{
			if (flat.depth[i] >= 1.0f) continue;
			++ground;
			int worst = 0;
			for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(flat.rgba[i * 4 + static_cast<size_t>(k)]) - static_cast<int>(textured.rgba[i * 4 + static_cast<size_t>(k)])));
			changed += worst > 16 ? 1 : 0;
			const int r = textured.rgba[i * 4], g = textured.rgba[i * 4 + 1], b = textured.rgba[i * 4 + 2];
			// slice 0 is red | yellow, lit: no blue at all; the flat layer 0 is green with blue in it
			if (b < 6 && r > 30) { (g < 6 ? red : yellow) += 1; }
			if (flat.rgba[i * 4 + 1] > flat.rgba[i * 4] && flat.rgba[i * 4 + 2] > 6) ++flatGreen;
		}
		std::printf("  %-26s %zu of %zu ground pixels differ from the flat colours by more than 16/255, red %zu, yellow %zu\n", "world uv, textured", changed, ground, red, yellow);
		tally.check(ground > flat.depth.size() / 4, "the ramp fills part of the image (world uv)");
		tally.check(flatGreen * 10 > ground * 9, "without the array the ground is the flat green");
		tally.check(changed * 10 > ground * 9, "the albedo array changes the ground");
		tally.check(red * 20 > ground && yellow * 20 > ground, "both halves of the slice's stripe show");
		// the same absolute view from another floating origin: the texture must stay where it is in the world
		Camera c2 = c;
		c2.origin = { 1000.37, 0.0, -512.11 };
		if (!settle(rt, c2.pos, c2.origin)) { std::printf("  the store did not settle (world uv, shifted origin)\n"); return 1; }
		if (!shot(c2, &tex, shifted)) { std::printf("  render failed (world uv, shifted origin)\n"); return 1; }
		size_t differing = 0;
		for (size_t i = 0; i + 3 < textured.rgba.size(); i += 4)
		{
			int worst = 0;
			for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(textured.rgba[i + static_cast<size_t>(k)]) - static_cast<int>(shifted.rgba[i + static_cast<size_t>(k)])));
			differing += worst > 16 ? 1 : 0;
		}
		std::printf("  %-26s %zu pixels more than 16/255 apart from the same view with the origin moved\n", "world uv, origin moved", differing);
		tally.check(differing * 500 <= textured.rgba.size() / 4, "the texture stays put when the floating origin moves");
		// Normal and mask arrays of the group: a normal leaning towards the sun lights the ground more, away from it less; a mask with AO 0.5 darkens the ambient part.
		const auto solid = [](uint8_t r, uint8_t g, uint8_t b) {
			gpucheck::TexArray t;
			t.size = 4;
			t.layers = 4;
			t.rgba.resize(4u * 4u * 4u * 4u);
			for (size_t i = 0; i < t.rgba.size(); i += 4) { t.rgba[i] = r; t.rgba[i + 1] = g; t.rgba[i + 2] = b; t.rgba[i + 3] = 255; }
			return t;
		};
		const auto meanLum = [&](const gpucheck::RenderOut& o) {
			double sum = 0.0;
			size_t n = 0;
			for (size_t i = 0; i < flat.depth.size(); ++i)
			{
				if (flat.depth[i] >= 1.0f) continue;
				sum += 0.3 * o.rgba[i * 4] + 0.59 * o.rgba[i * 4 + 1] + 0.11 * o.rgba[i * 4 + 2];
				++n;
			}
			return n ? sum / static_cast<double>(n) : 0.0;
		};
		// the sun is at (+0.45, +0.8, +0.55): +x and +z lean towards it. Tangent space is OpenGL's: red = +u = +x, green = +v = +z.
		const gpucheck::TexArray nFlat = solid(128, 128, 255), nPlusZ = solid(128, 204, 230), nMinusZ = solid(128, 51, 230), nPlusX = solid(204, 128, 230), nMinusX = solid(51, 128, 230);
		const gpucheck::TexArray ao1 = solid(255, 128, 128), ao05 = solid(128, 128, 128);
		const auto lum = [&](const gpucheck::TexArray* normal, const gpucheck::TexArray* mask, double& out) {
			gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
			in.albedo = &tex;
			in.normal = normal;
			in.mask = mask;
			gpucheck::RenderOut o;
			if (!be.render(in, o)) return false;
			out = meanLum(o);
			return true;
		};
		double lFlat = 0, lPz = 0, lMz = 0, lPx = 0, lMx = 0, lNoAo = 0, lAo = 0, lNone = 0;
		if (!lum(nullptr, nullptr, lNone) || !lum(&nFlat, nullptr, lFlat) || !lum(&nPlusZ, nullptr, lPz) || !lum(&nMinusZ, nullptr, lMz) || !lum(&nPlusX, nullptr, lPx) ||
		    !lum(&nMinusX, nullptr, lMx) || !lum(nullptr, &ao1, lNoAo) || !lum(nullptr, &ao05, lAo))
		{ std::printf("  render failed (world uv maps)\n"); return 1; }
		std::printf("  %-26s mean luminance: no maps %.2f, flat normal %.2f, +z %.2f, -z %.2f, +x %.2f, -x %.2f; AO 1 %.2f, AO 0.5 %.2f\n", "world uv, normal + mask", lNone, lFlat, lPz, lMz, lPx, lMx, lNoAo, lAo);
		tally.check(std::abs(lFlat - lNone) < 1.0, "a flat normal array changes nothing");
		tally.check(lPz > lFlat + 3.0 && lMz < lFlat - 3.0, "a normal leaning to +z / -z lights the ground more / less (sun at +z)");
		tally.check(lPx > lFlat + 3.0 && lMx < lFlat - 3.0, "a normal leaning to +x / -x lights the ground more / less (sun at +x)");
		tally.check(std::abs(lNoAo - lNone) < 1.0, "an AO of 1 changes nothing");
		tally.check(lAo < lNone - 1.0, "an AO of 0.5 darkens the ambient light");
		writePng((outDir / (std::string("landscape_") + be.name() + "_worlduv.png")).string(), textured);
		drawn("worlduv")[be.name()] = textured;
	}
	// ── scene 4: the baked far image (LandscapeFarMap.h): ground outside the atlas is one access into it ──
	{
		ProceduralLandscapeParams p = worldParams();
		p.tilesX = p.tilesZ = kFarTiles;
		const auto base = std::make_shared<ProceduralLandscapeSource>(p);
		// What an export bakes for this view: the layer blend with the runtime's flat colours (no array is bound in this scene).
		LandscapeFarPaint paint;
		const auto flatColours = LandscapeRuntimeConfig::defaultLayerColors();
		for (size_t i = 0; i < 12; ++i) paint.layerColor[i] = glm::vec3(flatColours[i]);
		paint.layerAo.fill(1.0f);
		const auto bake = [&](const LandscapeFarPainter& painter) {
			LandscapeFarBakeOptions o;
			o.painter = painter;
			auto t = std::make_shared<LandscapeFarTable>();
			LandscapeFarBakeStats st;
			bakeLandscapeFar(*base, [](LandscapeTileKey) { return uint64_t{ 1 }; }, o, nullptr, *t, st);
			return st.baked == st.regions && st.regions > 0 ? t : nullptr;
		};
		const auto real = bake(landscapeFarWeightPainter(paint));
		// A colour no layer has (no green at all): where it shows, the far image is what was read.
		const auto marker = bake([](const LandscapeTileSource&, const LandscapeFarLayout& l, int, int, std::vector<uint8_t>& rgba) {
			rgba.resize(static_cast<size_t>(l.regionSide()) * static_cast<size_t>(l.regionSide()) * 4);
			for (size_t i = 0; i < rgba.size(); i += 4) { rgba[i] = 255; rgba[i + 1] = 0; rgba[i + 2] = 255; rgba[i + 3] = 255; }
			return true;
		});
		if (!real || !marker) { std::printf("  the far image did not bake\n"); return 1; }

		Camera c{ { 2000.0, 3400.0, 2000.0 }, { 0.7, -0.25, 0.7 }, { 0.0, 0.0, 0.0 } };
		const auto shot = [&](const std::shared_ptr<const LandscapeFarTable>& table, gpucheck::RenderOut& out) {
			LandscapeRuntime rt;
			LandscapeRuntimeConfig cfg;
			cfg.store.byteBudget = gpucheck::checkBudgetMB(16);   // a small atlas, so most of the view lies outside it
			std::string err;
			if (!rt.begin(std::make_shared<FarSource>(base, table), cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return false; }
			if (!settle(rt, c.pos, c.origin)) { std::printf("  the store did not settle (far image)\n"); return false; }
			gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
			return be.render(in, out);
		};
		gpucheck::RenderOut without, withReal, withMarker;
		if (!shot(nullptr, without) || !shot(real, withReal) || !shot(marker, withMarker)) { std::printf("  render failed (far image)\n"); return 1; }

		const auto isMarker = [](const gpucheck::RenderOut& o, size_t i) { return o.rgba[i * 4 + 1] < 6 && o.rgba[i * 4] > 20 && o.rgba[i * 4 + 2] > 20; };
		size_t ground = 0, farPx = 0, controlMarker = 0, nearChanged = 0;
		double sumReal[3] = { 0, 0, 0 }, sumWithout[3] = { 0, 0, 0 };
		int worstAll = 0;
		for (size_t i = 0; i < without.depth.size(); ++i)
		{
			if (without.depth[i] >= 1.0f) continue;
			++ground;
			controlMarker += isMarker(without, i) ? 1 : 0;
			int worst = 0;
			for (size_t k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(withMarker.rgba[i * 4 + k]) - static_cast<int>(without.rgba[i * 4 + k])));
			worstAll = std::max(worstAll, worst);
			if (isMarker(withMarker, i))
			{
				++farPx;
				for (size_t k = 0; k < 3; ++k) { sumReal[k] += withReal.rgba[i * 4 + k]; sumWithout[k] += without.rgba[i * 4 + k]; }
			}
			else
				nearChanged += worst > 2 ? 1 : 0;
		}
		if (be.takesFarImage())
		{
			double meanGap = 0.0;
			for (int k = 0; k < 3; ++k) meanGap = std::max(meanGap, farPx ? std::abs(sumReal[k] - sumWithout[k]) / static_cast<double>(farPx) : 255.0);
			std::printf("  %-26s ground %zu px, drawn from the far image %zu, atlas pixels a marker image moved %zu; baked image against the coarse weights: mean gap %.2f/255\n",
			            "far image", ground, farPx, nearChanged, meanGap);
			tally.check(controlMarker == 0, "without a far image nothing has the marker's colour");
			tally.check(farPx > ground / 20, "ground outside the atlas is drawn from the far image");
			tally.check(ground - farPx > 100, "ground inside the atlas is not");
			tally.check(nearChanged == 0, "the far image changes no pixel of a tile that is in the atlas");
			tally.check(meanGap < 4.0, "the baked image is what the layer blend comes to over the same ground", "mean gap " + std::to_string(meanGap));
		}
		else
		{
			std::printf("  %-26s this backend does not take the far image yet; a marker image moved the picture by at most %d/255\n", "far image", worstAll);
			tally.check(worstAll <= 1, "a backend that does not take the far image draws as without one");
		}
		writePng((outDir / (std::string("landscape_") + be.name() + "_far.png")).string(), withReal);
		writePng((outDir / (std::string("landscape_") + be.name() + "_far_marker.png")).string(), withMarker);
		writePng((outDir / (std::string("landscape_") + be.name() + "_far_without.png")).string(), without);

		// The same with the ground TEXTURED (the texture group's array on layers 0-3, the default of a real world): the far image is
		// baked with the mean colour of each slice, which is what the array comes to once a pixel covers many repeats of it.
		if (be.takesFarImage())
		{
			gpucheck::TexArray tex;
			tex.size = 64;
			tex.layers = 4;
			tex.rgba.resize(static_cast<size_t>(tex.size) * static_cast<size_t>(tex.size) * 4u * 4u);
			// Each slice a checker of two colours in 8 x 8 texel squares: its mean is the two colours' mean, at every mip from the squares up.
			const uint8_t colours[4][2][3] = { { { 40, 120, 30 }, { 90, 170, 60 } }, { { 110, 100, 90 }, { 150, 140, 130 } }, { { 200, 180, 110 }, { 160, 140, 80 } }, { { 250, 250, 250 }, { 210, 215, 225 } } };
			LandscapeFarPaint texPaint = paint;
			for (int l = 0; l < 4; ++l)
			{
				for (int y = 0; y < tex.size; ++y)
					for (int x = 0; x < tex.size; ++x)
					{
						uint8_t* px = &tex.rgba[((static_cast<size_t>(l) * static_cast<size_t>(tex.size) + static_cast<size_t>(y)) * static_cast<size_t>(tex.size) + static_cast<size_t>(x)) * 4u];
						const uint8_t* col = colours[l][((x / 8) + (y / 8)) & 1];
						px[0] = col[0]; px[1] = col[1]; px[2] = col[2]; px[3] = 255;
					}
				// The tool's arrays are plain RGBA8 (no sRGB decode when sampled), so the mean is the mean of the bytes.
				for (int k = 0; k < 3; ++k) texPaint.layerColor[static_cast<size_t>(l)][k] = (static_cast<float>(colours[l][0][k]) + static_cast<float>(colours[l][1][k])) / 510.0f;
			}
			// A world that is layer 0 everywhere (the fBm world above is mostly the untextured layers): all of its ground is slice 0.
			const auto texBase = std::make_shared<FormulaSource>(kFarTiles);
			const auto bakeTex = [&](const LandscapeFarPainter& painter) {
				LandscapeFarBakeOptions o;
				o.painter = painter;
				auto t = std::make_shared<LandscapeFarTable>();
				LandscapeFarBakeStats st;
				bakeLandscapeFar(*texBase, {}, o, nullptr, *t, st);
				return st.baked == st.regions && st.regions > 0 ? t : nullptr;
			};
			const auto texReal = bakeTex(landscapeFarWeightPainter(texPaint));
			const auto texMarker = bakeTex([](const LandscapeTileSource&, const LandscapeFarLayout& l, int, int, std::vector<uint8_t>& rgba) {
				rgba.resize(static_cast<size_t>(l.regionSide()) * static_cast<size_t>(l.regionSide()) * 4);
				for (size_t i = 0; i < rgba.size(); i += 4) { rgba[i] = 255; rgba[i + 1] = 0; rgba[i + 2] = 255; rgba[i + 3] = 255; }
				return true;
			});
			if (!texReal || !texMarker) { std::printf("  the far image did not bake (textured)\n"); return 1; }
			const auto shotTex = [&](const std::shared_ptr<const LandscapeFarTable>& table, bool array, gpucheck::RenderOut& out) {
				LandscapeRuntime rt;
				LandscapeRuntimeConfig cfg;
				cfg.store.byteBudget = gpucheck::checkBudgetMB(16);
				cfg.textureGroup = 0;        // the frame names the group's array; what the backend binds is the tool's own
				cfg.textureMeters = 8.0f;
				std::string err;
				if (!rt.begin(std::make_shared<FarSource>(texBase, table), cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return false; }
				if (!settle(rt, c.pos, c.origin)) return false;
				gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
				in.albedo = array ? &tex : nullptr;
				return be.render(in, out);
			};
			gpucheck::RenderOut texWithout, texWith, texFar, flatWithout;
			if (!shotTex(nullptr, true, texWithout) || !shotTex(texReal, true, texWith) || !shotTex(texMarker, true, texFar) || !shotTex(nullptr, false, flatWithout))
			{ std::printf("  render failed (far image, textured)\n"); return 1; }
			// Over the pixels the marker shows to be far ground: the baked picture against the array itself, and (control) against no array.
			double a[3] = { 0, 0, 0 }, b[3] = { 0, 0, 0 };
			size_t n = 0, flatLike = 0;
			for (size_t i = 0; i < texWithout.depth.size(); ++i)
			{
				if (texWithout.depth[i] >= 1.0f || !isMarker(texFar, i)) continue;
				++n;
				for (size_t k = 0; k < 3; ++k) { a[k] += texWith.rgba[i * 4 + k]; b[k] += texWithout.rgba[i * 4 + k]; }
				int worst = 0;
				for (size_t k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(texWithout.rgba[i * 4 + k]) - static_cast<int>(flatWithout.rgba[i * 4 + k])));
				flatLike += worst <= 2 ? 1 : 0;
			}
			double gap = 0.0;
			for (int k = 0; k < 3; ++k) gap = std::max(gap, n ? std::abs(a[k] - b[k]) / static_cast<double>(n) : 255.0);
			std::printf("  %-26s textured ground: baked image against the texture array over %zu far px: mean gap %.2f/255\n", "", n, gap);
			tally.check(n > 0 && flatLike * 4 < n, "the array changes the far ground (the textured control is not the flat one)");
			tally.check(gap < 6.0, "a far image baked from the slices' mean colours is what the textured ground comes to", "mean gap " + std::to_string(gap));
			writePng((outDir / (std::string("landscape_") + be.name() + "_far_textured.png")).string(), texWith);
		}
	}
	// ── scene 5: sculpt and paint that write back (LandscapeEdit.h): a dab shows in the atlas at once, the far levels after the stroke ──
	{
		ProceduralLandscapeParams p = worldParams();
		p.tilesX = p.tilesZ = kFarTiles;
		const auto edits = std::make_shared<LandscapeEditSource>(std::make_shared<ProceduralLandscapeSource>(p));
		LandscapeRuntime rt;
		LandscapeRuntimeConfig cfg;
		cfg.store.byteBudget = gpucheck::checkBudgetMB(16);
		std::string err;
		if (!rt.begin(edits, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
		Camera c{ { 2000.0, 3400.0, 2000.0 }, { 0.7, -0.25, 0.7 }, { 0.0, 0.0, 0.0 } };
		const auto shot = [&](gpucheck::RenderOut& out) {
			if (!settle(rt, c.pos, c.origin)) { std::printf("  the store did not settle (edit)\n"); return false; }
			gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
			return be.render(in, out);
		};
		// Paints layer 3 (the brightest flat colour) over a 300 m disc and raises it, as one stroke.
		LandscapeEditSession session(rt, *edits);
		const auto dab = [&](double x, double z, bool endStroke) {
			if (!session.focus(x, z, 300.0)) return false;
			session.beginStroke();
			const float lx = static_cast<float>(x - session.centre().x), lz = static_cast<float>(z - session.centre().z);
			TerrainPaint::paint(session.terrain(), lx, lz, 3, 250.0f, 50.0f, 1.0f);
			TerrainSculpt::apply(session.terrain(), lx, lz, TerrainSculpt::Op::Raise, 250.0f, 50.0f, 80.0f);
			const size_t n = session.commit();
			if (endStroke) session.endStroke();
			return n > 0;
		};
		const auto differing = [](const gpucheck::RenderOut& a, const gpucheck::RenderOut& b) {
			size_t n = 0;
			for (size_t i = 0; i + 3 < a.rgba.size() && i + 3 < b.rgba.size(); i += 4)
			{
				int worst = 0;
				for (size_t k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(a.rgba[i + k]) - static_cast<int>(b.rgba[i + k])));
				n += worst > 16 ? 1 : 0;
			}
			return n;
		};
		gpucheck::RenderOut before, nearDab, farStroke;
		if (!shot(before)) { std::printf("  render failed (edit)\n"); return 1; }
		// Near the camera (a tile in the atlas): the dab is committed and the stroke left open, so only the in-place path can show it.
		const bool nearOk = dab(2700.0, 2700.0, false);
		const size_t residentBefore = rt.store()->residentKeys().size();
		rt.updateAt(c.pos, glm::vec3(0.0f), 5.0, c.origin);
		const bool stayed = rt.store()->residentKeys().size() == residentBefore;
		gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
		if (!be.render(in, nearDab)) { std::printf("  render failed (edit, near dab)\n"); return 1; }
		// Far from it (outside the atlas): a whole stroke; the far levels follow when it ends. Where: the ground the ray through the
		// upper middle of the picture meets, so the stroke is certainly in view (a fixed point may lie behind a ridge).
		glm::dvec3 farAt(8200.0, 0.0, 8200.0);
		{
			const LandscapeCoarseWorld* cw = edits->coarse();
			const glm::dvec3 dir = glm::normalize(glm::dvec3(0.7, -0.17, 0.7));
			for (double t = 3500.0; t < 16000.0; t += 40.0)
			{
				const glm::dvec3 q = c.pos + dir * t;
				const int gx = std::clamp(static_cast<int>(q.x / cw->cellM(0)), 0, cw->heights[0].w - 1), gz = std::clamp(static_cast<int>(q.z / cw->cellM(0)), 0, cw->heights[0].h - 1);
				if (q.y <= static_cast<double>(cw->heights[0].at(gx, gz)) / 65535.0 * static_cast<double>(p.heightScale)) { farAt = q; break; }
			}
		}
		const bool farOk = dab(farAt.x, farAt.z, true);
		if (!shot(farStroke)) { std::printf("  render failed (edit, far stroke)\n"); return 1; }
		const size_t nearMoved = differing(before, nearDab), farMoved = differing(nearDab, farStroke);
		std::printf("  %-26s a dab near the camera moved %zu px with the stroke still open; a stroke on the far ground (%.0f m away) moved %zu more px\n", "edit", nearMoved, glm::length(farAt - c.pos), farMoved);
		tally.check(nearOk && farOk, "both dabs changed tiles");
		tally.check(stayed, "a dab in an open stroke leaves every tile resident (nothing falls back to the far levels)");
		tally.check(nearMoved > 200, "a dab on a tile in the atlas shows at once");
		// A backend that re-uploads the coarse world on a coarse revision shows the far stroke; the others keep the far levels as they were.
		if (be.refreshesCoarse()) tally.check(farMoved > 30, "a stroke outside the atlas shows on the far levels once it ends");
		else std::printf("  %-26s this backend does not upload the coarse world again yet: the far stroke moved %zu px\n", "", farMoved);
		writePng((outDir / (std::string("landscape_") + be.name() + "_edit.png")).string(), farStroke);
	}
	// ── scene 6: the render window (LandscapeRuntimeConfig::renderWindowTiles): a world larger than the window, drawn as a window that
	//    has just moved, is the picture of the same world drawn whole ──
	{
		constexpr int kTilesWide = 320;   // 164 km: more than the window of 256
		const auto src = std::make_shared<FormulaSource>(kTilesWide);
		const double tileM = src->geometry().tileM;
		// One kilometre across the edge of the window's middle band: the window moves, and nearly every tile near the camera is the same
		// tile before and after. Those must not be uploaded again.
		const glm::dvec3 start(191.5 * tileM, 2600.0, 160.5 * tileM), end(193.5 * tileM, 2600.0, 160.5 * tileM);
		uint64_t uploadsAcross = 0;
		size_t residentAfter = 0;
		const auto shot = [&](int windowTiles, gpucheck::RenderOut& out, LandscapeTileKey& window, bool& moved) {
			LandscapeRuntime rt;
			LandscapeRuntimeConfig cfg;
			cfg.store.byteBudget = gpucheck::checkBudgetMB(80);
			cfg.renderWindowTiles = windowTiles;
			std::string err;
			if (!rt.begin(src, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return false; }
			rt.setWindowKeepsAtlas(be.refreshesCoarse());   // what the application does from the renderer's capabilities
			// First where the window does not have to move, and a frame from there so the backend holds that landscape's images ...
			Camera c0{ start, { 0.7, -0.3, 0.6 }, { start.x - 300.0, 0.0, start.z - 300.0 } };
			if (!settle(rt, c0.pos, c0.origin)) return false;
			gpucheck::RenderIn in0 = makeInput(c0, be.depthIsNdc(), rt);
			gpucheck::RenderOut warm;
			if (!be.render(in0, warm)) return false;
			const LandscapeTileKey before = rt.windowTile();
			// ... then a kilometre on, where it has: the picture that is compared is drawn right after the move.
			Camera c1{ end, { 0.7, -0.3, 0.6 }, { end.x - 300.0, 0.0, end.z - 300.0 } };
			if (!settle(rt, c1.pos, c1.origin)) return false;
			window = rt.windowTile();
			moved = window != before;
			gpucheck::RenderIn in1 = makeInput(c1, be.depthIsNdc(), rt);
			if (!be.render(in1, out)) return false;
			uploadsAcross = out.uploads - warm.uploads;       // tiles the backend copied into its atlas because of the step
			residentAfter = rt.store()->residentKeys().size();
			return true;
		};
		gpucheck::RenderOut whole, windowed;
		LandscapeTileKey w0, w1;
		bool moved0 = false, moved1 = false;
		if (!shot(0, whole, w0, moved0) || !shot(256, windowed, w1, moved1)) { std::printf("  render failed (render window)\n"); return 1; }
		size_t ground = 0, differ = 0;
		for (size_t i = 0; i < whole.depth.size(); ++i)
		{
			ground += whole.depth[i] < 1.0f ? 1 : 0;
			int worst = 0;
			for (size_t k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(whole.rgba[i * 4 + k]) - static_cast<int>(windowed.rgba[i * 4 + k])));
			differ += worst > 2 ? 1 : 0;
		}
		std::printf("  %-26s window corner (%d, %d) of a %d-tile world: %zu of %zu pixels more than 2/255 apart from the world drawn whole (ground %zu px)\n",
		            "render window", w1.x, w1.z, kTilesWide, differ, whole.depth.size(), ground);
		tally.check(!moved0 && w0 == LandscapeTileKey{ 0, 0 }, "with the window switched off the world is drawn whole");
		tally.check(moved1 && w1.x == 64, "the window moved with the camera, by a whole slot table");
		tally.check(ground > whole.depth.size() / 5, "the world fills part of the image (render window)");
		tally.check(differ * 1000 <= whole.depth.size(), "a window that has just moved draws the world as the whole world does");
		std::printf("  %-26s the move uploaded %llu tile(s) of the %zu near the camera%s\n", "", static_cast<unsigned long long>(uploadsAcross), residentAfter,
		            be.refreshesCoarse() ? "" : " (this backend has to begin the atlas again: every tile, once)");
		// Smooth: only the tiles the kilometre brought in are uploaded. An atlas that began again would upload every one of them.
		if (be.refreshesCoarse()) tally.check(uploadsAcross * 2 < residentAfter, "a window move uploads no tile that was already there (the near ground stays)");
		writePng((outDir / (std::string("landscape_") + be.name() + "_window.png")).string(), windowed);
	}
	std::printf("  %s\n", tally.failures == 0 ? "OK" : "FAILED");
	return tally.failures == 0 ? 0 : 1;
}

// ── --measure ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────
struct Series
{
	std::vector<double> v;
	void add(double x) { v.push_back(x); }
	double pct(double p) const
	{
		if (v.empty()) return 0.0;
		std::vector<double> s = v;
		std::sort(s.begin(), s.end());
		return s[std::min(s.size() - 1, static_cast<size_t>(p * static_cast<double>(s.size())))];
	}
	double mean() const { double a = 0; for (double x : v) a += x; return v.empty() ? 0.0 : a / static_cast<double>(v.size()); }
	void print(const char* what) const { std::printf("  %-34s p50 %7.3f ms   p95 %7.3f ms   max %7.3f ms   mean %7.3f ms\n", what, pct(0.5), pct(0.95), pct(1.0 - 1e-9), mean()); }
};

// One backend, a camera flying over a 12 km procedural world at 40 m/s, 1440p: the CPU side of the landscape (the runtime's update, the frame it builds,
// recording the draws) and the GPU's time for the landscape pass, per frame. Paced like a 60 fps game, so the store streams at the rate it would.
int runMeasure(gpucheck::Backend& be)
{
	std::printf("[%s, measured]\n", be.name());
	ProceduralLandscapeParams p = worldParams();
	p.tilesX = p.tilesZ = 24;
	auto src = std::make_shared<ProceduralLandscapeSource>(p);
	LandscapeRuntime rt;
	LandscapeRuntimeConfig cfg;
	std::string err;
	if (!rt.begin(src, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
	glm::dvec3 pos{ 2500.0, 1900.0, 2500.0 };
	const glm::dvec3 dir = glm::normalize(glm::dvec3(1.0, -0.08, 0.35));
	const glm::dvec3 step = glm::normalize(glm::dvec3(dir.x, 0.0, dir.z)) * 40.0 / 60.0;
	if (!settle(rt, pos, glm::dvec3(0.0))) { std::printf("  the store did not settle\n"); return 1; }
	Series update, provider, encode, gpu, patches, uploads;
	uint64_t lastUploads = 0;
	const int warm = 30, frames = 600;
	for (int f = 0; f < warm + frames; ++f)
	{
		const auto frameStart = std::chrono::steady_clock::now();
		const auto t0 = std::chrono::steady_clock::now();
		rt.updateAt(pos, glm::vec3(step * 60.0), 1.0, glm::dvec3(0.0));
		const double upMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		Camera c{ pos, dir, { 0.0, 0.0, 0.0 } };
		gpucheck::RenderIn in = makeInput(c, be.depthIsNdc(), rt);
		in.width = 2560;
		in.height = 1440;
		in.timing = true;
		gpucheck::RenderOut out;
		if (!be.render(in, out)) { std::printf("  render failed: %s\n", out.error.c_str()); return 1; }
		if (f >= warm)
		{
			update.add(upMs); provider.add(out.providerMs); encode.add(out.encodeMs); gpu.add(out.gpuMs);
			patches.add(static_cast<double>(out.patches)); uploads.add(static_cast<double>(out.uploads - lastUploads));
		}
		lastUploads = out.uploads;
		pos += step;
		const auto spent = std::chrono::steady_clock::now() - frameStart;
		if (spent < std::chrono::microseconds(16667)) std::this_thread::sleep_for(std::chrono::microseconds(16667) - std::chrono::duration_cast<std::chrono::microseconds>(spent));
	}
	std::printf("  %d frames at 2560 x 1440, %.0f m flown, %zu tiles resident, %.0f patches a frame (max %.0f), %.2f tile uploads a frame\n", frames, 40.0 * frames / 60.0,
	            rt.store()->residentKeys().size(), patches.mean(), patches.pct(1.0 - 1e-9), uploads.mean());
	update.print("runtime update (CPU)");
	provider.print("build the frame (CPU)");
	encode.print("record the draws (CPU)");
	Series cpu;
	for (size_t i = 0; i < update.v.size(); ++i) cpu.add(update.v[i] + provider.v[i] + encode.v[i]);
	cpu.print("landscape CPU, the three together");
	gpu.print(std::string(be.name()) == "Metal" ? "landscape GPU pass (Metal GPU time)" : "landscape pass wall time (GL, glFinish)");
	return 0;
}

// The CPU side of foliage and water: the runtime streaming them and the proxies that make them entities, on the main thread, per frame.
int runMeasureScene()
{
	std::printf("[foliage and water, CPU]\n");
	ProceduralLandscapeParams p;
	p.tilesX = p.tilesZ = 8;
	p.seaLevelM = 1500.0f;
	auto src = std::make_shared<ProceduralLandscapeSource>(p);
	LandscapeRuntime rt;
	LandscapeRuntimeConfig cfg;
	std::string err;
	if (!rt.begin(src, cfg, &err)) { std::printf("  runtime: %s\n", err.c_str()); return 1; }
	FoliageLayer grass;
	grass.meshAssetId = HE::UUID{ 1, 0 };
	grass.density = 0.05f;
	grass.drawDistance = 120.0f;
	FoliageLayer trees = grass;
	trees.density = 0.002f;
	trees.drawDistance = 1000.0f;
	trees.seed = 9;
	rt.setFoliageLayers({ grass, trees });
	HorizonWorld world;
	ContentManager content{ "." };
	LandscapeWorldProxies proxies;
	glm::dvec3 pos{ 1800.0, 1700.0, 1800.0 };
	const glm::dvec3 step = glm::normalize(glm::dvec3(1.0, 0.0, 0.35)) * 20.0 / 60.0;
	const auto t0 = std::chrono::steady_clock::now();
	for (;;)
	{
		rt.updateAt(pos, glm::vec3(0.0f), 5.0, glm::dvec3(0.0));
		std::vector<LandscapeFoliageDraw> d;
		rt.foliageDraws(d);
		if (!d.empty() && rt.waterRegion() && !rt.water().stats().building) break;
		if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(120)) { std::printf("  no foliage or water in 120 s\n"); return 1; }
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	Series update, sync;
	for (int f = 0; f < 600; ++f)
	{
		const auto frameStart = std::chrono::steady_clock::now();
		const auto a = std::chrono::steady_clock::now();
		rt.updateAt(pos, glm::vec3(step * 60.0), 1.0, glm::dvec3(0.0));
		const auto b = std::chrono::steady_clock::now();
		proxies.sync(world, rt, content, nullptr);
		const auto c = std::chrono::steady_clock::now();
		if (f >= 30) { update.add(std::chrono::duration<double, std::milli>(b - a).count()); sync.add(std::chrono::duration<double, std::milli>(c - b).count()); }
		pos += step;
		const auto spent = std::chrono::steady_clock::now() - frameStart;
		if (spent < std::chrono::microseconds(16667)) std::this_thread::sleep_for(std::chrono::microseconds(16667) - std::chrono::duration_cast<std::chrono::microseconds>(spent));
	}
	std::printf("  600 frames, 20 m/s, %zu foliage entities, %zu water entities, %zu entities made over the run, %llu plants held\n", proxies.stats().foliageEntities, proxies.stats().waterEntities,
	            proxies.stats().created, static_cast<unsigned long long>(rt.foliage().stats().instances));
	update.print("runtime update with foliage + water");
	sync.print("LandscapeWorldProxies::sync");
	return 0;
}
} // namespace

namespace gpucheck
{
void writePngFile(const std::string& path, int width, int height, const uint8_t* rgba) { stbi_write_png(path.c_str(), width, height, 4, rgba, width * 4); }
} // namespace gpucheck

int main(int argc, char** argv)
{
#if defined(_WIN32) && defined(HE_CHECK_D3D12)
	// The offscreen D3D12 check below and the engine's D3D12Renderer each create their own
	// ID3D12Device; with the debug layer on, a second device in this process crashes later,
	// asynchronously, inside the driver's layered-device loader (D3D12CoreCreateLayeredDevice).
	// Both read this to skip the debug layer instead — see D3D12Renderer::Initialize.
	SetEnvironmentVariableA("HE_GPU_D3D12_MULTI_DEVICE", "1");
#endif
	std::filesystem::path outDir = ".";
	std::string only;
	bool measure = false;    // --measure: only time the landscape (CPU and GPU) instead of checking pictures
	std::string writePack;   // --write-pack <file>: write the painted world as a pack and stop
	bool timing = false;    // --timing: frame times through the real renderer, tile landscape (fixed blend / material) against a TerrainComponent's
	std::string arrayRoot;   // --arrays <EngineContent root>: also draw the ground from the Forest albedo array found there
	for (int i = 1; i < argc; ++i)
	{
		if (!std::strcmp(argv[i], "--out") && i + 1 < argc) outDir = argv[++i];
		else if (!std::strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
		else if (!std::strcmp(argv[i], "--arrays") && i + 1 < argc) arrayRoot = argv[++i];
		else if (!std::strcmp(argv[i], "--measure")) measure = true;
		else if (!std::strcmp(argv[i], "--hcells") && i + 1 < argc) g_hCells = std::atoi(argv[++i]);
		else if (!std::strcmp(argv[i], "--timing")) timing = true;
		else if (!std::strcmp(argv[i], "--write-pack") && i + 1 < argc) writePack = argv[++i];
	}
	std::filesystem::create_directories(outDir);

	// the ramp world, once, as a pack
	const std::string pack = (std::filesystem::temp_directory_path() / ("he_landscape_gpu_check_" + std::to_string(std::random_device{}()) + ".bin")).string();
	{
		RampSource src;
		LandscapePackWriter w;
		if (!w.begin(pack, src.geometry(), kTiles, kTiles, landscapeFirstCoarseLevel(src.geometry()), kMin, kScale)) { std::printf("pack: begin failed\n"); return 2; }
		for (int z = 0; z < kTiles; ++z)
			for (int x = 0; x < kTiles; ++x)
			{
				LandscapeTile t;
				if (!src.load({ x, z }, -1, t) || !w.add({ x, z }, encodeLandscapeTile(t))) { std::printf("pack: tile (%d, %d) failed\n", x, z); return 2; }
			}
		if (!w.finish()) { std::printf("pack: finish failed\n"); return 2; }
	}

	if (timing)
	{
		int trc = 0;
		for (const auto path : { HE::RenderPath::Forward, HE::RenderPath::Deferred })
		{
#ifdef HE_CHECK_METAL
			if (only.empty() || only == "metal") trc = std::max(trc, gpucheck::runMaterialTiming(HE::RendererBackend::Metal, path, pack, arrayRoot));
#endif
#ifdef HE_CHECK_VULKAN
			if (only == "vulkan") trc = std::max(trc, gpucheck::runMaterialTiming(HE::RendererBackend::Vulkan, path, pack, arrayRoot));
#endif
		}
		std::error_code ec;
		std::filesystem::remove(pack, ec);
		return trc;
	}
	if (measure)
	{
		int mrc = 0;
		const auto go = [&](std::unique_ptr<gpucheck::Backend> be) {
			std::string err;
			if (!be->init(err)) { std::printf("[%s] cannot start here: %s\n", be->name(), err.c_str()); mrc = std::max(mrc, 3); return; }
			mrc = std::max(mrc, runMeasure(*be));
		};
		if (only.empty() || only == "gl") go(gpucheck::makeGlBackend());
#ifdef HE_CHECK_METAL
		if (only.empty() || only == "metal") go(gpucheck::makeMetalBackend());
#endif
#ifdef HE_CHECK_VULKAN
		if (only.empty() || only == "vulkan") go(gpucheck::makeVulkanBackend());
#endif
		if (only.empty() || only == "scene") mrc = std::max(mrc, runMeasureScene());
		std::filesystem::remove(pack);
		return mrc;
	}
	// The painted, non-square world of the material check.
	std::string paintedPack = pack + ".painted";
	{
		PaintedSource src;
		LandscapePackWriter w;
		bool ok = w.begin(paintedPack, src.geometry(), src.tilesX(), src.tilesZ(), landscapeFirstCoarseLevel(src.geometry()), kMin, kScale);
		for (int z = 0; ok && z < src.tilesZ(); ++z)
			for (int x = 0; ok && x < src.tilesX(); ++x)
			{
				LandscapeTile t;
				ok = src.load({ x, z }, -1, t) && w.add({ x, z }, encodeLandscapeTile(t));
			}
		if (!ok || !w.finish()) { std::printf("painted pack: not written, the painted squares are not checked\n"); paintedPack.clear(); }
	}
	// --write-pack <file>: keep the painted world as a pack and stop (for a run of the real editor or game: HE_DUMP_TILEWORLD=<file>).
	if (!writePack.empty())
	{
		std::error_code ec;
		std::filesystem::remove(pack, ec);
		if (paintedPack.empty()) return 2;
		std::filesystem::rename(paintedPack, writePack, ec);
		if (ec) { std::filesystem::copy_file(paintedPack, writePack, std::filesystem::copy_options::overwrite_existing, ec); std::filesystem::remove(paintedPack); }
		std::printf("%s the painted %d x %d tile world as %s\n", ec ? "could not write" : "wrote", gpucheck::kPaintTilesX, gpucheck::kPaintTilesZ, writePack.c_str());
		return ec ? 2 : 0;
	}
	// A copy of the pack that carries a far image in a colour no layer has: what the engine pass "far image" draws.
	std::string markerPack = pack + ".far";
	{
		RampSource src;
		LandscapeFarBakeOptions o;
		o.budgetBytes = 4ull << 20;   // one colour needs no resolution
		o.painter = [](const LandscapeTileSource&, const LandscapeFarLayout& l, int, int, std::vector<uint8_t>& rgba) {
			rgba.resize(static_cast<size_t>(l.regionSide()) * static_cast<size_t>(l.regionSide()) * 4);
			for (size_t i = 0; i < rgba.size(); i += 4) { rgba[i] = 255; rgba[i + 1] = 0; rgba[i + 2] = 255; rgba[i + 3] = 255; }
			return true;
		};
		LandscapeFarTable table;
		LandscapeFarBakeStats st;
		bakeLandscapeFar(src, {}, o, nullptr, table, st);
		std::error_code ec;
		std::filesystem::copy_file(pack, markerPack, std::filesystem::copy_options::overwrite_existing, ec);
		std::string err;
		if (ec || !landscapePackSetTails(markerPack, nullptr, &table, &err)) { std::printf("far image pack: %s (the engine's far image pass is left out)\n", err.c_str()); markerPack.clear(); }
	}
	int rc = 0, ran = 0;
	const auto start = [&](std::unique_ptr<gpucheck::Backend> be) {
		std::string err;
		if (!be->init(err)) { std::printf("[%s] cannot start here: %s\n", be->name(), err.c_str()); rc = std::max(rc, 3); return; }
		++ran;
		rc = std::max(rc, runBackend(*be, pack, outDir));
	};
	// Each backend in turn, and its offscreen check gone before the real renderer starts: the engine's window owns SDL (it quits it).
	const auto engine = [&](HE::RendererBackend backend, const char* name) {
		for (auto path : { HE::RenderPath::Forward, HE::RenderPath::Deferred })
		{
			++ran;
			rc = std::max(rc, gpucheck::runEngineCheck(backend, path, pack,
			                                           (outDir / (std::string("landscape_") + name + "_engine_" + (path == HE::RenderPath::Deferred ? "deferred" : "forward") + ".png")).string()));
		}
		if (!arrayRoot.empty())
		{
			++ran;
			rc = std::max(rc, gpucheck::runEngineCheck(backend, HE::RenderPath::Forward, pack, (outDir / (std::string("landscape_") + name + "_engine_worlduv.png")).string(), arrayRoot));
		}
		for (auto path : { HE::RenderPath::Forward, HE::RenderPath::Deferred })
		{
			++ran;
			rc = std::max(rc, gpucheck::runMaterialCheck(backend, path, pack,
			                                             (outDir / (std::string("landscape_") + name + "_engine_material" + (path == HE::RenderPath::Deferred ? "_deferred" : "") + ".png")).string(), arrayRoot, paintedPack));
		}
		// The same world with a far image of the marker colour in its pack, through the real renderer.
		if (!markerPack.empty())
		{
			++ran;
			rc = std::max(rc, gpucheck::runEngineCheck(backend, HE::RenderPath::Forward, markerPack, (outDir / (std::string("landscape_") + name + "_engine_far.png")).string(), {}, true));
		}
	};
	if (only.empty() || only == "gl")
	{
		start(gpucheck::makeGlBackend());
		engine(HE::RendererBackend::OpenGL, "OpenGL");
		++ran;
		rc = std::max(rc, gpucheck::runReflectionCheck(pack, (outDir / "landscape_OpenGL_engine_reflection.png").string()));
	}
#ifdef HE_CHECK_METAL
	if (only.empty() || only == "metal")
	{
		start(gpucheck::makeMetalBackend());
		engine(HE::RendererBackend::Metal, "Metal");
	}
#endif
#ifdef HE_CHECK_D3D11
	if (only.empty() || only == "d3d11")
	{
		start(gpucheck::makeD3D11Backend());
		engine(HE::RendererBackend::D3D11, "D3D11");
	}
#endif
#ifdef HE_CHECK_D3D12
	if (only.empty() || only == "d3d12")
	{
		start(gpucheck::makeD3D12Backend());
		engine(HE::RendererBackend::D3D12, "D3D12");
	}
#endif
#ifdef HE_CHECK_VULKAN
	if (only.empty() || only == "vulkan")
	{
		start(gpucheck::makeVulkanBackend());
		engine(HE::RendererBackend::Vulkan, "Vulkan");
	}
#endif
	// One backend against another on the same frames: the same shader maths in two languages must give the same picture. A plane morphs to itself, so the
	// hills are the only place a wrong morph or a wrong lookup in ONE of the ports shows; a fraction above 0.1 % of the pixels (more than 2/255
	// apart) is a difference between the ports, not rounding. (Crack-free seams and popping are not judged here: Plan section 4, on NN-WS03.)
	// OpenGL is the reference of everything it is run beside; D3D12 is also held against D3D11, the two share one HLSL source and the pair should be near-identical.
	const std::pair<const char*, const char*> pairs[] = { { "OpenGL", "Metal" }, { "OpenGL", "D3D11" }, { "OpenGL", "D3D12" }, { "OpenGL", "Vulkan" }, { "D3D11", "D3D12" } };
	for (const auto& [refName, otherName] : pairs)
		for (const char* scene : { "ramp", "hills", "worlduv" })
		{
			auto& m = drawn(scene);
			if (m.count(refName) == 0 || m.count(otherName) == 0) continue;
			const gpucheck::RenderOut& a = m[refName];
			const gpucheck::RenderOut& b = m[otherName];
			if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) { std::printf("[%s vs %s] %s: sizes differ\n", refName, otherName, scene); rc = std::max(rc, 1); continue; }
			size_t differing = 0, far = 0;
			for (size_t i = 0; i + 3 < a.rgba.size(); i += 4)
			{
				int worst = 0;
				for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(static_cast<int>(a.rgba[i + static_cast<size_t>(k)]) - static_cast<int>(b.rgba[i + static_cast<size_t>(k)])));
				differing += worst > 2 ? 1 : 0;
				far += worst > 16 ? 1 : 0;
			}
			const size_t pixels = a.rgba.size() / 4;
			const bool ok = differing * 1000 <= pixels;
			std::printf("[%s vs %s] %-6s %zu of %zu pixels more than 2/255 apart (%zu more than 16/255)  %s\n", refName, otherName, scene, differing, pixels, far, ok ? "OK" : "FAILED");
			if (!ok) rc = std::max(rc, 1);
		}
	std::filesystem::remove(pack);
	if (!markerPack.empty()) std::filesystem::remove(markerPack);
	if (!paintedPack.empty()) std::filesystem::remove(paintedPack);
	if (ran == 0) { std::printf("no backend ran\n"); return 3; }
	return rc;
}
