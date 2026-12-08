#include "StreamingDebugView.h"
#include "NotificationStore.h"   // what a split or merge said is a notification
#include "EditorApplication.h"   // AppContext, ProjectManager, EditorCamera
#include "EditorUndo.h"
#include "CollabController.h"    // no split or merge inside a session
#include "CellProxyBake.h"       // the Bake Cell Proxies button
#include "ViewportPanel.h"       // the Streaming Cells show flag
#include <HorizonScene/CellRuntime.h>
#include <HorizonScene/CellSplit.h>
#include <HorizonScene/CellStreamer.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeRuntime.h>   // the tile landscape's store and atlas
#include <HorizonScene/LandscapeCellHlod.h>  // its baked HLOD table
#include <HorizonScene/SceneSerializer.h>
#include <JobSystem/JobSystem.h>
#include <ContentManager/ContentManager.h>
#include <DebugDraw/DebugDraw.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include "EditorWidgets.h"   // rows look themselves up under the profiler's "Profiler" help scope
#endif

namespace StreamingDebugView
{

// ── The manifest, parsed once per change ─────────────────────────────────────
// Asked every frame by the overlay and the tab; the text only changes when a
// scene is opened, split or merged. One cache is enough: there is one world in
// the editor at a time.
const HE::CellManifest* manifestOf(const HorizonWorld& world)
{
	static std::string      s_text;
	static HE::CellManifest s_manifest;
	static bool             s_ok = false;
	const std::string& text = world.cellManifestJson();
	if (text != s_text)
	{
		s_text = text;
		s_ok   = !text.empty() && HE::CellManifest::parse(text, s_manifest) && !s_manifest.empty();
		// The preview anchors are absolute positions in the scene they were set in; another
		// scene (or the same one split or merged) would draw them somewhere that means nothing.
		previewPins().clear();
	}
	return s_ok ? &s_manifest : nullptr;
}

std::vector<HE::CellAnchor>& previewPins()
{
	static std::vector<HE::CellAnchor> s_pins;
	return s_pins;
}

namespace
{
// The camera first, then the pins; `eyeAbs` is already in absolute positions.
std::vector<HE::CellAnchor> anchorsAround(const glm::dvec3& eyeAbs,
                                          const std::vector<HE::CellAnchor>& pins)
{
	std::vector<HE::CellAnchor> anchors;
	anchors.reserve(1 + pins.size());
	HE::CellAnchor cam;
	cam.position = eyeAbs;
	anchors.push_back(cam);
	anchors.insert(anchors.end(), pins.begin(), pins.end());
	return anchors;
}
} // namespace

// ── The cells in the Scene window ────────────────────────────────────────────
void appendCellLines(const HorizonWorld& world, const glm::vec3& eye, DebugDrawBuffer& out)
{
	appendCellLines(world, eye, {}, out);
}

void appendCellLines(const HorizonWorld& world, const glm::vec3& eye,
                     const std::vector<HE::CellAnchor>& pins, DebugDrawBuffer& out)
{
	const HE::CellManifest* m = manifestOf(world);
	if (!m) return;
	// The manifest is in absolute positions, the world relative to its origin
	// (zero in the editor, but the rule costs nothing).
	const glm::dvec3 origin  = world.origin();
	const glm::dvec3 eyeAbs  = glm::dvec3(eye) + origin;
	const double     size    = m->cellSize;
	// Far enough to see a ring of dropped cells around the kept ones, and never
	// so far that a fine grid draws tens of thousands of squares.
	const double range = std::max(static_cast<double>(m->unloadRadius) * 1.5, size * 2.0);
	// The camera is an anchor like the pins: the nearest of them decides a cell's colour.
	// A viewpoint has no velocity, so the lookahead does not enter.
	const std::vector<HE::CellAnchor> anchors = anchorsAround(eyeAbs, pins);
	const std::vector<HE::CellManifest::View> cells = m->around(anchors, range);

	const glm::vec3 kLoad(0.25f, 0.85f, 0.35f);   // the game builds it from here
	const glm::vec3 kKeep(0.95f, 0.70f, 0.20f);   // kept once built, not loaded
	const glm::vec3 kOut (0.45f, 0.45f, 0.50f);   // dropped
	// Just above the ground plane, so the squares do not z-fight with the grid.
	const float y = static_cast<float>(0.05 - origin.y);
	// Inset a little, so two neighbours of different colour both stay visible.
	const double inset = size * 0.01;
	constexpr size_t kMaxSquares = 2048;
	size_t drawn = 0;
	for (const HE::CellManifest::View& c : cells)
	{
		if (++drawn > kMaxSquares) break;
		const glm::vec3 col = c.reach == HE::CellManifest::View::Reach::Load ? kLoad
		                    : c.reach == HE::CellManifest::View::Reach::Keep ? kKeep : kOut;
		const float x0 = static_cast<float>(c.x * size + inset - origin.x);
		const float z0 = static_cast<float>(c.z * size + inset - origin.z);
		const float x1 = static_cast<float>((c.x + 1) * size - inset - origin.x);
		const float z1 = static_cast<float>((c.z + 1) * size - inset - origin.z);
		out.line({ x0, y, z0 }, { x1, y, z0 }, col);
		out.line({ x1, y, z0 }, { x1, y, z1 }, col);
		out.line({ x1, y, z1 }, { x0, y, z1 }, col);
		out.line({ x0, y, z1 }, { x0, y, z0 }, col);
	}

	// The two radii around each anchor's ground point: the camera's, and a pin's
	// stretched by its radiusScale.
	const auto ring = [&](float cx, float cz, float radius, const glm::vec3& col)
	{
		constexpr int kSegments = 96;
		constexpr float kTwoPi = 6.2831853f;
		for (int i = 0; i < kSegments; ++i)
		{
			const float a0 = kTwoPi * static_cast<float>(i) / kSegments;
			const float a1 = kTwoPi * static_cast<float>(i + 1) / kSegments;
			out.line({ cx + radius * std::cos(a0), y, cz + radius * std::sin(a0) },
			         { cx + radius * std::cos(a1), y, cz + radius * std::sin(a1) }, col);
		}
	};
	for (const HE::CellAnchor& a : anchors)
	{
		const float scale = a.radiusScale > 0.0f ? a.radiusScale : 1.0f;
		const float cx = static_cast<float>(a.position.x - origin.x);
		const float cz = static_cast<float>(a.position.z - origin.z);
		ring(cx, cz, m->loadRadius * scale, kLoad);
		if (m->unloadRadius > m->loadRadius) ring(cx, cz, m->unloadRadius * scale, kKeep);
	}
}

// ── The tile landscape's tiles, watched from the editor (Thema 348) ──────────
namespace
{
using TileSet = std::unordered_set<HE::LandscapeTileKey, HE::LandscapeTileKeyHash>;

// The store forgets a tile the moment it drops it, so the editor keeps the resident set of the last update it saw and diffs
// it against the new one: what left is shown as dropped for kDroppedSeconds. A tile that is loading again right away (an edit
// invalidated it) did not leave. Diffed once per store update, whoever asks first (the tab or the overlay); while neither is
// drawn nothing is watched, so a drop in that time is not shown.
struct TileWatch
{
	const HE::LandscapeStore* store = nullptr;   // compared, never read: a new runtime starts the watch over
	uint64_t updates = 0;
	TileSet  resident;
	std::unordered_map<HE::LandscapeTileKey, double, HE::LandscapeTileKeyHash> dropped;   // key -> when, steady seconds
};
constexpr double kDroppedSeconds = 2.0;

double steadySeconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

const TileWatch& watchTiles(const HE::LandscapeStore& store)
{
	static TileWatch w;
	const double now = steadySeconds();
	if (w.store != &store) w = TileWatch{ &store };
	else if (w.updates != store.stats().updates)
	{
		TileSet resident;
		for (const HE::LandscapeTileKey& k : store.residentKeys()) resident.insert(k);
		for (const HE::LandscapeTileKey& k : w.resident)
			if (!resident.count(k) && !store.isLoading(k)) w.dropped[k] = now;
		w.resident = std::move(resident);
	}
	if (w.resident.empty() && w.updates == 0)
		for (const HE::LandscapeTileKey& k : store.residentKeys()) w.resident.insert(k);
	w.updates = store.stats().updates;
	for (auto it = w.dropped.begin(); it != w.dropped.end();)
		it = now - it->second > kDroppedSeconds || store.isResident(it->first) ? w.dropped.erase(it) : std::next(it);
	return w;
}

enum class TileState { Outside, Kept, Loading, Resident, Dropped };

TileState tileStateOf(const HE::LandscapeStore& store, const TileWatch& w, HE::LandscapeTileKey key)
{
	if (store.isResident(key)) return TileState::Resident;
	if (store.isLoading(key)) return TileState::Loading;
	if (w.dropped.count(key)) return TileState::Dropped;
	if (store.inKeptRing(key)) return TileState::Kept;
	return TileState::Outside;
}
} // namespace

void appendLandscapeTileLines(const HorizonWorld& world, const glm::vec3& eye, DebugDrawBuffer& out)
{
	const HE::LandscapeRuntime* rt = world.landscapeRuntime();
	if (!rt || !rt->active() || !rt->store()) return;
	const HE::LandscapeStore& store = *rt->store();
	const TileWatch& w = watchTiles(store);
	const HE::LandscapeTileSource& src = store.source();
	const HE::LandscapeGeometry& g = src.geometry();
	const double tileM = g.tileM;
	const glm::dvec3 origin = world.origin();
	const glm::dvec3 eyeAbs = glm::dvec3(eye) + origin;
	const HE::LandscapeStoreConfig& cfg = store.config();
	const double loadR = cfg.loadRadius, keepR = cfg.loadRadius * std::max(1.0f, cfg.keepFactor);
	// A tile past the kept ring, so what leaves it shows; never more than 24 tiles out, so a small tile size does not draw
	// thousands of squares.
	const double range = std::min(keepR + tileM, tileM * 24.0);
	const int x0 = std::max(0, static_cast<int>(std::floor((eyeAbs.x - range) / tileM)));
	const int z0 = std::max(0, static_cast<int>(std::floor((eyeAbs.z - range) / tileM)));
	const int x1 = std::min(src.tilesX() - 1, static_cast<int>(std::floor((eyeAbs.x + range) / tileM)));
	const int z1 = std::min(src.tilesZ() - 1, static_cast<int>(std::floor((eyeAbs.z + range) / tileM)));
	if (x0 > x1 || z0 > z1) return;

	// The squares lie on the ground: each corner takes its height from a resident tile's coarsest level (a corner is shared by
	// up to four tiles, which agree there). A tile nobody holds takes what its neighbours know, else the mean of what is known.
	float hMin = 0.0f, hScale = 3000.0f;   // LandscapeRuntimeConfig's own fallback when the source does not say
	src.heightRange(hMin, hScale);
	std::unordered_map<HE::LandscapeTileKey, float, HE::LandscapeTileKeyHash> corner;   // key = the corner's grid point
	double sum = 0.0;
	size_t known = 0;
	for (int z = z0; z <= z1; ++z)
		for (int x = x0; x <= x1; ++x)
		{
			const HE::LandscapeStore::TilePtr t = store.tile({ x, z });
			if (!t || t->heights.empty() || t->heights.back().empty()) continue;
			const std::vector<uint16_t>& h = t->heights.back();
			const int d = g.heightDim(static_cast<int>(t->heights.size()) - 1);
			if (h.size() < static_cast<size_t>(d) * d) continue;
			const auto put = [&](int cx, int cz, uint16_t v)
			{
				const float m = hMin + static_cast<float>(v) * hScale / 65535.0f;
				if (corner.emplace(HE::LandscapeTileKey{ cx, cz }, m).second) { sum += m; ++known; }
			};
			put(x, z, h[0]);
			put(x + 1, z, h[static_cast<size_t>(d - 1)]);
			put(x, z + 1, h[static_cast<size_t>(d - 1) * d]);
			put(x + 1, z + 1, h[static_cast<size_t>(d) * d - 1]);
		}
	const float fallback = known ? static_cast<float>(sum / known) : 0.0f;
	const auto heightAt = [&](int cx, int cz)
	{
		const auto it = corner.find({ cx, cz });
		return it != corner.end() ? it->second : fallback;
	};

	const glm::vec3 kResident(0.25f, 0.85f, 0.35f);
	const glm::vec3 kLoading (0.95f, 0.80f, 0.25f);
	const glm::vec3 kKept    (0.30f, 0.50f, 0.95f);
	const glm::vec3 kDropped (0.95f, 0.25f, 0.20f);
	const glm::vec3 kOutside (0.45f, 0.45f, 0.50f);
	// Lifted off the ground, so the lines do not vanish into it between two corners; inset, so neighbours of different colour
	// both stay visible.
	constexpr double kLift = 2.0;
	const double inset = tileM * 0.01;
	for (int z = z0; z <= z1; ++z)
		for (int x = x0; x <= x1; ++x)
		{
			const glm::dvec2 centre((x + 0.5) * tileM, (z + 0.5) * tileM);
			if (glm::length(centre - glm::dvec2(eyeAbs.x, eyeAbs.z)) > range) continue;
			const TileState s = tileStateOf(store, w, { x, z });
			const glm::vec3 col = s == TileState::Resident ? kResident : s == TileState::Loading ? kLoading
			                    : s == TileState::Kept ? kKept : s == TileState::Dropped ? kDropped : kOutside;
			const auto at = [&](int cx, int cz, double px, double pz)
			{
				return glm::vec3(static_cast<float>(px - origin.x), static_cast<float>(heightAt(cx, cz) + kLift - origin.y),
				                 static_cast<float>(pz - origin.z));
			};
			const glm::vec3 a = at(x, z, x * tileM + inset, z * tileM + inset);
			const glm::vec3 b = at(x + 1, z, (x + 1) * tileM - inset, z * tileM + inset);
			const glm::vec3 c = at(x + 1, z + 1, (x + 1) * tileM - inset, (z + 1) * tileM - inset);
			const glm::vec3 e = at(x, z + 1, x * tileM + inset, (z + 1) * tileM - inset);
			out.line(a, b, col);
			out.line(b, c, col);
			out.line(c, e, col);
			out.line(e, a, col);
		}

	// The load and keep radius around the camera's ground point. A world that keeps every tile has neither.
	if (cfg.keepAll) return;
	const float gy = static_cast<float>(fallback + kLift - origin.y);
	const float cx = static_cast<float>(eyeAbs.x - origin.x), cz = static_cast<float>(eyeAbs.z - origin.z);
	const auto ring = [&](double radius, const glm::vec3& col)
	{
		constexpr int kSegments = 96;
		constexpr double kTwoPi = 6.283185307179586;
		for (int i = 0; i < kSegments; ++i)
		{
			const double a0 = kTwoPi * i / kSegments, a1 = kTwoPi * (i + 1) / kSegments;
			out.line({ cx + static_cast<float>(radius * std::cos(a0)), gy, cz + static_cast<float>(radius * std::sin(a0)) },
			         { cx + static_cast<float>(radius * std::cos(a1)), gy, cz + static_cast<float>(radius * std::sin(a1)) }, col);
		}
	};
	// Paler than the squares, so a ring is never read as a tile.
	ring(loadR, glm::vec3(0.70f, 1.00f, 0.75f));
	if (keepR > loadR) ring(keepR, glm::vec3(0.70f, 0.80f, 1.00f));
}

// ── Split and merge, on the open scene ───────────────────────────────────────
// Both change the world in place, behind one undo entry, and leave the scene
// unsaved: the base reaches the disk with the next Save, and until then the
// saved file still holds the whole scene and names no cells. Only the cell
// files are written right away — the base's manifest points at them.
namespace
{
// The folder cell paths are relative to: the project's, the one above Content
// (how the game's reader resolves them, GameApplication::updateCellStreaming).
// Both replace the whole world, which a collaboration session does not
// replicate (it carries edits, not a rebuilt scene): the peers would keep the
// old one. Not offered in a session, like opening another scene.
bool inCollabSession(const AppContext& ctx)
{
	return ctx.collab && ctx.collab->inSession();
}

std::filesystem::path projectRootOf(AppContext& ctx)
{
	if (!ctx.contentManager || ctx.contentManager->contentRoot().empty()) return {};
	return std::filesystem::path(ctx.contentManager->contentRoot()).parent_path();
}

bool readFileBytes(const std::filesystem::path& file, std::vector<uint8_t>& out)
{
	std::ifstream in(file, std::ios::binary);
	if (!in) return false;
	out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	return !out.empty();
}
} // namespace

bool splitOpenScene(AppContext& ctx, const HE::CellSplitOptions& base, std::string& message)
{
	if (!ctx.world || ctx.isPlaying) { message = "Stop playing first."; return false; }
	if (inCollabSession(ctx)) { message = "Not inside a collaboration session: leave it first."; return false; }
	if (ctx.currentScenePath.empty()) { message = "Save the scene first: the cells go next to it."; return false; }
	const std::filesystem::path root = projectRootOf(ctx);
	if (root.empty()) { message = "No project is open."; return false; }

	const std::filesystem::path scene(ctx.currentScenePath);
	const std::filesystem::path cellsDir = scene.parent_path() / (scene.stem().string() + ".cells");
	std::error_code ec;
	const std::filesystem::path rel = std::filesystem::relative(cellsDir, root, ec);
	if (ec || rel.empty() || rel.begin()->string() == "..")
	{
		message = "The scene is not inside the project folder.";
		return false;
	}
	HE::CellSplitOptions o = base;
	o.dir = rel.generic_string();

	// Pushed onto the history only once the split happened (see merge below).
	std::vector<uint8_t> before;
	SceneSerializer().saveToMemory(*ctx.world, before);
	std::filesystem::create_directories(cellsDir, ec);
	std::vector<std::string> written;
	const HE::CellSplitResult r = HE::splitWorldIntoCells(*ctx.world, o,
		[&](const std::string& path, const std::string& text)
		{
			std::ofstream out(root / path, std::ios::binary | std::ios::trunc);
			out << text;
			if (!out) return false;
			written.push_back(std::filesystem::path(path).filename().string());
			return true;
		});
	if (!r.error.empty())
	{
		message = "Not split: " + r.error + ".";
		return false;
	}
	if (ctx.undoSys) ctx.undoSys->pushSnapshot(std::move(before), "Split into Streaming Cells");
	// Cells of an earlier split with another grid would otherwise stay on disk
	// beside the new ones. Only files named the way a split names them go.
	static const std::regex kCellFile(R"(cell_-?\d+_-?\d+\.hescene)");
	for (const auto& entry : std::filesystem::directory_iterator(cellsDir, ec))
	{
		const std::string name = entry.path().filename().string();
		if (std::regex_match(name, kCellFile)
		    && std::find(written.begin(), written.end(), name) == written.end())
			std::filesystem::remove(entry.path(), ec);
	}
	ctx.selection.clear();
	char buf[256];
	std::snprintf(buf, sizeof(buf), "Split into %zu cells, %zu entities moved to %s. Save the scene to keep it.",
	              r.cells.size(), r.moved, o.dir.c_str());
	message = buf;
	return true;
}

bool mergeOpenScene(AppContext& ctx, std::string& message)
{
	if (!ctx.world || ctx.isPlaying) { message = "Stop playing first."; return false; }
	if (inCollabSession(ctx)) { message = "Not inside a collaboration session: leave it first."; return false; }
	const std::filesystem::path root = projectRootOf(ctx);
	if (root.empty()) { message = "No project is open."; return false; }
	// The undo entry is taken only once every cell has been read: a merge that
	// cannot happen must not leave an empty step in the history.
	std::vector<uint8_t> before;
	SceneSerializer().saveToMemory(*ctx.world, before);
	std::string error;
	size_t merged = 0;
	const bool ok = HE::mergeCellsIntoWorld(*ctx.world,
		[&root](const std::string& path, std::vector<uint8_t>& out) { return readFileBytes(root / path, out); },
		&error, &merged);
	if (!ok)
	{
		message = "Not merged: " + error + ".";
		return false;
	}
	if (ctx.undoSys) ctx.undoSys->pushSnapshot(std::move(before), "Merge Streaming Cells");
	ctx.selection.clear();
	message = "Merged " + std::to_string(merged) + " entities back into the scene. The cell files stay "
	          "on disk until the next split; save the scene to keep it whole.";
	return true;
}

#ifdef HE_IMGUI_ENABLED
namespace
{
// Per-second rates from two stats snapshots half a second apart: a rate read
// off one frame is noise, and the tab is for reading, not for plotting.
struct PoolRates
{
	double jobsPerSec[HE::kJobPriorityCount] = {};
	double poolShare[HE::kJobPriorityCount]  = {};   // busy time / (wall time × workers)
	double waitAvgMs[HE::kJobPriorityCount]  = {};   // queue wait per job that ran in the window
	double waitMaxMs[HE::kJobPriorityCount]  = {};   // longest single wait in the window
};

const PoolRates& poolRates(const HE::ThreadPoolStats& now)
{
	using Clock = std::chrono::steady_clock;
	static PoolRates           s_rates;
	static HE::ThreadPoolStats s_prev;
	static Clock::time_point   s_prevAt;
	static bool                s_have = false;
	const Clock::time_point t = Clock::now();
	if (!s_have)
	{
		s_prev = now; s_prevAt = t; s_have = true;
		return s_rates;
	}
	const double dt = std::chrono::duration<double>(t - s_prevAt).count();
	if (dt < 0.5) return s_rates;
	const double workers = static_cast<double>(std::max<size_t>(1, now.threads));
	for (size_t p = 0; p < HE::kJobPriorityCount; ++p)
	{
		const auto& a = s_prev.lanes[p];
		const auto& b = now.lanes[p];
		s_rates.jobsPerSec[p] = static_cast<double>(b.executed - a.executed) / dt;
		s_rates.poolShare[p]  = static_cast<double>(b.busyNs - a.busyNs) * 1e-9 / (dt * workers);
		const uint64_t ran = b.executed - a.executed;
		s_rates.waitAvgMs[p] = ran > 0 ? static_cast<double>(b.waitNs - a.waitNs) * 1e-6 / static_cast<double>(ran) : 0.0;
		s_rates.waitMaxMs[p] = static_cast<double>(b.waitMaxNs) * 1e-6;
	}
	// The peak is per window: without the reset it would show the worst moment since start.
	globalPool().resetPeaks();
	s_prev = now; s_prevAt = t;
	return s_rates;
}

const char* reachName(HE::CellManifest::View::Reach r)
{
	switch (r)
	{
	case HE::CellManifest::View::Reach::Load: return "load";
	case HE::CellManifest::View::Reach::Keep: return "keep";
	default:                                  return "out";
	}
}

void drawJobs()
{
	ImGui::SeparatorText("Job system");
	ThreadPool& pool = globalPool();
	const HE::ThreadPoolStats s = pool.stats();
	const PoolRates& r = poolRates(s);
	ImGui::Text("%zu workers", s.threads);
	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV
	                                 | ImGuiTableFlags_SizingStretchProp;
	if (!ImGui::BeginTable("##jobs", 10, kFlags)) return;
	for (const char* h : { "Priority", "Queued", "Running", "Cap", "Jobs/s", "Pool", "Wait avg", "Wait max",
	                       "Cancelled", "Failed" })
		ImGui::TableSetupColumn(h);
	ImGui::TableHeadersRow();
	static const char* kNames[HE::kJobPriorityCount] = { "High", "Normal", "Low" };
	for (size_t p = 0; p < HE::kJobPriorityCount; ++p)
	{
		const HE::ThreadPoolStats::Lane& l = s.lanes[p];
		ImGui::TableNextRow();
		ImGui::TableNextColumn(); ImGui::TextUnformatted(kNames[p]);
		ImGui::TableNextColumn(); ImGui::Text("%zu", l.queued);
		ImGui::TableNextColumn(); ImGui::Text("%zu", l.running);
		ImGui::TableNextColumn();
		if (l.limit >= s.threads) ImGui::TextDisabled("none");
		else                      ImGui::Text("%zu", l.limit);
		ImGui::TableNextColumn(); ImGui::Text("%.0f", r.jobsPerSec[p]);
		ImGui::TableNextColumn(); ImGui::Text("%.0f %%", r.poolShare[p] * 100.0);
		ImGui::TableNextColumn(); ImGui::Text("%.1f ms", r.waitAvgMs[p]);
		ImGui::TableNextColumn(); ImGui::Text("%.1f ms", r.waitMaxMs[p]);
		ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(l.cancelled));
		ImGui::TableNextColumn(); ImGui::Text("%llu", static_cast<unsigned long long>(l.failed));
	}
	ImGui::EndTable();
	EditorWidgets::WrapText wrap;
	ImGui::TextDisabled("Pool is the share of all workers' time the priority took over the last "
	                    "half second. Wait is how long jobs stood in the queue before a worker took "
	                    "them (average and longest over the same window): a Low wait that keeps "
	                    "growing means streaming is starved or capped. Low is background streaming; "
	                    "its cap keeps workers free for the frame. The Timeline tab names every job "
	                    "on the worker lanes.");
}

constexpr double kBytesPerMB = 1048576.0;

void drawAssets(ContentManager& cm)
{
	ImGui::SeparatorText("Asset streaming");
	const ContentManager::AsyncPollStats& ps = cm.asyncPollStats();
	ImGui::Text("%zu in flight, %zu resident", cm.asyncInFlightCount(), cm.assetCount());
	ImGui::Text("Loaded %llu, failed %llu, dropped %llu, restarted %llu",
	            static_cast<unsigned long long>(ps.registered), static_cast<unsigned long long>(ps.failed),
	            static_cast<unsigned long long>(ps.dropped), static_cast<unsigned long long>(ps.restarted));
	ImGui::Text("Last poll: %.2f ms on the main thread, %zu taken, %zu left for the next frame",
	            ps.lastPollMs, ps.lastPollHandled, ps.lastPollLeft);
	ImGui::Text("Decoded, waiting for the main thread: %.1f MB", static_cast<double>(cm.asyncBacklogBytes()) / kBytesPerMB);
	constexpr size_t kShown = 12;
	const std::vector<std::string> paths = cm.asyncInFlightPaths(kShown);
	for (const std::string& p : paths)
	{
		std::uint64_t read = 0, total = 0;
		if (cm.asyncProgress(p, read, total) && total > 0)
		{
			char overlay[64];
			std::snprintf(overlay, sizeof(overlay), "%.1f / %.1f MB",
			              static_cast<double>(read) / kBytesPerMB, static_cast<double>(total) / kBytesPerMB);
			ImGui::ProgressBar(static_cast<float>(static_cast<double>(read) / static_cast<double>(total)),
			                   ImVec2(160.0f, 0.0f), overlay);
			ImGui::SameLine();
		}
		ImGui::TextUnformatted(p.c_str());
	}
	if (cm.asyncInFlightCount() > paths.size())
		ImGui::TextDisabled("…and %zu more", cm.asyncInFlightCount() - paths.size());
}

void drawScene(AppContext& ctx)
{
	ImGui::SeparatorText("Scene");
	if (ctx.world)
	{
		size_t n = 0;
		ctx.world->registry().view<entt::entity>().each([&](auto) { ++n; });
		ImGui::Text("Entities in the open scene: %zu", n);
	}
	const SceneSerializer::LoadTiming t = SceneSerializer::lastLoadTiming();
	if (t.path.empty())
	{
		ImGui::TextDisabled("No scene loaded from disk yet.");
		return;
	}
	EditorWidgets::WrapText wrap;
	ImGui::Text("Last load: %zu entities, %.0f ms parse + %.0f ms build (%s)",
	            t.entities, t.parseMs, t.buildMs, t.binary ? "binary" : "JSON");
	ImGui::TextDisabled("%s", t.path.c_str());
}


// What a split or merge said is a notification, said once (the slot is emptied):
// "Not split: stop playing first" is a refusal, the rest is a result.
static void postStreamingMessage(std::string& message)
{
	if (message.empty()) return;
	const bool refused = message.starts_with("Not ");
	HE::Ed::notify(refused ? HE::Ed::NoteLevel::Important : HE::Ed::NoteLevel::Info,
	               "Streaming cells", message);
	message.clear();
}

void drawCells(AppContext& ctx)
{
	ImGui::SeparatorText("Streaming cells");
	EditorWidgets::WrapText wrap;
	const HE::CellManifest* m = ctx.world ? manifestOf(*ctx.world) : nullptr;
	static std::string s_message;   // what the last split or merge said
	const bool editable = ctx.world && !ctx.isPlaying && !inCollabSession(ctx);
	if (!m)
	{
		if (ctx.world && !ctx.world->cellManifestJson().empty())
		{
			ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.35f, 1.0f),
			                   "The scene's cell list is malformed; the game loads only the base scene.");
			return;
		}
		ImGui::TextDisabled("This scene does not stream in cells: the game loads all of it at once. "
		                    "Splitting moves its placed meshes, point and spot lights, static bodies, "
		                    "decals and placed prefabs into one file per square; the game then loads "
		                    "the squares around the camera, and so does Play in the editor.");
		static HE::CellSplitOptions s_options;
		{
			EditorWidgets::Row::InlineLabels inlineLabels;
			EditorWidgets::Row::dragFloat("Cell Size##cellsplit", &s_options.cellSize, 8.0f, 16.0f, 100000.0f, "%.0f m");
			EditorWidgets::Row::dragFloat("Load Radius##cellsplit", &s_options.loadRadius, 8.0f,
			                              0.0f, 1.0e6f, "%.0f m");
			EditorWidgets::Row::dragFloat("Unload Radius##cellsplit", &s_options.unloadRadius,
			                              8.0f, 0.0f, 1.0e6f, "%.0f m");
			EditorWidgets::Row::dragFloat("Look Ahead##cellsplit", &s_options.lookaheadSec, 0.1f, 0.0f, 30.0f, "%.1f s");
		}
		EditorWidgets::hint("A radius of 0 picks the default: 1.5 cells to load, 1.25 times the load radius to unload.");
		ImGui::BeginDisabled(!editable);
		if (EditorWidgets::button("Split into Streaming Cells")) splitOpenScene(ctx, s_options, s_message);
		ImGui::EndDisabled();
		postStreamingMessage(s_message);
		return;
	}
	uint64_t inCells = 0;
	for (const HE::CellManifest::Cell& c : m->cells) inCells += c.entities;
	ImGui::Text("%zu cells of %.0f m with %llu entities, in %s", m->cells.size(), m->cellSize,
	            static_cast<unsigned long long>(inCells), m->dir.c_str());
	ImGui::Text("Load within %.0f m, unload beyond %.0f m, look ahead %.1f s",
	            m->loadRadius, m->unloadRadius, m->lookaheadSec);

	ViewportPanel::ShowFlags& flags = ViewportPanel::showFlags();
	EditorWidgets::checkbox("Show the cells in the Scene window", &flags.streamingCells);
	// The way to edit what is in the cells: back into one scene, edit, split again.
	ImGui::BeginDisabled(!editable);
	if (EditorWidgets::button("Merge Cells into the Scene")) mergeOpenScene(ctx, s_message);
	ImGui::EndDisabled();
	postStreamingMessage(s_message);

	// What Play draws for a cell it has not built: the cell's static meshes merged into one proxy, baked here on a worker (CellProxyBake.h).
	const int proxyMode = ctx.editorConfig.LandscapeFarBake;
	ImGui::BeginDisabled(proxyMode == 0 || CellProxyBake::baking() || ctx.isPlaying);
	if (EditorWidgets::button("Bake Cell Proxies")) CellProxyBake::bakeNow(ctx);
	ImGui::EndDisabled();
	ImGui::TextDisabled("%s", proxyMode == 0 ? "Off in Preferences: only the export bakes them."
	                        : proxyMode == 2 ? "Automatic: a cell that changed bakes again by itself."
	                                         : "Manual: bake again after the cells changed (Automatic is in Preferences).");
	if (CellProxyBake::baking()) ImGui::TextDisabled("Baking on a worker, %zu cell(s) left.", CellProxyBake::cellsLeft());
	else if (!CellProxyBake::summary().empty()) ImGui::TextDisabled("%s", CellProxyBake::summary().c_str());

	// While playing, what the play session streams: the game's CellRuntime, run by
	// the editor around the play camera (PlayCellStreaming).
	if (ctx.isPlaying && ctx.playCells && ctx.playCells->active())
	{
		const HE::CellStreamer::Stats& st = ctx.playCells->streamer().stats();
		ImGui::Text("Play: %zu cells built, %zu building, %zu reading; %zu loaded and %zu unloaded so far.",
		            st.loaded, st.building, st.inFlight + st.ready, st.loadsDone, st.unloads);
		if (st.failed || st.deferredForBodies || st.idCollisions)
			ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f),
			                   "%zu cells failed to load, %zu waits for room in the physics world, "
			                   "%zu entities kept a fresh id.", st.failed, st.deferredForBodies, st.idCollisions);
	}

	if (!ctx.editorCamera) return;
	const glm::dvec3 eye = glm::dvec3(ctx.editorCamera->position()) + ctx.world->origin();

	// Preview anchors: the game keeps a cell while ANY anchor is near it (the camera,
	// a player, a pin a script sets). The editor has one camera, so a pin here is a way
	// to look at what two places hold together; the Scene window draws them as well.
	std::vector<HE::CellAnchor>& pins = previewPins();
	if (EditorWidgets::button("Pin an Anchor at the Editor Camera"))
	{
		HE::CellAnchor pin;
		pin.position = eye;
		pins.push_back(pin);
	}
	ImGui::BeginDisabled(pins.empty());
	ImGui::SameLine();
	if (EditorWidgets::button("Clear Anchors")) pins.clear();
	ImGui::EndDisabled();
	if (!pins.empty())
		ImGui::Text("%zu preview anchor(s) besides the camera.", pins.size());

	const std::vector<HE::CellManifest::View> nearby = m->around(anchorsAround(eye, pins), m->unloadRadius);
	size_t   loadCells = 0, keepCells = 0;
	uint64_t loadEnts = 0, keepEnts = 0;
	uint32_t mostSlices = 0;
	for (const HE::CellManifest::View& v : nearby)
	{
		if (v.reach == HE::CellManifest::View::Reach::Load) { ++loadCells; loadEnts += v.entities; }
		else if (v.reach == HE::CellManifest::View::Reach::Keep) { ++keepCells; keepEnts += v.entities; }
		mostSlices = std::max(mostSlices, v.slicesEstimate);
	}
	ImGui::Text("From %s the game would build %zu cells (%llu entities) and keep %zu more (%llu) once built.",
	            pins.empty() ? "the editor camera" : "the camera and the anchors", loadCells,
	            static_cast<unsigned long long>(loadEnts), keepCells, static_cast<unsigned long long>(keepEnts));
	ImGui::TextDisabled("A cell is built in slices of whole objects, up to %zu entities each, as many per frame as "
	                    "fit its budget; the largest cell in reach here takes about %u slice%s. It is dropped only "
	                    "once every anchor is beyond the unload radius.",
	                    HE::kDefaultCellSliceEntities, mostSlices, mostSlices == 1 ? "" : "s");

	constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV
	                                 | ImGuiTableFlags_SizingStretchProp;
	if (nearby.empty() || !ImGui::BeginTable("##cells", 5, kFlags)) return;
	for (const char* h : { "Cell", "Entities", "Slices", "Distance", "Game" }) ImGui::TableSetupColumn(h);
	ImGui::TableHeadersRow();
	constexpr size_t kRows = 16;
	for (size_t i = 0; i < nearby.size() && i < kRows; ++i)
	{
		const HE::CellManifest::View& v = nearby[i];
		ImGui::TableNextRow();
		ImGui::TableNextColumn(); ImGui::Text("%d, %d", v.x, v.z);
		ImGui::TableNextColumn(); ImGui::Text("%u", v.entities);
		ImGui::TableNextColumn(); ImGui::Text("~%u", v.slicesEstimate);
		ImGui::TableNextColumn(); ImGui::Text("%.0f m", v.distance);
		ImGui::TableNextColumn(); ImGui::TextUnformatted(reachName(v.reach));
	}
	ImGui::EndTable();
}

// The world-scale tile landscape (Thema 326, step 6): what its store holds and how it is doing, and a map of the tiles around the editor camera.
// Nothing at all for a scene without one (or one whose pack did not open: the log says why).
void drawLandscape(AppContext& ctx)
{
	const HE::LandscapeRuntime* rt = ctx.world ? ctx.world->landscapeRuntime() : nullptr;
	if (!rt || !rt->active() || !rt->store()) return;
	const HE::LandscapeStore& store = *rt->store();
	const HE::LandscapeStoreStats& s = store.stats();
	const HE::LandscapeTileSource& src = store.source();
	const HE::LandscapeGeometry& g = src.geometry();
	ImGui::SeparatorText("Tile landscape");
	EditorWidgets::WrapText wrap;
	constexpr double kMB = 1024.0 * 1024.0;
	ImGui::Text("World %.1f x %.1f km: %d x %d tiles of %.0f m (%.0f m raster, %d weight channels).",
	            src.tilesX() * static_cast<double>(g.tileM) / 1000.0, src.tilesZ() * static_cast<double>(g.tileM) / 1000.0, src.tilesX(), src.tilesZ(),
	            static_cast<double>(g.tileM), static_cast<double>(g.tileM) / g.hCells, static_cast<int>(g.channels));
	ImGui::Text("Tiles: %zu resident, %zu loading, %zu failed, %zu wanted within %.0f m (keep to %.0f m).", s.resident, s.loading, s.failed, s.wanted,
	            static_cast<double>(store.config().loadRadius), static_cast<double>(store.config().loadRadius * store.config().keepFactor));
	// Memory: what the decoded tiles take against the budget, with the highest it has been.
	const double budget = static_cast<double>(store.config().byteBudget);
	char overlay[96];
	std::snprintf(overlay, sizeof overlay, "%.0f of %.0f MB (peak %.0f MB, %.1f MB a tile)", static_cast<double>(s.residentBytes) / kMB, budget / kMB,
	              static_cast<double>(s.peakBytes) / kMB, static_cast<double>(store.tileBytes()) / kMB);
	ImGui::ProgressBar(budget > 0.0 ? static_cast<float>(std::min(1.0, static_cast<double>(s.residentBytes) / budget)) : 0.0f, ImVec2(-FLT_MIN, 0.0f), overlay);
	if (s.budgetClamped)
		ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.35f, 1.0f), "The memory budget cuts the load radius to %zu tiles.", s.maxTiles);
	ImGui::Text("Streaming: %llu loaded, %llu failed, %llu cancelled, %llu discarded, %llu evicted; update %.2f ms (avg %.2f, max %.2f).",
	            static_cast<unsigned long long>(s.loadsFinished), static_cast<unsigned long long>(s.loadsFailed), static_cast<unsigned long long>(s.loadsCancelled),
	            static_cast<unsigned long long>(s.loadsDiscarded), static_cast<unsigned long long>(s.evictions), s.lastUpdateMs, s.avgUpdateMs, s.maxUpdateMs);
	if (const HE::LandscapeAtlas* atlas = rt->atlas())
		ImGui::Text("GPU atlas: %zu of %zu slots, %llu uploads, %llu releases%s.", atlas->stats().used, atlas->capacity(),
		            static_cast<unsigned long long>(atlas->stats().uploads), static_cast<unsigned long long>(atlas->stats().releases),
		            atlas->stats().full || atlas->stats().aliased ? " (FULL or aliased: raise the slot count)" : "");
	ImGui::Text("Ground: %zu physics fields, %zu foliage scatters (%zu plants), GI clipmap %s.", rt->ground().stats().fields, rt->foliage().stats().scattered,
	            rt->foliage().stats().instances, rt->giHeightfield().active() ? "active" : "not built");
	// The baked HLOD proxies of the entity cells: the game draws a cell's proxy while the cell itself is not loaded.
	if (const HE::LandscapeHlodTable* hlod = rt->hlod(); hlod && hlod->cellCount() > 0)
		ImGui::Text("HLOD: %zu entity cells baked (%.1f MB); the game shows a cell's proxy until the cell itself is loaded.", hlod->cellCount(),
		            static_cast<double>(hlod->bytes()) / kMB);
	else
		ImGui::TextDisabled("HLOD: no proxies baked for this landscape.");
	ViewportPanel::ShowFlags& flags = ViewportPanel::showFlags();
	EditorWidgets::checkbox("Show the tiles in the Scene window", &flags.landscapeTiles);

	// The map: tiles around the camera, one square each. Dark = outside the kept ring, blue = kept but not in memory, green = resident,
	// yellow = loading, red = dropped a moment ago; the white frame is the tile under the camera.
	const TileWatch& watch = watchTiles(store);
	if (!ctx.editorCamera) return;
	const glm::dvec3 cam = glm::dvec3(ctx.editorCamera->position()) + (ctx.world ? ctx.world->origin() : glm::dvec3(0.0));
	const int camX = static_cast<int>(std::floor(cam.x / g.tileM)), camZ = static_cast<int>(std::floor(cam.z / g.tileM));
	constexpr int kHalf = 12;          // 25 x 25 tiles
	const float cell = 9.0f;
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	for (int dz = -kHalf; dz <= kHalf; ++dz)
		for (int dx = -kHalf; dx <= kHalf; ++dx)
		{
			const HE::LandscapeTileKey key{ camX + dx, camZ + dz };
			const bool inWorld = key.x >= 0 && key.z >= 0 && key.x < src.tilesX() && key.z < src.tilesZ();
			ImU32 col = IM_COL32(24, 26, 30, 255);
			if (inWorld)
				switch (tileStateOf(store, watch, key))
				{
				case TileState::Resident: col = IM_COL32(70, 170, 90, 255); break;
				case TileState::Loading:  col = IM_COL32(220, 190, 70, 255); break;
				case TileState::Dropped:  col = IM_COL32(210, 70, 60, 255); break;
				case TileState::Kept:     col = IM_COL32(60, 90, 150, 255); break;
				case TileState::Outside:  col = IM_COL32(48, 52, 60, 255); break;
				}
			const ImVec2 a(origin.x + static_cast<float>(dx + kHalf) * cell, origin.y + static_cast<float>(dz + kHalf) * cell);
			dl->AddRectFilled(a, ImVec2(a.x + cell - 1.0f, a.y + cell - 1.0f), col);
		}
	const ImVec2 c(origin.x + static_cast<float>(kHalf) * cell, origin.y + static_cast<float>(kHalf) * cell);
	dl->AddRect(c, ImVec2(c.x + cell - 1.0f, c.y + cell - 1.0f), IM_COL32(255, 255, 255, 255));
	ImGui::Dummy(ImVec2(static_cast<float>(2 * kHalf + 1) * cell, static_cast<float>(2 * kHalf + 1) * cell));
	ImGui::TextDisabled("Camera over tile %d, %d. Green resident, yellow loading, blue kept, red just dropped (%zu).", camX, camZ,
	                    watch.dropped.size());
}

void drawWorldSize(AppContext& ctx)
{
	ImGui::SeparatorText("World size");
	EditorWidgets::WrapText wrap;
	if (ctx.projectManager && !ctx.projectManager->currentProject().path.empty())
	{
		const float radius = ctx.projectManager->currentProject().settings.physics.floatingOriginRadius;
		if (radius > 0.0f)
			ImGui::Text("Floating origin: the game moves the world back every %.0f m.", radius);
		else
			ImGui::TextDisabled("Floating origin is off (Project Settings > Physics > Simulation).");
	}
	if (ctx.world)
	{
		const glm::dvec3& o = ctx.world->origin();
		if (o != glm::dvec3(0.0))
			ImGui::Text("World origin: %.1f, %.1f, %.1f", o.x, o.y, o.z);
	}
	if (!ctx.editorCamera) return;
	// How finely a float can place something where the camera is: the gap to
	// the next representable value at the largest coordinate. At 10 km that is
	// a millimetre, at 100 km eight; past that, things visibly snap.
	const glm::vec3 p = ctx.editorCamera->position();
	const float farthest = std::max({ std::abs(p.x), std::abs(p.y), std::abs(p.z) });
	const float step = std::nextafter(farthest, INFINITY) - farthest;
	ImGui::Text("Editor camera at %.0f m from the origin; positions there move in steps of %.3g mm.",
	            static_cast<double>(glm::length(p)), static_cast<double>(step) * 1000.0);
}
} // namespace
#endif // HE_IMGUI_ENABLED

void draw(AppContext& ctx)
{
#ifdef HE_IMGUI_ENABLED
	drawJobs();
	if (ctx.contentManager) drawAssets(*ctx.contentManager);
	drawScene(ctx);
	drawCells(ctx);
	drawLandscape(ctx);
	drawWorldSize(ctx);
#else
	(void)ctx;
#endif
}

} // namespace StreamingDebugView
