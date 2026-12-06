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

// The Water tab's bodies panel (drawWaterBodies), shared with the tile world:
static int         s_waterResEdit     = 0;      // the grid slider's pending value
static bool        s_waterResEditing  = false;
static std::string s_waterNote;                 // what the last "To Lake" said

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
#endif
}

// The Water tab below the brush: the landscape's grid and tessellation switch, the bodies (To Lake / Select Spline /
// Detach, what each does to a body in it, how it looks from below) and Clear All Water. One panel for both grounds:
// `tc` is a landscape's own terrain, or (`tiles`) a stand-in that holds a tile world's bodies from its water table and
// no cells; the caller writes what changed back (LandscapeWorldTools' Water tab).
void drawWaterBodies(AppContext& ctx, TerrainComponent& tc, Entity terrainEnt, bool tiles)
{
    namespace WF = HE::water;
    HE::Ed::Help::Scope helpScope("Landscape");   // the tile world's tab has a scope of its own; these rows are the Landscape's
    // The grid's resolution is the single landscape's: a tile's water raster comes with the pack.
    if (!tiles)
    {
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
    }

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
        dimText(tiles ? "%zu water bod%s" : "%zu water bod%s, %u wet cells", tc.water.bodies.size(),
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
            if (tiles) ImGui::Text("%s: level %.2f m", label, b.level);
            else ImGui::Text("%s: level %.2f m, %u cells", label, b.level, tc.water.wetCells(b.id));
            if (!b.fromSpline())
            {
                if (EditorWidgets::button("To Lake"))
                {
                    // On a tile world the cells are in the tiles, not in this list's field: convertBody reads the
                    // outline from the region around the water and says itself when there is none.
                    if (!tiles && !L::extractOutline(tc, b.id).ok)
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

// Setup's "Apply Group Meshes" row for the landscape entity `terrainEnt` of texture group `cur` (-1: a custom material, the
// row is greyed). Shared with the tile world's Setup tab: the foliage layers live on the entity, whatever its ground is.
void applyGroupMeshesRow(AppContext& ctx, Entity terrainEnt, int cur)
{
    HE::Ed::Help::Scope helpScope("Landscape");
    entt::registry& reg = ctx.world->registry();
    // The group's procedural layer meshes (ferns in the Forest, tall grass in the
    // Grassland, ...). Switching the group never touches the foliage layers; this
    // adds the ones the group offers and the landscape lacks.
    ImGui::BeginDisabled(cur < 0);
    if (EditorWidgets::button("Apply Group Meshes", ImVec2(-FLT_MIN, 0.0f)) && cur >= 0)
    {
        const int added = applyGroupMeshes(ctx, reg, terrainEnt, HE::kAutoLandscapeGroups[cur]);
        if (added > 0) ctx.world->markHierarchyDirty();
    }
    ImGui::EndDisabled();
    EditorWidgets::helpForLabel("Apply Group Meshes");
}

// Setup's "Foliage Set" rows: the set the landscape's material `lmat` names, and Apply Foliage. Nothing for a material without one.
void foliageSetRows(AppContext& ctx, Entity terrainEnt, const MaterialAsset* lmat)
{
    HE::Ed::Help::Scope helpScope("Landscape");
    entt::registry& reg = ctx.world->registry();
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
}

// The Foliage tab's layer rows: the landscape entity's foliage layers (pick one, add one) and the picked layer's mesh, material
// and density; without a Foliage component, the button that adds it. Returns the picked layer (null without a component).
// Shared with the tile world's Foliage tab: the layers are the entity's, whatever its ground is.
FoliageLayer* foliageLayerRows(AppContext& ctx, Entity terrainEnt)
{
    HE::Ed::Help::Scope helpScope("Landscape");
    entt::registry& reg = ctx.world->registry();
    FoliageComponent* folc = reg.try_get<FoliageComponent>(terrainEnt);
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
        return nullptr;
    }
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
    FoliageLayer* fol = folc->active();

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
    return fol;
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
        // A scene of the single landscape: nothing draws or edits that any more (topic 355, step 11). It is converted to a
        // tile world when it is opened (LandscapeWorldTools::pumpConvert); until that is done, or when it could not start
        // (the notification says why), this is all the mode shows.
        HE::Ed::Help::Scope helpScope("Landscape");
        dimText("%s", LandscapeWorldTools::convertRunning()
                          ? "This scene's landscape is being converted to a tile world. Its tools appear here when the pack is written."
                          : "This scene's landscape is of the old kind. Save the scene and open it again: it is converted to a tile world then.");
    }
#else
	(void)ctx;
#endif // HE_IMGUI_ENABLED
}

} // namespace TerrainTools
