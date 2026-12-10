#include "LandscapeWorldTools.h"
#include "EditorApplication.h"   // AppContext
#include "EditorHelp.h"
#include "NotificationStore.h"
#include "LandscapeFarBake.h"   // the Far Image block
#include "EditorCamera.h"       // a converted scene moves the camera with it
#include "ProjectManager.h"
#include <ContentManager/ContentManager.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>   // the texture groups' layer names
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/LandscapeStampComponent.h>
#include "TerrainTools.h"    // the Water tab's bodies panel
#include "McpToolHooks.h"    // McpTileGround: the MCP terrain tools on tiles
#include "StampHeightmap.h"   // "Edit Heightmap..." on the Stamp tool opens the Stamp Heightmap tab
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/FoliagePaint.h>
#include <HorizonScene/WaterBrush.h>
#include <HorizonScene/WaterLake.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeEdit.h>
#include <HorizonScene/LandscapePackBuild.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/TerrainGenerate.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonRendering/RenderWorld.h>
#include <HorizonScene/TransformHierarchy.h>
#include <Diagnostics/Logger.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <random>                        // Mountain's New Seed
#include <thread>

#ifdef HE_IMGUI_ENABLED
#include <SDL3/SDL_dialog.h>
#include <imgui.h>
#include "EditorWidgets.h"
#include "SplineEdit.h"          // the Mountain tool's paths as spline entities
#endif

namespace fs = std::filesystem;
#ifdef HE_IMGUI_ENABLED
namespace Row = EditorWidgets::Row;
#endif

namespace LandscapeWorldTools
{
// Play-in-editor runs (setPlaying): nothing here writes the tiles then.
static bool s_playing = false;
namespace
{

enum class Kind { Generate, Migrate, Import, PackJob };

struct State
{
	HE::LandscapeBuildJob job;
	Entity       target = entt::null;
	std::string  outPath;
	std::string  previousPack;     // what the component named before the build: the same path means the runtime has to be told to open it again
	Kind         kind = Kind::Generate;
	// The runtime opens a pack when the component's path CHANGES. A rebuilt pack under the same path is made known by switching the component
	// off for one frame (the runtime lets go of the old file, and Windows could not replace it otherwise), then on again.
	Entity       reenable = entt::null;
	int          reenableFrames = 0;
	std::string  status;
	bool         statusError = false;
	std::function<void(HorizonWorld&)> afterJob;   // a pack job's scene change, made when the pack is written (pump); dropped otherwise

	// The section's remembered inputs.
	GenerateSettings gen;
	ImportSettings   imp;
	std::string      outField;
	int              tileSize = 2;   // 128 / 256 / 512 m
	int              spacing = 0;    // 2 / 1 / 0.5 m
	HE::LandscapeGeometry geometry() const
	{
		static const float kTile[] = { 128.0f, 256.0f, 512.0f }, kSpacing[] = { 2.0f, 1.0f, 0.5f };
		return HE::landscapeGeometryFor(kTile[std::clamp(tileSize, 0, 2)], kSpacing[std::clamp(spacing, 0, 2)]);
	}
	// A file or folder chosen in a native dialog arrives on another thread: parked here until the section draws again.
	std::mutex   dialogMutex;
	std::string  dialogPath;
	int          dialogPurpose = 0;   // 0 none, 1 pack file, 2 output file, 3 import file, 4 import folder
	std::atomic<bool> dialogReady{ false };
	// The stamp's heightmap file dialog (browseStampFile); taken up in pump(), so it works with any Inspector section closed.
	std::atomic<bool> stampFileReady{ false };
	std::string  stampFilePath;                 // under dialogMutex
	Entity       stampFileEntity = entt::null;  // null: the Stamp tool's field
	std::string  stampToolFile;                 // the Stamp tool: the heightmap file the next placed stamp gets (wins over the texture)
};

State& st()
{
	static State s;
	return s;
}

std::string absolutePath(const std::string& p)
{
	std::error_code ec;
	const fs::path a = fs::absolute(fs::path(p), ec);
	return ec ? p : a.lexically_normal().string();
}

bool targetValid(HorizonWorld& world, Entity e)
{
	return e != entt::null && world.registry().valid(e) && world.registry().all_of<LandscapeWorldComponent>(e);
}

std::string begin(HorizonWorld& world, Entity target, const std::string& outPath, Kind kind, const char* label, HE::LandscapeBuildJob::Work work)
{
	State& s = st();
	if (s.job.running()) return "A build is already running.";
	if (outPath.empty()) return "Choose the pack file to write first.";
	if (!targetValid(world, target)) return "Select the entity with the Tile Landscape component.";
	s.target = target;
	s.outPath = absolutePath(outPath);
	s.previousPack = world.registry().get<LandscapeWorldComponent>(target).pack;
	s.kind = kind;
	s.status = std::string(label) + "...";
	s.statusError = false;
	if (!s.job.start(label, std::move(work))) return "A build is already running.";
	return {};
}
} // namespace

Entity migrationSource(HorizonWorld& world, Entity nearEntity)
{
	auto& reg = world.registry();
	if (nearEntity != entt::null && reg.valid(nearEntity) && reg.all_of<TerrainComponent>(nearEntity)) return nearEntity;
	for (auto e : reg.view<TerrainComponent>()) return e;
	return entt::null;
}

std::string startGenerate(HorizonWorld& world, Entity target, const std::string& outPath, const GenerateSettings& g, const HE::LandscapeGeometry& geometry)
{
	if (!geometry.valid()) return "That tile size and vertex spacing do not make a tile.";
	if (g.tilesX < 1 || g.tilesZ < 1 || g.tilesX > 4096 || g.tilesZ > 4096) return "The world needs 1 to 4096 tiles a side.";
	if (!(g.heightRangeM > 0.0f)) return "The height range must be positive.";
	HE::ProceduralLandscapeParams p;
	p.geometry = geometry;
	p.tilesX = g.tilesX;
	p.tilesZ = g.tilesZ;
	p.seed = g.seed;
	p.octaves = std::clamp(g.octaves, 1, 12);
	p.heightScale = g.heightRangeM;
	const std::string out = absolutePath(outPath);
	return begin(world, target, outPath, Kind::Generate, "Generating the world", [p, out](const HE::LandscapeBuildOptions& o) {
		return HE::buildProceduralPack(out, p, o);
	});
}

std::string startMigrate(HorizonWorld& world, Entity target, const std::string& outPath)
{
	const Entity terrain = migrationSource(world, target);
	if (terrain == entt::null) return "There is no Terrain in this scene to migrate.";
	// The copy the thread works on: the scene goes on being edited meanwhile.
	TerrainComponent copy = world.registry().get<TerrainComponent>(terrain);
	HE::LandscapeMigrateParams mp;
	// The vertices the terrain has and tiles its size, as the scene migration does: not the dialog's choice (a 300 m island is not one 512 m tile).
	mp.geometry = HE::landscapeGeometryForTerrain(std::max(copy.sizeX, copy.sizeZ), copy.resolution);
	mp.yOffsetM = HE::worldPositionOf(world, terrain).y;
	const std::string out = absolutePath(outPath);
	return begin(world, target, outPath, Kind::Migrate, "Migrating the terrain", [copy = std::move(copy), mp, out](const HE::LandscapeBuildOptions& o) {
		return HE::migrateTerrainToPack(copy, out, mp, o);
	});
}

std::string startImport(HorizonWorld& world, Entity target, const std::string& outPath, const std::string& fileOrFolder, const ImportSettings& s,
                        const HE::LandscapeGeometry& geometry)
{
	if (!geometry.valid()) return "That tile size and vertex spacing do not make a tile.";
	if (fileOrFolder.empty()) return "Choose a height map first.";
	if (!(s.metersPerPixel > 0.0f)) return "Metres per pixel must be positive.";
	if (!(s.heightRangeM > 0.0f)) return "The height range must be positive.";
	std::error_code ec;
	if (!fs::exists(fileOrFolder, ec)) return "\"" + fileOrFolder + "\" does not exist.";
	HE::LandscapeHeightmapFiles files = fs::is_directory(fileOrFolder, ec) ? HE::findHeightmapTileFiles(fileOrFolder) : HE::singleHeightmapFile(fileOrFolder);
	if (!files.error.empty()) return files.error;
	HE::LandscapeHeightmapImportParams ip;
	ip.geometry = geometry;
	ip.metersPerPixel = s.metersPerPixel;
	ip.heightMinM = s.heightMinM;
	ip.heightScaleM = s.heightRangeM;
	ip.flipY = s.flipFileRows;
	ip.autoWeights = s.paintFromShape;
	const std::string out = absolutePath(outPath);
	return begin(world, target, outPath, Kind::Import, "Importing the height map", [files = std::move(files), ip, out](const HE::LandscapeBuildOptions& o) {
		return HE::importHeightmapToPack(files, out, ip, o);
	});
}

bool buildRunning() { return st().job.running(); }
void cancelBuild() { st().job.cancel(); }
const std::string& lastStatus() { return st().status; }
bool lastStatusIsError() { return st().statusError; }

void resetState()
{
	State& s = st();
	s.job.cancel();
	for (int i = 0; i < 4000 && s.job.running(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
	HE::LandscapeBuildResult dropped;
	s.job.poll(dropped);
	s.target = s.reenable = entt::null;
	s.reenableFrames = 0;
	s.status.clear();
	s.statusError = false;
	s.gen = {};
	s.imp = {};
	s.outField.clear();
	s.dialogReady = false;
}

void pump(HorizonWorld& world)
{
	State& s = st();
	auto& reg = world.registry();
	// A tile lake follows its spline. Skipped while the scene still holds a single landscape, which waits to be converted.
	if (!s_playing && reg.view<TerrainComponent>().empty()) HE::water::lake::syncSplines(world);
	// A heightmap file picked for a stamp (browseStampFile): into the entity's component, or into the Stamp tool's next stamp.
	if (s.stampFileReady.exchange(false, std::memory_order_acquire))
	{
		std::string path;
		{
			std::lock_guard<std::mutex> lk(s.dialogMutex);
			path = s.stampFilePath;
		}
		if (s.stampFileEntity == entt::null) s.stampToolFile = path;
		else if (reg.valid(s.stampFileEntity))
			if (auto* sc = reg.try_get<LandscapeStampComponent>(s.stampFileEntity)) sc->heightmapFile = path;
	}
	if (s.reenable != entt::null)
	{
		if (--s.reenableFrames <= 0)
		{
			if (reg.valid(s.reenable))
				if (auto* lw = reg.try_get<LandscapeWorldComponent>(s.reenable)) lw->enabled = true;
			s.reenable = entt::null;
		}
	}
	HE::LandscapeBuildResult r;
	if (!s.job.poll(r)) return;
	const std::function<void(HorizonWorld&)> afterJob = std::move(s.afterJob);
	s.afterJob = nullptr;
	if (r.ok && afterJob) afterJob(world);   // before the component is switched off and on: the runtime begins with what it set
	s.status = r.summary();
	s.statusError = !r.ok && !r.cancelled;
	if (r.ok)
	{
		HE_LOG_INFO(Editor, "Tile landscape pack written: %s (%s)", s.outPath.c_str(), r.summary().c_str());
		if (targetValid(world, s.target))
		{
			auto& lw = reg.get<LandscapeWorldComponent>(s.target);
			const bool samePath = lw.pack == s.outPath;
			lw.pack = s.outPath;
			// The heights of the new pack: the runtime reads them from the pack's header, the component keeps them as the fallback.
			lw.heightMinM = r.heightMinM;
			lw.heightScaleM = r.heightScaleM;
			if (samePath && lw.enabled)
			{
				lw.enabled = false;
				s.reenable = s.target;
				s.reenableFrames = 2;
			}
		}
		HE::Ed::notify(HE::Ed::NoteLevel::Info, "Tile landscape written", r.summary());
	}
	else if (!r.cancelled)
	{
		HE_LOG_WARN(Editor, "Tile landscape build failed: %s", r.error.c_str());
		HE::Ed::notify(HE::Ed::NoteLevel::Important, "Tile landscape build failed.", r.error);
	}
}

// ── Converting a scene off the single landscape ──────────────────────────────
namespace
{
struct Convert
{
	HE::LandscapeBuildJob        job;
	HE::LandscapeSceneMigration  plan;
	std::string packAbs, packRef, scenePath, backupPath;
	std::string notedScene;      // the scene the "still the single landscape" note was given for
};
Convert& conv()
{
	static Convert c;
	return c;
}

fs::path projectDirOf(AppContext& ctx)
{
	fs::path p = ctx.projectManager ? fs::path(ctx.projectManager->currentProject().path) : fs::path();
	std::error_code ec;
	if (fs::is_regular_file(p, ec)) p = p.parent_path();
	return p;
}

bool sceneHasSingleLandscape(HorizonWorld& world)
{
	auto& reg = world.registry();
	return !reg.view<TerrainComponent>().empty() && reg.view<LandscapeWorldComponent>().empty();
}
} // namespace

bool convertRunning() { return conv().job.running(); }

std::string startCreate(AppContext& ctx, Entity target, const TerrainComponent& shape)
{
	if (!ctx.world) return "No scene is open.";
	// Where the pack goes: the project's Content/Landscape, named after the scene; without a project (a test, a scratch world) the
	// system's temporary folder. A name that is taken gets a number: an older landscape's pack is never written over.
	std::error_code ec;
	fs::path dir = projectDirOf(ctx);
	dir = dir.empty() ? fs::temp_directory_path(ec) / "HorizonLandscape" : dir / "Content" / "Landscape";
	fs::create_directories(dir, ec);
	const std::string stem = ctx.currentScenePath.empty() ? std::string("Landscape") : fs::path(ctx.currentScenePath).stem().string();
	fs::path file = dir / (stem + ".hlp");
	for (int i = 2; fs::exists(file, ec) && i < 1000; ++i) file = dir / (stem + "_" + std::to_string(i) + ".hlp");
	HE::LandscapeMigrateParams mp;
	// The vertices the form asked for and tiles the landscape's size (a 300 m island is nine 128 m tiles).
	mp.geometry = HE::landscapeGeometryForTerrain(std::max(shape.sizeX, shape.sizeZ), shape.resolution);
	const std::string out = absolutePath(file.string());
	return begin(*ctx.world, target, out, Kind::Generate, "Creating the landscape", [copy = shape, mp, out](const HE::LandscapeBuildOptions& o) {
		return HE::migrateTerrainToPack(copy, out, mp, o);
	});
}

std::string startConvertScene(AppContext& ctx)
{
	Convert& c = conv();
	if (!ctx.world || !ctx.projectManager || !ctx.projectLoaded) return "No project is open.";
	if (c.job.running() || st().job.running()) return "A landscape build is already running.";
	if (ctx.currentScenePath.empty()) return "Save the scene first: the conversion keeps a copy of it and saves it afterwards.";
	if (ctx.sceneDirty) return "Save the scene first: the copy kept beside it is the saved scene.";
	HE::LandscapeSceneMigration plan = HE::planSceneLandscapeMigration(*ctx.world);
	if (!plan.ok()) return plan.error;

	const fs::path dir = projectDirOf(ctx);
	const fs::path scene(ctx.currentScenePath);
	std::error_code ec;
	// The scene as it is now, beside it, before anything changes: the way back.
	c.backupPath = (scene.parent_path() / (scene.stem().string() + ".before-tiles" + scene.extension().string())).string();
	fs::copy_file(scene, c.backupPath, fs::copy_options::overwrite_existing, ec);
	if (ec) return "The copy of the scene could not be written (" + ec.message() + ").";
	const fs::path content = dir / "Content" / "Landscape";
	fs::create_directories(content, ec);
	c.packAbs = (content / (scene.stem().string() + ".hlp")).string();
	const fs::path rel = fs::relative(c.packAbs, dir, ec);
	c.packRef = (ec || rel.empty()) ? c.packAbs : rel.generic_string();   // project-relative, as LandscapeWorldComponent::pack documents
	c.scenePath = ctx.currentScenePath;
	c.plan = std::move(plan);
	const auto copy = c.plan.terrainCopy;
	const HE::LandscapeMigrateParams params = c.plan.params;
	const std::string out = c.packAbs;
	if (!c.job.start("Converting the landscape to tiles", [copy, params, out](const HE::LandscapeBuildOptions& o) {
		    return HE::migrateTerrainToPack(*copy, out, params, o);
	    }))
		return "A landscape build is already running.";
	HE_LOG_INFO(Editor, "Landscape conversion: %s -> %s (scene copy %s)", c.scenePath.c_str(), c.packAbs.c_str(), c.backupPath.c_str());
	HE::Ed::notify(HE::Ed::NoteLevel::Info, "Converting the landscape to tiles",
	               "The tile pack is written in the background; the scene is saved when it is done. The old scene stays as " + c.backupPath + ".");
	return {};
}

void pumpConvert(AppContext& ctx)
{
	Convert& c = conv();
	if (!ctx.world || !ctx.projectLoaded) return;
	HE::LandscapeBuildResult r;
	// The plan holds this scene's entities and the save goes to this scene's file: another scene opened meanwhile gets neither.
	// A running job is cancelled (it removes its half-written pack); a finished one is dropped below.
	const bool sceneChanged = c.scenePath != ctx.currentScenePath;
	if (sceneChanged && c.job.running()) c.job.cancel();
	if (c.job.poll(r))
	{
		if (sceneChanged)
		{
			std::error_code ec;
			fs::remove(c.packAbs, ec);
			c.notedScene.clear();   // opening that scene again tries once more
			HE_LOG_WARN(Editor, "Landscape conversion of %s dropped: the open scene is now %s", c.scenePath.c_str(), ctx.currentScenePath.c_str());
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "The landscape conversion was dropped",
			               "Another scene was opened while " + fs::path(c.scenePath).filename().string() + " was converted. Open it again to convert it.");
			return;
		}
		if (!r.ok)
		{
			HE_LOG_WARN(Editor, "Landscape conversion failed: %s", r.cancelled ? "cancelled" : r.error.c_str());
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Converting the landscape failed.", r.cancelled ? "Cancelled." : r.error);
			return;
		}
		const size_t moved = HE::applySceneLandscapeMigration(*ctx.world, c.plan, r, c.packRef);
		// The camera stays over the same ground.
		if (ctx.editorCamera)
			ctx.editorCamera->restoreView(ctx.editorCamera->position() + glm::vec3(c.plan.shift), ctx.editorCamera->yaw(),
			                              ctx.editorCamera->pitch(), ctx.editorCamera->pivotDistance());
		const bool saved = ctx.saveSceneToPath && ctx.saveSceneToPath(c.scenePath);
		std::string summary = r.summary();
		while (!summary.empty() && (summary.back() == '.' || summary.back() == ' ')) summary.pop_back();
		char line[512];
		std::snprintf(line, sizeof(line), "%s. %zu top-level entit%s moved by (%.0f, %.0f) m so the landscape starts at (0, 0). %s The old scene: %s",
		              summary.c_str(), moved, moved == 1 ? "y" : "ies", c.plan.shift.x, c.plan.shift.z,
		              saved ? "The scene is saved." : "The scene could NOT be saved: save it by hand.", c.backupPath.c_str());
		HE_LOG_INFO(Editor, "Landscape conversion: %s", line);
		HE::Ed::notify(saved ? HE::Ed::NoteLevel::Info : HE::Ed::NoteLevel::Important, "The landscape is a tile world now", line);
		return;
	}
	if (c.job.running() || !sceneHasSingleLandscape(*ctx.world)) return;
	// A scene of the single landscape is converted as soon as it is open, once a scene: nothing draws that landscape any more
	// (topic 355 step 11), so there is no state to stay in. A scene that cannot be converted now (never saved, no height data)
	// says why; saving it and opening it again tries once more.
	if (c.notedScene != ctx.currentScenePath)
	{
		c.notedScene = ctx.currentScenePath;
		const std::string why = startConvertScene(ctx);
		if (!why.empty())
		{
			HE_LOG_WARN(Editor, "Landscape conversion: not started: %s", why.c_str());
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "This scene's landscape is of the old kind and was not converted", why);
		}
	}
}
void setStampToolFile(const std::string& path) { st().stampToolFile = path; }

#ifdef HE_IMGUI_ENABLED
namespace
{
void openDialog(AppContext& ctx, int purpose)
{
	State& s = st();
	static const SDL_DialogFileFilter kPackFilter[] = { { "Landscape packs", "hlp" }, { "All files", "*" } };
	static const SDL_DialogFileFilter kPictureFilter[] = { { "Height maps", "png;pgm;r16;raw;jpg;jpeg;bmp;tga" }, { "All files", "*" } };
	// The callback runs on another thread (or at once, on some platforms): it only parks the answer.
	const auto cb = [](void* user, const char* const* list, int /*filter*/) {
		State& state = st();
		const int purpose = static_cast<int>(reinterpret_cast<intptr_t>(user));
		if (list && list[0])
		{
			std::lock_guard<std::mutex> lk(state.dialogMutex);
			state.dialogPath = list[0];
			state.dialogPurpose = purpose;
			state.dialogReady.store(true, std::memory_order_release);
		}
	};
	void* user = reinterpret_cast<void*>(static_cast<intptr_t>(purpose));
	SDL_Window* win = ctx.window ? ctx.window->GetNativeWindow() : nullptr;
	switch (purpose)
	{
		case 1: SDL_ShowOpenFileDialog(cb, user, win, kPackFilter, 2, nullptr, false); break;
		case 2: SDL_ShowSaveFileDialog(cb, user, win, kPackFilter, 2, nullptr); break;
		case 3: SDL_ShowOpenFileDialog(cb, user, win, kPictureFilter, 2, nullptr, false); break;
		case 4: SDL_ShowOpenFolderDialog(cb, user, win, nullptr, false); break;
		default: break;
	}
	(void)s;
}
} // namespace

void browseStampFile(AppContext& ctx, Entity entity)
{
	static const SDL_DialogFileFilter kFilter[] = { { "Height maps", "png;pgm;r16;raw;jpg;jpeg;bmp;tga" }, { "All files", "*" } };
	st().stampFileEntity = entity;
	const auto cb = [](void*, const char* const* list, int) {
		State& state = st();
		if (!list || !list[0]) return;
		std::lock_guard<std::mutex> lk(state.dialogMutex);
		state.stampFilePath = list[0];
		state.stampFileReady.store(true, std::memory_order_release);
	};
	SDL_ShowOpenFileDialog(cb, nullptr, ctx.window ? ctx.window->GetNativeWindow() : nullptr, kFilter, 2, nullptr, false);
}

void drawSection(AppContext& ctx, Entity entity, const std::function<void()>& afterEdit)
{
	if (!ctx.world) return;
	const auto edit = [&] { if (afterEdit) afterEdit(); };
	auto& reg = ctx.world->registry();
	auto* lw = reg.try_get<LandscapeWorldComponent>(entity);
	if (!lw) return;
	State& s = st();
	HE::Ed::Help::Scope helpScope("Tile Landscape");
	EditorWidgets::WrapText wrap;

	// A file or folder chosen since the last draw.
	if (s.dialogReady.exchange(false, std::memory_order_acquire))
	{
		std::string path;
		int purpose = 0;
		{
			std::lock_guard<std::mutex> lk(s.dialogMutex);
			path = s.dialogPath;
			purpose = s.dialogPurpose;
		}
		if (purpose == 1) lw->pack = path;
		else if (purpose == 2) s.outField = path;
		else if (purpose == 3 || purpose == 4)
		{
			const std::string why = startImport(*ctx.world, entity, s.outField.empty() ? lw->pack : s.outField, path, s.imp, s.geometry());
			if (!why.empty()) { s.status = why; s.statusError = true; }
		}
	}

	EditorWidgets::checkbox("Enabled##tlw", &lw->enabled); edit();
	Row::inputText("Pack File##tlw", &lw->pack); edit();
	EditorWidgets::helpForKey("Tile Landscape/Pack File");
	if (EditorWidgets::button("Browse...##tlwpack")) openDialog(ctx, 1);
	EditorWidgets::checkbox("Stream Tiles##tlw", &lw->streaming); edit();
	ImGui::BeginDisabled(!lw->streaming);   // without streaming the whole world is loaded: no radius, no budget
	Row::dragFloat("Load Radius##tlw", &lw->loadRadius, 100.0f, 500.0f, 50000.0f, "%.0f m"); edit();
	int budget = static_cast<int>(lw->budgetMB);
	if (Row::dragInt("Memory Budget##tlw", &budget, 8.0f, 16, 16384)) lw->budgetMB = static_cast<uint32_t>(std::max(16, budget));
	edit();
	ImGui::EndDisabled();
	Row::dragFloat("Height Min##tlw", &lw->heightMinM, 1.0f, -20000.0f, 20000.0f, "%.1f m"); edit();
	Row::dragFloat("Height Range##tlw", &lw->heightScaleM, 1.0f, 1.0f, 40000.0f, "%.1f m"); edit();
	static const char* const kGroups[] = { "Flat colours", "Mountains", "Forest", "Grassland", "Desert" };
	int group = lw->textureGroup + 1;
	if (Row::combo("Texture Group##tlw", &group, kGroups, 5)) lw->textureGroup = group - 1;
	edit();
	Row::dragFloat("Texture Metres##tlw", &lw->textureMeters, 0.25f, 0.5f, 512.0f, "%.1f m"); edit();

	ImGui::SeparatorText("Make a pack");
	if (s.outField.empty()) s.outField = lw->pack;
	if (s.outField.empty() && ctx.projectManager && !ctx.projectManager->currentProject().path.empty())
		s.outField = (fs::path(ctx.projectManager->currentProject().path) / "Landscape" / "world.hlp").string();   // somewhere sensible to start
	Row::inputText("Output File##tlw", &s.outField);
	EditorWidgets::helpForKey("Tile Landscape/Output File");
	if (EditorWidgets::button("Choose Output...##tlwout")) openDialog(ctx, 2);

	const bool busy = s.job.running();
	ImGui::BeginDisabled(busy);

	// What every pack below is written with. It is the world's for good: another raster means making the pack again.
	static const char* const kTileSizes[] = { "128 m", "256 m", "512 m" };
	static const char* const kSpacings[] = { "2 m", "1 m", "0.5 m" };
	Row::combo("Tile Size##tlw", &s.tileSize, kTileSizes, 3);
	Row::combo("Vertex Spacing##tlw", &s.spacing, kSpacings, 3);
	const HE::LandscapeGeometry geo = s.geometry();
	{
		const float radius = lw->streaming ? lw->loadRadius : 0.0f;
		const HE::LandscapeGeometryBudget b = HE::landscapeGeometryBudget(geo, radius);
		const double mb = 1.0 / (1024.0 * 1024.0);
		ImGui::TextDisabled("%d x %d vertices a tile, %.1f MB in memory and as much on the GPU.", b.verticesPerSide, b.verticesPerSide,
		                    static_cast<double>(b.tileBytes) * mb);
		if (lw->streaming)
		{
			const bool over = static_cast<double>(b.radiusBytes) * mb > static_cast<double>(lw->budgetMB);
			const ImVec4 col = over ? ImVec4(0.95f, 0.65f, 0.30f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
			ImGui::TextColored(col, "The load radius of %.0f m is about %d tiles: %.0f MB of the %u MB budget%s", static_cast<double>(radius), b.tilesInRadius,
			                   static_cast<double>(b.radiusBytes) * mb, lw->budgetMB,
			                   over ? ". Tiles beyond the budget are drawn from the coarse world." : ".");
		}
		else
			ImGui::TextDisabled("Without streaming every tile is kept, %d at most.", HE::kLandscapeKeepAllMaxTiles);
	}

	ImGui::SeparatorText("Generate");
	Row::dragInt("Tiles X##tlwg", &s.gen.tilesX, 1.0f, 1, 4096);
	Row::dragInt("Tiles Z##tlwg", &s.gen.tilesZ, 1.0f, 1, 4096);
	Row::inputInt("Seed##tlwg", &s.gen.seed);
	Row::sliderInt("Octaves##tlwg", &s.gen.octaves, 1, 12);
	Row::dragFloat("Generated Height Range##tlwg", &s.gen.heightRangeM, 10.0f, 10.0f, 20000.0f, "%.0f m");
	if (EditorWidgets::button("100 km World##tlwg")) s.gen.tilesX = s.gen.tilesZ = static_cast<int>(std::ceil(100000.0f / geo.tileM));
	ImGui::SameLine();
	if (EditorWidgets::primaryButton("Generate Procedural World"))
	{
		const std::string why = startGenerate(*ctx.world, entity, s.outField, s.gen, s.geometry());
		if (!why.empty()) { s.status = why; s.statusError = true; }
	}
	{
		const double km = static_cast<double>(geo.tileM) / 1000.0;
		const double tiles = static_cast<double>(s.gen.tilesX) * s.gen.tilesZ;
		ImGui::TextDisabled("%.1f km x %.1f km in %.0f m tiles; all of it in memory would be %.1f GB.", s.gen.tilesX * km, s.gen.tilesZ * km,
		                    static_cast<double>(geo.tileM), tiles * static_cast<double>(HE::landscapeGeometryBudget(geo, 0.0f).tileBytes) / (1024.0 * 1024.0 * 1024.0));
	}

	ImGui::SeparatorText("Sculpt and Paint");
	ImGui::TextDisabled("The brushes are in the Landscape mode (viewport toolbar): Sculpt, Paint, Foliage and Water work on the tiles there.");

	ImGui::SeparatorText("Migrate");
	const Entity terrain = migrationSource(*ctx.world, entity);
	if (terrain == entt::null)
		ImGui::TextDisabled("No Terrain in this scene.");
	else
	{
		const auto* name = reg.try_get<NameComponent>(terrain);
		const auto& tc = reg.get<TerrainComponent>(terrain);
		ImGui::TextDisabled("Terrain: %s (%.0f x %.0f m)", name ? name->name.c_str() : "Terrain", static_cast<double>(tc.sizeX), static_cast<double>(tc.sizeZ));
	}
	ImGui::BeginDisabled(terrain == entt::null);
	if (EditorWidgets::button("Migrate Terrain to Tiles"))
	{
		const std::string why = startMigrate(*ctx.world, entity, s.outField);
		if (!why.empty()) { s.status = why; s.statusError = true; }
	}
	ImGui::EndDisabled();

	ImGui::SeparatorText("Import");
	Row::dragFloat("Metres per Pixel##tlwi", &s.imp.metersPerPixel, 0.1f, 0.01f, 1000.0f, "%.2f m");
	Row::dragFloat("Import Height Min##tlwi", &s.imp.heightMinM, 1.0f, -20000.0f, 20000.0f, "%.1f m");
	Row::dragFloat("Import Height Range##tlwi", &s.imp.heightRangeM, 10.0f, 1.0f, 40000.0f, "%.0f m");
	EditorWidgets::checkbox("Flip File Rows##tlwi", &s.imp.flipFileRows);
	EditorWidgets::checkbox("Paint Layers from Shape##tlwi", &s.imp.paintFromShape);
	if (EditorWidgets::button("Import Height Map File...")) openDialog(ctx, 3);
	ImGui::SameLine();
	if (EditorWidgets::button("Import Tiled Height Map Folder...")) openDialog(ctx, 4);
	ImGui::EndDisabled();

	if (busy)
	{
		const size_t total = s.job.total(), done = s.job.done();
		char overlay[64];
		std::snprintf(overlay, sizeof overlay, "%zu / %zu tiles", done, total);
		ImGui::ProgressBar(total ? static_cast<float>(done) / static_cast<float>(total) : 0.0f, ImVec2(-FLT_MIN, 0.0f), overlay);
		if (EditorWidgets::dangerButton("Cancel Build")) s.job.cancel();
	}
	if (!s.status.empty())
	{
		if (s.statusError) ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "%s", s.status.c_str());
		else ImGui::TextDisabled("%s", s.status.c_str());
	}

	// The far image: what the ground beyond the tile atlas is drawn from, baked here as the export bakes it
	// (LandscapeFarBake.h), on a worker; Preferences decides whether it runs by itself.
	using FS = LandscapeFarBake::TileState;
	const FS fs = LandscapeFarBake::tileState();
	if (fs != FS::NoWorld)
	{
		ImGui::SeparatorText("Far Image");
		ImGui::TextDisabled("%s", fs == FS::Baking   ? "Baking on a worker; the editor goes on meanwhile."
		                        : fs == FS::UpToDate ? "Up to date with the edited tiles."
		                        : fs == FS::Stale    ? "Tiles changed since the last bake; the far ground shows the older image."
		                                             : "Not baked in the editor yet; the far ground shows the pack's image.");
		const int mode = ctx.editorConfig.LandscapeFarBake;
		ImGui::BeginDisabled(mode == 0 || fs == FS::Baking);
		if (EditorWidgets::button("Bake Far Image##tlfar")) LandscapeFarBake::bakeTileWorld(ctx);
		ImGui::EndDisabled();
		ImGui::TextDisabled("%s", mode == 0 ? "Off in Preferences: only the export bakes it."
		                        : mode == 2 ? "Automatic: it bakes again a few seconds after the last edit."
		                                    : "Manual: bake again after edits (Automatic is in Preferences).");
		if (!LandscapeFarBake::tileSummary().empty()) ImGui::TextDisabled("%s", LandscapeFarBake::tileSummary().c_str());
	}
}
#else
void drawSection(AppContext&, Entity, const std::function<void()>&) {}
#endif

// ── Sculpt and paint on the tiles ────────────────────────────────────────────────────────────────────────�
// The brushes are the single landscape's own (TerrainSculpt, TerrainPaint); what they work on is the region terrain an
// HE::LandscapeEditSession hands out for the tiles under the cursor, and every dab is written back at once (LandscapeEdit.h).
namespace
{
struct EditState : Brush
{
	HE::LandscapeRuntime* runtime = nullptr;
	HE::LandscapeEditSource* editsOf = nullptr;                // what `session` was made for: a reopened pack is another overlay
	std::unique_ptr<HE::LandscapeEditSession> session;
	uint32_t sessionEpoch = 0;                                 // counts the sessions made: a reopened or rebuilt pack is another
	int   tool = 0;                                            // kToolNames; -1 = no brush (the Setup tab, no pack)
	bool  stroke = false;
	float flattenTo = 0.0f;
	glm::dvec3 rampFrom{ 0.0 };
	glm::dvec3 mountainEndWS{ 0.0 };                           // the drag's far point so far (absolute): growMountain reads it against rampFrom
	const HE::LandscapeWaterTable* standInOf = nullptr;      // waterStandIn: the table the stand-in was made from ...
	HE::LandscapeWaterTable standInWas;                         // ... and its rows then
	HE::water::brush::Stroke waterStroke;                      // Water: the stroke in progress (one body)
	HE::UUID stampTexture;                                   // Stamp: the heightmap the next placed stamp gets
	float stampHeight = 100.0f;
	int   stampChannel = 0;                                    // 0 red .. 3 alpha, 4 luminance (LandscapeStampComponent::channel)
	std::string status;
	bool  statusError = false;
};
EditState& es() { static EditState s; return s; }

// The session of the runtime's present overlay, or null when there is nothing to edit.
HE::LandscapeEditSession* sessionNow()
{
	EditState& e = es();
	HE::LandscapeEditSource* edits = e.runtime && e.runtime->active() ? e.runtime->edits() : nullptr;
	if (edits != e.editsOf)
	{
		e.session.reset();
		e.stroke = false;
		e.editsOf = edits;
		++e.sessionEpoch;   // places of the session before this one mean nothing to it (editPosition / moveEditTo)
		if (edits) e.session = std::make_unique<HE::LandscapeEditSession>(*e.runtime, *edits);
	}
	return e.session.get();
}
} // namespace

// The lake actions (HE::water::lake, the Spline tool's lake rows, To Lake) work on a tile world through the edit session: the
// region around the lake is the terrain they write, the session's commit puts it into the tiles and the water table. The
// editor has one tile runtime, so the landscape entity an action names is not looked at.
static void installLakeGround()
{
	HE::water::lake::TileGround g;
	g.acquire = [](HorizonWorld&, Entity, double x, double z, double radius, glm::dvec3& centre) -> TerrainComponent* {
		// Not while the game plays in the editor: the session writes the pack's edits, which stopping play does not take back.
		HE::LandscapeEditSession* s = s_playing ? nullptr : sessionNow();
		if (!s || !s->focus(x, z, radius)) return nullptr;
		centre = s->centre();
		return &s->terrain();
	};
	g.commit = [](HorizonWorld&, Entity) {
		if (HE::LandscapeEditSession* s = sessionNow()) s->commit();
	};
	g.table = [](HorizonWorld&, Entity, const HE::LandscapeWaterTable*& table, glm::dvec2& sizeM) {
		EditState& e = es();
		HE::LandscapeEditSource* edits = e.runtime && e.runtime->active() ? e.runtime->edits() : nullptr;
		if (!edits) return false;
		table = edits->water();
		sizeM = glm::dvec2(edits->tilesX(), edits->tilesZ()) * static_cast<double>(edits->geometry().tileM);
		return true;
	};
	g.locate = [](HorizonWorld&, Entity, uint16_t body, double& x, double& z, double& radius) {
		EditState& e = es();
		const auto region = e.runtime ? e.runtime->waterRegion() : nullptr;
		if (!region) return false;
		for (const HE::LandscapeWaterSheet& sheet : region->sheets)
		{
			if (sheet.body != body) continue;
			// The sheet's cell box in the region's field (terrain-local: the field spans the terrain around its centre).
			if (!region->terrain || region->terrain->water.res == 0) return false;
			const TerrainComponent& tc = *region->terrain;
			const double cx = tc.sizeX / static_cast<double>(tc.water.res), cz = tc.sizeZ / static_cast<double>(tc.water.res);
			const HE::water::CellRect& c = sheet.surface.cells;
			const double x0 = c.x0 * cx - tc.sizeX * 0.5, x1 = (c.x1 + 1) * cx - tc.sizeX * 0.5;
			const double z0 = c.z0 * cz - tc.sizeZ * 0.5, z1 = (c.z1 + 1) * cz - tc.sizeZ * 0.5;
			x = region->centre.x + (x0 + x1) * 0.5;
			z = region->centre.z + (z0 + z1) * 0.5;
			radius = 0.5 * std::sqrt((x1 - x0) * (x1 - x0) + (z1 - z0) * (z1 - z0));
			return true;
		}
		return false;
	};
	HE::water::lake::setTileGround(std::move(g));
}

void setRuntime(HE::LandscapeRuntime* runtime)
{
	EditState& e = es();
	e.session.reset();
	e.editsOf = nullptr;
	e.stroke = false;
	e.runtime = runtime;
	if (runtime) runtime->setEditable(true);
	if (runtime) installLakeGround(); else HE::water::lake::setTileGround({});
}

void setPlaying(bool playing) { s_playing = playing; }
void setTool(int tool) { es().tool = tool; }
Brush& brush() { return es(); }

bool paintLake(double absX, double absZ, float radius)
{
	HE::LandscapeEditSession* session = sessionNow();
	if (!session || !session->focus(absX, absZ, radius * 1.5f)) return false;
	namespace WB = HE::water::brush;
	WB::Params wp;
	wp.radius = radius;
	wp.falloff = radius * 0.25f;
	wp.levelOffset = 4.0f;
	wp.dig = true;
	wp.digDepth = 6.0f;
	const float lx = static_cast<float>(absX - session->centre().x), lz = static_cast<float>(absZ - session->centre().z);
	WB::Stroke stroke;
	session->beginStroke();
	WB::begin(stroke, session->terrain(), lx, lz, wp);
	uint32_t cells = 0;
	for (int i = 0; i < 6 && stroke.active; ++i) cells += WB::dab(stroke, session->terrain(), lx, lz, wp).cells;
	WB::end(stroke, session->terrain());
	session->endStroke();
	return cells > 0;
}

bool editsUnsaved()
{
	const EditState& e = es();
	return e.runtime && e.runtime->active() && e.runtime->edits() && e.runtime->edits()->dirty();
}

std::string saveEdits()
{
	EditState& e = es();
	if (!e.runtime || !e.runtime->active() || !e.runtime->edits() || e.runtime->packFile().empty()) return {};
	if (e.session && e.stroke) { e.session->endStroke(); e.stroke = false; }
	if (!e.runtime->edits()->dirty()) return {};
	std::string err;
	return e.runtime->edits()->save(HE::landscapeEditsFile(e.runtime->packFile()), &err) ? std::string() : err;
}

// A job over every tile of the open pack (Fill With Layer, the foliage masks' resets, drying water nobody owns): the pack is
// written again beside itself with the edits and `change` in it, on the build thread, and opened again like a rebuilt pack.
// The edits are saved first and the thread reads them from their file (an overlay of its own: the editor's is the main
// thread's); once they are in the pack the file goes. `table` replaces the water table (null: as it is).
// Not undoable: the session and its history end with the pack that is replaced.
std::string startPackJob(HorizonWorld& world, const char* label, HE::LandscapeTileChange change, const HE::LandscapeWaterTable* table,
                         std::function<void(HorizonWorld&)> done)
{
	EditState& e = es();
	if (!e.runtime || !e.runtime->active() || !e.runtime->edits() || e.runtime->packFile().empty()) return "The tile landscape has no pack open.";
	if (st().job.running()) return "A build is already running.";
	Entity target = entt::null;
	for (auto ent : world.registry().view<LandscapeWorldComponent>()) { target = ent; break; }
	if (const std::string why = saveEdits(); !why.empty()) return "The edits could not be saved first: " + why;
	const std::string pack = e.runtime->packFile().string();
	const bool ownTable = table != nullptr || e.runtime->edits()->waterEdited();
	const HE::LandscapeWaterTable water = table ? *table : e.runtime->edits()->water() ? *e.runtime->edits()->water() : HE::LandscapeWaterTable{};
	const std::string why = begin(world, target, world.registry().get<LandscapeWorldComponent>(target).pack, Kind::PackJob, label,
	             [pack, change = std::move(change), water, ownTable](const HE::LandscapeBuildOptions& o) {
		HE::LandscapeBuildResult r;
		const auto t0 = std::chrono::steady_clock::now();
		const fs::path editsFile = HE::landscapeEditsFile(pack);
		{
			auto base = HE::LandscapePackSource::open(pack, &r.error);
			if (!base) return r;
			r.tilesX = base->tilesX();
			r.tilesZ = base->tilesZ();
			base->heightRange(r.heightMinM, r.heightScaleM);
			const uint64_t worldId = base->identity();
			HE::LandscapeEditSource edits(std::move(base));
			edits.setWorldId(worldId);
			edits.loadFile(editsFile);
			if (ownTable) edits.setWaterTable(water);
			size_t done = 0;
			const bool ok = HE::landscapePackBakeEdits(pack, edits, &r.error, change, [&](size_t d, size_t total) {
				done = d;
				return !o.progress || o.progress(d, total);
			});
			r.cancelled = !ok && r.error == "cancelled";
			if (!ok) return r;
			r.tilesWritten = done + 1;
		}
		std::error_code ec;
		fs::remove(editsFile, ec);   // they are the pack's tiles now
		r.packBytes = static_cast<uint64_t>(fs::file_size(pack, ec));
		r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		r.ok = true;
		return r;
	});
	if (why.empty()) st().afterJob = std::move(done);
	return why;
}

#ifdef HE_IMGUI_ENABLED
namespace
{
const char* const kToolNames[] = { "Raise", "Lower", "Smooth", "Flatten", "Paint Layer", "Roughen", "Ramp", "Mountain", "Stamp", "Foliage Mask", "Water" };

} // namespace

bool hasTileWorld(HorizonWorld& world) { return !world.registry().view<LandscapeWorldComponent>().empty(); }

// The Landscape mode's panel for a tile world (TerrainTools::renderPanel draws the tab strip and calls this): the mode's five
// tabs, each arming its brush. `tab`: 0 Sculpt, 1 Paint, 2 Foliage, 3 Water, 4 Setup (no brush).
// A tile world's water table as a stand-in terrain: its rows as bodies, the field's settings, no ground and no cells. The single
// landscape's water panels (TerrainTools::drawWaterBodies, the Spline tool's lake rows) read and write it like a terrain's own
// field; waterStandInDone puts what they changed back into the table as one step of the session. An action that wrote the table
// itself in between (To Lake commits through the lake layer) is left alone: every write makes a new table, so the pointer tells.
bool waterStandIn(TerrainComponent& tc)
{
	EditState& e = es();
	if (!sessionNow()) return false;
	e.standInOf = e.runtime->edits()->water();
	e.standInWas = e.standInOf ? *e.standInOf : HE::LandscapeWaterTable{};
	tc = TerrainComponent{};
	tc.sizeX = tc.sizeZ = 1.0f;   // the field's setters refuse a terrain without area
	tc.water.clipToGround = e.standInWas.clipToGround;
	tc.water.shoreOvershoot = e.standInWas.shoreOvershoot;
	tc.water.tessellation = e.standInWas.tessellation;
	for (const HE::LandscapeWaterBody& row : e.standInWas.bodies) tc.water.bodies.push_back(HE::landscapeBodyFromTable(row, 0.0, 0.0));
	return true;
}

void waterStandInDone(const TerrainComponent& tc)
{
	EditState& e = es();
	HE::LandscapeEditSession* session = sessionNow();
	if (!session || e.runtime->edits()->water() != e.standInOf) return;
	HE::LandscapeWaterTable after = e.standInWas;
	after.clipToGround = tc.water.clipToGround;
	after.shoreOvershoot = tc.water.shoreOvershoot;
	after.tessellation = tc.water.tessellation;
	bool changed = after.clipToGround != e.standInWas.clipToGround || after.shoreOvershoot != e.standInWas.shoreOvershoot
	               || after.tessellation != e.standInWas.tessellation;
	// A row that leaves the table leaves its cells in the tiles without an owner: they draw no water and their id is not given
	// out again (LandscapeWaterTable::nextId). Clear All Water dries them with a job over every tile (drawTileWaterBodies).
	for (auto it = after.bodies.begin(); it != after.bodies.end();)
	{
		const HE::water::Body* b = tc.water.findBody(it->id);
		if (!b) { it = after.bodies.erase(it); changed = true; continue; }
		const HE::LandscapeWaterBody was = *it;
		HE::landscapeBodyToTable(*b, 0.0, 0.0, *it);
		if (!b->polygon.empty()) it->polygon = was.polygon;   // the panels only ever drop an outline (Detach); keep the doubles
		changed = changed || !HE::landscapeWaterBodyEq(was, *it);
		++it;
	}
	if (changed) session->setWaterTable(std::move(after));
}

// The Water tab's bodies on a tile world: the single landscape's panel over the stand-in.
// The weight layer the tile world's material calls "Water" (the auto landscape materials' river-bed pebbles, Thema 329), -1
// without one. By name, not channel, so a custom material that declares such a layer works too.
static int tileWaterLayer(AppContext& ctx)
{
	for (auto ent : ctx.world->registry().view<LandscapeWorldComponent>())
	{
		const auto* mc = ctx.world->registry().try_get<MaterialComponent>(ent);
		const MaterialAsset* m = mc && ctx.contentManager && mc->materialAssetId != HE::UUID{} ? ctx.contentManager->getMaterial(mc->materialAssetId) : nullptr;
		if (!m) return -1;
		for (size_t i = 0; i < m->graphLayerNames.size() && i < static_cast<size_t>(kTerrainMaxLayers); ++i)
		{
			const std::string& n = m->graphLayerNames[i];
			if (n.size() == 5 && std::equal(n.begin(), n.end(), "water", [](char a, char b) { return (a | 32) == b; })) return static_cast<int>(i);
		}
		return -1;
	}
	return -1;
}

static void drawTileWaterBodies(AppContext& ctx)
{
	if (!ctx.world) return;
	const auto worlds = ctx.world->registry().view<LandscapeWorldComponent>();
	TerrainComponent tc;
	if (worlds.empty() || !waterStandIn(tc)) return;
	const bool had = !tc.water.bodies.empty();
	TerrainTools::drawWaterBodies(ctx, tc, worlds.front(), true);
	waterStandInDone(tc);
	// Clear All Water: the table is empty now, the cells are in every tile of the pack. A job dries them.
	if (had && tc.water.bodies.empty())
	{
		const HE::LandscapeWaterTable* now = es().runtime->edits()->water();
		const std::string why = startPackJob(*ctx.world, "Clearing the water", HE::landscapeDryOwnerlessWaterChange({}), now);
		es().status = why;
		es().statusError = !why.empty();
	}
}

// What a job's start said ("" = it runs): shown under the tab like a save's result.
static void packJobSaid(const std::string& why)
{
	EditState& e = es();
	e.status = why;
	e.statusError = !why.empty();
}

void drawModeTab(AppContext& ctx, int tab)
{
	EditState& e = es();
	HE::Ed::Help::Scope helpScope("Tile Landscape");
	HE::LandscapeEditSession* session = sessionNow();
	if (!session)
	{
		e.tool = -1;
		ImGui::TextDisabled("The tile landscape has no pack open yet. Make or choose one in its Details section (select the landscape entity).");
		return;
	}
	if (st().job.running())
	{
		// The pack is being written again: the brushes wait (brushInViewport), and so do the rows.
		ImGui::TextDisabled("%s: %zu of %zu tiles. The brushes are back when it is done.", st().job.label().c_str(), st().job.done(), st().job.total());
		return;
	}
	// Sculpt's own tools, in kToolNames' numbering (4 Paint Layer, 9 Foliage Mask and 10 Water are the other tabs).
	static const char* const kSculptNames[] = { "Raise", "Lower", "Smooth", "Flatten", "Roughen", "Ramp", "Mountain", "Stamp" };
	static const int kSculptTools[] = { 0, 1, 2, 3, 5, 6, 7, 8 };
	static int sculptPick = 0;
	if (tab == 0)
	{
		Row::combo("Tile Brush##tlwe", &sculptPick, kSculptNames, 8);
		e.tool = kSculptTools[std::clamp(sculptPick, 0, 7)];
	}
	else e.tool = tab == 1 ? 4 : tab == 2 ? 9 : tab == 3 ? 10 : -1;
	// The world's group mix, for the region the brush works on (LandscapeWorldComponent::mixBaseGroup).
	int mixBase = -1;
	for (auto ent : ctx.world->registry().view<LandscapeWorldComponent>()) { mixBase = ctx.world->registry().get<LandscapeWorldComponent>(ent).mixBaseGroup; break; }
	session->setMixBaseGroup(mixBase);
	if (tab == 1 && mixBase >= 0)
	{
		static const char* const kGroupNames[] = { HE::kAutoLandscapeGroups[0].name, HE::kAutoLandscapeGroups[1].name, HE::kAutoLandscapeGroups[2].name,
		                                           HE::kAutoLandscapeGroups[3].name };
		e.group = std::clamp(e.group, 0, 3);
		Row::combo("Paint Group##tlwe", &e.group, kGroupNames, 4);
	}
	if (tab == 2)
	{
		// The landscape's foliage layers (its entity's Foliage component): each has a mask of its own in the tiles.
		std::vector<std::string> names{ "All Layers" };
		for (auto [ent, lwc, fol] : ctx.world->registry().view<LandscapeWorldComponent, FoliageComponent>().each())
		{
			for (const FoliageLayer& l : fol.layers) names.push_back(l.name.empty() ? "Layer " + std::to_string(names.size()) : l.name);
			break;
		}
		std::vector<const char*> items;
		for (const std::string& n : names) items.push_back(n.c_str());
		int pick = std::clamp(e.foliageLayer + 1, 0, static_cast<int>(items.size()) - 1);
		Row::combo("Foliage Layer##tlwe", &pick, items.data(), static_cast<int>(items.size()));
		e.foliageLayer = pick - 1;
		Row::sliderFloat("Foliage Target Density##tlwe", &e.foliageTarget, 0.0f, 1.0f);
		// The layers themselves (add one, its mesh, material and density): the single landscape's rows, on this entity. Their
		// pick and the brush's go together; "All Layers" above stays the brush's alone.
		for (auto land : ctx.world->registry().view<LandscapeWorldComponent>())
		{
			auto* folc = ctx.world->registry().try_get<FoliageComponent>(land);
			if (folc && e.foliageLayer >= 0) folc->activeLayer = e.foliageLayer;
			const int before = folc ? static_cast<int>(folc->activeIndex()) : -1;
			TerrainTools::foliageLayerRows(ctx, land);
			folc = ctx.world->registry().try_get<FoliageComponent>(land);
			if (folc && static_cast<int>(folc->activeIndex()) != before) e.foliageLayer = static_cast<int>(folc->activeIndex());
			break;
		}
		ImGui::TextDisabled("The brush pulls the foliage toward the target density (0 thins it out); hold Ctrl to let it grow back fully.");
		// The picked layer's mask over the whole world (All Layers: the one mask of all of them): jobs over every tile.
		FoliageComponent* folOf = nullptr;
		FoliageLayer* picked = nullptr;
		for (auto [ent, lwc, fol] : ctx.world->registry().view<LandscapeWorldComponent, FoliageComponent>().each())
		{
			folOf = &fol;
			if (e.foliageLayer >= 0 && e.foliageLayer < static_cast<int>(fol.layers.size())) picked = &fol.layers[static_cast<size_t>(e.foliageLayer)];
			break;
		}
		if (EditorWidgets::button("Erase Foliage Everywhere##tlwe"))
		{
			// A layer that was never painted gets its mask id here, as the brush's first stroke gives it one.
			const uint8_t id = picked ? folOf->takeMaskId(*picked) : uint8_t{ 0 };
			if (picked && id == 0) packJobSaid("This scene has used up its 255 foliage masks.");
			else packJobSaid(startPackJob(*ctx.world, "Erasing the foliage mask", HE::landscapeFoliageMaskChange(id, 0), nullptr));
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(picked && picked->maskId == 0);   // never painted: nothing to reset
		if (EditorWidgets::button("Reset Foliage Mask##tlwe"))
			packJobSaid(startPackJob(*ctx.world, "Resetting the foliage mask", HE::landscapeFoliageMaskChange(picked ? picked->maskId : uint8_t{ 0 }, -1), nullptr));
		ImGui::EndDisabled();
	}
	if (tab == 3) ImGui::TextDisabled("The brush paints water at the level of the ground where the stroke begins; hold Ctrl to erase.");
	if (tab == 4)
	{
		ImGui::TextDisabled("The pack, streaming, the far image and making a new pack are in the landscape entity's Details section.");
		for (auto [land, lw] : ctx.world->registry().view<LandscapeWorldComponent>().each())
		{
			// The group the landscape is: the one its mix started from, else its material's, else (no material) the component's.
			auto* mc = ctx.world->registry().try_get<MaterialComponent>(land);
			const bool hasMat = mc && mc->materialAssetId != HE::UUID{};
			const int group = lw.groupMix() ? lw.mixBaseGroup : hasMat ? HE::autoLandscapeGroupOfMaterial(mc->materialAssetId) : lw.textureGroup;
			TerrainTools::applyGroupMeshesRow(ctx, land, group);
			TerrainTools::foliageSetRows(ctx, land, hasMat && ctx.contentManager ? ctx.contentManager->getMaterial(mc->materialAssetId) : nullptr);

			// Mixed texture groups: the shares are in every tile, so the switch is a job; the scene (the component's base group
			// and the mix material) changes when the pack is written.
			bool mix = lw.groupMix();
			ImGui::BeginDisabled(group < 0 || group >= HE::kAutoLandscapeGroupCount || e.runtime->edits()->geometry().channels != 12);
			if (EditorWidgets::checkbox("Mix Texture Groups##tlwe", &mix))
			{
				const int base = mix ? group : -1;
				const int back = std::clamp(lw.mixBaseGroup, 0, HE::kAutoLandscapeGroupCount - 1);
				ContentManager* content = ctx.contentManager;
				packJobSaid(startPackJob(*ctx.world, mix ? "Mixing the texture groups" : "Taking the group mix away", HE::landscapeGroupMixChange(base), nullptr,
				                         [land = land, base, back, content](HorizonWorld& w) {
					auto& reg = w.registry();
					if (!reg.valid(land) || !reg.all_of<LandscapeWorldComponent>(land)) return;
					reg.get<LandscapeWorldComponent>(land).mixBaseGroup = base;
					const HE::AutoLandscapeGroup& g = HE::kAutoLandscapeGroups[base >= 0 ? base : back];
					if (content) content->loadAsset(base >= 0 ? HE::kAutoLandscapeMixMaterialPath : g.materialPath);
					auto& m = reg.get_or_emplace<MaterialComponent>(land);
					m.materialAssetId = base >= 0 ? HE::kAutoLandscapeMixMaterialId : g.materialId;
					m.dirty = true;
				}));
			}
			ImGui::EndDisabled();
			break;
		}
	}
	if (e.tool == 10)
	{
		EditorWidgets::checkbox("Erase Water##tlwe", &e.waterErase);
		EditorWidgets::checkbox("Water Level from Ground##tlwe", &e.waterLevelFromGround);
		if (e.waterLevelFromGround) Row::dragFloat("Water Level Offset##tlwe", &e.waterLevelOffset, 0.05f, -50.0f, 50.0f, "%.2f m");
		else Row::dragFloat("Water Level##tlwe", &e.waterLevel, 0.1f, -20000.0f, 20000.0f, "%.1f m");
		EditorWidgets::checkbox("Dig Water Bed##tlwe", &e.waterDig);
		if (e.waterDig)
		{
			Row::dragFloat("Water Depth##tlwe", &e.waterDepth, 0.1f, 0.1f, 200.0f, "%.1f m");
			Row::dragFloat("Water Bed Slope##tlwe", &e.waterBedSlope, 0.01f, 0.01f, 5.0f, "%.2f");
			Row::sliderFloat("Water Bed Roughness##tlwe", &e.waterBedRoughness, 0.0f, 1.0f);
		}
		EditorWidgets::checkbox("Close Water Bed on Erase##tlwe", &e.waterCloseBed);
		EditorWidgets::checkbox("Water Flow From Slope##tlwe", &e.waterFlowFromSlope);
		EditorWidgets::checkbox("Water Follows Slope##tlwe", &e.waterFollowSlope);
		const bool hasWaterLayer = tileWaterLayer(ctx) >= 0;
		ImGui::BeginDisabled(!hasWaterLayer);
		EditorWidgets::checkbox("Paint Pebbles##tlwe", &e.waterPebbles);
		ImGui::EndDisabled();
		if (!hasWaterLayer) ImGui::TextDisabled("The landscape's material has no Water layer.");
		drawTileWaterBodies(ctx);
	}
	if (e.tool >= 0)
	{
		Row::dragFloat("Brush Radius##tlwe", &e.radius, 0.5f, 1.0f, 800.0f, "%.1f m");
		Row::dragFloat("Brush Falloff##tlwe", &e.falloff, 0.5f, 0.0f, 400.0f, "%.1f m");
		Row::dragFloat("Brush Strength##tlwe", &e.strength, 0.01f, 0.01f, 5.0f, "%.2f");
		ImGui::TextDisabled("[ and ] resize the brush over the viewport (Shift: the falloff). Ctrl+Z takes a stroke back.");
	}
	if (e.tool == 4)
	{
		// The layers by the names the landscape's material gives them (its Landscape Layer Blend node, in weightmap order), the four
		// role layers by their texture group's names (Forest Floor, Roots ...); a material without names leaves the twelve numbers.
		std::vector<std::string> names;
		for (auto ent : ctx.world->registry().view<LandscapeWorldComponent>())
		{
			const auto* mc = ctx.world->registry().try_get<MaterialComponent>(ent);
			const MaterialAsset* mat = mc && ctx.contentManager && mc->materialAssetId != HE::UUID{} ? ctx.contentManager->getMaterial(mc->materialAssetId) : nullptr;
			if (mat) names = mat->graphLayerNames;
			if (const int group = mc ? HE::autoLandscapeGroupOfMaterial(mc->materialAssetId) : -1; group >= 0)
				for (int r = 0; r < HE::kAutoLandscapeRoleCount && r + 1 < static_cast<int>(names.size()); ++r)
					names[static_cast<size_t>(r + 1)] = HE::kAutoLandscapeGroups[group].roleLabels[r];
			break;
		}
		if (names.empty())
			for (int i = 0; i < 12; ++i) names.push_back("Layer " + std::to_string(i));
		if (names.size() > 12) names.resize(12);
		std::vector<const char*> items;
		for (const std::string& n : names) items.push_back(n.c_str());
		e.layer = std::clamp(e.layer, 0, static_cast<int>(items.size()) - 1);
		Row::combo("Paint Layer##tlwe", &e.layer, items.data(), static_cast<int>(items.size()));
		// Every tile of the world: a job, not a stroke (startPackJob).
		ImGui::BeginDisabled(mixBase >= 0 && e.layer >= 8);   // a mixed world's layers 8-11 are the groups' shares
		if (EditorWidgets::button("Fill World With Layer##tlwe"))
			packJobSaid(startPackJob(*ctx.world, "Filling the world with the layer", HE::landscapeFillLayerChange(e.layer, mixBase >= 0), nullptr));
		ImGui::EndDisabled();
	}
	if (e.tool == 7)
	{
		static const char* const kShapes[] = { "Circle", "Rectangle" };
		Row::combo("Mountain Shape##tlwe", &e.mountainShape, kShapes, 2);
		Row::dragFloat("Mountain Height##tlwe", &e.mountainHeight, 1.0f, -2000.0f, 2000.0f, "%.0f m");
		Row::inputInt("Mountain Seed##tlwe", &e.mountainSeed);
		if (EditorWidgets::button("New Mountain Seed##tlwe")) e.mountainSeed = static_cast<int>(std::random_device{}() & 0x7FFFFFFF);
		Row::sliderFloat("Mountain Ridges##tlwe", &e.mountainRidges, 0.0f, 1.0f);
		Row::sliderFloat("Mountain Erosion##tlwe", &e.mountainErosion, 0.0f, 1.0f);
		Row::sliderInt("Mountain Terraces##tlwe", &e.mountainTerraces, 0, 32);
		Row::sliderInt("Mountain Paths##tlwe", &e.mountainPaths, 0, 8);
		if (e.mountainPaths > 0)
		{
			Row::dragFloat("Mountain Path Width##tlwe", &e.mountainPathWidth, 0.1f, 0.5f, 100.0f, "%.1f m");
			EditorWidgets::checkbox("Mountain Path Splines##tlwe", &e.mountainSplines);
		}
	}
	if (e.tool == 8)
	{
		EditorWidgets::assetDropSlot(ctx, "Stamp Heightmap", e.stampTexture, HE::AssetType::Texture,
		                             "tlwestamp", "(none — drop a texture here)", "texture", true);
		// A file keeps 16 bits (65 536 height steps); a texture asset has 8 (256). The file wins when both are set.
		Row::inputText("Stamp Heightmap File##tlwe", &st().stampToolFile);
		if (EditorWidgets::button("Browse Heightmap...##tlwe")) browseStampFile(ctx, entt::null);
		ImGui::SameLine();
		if (EditorWidgets::button("Edit Heightmap...##tlwe")) HE::StampHeightmap::requestEdit(st().stampToolFile);   // the Stamp Heightmap tab
		static const char* const kStampChannels[] = { "Red", "Green", "Blue", "Alpha", "Luminance" };
		Row::combo("Stamp Channel##tlwe", &e.stampChannel, kStampChannels, 5);
		Row::dragFloat("Stamp Height##tlwe", &e.stampHeight, 1.0f, -5000.0f, 5000.0f, "%.0f m");
		ImGui::TextDisabled("A click places a Landscape Stamp entity. Move, turn or scale it in the Scene mode to shift the stamp.");
	}
	ImGui::BeginDisabled(!editsUnsaved());
	if (EditorWidgets::button("Save Tile Edits##tlwe"))
	{
		e.status = saveEdits();
		e.statusError = !e.status.empty();
		if (!e.statusError) e.status = "Edits saved beside the pack.";
	}
	ImGui::EndDisabled();
	const size_t edited = e.runtime->edits()->editedKeys().size();
	// Heights are 16 bit: a change below half a step is lost when a dab is written back, so say how large a step is.
	const double stepCm = static_cast<double>(session->params().heightScaleM) / 65535.0 * 100.0;
	ImGui::TextDisabled("%zu edited tile(s)%s. One height step is %.1f cm.", edited, editsUnsaved() ? ", not saved" : "", stepCm);
	if (!e.status.empty())
	{
		if (e.statusError) ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "%s", e.status.c_str());
		else ImGui::TextDisabled("%s", e.status.c_str());
	}
}

// The ground's height from the runtime's window coarse world (always in memory, 32 m), read at the nearest place inside the
// window; `inside` says whether (x, z) was one. The runtime's render window, not the source's whole coarse world: a world
// larger than the window has no whole one. False before the runtime has a window.
static bool coarseHeightAt(const HE::LandscapeRuntime& rt, const HE::LandscapeTileTerrainParams& params, double x, double z, double& out, bool* inside)
{
	const HE::LandscapeCoarseWorld* coarse = rt.windowCoarse();
	if (!coarse || !coarse->valid()) return false;
	const double cornerX = rt.windowTile().x * static_cast<double>(coarse->tileM), cornerZ = rt.windowTile().z * static_cast<double>(coarse->tileM);
	const HE::LandscapeGrid16& g = coarse->heights[0];
	const double cell = coarse->cellM(0);
	const double ux = (x - cornerX) / cell, uz = (z - cornerZ) / cell;
	if (inside) *inside = ux >= 0.0 && uz >= 0.0 && ux <= g.w - 1 && uz <= g.h - 1;
	const double fx = std::clamp(ux, 0.0, static_cast<double>(g.w - 1)), fz = std::clamp(uz, 0.0, static_cast<double>(g.h - 1));
	const int x0 = std::min(static_cast<int>(fx), g.w - 2), z0 = std::min(static_cast<int>(fz), g.h - 2);
	const double tx = fx - x0, tz = fz - z0;
	const double h = (g.at(x0, z0) * (1 - tx) + g.at(x0 + 1, z0) * tx) * (1 - tz) + (g.at(x0, z0 + 1) * (1 - tx) + g.at(x0 + 1, z0 + 1) * tx) * tz;
	out = params.heightMinM + h / 65535.0 * params.heightScaleM;
	return true;
}

// The tile session's place in its strokes, for the editor's undo history (EditorUndo::setExternalState).
// The session's epoch rides in the upper half: an entry made before the pack was rebuilt or another one opened names a place in a
// session that is gone, and moving the present session there would redo or undo strokes that have nothing to do with it.
uint64_t editPosition()
{
	HE::LandscapeEditSession* s = sessionNow();
	return s ? (static_cast<uint64_t>(es().sessionEpoch) << 32) | (s->position() & 0xFFFFFFFFull) : 0;
}
void moveEditTo(uint64_t position)
{
	HE::LandscapeEditSession* s = sessionNow();
	if (s && static_cast<uint32_t>(position >> 32) == es().sessionEpoch) s->moveTo(position & 0xFFFFFFFFull);
}

HE::Ed::McpTileGround mcpTileGround(EditorUndo* undo, std::function<bool()> isPlaying)
{
	HE::Ed::McpTileGround g;
	g.playing = std::move(isPlaying);
	g.whyNot = []() -> std::string {
		if (buildRunning()) return "The tile landscape's pack is being written right now. Retry when the editor's progress bar is gone; this is a wait, not a refusal.";
		if (!sessionNow()) return "The tile landscape has no open pack (none made yet, or the component is switched off), so there is no ground to read or edit.";
		return {};
	};
	g.extent = [](glm::dvec2& sizeM, float& minM, float& maxM) {
		HE::LandscapeEditSession* s = sessionNow();
		if (!s) return false;
		const HE::LandscapeEditSource& edits = *es().runtime->edits();
		sizeM = glm::dvec2(edits.tilesX(), edits.tilesZ()) * static_cast<double>(edits.geometry().tileM);
		minM = s->params().heightMinM;
		maxM = s->params().heightMinM + s->params().heightScaleM;
		return true;
	};
	g.region = [](HorizonWorld& world, double x, double z, double radius, glm::dvec3& centre) -> TerrainComponent* {
		HE::LandscapeEditSession* s = sessionNow();
		if (!s) return nullptr;
		// The world's group mix, as the mode's own brush sets it (drawModeTab): a region made without it would paint over the share layers.
		for (auto ent : world.registry().view<LandscapeWorldComponent>()) { s->setMixBaseGroup(world.registry().get<LandscapeWorldComponent>(ent).mixBaseGroup); break; }
		if (!s->focus(x, z, radius)) return nullptr;
		centre = s->centre();
		return &s->terrain();
	};
	g.step = [undo](const char* label, const std::function<void()>& edit) {
		HE::LandscapeEditSession* s = sessionNow();
		if (!s) return;
		EditState& e = es();
		if (e.stroke) { s->endStroke(); e.stroke = false; }   // a human's stroke still open: it is its own step
		if (undo) undo->snapshotNow(label);
		s->beginStroke();
		edit();
		s->commit();
		s->endStroke();
	};
	g.heightAt = [](double x, double z, float& outM, bool& exact) {
		HE::LandscapeEditSession* s = sessionNow();
		if (!s) return false;
		exact = s->hasRegion() && s->heightAt(x, z, outM);
		if (exact) return true;
		double h = 0.0;
		bool inside = false;
		if (!coarseHeightAt(*es().runtime, s->params(), x, z, h, &inside) || !inside) return false;
		outM = static_cast<float>(h);
		return true;
	};
	return g;
}

// Mountain: grows once, when the drag ends, in the circle from where it started (e.rampFrom) to where it let go
// (e.mountainEndWS) — "drag from the centre out to the rim", like the single landscape's Circle shape. One call, one undo
// step (already taken when the drag began, with every other stroke here).
static void growMountain(AppContext& ctx, EditState& e)
{
	HE::LandscapeEditSession* session = e.session.get();
	// Circle: the press is the centre, the release the rim. Rectangle: the two are opposite corners.
	const glm::dvec3 delta = e.mountainEndWS - e.rampFrom;
	const bool rect = e.mountainShape == 1;
	const glm::dvec3 mid = rect ? 0.5 * (e.rampFrom + e.mountainEndWS) : e.rampFrom;
	const double circle = std::sqrt(delta.x * delta.x + delta.z * delta.z);
	const double rx = rect ? std::abs(delta.x) * 0.5 : circle, rz = rect ? std::abs(delta.z) * 0.5 : circle;
	if (std::min(rx, rz) < 1.0) return;   // a click, not a drag: grows nothing, as on the single landscape
	if (!session->focus(mid.x, mid.z, std::max(rx, rz)))
	{
		e.status = "That area is too large for one Mountain (try a smaller drag).";
		e.statusError = true;
		return;
	}
	TerrainGenerate::Area area;
	area.centerX = static_cast<float>(mid.x - session->centre().x);
	area.centerZ = static_cast<float>(mid.z - session->centre().z);
	area.radiusX = static_cast<float>(rx);
	area.radiusZ = static_cast<float>(rz);
	TerrainGenerate::Params mp;
	mp.maxHeight = e.mountainHeight;
	mp.falloff = e.falloff;
	mp.seed = static_cast<uint32_t>(e.mountainSeed);   // the shown seed: the same drag with the same seed is the same mountain
	e.mountainSeed = (e.mountainSeed + 1) & 0x7FFFFFFF; // and the next one differs unless the seed is typed back
	mp.ridges = e.mountainRidges;
	mp.erosion = e.mountainErosion;
	mp.terraces = e.mountainTerraces;
	mp.paths = e.mountainPaths;
	mp.pathWidth = e.mountainPathWidth;
	const TerrainGenerate::Result res = TerrainGenerate::mountain(session->terrain(), area, mp);
	session->commit();
	// Its paths as spline entities (the session's heights are absolute metres, its x / z relative to its centre): scene
	// content, in the stroke's own undo step (taken before anything changed).
	if (e.mountainSplines && !res.paths.empty())
	{
		const glm::dvec3 origin = ctx.world->origin();
		for (const std::vector<TerrainGenerate::PathPoint>& line : res.paths)
		{
			std::vector<glm::vec3> pts;
			pts.reserve(line.size());
			for (const TerrainGenerate::PathPoint& pt : line)
				pts.push_back(glm::vec3(glm::dvec3(session->centre().x + pt.x, pt.y, session->centre().z + pt.z) - origin));
			SplineEdit::createFromPoints(*ctx.world, pts, "Mountain Path");
		}
	}
}

void brushInViewport(AppContext& ctx, const RenderWorld& sceneSnapshot, const ImVec2& rectMin, const ImVec2& rectMax,
                     bool navigating, bool viewportHovered, float dt)
{
	EditState& e = es();
	// Only in the Landscape mode, like the single landscape's brushes: there the viewport gives the left button to a brush (no picking,
	// no gizmo, no deselect), in every other mode the same click selects.
	// The mode IS the switch (the "Edit Tiles" box is gone, topic 355 step 8); the Setup tab has no brush (e.tool < 0).
	// A scene that still has its single landscape beside the tile world (after Migrate Terrain to Tiles) is the single landscape's
	// in this mode: its panel is shown and its brush has the click, so this one stays out (one click, one brush).
	const bool tilesTurn = e.tool >= 0 && ctx.world && ctx.editorConfig.mode == EditorMode::Landscape
	                    && ctx.world->registry().view<TerrainComponent>().empty();
	// A build replaces the pack under the session: a stroke painted meanwhile would be lost with it.
	HE::LandscapeEditSession* session = tilesTurn && !st().job.running() ? sessionNow() : nullptr;
	ImGuiIO& io = ImGui::GetIO();
	const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left) && !io.KeyAlt;
	// The button came up, or the brush went away under a stroke: close it, whatever else this frame does. Mountain grows
	// here, on the release, instead of dab by dab like the other brushes.
	if (e.stroke && (!session || !down))
	{
		if (e.session && e.tool == 7 && e.session->hasRegion()) growMountain(ctx, e);
		if (e.session && e.waterStroke.active && e.session->hasRegion()) HE::water::brush::end(e.waterStroke, e.session->terrain());
		e.waterStroke = HE::water::brush::Stroke{};
		if (e.session) e.session->endStroke();
		e.stroke = false;
	}
	if (!session || navigating) return;
	// [ and ] resize the brush from the keyboard (Shift: the falloff), as on the single landscape: over the viewport, not while typing.
	if (viewportHovered && !io.WantTextInput)
	{
		const bool grow = ImGui::IsKeyPressed(ImGuiKey_RightBracket, true), shrink = ImGui::IsKeyPressed(ImGuiKey_LeftBracket, true);
		if (grow || shrink)
		{
			float& v = io.KeyShift ? e.falloff : e.radius;
			v = grow ? v * 1.1f + 0.05f : v / 1.1f - 0.05f;
			v = io.KeyShift ? std::clamp(v, 0.0f, 400.0f) : std::clamp(v, 1.0f, 800.0f);
		}
	}

	// The mouse ray in absolute metres (the snapshot's camera is relative to the world's floating origin).
	const ImVec2 mouse = ImGui::GetMousePos();
	if (mouse.x < rectMin.x || mouse.x > rectMax.x || mouse.y < rectMin.y || mouse.y > rectMax.y) return;
	const glm::dvec3 origin = ctx.world->origin();
	const glm::mat4 VP = sceneSnapshot.camera.projection * sceneSnapshot.camera.view;
	const glm::dmat4 invVP = glm::inverse(glm::dmat4(VP));
	const double u = (mouse.x - rectMin.x) / (rectMax.x - rectMin.x), v = (mouse.y - rectMin.y) / (rectMax.y - rectMin.y);
	glm::dvec4 a = invVP * glm::dvec4(2.0 * u - 1.0, 1.0 - 2.0 * v, -1.0, 1.0), b = invVP * glm::dvec4(2.0 * u - 1.0, 1.0 - 2.0 * v, 1.0, 1.0);
	const glm::dvec3 ro = glm::dvec3(a) / a.w + origin, rd = glm::normalize(glm::dvec3(b) / b.w - glm::dvec3(a) / a.w);

	// Where it meets the ground: marched on the coarse world (always in memory, 32 m), then refined on the tiles under it.
	// The runtime's render window, not the source's whole coarse world: a world larger than the window has no whole one.
	double unusedH = 0.0;
	if (!coarseHeightAt(*e.runtime, session->params(), 0.0, 0.0, unusedH, nullptr)) return;
	const auto coarseH = [&](double x, double z) {
		double h = 0.0;
		coarseHeightAt(*e.runtime, session->params(), x, z, h, nullptr);
		return h;
	};
	double t = 0.0, tPrev = 0.0;
	bool hit = false;
	for (; t < 30000.0; tPrev = t, t += std::max(8.0, t * 0.01))
	{
		const glm::dvec3 p = ro + rd * t;
		if (p.y <= coarseH(p.x, p.z)) { hit = t > 0.0; break; }
	}
	if (!hit) return;
	const float reach = e.radius + e.falloff;
	const auto groundH = [&](double x, double z) {
		float h = 0.0f;
		return session->heightAt(x, z, h) ? static_cast<double>(h) : coarseH(x, z);
	};
	glm::dvec3 p = ro + rd * t;
	const bool focused = session->focus(p.x, p.z, reach);
	for (int i = 0; i < 16; ++i)   // bisect between the last point above the ground and the first below it
	{
		const double mid = 0.5 * (tPrev + t);
		const glm::dvec3 q = ro + rd * mid;
		if (q.y <= groundH(q.x, q.z)) t = mid; else tPrev = mid;
	}
	p = ro + rd * t;
	// A stamp is an entity, not an edit of the region: it needs no editing region and may be larger than one.
	const bool usable = e.tool == 8 || (focused && session->focus(p.x, p.z, reach));

	// The cursor: the inner and the outer ring on the ground; red when no editing region holds a brush this large here.
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const auto project = [&](const glm::dvec3& w, ImVec2& out) {
		glm::vec4 clip = VP * glm::vec4(glm::vec3(w - origin), 1.0f);
		if (clip.w <= 0.0f) return false;
		clip /= clip.w;
		out = ImVec2(rectMin.x + (clip.x * 0.5f + 0.5f) * (rectMax.x - rectMin.x), rectMin.y + (0.5f - clip.y * 0.5f) * (rectMax.y - rectMin.y));
		return true;
	};
	for (int ring = 0; ring < 2; ++ring)
	{
		const double r = ring == 0 ? e.radius : reach;
		const ImU32 col = !usable ? IM_COL32(255, 110, 90, 220) : ring == 0 ? IM_COL32(255, 255, 255, 210) : IM_COL32(180, 180, 180, 120);
		ImVec2 prev{};
		bool prevOk = false;
		for (int i = 0; i <= 48; ++i)
		{
			const double ang = 6.283185307179586 * i / 48.0;
			const double x = p.x + r * std::cos(ang), z = p.z + r * std::sin(ang);
			ImVec2 cur{};
			const bool ok = project({ x, groundH(x, z), z }, cur);
			if (ok && prevOk) dl->AddLine(prev, cur, col, ring == 0 ? 1.5f : 1.0f);
			prev = cur;
			prevOk = ok;
		}
	}
	if (e.tool == 8)
	{
		// Stamp: a click puts a stamp ENTITY on the ground under the cursor (LandscapeStampComponent); the heightmap is laid over the
		// tiles by LandscapeStampSync and follows the entity when it is moved afterwards. Nothing of the ground is written.
		if (viewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt)
		{
			if (ctx.undoSys) ctx.undoSys->snapshotNow("Place Landscape Stamp");
			const Entity ent = ctx.world->createEntity("Landscape Stamp");
			auto& reg = ctx.world->registry();
			TransformComponent& tf = reg.get_or_emplace<TransformComponent>(ent);
			tf.position = glm::vec3(p - origin);
			tf.dirty = true;
			LandscapeStampComponent sc;
			sc.textureId = e.stampTexture;
			sc.heightmapFile = st().stampToolFile;
			sc.channel = e.stampChannel;
			sc.sizeM = 2.0f * reach;
			sc.heightM = e.stampHeight;
			sc.falloff = reach > 0.0f ? std::clamp(e.falloff / reach, 0.0f, 1.0f) : 0.0f;
			reg.emplace<LandscapeStampComponent>(ent, sc);
			ctx.selection.set(ent);
		}
		return;
	}
	if (!usable || !viewportHovered || !down) return;

	// The dab. Local space is the region terrain's: centred on the session's centre.
	if (!e.stroke)
	{
		// One step of the editor's history a stroke (EditorUndo::setExternalState keeps the session's place with it): Ctrl+Z takes
		// the stroke back like any other edit, and the mountain's path splines are in the same step.
		static const char* const kStrokeLabels[] = { "Sculpt Landscape", "Sculpt Landscape", "Sculpt Landscape", "Sculpt Landscape", "Paint Landscape",
		                                              "Sculpt Landscape", "Sculpt Landscape", "Generate Mountain", "Place Landscape Stamp", "Paint Foliage",
		                                              "Paint Water" };
		if (ctx.undoSys) ctx.undoSys->snapshotNow(e.tool == 10 && e.waterErase != io.KeyCtrl ? "Erase Water" : kStrokeLabels[std::clamp(e.tool, 0, 10)]);
		session->beginStroke();
		e.stroke = true;
		e.flattenTo = static_cast<float>(groundH(p.x, p.z));
		e.rampFrom = p;         // Ramp: from where the button went down (absolute), at the ground's height there
		e.mountainEndWS = p;    // Mountain: the drag starts here too (a plain click then grows nothing, see growMountain)
	}
	TerrainComponent& tc = session->terrain();
	const float lx = static_cast<float>(p.x - session->centre().x), lz = static_cast<float>(p.z - session->centre().z);
	if (e.tool == 7)
	{
		// Mountain marks the area on press (e.rampFrom, set above) and grows it on release (growMountain, called from the
		// stroke-end block above): "drag from the centre out to the rim", not a click. Holding the button just follows the
		// drag's far point; nothing on the ground moves until it is let go.
		e.mountainEndWS = p;
		// The area so far, on the ground: what growMountain will fill when the button comes up.
		const bool rect = e.mountainShape == 1;
		const glm::dvec3 d = p - e.rampFrom, mid = rect ? 0.5 * (p + e.rampFrom) : e.rampFrom;
		const double circle = std::sqrt(d.x * d.x + d.z * d.z);
		const double rx = rect ? std::abs(d.x) * 0.5 : circle, rz = rect ? std::abs(d.z) * 0.5 : circle;
		ImVec2 prev{};
		bool prevOk = false;
		for (int i = 0; i <= 64; ++i)
		{
			const double ang = 6.283185307179586 * i / 64.0;
			const double x = mid.x + rx * std::cos(ang), z = mid.z + rz * std::sin(ang);
			ImVec2 cur{};
			const bool ok = project({ x, groundH(x, z), z }, cur);
			if (ok && prevOk) dl->AddLine(prev, cur, IM_COL32(255, 220, 120, 230), 2.0f);
			prev = cur;
			prevOk = ok;
		}
		return;
	}
	const bool invert = io.KeyCtrl;   // Ctrl turns Raise and Lower around, as it does in the Landscape mode
	switch (e.tool)
	{
	case 0: case 1:
		TerrainSculpt::apply(tc, lx, lz, (e.tool == 0) != invert ? TerrainSculpt::Op::Raise : TerrainSculpt::Op::Lower, e.radius, e.falloff, e.strength * dt * 20.0f);
		break;
	case 2: TerrainSculpt::apply(tc, lx, lz, TerrainSculpt::Op::Smooth, e.radius, e.falloff, std::clamp(e.strength * dt * 6.0f, 0.0f, 1.0f)); break;
	case 3: TerrainSculpt::apply(tc, lx, lz, TerrainSculpt::Op::Set, e.radius, e.falloff, e.flattenTo); break;
	case 6:
		// Toward the straight line from the stroke's start to the cursor, as the Landscape mode's Ramp does. The part of the corridor
		// outside the editing region (a ramp longer than the region) is left alone.
		TerrainSculpt::ramp(tc, static_cast<float>(e.rampFrom.x - session->centre().x), static_cast<float>(e.rampFrom.z - session->centre().z), e.flattenTo,
		                    lx, lz, static_cast<float>(groundH(p.x, p.z)), e.radius, e.falloff, std::clamp(e.strength * dt * 6.0f, 0.0f, 1.0f));
		break;
	case 5: TerrainSculpt::apply(tc, lx, lz, TerrainSculpt::Op::Roughen, e.radius, e.falloff, e.strength * dt * 20.0f); break;   // the op's stable per-vertex hash, as far as Raise would lift
	case 10:
	{
		// Water: the single landscape's water brush on the region. One stroke writes one body: the water under its first point, else
		// a new lake at the ground's height there plus a little. Ctrl erases. The session writes cells and bodies back (commit).
		namespace WB = HE::water::brush;
		WB::Params wp;
		wp.radius = e.radius;
		wp.falloff = e.falloff;
		wp.amount = std::clamp(e.strength * dt * 6.0f, 0.0f, 1.0f);
		wp.erase = e.waterErase != invert;
		wp.levelFromGround = e.waterLevelFromGround;
		wp.level = e.waterLevel;   // the region terrain's heights are absolute metres
		wp.levelOffset = e.waterLevelOffset;
		wp.dig = e.waterDig;
		wp.digDepth = e.waterDepth;
		wp.bedSlope = e.waterBedSlope;
		wp.bedRoughness = e.waterBedRoughness;
		wp.closeBed = e.waterCloseBed;
		wp.autoFlow = e.waterFlowFromSlope;
		wp.followSlope = e.waterFollowSlope;
		if (e.waterPebbles)
		{
			// The pebbles go on the material's Water layer, of the Paint tab's group on a mixed world.
			wp.pebbleLayer = tileWaterLayer(ctx);
			wp.pebbleGroup = tc.groupMix ? std::clamp(e.group, 0, 3) : -1;
		}
		if (!e.waterStroke.active) WB::begin(e.waterStroke, tc, lx, lz, wp);
		if (e.waterStroke.active) WB::dab(e.waterStroke, tc, lx, lz, wp);
		break;
	}
	case 9:
	{
		// Foliage: the single landscape's density brush. On one layer's own mask in the tiles (the landscape entity's
		// FoliageComponent, the layer picked in the tab; its mask id is given out at its first stroke), or with "All Layers" on the
		// one mask every layer shares. Pulls toward the target density (0 by default: thins out); Ctrl grows back.
		const float amount = std::clamp(e.strength * dt * 6.0f, 0.0f, 1.0f);
		HE::LandscapeFoliageMask* own = nullptr;
		if (e.foliageLayer >= 0)
			for (auto [ent, lwc, fol] : ctx.world->registry().view<LandscapeWorldComponent, FoliageComponent>().each())
			{
				if (e.foliageLayer < static_cast<int>(fol.layers.size()))
					own = session->foliageMask(fol.takeMaskId(fol.layers[static_cast<size_t>(e.foliageLayer)]));
				break;
			}
		FoliageLayer mask;
		if (own)
		{
			mask.maskRes = own->side;
			mask.densityMask = std::move(own->density);
			FoliagePaint::paint(mask, tc, lx, lz, e.radius, e.falloff, amount, invert ? 1.0f : e.foliageTarget);
			own->density = std::move(mask.densityMask);
			break;
		}
		mask.maskRes = session->foliageRes();
		mask.densityMask = std::move(session->foliageDensity());
		FoliagePaint::paint(mask, tc, lx, lz, e.radius, e.falloff, amount, invert ? 1.0f : e.foliageTarget);
		session->foliageDensity() = std::move(mask.densityMask);
		break;
	}
	default:
		// Paint: the layer, and on a world with mixed texture groups the layer OF the picked group (its share moves with it).
		TerrainPaint::paintInGroup(tc, lx, lz, std::clamp(e.layer, 0, 11), tc.groupMix ? std::clamp(e.group, 0, 3) : -1, e.radius, e.falloff,
		                           std::clamp(e.strength * dt * 6.0f, 0.0f, 1.0f));
		break;
	}
	session->commit();
}
#else
void brushInViewport(AppContext&, const RenderWorld&, const ImVec2&, const ImVec2&, bool, bool, float) {}
#endif

} // namespace LandscapeWorldTools
