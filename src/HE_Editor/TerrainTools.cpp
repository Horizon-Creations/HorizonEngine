#include "TerrainTools.h"
#include "EditorToolbar.h"   // shared toolbar strip

#include <cstdio>
#include "EditorApplication.h"           // AppContext
#include "EditorHelp.h"                  // "New Landscape/" and "Landscape/" scopes
#include "EditorWidgets.h"               // asset drop slot + WrapText (text wraps, never runs off)
#include "NotificationStore.h"           // failures go to the footer bell, not to red text
#include "LandscapeFarBake.h"            // Setup ▸ Far Landscape
#include "LandscapeWorldTools.h"         // Setup ▸ Tile World (the conversion)
#include <HorizonScene/Components/LandscapeWorldComponent.h>   // Create Landscape makes a tile world
#include <HorizonScene/HorizonScene.h>
#include <HorizonScene/TerrainPaint.h>   // landscape layer brush
#include <HorizonScene/FoliagePaint.h>   // foliage density-mask brush
#include <HorizonScene/TerrainHeightmap.h> // greyscale heightmap → heights
#include <HorizonScene/TerrainGenerate.h>  // Mountain: a formation grown in a dragged area
#include "SplineEdit.h"                    // Mountain: its paths as spline entities
#include <HorizonScene/WaterBrush.h>       // Water: a stroke into the landscape's water field
#include <HorizonScene/WaterLake.h>        // Water: "To Lake" on a painted pond
#include <HorizonRendering/RenderWorld.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>   // texture groups (Thema 233)
#include <HorizonScene/LayerMeshPresets.h>        // the group's layer meshes (Thema 233 step 4)
#include <Types/Enums.h>
#include <Diagnostics/Logger.h>
#include <glm/gtc/type_ptr.hpp>
#include <SDL3/SDL_dialog.h>             // "Import Heightmap File…"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cstdarg>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <random>                        // Mountain's "New Seed"
#include <string>
#include <unordered_map>
#include <vector>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#endif

namespace TerrainTools
{

// Landscape sculpt tool state (shared between the panel and viewport)
enum class TerrainTool { Raise, Lower, Smooth, Flatten, Ramp, Roughen, Mountain };
static TerrainTool s_terrainTool     = TerrainTool::Raise;
// Landscape PAINT mode: the same brush writes layer weights instead of heights.
// The paintable layers come from the assigned material's Landscape Layer Blend
// node (MaterialAsset::graphLayerNames) — the material defines what a layer is.
static bool        s_landscapePaint  = false;
static int         s_paintLayer      = 0;
// Which texture group a Paint stroke leans the texel toward (Thema 233): an
// AutoLandscapeGroupId. Only meaningful while the terrain mixes groups
// (TerrainComponent::groupMix); otherwise the stroke is a plain layer paint.
static int         s_activeGroup = 0;
// Landscape FOLIAGE mode: the same brush paints a foliage layer's density
// mask (FoliageLayer::densityMask) — Grow raises it toward the target
// density, Erase pulls it to 0, which is how an exclusion area (a yard, a
// road, a lake) is made. The layers live in the terrain entity's own
// FoliageComponent; the brush paints the active one (activeLayer, shared with
// Details), and FoliageSystem re-scatters it on the next tick, so a stroke
// shows up under the cursor straight away.
static bool        s_landscapeFoliage = false;
// The Setup tab: material, heightmap, resolutions, resets. While it is open the brush is
// off - a click in the viewport must not sculpt just because the user is reading a form.
static bool        s_landscapeSetup   = false;
static bool        s_foliageErase     = false;
static float       s_foliageTarget    = 1.0f;   // Grow paints toward this fraction of Density
// Landscape WATER mode (Thema 174 Schritt 7): the same brush writes the
// landscape's water field (HE::water, TerrainComponent::water) — the model the
// lake tool shares — instead of heights. What a stroke means (which body it
// paints into, at which level, the eraser, the optional dig) lives in
// HE::water::brush; this file owns the cursor, the pacing and the undo step.
static bool        s_landscapeWater   = false;
static bool        s_waterErase       = false;  // the tab's Paint | Erase; Ctrl inverts it
static bool        s_waterFromGround  = true;   // level = the ground under the first point + offset
static float       s_waterLevel       = 0.0f;   // ... or this number (terrain-local Y)
static float       s_waterOffset      = 0.3f;   // above the ground at the first point
static bool        s_waterDig         = true;   // also dig a bed under the water (a pond without one is all shore, see the help)
static float       s_waterDigDepth    = 2.0f;   // Max Depth: the bed never goes deeper below the level
static float       s_waterBedSlope    = HE::water::kDefaultBedSlope;   // metres of depth per metre from the shore
static float       s_waterBedRough    = 0.2f;   // Bed Roughness, 0..1
static bool        s_waterCloseBed    = true;   // the eraser gives the dug ground back under the water it dries
static bool        s_waterFollow      = true;   // the default: water lies on the ground, runs down slopes, fills hollows, falls off edges (Params::followSlope)
static bool        s_waterAutoFlow    = false;  // painted water runs downhill (Body::flowAuto), see the help
static HE::water::brush::Stroke s_waterStroke;  // the stroke under the button, if any (ids, never entities)
static int         s_waterResEdit     = 0;      // the grid slider's pending value
static bool        s_waterResEditing  = false;
static std::string s_waterNote;                 // what the last "To Lake" said
static float       s_brushRadius     = 10.0f;  // inner full-strength radius (m)
static float       s_falloffRadius   = 5.0f;   // transition width — strength falls linearly to 0
static float       s_brushStrength   = 5.0f;
// Layer painting has its own strength: 0..1, the share of a texel the selected layer takes
// per stroke step at 60 Hz. 1 = the layer is taken over completely at once.
static float       s_paintStrength   = 1.0f;
static bool        s_brushWasDown    = false;   // tracks LMB edge for undo
// Layer painting: where the last dab of the running stroke landed (terrain-local), so a
// frame can fill the way from there to the pointer.
static float       s_paintLastX      = 0.0f;
static float       s_paintLastZ      = 0.0f;
static bool        s_paintHaveLast   = false;
// Stroke-scoped state, captured on the LMB-down edge (see the sculpt block):
static float       s_flattenTarget   = 0.0f;    // Flatten: height to pull toward
static glm::vec3   s_rampStartWS{};             // Ramp: world-space start of the gradient
static float       s_rampStartH      = 0.0f;    // Ramp: terrain height at the start point
static bool        s_rampValid       = false;   // Ramp: a start point was captured this stroke
// Mountain is an AREA tool, not a brush: the drag marks the area (corner to
// corner for a rectangle, centre to rim for a circle) and the formation is
// grown once, when the button comes up — TerrainGenerate::mountain does the
// work. Radius/Falloff/Strength above do not apply to it; it has its own form.
enum class MountainShape { Rectangle, Circle };
static MountainShape           s_mountainShape = MountainShape::Rectangle;
// Max Height, Falloff, Roughness, Octaves, Frequency, Seed, and the Shape and Paths rows. The tool starts with ridges and
// some erosion on (a mountain, not a noise bump); TerrainGenerate's own defaults stay the plain shape for scripts and old calls.
static TerrainGenerate::Params s_mountain = [] { TerrainGenerate::Params p; p.ridges = 0.6f; p.erosion = 0.4f; return p; }();
static bool        s_mountainSplines = true;    // Mountain: every path it cuts also becomes a spline entity
static glm::vec3   s_areaStartWS{};             // Mountain: world-space point where the drag began
static glm::vec3   s_areaEndWS{};               // Mountain: last ground point the drag reached
static bool        s_areaValid       = false;   // Mountain: the drag began on the ground

// ── The creation form's own choices ───────────────────────────────────────────
// What the new landscape starts from besides size and noise: its material, and a
// heightmap to shape it from the first frame. Transient like the rest of the form
// (they are not part of the saved scene until Create is pressed).
static HE::UUID          s_newMaterial;                 // zero = the engine's default terrain material
static HE::UUID          s_newHeightmapTex;             // a texture asset, or ...
static std::string       s_newHeightmapFile;            // ... a file off the disk (16-bit PNG, .r16)
static bool              s_newHmFlipZ    = false;
static bool              s_newHmAdoptRes = false;
static bool              s_createFormFramed = false;    // the camera was put on the create grid this visit
// The file dialog's result slot for the form (separate from the Heightmap block's, which
// belongs to an existing landscape). SDL calls back from the dialog, this frame or later.
static std::string       s_newPickPath;
static std::atomic<bool> s_newPickReady { false };

namespace
{
#ifdef HE_IMGUI_ENABLED
	// A swatch colour for a paint layer, from its NAME: the material names its layers
	// (Grass, Dirt, Rock, ...) and nothing else about them reaches the panel, so the
	// well-known names get the colour a person expects and anything else a stable hue.
	ImU32 layerColour(const std::string& name)
	{
		std::string n;
		n.reserve(name.size());
		for (char c : name) n += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
		if (has("auto"))                                 return IM_COL32(120, 150, 110, 255);
		if (has("grass") || has("gras") || has("moss"))  return IM_COL32( 90, 154,  69, 255);
		if (has("dirt") || has("mud") || has("soil"))    return IM_COL32(138, 106,  71, 255);
		if (has("rock") || has("stone") || has("cliff")) return IM_COL32(122, 127, 136, 255);
		if (has("snow") || has("ice"))                   return IM_COL32(222, 232, 245, 255);
		if (has("puddle") || has("water") || has("wet")) return IM_COL32( 74, 127, 168, 255);
		if (has("sand") || has("beach"))                 return IM_COL32(214, 190, 130, 255);
		uint32_t h = 2166136261u;
		for (char c : n) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
		float r, g, b;
		ImGui::ColorConvertHSVtoRGB(static_cast<float>(h % 360u) / 360.0f, 0.45f, 0.75f, r, g, b);
		return IM_COL32(static_cast<int>(r * 255), static_cast<int>(g * 255), static_cast<int>(b * 255), 255);
	}


	// ── The panel's own controls ─────────────────────────────────────────────
	// ImGui has no segmented control, no section rule with a caption and no
	// label-left slider row, and the Landscape panel is built from those three. They
	// are drawn here from what ImGui does have - InvisibleButton for the hit box, the
	// draw list for the look, SliderFloat/DragFloat/InputInt for the values - so every
	// one is still an ordinary ImGui item with an id the tests and the help system can
	// find.

	std::string upperCase(const char* s)
	{
		std::string out;
		out.reserve(std::strlen(s));
		for (; *s; ++s) out += static_cast<char>(std::toupper(static_cast<unsigned char>(*s)));
		return out;
	}

	// "LAYER ──────────": a small dim caption and a rule that runs to the right edge.
	void sectionLabel(const char* text)
	{
		ImGui::Spacing();
		ImDrawList*  dl = ImGui::GetWindowDrawList();
		const ImVec2 p  = ImGui::GetCursorScreenPos();
		const float  w  = ImGui::GetContentRegionAvail().x;
		const std::string t = upperCase(text);
		const ImVec2 ts = ImGui::CalcTextSize(t.c_str());
		dl->AddText(p, ImGui::GetColorU32(ImGuiCol_TextDisabled), t.c_str());
		const float y = std::floor(p.y + ts.y * 0.5f);
		dl->AddLine(ImVec2(p.x + ts.x + 8.0f, y), ImVec2(p.x + w, y),
		            ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
		ImGui::Dummy(ImVec2(w, ts.y + 2.0f));
	}

	struct SegCell
	{
		const char* id;        // the ImGui id, "##..."
		const char* label;
		const char* help;      // help-table key, or null
		const char* tip;       // shown when the cell is greyed out (help entries are not)
		bool        enabled = true;
	};

	// A row of equal cells on one rounded well, the active one filled: a choice between
	// a few things, drawn as one control rather than as separate buttons. `perRow` cells
	// per line; a short last line stretches its cells across the width. Returns the
	// index that was clicked this frame, or -1.
	int segmented(const SegCell* cells, int n, int perRow, int active)
	{
		ImDrawList*  dl  = ImGui::GetWindowDrawList();
		const ImVec2 p0  = ImGui::GetCursorScreenPos();
		const float  w   = ImGui::GetContentRegionAvail().x;
		const float  pad = 2.0f, gap = 2.0f, cellH = ImGui::GetFrameHeight();
		const int    rows = (n + perRow - 1) / perRow;
		const float  wellH = rows * cellH + (rows - 1) * gap + 2.0f * pad;
		dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + wellH), ImGui::GetColorU32(ImGuiCol_FrameBg), 6.0f);

		int clicked = -1;
		for (int i = 0; i < n; ++i)
		{
			const int r = i / perRow, c = i % perRow;
			const int inRow = std::min(perRow, n - r * perRow);
			const float cw  = (w - 2.0f * pad - (inRow - 1) * gap) / static_cast<float>(inRow);
			const ImVec2 a(p0.x + pad + c * (cw + gap), p0.y + pad + r * (cellH + gap));
			ImGui::SetCursorScreenPos(a);
			const bool pressed = ImGui::InvisibleButton(cells[i].id, ImVec2(cw, cellH));
			const bool hov     = ImGui::IsItemHovered();
			const bool on      = i == active;
			const ImVec2 b(a.x + cw, a.y + cellH);
			if (on)
				dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_ButtonActive), 4.0f);
			else if (hov && cells[i].enabled)
				dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_ButtonHovered), 4.0f);
			const ImVec2 ts = ImGui::CalcTextSize(cells[i].label);
			const ImU32 tcol = !cells[i].enabled ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
			                                     : ImGui::GetColorU32(ImGuiCol_Text);
			dl->AddText(ImVec2(std::floor(a.x + (cw - ts.x) * 0.5f), std::floor(a.y + (cellH - ts.y) * 0.5f)),
			            tcol, cells[i].label);
			if (cells[i].enabled)
			{
				if (cells[i].help) EditorWidgets::helpForKey(cells[i].help);
			}
			else if (hov && cells[i].tip)
				ImGui::SetTooltip("%s", cells[i].tip);
			if (pressed && cells[i].enabled) clicked = i;
		}
		ImGui::SetCursorScreenPos(p0);
		ImGui::Dummy(ImVec2(w, wellH));
		return clicked;
	}

	// Bind the terrain to texture group `g`: its landscape material goes into the
	// terrain's MaterialComponent, nothing else is touched (the weightmap is shared by
	// every group). The engine material is loaded first, by path, because the Content
	// Browser is not the only way to reach it. No-op on the group the terrain already has.
	void assignTextureGroup(AppContext& ctx, MaterialComponent& tmat, const HE::AutoLandscapeGroup& g)
	{
		if (tmat.materialAssetId == g.materialId) return;
		if (ctx.contentManager) ctx.contentManager->loadAsset(g.materialPath);
		if (ctx.undoSys) ctx.undoSys->snapshotNow("Texture Group");
		tmat.materialAssetId = g.materialId;
		tmat.dirty = true;   // TerrainSystem pushes it to the chunks
		if (ctx.renderer) ctx.renderer->InvalidateMaterial(g.materialId);
	}

	// The group a terrain is: its material's, or with the mix on the one it was before (the material
	// is the mix material then and names none). -1 for a custom material.
	int terrainGroup(const TerrainComponent& tc, const MaterialComponent& mat)
	{
		if (tc.groupMix) return tc.baseGroup;
		return HE::autoLandscapeGroupOfMaterial(mat.materialAssetId);
	}

	// Mix on: the terrain draws with the mix material, which reads all four groups' shares; off:
	// back to its group's own. One undo snapshot, taken by the caller before it changes the terrain.
	void bindMixMaterial(AppContext& ctx, MaterialComponent& tmat, const TerrainComponent& tc)
	{
		const HE::UUID target = tc.groupMix
			? HE::kAutoLandscapeMixMaterialId
			: HE::kAutoLandscapeGroups[std::clamp(tc.baseGroup, 0, HE::kAutoLandscapeGroupCount - 1)].materialId;
		if (tmat.materialAssetId == target) return;
		if (ctx.contentManager)
			ctx.contentManager->loadAsset(tc.groupMix ? HE::kAutoLandscapeMixMaterialPath
			                                          : HE::autoLandscapeGroup(static_cast<HE::AutoLandscapeGroupId>(
			                                                std::clamp(tc.baseGroup, 0, HE::kAutoLandscapeGroupCount - 1))).materialPath);
		tmat.materialAssetId = target;
		tmat.dirty = true;
		if (ctx.renderer) ctx.renderer->InvalidateMaterial(target);
	}

	// Give the terrain a foliage layer for every mesh kind of group `g` it does not scatter yet
	// (a layer counts as having the kind when its level-0 mesh is the kind's). Only ever adds:
	// the layers the author made or tuned stay as they are, and a layer without a mesh (the one
	// a new component starts with) is filled first, since it scatters nothing. The layers come
	// from the preset with the group's row, so rock stands where THAT group's material shows it.
	// Returns how many kinds were added.
	int applyGroupMeshes(AppContext& ctx, entt::registry& reg, entt::entity terrain, const HE::AutoLandscapeGroup& g)
	{
		const HE::LayerMeshSet set = HE::layerMeshKindsOfGroup(g.id);
		auto* folc = reg.try_get<FoliageComponent>(terrain);
		const auto has = [&](HE::LayerMeshKind k) {
			if (!folc) return false;
			for (const FoliageLayer& l : folc->layers) if (l.meshAssetId == HE::layerMeshLevel0(k)) return true;
			return false;
		};
		int missing = 0;
		for (int i = 0; i < set.count; ++i) missing += has(set.kinds[i]) ? 0 : 1;
		if (missing == 0) return 0;

		if (ctx.undoSys) ctx.undoSys->snapshotNow("Apply Group Meshes");
		if (!folc) folc = &reg.emplace<FoliageComponent>(terrain, FoliageComponent{});
		int added = 0;
		for (int i = 0; i < set.count; ++i)
		{
			const HE::LayerMeshKind kind = set.kinds[i];
			if (has(kind)) continue;
			FoliageLayer* layer = nullptr;
			for (FoliageLayer& l : folc->layers) if (l.meshAssetId == HE::UUID{}) { layer = &l; break; }
			if (!layer) layer = folc->addLayer();
			if (!layer) break;                                  // kMaxLayers: the rest stays unadded
			HE::applyLayerMeshPreset(*layer, kind, g.id);
			// The meshes are engine FILES that nothing loads on its own (see the Inspector's preset).
			for (int lv = 0; lv < HE::layerMeshLevelCount(kind) && ctx.contentManager; ++lv)
				if (!ctx.contentManager->ensureResident(HE::layerMeshLevelId(kind, lv))
				    && ctx.contentManager->loadAsset(HE::layerMeshLevelPath(kind, lv)) != HE::layerMeshLevelId(kind, lv))
					HE_LOG_WARN(Editor, "Foliage: the engine mesh %s is not available \xe2\x80\x94 the layer draws the fallback mesh",
					            HE::layerMeshLevelPath(kind, lv).c_str());
			++added;
		}
		return added;
	}

	// Materialize the LandscapeFoliageLayerAsset `set` (UUID `setId`) into the terrain's
	// foliage layers (design doc §4, Thema 327): one `FoliageLayer` per entry, tagged with
	// {setId, entry index} so a re-apply finds its own layers again. A tagged layer's
	// asset-owned fields (mesh, material, LODs, rules, density, scale, flags) are refreshed
	// every call; `seed`, `densityMask` and `visible` are the editor's own and are never
	// touched. A layer nobody tagged — hand-added, or from a different asset/entry — is
	// never read or written, so this never clobbers what the author tuned (the same
	// add-only promise `applyGroupMeshes` makes, plus update). Spawning itself stays
	// FoliageSystem's: this only sets the fields it already scatters from and flags the
	// layer dirty, so the next `FoliageSystem::update()` (not this call) does the actual
	// per-frame work — no placement work happens here. Returns how many entries were
	// added or refreshed.
	int applyFoliageSet(AppContext& ctx, entt::registry& reg, entt::entity terrain,
	                     HE::UUID setId, const LandscapeFoliageLayerAsset& set)
	{
		if (set.entries.empty()) return 0;
		auto* folc = reg.try_get<FoliageComponent>(terrain);

		if (ctx.undoSys) ctx.undoSys->snapshotNow("Apply Foliage");
		if (!folc) folc = &reg.emplace<FoliageComponent>(terrain, FoliageComponent{});

		int touched = 0;
		for (size_t i = 0; i < set.entries.size(); ++i)
		{
			const LandscapeFoliageEntry& e = set.entries[i];
			FoliageLayer* layer = nullptr;
			for (FoliageLayer& l : folc->layers)
				if (l.sourceAssetId == setId && l.sourceEntry == static_cast<int>(i)) { layer = &l; break; }
			if (!layer)
			{
				// Reuse an empty, untagged layer first (the one a fresh component starts
				// with), same precedent as applyGroupMeshes; otherwise grow the list. A
				// layer only qualifies as that pristine starter, never one the author
				// began hand-tuning (named it, painted a mask, set a rule, added a LOD)
				// before picking a mesh — meshAssetId=={} alone is not proof of that,
				// so every other sign of hand-tuning is checked too: the slope and
				// height rules, density, seed, scale range, draw/shadow distances,
				// bucket size, the shadow/AO switches, LOD hysteresis and visibility.
				// All compared bit for bit against FoliageLayer{}: this starter has
				// never been written, so there is nothing to be "close" to. This runs
				// before the write block below, which sets density/scale itself.
				const FoliageLayer pristine{};
				for (FoliageLayer& l : folc->layers)
					if (l.meshAssetId == HE::UUID{} && l.materialAssetId == HE::UUID{} &&
					    l.sourceAssetId == HE::UUID{} && l.name.empty() && l.densityMask.empty() &&
					    l.lods.empty() && l.weightLayer == -1 &&
					    l.slopeMin == pristine.slopeMin && l.slopeMax == pristine.slopeMax &&
					    l.heightMin == pristine.heightMin && l.heightMax == pristine.heightMax &&
					    l.density == pristine.density && l.seed == pristine.seed &&
					    l.minScale == pristine.minScale && l.maxScale == pristine.maxScale &&
					    l.drawDistance == pristine.drawDistance && l.bucketSize == pristine.bucketSize &&
					    l.castsShadow == pristine.castsShadow && l.contributesAO == pristine.contributesAO &&
					    l.shadowDistance == pristine.shadowDistance && l.lodHysteresis == pristine.lodHysteresis &&
					    l.visible == pristine.visible) { layer = &l; break; }
				if (!layer) layer = folc->addLayer();
				if (!layer) break;                                  // kMaxLayers: the rest stays unapplied
				layer->sourceAssetId = setId;
				layer->sourceEntry   = static_cast<int>(i);
			}

			// The asset is loaded leniently (ContentManager only logs
			// validateLandscapeFoliageLayer's problems, it never rejects or fixes them —
			// LandscapeFoliageLayerJson.cpp), so a hand-edited or stale file can still
			// carry a negative density, an inverted min/max or slope range, or an
			// unordered LOD list. Clamp every numeric field to what FoliageSystem and the
			// scatter actually expect instead of handing it garbage.
			auto positive = [](float v, float fallback) { return (std::isfinite(v) && v > 0.0f) ? v : fallback; };
			auto nonNeg    = [](float v, float fallback) { return (std::isfinite(v) && v >= 0.0f) ? v : fallback; };

			layer->name            = e.name;
			layer->meshAssetId     = e.meshAssetId;
			layer->materialAssetId = e.materialAssetId;
			{
				const float density = e.density * set.densityScale;   // a product: validate it, not the factors
				layer->density = (std::isfinite(density) && density > 0.0f) ? density : 0.0f;
			}
			{
				float minS = positive(e.minScale, FoliageLayer{}.minScale);
				float maxS = positive(e.maxScale, FoliageLayer{}.maxScale);
				if (minS > maxS) std::swap(minS, maxS);
				layer->minScale = minS;
				layer->maxScale = maxS;
			}
			layer->drawDistance    = positive(e.drawDistance, FoliageLayer{}.drawDistance);
			layer->bucketSize      = positive(e.bucketSize, FoliageLayer{}.bucketSize);
			layer->castsShadow     = e.castsShadow;
			layer->contributesAO   = e.contributesAO;
			layer->shadowDistance  = nonNeg(e.shadowDistance, 0.0f);
			layer->lodHysteresis   = nonNeg(e.lodHysteresis, 0.0f);
			{
				float slopeMin = std::isfinite(e.slopeMin) ? std::clamp(e.slopeMin, 0.0f, 1.0f) : 0.0f;
				float slopeMax = std::isfinite(e.slopeMax) ? std::clamp(e.slopeMax, 0.0f, 1.0f) : 1.0f;
				if (slopeMin > slopeMax) std::swap(slopeMin, slopeMax);
				layer->slopeMin = slopeMin;
				layer->slopeMax = slopeMax;
			}
			{
				float heightMin = std::isfinite(e.heightMin) ? e.heightMin : -FoliageLayer::kNoHeightLimit;
				float heightMax = std::isfinite(e.heightMax) ? e.heightMax :  FoliageLayer::kNoHeightLimit;
				if (heightMin > heightMax) std::swap(heightMin, heightMax);
				layer->heightMin = heightMin;
				layer->heightMax = heightMax;
			}
			// Out of range = no paint rule, the same leniency SceneSerializer gives a
			// hand-edited scene (a set authored against more terrain channels than this
			// landscape has).
			layer->weightLayer     = (e.paintLayer >= 0 && e.paintLayer < kTerrainMaxLayers) ? e.paintLayer : -1;
			layer->lods.clear();
			for (const LandscapeFoliageLod& lod : e.lods)
			{
				FoliageLod fl;
				fl.meshAssetId     = lod.meshAssetId;
				fl.materialAssetId = lod.materialAssetId;
				fl.distance        = nonNeg(lod.distance, 0.0f);
				fl.density         = std::isfinite(lod.density) ? std::clamp(lod.density, 0.0f, 1.0f) : 1.0f;
				layer->lods.push_back(fl);
			}
			// A level boundary only makes sense as a staircase out from the camera
			// (FoliageComponent.h's own description of what a LOD level is); an asset
			// entry's list is not guaranteed to arrive in that order.
			std::sort(layer->lods.begin(), layer->lods.end(),
			          [](const FoliageLod& a, const FoliageLod& b) { return a.distance < b.distance; });
			layer->dirty = true;   // mesh/density/rules changed → re-scatter

			// The entry's meshes and materials are project or EngineContent FILES like the
			// group presets' (§7: only fetched on Apply, not a streamed material dependency).
			if (ctx.contentManager)
			{
				if (e.meshAssetId != HE::UUID{} && !ctx.contentManager->ensureResident(e.meshAssetId))
					ctx.contentManager->loadAssetAsync(e.meshAssetId);
				if (e.materialAssetId != HE::UUID{} && !ctx.contentManager->ensureResident(e.materialAssetId))
					ctx.contentManager->loadAssetAsync(e.materialAssetId);
				for (const LandscapeFoliageLod& lod : e.lods)
				{
					if (lod.meshAssetId != HE::UUID{} && !ctx.contentManager->ensureResident(lod.meshAssetId))
						ctx.contentManager->loadAssetAsync(lod.meshAssetId);
					if (lod.materialAssetId != HE::UUID{} && !ctx.contentManager->ensureResident(lod.materialAssetId))
						ctx.contentManager->loadAssetAsync(lod.materialAssetId);
				}
			}
			++touched;
		}
		return touched;
	}

	// The name on the left, the control filling the rest - ImGui itself puts a label to
	// the right of a control, which in a docked column is where it gets cut off.
	float labelColumn() { return ImGui::GetFontSize() * 6.4f; }
	void  rowLabel(const char* label)
	{
		// The shared label column when the panel is wide enough for one, so a
		// row of ours and an asset slot (which lays itself out by Row's column)
		// start their values on the same vertical line.
		{
			EditorWidgets::Row::InlineLabels column;
			if (EditorWidgets::Row::labelCell(label))
			{
				ImGui::SetNextItemWidth(-FLT_MIN);
				return;
			}
		}
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(label);
		ImGui::SameLine(labelColumn());
		ImGui::SetNextItemWidth(-FLT_MIN);
	}
	// A switch in the same column: its name on the left like rowLabel's rows,
	// not to the right of the box where ImGui puts it.
	bool rowCheckbox(const char* label, bool* v)
	{
		EditorWidgets::Row::InlineLabels column;
		return EditorWidgets::checkbox(label, v);
	}

	// A line of dim text that wraps at the panel's edge.
	void dimText(const char* fmt, ...) IM_FMTARGS(1);
	void dimText(const char* fmt, ...)
	{
		va_list args;
		va_start(args, fmt);
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::TextWrappedV(fmt, args);
		ImGui::PopStyleColor();
		va_end(args);
	}

	// The landscape in one rounded card: its name and size, then the material and a
	// couple of chips. A click is "take me to where this is changed".
	bool landscapeCard(const char* sizeText, const std::string& material,
	                   const char* chipA, const char* chipB)
	{
		ImDrawList*  dl = ImGui::GetWindowDrawList();
		const ImVec2 p  = ImGui::GetCursorScreenPos();
		const float  w  = ImGui::GetContentRegionAvail().x;
		const float  lh = ImGui::GetTextLineHeight();
		const float  h  = lh * 2.0f + 16.0f;
		const bool clicked = ImGui::InvisibleButton("##lsmatinfo", ImVec2(w, h));
		const bool hov = ImGui::IsItemHovered();
		dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
		                  ImGui::GetColorU32(hov ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 6.0f);
		const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
		const ImU32 dim  = ImGui::GetColorU32(ImGuiCol_TextDisabled);
		dl->AddText(ImVec2(p.x + 10.0f, p.y + 6.0f), text, "Terrain");
		const float sw = ImGui::CalcTextSize(sizeText).x;
		dl->AddText(ImVec2(p.x + w - sw - 10.0f, p.y + 6.0f), dim, sizeText);

		const float y2 = p.y + 8.0f + lh;
		dl->PushClipRect(ImVec2(p.x + 4.0f, p.y), ImVec2(p.x + w - 4.0f, p.y + h), true);
		float x = p.x + 10.0f;
		dl->AddText(ImVec2(x, y2), text, material.c_str());
		x += ImGui::CalcTextSize(material.c_str()).x + 8.0f;
		for (const char* chip : { chipA, chipB })
		{
			if (!chip || !chip[0]) continue;
			const ImVec2 cs = ImGui::CalcTextSize(chip);
			dl->AddRect(ImVec2(x, y2 - 1.0f), ImVec2(x + cs.x + 12.0f, y2 + lh + 1.0f),
			            ImGui::GetColorU32(ImGuiCol_Border), 9.0f);
			dl->AddText(ImVec2(x + 6.0f, y2), dim, chip);
			x += cs.x + 18.0f;
		}
		dl->PopClipRect();
		return clicked;
	}

	// The brush as a picture: flat core = Radius, slope = Falloff, height = Strength.
	void brushProfile(float R, float F, float strength01, ImU32 col)
	{
		ImDrawList*  dl = ImGui::GetWindowDrawList();
		const ImVec2 p  = ImGui::GetCursorScreenPos();
		const float  w  = ImGui::GetContentRegionAvail().x;
		const float  h  = 56.0f;
		ImGui::Dummy(ImVec2(w, h));
		dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), 5.0f);
		R = std::max(0.0f, R); F = std::max(0.0f, F);
		const float maxX = std::max(30.0f, (R + F) * 1.25f);
		const float sx   = (w * 0.5f - 10.0f) / maxX;
		const float mid  = p.x + w * 0.5f;
		const float base = p.y + h - 6.0f;
		const float top  = base - (base - (p.y + 16.0f)) * std::max(0.08f, strength01);
		dl->AddLine(ImVec2(p.x + 4.0f, base + 0.5f), ImVec2(p.x + w - 4.0f, base + 0.5f),
		            ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
		const ImVec2 pts[4] = { ImVec2(mid - (R + F) * sx, base), ImVec2(mid - R * sx, top),
		                        ImVec2(mid + R * sx, top),        ImVec2(mid + (R + F) * sx, base) };
		dl->AddConvexPolyFilled(pts, 4, (col & 0x00FFFFFFu) | 0x44000000u);
		dl->AddPolyline(pts, 4, col, 0, 2.0f);
		char cap[96];
		// R + F is the outer RADIUS; "across" is the diameter.
		std::snprintf(cap, sizeof(cap), "Radius %.0f m + Falloff %.0f m: %.0f m across", R, F, 2.0f * (R + F));
		dl->AddText(ImVec2(p.x + 8.0f, p.y + 2.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled), cap);
	}
#endif

	// The area a Mountain drag from `a` to `b` marks, in the same space as the
	// two points (world XZ here; the caller moves it to terrain-local). A
	// rectangle becomes the ellipse inscribed in it, which is what
	// TerrainGenerate::Area is.
	TerrainGenerate::Area dragArea(const glm::vec3& a, const glm::vec3& b, MountainShape shape)
	{
		TerrainGenerate::Area area;
		if (shape == MountainShape::Circle)
		{
			const float r = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.z - a.z) * (b.z - a.z));
			area.centerX = a.x;  area.centerZ = a.z;
			area.radiusX = r;    area.radiusZ = r;
		}
		else
		{
			area.centerX = (a.x + b.x) * 0.5f;           area.centerZ = (a.z + b.z) * 0.5f;
			area.radiusX = std::abs(b.x - a.x) * 0.5f;   area.radiusZ = std::abs(b.z - a.z) * 0.5f;
		}
		return area;
	}
}

void sculptInViewport(AppContext& ctx, const RenderWorld& sceneSnapshot,
                      const ImVec2& rectMin, const ImVec2& rectMax,
                      bool navigating, bool viewportHovered, float dt,
                      const std::function<void(const HE::UUID&)>& invalidateMeshAabb)
{
#ifdef HE_IMGUI_ENABLED
	// Alias of the enclosing viewport scope this block was lifted out of.
	ImGuiIO& io = ImGui::GetIO();

	// ── Landscape brush cursor + sculpt ────────────────────────
	if (ctx.editorConfig.mode == EditorMode::Landscape && ctx.world)
	{
		auto& terrainReg = ctx.world->registry();
		auto  tvw        = terrainReg.view<TerrainComponent>();
		if (!tvw.empty())
		{
			Entity terrainEnt = tvw.front();
			auto&  tc         = terrainReg.get<TerrainComponent>(terrainEnt);

			// Terrain world translation. The brush works in world XZ but
			// the height grid is local, so every world↔grid conversion has
			// to subtract / add this offset (recovers a terrain that an
			// earlier stray gizmo drag may have displaced).
			glm::vec3 terrainWorldPos(0.0f);
			if (const auto* xf = terrainReg.try_get<TransformComponent>(terrainEnt))
				terrainWorldPos = xf->position;
			const float terrainWorldY = terrainWorldPos.y;

			// ── Terrain height sampler (bilinear, local space) ────────
			// Returns the sculpted height at world XZ; 0 if no sculpt data.
			const uint32_t tcRes   = std::clamp(tc.resolution, 2u, kTerrainMaxResolution);
			const float    tcHalfX = tc.sizeX * 0.5f;
			const float    tcHalfZ = tc.sizeZ * 0.5f;
			const float    tcStepX = tc.sizeX / static_cast<float>(tcRes - 1);
			const float    tcStepZ = tc.sizeZ / static_cast<float>(tcRes - 1);

			auto sampleH = [&](float wx, float wz) -> float
			{
				const float lx = wx - terrainWorldPos.x;  // world → local XZ
				const float lz = wz - terrainWorldPos.z;
				// No baked heights yet (e.g. a freshly-loaded seeded
				// terrain): sample the generated surface so the cursor
				// still tracks fBm bumps. Brushes bake on first stroke.
				if (tc.sculptHeights.empty())
					return terrainHeightAt(tc, lx, lz);
				const float gx = std::clamp((lx + tcHalfX) / tcStepX,
				                            0.0f, static_cast<float>(tcRes - 1));
				const float gz = std::clamp((lz + tcHalfZ) / tcStepZ,
				                            0.0f, static_cast<float>(tcRes - 1));
				const int xi0 = static_cast<int>(gx);
				const int zi0 = static_cast<int>(gz);
				const int xi1 = std::min(xi0 + 1, static_cast<int>(tcRes) - 1);
				const int zi1 = std::min(zi0 + 1, static_cast<int>(tcRes) - 1);
				const float fx = gx - static_cast<float>(xi0);
				const float fz = gz - static_cast<float>(zi0);
				const float h00 = tc.sculptHeights[zi0 * tcRes + xi0];
				const float h10 = tc.sculptHeights[zi0 * tcRes + xi1];
				const float h01 = tc.sculptHeights[zi1 * tcRes + xi0];
				const float h11 = tc.sculptHeights[zi1 * tcRes + xi1];
				return h00*(1-fx)*(1-fz) + h10*fx*(1-fz)
				     + h01*(1-fx)*fz     + h11*fx*fz;
			};

			// ── Unproject mouse → refined terrain surface hit ─────────
			const ImVec2 mouse = ImGui::GetMousePos();
			const bool mouseInViewport =
				mouse.x >= rectMin.x && mouse.x <= rectMax.x &&
				mouse.y >= rectMin.y && mouse.y <= rectMax.y;

			bool      hasHit = false;
			glm::vec3 hitWS{};

			const glm::mat4 VP    = sceneSnapshot.camera.projection
			                      * sceneSnapshot.camera.view;
			const glm::mat4 invVP = glm::inverse(VP);

			if (mouseInViewport)
			{
				const float u = (mouse.x - rectMin.x) / (rectMax.x - rectMin.x);
				const float v = (mouse.y - rectMin.y) / (rectMax.y - rectMin.y);
				const glm::vec4 ndcNear(2.0f*u-1.0f, 1.0f-2.0f*v, -1.0f, 1.0f);
				const glm::vec4 ndcFar (ndcNear.x, ndcNear.y,       1.0f, 1.0f);
				glm::vec4 pNear = invVP * ndcNear; pNear /= pNear.w;
				glm::vec4 pFar  = invVP * ndcFar;  pFar  /= pFar.w;
				const glm::vec3 rayOrigin(pNear);
				const glm::vec3 rayDir = glm::normalize(glm::vec3(pFar) - glm::vec3(pNear));
				const float denom = rayDir.y;
				if (std::abs(denom) > 1e-5f)
				{
					// Start at the flat base plane (Y = terrainWorldY), then
					// fixed-point iterate t so the hit lands on the actual
					// sculpted surface Y = terrainWorldY + h(p.xz). One step
					// suffices for gentle slopes; a few more keep the cursor
					// glued to the surface on steep, heavily-sculpted terrain.
					float t = (terrainWorldY - rayOrigin.y) / denom;
					if (t > 0.0f)
					{
						glm::vec3 p = rayOrigin + t * rayDir;
						for (int it = 0; it < 8; ++it)
						{
							const float surfaceY = terrainWorldY + sampleH(p.x, p.z);
							const float tn = (surfaceY - rayOrigin.y) / denom;
							if (tn <= 0.0f) break;
							const bool converged = std::abs(tn - t) < 1e-3f;
							t = tn;
							p = rayOrigin + t * rayDir;
							if (converged) break;
						}
						// Only over the landscape (and a brush radius around it, so an
						// edge can still be worked from outside): the base plane goes on
						// for ever, and the cursor used to draw on it wherever the mouse
						// was, a "ground" far larger than the landscape.
						const float lx = p.x - terrainWorldPos.x, lz = p.z - terrainWorldPos.z;
						if (t > 0.0f && std::abs(lx) <= tcHalfX + s_brushRadius &&
						                std::abs(lz) <= tcHalfZ + s_brushRadius)
						{
							hitWS  = p;
							hasHit = true;
						}
					}
				}
			}

			// Mountain is armed only on the Sculpt page: in Paint, Foliage or Water
			// mode the same brush state paints, whatever tool Sculpt left armed.
			const bool mountainArmed = s_terrainTool == TerrainTool::Mountain
			                        && !s_landscapePaint && !s_landscapeFoliage && !s_landscapeWater
			                        && !s_landscapeSetup;

			// Ctrl turns the armed brush around for as long as it is held: Raise <-> Lower,
			// Paint -> back to the base layer, Grow <-> Erase. Alt is the camera's.
			const bool invert = io.KeyCtrl && !io.KeyAlt;

			// [ and ] resize the brush from the keyboard (Shift: the falloff instead), so the
			// hand stays on the mouse. Only over the viewport, never while typing in a field.
			if (viewportHovered && !navigating && !s_landscapeSetup && !io.WantTextInput)
			{
				const float up = 1.1f;
				const bool grow   = ImGui::IsKeyPressed(ImGuiKey_RightBracket, true);
				const bool shrink = ImGui::IsKeyPressed(ImGuiKey_LeftBracket,  true);
				if (grow || shrink)
				{
					float& v = io.KeyShift ? s_falloffRadius : s_brushRadius;
					v = grow ? v * up + 0.05f : v / up - 0.05f;
					v = io.KeyShift ? std::clamp(v, 0.0f, 500.0f) : std::clamp(v, 0.5f, 500.0f);
				}
			}

			// A water stroke belongs to the Water tab: leaving it (a panel click,
			// which cannot happen with the button down, but also the tab being
			// driven some other way) closes the stroke so nothing keeps painting.
			if (!s_landscapeWater && s_waterStroke.active)
				HE::water::brush::end(s_waterStroke, tc);

			// What the water brush would do, as of this frame: the same numbers the
			// cursor previews and the stroke uses. Ctrl flips Paint and Erase, as it
			// turns every other brush around. Strength is paced like the foliage
			// brush's but six times as fast: water has to cross the 50 % coverage
			// line before it exists at all (at the default strength that is about
			// eight frames under the cursor), where a plant is visible from its
			// first frame.
			HE::water::brush::Params waterParams;
			waterParams.radius          = s_brushRadius;
			waterParams.falloff         = s_falloffRadius;
			waterParams.amount          = std::clamp(s_brushStrength * static_cast<float>(dt) * 1.0f, 0.0f, 1.0f);
			waterParams.erase           = s_waterErase != invert;
			waterParams.levelFromGround = s_waterFromGround;
			waterParams.level           = s_waterLevel;
			waterParams.levelOffset     = s_waterOffset;
			waterParams.dig             = s_waterDig;
			waterParams.digDepth        = s_waterDigDepth;
			waterParams.bedSlope        = s_waterBedSlope;
			waterParams.bedRoughness    = s_waterBedRough;
			waterParams.closeBed        = s_waterCloseBed;
			waterParams.autoFlow        = s_waterAutoFlow;
			waterParams.followSlope     = s_waterFollow;

			ImDrawList* dl    = ImGui::GetWindowDrawList();
			const float viewW = rectMax.x - rectMin.x;
			const float viewH = rectMax.y - rectMin.y;
			constexpr float kPi2 = 6.28318530f;

			// Project a world XZ point at its actual terrain height → screen
			auto projectPt = [&](float wx, float wz, ImVec2& outPt) -> bool
			{
				const float wy = terrainWorldY + sampleH(wx, wz);
				glm::vec4 clip = VP * glm::vec4(wx, wy, wz, 1.0f);
				if (clip.w <= 0.0f) return false;
				clip /= clip.w;
				if (clip.z < -1.0f || clip.z > 1.0f) return false;
				outPt = ImVec2(
					rectMin.x + (clip.x * 0.5f + 0.5f) * viewW,
					rectMin.y + (0.5f   - clip.y * 0.5f) * viewH);
				return true;
			};

			// ── Draw brush circles on the terrain surface ─────────────
			if (hasHit && !navigating && !mountainArmed && !s_landscapeSetup)
			{
				constexpr int   kSeg = 48;
				const float totalR   = s_brushRadius + s_falloffRadius;

				// The foliage brush says what it will do by colour: green
				// grows, red erases. The water brush likewise: blue paints,
				// red erases. Sculpt and layer paint keep the white.
				const bool folCursor = s_landscapeFoliage;
				const bool folErase  = s_foliageErase != invert;
				const bool watCursor = s_landscapeWater;
				const bool watErase  = waterParams.erase;
				const ImU32 innerCol = watCursor ? (watErase ? IM_COL32(255,110, 90,220) : IM_COL32( 90,190,255,230))
				                     : !folCursor       ? IM_COL32(255,255,255,210)
				                     : folErase         ? IM_COL32(255,110, 90,220)
				                                        : IM_COL32(120,230,110,220);
				const ImU32 outerCol = watCursor ? (watErase ? IM_COL32(255,110, 90,110) : IM_COL32( 90,190,255,120))
				                     : !folCursor       ? IM_COL32(180,180,180,120)
				                     : folErase         ? IM_COL32(255,110, 90,110)
				                                        : IM_COL32(120,230,110,110);
				for (int ci = 0; ci < 2; ++ci)
				{
					const float r     = (ci == 0) ? s_brushRadius : totalR;
					const ImU32 col   = (ci == 0) ? innerCol : outerCol;
					const float thick = (ci == 0) ? 1.5f : 1.0f;
					if (r < 0.01f) continue;

					ImVec2 prev{}; bool prevValid = false;
					for (int i = 0; i <= kSeg; ++i)
					{
						const float a = kPi2 * i / kSeg;
						ImVec2 cur{}; bool curValid = projectPt(
							hitWS.x + r * std::cos(a),
							hitWS.z + r * std::sin(a), cur);
						if (prevValid && curValid)
							dl->AddLine(prev, cur, col, thick);
						prev = cur; prevValid = curValid;
					}
				}

				// Ramp guide: a line from the stroke start to the cursor so
				// the gradient direction is visible while dragging.
				if (s_terrainTool == TerrainTool::Ramp && s_rampValid &&
				    ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
				    !s_landscapePaint && !s_landscapeFoliage && !s_landscapeWater)
				{
					ImVec2 ps{}, pe{};
					if (projectPt(s_rampStartWS.x, s_rampStartWS.z, ps) &&
					    projectPt(hitWS.x, hitWS.z, pe))
						dl->AddLine(ps, pe, IM_COL32(120,200,255,230), 2.0f);
				}

				// Water: where the surface will stand. A flat ring at the stroke's
				// level (held while dragging, otherwise what a press here would
				// take: the ground plus the offset, or the level of the water
				// under the cursor), so a click on a slope can be judged before it
				// is made — the part of the ring under the ground is the part of
				// the pond that will not exist. The line of text says which.
				if (watCursor && !watErase)
				{
					const bool held = s_waterStroke.active && !s_waterStroke.erase;
					const HE::water::brush::Target tgt = HE::water::brush::targetAt(
						tc, hitWS.x - terrainWorldPos.x, hitWS.z - terrainWorldPos.z, waterParams);
					const float level = held ? s_waterStroke.level : tgt.level;
					const bool  cont  = held ? !s_waterStroke.created : tgt.continues;
					const ImU32 lvlCol = IM_COL32(90,190,255,200);
					ImVec2 prev{}; bool prevValid = false;
					for (int i = 0; i <= kSeg; ++i)
					{
						const float a = kPi2 * i / kSeg;
						const glm::vec4 clip = VP * glm::vec4(hitWS.x + s_brushRadius * std::cos(a),
						                                      terrainWorldY + level,
						                                      hitWS.z + s_brushRadius * std::sin(a), 1.0f);
						ImVec2 cur{}; bool curValid = false;
						if (clip.w > 0.0f)
						{
							const glm::vec3 n = glm::vec3(clip) / clip.w;
							if (n.z >= -1.0f && n.z <= 1.0f)
							{
								cur = ImVec2(rectMin.x + (n.x * 0.5f + 0.5f) * viewW,
								             rectMin.y + (0.5f - n.y * 0.5f) * viewH);
								curValid = true;
							}
						}
						if (prevValid && curValid && (i & 1))   // dashed: every other segment
							dl->AddLine(prev, cur, lvlCol, 1.0f);
						prev = cur; prevValid = curValid;
					}
					char label[64];
					std::snprintf(label, sizeof(label), cont ? "continues water, level %.2f m" : "new water, level %.2f m", level);
					ImVec2 anchor{};
					if (projectPt(hitWS.x, hitWS.z, anchor))
						dl->AddText(ImVec2(anchor.x + 14.0f, anchor.y + 10.0f), lvlCol, label);
				}
			}

			// ── Mountain: the area being dragged out ──────────────────
			// The far corner follows the pointer while it is on the ground;
			// off the ground (past the edge, into the sky) the last point on
			// it stands, and that is what a release there applies.
			if (mountainArmed && s_areaValid && s_brushWasDown && hasHit)
				s_areaEndWS = hitWS;
			// While the button is held, the outline lies on the ground: the
			// dragged rectangle (faint), the rim the formation fades to 0 at
			// (bright), and inside it the line where the falloff ends and the
			// full height begins (faint). Before a drag, a small marker shows
			// where the area would start.
			if (mountainArmed && !navigating)
			{
				const ImU32 rimCol   = IM_COL32(255,196,110,230);
				const ImU32 faintCol = IM_COL32(255,196,110,110);
				if (s_areaValid && s_brushWasDown)
				{
					// A path over the ground, projected point by point so it
					// follows the relief instead of cutting through hills.
					// `at` runs t over [0, 1] inclusive; a closed curve closes
					// because at(1) == at(0).
					auto groundPath = [&](auto&& at, int segments, ImU32 col, float thick)
					{
						ImVec2 prev{}; bool prevValid = false;
						for (int i = 0; i <= segments; ++i)
						{
							const glm::vec2 p = at(static_cast<float>(i) / static_cast<float>(segments));
							ImVec2 cur{}; const bool curValid = projectPt(p.x, p.y, cur);
							if (prevValid && curValid) dl->AddLine(prev, cur, col, thick);
							prev = cur; prevValid = curValid;
						}
					};

					const TerrainGenerate::Area area = dragArea(s_areaStartWS, s_areaEndWS, s_mountainShape);
					if (s_mountainShape == MountainShape::Rectangle)
					{
						const glm::vec2 c0(std::min(s_areaStartWS.x, s_areaEndWS.x),
						                   std::min(s_areaStartWS.z, s_areaEndWS.z));
						const glm::vec2 c1(std::max(s_areaStartWS.x, s_areaEndWS.x),
						                   std::max(s_areaStartWS.z, s_areaEndWS.z));
						const glm::vec2 corners[5] = { c0, { c1.x, c0.y }, c1, { c0.x, c1.y }, c0 };
						for (int e = 0; e < 4; ++e)
							groundPath([&](float t) { return glm::mix(corners[e], corners[e + 1], t); },
							           24, faintCol, 1.0f);
					}
					if (area.radiusX > 0.0f && area.radiusZ > 0.0f)
					{
						auto rimAt = [&](float t)
						{
							const float a = kPi2 * t;
							return glm::vec2(area.radiusX * std::cos(a), area.radiusZ * std::sin(a));
						};
						groundPath([&](float t) { return glm::vec2(area.centerX, area.centerZ) + rimAt(t); },
						           64, rimCol, 1.5f);
						// Where the full height begins: the rim pulled in along
						// each ray by the falloff, capped at the short radius —
						// the same geometry TerrainGenerate's blend uses. At or
						// past the short radius it collapses to the crest.
						const float f = std::min(std::max(0.0f, s_mountain.falloff),
						                         std::min(area.radiusX, area.radiusZ));
						if (f > 0.0f)
							groundPath([&](float t)
							{
								const glm::vec2 rim = rimAt(t);
								const float len = glm::length(rim);
								const float k   = len > 1e-4f ? std::max(0.0f, 1.0f - f / len) : 0.0f;
								return glm::vec2(area.centerX, area.centerZ) + rim * k;
							}, 64, faintCol, 1.0f);
					}
				}
				else if (hasHit)
				{
					ImVec2 p{};
					if (projectPt(hitWS.x, hitWS.z, p))
					{
						dl->AddCircle(p, 6.0f, rimCol, 16, 1.5f);
						dl->AddLine(ImVec2(p.x - 10.0f, p.y), ImVec2(p.x + 10.0f, p.y), rimCol, 1.0f);
						dl->AddLine(ImVec2(p.x, p.y - 10.0f), ImVec2(p.x, p.y + 10.0f), rimCol, 1.0f);
					}
				}
			}

			// ── Apply brush on LMB drag ───────────────────────────────
			const bool lmbDown =
				ImGui::IsMouseDown(ImGuiMouseButton_Left) && !io.KeyAlt
				&& (viewportHovered || s_brushWasDown) && !s_landscapeSetup;

			// ── Paint mode: layer weights, not heights ────────────
			// Shares the brush shape/radius/falloff and the terrain hit
			// with sculpting; only the target data differs. The sculpt
			// blocks below all hang off `sculptDown`, which paint mode
			// forces false — so a paint stroke can never move geometry.
			if (s_landscapePaint)
			{
				if (lmbDown && !s_brushWasDown && ctx.undoSys)
					ctx.undoSys->snapshotNow("Paint Landscape");   // one undo entry per stroke
				if (lmbDown && hasHit)
				{
					// World → terrain-local (the brush works in world XZ).
					const float lx = hitWS.x - terrainWorldPos.x;
					const float lz = hitWS.z - terrainWorldPos.z;
					// Strength is the share of the layer a texel takes per 60 Hz step:
					// 1 = all of it at once (the first touch paints 100 %), less =
					// a slower build-up while the button is held. Written as
					// 1 - (1 - s)^(dt * 60) so the rate does not depend on the frame
					// rate; at s = 1 the pow is 0 and the amount exactly 1.
					const float s01    = std::clamp(s_paintStrength, 0.0f, 1.0f);
					const float amount = s01 >= 1.0f ? 1.0f
						: 1.0f - std::pow(1.0f - s01, static_cast<float>(dt) * 60.0f);
					// Ctrl+drag restores the base layer AND hands the texel back to the
					// terrain's own group regardless of the group picked — "paint the auto
					// choice back" always means the terrain's own ground. paintInGroup's
					// group write is a no-op while the terrain does not mix groups.
					int ownGroup = -1;
					if (const auto* mc = terrainReg.try_get<MaterialComponent>(terrainEnt))
						ownGroup = terrainGroup(tc, *mc);
					const int layer = invert ? 0 : s_paintLayer;
					const int group = invert ? ownGroup : s_activeGroup;
					// One dab per frame leaves dots once the pointer moves further than the brush
					// is wide between two frames (a quick drag at editor frame rates, on a big
					// landscape a few metres of mouse are tens of metres of ground). So the
					// path from the last frame's hit to this one is filled with dabs a half
					// radius apart. They share the frame's strength: a point the brush crosses
					// is met by about 2 * outer / spacing of them, so each takes the share of
					// it that adds up to roughly two frames' worth, the way a held brush does.
					const float outer   = s_brushRadius + s_falloffRadius;
					const float spacing = std::max(0.5f * s_brushRadius, 0.25f);
					if (s_paintHaveLast && outer > 0.0f)
					{
						const float dx = lx - s_paintLastX, dz = lz - s_paintLastZ;
						const float dist = std::sqrt(dx * dx + dz * dz);
						const int   n    = std::min(static_cast<int>(dist / spacing), 256);
						const float dabAmount = amount >= 1.0f ? 1.0f
							: 1.0f - std::pow(1.0f - amount, std::min(1.0f, spacing / outer));
						for (int i = 1; i <= n; ++i)
						{
							const float t = static_cast<float>(i) / static_cast<float>(n + 1);
							TerrainPaint::paintInGroup(tc, s_paintLastX + dx * t, s_paintLastZ + dz * t,
							                           layer, group, s_brushRadius, s_falloffRadius, dabAmount);
						}
					}
					TerrainPaint::paintInGroup(tc, lx, lz, layer, group,
					                           s_brushRadius, s_falloffRadius, amount);
					s_paintLastX = lx; s_paintLastZ = lz; s_paintHaveLast = true;
				}
				else
					s_paintHaveLast = false;   // released, or off the ground: the next press starts a new stroke
			}
			// ── Foliage mode: the layer's density mask ────────────
			// Same brush, same hit, a third target: the mask of the
			// active layer of the terrain entity's FoliageComponent.
			// FoliagePaint dirties that layer, and FoliageSystem
			// re-scatters it on the next tick — the instances under the
			// brush appear or vanish while dragging. Without a layer
			// there is nothing to paint; the panel offers to add one.
			else if (s_landscapeFoliage)
			{
				auto* folc = terrainReg.try_get<FoliageComponent>(terrainEnt);
				if (FoliageLayer* fol = folc ? folc->active() : nullptr)
				{
					if (lmbDown && !s_brushWasDown && ctx.undoSys)
						ctx.undoSys->snapshotNow("Paint Foliage");   // one undo entry per stroke
					if (lmbDown && hasHit)
					{
						const float lx = hitWS.x - terrainWorldPos.x;
						const float lz = hitWS.z - terrainWorldPos.z;
						const float amount = std::clamp(
							s_brushStrength * static_cast<float>(dt) * 0.16f, 0.0f, 1.0f);
						FoliagePaint::paint(*fol, tc, lx, lz,
						                    s_brushRadius, s_falloffRadius, amount,
						                    (s_foliageErase != invert) ? 0.0f : s_foliageTarget);
					}
				}
			}
			// ── Water mode: the water field, and optionally the bed under it ──
			// A stroke is one undo step (the snapshot is taken where it BEGINS —
			// the first frame the pointer is on the ground with the button down,
			// not on the press, so a click that misses the landscape leaves no
			// empty entry) and it writes into ONE body: the water under the
			// first point if there is any, else a new one (HE::water::brush). Water
			// never touches TerrainComponent::dirty, so the chunks are not rebuilt;
			// updateTerrains builds the sheet — that call is what makes the water
			// appear under the cursor while dragging. Digging moves the ground,
			// which sets the region-dirty rectangle the chunks (and the shore
			// clipping) follow.
			else if (s_landscapeWater)
			{
				namespace WB = HE::water::brush;
				const float lx = hitWS.x - terrainWorldPos.x;
				const float lz = hitWS.z - terrainWorldPos.z;
				if (lmbDown && hasHit && !s_waterStroke.active)
				{
					if (ctx.undoSys)
						ctx.undoSys->snapshotNow(waterParams.erase ? "Erase Water" : "Paint Water");
					s_waterStroke = WB::Stroke{};   // a stale one is not ours to finish: begin() would end it against THIS terrain
					WB::begin(s_waterStroke, tc, lx, lz, waterParams);
				}
				if (lmbDown && hasHit && s_waterStroke.active)
				{
					const WB::Dab d = WB::dab(s_waterStroke, tc, lx, lz, waterParams);
					if (d.ground > 0)
					{
						if (const auto* mc = terrainReg.try_get<MeshComponent>(terrainEnt))
							invalidateMeshAabb(mc->meshAssetId);
					}
					if ((d.cells > 0 || d.ground > 0) && ctx.contentManager)
						TerrainSystem::updateTerrains(*ctx.world, *ctx.contentManager, ctx.renderer);
				}
				if (!lmbDown && s_waterStroke.active)
				{
					WB::end(s_waterStroke, tc);
					if (ctx.contentManager)    // a press that wet nothing may have taken its grid back
						TerrainSystem::updateTerrains(*ctx.world, *ctx.contentManager, ctx.renderer);
				}
			}
			// Sculpting is suppressed while painting layers, foliage or water.
			const bool sculptDown = lmbDown && !s_landscapePaint && !s_landscapeFoliage && !s_landscapeWater;

			// ── Mountain: mark the area on press, grow it on release ──
			// Nothing moves while dragging — the outline above is the preview —
			// so the undo step is taken on release, right before the one call
			// that changes the heights, and a click that marked no area takes
			// none at all.
			if (mountainArmed)
			{
				if (sculptDown && !s_brushWasDown)
				{
					s_areaValid = hasHit;
					if (hasHit) s_areaStartWS = s_areaEndWS = hitWS;
				}
				else if (!sculptDown && s_brushWasDown && s_areaValid)
				{
					s_areaValid = false;
					TerrainGenerate::Area area = dragArea(s_areaStartWS, s_areaEndWS, s_mountainShape);
					area.centerX -= terrainWorldPos.x;   // world → terrain-local
					area.centerZ -= terrainWorldPos.z;
					// Narrower than a grid cell is a click, not an area; wholly
					// off the landscape, or with no height, nothing would move.
					const float minR = std::min(tcStepX, tcStepZ);
					const bool onTerrain =
						area.centerX - area.radiusX < tcHalfX && area.centerX + area.radiusX > -tcHalfX &&
						area.centerZ - area.radiusZ < tcHalfZ && area.centerZ + area.radiusZ > -tcHalfZ;
					if (area.radiusX >= minR && area.radiusZ >= minR && onTerrain
					    && s_mountain.maxHeight != 0.0f)
					{
						if (ctx.undoSys) ctx.undoSys->snapshotNow("Generate Mountain");
						const TerrainGenerate::Result res = TerrainGenerate::mountain(tc, area, s_mountain);
						if (res.changed > 0)
						{
							// The foliage stands on ground that just moved, as
							// after a heightmap import.
							if (auto* fol = terrainReg.try_get<FoliageComponent>(terrainEnt))
								fol->dirty = true;
							if (const auto* mc = terrainReg.try_get<MeshComponent>(terrainEnt))
								invalidateMeshAabb(mc->meshAssetId);
							// mountain() set the region-dirty rect to the area's
							// bounding box, so only the chunks under it rebuild.
							if (ctx.contentManager)
								TerrainSystem::updateTerrains(*ctx.world, *ctx.contentManager,
								                              ctx.renderer);
							// Its paths as splines, inside the same undo step: a
							// fence, a road or a script can follow the trail.
							if (s_mountainSplines && ctx.world)
								for (const std::vector<TerrainGenerate::PathPoint>& line : res.paths)
								{
									std::vector<glm::vec3> pts;
									pts.reserve(line.size());
									for (const TerrainGenerate::PathPoint& pt : line)
										pts.push_back(glm::vec3(terrainWorldPos) + glm::vec3(pt.x, pt.y, pt.z));
									SplineEdit::createFromPoints(*ctx.world, pts, "Mountain Path");
								}
							HE_LOG_INFO(Editor, "Mountain generated: %u vertices, peak %+.1f m, %zu path(s)",
							            res.changed, res.peakAdded, res.paths.size());
						}
					}
				}
			}

			if (sculptDown && !s_brushWasDown && !mountainArmed)
			{
				if (ctx.undoSys) ctx.undoSys->snapshotNow("Sculpt Landscape");
				// Lazy-init sculptHeights from current terrain geometry
				if (tc.sculptHeights.empty())
				{
					const size_t nVerts = static_cast<size_t>(tcRes) * tcRes;
					const StaticMeshAsset tmp = generateTerrainMesh(tc);
					tc.sculptHeights.resize(nVerts);
					for (size_t vi = 0; vi < nVerts; ++vi)
						tc.sculptHeights[vi] = tmp.vertices[vi * 3 + 1];
				}
				// Capture stroke-scoped targets (sculptHeights is now
				// populated, so sampleH returns the real local height).
				if (hasHit)
				{
					s_flattenTarget = sampleH(hitWS.x, hitWS.z);
					s_rampStartWS   = hitWS;
					s_rampStartH    = s_flattenTarget;
					s_rampValid     = true;
				}
				else
					s_rampValid = false;
			}
			s_brushWasDown = lmbDown;

			if (sculptDown && hasHit && !tc.sculptHeights.empty() && !mountainArmed)
			{
				const float totalR  = s_brushRadius + s_falloffRadius;
				const float totalR2 = totalR * totalR;
				const float delta   = s_brushStrength * static_cast<float>(dt);
				bool anyChange = false;

				auto brushWeight = [&](float dist2) -> float
				{
					if (dist2 >= totalR2) return 0.0f;
					const float dist = std::sqrt(dist2);
					if (dist <= s_brushRadius) return 1.0f;
					if (s_falloffRadius < 0.001f) return 0.0f;
					return 1.0f - (dist - s_brushRadius) / s_falloffRadius;
				};

				if (s_terrainTool == TerrainTool::Smooth)
				{
					std::vector<float> smoothed = tc.sculptHeights;
					for (uint32_t zi = 0; zi < tcRes; ++zi)
					{
						for (uint32_t xi = 0; xi < tcRes; ++xi)
						{
							const float wx = terrainWorldPos.x - tcHalfX + static_cast<float>(xi) * tcStepX;
							const float wz = terrainWorldPos.z - tcHalfZ + static_cast<float>(zi) * tcStepZ;
							const float d2 = (hitWS.x-wx)*(hitWS.x-wx)
							               + (hitWS.z-wz)*(hitWS.z-wz);
							const float w  = brushWeight(d2);
							if (w <= 0.0f) continue;
							float sum = 0.0f; int cnt = 0;
							for (int dzi = -1; dzi <= 1; ++dzi)
								for (int dxi = -1; dxi <= 1; ++dxi)
								{
									const int ni = static_cast<int>(zi) + dzi;
									const int nj = static_cast<int>(xi) + dxi;
									if (ni >= 0 && ni < static_cast<int>(tcRes) &&
									    nj >= 0 && nj < static_cast<int>(tcRes))
									{ sum += tc.sculptHeights[ni*tcRes+nj]; ++cnt; }
								}
							const float avg = cnt > 0 ? sum/cnt
							                          : tc.sculptHeights[zi*tcRes+xi];
							// Blend factor: 10× the raise/lower rate so smooth
							// is visually comparable in speed.
							const float blend = std::min(w * delta * 10.0f, w);
							smoothed[zi*tcRes+xi] = tc.sculptHeights[zi*tcRes+xi]
							    + blend * (avg - tc.sculptHeights[zi*tcRes+xi]);
							anyChange = true;
						}
					}
					if (anyChange) tc.sculptHeights = std::move(smoothed);
				}
				else if (s_terrainTool == TerrainTool::Flatten)
				{
					// Pull heights toward the height sampled where the
					// stroke began — levels bumps without a fixed plane.
					for (uint32_t zi = 0; zi < tcRes; ++zi)
					for (uint32_t xi = 0; xi < tcRes; ++xi)
					{
						const float wx = terrainWorldPos.x - tcHalfX + static_cast<float>(xi) * tcStepX;
						const float wz = terrainWorldPos.z - tcHalfZ + static_cast<float>(zi) * tcStepZ;
						const float d2 = (hitWS.x-wx)*(hitWS.x-wx) + (hitWS.z-wz)*(hitWS.z-wz);
						const float w  = brushWeight(d2);
						if (w <= 0.0f) continue;
						const float blend = std::min(w * delta * 6.0f, w);
						float& h = tc.sculptHeights[zi*tcRes+xi];
						h += blend * (s_flattenTarget - h);
						anyChange = true;
					}
				}
				else if (s_terrainTool == TerrainTool::Ramp)
				{
					// Linear height gradient from the stroke start to the
					// cursor, inside a corridor the width of the brush.
					const glm::vec2 a(s_rampStartWS.x, s_rampStartWS.z);
					const glm::vec2 b(hitWS.x, hitWS.z);
					const glm::vec2 ab = b - a;
					const float L2 = glm::dot(ab, ab);
					if (s_rampValid && L2 > 1e-3f)
					{
						const float endH = sampleH(hitWS.x, hitWS.z);
						for (uint32_t zi = 0; zi < tcRes; ++zi)
						for (uint32_t xi = 0; xi < tcRes; ++xi)
						{
							const float wx = terrainWorldPos.x - tcHalfX + static_cast<float>(xi) * tcStepX;
							const float wz = terrainWorldPos.z - tcHalfZ + static_cast<float>(zi) * tcStepZ;
							const glm::vec2 p(wx, wz);
							const float t = std::clamp(glm::dot(p - a, ab) / L2, 0.0f, 1.0f);
							const glm::vec2 d = p - (a + t * ab);
							const float w = brushWeight(glm::dot(d, d)); // dist² to ramp line
							if (w <= 0.0f) continue;
							const float target = s_rampStartH + (endH - s_rampStartH) * t;
							const float blend  = std::min(w * delta * 6.0f, w);
							float& h = tc.sculptHeights[zi*tcRes+xi];
							h += blend * (target - h);
							anyChange = true;
						}
					}
				}
				else if (s_terrainTool == TerrainTool::Roughen)
				{
					// Stable per-vertex hash → consistent bumps, no shimmer.
					auto vhash = [](uint32_t xi, uint32_t zi) -> float
					{
						uint32_t n = xi * 73856093u ^ zi * 19349663u;
						n = (n ^ 61u) ^ (n >> 16u); n += n << 3u;
						n ^= n >> 4u; n *= 0x27D4EB2Du; n ^= n >> 15u;
						return static_cast<float>(n & 0x00FFFFFFu)
						     / static_cast<float>(0x01000000u) * 2.0f - 1.0f;
					};
					for (uint32_t zi = 0; zi < tcRes; ++zi)
					for (uint32_t xi = 0; xi < tcRes; ++xi)
					{
						const float wx = terrainWorldPos.x - tcHalfX + static_cast<float>(xi) * tcStepX;
						const float wz = terrainWorldPos.z - tcHalfZ + static_cast<float>(zi) * tcStepZ;
						const float d2 = (hitWS.x-wx)*(hitWS.x-wx) + (hitWS.z-wz)*(hitWS.z-wz);
						const float w  = brushWeight(d2);
						if (w <= 0.0f) continue;
						tc.sculptHeights[zi*tcRes+xi] += vhash(xi, zi) * w * delta;
						anyChange = true;
					}
				}
				else
				{
					const float sign = ((s_terrainTool == TerrainTool::Raise) != invert) ? 1.0f : -1.0f;
					for (uint32_t zi = 0; zi < tcRes; ++zi)
					{
						for (uint32_t xi = 0; xi < tcRes; ++xi)
						{
							const float wx = terrainWorldPos.x - tcHalfX + static_cast<float>(xi) * tcStepX;
							const float wz = terrainWorldPos.z - tcHalfZ + static_cast<float>(zi) * tcStepZ;
							const float d2 = (hitWS.x-wx)*(hitWS.x-wx)
							               + (hitWS.z-wz)*(hitWS.z-wz);
							const float w  = brushWeight(d2);
							if (w <= 0.0f) continue;
							tc.sculptHeights[zi*tcRes+xi] += sign * w * delta;
							anyChange = true;
						}
					}
				}

				if (anyChange && ctx.contentManager)
				{
					if (const auto* mc = terrainReg.try_get<MeshComponent>(terrainEnt))
						invalidateMeshAabb(mc->meshAssetId);
					// Regenerate only the chunks the brush touched (terrain-local
					// XZ rect around the hit + brush extent), not all 64+ chunks —
					// otherwise interactive sculpting rebuilds the whole terrain each
					// frame. The first stroke still triggers a full build (the chunk
					// grid doesn't exist yet → TerrainSystem detects the grid change).
					const float r = s_brushRadius + s_falloffRadius;
					float mnX = hitWS.x - r, mxX = hitWS.x + r;
					float mnZ = hitWS.z - r, mxZ = hitWS.z + r;
					if (s_terrainTool == TerrainTool::Ramp && s_rampValid)
					{
						mnX = std::min(mnX, s_rampStartWS.x - r); mxX = std::max(mxX, s_rampStartWS.x + r);
						mnZ = std::min(mnZ, s_rampStartWS.z - r); mxZ = std::max(mxZ, s_rampStartWS.z + r);
					}
					tc.dirtyMinX = mnX - terrainWorldPos.x; tc.dirtyMaxX = mxX - terrainWorldPos.x;
					tc.dirtyMinZ = mnZ - terrainWorldPos.z; tc.dirtyMaxZ = mxZ - terrainWorldPos.z;
					tc.regionDirty = true;
					TerrainSystem::updateTerrains(*ctx.world, *ctx.contentManager,
					                              ctx.renderer);
				}
			}
		}
	}
#else
	(void)ctx; (void)sceneSnapshot; (void)rectMin; (void)rectMax;
	(void)navigating; (void)viewportHovered; (void)dt; (void)invalidateMeshAabb;
#endif // HE_IMGUI_ENABLED
}

// ── Landscape tool panel (body of the "Landscape###Quick Settings" window) ───
void renderPanel(AppContext& ctx)
{
#ifdef HE_IMGUI_ENABLED
    // The panel's own buttons (layer add/remove, foliage rows, resample…)
    // read as "Landscape" in the undo history; the strokes label themselves.
    EditorUndo::Context undoScope(ctx.undoSys, "Landscape");
    // This panel is docked into a narrow column and it explains itself in full
    // sentences — "Green grid in the viewport previews the result", "Flattens
    // toward the height where the drag began", "Ctrl+click a field to type a
    // value". Without a wrap position ImGui lays each of those out on one line
    // and clips it at the panel's right edge, so the user reads "Flattens toward
    // the hei" and has no way of knowing a second half exists; the instruction
    // that would have told them what the armed brush actually does is simply not
    // on screen. One push covers the whole body, because the caller
    // (EditorUI.cpp, the "Landscape###Quick Settings" window) brackets this
    // function with its Begin/End — so the guard is released while that window is
    // still the current one. The Sculpt/Paint and brush wells above are unaffected
    // either way: EditorToolbar paints its cells through the draw list, which
    // never consults the wrap position.
    EditorWidgets::WrapText wrapPanel;

    // ── Check for an existing terrain entity ─────────────────────────────
    auto& reg = ctx.world->registry();
    auto terrainView = reg.view<TerrainComponent>();
    const bool hasTerrain = !terrainView.empty();

    // ── A tile world: the same five tabs, the brushes on its tiles (topic 355, step 8) ──
    if (!hasTerrain && LandscapeWorldTools::hasTileWorld(*ctx.world))
    {
        static int s_tileTab = 0;
        const SegCell tabs[] = {
            { "##lsSculpt",  "Sculpt",  "Landscape/Sculpt",  nullptr, true },
            { "##lsPaint",   "Paint",   "Landscape/Paint",   nullptr, true },
            { "##lsFoliage", "Foliage", "Landscape/Foliage", nullptr, true },
            { "##lsWater",   "Water",   "Landscape/Water",   nullptr, true },
            { "##lsSetup",   "Setup",   "Landscape/Setup",   nullptr, true },
        };
        const int pick = segmented(tabs, 5, 5, s_tileTab);
        if (pick >= 0) s_tileTab = pick;
        LandscapeWorldTools::drawModeTab(ctx, s_tileTab);
        return;
    }

    if (!hasTerrain)
    {
        // ── No terrain yet — show creation form ──────────────────────────
        // Parameters live on EditorConfig so the renderer can draw a 3D grid
        // preview of the terrain-to-be (see EditorApplication debug-draw).
        auto& np = ctx.editorConfig.newTerrain;
        // The creation form's own scope. It has to sit above the fields rather
        // than at the top of this function: the coverage scan walks the file top
        // to bottom, and the panel's other half (the brush numbers below) is a
        // different scope with a "Radius" of its own.
        HE::Ed::Help::Scope helpScope("New Landscape");
        ImGui::SeparatorText("Create Landscape");
        ImGui::TextDisabled("Green grid in the viewport previews the result");

        ImGui::DragFloat("Width (X)",    &np.sizeX,       1.0f,  1.0f, 10000.0f, "%.1f m");
        EditorWidgets::helpForLabel("Width (X)");
        ImGui::DragFloat("Depth (Z)",    &np.sizeZ,       1.0f,  1.0f, 10000.0f, "%.1f m");
        EditorWidgets::helpForLabel("Depth (Z)");
        ImGui::DragInt  ("Resolution",   &np.resolution,  1,     2,    512);
        EditorWidgets::helpForLabel("Resolution");
        ImGui::DragFloat("Height Scale", &np.heightScale, 0.5f,  0.0f, 1000.0f,  "%.1f m");
        EditorWidgets::helpForLabel("Height Scale");

        // ── Material ─────────────────────────────────────────────────────
        // Chosen here so the landscape is born with the layers it will be painted
        // with; the default is the engine's terrain material, as before.
        ImGui::SeparatorText("Material");
        EditorWidgets::assetDropSlot(ctx, "Material", s_newMaterial,
            HE::AssetType::Material, "newlsmat",
            "(engine default)", "material", /*showClear=*/true, /*undo=*/false,
            "New Landscape/Material");

        // ── Heightmap ────────────────────────────────────────────────────
        // The shape of the ground from a picture, applied as the landscape is
        // created. With one set, the noise below is not used.
        ImGui::SeparatorText("Heightmap (optional)");
        if (s_newPickReady.load(std::memory_order_acquire))
        {
            s_newPickReady.store(false, std::memory_order_relaxed);
            if (!s_newPickPath.empty())
            {
                s_newHeightmapFile = s_newPickPath;
                s_newHeightmapTex  = HE::UUID{};
            }
        }
        const HE::UUID texBefore = s_newHeightmapTex;
        EditorWidgets::assetDropSlot(ctx, "Texture", s_newHeightmapTex,
            HE::AssetType::Texture, "newlshm",
            "(none — drop a greyscale texture here)", "texture", /*showClear=*/true,
            /*undo=*/false, "New Landscape/Heightmap");
        if (s_newHeightmapTex != texBefore && s_newHeightmapTex != HE::UUID{})
            s_newHeightmapFile.clear();                    // one source at a time
        if (!s_newHeightmapFile.empty())
        {
            ImGui::TextWrapped("File: %s", s_newHeightmapFile.c_str());
            if (EditorWidgets::dangerSmallButton("Remove File")) s_newHeightmapFile.clear();
        }
        else if (EditorWidgets::button("Choose File..."))
        {
            static const SDL_DialogFileFilter kFilters[] = {
                { "Heightmaps", "png;pgm;r16;raw;jpg;jpeg;bmp;tga;psd" },
                { "All files",  "*" },
            };
            SDL_ShowOpenFileDialog(
                [](void* /*userdata*/, const char* const* filelist, int /*filter*/)
                {
                    s_newPickPath = (filelist && filelist[0]) ? filelist[0] : "";
                    s_newPickReady.store(true, std::memory_order_release);
                },
                nullptr,
                ctx.window ? ctx.window->GetNativeWindow() : nullptr,
                kFilters, 2, nullptr, false);
        }
        const bool haveHeightmap = s_newHeightmapTex != HE::UUID{} || !s_newHeightmapFile.empty();
        if (haveHeightmap)
        {
            EditorWidgets::checkbox("Flip Z", &s_newHmFlipZ);
            ImGui::SameLine();
            EditorWidgets::checkbox("Use Image Resolution", &s_newHmAdoptRes);
            ImGui::TextDisabled("Black = 0 m, white = Height Scale. Replaces the noise.");
        }

        ImGui::BeginDisabled(haveHeightmap);
        ImGui::SeparatorText("Noise (seed 0 = flat)");
        ImGui::DragInt  ("Seed",         &np.seed,        1,     0,    0x7fffffff);
        EditorWidgets::helpForLabel("Seed");
        ImGui::DragInt  ("Octaves",      &np.octaves,     1,     1,    8);
        EditorWidgets::helpForLabel("Octaves");
        ImGui::DragFloat("Frequency",    &np.frequency,   0.01f, 0.01f, 16.0f, "%.2f");
        EditorWidgets::helpForLabel("Frequency");
        ImGui::DragFloat("Lacunarity",   &np.lacunarity,  0.01f, 1.0f,  8.0f,  "%.2f");
        EditorWidgets::helpForLabel("Lacunarity");
        ImGui::DragFloat("Gain",         &np.gain,        0.01f, 0.0f,  1.0f,  "%.2f");
        EditorWidgets::helpForLabel("Gain");
        ImGui::EndDisabled();

        ImGui::Spacing();
        const float btnW = 160.0f;
        ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - btnW) * 0.5f
                             + ImGui::GetCursorPosX());
        if (EditorWidgets::button("Create Landscape", ImVec2(btnW, 0)))
        {
            if (ctx.undoSys) ctx.undoSys->snapshotNow();

            TerrainComponent tc;
            tc.sizeX      = np.sizeX;
            tc.sizeZ      = np.sizeZ;
            tc.resolution = static_cast<uint32_t>(std::clamp(np.resolution, 2, static_cast<int>(kTerrainMaxResolution)));
            tc.heightScale= np.heightScale;
            tc.seed       = np.seed;
            tc.octaves    = np.octaves;
            tc.frequency  = np.frequency;
            tc.lacunarity = np.lacunarity;
            tc.gain       = np.gain;
            tc.dirty      = true;

            // Bake a seeded surface into editable per-vertex heights right
            // away. From here the terrain is a plain heightfield the brushes
            // edit directly — the seed/noise is a one-time creation input and
            // no longer feeds the mesh (sculptHeights overrides it). A flat
            // terrain (seed 0) is left empty and stays flat until first sculpt.
            // A heightmap replaces the noise outright. A failure is reported as a
            // notification and the landscape is still created (flat, or from the noise),
            // so a bad file never costs the user the form they filled in.
            bool shapedByHeightmap = false;
            if (haveHeightmap)
            {
                TerrainHeightmap::Options hopts;
                hopts.flipZ           = s_newHmFlipZ;
                hopts.adoptResolution = s_newHmAdoptRes;
                TerrainHeightmap::Result hres;
                std::string source;
                if (!s_newHeightmapFile.empty())
                {
                    source = s_newHeightmapFile;
                    hres   = TerrainHeightmap::importFile(tc, s_newHeightmapFile, hopts);
                }
                else
                {
                    source = "the heightmap texture";
                    hres.error = "The heightmap texture could not be loaded.";
                    if (ctx.contentManager)
                    {
                        // acquire, not get: a texture the Content Browser only listed is
                        // not resident until something asks for its pixels.
                        const auto tex = ctx.contentManager->acquireTexture(s_newHeightmapTex);
                        if (tex)
                        {
                            source = tex->name;
                            hres   = TerrainHeightmap::importTexture(tc, *tex, hopts);
                        }
                    }
                }
                if (hres.ok)
                {
                    shapedByHeightmap = true;
                    HE_LOG_INFO(Editor, "Landscape created from heightmap \"%s\": %u x %u (%u-bit)",
                                source.c_str(), hres.sourceWidth, hres.sourceHeight, hres.sourceBits);
                }
                else
                {
                    HE_LOG_WARN(Editor, "Heightmap for the new landscape failed: %s", hres.error.c_str());
                    HE::Ed::notify(HE::Ed::NoteLevel::Important,
                                   "The heightmap could not be applied - the landscape was created without it.",
                                   hres.error);
                }
            }

            if (!shapedByHeightmap && tc.seed != 0)
            {
                const StaticMeshAsset gen = generateTerrainMesh(tc);
                const size_t nVerts = gen.vertices.size() / 3;
                tc.sculptHeights.resize(nVerts);
                for (size_t vi = 0; vi < nVerts; ++vi)
                    tc.sculptHeights[vi] = gen.vertices[vi * 3 + 1];
            }

            // The landscape is a tile world (topic 355): the form's shape becomes a pack, written on the build
            // thread, and the entity carries the component that streams it. It lies from (0, 0) to its size,
            // as every tile world does. The mode shows its tabs as soon as the entity is there; the ground
            // appears when the pack is written (a moment for a landscape of this form's sizes).
            if (tc.sculptHeights.empty())
                tc.sculptHeights.assign(static_cast<size_t>(tc.resolution) * tc.resolution, 0.0f);   // flat: the field a pack is made from
            Entity e = ctx.world->createEntity("Landscape");
            ctx.world->addComponent(e, TransformComponent{});
            ctx.world->addComponent(e, LandscapeWorldComponent{});
            MaterialComponent mc;
            mc.materialAssetId = s_newMaterial != HE::UUID{} ? s_newMaterial : HE::kDefaultTerrainMaterialId;
            ctx.world->addComponent(e, mc);
            if (ctx.renderer && s_newMaterial != HE::UUID{}) ctx.renderer->InvalidateMaterial(s_newMaterial);
            if (const std::string why = LandscapeWorldTools::startCreate(ctx, e, tc); !why.empty())
            {
                HE_LOG_WARN(Editor, "Create Landscape: %s", why.c_str());
                HE::Ed::notify(HE::Ed::NoteLevel::Important, "The landscape could not be created.", why);
                ctx.world->destroyEntity(e);
            }
            else
            {
                ctx.world->markHierarchyDirty();
                ctx.selection.set(e);
                // The new landscape in view, wherever the camera was.
                if (ctx.editorCamera)
                    ctx.editorCamera->frameArea(glm::vec3(tc.sizeX * 0.5f, tc.heightScale * 0.25f, tc.sizeZ * 0.5f),
                                                tc.sizeX * 0.5f, tc.sizeZ * 0.5f);
                HE_LOG_INFO(Editor, "%s", "Editor: created a tile landscape");
            }
        }

        // The create grid in view once per visit of the form, if the camera is far
        // from it (more than four times the grid's size): the green preview at the
        // origin is the whole point of this form.
        if (!s_createFormFramed && ctx.editorCamera)
        {
            const float extent = std::max(np.sizeX, np.sizeZ);
            if (glm::length(ctx.editorCamera->position()) > 4.0f * extent + 50.0f)
                ctx.editorCamera->frameArea(glm::vec3(np.sizeX * 0.5f, 0.0f, np.sizeZ * 0.5f), np.sizeX * 0.5f, np.sizeZ * 0.5f);
            s_createFormFramed = true;
        }
    }
    else
    {
        s_createFormFramed = false;   // the next empty world frames its grid again
        // Everything below is drawn once a landscape exists. Layout, top to bottom:
        //   a card with the landscape's size and material
        //   Sculpt | Paint | Foliage | Setup, one segmented control
        //   the tab's own content, in a scrolling child
        //   the brush (profile, Radius, Falloff, Strength) pinned under it on the three
        //     tool tabs, so it never moves when the tool or the tab does
        // Setup holds what is done once rather than per stroke: material, heightmap
        // import, resolutions and the resets, and has no brush.
        HE::Ed::Help::Scope helpScope("Landscape");

        const Entity terrainEnt = terrainView.front();
        auto& tc = reg.get<TerrainComponent>(terrainEnt);

        auto* tmat = reg.try_get<MaterialComponent>(terrainEnt);
        if (!tmat)
        {
            MaterialComponent mc; mc.materialAssetId = HE::kDefaultTerrainMaterialId;
            tmat = &reg.emplace_or_replace<MaterialComponent>(terrainEnt, mc);
        }
        const MaterialAsset* lmat =
            (tmat->materialAssetId == HE::UUID{} || !ctx.contentManager)
                ? nullptr : ctx.contentManager->getMaterial(tmat->materialAssetId);
        const bool builtIn = lmat && lmat->path.rfind("mem://", 0) == 0;
        const std::string matName = !lmat ? std::string("(no material)") : lmat->name;
        // Painting is only meaningful when the assigned material DECLARES layers (a
        // Landscape Layer Blend node): those names are the paintable layers, in
        // weightmap-channel order. The material is the source of truth for what a
        // layer means; the terrain only stores the weights.
        const std::vector<std::string> layers =
            lmat ? lmat->graphLayerNames : std::vector<std::string>{};
        if (layers.empty()) s_landscapePaint = false;
        // The foliage component and the layer the tab and the brush work on.
        auto*         folc = reg.try_get<FoliageComponent>(terrainEnt);
        FoliageLayer* fol  = folc ? folc->active() : nullptr;

        // ── The card ─────────────────────────────────────────────────────
        {
            const uint32_t res = std::clamp(tc.resolution, 2u, kTerrainMaxResolution);
            char size[96], chipLayers[32];
            std::snprintf(size, sizeof(size), "%.0f \xc3\x97 %.0f m  \xc2\xb7  %u\xc2\xb2  \xc2\xb7  %.2f m/cell",
                          tc.sizeX, tc.sizeZ, res, tc.sizeX / static_cast<float>(res - 1));
            std::snprintf(chipLayers, sizeof(chipLayers), "%zu layers", layers.size());
            if (landscapeCard(size, matName, layers.empty() ? "" : chipLayers,
                              builtIn ? "Engine Default" : ""))
            {
                s_landscapeSetup = true; s_landscapePaint = false; s_landscapeFoliage = false;
                s_landscapeWater = false;
            }
            EditorWidgets::helpForKey("Landscape/Material");
        }

        // ── Sculpt | Paint | Foliage | Water | Setup ─────────────────────
        {
            const SegCell tabs[] = {
                { "##lsSculpt",  "Sculpt",  "Landscape/Sculpt",  nullptr, true },
                { "##lsPaint",   "Paint",   "Landscape/Paint",
                  "Painting needs a material with a Landscape Layer Blend node", !layers.empty() },
                { "##lsFoliage", "Foliage", "Landscape/Foliage", nullptr, true },
                { "##lsWater",   "Water",   "Landscape/Water",   nullptr, true },
                { "##lsSetup",   "Setup",   "Landscape/Setup",   nullptr, true },
            };
            const int active = s_landscapeSetup ? 4 : s_landscapeWater ? 3
                             : s_landscapeFoliage ? 2 : s_landscapePaint ? 1 : 0;
            const int pick = segmented(tabs, 5, 5, active);
            if (pick >= 0)
            {
                s_landscapePaint   = pick == 1;
                s_landscapeFoliage = pick == 2;
                s_landscapeWater   = pick == 3;
                s_landscapeSetup   = pick == 4;
            }
        }

        const bool sculptTab   = !s_landscapePaint && !s_landscapeFoliage && !s_landscapeWater
                              && !s_landscapeSetup;
        const bool mountainTab = sculptTab && s_terrainTool == TerrainTool::Mountain;
        // The brush is shown wherever a stroke can happen: not in Setup, not for Mountain
        // (an area tool with its own form), and not in Foliage until a layer exists.
        const bool brushShown = !s_landscapeSetup && !mountainTab && !(s_landscapeFoliage && !fol);
        const bool paintStrength = s_landscapePaint;
        const char* sfx = s_landscapePaint ? "paint" : s_landscapeFoliage ? "foliage"
                        : s_landscapeWater ? "water" : "brush";

        const ImGuiStyle& style = ImGui::GetStyle();
        const float footerH = brushShown
            ? 56.0f + 3.0f * (ImGui::GetFrameHeight() + style.ItemSpacing.y)
              + ImGui::GetTextLineHeight() + style.ItemSpacing.y * 3.0f + 10.0f
            : 0.0f;
        const float bodyH = std::max(80.0f, ImGui::GetContentRegionAvail().y
                                            - (brushShown ? footerH + style.ItemSpacing.y : 0.0f));

        // ═══════════════════════ the tab's content ═══════════════════════
        ImGui::BeginChild("##lsBody", ImVec2(0.0f, bodyH), ImGuiChildFlags_None);
        {
            // Released before EndChild: PopTextWrapPos acts on the CURRENT window, which
            // after EndChild is the parent.
            std::optional<EditorWidgets::WrapText> wrap;
            wrap.emplace();

            // ═════════════════════════ SETUP ═════════════════════════════
            if (s_landscapeSetup)
            {
                // ── Material ─────────────────────────────────────────────
                // Right here, not only on the Terrain entity in the Outliner: the material
                // IS a landscape authoring tool (it defines the paint layers). The
                // Landscape's MaterialComponent is what TerrainSystem propagates to the
                // chunk entities that actually render.
                sectionLabel("Material");
                ImGui::Button(((builtIn ? matName + " (engine default)" : matName) + "##lsmat").c_str(),
                              ImVec2(-FLT_MIN, 0.0f));
                EditorWidgets::helpForKey("Landscape/Material");
                if (const EditorWidgets::AssetDrop drop =
                        EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::Material, "material"))
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow();
                    tmat->materialAssetId = drop.id;
                    tmat->dirty = true;   // TerrainSystem pushes it to the chunks
                    if (ctx.renderer) ctx.renderer->InvalidateMaterial(drop.id);
                }
                if (!builtIn && lmat)
                {
                    if (EditorWidgets::button("Reset to Engine Default##lsmat"))
                    {
                        if (ctx.undoSys) ctx.undoSys->snapshotNow();
                        tmat->materialAssetId = HE::kDefaultTerrainMaterialId;
                        tmat->dirty = true;
                    }
                }
                else
                    dimText("Drag a material from the Content Browser.");

                // ── Texture group ────────────────────────────────────────
                // The group IS the landscape material (Thema 233): picking one assigns that
                // group's material and nothing else. The weightmap is one set per terrain whose
                // channel k means the same role in every group, so every painted weight survives
                // the switch; only what the channels look like (and are called) changes.
                sectionLabel("Texture Group");
                {
                    SegCell cells[HE::kAutoLandscapeGroupCount];
                    std::string ids[HE::kAutoLandscapeGroupCount];
                    for (int i = 0; i < HE::kAutoLandscapeGroupCount; ++i)
                    {
                        ids[i]   = std::string("##lsGroup") + HE::kAutoLandscapeGroups[i].name;
                        cells[i] = { ids[i].c_str(), HE::kAutoLandscapeGroups[i].name,
                                     "Landscape/Texture Group", nullptr, true };
                    }
                    const int pick = segmented(cells, HE::kAutoLandscapeGroupCount,
                                               HE::kAutoLandscapeGroupCount,
                                               terrainGroup(tc, *tmat));
                    if (pick >= 0)
                    {
                        // While the mix is on the material is the mix material: the pick only moves
                        // the group every unpainted spot starts as.
                        if (tc.groupMix) { if (ctx.undoSys) ctx.undoSys->snapshotNow("Texture Group"); tc.baseGroup = pick; }
                        else assignTextureGroup(ctx, *tmat, HE::kAutoLandscapeGroups[pick]);
                    }

                    // The group's procedural layer meshes (ferns in the Forest, tall grass in the
                    // Grassland, ...). Switching the group never touches the foliage layers; this
                    // adds the ones the group offers and the landscape lacks.
                    const int cur = terrainGroup(tc, *tmat);
                    ImGui::BeginDisabled(cur < 0);
                    if (EditorWidgets::button("Apply Group Meshes", ImVec2(-FLT_MIN, 0.0f)) && cur >= 0)
                    {
                        const int added = applyGroupMeshes(ctx, reg, terrainEnt, HE::kAutoLandscapeGroups[cur]);
                        if (added > 0) ctx.world->markHierarchyDirty();
                    }
                    ImGui::EndDisabled();
                    EditorWidgets::helpForLabel("Apply Group Meshes");

                    // ── Mix groups (Thema 233) ──────────────────────────────
                    // Turns the layers 8..11 into the four groups' shares so the Paint tab can
                    // paint any group on this terrain; the group above stays the base every
                    // texel starts as. Off again drops the shares (the look returns to the group).
                    sectionLabel("Mix Groups");
                    {
                        bool mix = tc.groupMix;
                        ImGui::BeginDisabled(cur < 0);
                        if (rowCheckbox("Mix Texture Groups", &mix))
                        {
                            if (ctx.undoSys) ctx.undoSys->snapshotNow("Mix Groups");
                            if (mix) TerrainPaint::enableGroupMix(tc, cur);
                            else     TerrainPaint::disableGroupMix(tc);
                            bindMixMaterial(ctx, *tmat, tc);
                        }
                        ImGui::EndDisabled();
                        EditorWidgets::helpForLabel("Mix Texture Groups");
                    }
                }

                // ── Foliage set ──────────────────────────────────────────
                // The material names its LandscapeFoliageLayer by UUID (the Landscape
                // Foliage node, Thema 327 step 3, MaterialAsset::foliageSetId); this is
                // the one place that materializes it onto the terrain, same button
                // precedent as "Apply Group Meshes" above (one undo snapshot, add +
                // update, never deletes). Only custom materials carry the field today —
                // the three engine materials still rely on "Apply Group Meshes".
                if (lmat && lmat->foliageSetId != HE::UUID{})
                {
                    const HE::UUID setId = lmat->foliageSetId;
                    const LandscapeFoliageLayerAsset* foliageSet =
                        ctx.contentManager ? ctx.contentManager->getLandscapeFoliageLayer(setId) : nullptr;
                    if (!foliageSet && ctx.contentManager)
                    {
                        // Passive pull (design §7): ask once per content epoch, not once
                        // per process — a set that EngineContent has not pulled yet still
                        // bumps contentEpoch() when it arrives (noteContentChanged()), and
                        // that must trigger a retry instead of leaving Apply Foliage
                        // disabled until the editor restarts. Never ensureResident here —
                        // it is synchronous and does not start a download of a set that
                        // still sits on the EngineContent server.
                        static std::unordered_map<HE::UUID, uint64_t> s_askedAt;
                        const uint64_t epoch = ctx.contentManager->contentEpoch();
                        auto it = s_askedAt.find(setId);
                        if (it == s_askedAt.end() || it->second < epoch)
                        {
                            s_askedAt[setId] = epoch;
                            ctx.contentManager->loadAssetAsync(setId);
                        }
                    }
                    sectionLabel("Foliage Set");
                    dimText("%s", foliageSet ? foliageSet->name.c_str() : "(fetching the foliage set\xe2\x80\xa6)");
                    ImGui::BeginDisabled(foliageSet == nullptr);
                    if (EditorWidgets::button("Apply Foliage", ImVec2(-FLT_MIN, 0.0f)) && foliageSet)
                    {
                        const int touched = applyFoliageSet(ctx, reg, terrainEnt, setId, *foliageSet);
                        if (touched > 0) ctx.world->markHierarchyDirty();
                    }
                    ImGui::EndDisabled();
                    EditorWidgets::helpForLabel("Apply Foliage");
                }

                // ── Heightmap ────────────────────────────────────────────
                drawHeightmapBlock(ctx, terrainEnt);

                // ── Resolution ───────────────────────────────────────────
                // Changing either would throw the painted data away, so they are locked once
                // anything is painted. Drags (one step per pixel, so 1024 is reachable;
                // double-click types it), with the number centred like the other values.
                sectionLabel("Resolution");
                {
                    int wres = static_cast<int>(tc.weightRes);
                    rowLabel("Weightmap");
                    ImGui::BeginDisabled(!tc.layerWeights.empty());
                    if (ImGui::DragInt("##weightmap", &wres, 1.0f, 32, 2048))
                        tc.weightRes = static_cast<uint32_t>(std::clamp(wres, 32, 2048));
                    EditorWidgets::helpForLabel("Weightmap##paint");
                    ImGui::EndDisabled();
                }
                if (fol)
                {
                    int mres = static_cast<int>(fol->maskRes);
                    rowLabel("Foliage mask");
                    ImGui::BeginDisabled(!fol->densityMask.empty());
                    if (ImGui::DragInt("##foliagemask", &mres, 1.0f, 32, 2048))
                        fol->maskRes = static_cast<uint32_t>(std::clamp(mres, 32, 2048));
                    EditorWidgets::helpForLabel("Mask##foliage");
                    ImGui::EndDisabled();
                }
                dimText(fol ? "Each locks once something is painted into it."
                            : "It locks once something is painted into it.");

                // ── Reset ────────────────────────────────────────────────
                sectionLabel("Reset");
                bool firstReset = true;
                auto resetButton = [&](const char* label) {
                    const float bw = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f;
                    if (!firstReset && ImGui::GetContentRegionAvail().x > bw + style.ItemSpacing.x)
                        ImGui::SameLine();
                    firstReset = false;
                    const bool pressed = EditorWidgets::removeButton(label);
                    EditorWidgets::helpForLabel(label);
                    return pressed;
                };
                if (resetButton("Reset Sculpting"))
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow();
                    tc.sculptHeights.clear();
                    tc.dirty = true;
                }
                if (resetButton("Clear Paint") && !tc.layerWeights.empty())
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow();
                    tc.layerWeights.clear();   // back to "everything is layer 0"
                    tc.layerWeights2.clear();  // layers 4..7 (and any group share) go with it
                    tc.layerWeights3.clear();  // and layers 8..11
                    TerrainPaint::disableGroupMix(tc);  // the shares lived in the weights just cleared
                    bindMixMaterial(ctx, *tmat, tc);
                    tc.weightsDirty = true;
                }
                if (fol)
                {
                    // Two ways back: bare ground to paint the meadows INTO, or the uniform
                    // layer as if nothing had been painted.
                    if (resetButton("Erase Everywhere"))
                    {
                        if (ctx.undoSys) ctx.undoSys->snapshotNow();
                        FoliagePaint::fillMask(*fol, 0.0f);
                    }
                    if (resetButton("Reset Mask") && !fol->densityMask.empty())
                    {
                        if (ctx.undoSys) ctx.undoSys->snapshotNow();
                        FoliagePaint::clearMask(*fol);   // back to a uniform scatter
                    }
                }

                // ── Far landscape ────────────────────────────────────────
                // The pictures the distant chunks draw with, baked here instead of
                // only on export (LandscapeFarBake.h). When it runs on its own is
                // the Preferences setting.
                sectionLabel("Far Landscape");
                {
                    using FB = LandscapeFarBake::State;
                    const FB fb = LandscapeFarBake::state(ctx);
                    dimText("%s", fb == FB::UpToDate ? "Baked; the far chunks draw the baked tiles."
                                : fb == FB::Stale    ? "Changed since the last bake; the far chunks draw the live material."
                                                     : "Not baked yet; the far chunks draw the live material.");
                    const int mode = ctx.editorConfig.LandscapeFarBake;
                    ImGui::BeginDisabled(mode == 0);
                    if (EditorWidgets::button("Bake Far Landscape"))
                    {
                        std::string summary;
                        const bool ok = LandscapeFarBake::bakeNow(ctx, &summary);
                        HE::Ed::notify(ok ? HE::Ed::NoteLevel::Info : HE::Ed::NoteLevel::Important,
                                       ok ? "Far landscape baked" : "The far landscape was not baked", summary);
                    }
                    EditorWidgets::helpForLabel("Bake Far Landscape");
                    ImGui::EndDisabled();
                    dimText("%s", mode == 0 ? "Off in Preferences: only the export bakes it."
                                : mode == 2 ? "Automatic: it bakes again a few seconds after the last change."
                                            : "Manual: bake again after changes (Automatic is in Preferences).");
                    if (!LandscapeFarBake::lastSummary().empty())
                        dimText("%s", LandscapeFarBake::lastSummary().c_str());
                }

                // ── Tile world (topic 355, step 9) ───────────────────────
                // The single landscape onto the tile world: streamed tiles, the far image, a virtual texture that stays
                // sharp on a 100 km world. LandscapeWorldTools::startConvertScene keeps a copy of the scene and saves it.
                sectionLabel("Tile World");
                {
                    static std::string s_convertWhy;
                    const bool running = LandscapeWorldTools::convertRunning();
                    ImGui::BeginDisabled(running);
                    if (EditorWidgets::button("Convert to Tile World"))
                        s_convertWhy = LandscapeWorldTools::startConvertScene(ctx);
                    EditorWidgets::helpForLabel("Convert to Tile World");
                    ImGui::EndDisabled();
                    dimText("%s", running ? "Converting: the tile pack is being written..."
                                          : s_convertWhy.empty() ? "Moves the scene so the landscape starts at (0, 0); the old scene is kept as a copy."
                                                                 : s_convertWhy.c_str());
                }
            }
            // ═════════════════════════ PAINT ═════════════════════════════
            else if (s_landscapePaint)
            {
                // The list is the material's, so a group switch (or a material with fewer
                // layers) changes its length: the index is clamped every frame, never kept.
                s_paintLayer = std::clamp(s_paintLayer, 0, static_cast<int>(layers.size()) - 1);

                // ── Groups (Thema 233) ──────────────────────────────────────
                // Every texture group is a brush here, all of them on the one landscape. The
                // first pick of a group other than the terrain's own turns the mix on (Setup
                // "Mix Texture Groups"); the stroke then marks the texel as the picked group's AND
                // paints the chosen layer of that group, so "Forest / Mossy Rock" is one pick
                // of the group and one of the layer below.
                const int ownGroup = terrainGroup(tc, *tmat);
                if (ownGroup >= 0)
                {
                    SegCell gcells[HE::kAutoLandscapeGroupCount];
                    std::string gids[HE::kAutoLandscapeGroupCount];
                    for (int g = 0; g < HE::kAutoLandscapeGroupCount; ++g)
                    {
                        gids[g]   = std::string("##lsActive") + HE::kAutoLandscapeGroups[g].name;
                        gcells[g] = { gids[g].c_str(), HE::kAutoLandscapeGroups[g].name,
                                      "Landscape/Active Group", nullptr, true };
                    }
                    if (!tc.groupMix) s_activeGroup = ownGroup;
                    sectionLabel("Group");
                    const int gpick = segmented(gcells, HE::kAutoLandscapeGroupCount,
                                                HE::kAutoLandscapeGroupCount, s_activeGroup);
                    if (gpick >= 0)
                    {
                        if (gpick != ownGroup && !tc.groupMix)
                        {
                            if (ctx.undoSys) ctx.undoSys->snapshotNow("Mix Groups");
                            TerrainPaint::enableGroupMix(tc, ownGroup);
                            bindMixMaterial(ctx, *tmat, tc);
                        }
                        s_activeGroup = gpick;
                    }
                }
                s_activeGroup = std::clamp(s_activeGroup, 0, HE::kAutoLandscapeGroupCount - 1);

                // Under the group picker, so each heading sits above its own control.
                sectionLabel("Layer");
                if (const int grp = HE::autoLandscapeGroupOfMaterial(tmat->materialAssetId); grp >= 0)
                    dimText("%s group: Auto picks by slope and height, the others paint over it.",
                            HE::kAutoLandscapeGroups[grp].name);

                // The group's own names for the four role layers (Forest Floor, Roots, ...); Auto
                // and Puddles are the same in every group.
                std::vector<std::string> layerNames = layers;
                const int activeGroup = tc.groupMix ? s_activeGroup : ownGroup;
                if (activeGroup >= 0)
                    for (int r = 0; r < HE::kAutoLandscapeRoleCount; ++r)
                        if (r + 1 < static_cast<int>(layers.size()))
                            layerNames[static_cast<size_t>(r + 1)] = HE::kAutoLandscapeGroups[activeGroup].roleLabels[r];
                {
                    // One row per layer: a swatch, the name, the share of the landscape it
                    // covers right now (the mean weight, refreshed with every weightmap upload)
                    // and a thin bar of that share. The chosen one is outlined.
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    const float rowH = ImGui::GetFrameHeight() * 1.45f;
                    for (int i = 0; i < static_cast<int>(layers.size()); ++i)
                    {
                        ImGui::PushID(i);
                        const ImVec2 p = ImGui::GetCursorScreenPos();
                        const float  w = ImGui::GetContentRegionAvail().x;
                        const bool   on = s_paintLayer == i;
                        if (ImGui::InvisibleButton("##layer", ImVec2(w, rowH))) s_paintLayer = i;
                        const bool hov = ImGui::IsItemHovered();
                        // The label is a layer NAME out of the material, so there is
                        // nothing to look up by label here.
                        EditorWidgets::helpForKey("Landscape/Layer");
                        if (on)
                        {
                            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rowH),
                                              (ImGui::GetColorU32(ImGuiCol_ButtonActive) & 0x00FFFFFFu) | 0x30000000u, 5.0f);
                            dl->AddRect(p, ImVec2(p.x + w, p.y + rowH), ImGui::GetColorU32(ImGuiCol_ButtonActive), 5.0f);
                        }
                        else if (hov)
                            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rowH), ImGui::GetColorU32(ImGuiCol_FrameBgHovered), 5.0f);
                        const float pct = i < kTerrainMaxLayers
                            ? std::clamp(tc.avgLayerWeights[i], 0.0f, 1.0f) * 100.0f : 0.0f;
                        const float sw = rowH - 10.0f;
                        const ImU32 colr = layerColour(layers[i]);
                        dl->AddRectFilled(ImVec2(p.x + 6.0f, p.y + 5.0f), ImVec2(p.x + 6.0f + sw, p.y + 5.0f + sw), colr, 4.0f);
                        const float tx = p.x + sw + 16.0f;
                        const float ty = p.y + 4.0f;
                        dl->AddText(ImVec2(tx, ty), ImGui::GetColorU32(ImGuiCol_Text), layerNames[i].c_str());
                        char share[16];
                        std::snprintf(share, sizeof(share), "%.0f %%", pct);
                        const float shareW = ImGui::CalcTextSize(share).x;
                        dl->AddText(ImVec2(p.x + w - shareW - 8.0f, ty), ImGui::GetColorU32(ImGuiCol_TextDisabled), share);
                        const float bx0 = tx, bx1 = p.x + w - 8.0f, by = p.y + rowH - 9.0f;
                        dl->AddRectFilled(ImVec2(bx0, by), ImVec2(bx1, by + 4.0f), ImGui::GetColorU32(ImGuiCol_Separator), 2.0f);
                        dl->AddRectFilled(ImVec2(bx0, by), ImVec2(bx0 + (bx1 - bx0) * pct * 0.01f, by + 4.0f), colr, 2.0f);
                        ImGui::PopID();
                    }
                }
                ImGui::Spacing();
                if (EditorWidgets::button("Fill With Layer"))
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow("Fill Landscape Layer");
                    TerrainPaint::fillLayer(tc, s_paintLayer);
                }
                EditorWidgets::helpForLabel("Fill With Layer");
                ImGui::SameLine();
                if (EditorWidgets::removeButton("Clear Paint") && !tc.layerWeights.empty())
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow();
                    tc.layerWeights.clear();   // back to "everything is layer 0"
                    tc.layerWeights2.clear();  // layers 4..7 (and any group share) go with it
                    tc.layerWeights3.clear();  // and layers 8..11
                    TerrainPaint::disableGroupMix(tc);  // the shares lived in the weights just cleared
                    bindMixMaterial(ctx, *tmat, tc);
                    tc.weightsDirty = true;
                }
                EditorWidgets::helpForLabel("Clear Paint");
                // What Ctrl does is the pinned brush block's footer, once for every tab.
                dimText("Strength 1 takes a spot over at once; lower builds up the longer you hold.");
            }
            // ═════════════════════════ FOLIAGE ═══════════════════════════
            else if (s_landscapeFoliage)
            {
                if (!folc)
                {
                    // The layers are the terrain entity's own FoliageComponent - the same one
                    // "Add Component" in Details would put there.
                    dimText("This landscape has no foliage layer yet.");
                    if (EditorWidgets::primaryButton("Add Foliage Layer", ImVec2(-FLT_MIN, 0.0f)))
                    {
                        if (ctx.undoSys) ctx.undoSys->snapshotNow();
                        reg.emplace<FoliageComponent>(terrainEnt, FoliageComponent{});
                        ctx.world->markHierarchyDirty();
                    }
                    EditorWidgets::helpForLabel("Add Foliage Layer");
                }
                else
                {
                    // Which layer the brush paints: one row per kind of plant, the same
                    // list as the Foliage component's in Details, sharing its choice
                    // (FoliageComponent::activeLayer). The number is what it scattered.
                    sectionLabel("Layers");
                    {
                        ImDrawList* dl = ImGui::GetWindowDrawList();
                        const float rowH = ImGui::GetFrameHeight() * 1.2f;
                        const int   on   = static_cast<int>(folc->activeIndex());
                        for (int i = 0; i < static_cast<int>(folc->layers.size()); ++i)
                        {
                            const FoliageLayer& l = folc->layers[static_cast<size_t>(i)];
                            ImGui::PushID(i);
                            const ImVec2 p = ImGui::GetCursorScreenPos();
                            const float  w = ImGui::GetContentRegionAvail().x;
                            if (ImGui::InvisibleButton("##follayer", ImVec2(w, rowH))) folc->activeLayer = i;
                            const bool hov = ImGui::IsItemHovered();
                            // The label is the layer's own name, so it is looked up by key.
                            EditorWidgets::helpForKey("Landscape/Foliage Layer");
                            if (i == on)
                            {
                                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rowH),
                                                  (ImGui::GetColorU32(ImGuiCol_ButtonActive) & 0x00FFFFFFu) | 0x30000000u, 5.0f);
                                dl->AddRect(p, ImVec2(p.x + w, p.y + rowH), ImGui::GetColorU32(ImGuiCol_ButtonActive), 5.0f);
                            }
                            else if (hov)
                                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rowH), ImGui::GetColorU32(ImGuiCol_FrameBgHovered), 5.0f);
                            const float ty = p.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
                            const std::string name = foliageLayerLabel(l, static_cast<size_t>(i));
                            // A hidden layer reads dimmed, as it is in the viewport.
                            dl->AddText(ImVec2(p.x + 8.0f, ty),
                                        ImGui::GetColorU32(l.visible ? ImGuiCol_Text : ImGuiCol_TextDisabled), name.c_str());
                            char count[24];
                            std::snprintf(count, sizeof(count), "%zu", l.cachedInstances.size());
                            const float countW = ImGui::CalcTextSize(count).x;
                            dl->AddText(ImVec2(p.x + w - countW - 8.0f, ty), ImGui::GetColorU32(ImGuiCol_TextDisabled), count);
                            ImGui::PopID();
                        }
                    }
                    if (folc->layers.size() < FoliageComponent::kMaxLayers)
                    {
                        if (EditorWidgets::button("Add Foliage Layer##more"))
                        {
                            if (ctx.undoSys) ctx.undoSys->snapshotNow("Add Foliage Layer");
                            folc->addLayer();
                        }
                        EditorWidgets::helpForLabel("Add Foliage Layer##more");
                    }
                    // The choice may have changed and the list may have grown (moving it).
                    fol = folc->active();

                    // What grows: the mesh and material live on the layer, and without a
                    // mesh the brush paints a mask nobody can see.
                    sectionLabel("Layer");
                    // In the label column, like the Density row under them.
                    EditorWidgets::Row::InlineLabels slotColumn;
                    if (EditorWidgets::assetDropSlot(ctx, "Mesh", fol->meshAssetId,
                            HE::AssetType::StaticMesh, "folmesh",
                            "(none \xe2\x80\x94 drop a mesh here)", "static mesh",
                            /*showClear=*/true) != EditorWidgets::SlotAction::None)
                        fol->dirty = true;
                    EditorWidgets::helpForKey("Foliage/Mesh");
                    if (EditorWidgets::assetDropSlot(ctx, "Material", fol->materialAssetId,
                            HE::AssetType::Material, "folmat",
                            "(none \xe2\x80\x94 the mesh's own)", "material",
                            /*showClear=*/true) != EditorWidgets::SlotAction::None)
                    {
                        fol->dirty = true;
                        if (ctx.renderer && fol->materialAssetId != HE::UUID{})
                            ctx.renderer->InvalidateMaterial(fol->materialAssetId);
                    }
                    EditorWidgets::helpForKey("Foliage/Material");
                    rowLabel("Density");
                    ImGui::DragFloat("##foliage_density", &fol->density, 0.01f, 0.001f, 10.0f, "%.3f /m\xc2\xb2");
                    EditorWidgets::helpForLabel("Density##foliage");
                    if (ImGui::IsItemDeactivatedAfterEdit()) fol->dirty = true;

                    // Grow | Erase: one choice, one control.
                    sectionLabel("Mode");
                    {
                        const SegCell modes[] = {
                            { "##folGrow",  "Grow",  "Landscape/Grow",  nullptr, true },
                            { "##folErase", "Erase", "Landscape/Erase", nullptr, true },
                        };
                        const int pick = segmented(modes, 2, 2, s_foliageErase ? 1 : 0);
                        if (pick >= 0) s_foliageErase = pick == 1;
                    }
                    if (!s_foliageErase)
                    {
                        float pct = s_foliageTarget * 100.0f;
                        rowLabel("Target");
                        if (ImGui::SliderFloat("##foliage_target", &pct, 0.0f, 100.0f, "%.0f %%"))
                            s_foliageTarget = std::clamp(pct / 100.0f, 0.0f, 1.0f);
                        EditorWidgets::helpForLabel("Target Density##foliage");
                    }
                    if (fol->densityMask.empty())
                        dimText("Instances: %zu (uniform)", fol->cachedInstances.size());
                    else
                        dimText("Instances: %zu (%.0f %% of the landscape)",
                                fol->cachedInstances.size(), FoliagePaint::coverage(*fol) * 100.0f);
                }
            }
            // ═════════════════════════ WATER ═════════════════════════════
            // The brush writes the landscape's water field, the model the lake tool
            // shares. The brush's own numbers (Radius, Falloff, Strength) are the
            // pinned ones below; what is here is what only water has.
            else if (s_landscapeWater)
            {
                namespace WF = HE::water;

                // Paint | Erase: one choice, one control. Ctrl+drag swaps them while held.
                sectionLabel("Mode");
                {
                    const SegCell modes[] = {
                        { "##watPaint", "Paint", "Landscape/Paint Water", nullptr, true },
                        { "##watErase", "Erase", "Landscape/Erase Water", nullptr, true },
                    };
                    const int pick = segmented(modes, 2, 2, s_waterErase ? 1 : 0);
                    if (pick >= 0) s_waterErase = pick == 1;
                }

                // The surface height: either the ground under the first point of
                // the stroke plus a little, or a number. A stroke pressed on
                // water that is already there ignores both and goes on at that
                // water's level.
                sectionLabel("Level");
                rowCheckbox("From Ground##water", &s_waterFromGround);
                EditorWidgets::helpForLabel("From Ground##water");
                if (s_waterFromGround)
                {
                    rowLabel("Above Ground");
                    ImGui::DragFloat("##water_offset", &s_waterOffset, 0.05f, -20.0f, 50.0f, "%.2f m");
                    EditorWidgets::helpForLabel("Above Ground##water");
                }
                else
                {
                    rowLabel("Level");
                    ImGui::DragFloat("##water_level", &s_waterLevel, 0.1f, -10000.0f, 10000.0f, "%.2f m");
                    EditorWidgets::helpForLabel("Level##water");
                }
                s_waterOffset = std::clamp(s_waterOffset, -20.0f, 50.0f);

                // The bed: the ground under the brush goes down to a floor below
                // the level while you paint, so the pond has a depth.
                sectionLabel("Ground");
                rowCheckbox("Dig Bed##water", &s_waterDig);
                EditorWidgets::helpForLabel("Dig Bed##water");
                ImGui::BeginDisabled(!s_waterDig);
                rowLabel("Max Depth");
                ImGui::DragFloat("##water_depth", &s_waterDigDepth, 0.05f, 0.0f, 200.0f, "%.2f m");
                EditorWidgets::helpForLabel("Max Depth##water");
                rowLabel("Slope");
                ImGui::DragFloat("##water_slope", &s_waterBedSlope, 0.005f, HE::water::kMinBedSlope, HE::water::kMaxBedSlope, "%.3f");
                EditorWidgets::helpForLabel("Slope##water");
                rowLabel("Bed Roughness");
                ImGui::SliderFloat("##water_rough", &s_waterBedRough, 0.0f, 1.0f, "%.2f");
                EditorWidgets::helpForLabel("Bed Roughness##water");
                s_waterDigDepth = std::max(0.0f, s_waterDigDepth);
                s_waterBedSlope = std::clamp(s_waterBedSlope, HE::water::kMinBedSlope, HE::water::kMaxBedSlope);
                s_waterBedRough = std::clamp(s_waterBedRough, 0.0f, 1.0f);
                dimText("Full depth %.1f m from the shore", s_waterDigDepth / s_waterBedSlope);
                ImGui::EndDisabled();
                rowCheckbox("Close Bed on Erase##water", &s_waterCloseBed);
                EditorWidgets::helpForLabel("Close Bed on Erase##water");
                EditorWidgets::checkbox("Flow From Slope##water", &s_waterAutoFlow);
                EditorWidgets::helpForLabel("Flow From Slope##water");
                EditorWidgets::checkbox("Follow Slope##water", &s_waterFollow);
                EditorWidgets::helpForLabel("Follow Slope##water");

                // The grid the water lives on: cells per side over the whole
                // landscape. A drag like the weightmap's, applied when the field is
                // let go rather than per step - a resample per step would blur the
                // shape - as one undo step.
                sectionLabel("Water Grid");
                {
                    int wres = s_waterResEditing ? s_waterResEdit : static_cast<int>(tc.water.res);
                    rowLabel("Resolution");
                    if (ImGui::DragInt("##water_res", &wres, 1.0f, 32, 2048))
                    {
                        s_waterResEdit    = wres;
                        s_waterResEditing = true;
                    }
                    EditorWidgets::helpForLabel("Resolution##water");
                    if (ImGui::IsItemDeactivatedAfterEdit() && s_waterResEditing)
                    {
                        s_waterResEditing = false;
                        const uint32_t want = static_cast<uint32_t>(std::clamp(s_waterResEdit, 32, 2048));
                        if (want != tc.water.res)
                        {
                            if (ctx.undoSys) ctx.undoSys->snapshotNow("Water Grid");
                            WF::setResolution(tc, want);
                        }
                    }
                }
                dimText("%.1f m per cell", tc.sizeX / static_cast<float>(std::max(1u, tc.water.res)));

                // The water's waves as real geometry (GPU tessellation of the engine water material's
                // Static Switch "Tessellation"): a landscape-wide switch, like the shore clipping.
                {
                    bool tess = tc.water.tessellation;
                    if (rowCheckbox("Tessellation##water", &tess))
                    {
                        if (ctx.undoSys) ctx.undoSys->snapshotNow("Water Tessellation");
                        tc.water.tessellation = tess;
                    }
                    EditorWidgets::helpForLabel("Tessellation##water");
                    // Its own line: beside the box it would follow the box's hidden label.
                    dimText("Per-body height and coast fade: Tessellated Waves, below.");
                }

                ImGui::Spacing();
                dimText("Drag in the viewport to paint water.");
                if (tc.water.bodies.empty())
                    dimText("No water on this landscape yet.");
                else
                    dimText("%zu water bod%s, %u wet cells", tc.water.bodies.size(),
                            tc.water.bodies.size() == 1 ? "y" : "ies", tc.water.wetCells());

                // ── The bodies: what is a lake and what is a pond ────────────
                // A painted pond has no outline; "To Lake" reads its shore, draws a
                // closed spline through it and hands the pond to that spline, so
                // its points can reshape it from then on. A lake shows where its
                // spline is. One undo step each.
                if (!tc.water.bodies.empty())
                {
                    sectionLabel("Bodies");
                    namespace L = HE::water::lake;
                    for (const WF::Body& b : tc.water.bodies)
                    {
                        ImGui::PushID(static_cast<int>(b.id));
                        const Entity sp = b.fromSpline() ? ctx.world->findByEntityId(b.sourceSpline) : entt::null;
                        // Several lakes on one landscape used to all read "Lake 1",
                        // "Lake 2", ... — a numbered body id, nothing a human ever
                        // named. A lake spawned as its own actor (or renamed in the
                        // Outliner) has a NameComponent on its spline; show that
                        // instead, so this row reads as ITS lake, not a slot in an
                        // anonymous list (Thema 174 Schritt 14's "not a flat list").
                        char label[96];
                        if (!b.fromSpline())
                            std::snprintf(label, sizeof label, "Pond %u", static_cast<unsigned>(b.id));
                        else if (sp == entt::null)
                            std::snprintf(label, sizeof label, "Lake %u, spline gone", static_cast<unsigned>(b.id));
                        else
                        {
                            const auto* n = ctx.world->registry().try_get<NameComponent>(sp);
                            if (n && !n->name.empty())
                                std::snprintf(label, sizeof label, "%s", n->name.c_str());
                            else
                                std::snprintf(label, sizeof label, "Lake %u", static_cast<unsigned>(b.id));
                        }
                        ImGui::Text("%s: level %.2f m, %u cells", label, b.level, tc.water.wetCells(b.id));
                        if (!b.fromSpline())
                        {
                            if (EditorWidgets::button("To Lake"))
                            {
                                const L::Outline o = L::extractOutline(tc, b.id);
                                if (!o.ok)
                                    s_waterNote = "This water is too small or too thin to outline.";
                                else
                                {
                                    if (ctx.undoSys) ctx.undoSys->snapshotNow("Water To Lake");
                                    const uint16_t id = b.id;       // convertBody may not move the body, but the loop holds a reference
                                    const L::Converted cv = L::convertBody(*ctx.world, terrainEnt, id);
                                    if (cv.spline == entt::null)
                                        s_waterNote = cv.error;
                                    else
                                    {
                                        char line[200];
                                        std::snprintf(line, sizeof line, "Lake drawn with %u points%s%s", cv.points,
                                                      cv.islands ? "; the island inside is filled" : "",
                                                      cv.pieces > 1 ? "; smaller pieces stay as brush water" : "");
                                        s_waterNote = line;
                                        // Over to the Spline tool with the new spline selected: its
                                        // points are what edits the lake now.
                                        ctx.selection.clear();
                                        ctx.selection.add(cv.spline);
                                        ctx.editorConfig.mode = EditorMode::Spline;
                                        if (ctx.noteEntityEdited) ctx.noteEntityEdited(terrainEnt);
                                    }
                                }
                                ImGui::PopID();
                                break;      // the body list may have changed under the loop
                            }
                            EditorWidgets::helpForLabel("To Lake");
                        }
                        else if (sp != entt::null)
                        {
                            if (EditorWidgets::button("Select Spline"))
                            {
                                ctx.selection.clear();
                                ctx.selection.add(sp);
                                ctx.editorConfig.mode = EditorMode::Spline;
                            }
                            EditorWidgets::helpForLabel("Select Spline");
                        }
                        else if (EditorWidgets::button("Detach"))
                        {
                            if (ctx.undoSys) ctx.undoSys->snapshotNow("Detach Lake");
                            L::detach(tc, b.id);
                            ImGui::PopID();
                            break;
                        }
                        else
                            EditorWidgets::helpForLabel("Detach");

                        // ── What this water does to a body in it (Thema 179) ─────
                        // HE::water::BodyPhysics: floats what is lighter than Density, drags
                        // what moves through it, carries it along with Flow, and rings when
                        // something falls in. Every write goes through water::setPhysics,
                        // which holds the numbers to their bounds and tells the physics the
                        // field changed; it rebuilds no surface and never touches
                        // TerrainComponent::dirty (that would rebuild every chunk). Undo is the
                        // Details panel's own pair: the scene is stashed when a control is
                        // first touched and committed when it is let go, so a drag is ONE step.
                        // The water is in the scene, so its settings save, load, undo and
                        // copy with it.
                        const ImGuiTreeNodeFlags physFlags = ImGuiTreeNodeFlags_SpanAvailWidth;
                        const bool physOpen = ImGui::TreeNodeEx("Physics##wphys", physFlags);
                        EditorWidgets::helpForLabel("Physics##wphys");
                        if (physOpen)
                        {
                            WF::BodyPhysics ph = b.physics;
                            bool physEdited = false;
                            // stashPre() takes what capturePre() last saw, and nothing in this
                            // panel calls capturePre() every frame the way the Details panel
                            // does: so the scene is captured here, at the moment the control is
                            // grabbed and before this frame's write below (the gizmo does the same).
                            const auto track = [&]
                            {
                                if (!ctx.undoSys) return;
                                if (ImGui::IsItemActivated())
                                {
                                    ctx.undoSys->capturePre();
                                    ctx.undoSys->stashPre("Water Physics");
                                }
                                if (ImGui::IsItemDeactivatedAfterEdit()) ctx.undoSys->commitPending();
                            };
                            const auto physDrag = [&](const char* label, const char* itemId, const char* help,
                                                      float* value, float speed, float lo, float hi, const char* fmt)
                            {
                                rowLabel(label);
                                if (ImGui::DragFloat(itemId, value, speed, lo, hi, fmt)) physEdited = true;
                                track();
                                EditorWidgets::helpForLabel(help);
                            };

                            if (EditorWidgets::checkbox("Enabled##wphys", &ph.enabled)) physEdited = true;
                            track();
                            EditorWidgets::helpForLabel("Enabled##wphys");
                            ImGui::BeginDisabled(!ph.enabled);
                            physDrag("Density", "##wphys_density", "Density##wphys", &ph.density,
                                     5.0f, WF::kMinDensity, WF::kMaxDensity, "%.0f kg/m3");
                            physDrag("Linear Drag", "##wphys_ldrag", "Linear Drag##wphys", &ph.linearDrag,
                                     0.01f, 0.0f, WF::kMaxDrag, "%.2f");
                            physDrag("Angular Drag", "##wphys_adrag", "Angular Drag##wphys", &ph.angularDrag,
                                     0.005f, 0.0f, WF::kMaxDrag, "%.3f");
                            physDrag("Flow X", "##wphys_fx", "Flow##wphys", &ph.flow.x,
                                     0.02f, -WF::kMaxFlow, WF::kMaxFlow, "%.2f m/s");
                            physDrag("Flow Z", "##wphys_fz", "Flow##wphys", &ph.flow.y,
                                     0.02f, -WF::kMaxFlow, WF::kMaxFlow, "%.2f m/s");
                            physDrag("Splash", "##wphys_splash", "Splash##wphys", &ph.splash,
                                     0.01f, 0.0f, WF::kMaxSplash, "%.2f");
                            ImGui::EndDisabled();
                            // Body::flowAuto: the water brush derives Flow from the ground.
                            bool flowAuto = b.flowAuto;
                            if (EditorWidgets::checkbox("Flow From Slope##wphysauto", &flowAuto))
                            {
                                if (ctx.undoSys)
                                {
                                    ctx.undoSys->capturePre();
                                    ctx.undoSys->stashPre("Water Flow From Slope");
                                }
                                WF::setFlowAuto(tc, b.id, flowAuto);
                                if (ctx.undoSys) ctx.undoSys->commitPending();
                            }
                            EditorWidgets::helpForLabel("Flow From Slope##wphysauto");
                            if (physEdited && ph != b.physics)
                                WF::setPhysics(tc, b.id, ph);
                            ImGui::TreePop();
                        }

                        // ── What this body looks like from BELOW its surface (Thema 185) ─
                        // HE::water::UnderwaterFogParams: the post-processing stage's own
                        // tint/fog, read every frame off RenderWorld::underwaterCamera —
                        // separate from this material's own ShallowColor/DeepColor/Turbidity
                        // (which shade looking DOWN into the water and never read scene
                        // depth). Every write goes through water::setUnderwaterFog, which
                        // holds the numbers to their bounds and bumps the revision; it
                        // rebuilds no surface, same as Physics above.
                        const bool fogOpen = ImGui::TreeNodeEx("Underwater Fog##wfog", physFlags);
                        EditorWidgets::helpForLabel("Underwater Fog##wfog");
                        if (fogOpen)
                        {
                            WF::UnderwaterFogParams fog = b.underwaterFog;
                            bool fogEdited = false;
                            const auto trackFog = [&]
                            {
                                if (!ctx.undoSys) return;
                                if (ImGui::IsItemActivated())
                                {
                                    ctx.undoSys->capturePre();
                                    ctx.undoSys->stashPre("Underwater Fog");
                                }
                                if (ImGui::IsItemDeactivatedAfterEdit()) ctx.undoSys->commitPending();
                            };

                            rowLabel("Shallow Color");
                            if (ImGui::ColorEdit3("##wfog_shallow", &fog.shallowColor.x, ImGuiColorEditFlags_Float))
                                fogEdited = true;
                            trackFog();
                            EditorWidgets::helpForLabel("Shallow Color##wfog");

                            rowLabel("Deep Color");
                            if (ImGui::ColorEdit3("##wfog_deep", &fog.deepColor.x, ImGuiColorEditFlags_Float))
                                fogEdited = true;
                            trackFog();
                            EditorWidgets::helpForLabel("Deep Color##wfog");

                            rowLabel("Density");
                            if (ImGui::DragFloat("##wfog_density", &fog.density, 0.01f, 0.0f,
                                                 WF::kMaxUnderwaterDensity, "%.2f /m"))
                                fogEdited = true;
                            trackFog();
                            EditorWidgets::helpForLabel("Density##wfog");

                            rowLabel("Depth Curve");
                            if (ImGui::DragFloat("##wfog_falloff", &fog.falloff, 0.02f, WF::kMinUnderwaterFalloff,
                                                 WF::kMaxUnderwaterFalloff, "%.2f"))
                                fogEdited = true;
                            trackFog();
                            EditorWidgets::helpForLabel("Depth Curve##wfog");

                            if (fogEdited && fog != b.underwaterFog)
                                WF::setUnderwaterFog(tc, b.id, fog);
                            ImGui::TreePop();
                        }

                        // ── Tessellated waves of this body ───────────────────────────────
                        // HE::water::TessellationParams: how high the real waves stand and how
                        // far from the coast they grow in. A river wants a fraction of what a
                        // sea does, so it is per body. Only acts while the landscape's
                        // Tessellation switch (above) is on, so the rows grey out otherwise.
                        const bool tessOpen = ImGui::TreeNodeEx("Tessellated Waves##wtess", physFlags);
                        EditorWidgets::helpForLabel("Tessellated Waves##wtess");
                        if (tessOpen)
                        {
                            WF::TessellationParams tp = b.tessellation;
                            bool tpEdited = false;
                            const auto trackTess = [&]
                            {
                                if (!ctx.undoSys) return;
                                if (ImGui::IsItemActivated())
                                {
                                    ctx.undoSys->capturePre();
                                    ctx.undoSys->stashPre("Tessellated Waves");
                                }
                                if (ImGui::IsItemDeactivatedAfterEdit()) ctx.undoSys->commitPending();
                            };
                            ImGui::BeginDisabled(!tc.water.tessellation);
                            rowLabel("Wave Height");
                            if (ImGui::DragFloat("##wtess_height", &tp.height, 0.01f, 0.0f, HE::water::kMaxTessHeight, "%.2f x"))
                                tpEdited = true;
                            trackTess();
                            EditorWidgets::helpForLabel("Wave Height##wtess");
                            rowLabel("Coast Fade");
                            if (ImGui::DragFloat("##wtess_shore", &tp.shoreWidth, 0.02f, HE::water::kMinTessShore,
                                                 HE::water::kMaxTessShore, "%.2f m"))
                                tpEdited = true;
                            trackTess();
                            EditorWidgets::helpForLabel("Coast Fade##wtess");
                            ImGui::EndDisabled();
                            if (tpEdited && tp != b.tessellation)
                                WF::setTessellation(tc, b.id, tp);
                            ImGui::TreePop();
                        }

                        // ── Refracted light from the surface (Thema 185 Schritt 3) ───────
                        // HE::water::UnderwaterCausticsParams: the net of bright lines the
                        // waves throw onto what lies below, painted by the caustic pass
                        // (fed by Physics/WaterWaves.h, the engine water's own wave trains).
                        // Same write path as the fog above: water::setUnderwaterCaustics.
                        const bool cauOpen = ImGui::TreeNodeEx("Refracted Light##wcau", physFlags);
                        EditorWidgets::helpForLabel("Refracted Light##wcau");
                        if (cauOpen)
                        {
                            WF::UnderwaterCausticsParams cau = b.underwaterCaustics;
                            bool cauEdited = false;
                            const auto trackCau = [&]
                            {
                                if (!ctx.undoSys) return;
                                if (ImGui::IsItemActivated())
                                {
                                    ctx.undoSys->capturePre();
                                    ctx.undoSys->stashPre("Refracted Light");
                                }
                                if (ImGui::IsItemDeactivatedAfterEdit()) ctx.undoSys->commitPending();
                            };

                            rowLabel("Intensity");
                            if (ImGui::DragFloat("##wcau_intensity", &cau.intensity, 0.01f, 0.0f,
                                                 WF::kMaxCausticsIntensity, "%.2f"))
                                cauEdited = true;
                            trackCau();
                            EditorWidgets::helpForLabel("Intensity##wcau");

                            rowLabel("Scale");
                            if (ImGui::DragFloat("##wcau_scale", &cau.scale, 0.01f, WF::kMinCausticsScale,
                                                 WF::kMaxCausticsScale, "%.2f"))
                                cauEdited = true;
                            trackCau();
                            EditorWidgets::helpForLabel("Scale##wcau");

                            rowLabel("Speed");
                            if (ImGui::DragFloat("##wcau_speed", &cau.speed, 0.01f, 0.0f,
                                                 WF::kMaxCausticsSpeed, "%.2f"))
                                cauEdited = true;
                            trackCau();
                            EditorWidgets::helpForLabel("Speed##wcau");

                            rowLabel("Fade Depth");
                            if (ImGui::DragFloat("##wcau_depth", &cau.depth, 0.1f, WF::kMinCausticsDepth,
                                                 WF::kMaxCausticsDepth, "%.1f m"))
                                cauEdited = true;
                            trackCau();
                            EditorWidgets::helpForLabel("Fade Depth##wcau");

                            if (cauEdited && cau != b.underwaterCaustics)
                                WF::setUnderwaterCaustics(tc, b.id, cau);
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                    if (!s_waterNote.empty()) EditorWidgets::hint("%s", s_waterNote.c_str());
                }

                ImGui::Spacing();
                if (EditorWidgets::removeButton("Clear All Water") &&
                    (!tc.water.bodies.empty() || !tc.water.coverage.empty()))
                {
                    if (ctx.undoSys) ctx.undoSys->snapshotNow("Clear Water");
                    const uint32_t keepRes = tc.water.res;   // clearAll puts the default back
                    WF::clearAll(tc);
                    tc.water.res = keepRes;
                }
                EditorWidgets::helpForLabel("Clear All Water");
            }
            // ═════════════════════════ SCULPT ════════════════════════════
            else
            {
                // Six brushes and the Mountain area tool, one armed: what the mouse will do
                // in the viewport. Mountain is not a brush - it marks an area and acts once.
                {
                    struct Tool { const char* label; const char* tip; };
                    static const Tool kTools[] = {
                        { "Raise",    "Pull the ground up" },
                        { "Lower",    "Push the ground down" },
                        { "Smooth",   "Average out the neighbourhood" },
                        { "Flatten",  "Level towards the first height touched" },
                        { "Ramp",     "Blend between two heights along the drag" },
                        { "Roughen",  "Add noise to the surface" },
                        { "Mountain", "Grow a mountain in the area you drag out" },
                    };
                    // Keyed by the tool's own label - the entries say what a drag actually
                    // does, which the four-word tips could only hint at.
                    static const char* kToolHelp[] = {
                        "Landscape/Raise",   "Landscape/Lower",   "Landscape/Smooth",
                        "Landscape/Flatten", "Landscape/Ramp",    "Landscape/Roughen",
                        "Landscape/Mountain",
                    };
                    static const char* kToolId[] = {
                        "##lsTool0", "##lsTool1", "##lsTool2", "##lsTool3", "##lsTool4", "##lsTool5", "##lsTool6",
                    };
                    static_assert(sizeof(kTools) / sizeof(kTools[0]) == sizeof(kToolHelp) / sizeof(kToolHelp[0]));
                    static_assert(sizeof(kTools) / sizeof(kTools[0]) == sizeof(kToolId) / sizeof(kToolId[0]));
                    static_assert(sizeof(kTools) / sizeof(kTools[0]) == static_cast<size_t>(TerrainTool::Mountain) + 1);
                    SegCell cells[7];
                    for (int i = 0; i < 7; ++i)
                        cells[i] = { kToolId[i], kTools[i].label, kToolHelp[i], kTools[i].tip, true };
                    const int pick = segmented(cells, 7, 4, static_cast<int>(s_terrainTool));
                    if (pick >= 0) s_terrainTool = static_cast<TerrainTool>(pick);
                }

                if (mountainTab)
                {
                    // The area's shape: a dragged rectangle grows the ellipse inscribed in it, a
                    // circle is dragged from its centre out to its rim.
                    sectionLabel("Mountain");
                    {
                        const SegCell shapes[] = {
                            { "##mtRect",   "Rectangle", "Landscape/Rectangle", nullptr, true },
                            { "##mtCircle", "Circle",    "Landscape/Circle",    nullptr, true },
                        };
                        const int pick = segmented(shapes, 2, 2, s_mountainShape == MountainShape::Circle ? 1 : 0);
                        if (pick >= 0) s_mountainShape = pick == 1 ? MountainShape::Circle : MountainShape::Rectangle;
                    }
                    ImGui::Spacing();
                    rowLabel("Max Height");
                    ImGui::DragFloat("##mountain_maxh", &s_mountain.maxHeight, 0.5f, -2000.0f, 2000.0f, "%.1f m");
                    EditorWidgets::helpForLabel("Max Height##mountain");
                    rowLabel("Roughness");
                    ImGui::SliderFloat("##mountain_rough", &s_mountain.roughness, 0.0f, 1.0f, "%.2f");
                    EditorWidgets::helpForLabel("Roughness##mountain");
                    rowLabel("Octaves");
                    ImGui::SliderInt("##mountain_oct", &s_mountain.octaves, 1, 12);
                    EditorWidgets::helpForLabel("Octaves##mountain");
                    if (ImGui::TreeNodeEx("More (Falloff, Frequency, Seed)##mountainmore", ImGuiTreeNodeFlags_DefaultOpen))
                    {
                        rowLabel("Falloff");
                        ImGui::DragFloat("##mountain_falloff", &s_mountain.falloff, 0.5f, 0.0f, 5000.0f, "%.1f m");
                        EditorWidgets::helpForLabel("Falloff##mountain");
                        rowLabel("Frequency");
                        ImGui::DragFloat("##mountain_freq", &s_mountain.frequency, 0.02f, 0.1f, 16.0f, "%.2f");
                        EditorWidgets::helpForLabel("Frequency##mountain");
                        rowLabel("Seed");
                        ImGui::DragInt("##mountain_seed", &s_mountain.seed, 1, 0, 0x7fffffff);
                        EditorWidgets::helpForLabel("Seed##mountain");
                        if (EditorWidgets::button("New Seed##mountain"))
                        {
                            // Any other seed: a fresh mountain from the same settings.
                            static std::mt19937 rng{ std::random_device{}() };
                            const int prev = s_mountain.seed;
                            while (s_mountain.seed == prev)
                                s_mountain.seed = static_cast<int>(rng() & 0x7fffffffu);
                        }
                        EditorWidgets::helpForLabel("New Seed##mountain");
                        ImGui::TreePop();
                    }
                    // The realistic half of the generator: all at "off" until moved.
                    if (ImGui::TreeNodeEx("Shape (Ridges, Erosion, Terraces)##mountainshape", ImGuiTreeNodeFlags_DefaultOpen))
                    {
                        rowLabel("Ridges");
                        ImGui::SliderFloat("##mountain_ridges", &s_mountain.ridges, 0.0f, 1.0f, "%.2f");
                        EditorWidgets::helpForLabel("Ridges##mountain");
                        rowLabel("Erosion");
                        ImGui::SliderFloat("##mountain_erosion", &s_mountain.erosion, 0.0f, 1.0f, "%.2f");
                        EditorWidgets::helpForLabel("Erosion##mountain");
                        rowLabel("Terraces");
                        ImGui::SliderInt("##mountain_terraces", &s_mountain.terraces, 0, 32);
                        EditorWidgets::helpForLabel("Terraces##mountain");
                        if (s_mountain.terraces > 0)
                        {
                            rowLabel("Terrace Sharpness");
                            ImGui::SliderFloat("##mountain_tsharp", &s_mountain.terraceSharpness, 0.0f, 1.0f, "%.2f");
                            EditorWidgets::helpForLabel("Terrace Sharpness##mountain");
                        }
                        ImGui::TreePop();
                    }
                    if (ImGui::TreeNodeEx("Paths##mountainpaths", ImGuiTreeNodeFlags_DefaultOpen))
                    {
                        rowLabel("Paths");
                        ImGui::SliderInt("##mountain_paths", &s_mountain.paths, 0, 8);
                        EditorWidgets::helpForLabel("Paths##mountain");
                        if (s_mountain.paths > 0)
                        {
                            rowLabel("Path Width");
                            ImGui::DragFloat("##mountain_pwidth", &s_mountain.pathWidth, 0.1f, 0.5f, 100.0f, "%.1f m");
                            EditorWidgets::helpForLabel("Path Width##mountain");
                            rowLabel("Path Max Grade");
                            ImGui::SliderFloat("##mountain_pgrade", &s_mountain.pathMaxGrade, 0.05f, 1.0f, "%.2f");
                            EditorWidgets::helpForLabel("Path Max Grade##mountain");
                            EditorWidgets::checkbox("Create Path Splines##mountain", &s_mountainSplines);
                        }
                        ImGui::TreePop();
                    }
                    s_mountain.ridges           = std::clamp(s_mountain.ridges, 0.0f, 1.0f);
                    s_mountain.erosion          = std::clamp(s_mountain.erosion, 0.0f, 1.0f);
                    s_mountain.terraces         = std::clamp(s_mountain.terraces, 0, 256);
                    s_mountain.terraceSharpness = std::clamp(s_mountain.terraceSharpness, 0.0f, 1.0f);
                    s_mountain.paths            = std::clamp(s_mountain.paths, 0, 8);
                    s_mountain.pathWidth        = std::max(0.5f, s_mountain.pathWidth);
                    s_mountain.pathMaxGrade     = std::clamp(s_mountain.pathMaxGrade, 0.02f, 2.0f);
                    s_mountain.falloff   = std::max(0.0f, s_mountain.falloff);
                    s_mountain.roughness = std::clamp(s_mountain.roughness, 0.0f, 1.0f);
                    s_mountain.octaves   = std::clamp(s_mountain.octaves, 1, 12);
                    s_mountain.frequency = std::max(0.1f, s_mountain.frequency);
                    s_mountain.seed      = std::max(0, s_mountain.seed);
                }

                // Per-tool hint - Ramp and Flatten read the point where the drag began.
                ImGui::Spacing();
                switch (s_terrainTool)
                {
                case TerrainTool::Mountain:
                    dimText(s_mountainShape == MountainShape::Circle
                                ? "Drag from the centre out to the rim; the mountain grows when you let go."
                                : "Drag across the ground to mark the area; the mountain grows when you let go.");
                    break;
                case TerrainTool::Ramp:
                    dimText("Drag from one spot to another: ramps between their heights.");
                    break;
                case TerrainTool::Flatten:
                    dimText("Flattens toward the height where the drag began.");
                    break;
                case TerrainTool::Roughen:
                    dimText("Adds fixed-noise bumps under the brush.");
                    break;
                default:
                    dimText("Drag in the viewport to sculpt.");
                    break;
                }
            }
            wrap.reset();
        }
        ImGui::EndChild();

        // ═══════════════════════ the brush, pinned ════════════════════════
        // One block for the three tools, each with its own id suffix. The profile is
        // drawn, not described: the flat core is the radius, the slope is the falloff,
        // the height is the strength. Strength has one scale here, 0..1: paint's already
        // is (the share a stroke takes); the sculpt and foliage rates run 0.1..50
        // underneath and are mapped through a square so the useful low end gets most of
        // the slider.
        if (brushShown)
        {
            ImGui::BeginChild("##lsBrush", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            {
                std::optional<EditorWidgets::WrapText> wrap;
                wrap.emplace();
                {
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    ImGui::GetWindowDrawList()->AddLine(p, ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y),
                                                        ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
                    ImGui::Dummy(ImVec2(0.0f, 2.0f));
                }
                float ui = paintStrength
                    ? std::clamp(s_paintStrength, 0.0f, 1.0f)
                    : std::sqrt(std::clamp((s_brushStrength - 0.1f) / 49.9f, 0.0f, 1.0f));
                ImU32 col = ImGui::GetColorU32(ImGuiCol_ButtonActive);
                if (s_landscapeFoliage) col = s_foliageErase ? IM_COL32(255, 110, 90, 255) : IM_COL32(120, 230, 110, 255);
                if (s_landscapeWater)   col = s_waterErase   ? IM_COL32(255, 110, 90, 255) : IM_COL32( 90, 190, 255, 255);
                brushProfile(s_brushRadius, s_falloffRadius, ui, col);

                char id[48];
                std::snprintf(id, sizeof(id), "##radius_%s", sfx);
                rowLabel("Radius");
                ImGui::SliderFloat(id, &s_brushRadius, 0.5f, 250.0f, "%.1f m", ImGuiSliderFlags_Logarithmic);
                std::snprintf(id, sizeof(id), "Radius##%s", sfx);
                EditorWidgets::helpForLabel(id);
                std::snprintf(id, sizeof(id), "##falloff_%s", sfx);
                rowLabel("Falloff");
                ImGui::SliderFloat(id, &s_falloffRadius, 0.0f, 250.0f, "%.1f m");
                std::snprintf(id, sizeof(id), "Falloff##%s", sfx);
                EditorWidgets::helpForLabel(id);
                std::snprintf(id, sizeof(id), "##strength_%s", sfx);
                rowLabel("Strength");
                if (ImGui::SliderFloat(id, &ui, 0.0f, 1.0f, "%.2f"))
                {
                    if (paintStrength) s_paintStrength = ui;
                    else               s_brushStrength = 0.1f + 49.9f * ui * ui;
                }
                if (paintStrength) EditorWidgets::helpForKey("Landscape/Paint Strength");
                else
                {
                    std::snprintf(id, sizeof(id), "Strength##%s", sfx);
                    EditorWidgets::helpForLabel(id);
                }
                s_brushRadius   = std::max(0.5f, s_brushRadius);
                s_falloffRadius = std::max(0.0f, s_falloffRadius);
                dimText("[ ] radius \xc2\xb7 Shift+[ ] falloff \xc2\xb7 Ctrl+drag does the opposite");
                wrap.reset();
            }
            ImGui::EndChild();
        }
    }
#else
	(void)ctx;
#endif // HE_IMGUI_ENABLED
}

// ── Heightmap import ─────────────────────────────────────────────────────────
// Import options that are the user's choice per import, not the terrain's:
// they stay at their last setting between imports, like the brush numbers.
static bool s_hmFlipZ         = false;
static bool s_hmAdoptRes      = false;
// The status line under the buttons: the last import's outcome, in words.
static std::string s_hmStatus;
static bool        s_hmStatusError = false;
// The file dialog's result slot. SDL calls back from the dialog, this frame or
// a later one; the block picks the path up at its next draw. Its own slot, not
// ctx.dialogBridge: that one belongs to the scene/project handler in EditorUI,
// which would read a chosen heightmap as a scene to open.
static std::string       s_hmPickPath;
static std::atomic<bool> s_hmPickReady { false };

namespace
{
	// What every import does around the numbers: the undo step before, the
	// foliage layer after (its instances stand on ground that just moved — the
	// help text on "Regenerate" says so, this saves the click).
	void finishImport(AppContext& ctx, Entity terrain, const TerrainHeightmap::Result& res)
	{
		if (!res.ok) return;
		if (auto* fol = ctx.world->registry().try_get<FoliageComponent>(terrain))
			fol->dirty = true;
	}

	std::string describe(const TerrainHeightmap::Result& res)
	{
		char buf[160];
		std::snprintf(buf, sizeof(buf), "Imported %u x %u px (%u-bit): %.1f m to %.1f m",
		              res.sourceWidth, res.sourceHeight, res.sourceBits,
		              res.minHeight, res.maxHeight);
		return buf;
	}
}

std::string applyHeightmapAsset(AppContext& ctx, Entity terrain, bool& error)
{
	error = true;
	if (!ctx.world || !ctx.contentManager) return "No world.";
	auto* tc = ctx.world->registry().try_get<TerrainComponent>(terrain);
	if (!tc) return "Not a landscape.";
	if (tc->heightmapTexture == HE::UUID{}) return "No heightmap texture is assigned.";
	// acquire, not get: a texture the Content Browser only listed is not
	// resident until something asks for its pixels.
	const auto tex = ctx.contentManager->acquireTexture(tc->heightmapTexture);
	if (!tex) return "The heightmap texture could not be loaded.";

	if (ctx.undoSys) ctx.undoSys->snapshotNow("Apply Heightmap");
	TerrainHeightmap::Options opts;
	opts.flipZ           = s_hmFlipZ;
	opts.adoptResolution = s_hmAdoptRes;
	const TerrainHeightmap::Result res = TerrainHeightmap::importTexture(*tc, *tex, opts);
	finishImport(ctx, terrain, res);
	if (!res.ok)
	{
		HE_LOG_WARN(Editor, "Heightmap import failed: %s", res.error.c_str());
		return res.error;
	}
	error = false;
	HE_LOG_INFO(Editor, "Heightmap applied from \"%s\": %u x %u", tex->name.c_str(),
	            res.sourceWidth, res.sourceHeight);
	return describe(res);
}

std::string importHeightmapFile(AppContext& ctx, Entity terrain,
                                const std::string& path, bool& error)
{
	error = true;
	if (!ctx.world) return "No world.";
	auto* tc = ctx.world->registry().try_get<TerrainComponent>(terrain);
	if (!tc) return "Not a landscape.";

	if (ctx.undoSys) ctx.undoSys->snapshotNow("Import Heightmap");
	TerrainHeightmap::Options opts;
	opts.flipZ           = s_hmFlipZ;
	opts.adoptResolution = s_hmAdoptRes;
	const TerrainHeightmap::Result res = TerrainHeightmap::importFile(*tc, path, opts);
	finishImport(ctx, terrain, res);
	if (!res.ok)
	{
		HE_LOG_WARN(Editor, "Heightmap import failed: %s", res.error.c_str());
		return res.error;
	}
	error = false;
	HE_LOG_INFO(Editor, "Heightmap imported from \"%s\": %u x %u (%u-bit)", path.c_str(),
	            res.sourceWidth, res.sourceHeight, res.sourceBits);
	return describe(res);
}

void drawHeightmapBlock(AppContext& ctx, Entity terrain)
{
#ifdef HE_IMGUI_ENABLED
	if (!ctx.world) return;
	auto* tc = ctx.world->registry().try_get<TerrainComponent>(terrain);
	if (!tc) return;

	// A file chosen since the last draw — apply it to whichever landscape
	// this block is drawn for now (there is one per scene).
	if (s_hmPickReady.load(std::memory_order_acquire))
	{
		s_hmPickReady.store(false, std::memory_order_relaxed);
		if (!s_hmPickPath.empty())
			s_hmStatus = importHeightmapFile(ctx, terrain, s_hmPickPath, s_hmStatusError);
	}

	// The tab's own caption style, and not "Heightmap": that is the slot's name
	// on the very next line.
	sectionLabel("Shape from Image");
	ImGui::PushID("hmblock");
	// One scope for both callers: the Details panel draws this under
	// "Terrain", and the buttons look their help up by label, so without this
	// push the same block would explain itself in one panel and not the other.
	HE::Ed::Help::Scope helpScope("Landscape");
	if (EditorWidgets::assetDropSlot(ctx, "Heightmap", tc->heightmapTexture,
	        HE::AssetType::Texture, "hmtex",
	        "(none — drop a greyscale texture here)", "texture",
	        /*showClear=*/true) != EditorWidgets::SlotAction::None)
		s_hmStatus.clear();
	EditorWidgets::helpForKey("Landscape/Heightmap");

	ImGui::BeginDisabled(tc->heightmapTexture == HE::UUID{});
	if (EditorWidgets::primaryButton("Apply Heightmap"))
		s_hmStatus = applyHeightmapAsset(ctx, terrain, s_hmStatusError);
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (EditorWidgets::button("Import Heightmap File..."))
	{
		s_hmStatus.clear();
		static const SDL_DialogFileFilter kFilters[] = {
			{ "Heightmaps", "png;pgm;r16;raw;jpg;jpeg;bmp;tga;psd" },
			{ "All files",  "*" },
		};
		SDL_ShowOpenFileDialog(
			[](void* /*userdata*/, const char* const* filelist, int /*filter*/)
			{
				// A cancelled dialog hands over an empty list; the block
				// then finds an empty path and does nothing.
				s_hmPickPath = (filelist && filelist[0]) ? filelist[0] : "";
				s_hmPickReady.store(true, std::memory_order_release);
			},
			nullptr,
			ctx.window ? ctx.window->GetNativeWindow() : nullptr,
			kFilters, 2, nullptr, false);
	}

	rowCheckbox("Flip Z", &s_hmFlipZ);
	rowCheckbox("Use Image Resolution", &s_hmAdoptRes);

	ImGui::TextDisabled("Black = 0 m, white = Height Scale (%.1f m).", tc->heightScale);
	ImGui::TextDisabled("Replaces the sculpt; paint and foliage stay.");
	// Failure and success are both notifications now, not a line under the buttons that
	// stays until the next click. Said once per result.
	static std::string s_hmReported;
	if (s_hmStatus.empty()) s_hmReported.clear();
	if (!s_hmStatus.empty() && s_hmStatus != s_hmReported)
	{
		s_hmReported = s_hmStatus;
		if (s_hmStatusError)
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Heightmap import failed.", s_hmStatus);
		else
			HE::Ed::notify(HE::Ed::NoteLevel::Info, "Heightmap applied", s_hmStatus);
	}
	ImGui::PopID();
#else
	(void)ctx; (void)terrain;
#endif // HE_IMGUI_ENABLED
}

} // namespace TerrainTools
