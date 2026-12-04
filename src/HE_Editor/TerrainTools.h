#pragma once
#include <HorizonScene/HorizonWorld.h>   // Entity
#include <functional>
#include <string>

struct AppContext;
struct ImVec2;
class  RenderWorld;
namespace HE { struct UUID; }
struct TerrainComponent;
struct MaterialAsset;
struct FoliageLayer;

// ── The Landscape mode's panel ───────────────────────────────────────────────
// The body of the Landscape tool panel: the Create Landscape form while the scene has no landscape, the tile world's tabs
// (LandscapeWorldTools::drawModeTab) once it has one, and the rows both share. The brushes, their state and the stroke in
// the viewport are LandscapeWorldTools'. (The single landscape's own mode went with topic 355, step 11.)
namespace TerrainTools
{
	// Body of the "Landscape###Quick Settings" window while Landscape mode is
	// active: terrain creation form, landscape material, sculpt/paint mode and
	// the brush settings. The window's Begin/End stays with the editor shell,
	// which also draws Quick Settings into the same window id in View mode.
	void renderPanel(AppContext& ctx);

	// The bodies part of the Water tab (list, To Lake, per-body switches, Clear All Water), shared with the tile world.
	void drawWaterBodies(AppContext& ctx, TerrainComponent& tc, Entity terrainEnt, bool tiles);
	// Setup's rows that act on the landscape ENTITY (its foliage layers), shared with the tile world: Apply Group Meshes for
	// texture group `group` (-1: greyed), and the material's foliage set with Apply Foliage (nothing without one).
	void applyGroupMeshesRow(AppContext& ctx, Entity terrainEnt, int group);
	void foliageSetRows(AppContext& ctx, Entity terrainEnt, const MaterialAsset* lmat);
	// The Foliage tab's layer rows on the landscape entity (list, Add Foliage Layer, the picked layer's Mesh / Material / Density).
	// Returns the picked layer, null while the entity has no Foliage component.
	FoliageLayer* foliageLayerRows(AppContext& ctx, Entity terrainEnt);
}
