// Auto landscape material (Thema 158, Schritt 5) — the engine's ready-made terrain
// material: rock on the slopes, grass and dirt on the flats, snow above a height,
// puddles in the low spots of flat ground, texture bombing against tiling.
//
// It is an ordinary MATERIAL GRAPH built from the standard node library — no
// node of its own, no backend code. That is the point: the same codegen runs on
// all five backends, the graph opens in the material editor like any other, and
// a Material Instance tunes it through its exposed parameters. The builder below
// is the single source; the generator (landscape_tex_gen --material) writes it as
// the engine asset kAutoLandscapeMaterialPath, the headless witness and the tests
// build it from here too.
//
// Textures: the three engine arrays of docs/auto-landscape-material-textures.md
// §8 (T_Landscape_{Albedo,Normal,Mask}_Array, slices Grass, Dirt, Rock, Snow,
// WetGround; Mask = R AO, G roughness, B height) in heTexP0..2. heTexP3 stays free.
// The material reads slices 0..2 (Grass, Dirt, Rock); slice 4 (WetGround) stays in the arrays but is
// not read — puddles are an overlay, not a layer (see below). Slice 3 (Snow) is not read either since
// Thema 329 step 2: the Snow role is MF_ProceduralSnow (ProceduralSurfaceFunctions.h), made from noise
// in world space, in every group; and the Desert group's ground role is MF_ProceduralSand, so its
// slice 0 is unread too. The slices stay in the arrays so the layout (4 * V + 1) does not move.
//
// What decides a layer — the AUTOMATIC rules (all per pixel, all procedural):
//   slope    = 1 − N.y of the GEOMETRIC normal (0 flat, 1 vertical)
//   ground   = Grass, with Dirt in large noise patches and in a belt just below
//              the rock slope (scree)
//   rock     = slope past "Rock Slope", over "Rock Blend" — rock is the bulk of
//              the automatic distribution on any relief
//   snow     = world height past "Snow Height", over "Snow Blend", not on faces
//              steeper than "Snow Max Slope" (rock shows through on cliffs); plus the weather's
//              snow (MF_WeatherSnow). What the snow LOOKS like is MF_ProceduralSnow, fed the
//              weather's Snow Cover and wetness; r.snowMask stays the height snow alone.
//   puddles  = flat ground (slope < "Puddle Max Slope") in the low spots of a
//              world-space noise field (the field's minima are the "hollows"),
//              a wet rim around, standing water in the middle; never under snow.
//              An OVERLAY on the ground below, no texture layer: the rim darkens
//              and smooths what lies there, the water darkens it further and
//              turns mirror-smooth and level (its normal points straight up).
//              The slope does not multiply the water away: it lowers the water
//              level in the noise field, so a puddle shrinks into the deepest part
//              of its hollow as the ground tilts and ends on a noise contour, not
//              on a slope contour. The damp film around it fades over a wider
//              slope band (up to twice "Puddle Max Slope"), so water, damp
//              ground and dry ground are a gradient and not one line.
//              The shader has no terrain curvature, so a hollow is a basin of
//              that field — not a dip of the terrain mesh. Measured hollows need
//              a cavity channel (see docs §10, open).
//
// PAINTING on top of the automatic rules: the material declares six paint layers
// (kAutoLandscapePaintLayerNames) and the Landscape paint tool lists them.
//   Auto     what an unpainted terrain reads (the engine's 1x1 (1,0,0,0) default
//            weightmap) — the automatic rules above, unchanged. Paint it back to
//            hand a spot over to the rules again.
//   Grass / Dirt / Rock / Snow   that texture, as painted
//   Puddles  the strength of the water overlay — a painted puddle is water on any
//            slope; the automatic puddles keep to flat ground
// A texel's weights sum to 1, so the surface is Auto x automatic + Σ layer x
// texture, and the automatic puddles fade out by what has been painted over them.
// Rock stays mainly automatic: it is placed by slope with no paint needed, painting
// Rock only adds to it.
//
// Every transition is biased by the layers' height maps ("Height Blend"): rock
// texels poke through grass before the slope threshold, water fills the low
// texels of the ground below first.
//
// Tiling runs in WORLD space (world XZ / tile size), not over the terrain's
// 0..1 UV, so a texel is the same size on a 100 m and on a 4 km landscape.
// Rock, Grass and Dirt are read through texture bombing (hex tiling, one grid
// per layer shared by its albedo/normal/mask, own seed per layer). Snow used to be
// read through it too (before that plainly, docs §9.4) and is procedural now, so it
// has no tile to hide. The static switch "Texture
// Bombing" turns the bombed reads into plain ones at compile time (instance
// override → own permutation; the witness uses it as the negative control).
#pragma once

#include <MaterialGraph/MaterialGraph.h>
#include <Types/Defines.h>
#include <Types/UUID.h>

#include <cstdint>
#include <string_view>

namespace HE
{
// The engine asset the generator writes. hi 0x412 continues landscape_tex_gen's
// 0x400 block (textures 0x400..0x411).
inline constexpr char kAutoLandscapeMaterialPath[] = "Engine/Materials/M_AutoLandscape.hasset";
inline constexpr UUID kAutoLandscapeMaterialId     = { 0x0000000000000412ULL, 0x0000000000000001ULL };

inline constexpr char kAutoLandscapeAlbedoArray[] = "Engine/Textures/Landscape/T_Landscape_Albedo_Array.hasset";
inline constexpr char kAutoLandscapeNormalArray[] = "Engine/Textures/Landscape/T_Landscape_Normal_Array.hasset";
inline constexpr char kAutoLandscapeMaskArray[]   = "Engine/Textures/Landscape/T_Landscape_Mask_Array.hasset";

// The paint layers, in weightmap-channel order (a Landscape Layer Blend node's
// names, '\n'-separated → MaterialAsset::graphLayerNames → the Landscape tool's
// layer list). Auto is layer 0 on purpose: an unpainted landscape resolves to it.
// Path (channel 6) and Water (channel 7) are the paint-only layers of Thema 329: no automatic rule,
// weight 0 until painted, so a landscape painted before them shows neither. Channels 8..11 stay the
// group shares of a mixed terrain (TerrainComponent::groupMix). Water is the river-bed pebbles the
// Water tool paints along its water (WaterBrush Params::pebbleLayer); it reads the arrays' WetGround
// slice (AutoLandscapeMaterial.cpp).
inline constexpr char kAutoLandscapePaintLayerNames[] = "Auto\nGrass\nDirt\nRock\nSnow\nPuddles\nPath\nWater";
enum class AutoLandscapePaintLayer : int { Auto = 0, Grass = 1, Dirt = 2, Rock = 3, Snow = 4, Puddles = 5, Path = 6, Water = 7 };
inline constexpr int kAutoLandscapePaintLayerCount = 8;
// How far a Path texel's colour is pulled from Dirt's read toward the group's pathTone (0 = plain dirt).
inline constexpr float kAutoLandscapePathToneShare = 0.5f;

// Slice order of the three arrays (landscape_tex_gen kLayers). WetGround is slice
// 4 of the arrays only; the material does not read it (puddles are an overlay).
// It stays so the array layout and its texture ids (0x40F..0x411) do not move.
enum class AutoLandscapeLayer : int { Grass = 0, Dirt = 1, Rock = 2, Snow = 3, WetGround = 4 };

// Variants per layer (Thema 180, Schritt 3). A "role" is one of the four painted layers (Grass, Dirt,
// Rock, Snow; "texture group" below is the terrain theme and a different thing). The three arrays hold
// kAutoLandscapeRoleCount * V + 1
// slices: role g's variant v is slice g * V + v (g = Grass..Snow), the unread WetGround slice
// comes last. V is not stored anywhere: the shader takes depth / 4, so the same material renders
// the 5-slice placeholder arrays (V = 1) and a 13-slice set (V = 3) alike.
inline constexpr int kAutoLandscapeRoleCount = 4;
inline constexpr int autoLandscapeArrayDepth(int variants) { return kAutoLandscapeRoleCount * variants + 1; }
inline constexpr int autoLandscapeVariantCount(int depth)
{ return depth / kAutoLandscapeRoleCount > 1 ? depth / kAutoLandscapeRoleCount : 1; }
// The variant a hex draws: the low 8 bits of its hash's first word, scaled to 0..V-1 in integers
// (the shader's `((h.x & 255u) * uint(V)) >> 8u`, which every backend computes bit for bit).
inline constexpr int autoLandscapeVariantOf(uint32_t hashX, int variants)
{ return static_cast<int>(((hashX & 255u) * static_cast<uint32_t>(variants)) >> 8u); }
// Slice of layer `group`'s variant `variant` in an array `depth` slices deep; clamped into the
// array like the shader does, so a shorter array can never read outside itself.
inline constexpr int autoLandscapeSliceOf(int group, int variant, int depth)
{
    const int s = group * autoLandscapeVariantCount(depth) + variant;
    return s < 0 ? 0 : (s > depth - 1 ? depth - 1 : s);
}

// The inverse, for whoever assembles the arrays: which (layer, variant) slice `slice` holds.
// Layers are AutoLandscapeLayer values; the last slice (4 * V) is WetGround, variant 0.
inline constexpr void autoLandscapeSliceSource(int slice, int variants, int& layer, int& variant)
{
    if (slice >= kAutoLandscapeRoleCount * variants) { layer = kAutoLandscapeRoleCount; variant = 0; return; }
    layer = slice / variants;
    variant = slice % variants;
}

// ── Texture groups (Thema 233) ────────────────────────────────────────────────
// A texture group is a terrain THEME: one landscape material with its own three arrays, chosen per
// terrain through MaterialComponent::materialAssetId (the material id IS the group). Every group is
// the same graph skeleton — roles, slice layout (4 * V + 1), the Groups pin, the 13 parameters and the
// six paint-layer channels do not change; a group differs by the files its roles read, the names it
// gives the paint layers, and the default values of a few parameters. Mountains is the original
// material, byte for byte (the members above are its row).
enum class AutoLandscapeGroupId : int { Mountains = 0, Forest = 1, Grassland = 2, Desert = 3 };
inline constexpr int kAutoLandscapeGroupCount = 4;

struct AutoLandscapeGroup
{
    AutoLandscapeGroupId id;
    const char* name;
    UUID        materialId;
    const char* materialPath;
    const char* arrayPaths[3];      // Albedo, Normal, Mask: the heTexP0..2 order of the graph
    const char* paintLayerNames;    // '\n'-separated, kAutoLandscapePaintLayerNames' channel order
    const char* roleLabels[4];      // the group's name for role Grass, Dirt, Rock, Snow
    // Path's worn-ground tone (linear RGB): Path reads Dirt's texture and pulls its colour half way
    // (kAutoLandscapePathToneShare) to this, since there is no room for a texture of its own.
    float       pathTone[3];
    // The default value of the parameters a group tunes (the others keep the Mountains value).
    float rockSlope, dirtAmount, snowHeight;
    // Role 0 (the ground everything else lies on) is made by MF_ProceduralSand instead of read from
    // the arrays: its albedo / normal / AO / roughness / height come from the function in world
    // space, so the group's first array slice is never read. Desert only (Thema 329, step 2).
    bool proceduralSand = false;
    // The slope where the large rock takes over from the medium one (Boulder Slope, see the rock sizes
    // below); it must be above rockSlope. Per group, because the groups' rock starts at different slopes.
    float boulderSlope = 0.40f;
    // The Rock role is three textures by slope instead of one: variant 0 of the role's slices is the
    // medium rock, variant 1 the large one (steep faces), variant 2 the small one (stones on gentle
    // slopes), each at its own tile size and blended by slope. On a one-variant array the three read
    // the same slice (one rock at three tilings). Off = one rock texture, the variants random per hex.
    bool rockBySize = true;
};

// Ids, in landscape_tex_gen's 0x400 block: 0x412 is Mountains, 0x413 / 0x414 are the weather
// functions (WeatherMaterialFunctions.h — the ContentManager keeps ONE entry per UUID, so a clash
// loads the group's material as a function), a group takes its material id and the three ids after
// it for its arrays (0x415..0x418 Forest, 0x419..0x41C Grassland). Desert takes 0x4A0..0x4A3: the
// three ids left under 0x420 are one short of a group, 0x420..0x42E are the loose maps and
// 0x430..0x498 the variants (kMaxVariants 8 of 5 layers), so the first block clear of both is 0x4A0.
// 0x41D / 0x41E are the procedural snow and sand functions (ProceduralSurfaceFunctions.h), 0x41F is the trail
// clipmap's runtime texture (TrailClipmap.h) and 0x499 the season function (SeasonMaterialFunctions.h).
inline constexpr AutoLandscapeGroup kAutoLandscapeGroups[kAutoLandscapeGroupCount] = {
    { AutoLandscapeGroupId::Mountains, "Mountains",
      kAutoLandscapeMaterialId, kAutoLandscapeMaterialPath,
      { kAutoLandscapeAlbedoArray, kAutoLandscapeNormalArray, kAutoLandscapeMaskArray },
      kAutoLandscapePaintLayerNames, { "Grass", "Dirt", "Rock", "Snow" },
      { 0.311f, 0.251f, 0.184f },   // path: sRGB (150, 136, 118)
      0.12f, 0.35f, 60.0f, false, 0.40f },
    { AutoLandscapeGroupId::Forest, "Forest",
      { 0x0000000000000415ULL, 0x0000000000000001ULL }, "Engine/Materials/M_AutoLandscape_Forest.hasset",
      { "Engine/Textures/Landscape/T_Landscape_Forest_Albedo_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Forest_Normal_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Forest_Mask_Array.hasset" },
      "Auto\nForest Floor\nRoots\nMossy Rock\nSnow\nPuddles\nPath\nWater",
      { "Forest Floor", "Roots", "Mossy Rock", "Snow" },
      { 0.190f, 0.128f, 0.066f },   // path: sRGB (120, 100, 74)
      0.10f, 0.50f, 2000.0f, false, 0.35f },
    { AutoLandscapeGroupId::Grassland, "Grassland",
      { 0x0000000000000419ULL, 0x0000000000000001ULL }, "Engine/Materials/M_AutoLandscape_Grassland.hasset",
      { "Engine/Textures/Landscape/T_Landscape_Grassland_Albedo_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Grassland_Normal_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Grassland_Mask_Array.hasset" },
      "Auto\nMeadow\nBare Soil\nStones\nSnow\nPuddles\nPath\nWater",
      { "Meadow", "Bare Soil", "Stones", "Snow" },
      { 0.399f, 0.302f, 0.139f },   // path: sRGB (168, 148, 104)
      0.20f, 0.20f, 2000.0f, false, 0.40f },
    // Untuned first numbers (Thema 233 step 6): sand holds steep dune flanks, so rock shows late, little
    // hardpan, no snow in reach.
    { AutoLandscapeGroupId::Desert, "Desert",
      { 0x00000000000004A0ULL, 0x0000000000000001ULL }, "Engine/Materials/M_AutoLandscape_Desert.hasset",
      { "Engine/Textures/Landscape/T_Landscape_Desert_Albedo_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Desert_Normal_Array.hasset",
        "Engine/Textures/Landscape/T_Landscape_Desert_Mask_Array.hasset" },
      "Auto\nSand\nHardpan\nSandstone\nSnow\nPuddles\nPath\nWater",
      { "Sand", "Hardpan", "Sandstone", "Snow" },
      { 0.560f, 0.399f, 0.235f },   // path: sRGB (196, 168, 132)
      0.30f, 0.15f, 2000.0f, true, 0.55f },
};

inline constexpr const AutoLandscapeGroup& autoLandscapeGroup(AutoLandscapeGroupId id)
{ return kAutoLandscapeGroups[static_cast<int>(id)]; }

// The group whose material is `id`, or -1 (a custom landscape material, a scene saved before groups
// that names none, ...). A terrain bound to Mountains' id is the Mountains group like it always was.
inline constexpr int autoLandscapeGroupOfMaterial(const UUID& id)
{
    for (int i = 0; i < kAutoLandscapeGroupCount; ++i)
        if (kAutoLandscapeGroups[i].materialId == id) return i;
    return -1;
}

// ── Seasons (Thema 330 step 5, docs/seasons-plan-2026-12-04.md 3d) ─────────────────────────────
// Three ways a role follows the season, cheapest first (Connor, 7.12.: stone does not change, earth is coloured, leaves
// lie on the forest floor instead of a texture per season):
//   * nothing: rock (and the procedural snow / sand) look the same all year;
//   * a colour: `tint` roles multiply their albedo by kAutoLandscapeSeasonTint, blended by MF_Season's four weights
//     (summer is white, so summer is the material as it was);
//   * own textures: only the grass roles. The arrays then hold more BLOCKS than the four roles: block b is V slices
//     (b * V + variant), the four summer blocks first (role r = block r), then one block per (role, season) with a
//     texture, in role then season order. A season without one reads the summer block. The Groups pin is the block
//     count, so V = depth / blocks in the shader like before; the last slice stays WetGround (unread).
// And `leafRole`: in autumn (and fading through winter) role 0 is covered in patches by a leaf texture that is already
// in the group's arrays (leafRole's variant leafVariant), so the forest floor needs no season set at all.
// Season order is MF_Season's: 0 spring, 1 summer, 2 autumn, 3 winter.
inline constexpr int kAutoLandscapeSeasonCount = 4;
inline constexpr const char* kAutoLandscapeSeasonNames[kAutoLandscapeSeasonCount] = { "Spring", "Summer", "Autumn", "Winter" };
// Linear albedo factors of a tinted role: spring damp and a touch green, autumn warm, winter dull and dark.
inline constexpr float kAutoLandscapeSeasonTint[kAutoLandscapeSeasonCount][3] = {
    { 0.84f, 0.86f, 0.80f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 0.88f, 0.74f }, { 0.76f, 0.76f, 0.78f } };
struct AutoLandscapeSeasonLayout
{
    int  blocks;                                                     // summer blocks (4) + season blocks
    int  block[kAutoLandscapeRoleCount][kAutoLandscapeSeasonCount];  // [role][season] -> block
    bool tint[kAutoLandscapeRoleCount];                              // the role's albedo takes the season colour
    int  leafRole = -1, leafVariant = 0;                             // the leaf cover on role 0 (-1: none)
};
inline constexpr AutoLandscapeSeasonLayout autoLandscapeSeasonLayout(AutoLandscapeGroupId id)
{
    switch (id)
    {
        case AutoLandscapeGroupId::Mountains:   // Grass has its own seasons, Dirt is coloured, Rock stays
            return { 7, { { 4, 0, 5, 6 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } }, { false, true, false, false } };
        case AutoLandscapeGroupId::Grassland:   // Meadow has its own seasons, Bare Soil is coloured, Stones stay
            return { 7, { { 4, 0, 5, 6 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } }, { false, true, false, false } };
        case AutoLandscapeGroupId::Forest:      // floor and roots coloured, leaves from Roots' third variant (forest_leaves_02)
            return { 4, { { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } }, { true, true, false, false }, 1, 2 };
        default:                                // Desert: sand, hardpan and sandstone do not change
            return { 4, { { 0, 0, 0, 0 }, { 1, 1, 1, 1 }, { 2, 2, 2, 2 }, { 3, 3, 3, 3 } }, { false, false, false, false } };
    }
}
// Does `role` read anything but its summer block?
inline constexpr bool autoLandscapeRoleHasSeasons(const AutoLandscapeSeasonLayout& l, int role)
{
    for (int s = 0; s < kAutoLandscapeSeasonCount; ++s)
        if (l.block[role][s] != role) return true;
    return false;
}
// Does the group follow the season at all (blocks, a tint or leaves)?
inline constexpr bool autoLandscapeHasSeasons(const AutoLandscapeSeasonLayout& l)
{
    if (l.blocks > kAutoLandscapeRoleCount || l.leafRole >= 0) return true;
    for (bool t : l.tint) if (t) return true;
    return false;
}

// ── The mix material (Thema 233): all four groups on one terrain ──────────────────────────────
// A terrain with TerrainComponent::groupMix on binds this material instead of its group's. It reads
// the groups' shares (weight layers 8..11, the Landscape Group Pick node), takes the two strongest
// groups of a fragment and reads THEIR slices of three FAT arrays: slice = (group * 4 + role), one
// variant per role (V = depth / 16 in the shader, so 16 slices = V 1), roles Grass / Dirt / Rock /
// Snow in the group's slot order. Snow is the procedural function in every group and Desert's role 0
// is the procedural sand, so those two slices are placeholders no fragment reads. The tuned parameters
// (Rock Slope, Dirt Amount, Snow Height) are Mountains' for the whole terrain: a decision, not a
// limit (per-group values would cost ALU per fragment, see docs/landscape-3-0-mix-render-*.md).
// Ids: the 0x4A4..0x4A7 block (material, then its three arrays), clear of Desert's 0x4A0..0x4A3.
inline constexpr UUID kAutoLandscapeMixMaterialId = { 0x00000000000004A4ULL, 0x0000000000000001ULL };
inline constexpr char kAutoLandscapeMixMaterialPath[] = "Engine/Materials/M_AutoLandscape_Mix.hasset";
inline constexpr char kAutoLandscapeMixAlbedoArray[]  = "Engine/Textures/Landscape/T_Landscape_Mix_Albedo_Array.hasset";
inline constexpr char kAutoLandscapeMixNormalArray[]  = "Engine/Textures/Landscape/T_Landscape_Mix_Normal_Array.hasset";
inline constexpr char kAutoLandscapeMixMaskArray[]    = "Engine/Textures/Landscape/T_Landscape_Mix_Mask_Array.hasset";
inline constexpr int  kAutoLandscapeMixDepth = kAutoLandscapeGroupCount * kAutoLandscapeRoleCount;   // slices per variant: the fat arrays hold V times this
inline constexpr int  autoLandscapeMixSlice(int group, int role) { return group * kAutoLandscapeRoleCount + role; }
inline constexpr bool isAutoLandscapeMixMaterial(const UUID& id) { return id == kAutoLandscapeMixMaterialId; }

// Which group (and map: 0 Albedo, 1 Normal, 2 Mask) a texture path is an array of; -1 if none.
// `path` is compared the way graphTexturePaths store it ("Engine/Textures/...").
inline int autoLandscapeGroupOfArray(const char* path, int* map = nullptr)
{
    if (!path) return -1;
    for (int i = 0; i < kAutoLandscapeGroupCount; ++i)
        for (int m = 0; m < 3; ++m)
            if (std::string_view(path) == kAutoLandscapeGroups[i].arrayPaths[m])
            {
                if (map) *map = m;
                return i;
            }
    return -1;
}

// Exposed parameter names (HeParams slots, Material Instance overrides) and the
// static switch. Kept here so the witness and the tests cannot drift from the graph.
inline constexpr char kAutoLandscapeParamGroundTile[]     = "Ground Tile Size";
inline constexpr char kAutoLandscapeParamRockTile[]       = "Rock Tile Size";
inline constexpr char kAutoLandscapeParamBombCell[]       = "Bombing Cell";
inline constexpr char kAutoLandscapeParamRockSlope[]      = "Rock Slope";
inline constexpr char kAutoLandscapeParamRockBlend[]      = "Rock Blend";
inline constexpr char kAutoLandscapeParamHeightBlend[]    = "Height Blend";
inline constexpr char kAutoLandscapeParamSlopeBreakup[]   = "Slope Breakup";
inline constexpr char kAutoLandscapeParamDirtAmount[]     = "Dirt Amount";
inline constexpr char kAutoLandscapeParamDirtSize[]       = "Dirt Patch Size";
inline constexpr char kAutoLandscapeParamSnowHeight[]     = "Snow Height";
inline constexpr char kAutoLandscapeParamSnowBlend[]      = "Snow Blend";
inline constexpr char kAutoLandscapeParamSnowMaxSlope[]   = "Snow Max Slope";
inline constexpr char kAutoLandscapeParamPuddleAmount[]   = "Puddle Amount";
inline constexpr char kAutoLandscapeParamPuddleMaxSlope[] = "Puddle Max Slope";
inline constexpr char kAutoLandscapeSwitchBombing[]       = "Texture Bombing";
// The procedural surfaces. These were packed when a graph had 16 HeParams slots and 13 were taken:
// one Vec4 each (x..w in the order named here), plus the snow's colour as a colour picker. The sand's
// colour is the reference's mean and stays baked. The budget is kMatMaxParams (32) since the RVT work
// (MaterialParamLimits.h), so packing is no longer forced, but the layout is serialized in the
// materials and the witness, so keep it; the Desert uses 17 of 32 (autoLandscapeParamCount).
inline constexpr char kAutoLandscapeParamSnowColor[]      = "Snow Color";
inline constexpr char kAutoLandscapeParamSnowLook[]       = "Snow Look";  // Grain, Drift, Glitter, Softness
inline constexpr char kAutoLandscapeParamSandLook[]       = "Sand Look";  // Grain Size (m), Ripple, Ripple Size (m), Glitter
// The three rock sizes of a group with rockBySize: the tile size of the large and the small rock texture
// ("Rock Tile Size" stays the medium one) and the slope where the large rock takes over. The small -> medium
// change sits halfway between "Rock Slope" and Boulder Slope.
inline constexpr char kAutoLandscapeParamBoulderTile[]    = "Boulder Tile Size";
inline constexpr char kAutoLandscapeParamPebbleTile[]     = "Pebble Tile Size";
inline constexpr char kAutoLandscapeParamBoulderSlope[]   = "Boulder Slope";
inline constexpr int  kAutoLandscapeParamCount            = 16;   // every group; the Desert adds Sand Look
inline constexpr int  kAutoLandscapeRockSizeParamCount    = 3;    // the three above, in a rockBySize group
// The role variants the three rock sizes read (see AutoLandscapeGroup::rockBySize).
inline constexpr int  kAutoLandscapeRockVariantMedium     = 0;
inline constexpr int  kAutoLandscapeRockVariantLarge      = 1;
inline constexpr int  kAutoLandscapeRockVariantSmall      = 2;
inline constexpr int  autoLandscapeParamCount(const AutoLandscapeGroup& g)
{ return kAutoLandscapeParamCount + (g.proceduralSand ? 1 : 0) + (g.rockBySize ? kAutoLandscapeRockSizeParamCount : 0); }

// Trails fade out between these camera distances (metres): the clipmap window is 128 m wide and wraps, so
// it only belongs to the place within 64 m of the camera (Trails/TrailClipmap.h).
inline constexpr float kTrailFadeStart = 46.0f;
inline constexpr float kTrailFadeEnd   = 58.0f;

// What the Output node shows. Lit is the material. The mask views are UNLIT
// debug views over the very same mask nodes (the witness's numeric oracle):
//   MasksRockSnowWater  R = rock, G = snow, B = standing water
//   MasksDirtWet        R = dirt, G = wet ground (puddle rim + water), B = flat
//   Normal              the final world normal × 0.5 + 0.5 (the Normal pin's input)
//   Surface             R = AO, G = roughness, B = 0 (the AO / Roughness pins' inputs)
//   BaseColor           the final albedo (the BaseColor pin's input), unlit: what the far-landscape
//                       bake photographs (docs/landscape-hlod-baked-material-2026-11-02.md)
enum class AutoLandscapeView : uint8_t { Lit, MasksRockSnowWater, MasksDirtWet, Normal, Surface, BaseColor };

struct AutoLandscapeGraph
{
    MaterialGraph graph;
    // Node ids of the AUTOMATIC masks (Float on pin 0), for debug wiring and tests —
    // the painted weights are not in them (the witness reads them on an unpainted
    // terrain, where Auto = 1 and painted = 0, so they are also what is drawn there).
    int output = 0, slope = 0, dirtMask = 0, rockMask = 0, snowMask = 0,
        flatMask = 0, wetMask = 0, waterMask = 0;
    // The Lit view without displacement is split at an RVT Write / RVT Read pair (Thema 335 step 4): the ids of the two
    // nodes, 0 in every other view. Before the Write: the layer blend of the groups (the mix material included), texture
    // bombing, the slope blend, the painted layers. After the Read: snow, the procedural sand's ripples, puddles and
    // wetness, trails. With RVT off (matRvtEnabled) the pair is inlined and the graph computes everything per pixel.
    int rvtWrite = 0, rvtRead = 0;
};

// The RVT the Lit view writes and reads.
inline constexpr char kAutoLandscapeRvtName[] = "Landscape";

// `group` picks the three arrays the roles read, the paint-layer names and the defaults of the tuned
// parameters; the default (Mountains) builds exactly the graph this material always had.
// `mixed` builds the mix material above instead (the group then only names the parameter defaults,
// Mountains).
// `displacement` (Lit view only) wires the Displacement pin: the final blended texture height (the arrays'
// mask B, painted weights and puddles included) minus 0.5, times kAutoLandscapeDisplacementMetres, so the
// terrain's chunk meshes are tessellated near the camera and pushed along their normal by the texture's
// own relief (Thema 207's GPU tessellation; the shipped materials are built without it, byte for byte as before).
// `seasons` (Thema 330 step 5, not for the mix material) reads the group's season blocks (autoLandscapeSeasonLayout): each
// role with seasons reads the block of MF_Season's Season A and Season B and blends them by its Blend. Only for arrays
// packed with those blocks (landscape_tex_gen --pack-group --seasons); off builds the graph byte for byte as before.
HE_API AutoLandscapeGraph buildAutoLandscapeGraph(AutoLandscapeView view = AutoLandscapeView::Lit,
                                                  AutoLandscapeGroupId group = AutoLandscapeGroupId::Mountains,
                                                  bool mixed = false, bool displacement = false,
                                                  bool seasons = false);
// Metres a full height range (0..1) of the texture moves the surface; the tessellation clamps to half of it.
inline constexpr float kAutoLandscapeDisplacementMetres = 0.5f;
} // namespace HE
