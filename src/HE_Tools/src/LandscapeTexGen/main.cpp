// landscape_tex_gen — generates the PLACEHOLDER textures of the auto landscape
// material (Thema 158) as loose .hasset files (Texture), written via
// ContentManager::saveAsset so the byte layout is identical to imported textures.
//
// Usage:  landscape_tex_gen <output-dir>
//   <output-dir> is the folder the .hasset files are written into (e.g.
//   EditorDeps/EngineContent/Textures/Landscape). It is used verbatim as the
//   ContentManager content root, and each texture is saved under "<Name>.hasset".
//
//          landscape_tex_gen <output-dir> --pack <png-dir> [--size N]
//   packs REAL textures: reads <Layer>_<Map>.png (Albedo, Normal, Roughness, AO,
//   Height — the names docs/auto-landscape-material-textures.md §4.3 asks for; the
//   ambientCG / Poly Haven spellings Color, NormalGL, AmbientOcclusion,
//   Displacement are accepted too) from <png-dir>, writes the per-layer
//   T_Landscape_<Layer>_{Albedo,Normal,Mask}.hasset (Mask = R AO, G roughness,
//   B height; a missing AO is white, a missing height is mid-grey) and assembles
//   the three _Array textures. A layer with no files keeps its placeholder look,
//   scaled to the pack size, so the arrays stay one size. Point <output-dir> at
//   <YourProject>/Content/Engine/Textures/Landscape to override the shipped
//   placeholders for that one project, without touching the repo.
//
//          landscape_tex_gen <output-dir> --loose <png-dir> [--size N]
//   writes the maps --pack hides inside the packed _Mask as loose textures of their
//   own, T_Landscape_<Layer>_{Roughness,AO,Height}.hasset (linear, RGBA8 grey, one
//   mip like an imported PNG). _Albedo and _Normal are already loose per layer, so
//   they are not written a second time. Touches nothing --pack or the placeholders
//   wrote, and takes a UUID block of its own (kLooseIndexBase).
//
//   --group G (Forest/Grassland/Desert, Thema 233) turns both modes into the
//   group's own: <Role>_<Map>.png, <Role> = the group's roleLabels with the space
//   removed (AutoLandscapeMaterial.h, e.g. Forest's "Forest Floor" ->
//   ForestFloor_Albedo.png). A group's id block holds only the material and its
//   three arrays, so --pack never writes per-role .hasset files for a group — it
//   builds the three arrays straight from the PNGs in memory, retoned the same way
//   the placeholder arrays are (kGroupTones), and a role with no files keeps that
//   placeholder look. --loose still writes individual files, named
//   T_Landscape_<Group>_<Role>_{Roughness,AO,Height}.hasset on a UUID block of its
//   own (kLooseGroupIndexBase) so they cannot collide with Mountains' or another
//   group's same-named role (every group but Mountains calls one of its roles
//   "Snow"). The 5th slice (WetGround) is read only by the painted Water layer's
//   pebbles (Thema 329) and is never packed by this mode; it writes the
//   placeholder. The river-bed pebbles go in afterwards with
//   scripts/landscape-textures/replace_slice.py (the same set in every group; see
//   docs/landscape-3-0-water-pebbles-2026-10-29.md).
//
//   Variants (Thema 180, Schritt 3): every option that builds the arrays takes --variants N
//   (default 1). The arrays then hold 4 * N + 1 slices: layer g's variant v is slice g * N + v
//   (Grass..Snow), WetGround last (HE::autoLandscapeSliceOf). Variant 1 is the file or
//   placeholder above; variant v >= 2 lives in T_Landscape_<Layer>_<Map>_V<v>.hasset. --pack takes
//   them from <Layer>_<Map>_v2.png, _v3.png ... (N = the highest v found; a layer without that
//   file repeats its variant 1). Without --pack, --variants N writes synthetic variants (other
//   tints, other bump strength) so the mechanism can be seen without real photographs. The
//   default N = 1 writes byte for byte what this tool always wrote.
//
//          landscape_tex_gen <output-dir> --pack-group <png-dir> --group G [--size N] [--compress bc7|astc]
//   the group-array form of --pack for every group INCLUDING Mountains (packGroupReal): the slices go
//   straight into the group's three arrays and no per-layer .hasset is written. Variants come from
//   <RoleLabel>_<Map>_v2.png, _v3.png ... exactly like --pack's (a role without that file repeats its
//   variant 1). --compress bc7|astc cooks each finished array like an export with cookTextureArrays does
//   (Hpak::cookTextureBlob): BC7, every slice and level encoded as it stands, the slice means the
//   GI landscape needs baked into CHUNK_TXSM. --mix then copies the (compressed) slices and means.
//
//          landscape_tex_gen <output-dir> --material
//   writes the auto landscape material M_AutoLandscape.hasset instead (Schritt 5,
//   HE::buildAutoLandscapeGraph) — run it on EditorDeps/EngineContent/Materials.
//
// Five layers (Grass, Dirt, Rock, Snow, WetGround) × three maps, in the packed
// shape docs/auto-landscape-material-textures.md §3 asks the real textures to end
// up in:
//   _Albedo  sRGB    4×4 checker of two tones of the layer colour, with a bright
//                    L marker in the bottom-left cell — shows whether a tile is
//                    repeated, offset or rotated (the texture-bombing witness)
//   _Normal  linear  tangent space, OpenGL convention (green = +Y), derived from
//                    the height below so it matches the mask
//   _Mask    linear  R = AO, G = roughness, B = height, A = 255
//
// Rows are stored BOTTOM-UP, the layout TextureImporter produces (it flips on
// load to the engine's bottom-left UV origin): row 0 is v = 0, and +y is the +V
// direction the Normal Map node's frame takes as "up". A real texture imported
// onto the same path therefore has the same orientation and normal sign.
//
// Output is deterministic: every texture is procedural and gets a stable,
// well-known UUID (see kTexBaseHi below), so re-running produces byte-identical
// files and materials referencing these survive a real texture being imported
// over them (the importer keeps the UUID already on disk).

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/TextureArrayBuild.h>
#include <Hpak/HpakWriter.h>   // cookTextureBlob: --compress
#include "TextureImporter.h"   // HorizonImporters — decodes the PNGs the way the editor's import does
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/ProceduralSurfaceFunctions.h>
#include <MaterialGraph/WeatherMaterialFunctions.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>
#include <Types/UUID.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace
{
constexpr float kPi = 3.14159265358979323846f;

// Well-known UUID base for the landscape placeholders. Same rules as mesh_gen's
// 0x100 / widget_gen's 0x200 / matfn_gen's 0x300: hi far below the version-4
// bit pattern and clear of the DefaultAssets sentinels.
constexpr uint64_t kTexBaseHi = 0x0000000000000400ULL;

// The loose Roughness / AO / Height maps (--loose) count on from kTexBaseHi + 0x20
// = 0x420. 0x400..0x411 are the 15 layer textures and 3 arrays, 0x412 is
// M_AutoLandscape (kAutoLandscapeMaterialId), 0x413 / 0x414 are the weather functions
// (WeatherMaterialFunctions.h), 0x415..0x41C are the Forest and Grassland groups
// (kAutoLandscapeGroups: material + its three arrays each), 0x41D / 0x41E are the procedural snow
// and sand functions (ProceduralSurfaceFunctions.h), 0x41F is the trail clipmap's runtime texture, and the Desert group sits at
// 0x4A0..0x4A3 (clear of the variants below). Index = kLooseIndexBase + layer * 3 + map, per kLayers order
// (WetGround would get 0x42C..0x42E), so a layer added later never shifts one.
constexpr int kLooseIndexBase = 0x20;

// Variants 2.. of the layer textures (--variants): index = kVariantIndexBase +
// ((variant - 2) * layer count + layer) * 3 + map. Four variants of five layers take
// 0x30..0x6B, clear of the weather functions at 0x500.
constexpr int kVariantIndexBase = 0x30;
constexpr int kMaxVariants      = 8;
// The last variant id (8 variants of the 5 layers' 15 maps each beyond the first) stays below the
// Desert group's block (0x4A0).
static_assert(kTexBaseHi + kVariantIndexBase + (kMaxVariants - 2) * 5 * 3 + 5 * 3 <= 0x4A0, "variants run into the Desert group");

// Loose Roughness / AO / Height of a GROUP's roles (--loose --group), one block per group after
// Desert's 0x4A0..0x4A3: 0x4A4..0x4A7 stays free for a fifth group's material + arrays (the same
// four-id shape Forest/Grassland/Desert take), so this starts at 0x4A8 (offset 0xA8 from
// kTexBaseHi). Index = kTexBaseHi + kLooseGroupIndexBase + (groupIndex - 1) * kAutoLandscapeRoleCount
// * 3 + role * 3 + map (map = Roughness/AO/Height), 3 groups * 4 roles * 3 maps = 36 ids, clear of
// the weather sounds at 0x500.
constexpr int kLooseGroupIndexBase = 0xA8;
static_assert(kTexBaseHi + kLooseGroupIndexBase + 3 * HE::kAutoLandscapeRoleCount * 3 <= 0x500, "group loose maps run into the weather sounds");

constexpr int kSize  = 128;          // texels per side
constexpr int kCells = 4;            // checker cells per side
constexpr int kCell  = kSize / kCells;

struct Layer
{
    const char* name;
    uint8_t     albedo[3];   // sRGB base tone; the checker's second tone is 80 % of it
    float       roughness;   // mask G
    float       heightBase;  // mask B = base + amp * bump
    float       heightAmp;   // negative = hollows instead of hills
    float       bumpPower;   // < 1 flattens the bump top into a block
};

// Order = UUID index order; append only, never insert (the index IS the UUID).
const Layer kLayers[] = {
    { "Grass",     {  70, 135,  50 }, 0.85f, 0.20f,  0.60f, 1.0f  },
    { "Dirt",      { 115,  82,  52 }, 0.90f, 0.30f,  0.40f, 1.0f  },
    { "Rock",      { 118, 124, 135 }, 0.70f, 0.10f,  0.85f, 0.35f },
    { "Snow",      { 225, 230, 238 }, 0.60f, 0.40f,  0.15f, 1.0f  },
    { "WetGround", {  48,  54,  64 }, 0.15f, 0.70f, -0.50f, 1.0f  },
};

enum Map { Albedo = 0, Normal = 1, Mask = 2, MapCount = 3 };
const char* const kMapNames[MapCount] = { "Albedo", "Normal", "Mask" };

uint8_t toByte(float v)
{
    return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}

// Height in [0,1]: one smooth bump per checker cell, periodic over the texture
// (kSize is a whole number of cells), so the map tiles without a seam.
float heightAt(const Layer& L, int x, int y)
{
    x = (x % kSize + kSize) % kSize;
    y = (y % kSize + kSize) % kSize;
    const float fx = (static_cast<float>(x % kCell) + 0.5f) / kCell;
    const float fy = (static_cast<float>(y % kCell) + 0.5f) / kCell;
    const float b  = std::pow(std::sin(kPi * fx) * std::sin(kPi * fy), L.bumpPower);
    return std::clamp(L.heightBase + L.heightAmp * b, 0.0f, 1.0f);
}

// The L marker in cell (0,0), bottom-left in UV space: a vertical bar up the
// left and a shorter foot along the bottom — asymmetric under every rotation
// and mirror, so the image tells which way a bombed tile was turned.
bool inMarker(int x, int y)
{
    const bool bar  = x >= 4 && x < 9  && y >= 4 && y < 26;
    const bool foot = x >= 4 && x < 19 && y >= 4 && y < 9;
    return bar || foot;
}

// `variant` >= 1 (the 2nd, 3rd ... variant of a layer) is the synthetic stand-in for another
// photograph of the same ground: another tint, the checker phase flipped, a different bump
// strength. Every map of one variant changes together, so a hex that draws it shows a matching
// albedo / normal / mask.
std::vector<uint8_t> makeMap(const Layer& L0, Map map, int variant = 0)
{
    Layer L = L0;
    float tint[3] = { 1.0f, 1.0f, 1.0f };
    if (variant > 0)
    {
        static const float kTints[3][3] = { { 1.30f, 0.90f, 0.65f }, { 0.65f, 0.95f, 1.35f }, { 1.15f, 1.15f, 0.55f } };
        for (int c = 0; c < 3; ++c) tint[c] = kTints[(variant - 1) % 3][c];
        L.heightAmp *= (variant % 2) ? 0.5f : 1.5f;
    }
    std::vector<uint8_t> px(static_cast<size_t>(kSize) * kSize * 4);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x)
        {
            uint8_t* p = &px[(static_cast<size_t>(y) * kSize + x) * 4];
            const float h = heightAt(L, x, y);
            switch (map)
            {
            case Albedo:
            {
                if (inMarker(x, y))
                {
                    p[0] = 255; p[1] = 210; p[2] = 0;
                }
                else
                {
                    const bool  dark = (((x / kCell) + (y / kCell) + variant) % 2) != 0;
                    const float k    = dark ? 0.8f : 1.0f;
                    for (int c = 0; c < 3; ++c)
                        p[c] = static_cast<uint8_t>(std::lround(std::min(L.albedo[c] * k * tint[c], 255.0f)));
                }
                p[3] = 255;
                break;
            }
            case Normal:
            {
                // Central differences in texel units, wrapping (seamless). +x = +U,
                // +y = +V (rows are bottom-up), so a slope rising towards +V tilts
                // the normal towards -Y: on the far side of a bump's peak G > 128.
                const float strength = 4.0f;
                const float dx = (heightAt(L, x + 1, y) - heightAt(L, x - 1, y)) * 0.5f * strength;
                const float dy = (heightAt(L, x, y + 1) - heightAt(L, x, y - 1)) * 0.5f * strength;
                float n[3] = { -dx, -dy, 1.0f };
                const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                for (int c = 0; c < 3; ++c)
                    p[c] = toByte(n[c] / len * 0.5f + 0.5f);
                p[3] = 255;
                break;
            }
            case Mask:
            {
                // AO darkens the low ground between the bumps, never below 0.65.
                p[0] = toByte(0.65f + 0.35f * h);
                p[1] = toByte(L.roughness);
                p[2] = toByte(h);
                p[3] = 255;
                break;
            }
            default: break;
            }
        }
    return px;
}

std::string assetName(const Layer& L, int map)
{
    return std::string("T_Landscape_") + L.name + "_" + kMapNames[map];
}

// Variant 0 is the layer's own texture; variant v >= 1 is "<name>_V<v + 1>".
std::string variantAssetName(const Layer& L, int map, int variant)
{
    return variant == 0 ? assetName(L, map) : assetName(L, map) + "_V" + std::to_string(variant + 1);
}

uint64_t variantUuidIndex(size_t layer, int map, int variant)
{
    return static_cast<uint64_t>(kVariantIndexBase +
        ((variant - 1) * static_cast<int>(std::size(kLayers)) + static_cast<int>(layer)) * MapCount + map);
}

// The three texture ARRAYS (Thema 158, Schritt 3): one per map kind, slice k =
// kLayers[k], so a Texture Array Sample node reads all five layers through one
// heTexP slot. Assembled from the per-layer .hasset files ON DISK — the
// placeholders this tool just wrote, or real textures imported over the same
// paths later — with a baked mip chain, so every backend samples the same
// levels. UUID index 15 + map (after the 15 per-layer textures).
int writeArrays(const std::string& outDir, int variants = 1)
{
    const int layerCount = static_cast<int>(std::size(kLayers));
    const int depth      = HE::autoLandscapeArrayDepth(variants);
    int ok = 0;
    for (int map = 0; map < MapCount; ++map)
    {
        const std::string name = std::string("T_Landscape_") + kMapNames[map] + "_Array";
        ContentManager src(outDir);
        // Load every slice first, THEN take pointers: a load may move the ones
        // already handed out. Slice order = HE::autoLandscapeSliceSource: layer g's variant v
        // at g * variants + v, WetGround last (variants == 1: kLayers order, as it always was).
        std::vector<decltype(src.loadAsset(std::string()))> ids;
        for (int slice = 0; slice < depth; ++slice)
        {
            int layer = 0, variant = 0;
            HE::autoLandscapeSliceSource(slice, variants, layer, variant);
            ids.push_back(src.loadAsset(variantAssetName(kLayers[layer], map, variant) + ".hasset"));
        }
        std::vector<const TextureAsset*> slices;
        for (const auto& id : ids)
            slices.push_back(src.getTexture(id));

        TextureAsset a;
        std::string err;
        if (!HE::buildTextureArray(slices, a, /*bakeMips=*/true, &err))
        {
            std::fprintf(stderr, "  %s: %s\n", name.c_str(), err.c_str());
            continue;
        }
        a.type = HE::AssetType::Texture;
        a.name = name;
        a.path = name + ".hasset";
        a.id   = HE::UUID{ kTexBaseHi + static_cast<uint64_t>(layerCount * MapCount + map),
                           0x0000000000000001ULL };
        ContentManager cm(outDir);
        if (!cm.saveAsset(a))
        {
            std::fprintf(stderr, "  FAILED to write %s.hasset\n", name.c_str());
            continue;
        }
        ContentManager check(outDir);
        const TextureAsset* t = check.getTexture(check.loadAsset(a.path));
        if (!t || t->id != a.id || t->layers != static_cast<uint32_t>(depth) ||
            t->mipLevels != a.mipLevels || t->srgb != a.srgb || t->data != a.data ||
            !HE::textureArrayPayloadValid(*t))
        {
            std::fprintf(stderr, "  %s.hasset does NOT read back as written\n", name.c_str());
            continue;
        }
        std::printf("  %-30s %ux%u x%u slices, %u mips %s\n", name.c_str(), a.width, a.height,
                    a.layers, a.mipLevels, a.srgb ? "sRGB" : "linear");
        ++ok;
    }
    return ok;
}

// ─── Texture groups (Thema 233): Forest / Grassland / Desert ──────────────────────────
// A group has its own three arrays and no per-layer files: the slices are made in memory (procedural
// placeholder, or packed from real PNGs, see packGroupReal below) and go straight into the array.
// The shipping V and texture size are the human's call.
// Array ids follow the group's material: materialId.hi + 1 + map (0x416..0x418, 0x41A..0x41C, 0x4A1..0x4A3).
const uint8_t kGroupTones[HE::kAutoLandscapeGroupCount][HE::kAutoLandscapeRoleCount][3] = {
    { {} },                                                               // Mountains: kLayers
    { {  74,  62,  38 }, {  64,  44,  30 }, {  84, 104,  80 }, { 225, 230, 238 } },   // Forest
    { { 112, 162,  62 }, { 152, 126,  86 }, { 150, 148, 140 }, { 225, 230, 238 } },   // Grassland
    { { 214, 184, 126 }, { 170, 140, 104 }, { 176, 112,  78 }, { 225, 230, 238 } },   // Desert
};

// --compress <fmt>: the group arrays leave this tool already block-compressed (an HE::TextureFormat
// value, 0 = RGBA8 as it always was). The slice means the GI landscape needs are baked in the same
// step (Hpak::cookTextureBlob), exactly like an export that cooks arrays.
uint8_t gCompressFormat = 0;

// --min-roughness F: a floor for the roughness of REAL texture files (mask G). Wet-mud style maps average
// 0.5 and read as a mirror under the sun and sky on a landscape that has no wetness to explain it (the
// puddles are their own overlay); 0 = the maps as they are.
uint8_t gMinRoughnessByte = 0;

// --match-variants F: pack-time colour matching of the per-hex variants (see packGroupReal).
float gMatchVariants = 0.0f;

// --displacement: --material writes the material with its Displacement pin wired (buildAutoLandscapeGraph).
bool gDisplacement = false;

// --seasons: --material writes the material that reads the group's season blocks (Thema 330 step 5,
// HE::autoLandscapeSeasonLayout); only for arrays --pack-seasons made.
bool gSeasons = false;

// Id of a group's array `map`: the group's block (material id + 1 + map), except Mountains whose
// arrays are the original 0x40F.. ones (writeArrays), not behind its material id.
HE::UUID groupArrayId(const HE::AutoLandscapeGroup& group, int map)
{
    const uint64_t hi = group.id == HE::AutoLandscapeGroupId::Mountains
        ? kTexBaseHi + static_cast<uint64_t>(std::size(kLayers) * MapCount + map)
        : group.materialId.hi + 1 + static_cast<uint64_t>(map);
    return HE::UUID{ hi, 0x0000000000000001ULL };
}

// Builds and saves one of a group's three arrays from already-assembled slices (one per role 0..4,
// in HE::autoLandscapeSliceSource order), with the readback check every array in this tool gets.
// Shared by the placeholder path (writeGroupArrays) and the real-texture one (packGroupReal).
bool saveGroupArray(const std::string& outDir, const HE::AutoLandscapeGroup& group, int map,
                    const std::vector<const TextureAsset*>& slices, int depth)
{
    const std::string leaf = std::filesystem::path(group.arrayPaths[map]).stem().string();
    TextureAsset a;
    std::string err;
    if (!HE::buildTextureArray(slices, a, /*bakeMips=*/true, &err))
    {
        std::fprintf(stderr, "  %s: %s\n", leaf.c_str(), err.c_str());
        return false;
    }
    a.type = HE::AssetType::Texture;
    a.name = leaf;
    a.path = leaf + ".hasset";
    a.id   = groupArrayId(group, map);
    ContentManager cm(outDir);
    if (!cm.saveAsset(a))
    {
        std::fprintf(stderr, "  FAILED to write %s.hasset\n", leaf.c_str());
        return false;
    }
    if (gCompressFormat != 0)
    {
        namespace fs = std::filesystem;
        const fs::path file = fs::path(outDir) / a.path;
        std::vector<uint8_t> blob;
        { std::ifstream in(file, std::ios::binary); blob.assign(std::istreambuf_iterator<char>(in), {}); }
        const std::vector<uint8_t> cooked = Hpak::cookTextureBlob(blob, gCompressFormat, /*quality=*/1);
        if (cooked == blob)
        {
            std::fprintf(stderr, "  %s: this build cannot encode format %u\n", leaf.c_str(), gCompressFormat);
            return false;
        }
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(cooked.data()), static_cast<std::streamsize>(cooked.size()));
        if (!out) { std::fprintf(stderr, "  FAILED to write %s.hasset\n", leaf.c_str()); return false; }
    }
    ContentManager check(outDir);
    const TextureAsset* t = check.getTexture(check.loadAsset(a.path));
    const bool compressed = gCompressFormat != 0;
    const bool same = t && (compressed
        ? (static_cast<uint8_t>(t->format) == gCompressFormat &&
           t->sliceMeans.size() == static_cast<size_t>(depth) * 3 && t->mipLevels == a.mipLevels)
        : t->data == a.data);
    if (!t || t->id != a.id || t->layers != static_cast<uint32_t>(depth) || t->srgb != a.srgb ||
        !same || !HE::textureArrayPayloadValid(*t))
    {
        std::fprintf(stderr, "  %s.hasset does NOT read back as written\n", leaf.c_str());
        return false;
    }
    std::printf("  %-34s %ux%u x%u slices, %u mips %s%s\n", leaf.c_str(), a.width, a.height,
                a.layers, a.mipLevels, a.srgb ? "sRGB" : "linear", compressed ? ", block-compressed" : "");
    return true;
}

int writeGroupArrays(const std::string& outDir, const HE::AutoLandscapeGroup& group, int variants)
{
    const int depth = HE::autoLandscapeArrayDepth(variants);
    const int gi    = static_cast<int>(group.id);
    int ok = 0;
    for (int map = 0; map < MapCount; ++map)
    {
        std::vector<TextureAsset> store(static_cast<size_t>(depth));
        std::vector<const TextureAsset*> slices;
        for (int slice = 0; slice < depth; ++slice)
        {
            int role = 0, variant = 0;
            HE::autoLandscapeSliceSource(slice, variants, role, variant);
            Layer L = kLayers[role];            // role 4 = WetGround, never retoned
            if (role < HE::kAutoLandscapeRoleCount)
                for (int c = 0; c < 3; ++c) L.albedo[c] = kGroupTones[gi][role][c];
            TextureAsset& t = store[static_cast<size_t>(slice)];
            t.type = HE::AssetType::Texture;
            t.width = kSize; t.height = kSize; t.channels = 4; t.mipLevels = 1;
            t.format = TextureFormat::RGBA8;
            t.srgb = (map == Albedo);
            t.data = makeMap(L, static_cast<Map>(map), variant);
            slices.push_back(&t);
        }
        if (saveGroupArray(outDir, group, map, slices, depth)) ++ok;
    }
    return ok;
}

// <RoleLabel> with the space(s) removed: the group's file-name prefix for --pack/--loose, e.g.
// Forest's "Forest Floor" -> "ForestFloor". Role labels never carry other punctuation (see the
// kAutoLandscapeGroups table), so this is the only transform needed.
std::string sanitizedRoleName(const char* label)
{
    std::string s;
    for (const char* p = label; *p; ++p)
        if (*p != ' ') s += *p;
    return s;
}

// ─── Packing real textures ───────────────────────────────────────────────────
struct Image
{
    int w = 0, h = 0;
    std::vector<uint8_t> px;   // RGBA8, rows bottom-up (TextureImporter's layout)
    bool valid() const { return w > 0 && h > 0 && px.size() == static_cast<size_t>(w) * h * 4; }
};

std::string lowered(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool loadImage(const std::filesystem::path& file, Image& out)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    TextureImporter::ImportSettings settings;
    settings.flipVertically = true;   // the layout the placeholders and every imported texture have
    const auto asset = TextureImporter::decodeFromMemory(bytes.data(), bytes.size(), settings);
    if (!asset) return false;
    out.w = static_cast<int>(asset->width);
    out.h = static_cast<int>(asset->height);
    out.px = asset->data;
    return out.valid();
}

// Bilinear, edge-clamped. Only used when the files of one set differ in size (a
// 1K map among 2K ones) or to bring a placeholder up to the pack size.
Image resized(const Image& src, int w, int h)
{
    if (src.w == w && src.h == h) return src;
    Image dst;
    dst.w = w; dst.h = h;
    dst.px.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y)
    {
        const float fy = (static_cast<float>(y) + 0.5f) * src.h / h - 0.5f;
        const int   y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, src.h - 1);
        const int   y1 = std::min(y0 + 1, src.h - 1);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        for (int x = 0; x < w; ++x)
        {
            const float fx = (static_cast<float>(x) + 0.5f) * src.w / w - 0.5f;
            const int   x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, src.w - 1);
            const int   x1 = std::min(x0 + 1, src.w - 1);
            const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
            for (int c = 0; c < 4; ++c)
            {
                const auto at = [&](int xx, int yy) {
                    return static_cast<float>(src.px[(static_cast<size_t>(yy) * src.w + xx) * 4 + c]); };
                const float top = at(x0, y0) * (1.0f - tx) + at(x1, y0) * tx;
                const float bot = at(x0, y1) * (1.0f - tx) + at(x1, y1) * tx;
                dst.px[(static_cast<size_t>(y) * w + x) * 4 + c] = toByte((top * (1.0f - ty) + bot * ty) / 255.0f);
            }
        }
    }
    return dst;
}

// <Layer>_<Alias>.<ext>, case-insensitive; the first alias that exists wins.
std::filesystem::path findMap(const std::map<std::string, std::filesystem::path>& files,
                              const char* layer, const std::vector<std::string>& aliases)
{
    static const char* const kExt[] = { "png", "jpg", "jpeg", "tga", "bmp" };
    for (const std::string& alias : aliases)
        for (const char* ext : kExt)
        {
            const auto it = files.find(lowered(std::string(layer) + "_" + alias + "." + ext));
            if (it != files.end()) return it->second;
        }
    return {};
}

bool saveLayerTexture(const std::string& outDir, const std::string& name, int index,
                      int w, int h, bool srgb, std::vector<uint8_t> data)
{
    ContentManager cm(outDir);
    TextureAsset a;
    a.type      = HE::AssetType::Texture;
    a.name      = name;
    a.path      = name + ".hasset";
    a.id        = HE::UUID{ kTexBaseHi + static_cast<uint64_t>(index), 0x0000000000000001ULL };
    a.width     = static_cast<size_t>(w);
    a.height    = static_cast<size_t>(h);
    a.channels  = 4;
    a.mipLevels = 1;   // level 0 only, like TextureImporter; the arrays bake their own chain
    a.format    = TextureFormat::RGBA8;
    a.srgb      = srgb;
    a.data      = std::move(data);
    if (!cm.saveAsset(a))
    {
        std::fprintf(stderr, "  FAILED to write %s.hasset\n", name.c_str());
        return false;
    }
    ContentManager check(outDir);
    const TextureAsset* t = check.getTexture(check.loadAsset(a.path));
    if (!t || t->id != a.id || t->srgb != a.srgb || t->data != a.data)
    {
        std::fprintf(stderr, "  %s.hasset does NOT read back as written\n", name.c_str());
        return false;
    }
    return true;
}

// One role/layer's files, loaded: empty images are a missing map, `any` is false only when none of
// the five were found at all. Shared by Mountains' packReal and a group's packGroupReal.
struct Found { Image albedo, normal, rough, ao, height; bool any = false; };

// <name><suffix>_<Map>.<ext> (suffix "" = the plain names, "_v2" = Grass_Albedo_v2.png...), the
// ambientCG/Poly Haven aliases accepted alongside the docs' own names (auto-landscape-material-
// textures.md §4.3). report prints what was found; size is widened to the first colour map's width
// if it was <= 0 going in (the caller's "no --size yet" sentinel).
Found findLayerFiles(const std::map<std::string, std::filesystem::path>& files, const char* name,
                     const std::string& suffix, bool report, int& size)
{
    Found f;
    const auto load = [&](Image& img, std::initializer_list<const char*> aliases, const char* what) {
        std::vector<std::string> names;
        for (const char* a : aliases) names.push_back(std::string(a) + suffix);
        const std::filesystem::path p = findMap(files, name, names);
        if (p.empty()) return;
        if (!loadImage(p, img))
        {
            std::fprintf(stderr, "  %s: could not read %s\n", what, p.string().c_str());
            return;
        }
        f.any = true;
        if (report) std::printf("  %-10s %-9s %s (%dx%d)\n", name, what, p.filename().string().c_str(), img.w, img.h);
        if (size <= 0) size = img.w;
    };
    load(f.albedo, { "Albedo", "Color", "BaseColor", "Diffuse" }, "Albedo");
    load(f.normal, { "Normal", "NormalGL" },                      "Normal");
    load(f.rough,  { "Roughness" },                               "Roughness");
    load(f.ao,     { "AO", "AmbientOcclusion" },                  "AO");
    load(f.height, { "Height", "Displacement" },                  "Height");
    return f;
}

// Builds a layer/role's three packed maps at `size`: from the files in `f` where present, the
// layer's placeholder look (scaled up) for the ones missing, or the whole placeholder if `f.any` is
// false. `L`'s tone (and, for a group role, the group's retone) is what a missing albedo falls back
// to. Shared by Mountains' packReal and a group's packGroupReal.
void buildLayerMaps(const Layer& L, const Found& f, int variant, int size,
                    std::vector<uint8_t>& albedo, std::vector<uint8_t>& normal, std::vector<uint8_t>& mask)
{
    const size_t n = static_cast<size_t>(size) * size * 4;
    if (!f.any)
    {
        std::printf("  %-10s (no files — placeholder)\n", L.name);
        const auto up = [&](Map m) {
            Image p; p.w = kSize; p.h = kSize; p.px = makeMap(L, m, variant);
            return resized(p, size, size).px; };
        albedo = up(Albedo); normal = up(Normal); mask = up(Mask);
        return;
    }
    const auto fit = [&](const Image& img, const char* what) {
        if (img.valid() && (img.w != size || img.h != size))
            std::printf("  %-10s %-9s resized %dx%d -> %dx%d\n", L.name, what, img.w, img.h, size, size);
        return img.valid() ? resized(img, size, size) : Image{}; };
    const Image a = fit(f.albedo, "Albedo"), nm = fit(f.normal, "Normal"),
                r = fit(f.rough, "Roughness"), ao = fit(f.ao, "AO"), hg = fit(f.height, "Height");
    albedo.assign(n, 255);
    normal.resize(n);
    mask.resize(n);
    for (size_t i = 0; i < n; i += 4)
    {
        if (a.valid())  { albedo[i] = a.px[i]; albedo[i + 1] = a.px[i + 1]; albedo[i + 2] = a.px[i + 2]; }
        else            { albedo[i] = L.albedo[0]; albedo[i + 1] = L.albedo[1]; albedo[i + 2] = L.albedo[2]; }
        if (nm.valid()) { normal[i] = nm.px[i]; normal[i + 1] = nm.px[i + 1]; normal[i + 2] = nm.px[i + 2]; }
        else            { normal[i] = 128; normal[i + 1] = 128; normal[i + 2] = 255; }   // flat
        normal[i + 3] = 255;
        mask[i]     = ao.valid() ? ao.px[i] : 255;                      // R = AO (white = unoccluded)
        mask[i + 1] = r.valid()  ? std::max(r.px[i], gMinRoughnessByte) : toByte(L.roughness);   // G = roughness
        mask[i + 2] = hg.valid() ? hg.px[i] : 128;                      // B = height
        mask[i + 3] = 255;
    }
    if (!f.albedo.valid()) std::printf("  %-10s Albedo    missing — flat layer colour\n", L.name);
    if (!f.normal.valid()) std::printf("  %-10s Normal    missing — flat normal\n", L.name);
    if (!f.rough.valid())  std::printf("  %-10s Roughness missing — placeholder roughness\n", L.name);
    if (!f.ao.valid())     std::printf("  %-10s AO        missing — white\n", L.name);
    if (!f.height.valid()) std::printf("  %-10s Height    missing — mid-grey\n", L.name);
}

int packReal(const std::string& outDir, const std::string& pngDir, int requestedSize)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(pngDir, ec))
    {
        std::fprintf(stderr, "landscape_tex_gen: %s is not a folder\n", pngDir.c_str());
        return 1;
    }
    std::map<std::string, fs::path> files;
    for (const auto& e : fs::directory_iterator(pngDir, ec))
        if (e.is_regular_file()) files[lowered(e.path().filename().string())] = e.path();

    // Pack size: --size, else the first colour map found.
    int size = requestedSize;
    std::vector<Found> found(std::size(kLayers));
    for (size_t li = 0; li < std::size(kLayers); ++li)
        found[li] = findLayerFiles(files, kLayers[li].name, "", true, size);
    // Variants 2..: the highest v any of the four painted layers has a file for. WetGround is
    // never read by the material and has one variant.
    const int groups = HE::kAutoLandscapeRoleCount;
    int variants = 1;
    std::vector<std::vector<Found>> extra;   // [variant - 1][layer]
    for (int v = 2; v <= kMaxVariants; ++v)
    {
        std::vector<Found> set(std::size(kLayers));
        bool any = false;
        for (int li = 0; li < groups; ++li)
        {
            set[li] = findLayerFiles(files, kLayers[li].name, "_v" + std::to_string(v), true, size);
            any = any || set[li].any;
        }
        if (!any) continue;
        // A gap (_v3 without any _v2) would leave a variant slot empty: fill the ones below
        // with the plain files of their layers rather than fail.
        while (static_cast<int>(extra.size()) < v - 2) extra.push_back(found);
        extra.push_back(std::move(set));
        variants = v;
    }
    if (size <= 0)
    {
        std::fprintf(stderr, "landscape_tex_gen: no <Layer>_<Map>.png found in %s\n"
                             "  expected e.g. Grass_Albedo.png, Grass_Normal.png, Grass_Roughness.png,\n"
                             "  Grass_AO.png, Grass_Height.png (layers: Grass Dirt Rock Snow WetGround)\n",
                     pngDir.c_str());
        return 1;
    }
    std::printf("landscape_tex_gen: packing at %dx%d, %d variant%s per layer\n", size, size, variants,
                variants == 1 ? "" : "s");

    int ok = 0, total = 0;
    int index = 0;
    for (size_t li = 0; li < std::size(kLayers); ++li)
    {
        const Layer& L = kLayers[li];
        std::vector<uint8_t> albedo, normal, mask;
        buildLayerMaps(L, found[li], 0, size, albedo, normal, mask);
        total += 3;
        ok += saveLayerTexture(outDir, assetName(L, Albedo), index++, size, size, true,  std::move(albedo)) ? 1 : 0;
        ok += saveLayerTexture(outDir, assetName(L, Normal), index++, size, size, false, std::move(normal)) ? 1 : 0;
        ok += saveLayerTexture(outDir, assetName(L, Mask),   index++, size, size, false, std::move(mask))   ? 1 : 0;
        if (static_cast<int>(li) >= groups) continue;
        for (int v = 1; v < variants; ++v)
        {
            // A layer with no file for this variant repeats its first one.
            const Found& fv = extra[v - 1][li].any ? extra[v - 1][li] : found[li];
            buildLayerMaps(L, fv, extra[v - 1][li].any ? v : 0, size, albedo, normal, mask);
            total += 3;
            ok += saveLayerTexture(outDir, variantAssetName(L, Albedo, v), static_cast<int>(variantUuidIndex(li, Albedo, v)), size, size, true,  std::move(albedo)) ? 1 : 0;
            ok += saveLayerTexture(outDir, variantAssetName(L, Normal, v), static_cast<int>(variantUuidIndex(li, Normal, v)), size, size, false, std::move(normal)) ? 1 : 0;
            ok += saveLayerTexture(outDir, variantAssetName(L, Mask,   v), static_cast<int>(variantUuidIndex(li, Mask,   v)), size, size, false, std::move(mask))   ? 1 : 0;
        }
    }
    std::printf("landscape_tex_gen: wrote %d/%d layer textures to %s\n", ok, total, outDir.c_str());
    const int arrays = writeArrays(outDir, variants);
    std::printf("landscape_tex_gen: wrote %d/%d texture arrays to %s\n", arrays, MapCount, outDir.c_str());
    return ok == total && arrays == MapCount ? 0 : 1;
}

// Name = the suffix of the asset; the file spellings are the ones --pack accepts. Shared by
// Mountains' writeLoose and a group's writeGroupLoose.
struct LooseMap { const char* name; const char* alias; const char* alias2; };
const LooseMap kLoose[] = {
    { "Roughness", "Roughness", "Roughness" },
    { "AO",        "AO",        "AmbientOcclusion" },
    { "Height",    "Height",    "Displacement" },
};

// The maps the packed _Mask hides (Thema 177, Schritt 6): Roughness, AO and Height of
// every layer that has a PNG for them, as loose linear RGBA8 textures. Read the way
// --pack reads them (loadImage: same decoder, same flip), so a loose map holds
// exactly the bytes the _Mask carries in its G, R and B channel.
int writeLoose(const std::string& outDir, const std::string& pngDir, int requestedSize)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(pngDir, ec))
    {
        std::fprintf(stderr, "landscape_tex_gen: %s is not a folder\n", pngDir.c_str());
        return 1;
    }
    std::map<std::string, fs::path> files;
    for (const auto& e : fs::directory_iterator(pngDir, ec))
        if (e.is_regular_file()) files[lowered(e.path().filename().string())] = e.path();

    int ok = 0, total = 0;
    for (size_t li = 0; li < std::size(kLayers); ++li)
        for (size_t k = 0; k < std::size(kLoose); ++k)
        {
            const fs::path p = findMap(files, kLayers[li].name, { kLoose[k].alias, kLoose[k].alias2 });
            if (p.empty()) continue;
            ++total;
            Image img;
            if (!loadImage(p, img))
            {
                std::fprintf(stderr, "  %s %s: could not read %s\n", kLayers[li].name, kLoose[k].name,
                             p.string().c_str());
                continue;
            }
            if (requestedSize > 0 && (img.w != requestedSize || img.h != requestedSize))
            {
                std::printf("  %-10s %-9s resized %dx%d -> %dx%d\n", kLayers[li].name, kLoose[k].name,
                            img.w, img.h, requestedSize, requestedSize);
                img = resized(img, requestedSize, requestedSize);
            }
            const std::string name = std::string("T_Landscape_") + kLayers[li].name + "_" + kLoose[k].name;
            const int index = kLooseIndexBase + static_cast<int>(li) * static_cast<int>(std::size(kLoose)) +
                              static_cast<int>(k);
            if (saveLayerTexture(outDir, name, index, img.w, img.h, /*srgb=*/false, std::move(img.px)))
            {
                std::printf("  %-34s %s (%dx%d)\n", name.c_str(), p.filename().string().c_str(), img.w, img.h);
                ++ok;
            }
        }
    std::printf("landscape_tex_gen: wrote %d/%d loose maps to %s\n", ok, total, outDir.c_str());
    return total > 0 && ok == total ? 0 : 1;
}

// ─── Packing real textures into a GROUP's arrays (Thema 233, Schritt 8) ──────────
// <RoleLabel sanitized>_<Map>.png for the group's four painted roles (Grass..Snow in the group's
// own names), read the same way packReal reads Mountains' layers. No per-role .hasset files are
// written (see the comment above writeGroupArrays): the slices go straight into the three arrays,
// at the group's own ids. The 5th slice (WetGround) is always the shared placeholder — it is never
// retoned and the material never reads it.
int packGroupReal(const std::string& outDir, const std::string& pngDir, int requestedSize,
                  const HE::AutoLandscapeGroup& group)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(pngDir, ec))
    {
        std::fprintf(stderr, "landscape_tex_gen: %s is not a folder\n", pngDir.c_str());
        return 1;
    }
    std::map<std::string, fs::path> files;
    for (const auto& e : fs::directory_iterator(pngDir, ec))
        if (e.is_regular_file()) files[lowered(e.path().filename().string())] = e.path();

    const int gi = static_cast<int>(group.id);
    int size = requestedSize;
    std::vector<std::string> roleNames(HE::kAutoLandscapeRoleCount);
    std::vector<Found> found(HE::kAutoLandscapeRoleCount);
    for (int role = 0; role < HE::kAutoLandscapeRoleCount; ++role)
    {
        roleNames[role] = sanitizedRoleName(group.roleLabels[role]);
        found[role] = findLayerFiles(files, roleNames[role].c_str(), "", true, size);
    }
    if (size <= 0)
    {
        std::fprintf(stderr, "landscape_tex_gen: no <Role>_<Map>.png found in %s for group %s\n"
                             "  expected e.g. %s_Albedo.png, %s_Normal.png, %s_Roughness.png,\n"
                             "  %s_AO.png, %s_Height.png (roles: %s %s %s %s)\n",
                     pngDir.c_str(), group.name, roleNames[0].c_str(), roleNames[0].c_str(),
                     roleNames[0].c_str(), roleNames[0].c_str(), roleNames[0].c_str(),
                     roleNames[0].c_str(), roleNames[1].c_str(), roleNames[2].c_str(), roleNames[3].c_str());
        return 1;
    }
    // Variants 2..: <RoleLabel>_<Map>_v2.png ... like Mountains' packReal; N = the highest v any of
    // the four roles has a file for. A role without that variant repeats its first one (so a role
    // that is procedural in the group, like Snow, simply keeps its placeholder in every variant).
    int variants = 1;
    std::vector<std::vector<Found>> extra;   // [variant - 2][role]
    for (int v = 2; v <= kMaxVariants; ++v)
    {
        std::vector<Found> set(HE::kAutoLandscapeRoleCount);
        bool any = false;
        for (int role = 0; role < HE::kAutoLandscapeRoleCount; ++role)
        {
            set[role] = findLayerFiles(files, roleNames[role].c_str(), "_v" + std::to_string(v), true, size);
            any = any || set[role].any;
        }
        if (!any) continue;
        while (static_cast<int>(extra.size()) < v - 2) extra.push_back(found);   // a gap repeats variant 1
        extra.push_back(std::move(set));
        variants = v;
    }
    std::printf("landscape_tex_gen: packing %s at %dx%d, %d variant%s per role\n", group.name, size, size,
                variants, variants == 1 ? "" : "s");

    // Each slice's three maps, built ONCE (buildLayerMaps resizes/reports per role, not per map it
    // feeds into) and consumed by exactly one of the three arrays below.
    const int depth = HE::autoLandscapeArrayDepth(variants);
    std::vector<std::array<std::vector<uint8_t>, MapCount>> slotMaps(static_cast<size_t>(depth));
    for (int slice = 0; slice < depth; ++slice)
    {
        int role = 0, variant = 0;
        HE::autoLandscapeSliceSource(slice, variants, role, variant);
        Layer L = kLayers[role];            // role 4 = WetGround, never retoned, never packed
        auto& [albedo, normal, mask] = slotMaps[static_cast<size_t>(slice)];
        if (role < HE::kAutoLandscapeRoleCount)
        {
            // Mountains' tones are kLayers' own (its kGroupTones row is empty).
            if (gi != 0) for (int c = 0; c < 3; ++c) L.albedo[c] = kGroupTones[gi][role][c];
            L.name = roleNames[role].c_str();   // the group's own role label in the "missing" prints below
            const bool own = variant > 0 && extra[variant - 1][role].any;
            const std::string tag = variant > 0 ? " (variant " + std::to_string(variant + 1) + ")" : "";
            if (variant > 0) std::printf("  %s%s%s\n", roleNames[role].c_str(), tag.c_str(), own ? "" : ": repeats variant 1");
            buildLayerMaps(L, own ? extra[variant - 1][role] : found[role], own ? variant : 0, size, albedo, normal, mask);
        }
        else
        {
            const auto up = [&](Map m) {
                Image p; p.w = kSize; p.h = kSize; p.px = makeMap(L, m, 0);
                return resized(p, size, size).px; };
            albedo = up(Albedo); normal = up(Normal); mask = up(Mask);
        }
    }

    // --match-variants F: the roles whose variants are drawn PER HEX (Grass and Dirt; the Rock role is by slope,
    // Snow and the Desert's sand are procedural) show every hex of the texture bombing as a patch when the
    // variants differ in colour. Pull each later variant's mean albedo colour toward variant 1's: a per-channel
    // gain in linear light, strength F (0 = as photographed, 1 = the same mean). The detail stays.
    if (gMatchVariants > 0.0f && variants > 1)
    {
        static float lin[256];
        for (int i = 0; i < 256; ++i) lin[i] = std::pow(static_cast<float>(i) / 255.0f, 2.2f);
        const auto meanLin = [&](const std::vector<uint8_t>& px, double m[3]) {
            m[0] = m[1] = m[2] = 0.0;
            const size_t n = px.size() / 4;
            for (size_t i = 0; i < n; i += 7)   // a sample is plenty for a mean
                for (int c = 0; c < 3; ++c) m[c] += lin[px[i * 4 + static_cast<size_t>(c)]];
            const double cnt = static_cast<double>((n + 6) / 7);
            for (int c = 0; c < 3; ++c) m[c] /= cnt;
        };
        for (int role = 0; role < 2; ++role)
        {
            if (role == 0 && group.proceduralSand) continue;
            double m0[3];
            meanLin(slotMaps[static_cast<size_t>(role * variants)][Albedo], m0);
            for (int v = 1; v < variants; ++v)
            {
                auto& px = slotMaps[static_cast<size_t>(role * variants + v)][Albedo];
                double mv[3];
                meanLin(px, mv);
                // Brightness is matched at full strength F, the hue (the colour relative to the brightness) at
                // half of it: enough that the hexes do not read as patches, not a recolouring of the photograph.
                const auto lum = [](const double m[3]) { return 0.2126 * m[0] + 0.7152 * m[1] + 0.0722 * m[2]; };
                const double l0 = std::max(lum(m0), 1e-4), lv = std::max(lum(mv), 1e-4);
                const double kL = gMatchVariants, kC = 0.5 * gMatchVariants;
                float gain[3];
                for (int c = 0; c < 3; ++c)
                    gain[c] = static_cast<float>(std::pow(l0 / lv, kL) *
                                                 std::pow((m0[c] / l0) / std::max(mv[c] / lv, 1e-4), kC));
                if (std::abs(gain[0] - 1.0f) + std::abs(gain[1] - 1.0f) + std::abs(gain[2] - 1.0f) < 0.01f) continue;
                std::printf("  %s variant %d: colour gain %.2f %.2f %.2f toward variant 1\n", roleNames[role].c_str(), v + 1,
                            gain[0], gain[1], gain[2]);
                for (size_t i = 0; i + 3 < px.size(); i += 4)
                    for (int c = 0; c < 3; ++c)
                    {
                        const float l = std::min(1.0f, lin[px[i + static_cast<size_t>(c)]] * gain[c]);
                        px[i + static_cast<size_t>(c)] = static_cast<uint8_t>(std::lround(std::pow(l, 1.0f / 2.2f) * 255.0f));
                    }
            }
        }
    }

    int ok = 0;
    for (int map = 0; map < MapCount; ++map)
    {
        std::vector<TextureAsset> store(static_cast<size_t>(depth));
        std::vector<const TextureAsset*> slices;
        for (int slice = 0; slice < depth; ++slice)
        {
            TextureAsset& t = store[static_cast<size_t>(slice)];
            t.type = HE::AssetType::Texture;
            t.width = static_cast<size_t>(size); t.height = static_cast<size_t>(size);
            t.channels = 4; t.mipLevels = 1;
            t.format = TextureFormat::RGBA8;
            t.srgb = (map == Albedo);
            t.data = std::move(slotMaps[static_cast<size_t>(slice)][static_cast<size_t>(map)]);
            slices.push_back(&t);
        }
        if (saveGroupArray(outDir, group, map, slices, depth)) ++ok;
    }
    std::printf("landscape_tex_gen: wrote %d/%d %s texture arrays to %s\n", ok, MapCount, group.name, outDir.c_str());
    return ok == MapCount ? 0 : 1;
}

// --pack-seasons (Thema 330 step 5): a group's arrays WITH season blocks (HE::autoLandscapeSeasonLayout). The four summer
// blocks and WetGround are copied from the group's current arrays in `fromDir` (mip 0 of each slice, the mips are baked
// again), so summer stays what is on the server; each season block reads <RoleLabel>_<Season>_<Map>[_v2|_v3].<ext> from
// `pngDir` (scripts/landscape-textures/season_sets.py stage writes them). A missing variant repeats the season's first,
// a season block with no files at all repeats the summer block. The arrays keep their file names and ids: the material
// must be the --seasons one (V = depth / blocks), so arrays and material go out together.
int packSeasons(const std::string& outDir, const std::string& pngDir, const std::string& fromDir,
                const HE::AutoLandscapeGroup& group)
{
    namespace fs = std::filesystem;
    const HE::AutoLandscapeSeasonLayout layout = HE::autoLandscapeSeasonLayout(group.id);
    if (layout.blocks <= HE::kAutoLandscapeRoleCount)
    {
        std::fprintf(stderr, "landscape_tex_gen: %s has no season blocks\n", group.name);
        return 1;
    }
    std::error_code ec;
    std::map<std::string, fs::path> files;
    for (const auto& e : fs::directory_iterator(pngDir, ec))
        if (e.is_regular_file()) files[lowered(e.path().filename().string())] = e.path();
    if (ec) { std::fprintf(stderr, "landscape_tex_gen: %s is not a folder\n", pngDir.c_str()); return 1; }

    // The current arrays: RGBA8 masters with 4 * V + 1 slices.
    ContentManager src(fromDir);
    const TextureAsset* cur[MapCount] = {};
    for (int map = 0; map < MapCount; ++map)
    {
        const std::string file = fs::path(group.arrayPaths[map]).filename().string();
        cur[map] = src.getTexture(src.loadAsset(file));
        if (!cur[map] || cur[map]->format != TextureFormat::RGBA8 || !HE::textureArrayPayloadValid(*cur[map]))
        {
            std::fprintf(stderr, "landscape_tex_gen: %s in %s is missing or not an RGBA8 array\n", file.c_str(), fromDir.c_str());
            return 1;
        }
    }
    const int size = static_cast<int>(cur[0]->width);
    const int oldDepth = static_cast<int>(cur[0]->layers);
    const int V = (oldDepth - 1) / HE::kAutoLandscapeRoleCount;
    if (V < 1 || oldDepth != HE::autoLandscapeArrayDepth(V))
    {
        std::fprintf(stderr, "landscape_tex_gen: %s has %d slices, not 4 * V + 1 (already packed with seasons?)\n",
                     group.arrayPaths[0], oldDepth);
        return 1;
    }
    const int depth = layout.blocks * V + 1;
    std::printf("landscape_tex_gen: %s with seasons: %d blocks x %d variants + WetGround = %d slices (was %d), %dx%d\n",
                group.name, layout.blocks, V, depth, oldDepth, size, size);

    std::vector<std::array<std::vector<uint8_t>, MapCount>> slotMaps(static_cast<size_t>(depth));
    const size_t mip0 = static_cast<size_t>(size) * size * 4;
    auto copySlice = [&](int from, int to) {
        for (int map = 0; map < MapCount; ++map)
        {
            const TextureAsset& t = *cur[map];
            const size_t at = HE::textureArrayOffset(t.width, t.height, t.mipLevels, static_cast<uint32_t>(from), 0, t.format);
            slotMaps[static_cast<size_t>(to)][static_cast<size_t>(map)].assign(t.data.begin() + at, t.data.begin() + at + mip0);
        }
    };
    for (int slice = 0; slice < HE::kAutoLandscapeRoleCount * V; ++slice) copySlice(slice, slice);   // summer blocks
    copySlice(oldDepth - 1, depth - 1);                                                             // WetGround

    for (int b = HE::kAutoLandscapeRoleCount; b < layout.blocks; ++b)
    {
        int role = -1, season = -1;
        for (int r = 0; r < HE::kAutoLandscapeRoleCount && role < 0; ++r)
            for (int sn = 0; sn < HE::kAutoLandscapeSeasonCount; ++sn)
                if (layout.block[r][sn] == b) { role = r; season = sn; break; }
        const std::string name = sanitizedRoleName(group.roleLabels[role]) + "_" + HE::kAutoLandscapeSeasonNames[season];
        int sz = size;
        const Found first = findLayerFiles(files, name.c_str(), "", true, sz);
        if (!first.any)
        {
            std::printf("  %-22s no files: repeats summer\n", name.c_str());
            for (int v = 0; v < V; ++v) copySlice(role * V + v, b * V + v);
            continue;
        }
        Layer L = kLayers[role];
        L.name = name.c_str();
        for (int v = 0; v < V; ++v)
        {
            Found f = v == 0 ? first : findLayerFiles(files, name.c_str(), "_v" + std::to_string(v + 1), true, sz);
            if (!f.any) { std::printf("  %s variant %d: repeats variant 1\n", name.c_str(), v + 1); f = first; }
            auto& [albedo, normal, mask] = slotMaps[static_cast<size_t>(b * V + v)];
            buildLayerMaps(L, f, v, size, albedo, normal, mask);
        }
    }

    int ok = 0;
    for (int map = 0; map < MapCount; ++map)
    {
        std::vector<TextureAsset> store(static_cast<size_t>(depth));
        std::vector<const TextureAsset*> slices;
        for (int slice = 0; slice < depth; ++slice)
        {
            TextureAsset& t = store[static_cast<size_t>(slice)];
            t.type = HE::AssetType::Texture;
            t.width = static_cast<size_t>(size); t.height = static_cast<size_t>(size);
            t.channels = 4; t.mipLevels = 1;
            t.format = TextureFormat::RGBA8;
            t.srgb = (map == Albedo);
            t.data = std::move(slotMaps[static_cast<size_t>(slice)][static_cast<size_t>(map)]);
            slices.push_back(&t);
        }
        if (saveGroupArray(outDir, group, map, slices, depth)) ++ok;
    }
    std::printf("landscape_tex_gen: wrote %d/%d %s season arrays to %s\n", ok, MapCount, group.name, outDir.c_str());
    return ok == MapCount ? 0 : 1;
}

// A group's own Roughness / AO / Height, split the same way --loose splits Mountains' (see
// writeLoose above): <RoleLabel sanitized>_<Map>.png -> T_Landscape_<Group>_<Role>_<Map>.hasset, on
// the group's own UUID block (kLooseGroupIndexBase) so "Snow" (every non-Mountains group's role 3)
// cannot collide between groups or with Mountains' own loose Snow maps.
int writeGroupLoose(const std::string& outDir, const std::string& pngDir, int requestedSize,
                    const HE::AutoLandscapeGroup& group, int groupIndex)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_directory(pngDir, ec))
    {
        std::fprintf(stderr, "landscape_tex_gen: %s is not a folder\n", pngDir.c_str());
        return 1;
    }
    std::map<std::string, fs::path> files;
    for (const auto& e : fs::directory_iterator(pngDir, ec))
        if (e.is_regular_file()) files[lowered(e.path().filename().string())] = e.path();

    int ok = 0, total = 0;
    for (int role = 0; role < HE::kAutoLandscapeRoleCount; ++role)
    {
        const std::string roleName = sanitizedRoleName(group.roleLabels[role]);
        for (size_t k = 0; k < std::size(kLoose); ++k)
        {
            const fs::path p = findMap(files, roleName.c_str(), { kLoose[k].alias, kLoose[k].alias2 });
            if (p.empty()) continue;
            ++total;
            Image img;
            if (!loadImage(p, img))
            {
                std::fprintf(stderr, "  %s %s: could not read %s\n", roleName.c_str(), kLoose[k].name,
                             p.string().c_str());
                continue;
            }
            if (requestedSize > 0 && (img.w != requestedSize || img.h != requestedSize))
            {
                std::printf("  %-10s %-9s resized %dx%d -> %dx%d\n", roleName.c_str(), kLoose[k].name,
                            img.w, img.h, requestedSize, requestedSize);
                img = resized(img, requestedSize, requestedSize);
            }
            const std::string name = std::string("T_Landscape_") + group.name + "_" + roleName + "_" + kLoose[k].name;
            const int index = kLooseGroupIndexBase +
                              (groupIndex - 1) * HE::kAutoLandscapeRoleCount * static_cast<int>(std::size(kLoose)) +
                              role * static_cast<int>(std::size(kLoose)) + static_cast<int>(k);
            if (saveLayerTexture(outDir, name, index, img.w, img.h, /*srgb=*/false, std::move(img.px)))
            {
                std::printf("  %-34s %s (%dx%d)\n", name.c_str(), p.filename().string().c_str(), img.w, img.h);
                ++ok;
            }
        }
    }
    std::printf("landscape_tex_gen: wrote %d/%d %s loose maps to %s\n", ok, total, group.name, outDir.c_str());
    return total > 0 && ok == total ? 0 : 1;
}

// The auto landscape MATERIAL (Thema 158, Schritt 5): HE::buildAutoLandscapeGraph
// saved as M_AutoLandscape.hasset with the fixed kAutoLandscapeMaterialId. Only the
// graph is the source; the baked GLSL and the parameter layout come from the
// ContentManager's own regenerate path, so the file is exactly what the material
// editor would save. Its texture paths point at the engine arrays ("Engine/…"),
// which do not have to exist in <output-dir>.
// The four functions the graph calls (the two weather functions and the procedural snow and sand),
// registered under the very path its FunctionCall nodes store — so the regenerate (and the one a
// load does) finds them from the builders, with no engine-content root and no dependency on matfn_gen having
// run first. The shipped assets (matfn_gen) are built from the same builders.
static void registerWeatherFunctions(ContentManager& cm)
{
    struct F { const char* path; HE::UUID id; HE::MaterialGraph g; };
    const std::vector<F> fns = {
        F{ HE::kWeatherPuddlesFunctionPath, HE::kWeatherPuddlesFunctionId, HE::buildWeatherPuddlesFunction() },
        F{ HE::kWeatherSnowFunctionPath,    HE::kWeatherSnowFunctionId,    HE::buildWeatherSnowFunction() },
        F{ HE::kProceduralSnowFunctionPath, HE::kProceduralSnowFunctionId, HE::buildProceduralSnowFunction() },
        F{ HE::kProceduralSandFunctionPath, HE::kProceduralSandFunctionId, HE::buildProceduralSandFunction() },
        F{ HE::kSeasonFunctionPath,         HE::kSeasonFunctionId,         HE::buildSeasonFunction() } };
    for (const F& f : fns)
    {
        MaterialFunctionAsset a;
        a.type          = HE::AssetType::MaterialFunction;
        a.path          = f.path;
        a.name          = std::filesystem::path(f.path).stem().string();
        a.id            = f.id;
        a.nodeGraphJson = HE::materialGraphToJson(f.g);
        cm.registerMaterialFunction(std::move(a));
    }
}

bool writeMaterial(const std::string& outDir, const HE::AutoLandscapeGroup& group, bool mixed = false, bool displacement = false,
                   bool seasons = false)
{
    // Mountains: "M_AutoLandscape.hasset", {0x412,1} — the shipped bytes. Forest / Grassland: the
    // group row's own path and id.
    // The mix material (--mix) is the graph of Mountains' tuning over the fat arrays, under its own id.
    const char* matPath = mixed ? HE::kAutoLandscapeMixMaterialPath : group.materialPath;
    const HE::UUID matId = mixed ? HE::kAutoLandscapeMixMaterialId : group.materialId;
    const std::string fileName = std::filesystem::path(matPath).filename().string();
    const char* kFile = fileName.c_str();
    const HE::AutoLandscapeGraph built = HE::buildAutoLandscapeGraph(HE::AutoLandscapeView::Lit, group.id, mixed, displacement, seasons);
    MaterialAsset am;
    am.type          = HE::AssetType::Material;
    am.name          = std::filesystem::path(matPath).stem().string();
    am.path          = kFile;
    am.id            = matId;
    am.nodeGraphJson = HE::materialGraphToJson(built.graph);

    ContentManager cm(outDir);
    registerWeatherFunctions(cm);
    const HE::UUID id = cm.registerMaterial(std::move(am));
    cm.regenerateMaterialFromGraph(id);
    MaterialAsset* m = cm.getMaterialMutable(id);
    if (!m || m->customShaderFragGlsl.empty())
    {
        std::fprintf(stderr, "  %s: the graph did not compile\n", kFile);
        return false;
    }
    if (!cm.saveAsset(*m))
    {
        std::fprintf(stderr, "  FAILED to write %s\n", kFile);
        return false;
    }
    ContentManager check(outDir);
    registerWeatherFunctions(check);   // a load regenerates the GLSL from the graph
    const MaterialAsset* t = check.getMaterial(check.loadAsset(kFile));
    if (!t || t->id != matId || t->nodeGraphJson != m->nodeGraphJson ||
        t->customShaderFragGlsl != m->customShaderFragGlsl || t->graphParamNames != m->graphParamNames)
    {
        std::fprintf(stderr, "  %s does NOT read back as written\n", kFile);
        return false;
    }
    std::printf("  %-36s %zu nodes, %zu params, %zu textures, array mask %u\n", kFile,
                built.graph.nodes.size(), t->graphParamNames.size(), t->graphTexturePaths.size(),
                HE::matGlslTextureArrayMask(t->customShaderFragGlsl));
    return true;
}

// The three FAT arrays of the mix material (Thema 233): slice (group * 4 + role) * V + variant is variant `variant` of role `role`'s
// slices of group `group`, copied from that group's own arrays in `fromDir` (the files the groups
// ship as, Mountains' without a group name). All twelve must agree in size, mips, format and colour
// space. With real textures this is 4x one group's memory; `fromDir` may hold smaller ones.
int writeMixArrays(const std::string& outDir, const std::string& fromDir)
{
    int ok = 0;
    for (int map = 0; map < MapCount; ++map)
    {
        ContentManager src(fromDir);
        std::vector<const TextureAsset*> groupArrays;
        std::vector<decltype(src.loadAsset(std::string()))> ids;
        bool have = true;
        for (int g = 0; g < HE::kAutoLandscapeGroupCount; ++g)
        {
            const std::string file = std::filesystem::path(HE::kAutoLandscapeGroups[g].arrayPaths[map]).filename().string();
            ids.push_back(src.loadAsset(file));
            if (!src.getTexture(ids.back())) { std::fprintf(stderr, "  %s missing in %s\n", file.c_str(), fromDir.c_str()); have = false; }
        }
        if (!have) continue;
        for (const auto& id : ids) groupArrays.push_back(src.getTexture(id));

        const TextureAsset& ref = *groupArrays[0];
        TextureAsset a;
        a.type = HE::AssetType::Texture;
        a.width = ref.width; a.height = ref.height; a.channels = ref.channels;
        a.mipLevels = ref.mipLevels; a.format = ref.format; a.srgb = ref.srgb;
        // V variants of every group's role, the same V in all four (the shader divides the depth by 16 to
        // get it): slice (group * 4 + role) * V + variant, the order the loops below append in.
        const int V = HE::autoLandscapeVariantCount(static_cast<int>(ref.layers));
        a.layers = static_cast<uint32_t>(HE::kAutoLandscapeMixDepth * V);
        const size_t sliceBytes = HE::textureArraySliceBytes(ref.width, ref.height, ref.mipLevels, ref.format);
        bool fits = sliceBytes != 0;
        for (int g = 0; g < HE::kAutoLandscapeGroupCount && fits; ++g)
        {
            const TextureAsset& t = *groupArrays[g];
            fits = t.width == ref.width && t.height == ref.height && t.channels == ref.channels &&
                   t.mipLevels == ref.mipLevels && t.format == ref.format && t.srgb == ref.srgb &&
                   HE::autoLandscapeVariantCount(static_cast<int>(t.layers)) == V &&
                   t.layers >= static_cast<uint32_t>(HE::kAutoLandscapeRoleCount) && HE::textureArrayPayloadValid(t);
        }
        if (!fits)
        {
            std::fprintf(stderr, "  %s maps: the four groups' arrays differ in size, mips, format or variant count\n", kMapNames[map]);
            continue;
        }
        a.data.reserve(sliceBytes * a.layers);
        for (int g = 0; g < HE::kAutoLandscapeGroupCount; ++g)
        {
            const TextureAsset& t = *groupArrays[g];
            for (int role = 0; role < HE::kAutoLandscapeRoleCount; ++role)
                for (int v = 0; v < V; ++v)
                {
                    const size_t at = HE::textureArrayOffset(t.width, t.height, t.mipLevels,
                                                             static_cast<uint32_t>(role * V + v), 0, t.format);
                    a.data.insert(a.data.end(), t.data.begin() + at, t.data.begin() + at + sliceBytes);
                    // A block-compressed array carries its slice means (CHUNK_TXSM): the mix's come from the
                    // same slices, so the GI landscape colours do not need the pixels back.
                    const size_t m = static_cast<size_t>(role * V + v) * 3;
                    if (ref.format != TextureFormat::RGBA8 && m + 3 <= t.sliceMeans.size())
                        a.sliceMeans.insert(a.sliceMeans.end(), t.sliceMeans.begin() + m, t.sliceMeans.begin() + m + 3);
                }
        }
        const std::string name = std::string("T_Landscape_Mix_") + kMapNames[map] + "_Array";
        a.name = name;
        a.path = name + ".hasset";
        a.id   = HE::UUID{ HE::kAutoLandscapeMixMaterialId.hi + 1 + static_cast<uint64_t>(map), 0x0000000000000001ULL };
        ContentManager cm(outDir);
        if (!cm.saveAsset(a)) { std::fprintf(stderr, "  FAILED to write %s.hasset\n", name.c_str()); continue; }
        ContentManager check(outDir);
        const TextureAsset* t = check.getTexture(check.loadAsset(a.path));
        if (!t || t->id != a.id || t->layers != a.layers || t->data != a.data || t->sliceMeans != a.sliceMeans ||
            !HE::textureArrayPayloadValid(*t))
        {
            std::fprintf(stderr, "  %s.hasset does NOT read back as written\n", name.c_str());
            continue;
        }
        std::printf("  %-34s %ux%u x%u slices, %u mips%s\n", name.c_str(), a.width, a.height, a.layers, a.mipLevels,
                    ref.format == TextureFormat::RGBA8 ? "" : ", block-compressed");
        ++ok;
    }
    return ok;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: landscape_tex_gen <output-dir> [--variants N] [--arrays-only | --material | --pack <png-dir> [--size N] | --loose <png-dir> [--size N]]\n"
                             "  --variants N   N variants per layer in the arrays (4 * N + 1 slices, default 1);\n"
                             "                 without --pack the extra variants are synthetic\n"
                             "  --pack         pack real <Layer>_<Map>.png files from <png-dir> (see the header)\n"
                             "  --loose        write the Roughness / AO / Height PNGs of <png-dir> as loose\n"
                             "                 textures of their own (see the header)\n"
                             "  --arrays-only  only (re)assemble the three _Array textures from the\n"
                             "                 per-layer files already in <output-dir>\n"
                             "  --material     write the auto landscape material M_AutoLandscape.hasset\n"
                             "                 into <output-dir> (EditorDeps/EngineContent/Materials)\n"
                             "  --group G      Mountains (default) | Forest | Grassland | Desert: the texture group (Thema 233).\n"
                             "                 Forest / Grassland / Desert write M_AutoLandscape_<G>.hasset (--material), their own\n"
                             "                 placeholder arrays (no mode), or pack/split real <RoleLabel>_<Map>.png files with\n"
                             "                 --pack/--loose, <RoleLabel> = the group's own role name with no space (see the header)\n"
                             "  --pack-group   like --pack for ANY group (Mountains too), straight into its three arrays: reads\n"
                             "                 <RoleLabel>_<Map>.png plus <RoleLabel>_<Map>_v2.png, _v3.png ... (N variants per role)\n"
                             "                 and writes no loose per-layer files; a mode flag, goes with --group\n"
                             "  --compress bc7|astc write the group arrays block-compressed (BC7 desktop / ASTC 4x4 Apple, slice means baked), not RGBA8; platform-specific, NOT for shared EngineContent\n"
                             "  --min-roughness F  floor (0..1) for the roughness of real texture files; wet-mud maps average 0.5 and look like mirrors\n"
                             "                     (--pack-seasons: 0.75 unless given, the floor the summer arrays were packed with)\n"
                             "  --match-variants F pull the colour of the per-hex variants (Grass, Dirt roles) toward variant 1 (0..1): the texture bombing otherwise shows every hex as a patch\n"
                             "  the mode flag (--arrays-only/--material/--pack/--loose) must come right after <output-dir>; given\n"
                             "  later (e.g. after --group) it is not recognised and the tool refuses rather than silently falling\n"
                             "  back to regenerating placeholders over real data\n");
        return 2;
    }
    const std::string outDir = argv[1];
    for (int i = 2; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--displacement") gDisplacement = true;
        if (std::string(argv[i]) == "--seasons") gSeasons = true;
    }
    // The mode flag is positional (argv[2]): given anywhere else it would be silently ignored and
    // the tool would fall through to regenerating placeholders — a correctness trap once real
    // textures exist (e.g. `<dir> --group Forest --pack x` without this check overwrites Forest's
    // real arrays with placeholders instead of packing x).
    for (int i = 3; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--arrays-only" || a == "--material" || a == "--pack" || a == "--loose" || a == "--mix" || a == "--pack-group"
            || a == "--pack-seasons")
        {
            std::fprintf(stderr, "landscape_tex_gen: %s must be the first flag after <output-dir> (argv[2]), not later\n", a.c_str());
            return 2;
        }
    }
    // --mix [--from <dir>]: the mix material and its three fat arrays (Thema 233), the arrays cut from the
    // four groups' own, which `--from` names (default: <output-dir> itself).
    if (argc > 2 && std::string(argv[2]) == "--mix")
    {
        std::string from = outDir;
        for (int i = 3; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--from") from = argv[i + 1];
        std::error_code mec;
        std::filesystem::create_directories(outDir, mec);
        const int arrays = writeMixArrays(outDir, from);
        const bool mat = writeMaterial(outDir, HE::kAutoLandscapeGroups[0], /*mixed=*/true, gDisplacement);
        std::printf("landscape_tex_gen: mix material %s, %d/%d fat arrays in %s\n", mat ? "written" : "FAILED", arrays, MapCount, outDir.c_str());
        return mat && arrays == MapCount ? 0 : 1;
    }
    const bool arraysOnly = argc > 2 && std::string(argv[2]) == "--arrays-only";
    // --variants N (anywhere after the output folder): variants per layer for the placeholder and
    // --arrays-only forms; --pack finds its own count from the files.
    int variants = 1;
    for (int i = 2; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--variants") variants = std::clamp(std::atoi(argv[i + 1]), 1, kMaxVariants);
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    // --group Mountains|Forest|Grassland|Desert (anywhere after the output folder; default Mountains
    // = the shipped set). A group other than Mountains writes its own material (--material), its own
    // placeholder arrays (no mode), or packs/splits real textures into/out of them (--pack/--loose).
    int groupIndex = 0;
    for (int i = 2; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--group")
        {
            groupIndex = -1;
            for (int k = 0; k < HE::kAutoLandscapeGroupCount; ++k)
                if (std::string(argv[i + 1]) == HE::kAutoLandscapeGroups[k].name) groupIndex = k;
            if (groupIndex < 0)
            {
                std::fprintf(stderr, "landscape_tex_gen: unknown group '%s' (Mountains, Forest, Grassland, Desert)\n", argv[i + 1]);
                return 2;
            }
        }
    const HE::AutoLandscapeGroup& group = HE::kAutoLandscapeGroups[groupIndex];
    // --min-roughness F (0..1): see gMinRoughnessByte.
    for (int i = 2; i + 1 < argc; ++i)
    {
        if (std::string(argv[i]) == "--match-variants")
            gMatchVariants = std::clamp(static_cast<float>(std::atof(argv[i + 1])), 0.0f, 1.0f);
        if (std::string(argv[i]) == "--min-roughness")
            gMinRoughnessByte = toByte(std::clamp(static_cast<float>(std::atof(argv[i + 1])), 0.0f, 1.0f));
    }
    // --compress bc7: the group arrays are written block-compressed (see gCompressFormat).
    for (int i = 2; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--compress")
        {
            if (std::string(argv[i + 1]) == "bc7") gCompressFormat = 2;
            else if (std::string(argv[i + 1]) == "astc") gCompressFormat = 1;
            else { std::fprintf(stderr, "landscape_tex_gen: --compress takes bc7 or astc\n"); return 2; }
        }
    // --pack-group <png-dir> [--size N] --group G [--compress bc7|astc]: every group INCLUDING Mountains,
    // straight into its three arrays with the variants of the _v2.. files (packGroupReal). Mountains'
    // own --pack also writes its per-layer loose files; this does not, so the shipped loose set stays.
    if (argc > 2 && std::string(argv[2]) == "--pack-group")
    {
        if (argc <= 3) { std::fprintf(stderr, "landscape_tex_gen: --pack-group needs a <png-dir>\n"); return 2; }
        int size = 0;
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--size") size = std::atoi(argv[i + 1]);
        return packGroupReal(outDir, argv[3], size, group);
    }
    // --pack-seasons <png-dir> --group G --from <dir>: the group's arrays from <dir> plus its season blocks (packSeasons).
    if (argc > 2 && std::string(argv[2]) == "--pack-seasons")
    {
        if (argc <= 3) { std::fprintf(stderr, "landscape_tex_gen: --pack-seasons needs a <png-dir>\n"); return 2; }
        std::string from = outDir;
        bool floorGiven = false;
        for (int i = 4; i + 1 < argc; ++i)
        {
            if (std::string(argv[i]) == "--from") from = argv[i + 1];
            if (std::string(argv[i]) == "--min-roughness") floorGiven = true;
        }
        // The summer slices come from arrays packed with a floor of 0.75; a season block without it was a mirror
        // (Mountains spring grass at 0.36: blue-green with distance, the sky in it at grazing angles).
        if (!floorGiven) gMinRoughnessByte = toByte(0.75f);
        return packSeasons(outDir, argv[3], from, group);
    }
    if (groupIndex != 0)
    {
        const std::string mode = argc > 2 ? argv[2] : "";
        if (mode == "--pack")
        {
            if (argc <= 3)
            {
                std::fprintf(stderr, "landscape_tex_gen: --pack needs a <png-dir>\n");
                return 2;
            }
            int size = 0;
            for (int i = 4; i + 1 < argc; ++i)
                if (std::string(argv[i]) == "--size") size = std::atoi(argv[i + 1]);
            return packGroupReal(outDir, argv[3], size, group);
        }
        if (mode == "--loose")
        {
            if (argc <= 3)
            {
                std::fprintf(stderr, "landscape_tex_gen: --loose needs a <png-dir>\n");
                return 2;
            }
            int size = 0;
            for (int i = 4; i + 1 < argc; ++i)
                if (std::string(argv[i]) == "--size") size = std::atoi(argv[i + 1]);
            return writeGroupLoose(outDir, argv[3], size, group, groupIndex);
        }
        if (mode == "--material")
        {
            const bool ok = writeMaterial(outDir, group, false, gDisplacement, gSeasons);
            std::printf("landscape_tex_gen: %s the %s landscape material to %s\n",
                        ok ? "wrote" : "FAILED to write", group.name, outDir.c_str());
            return ok ? 0 : 1;
        }
        if (mode == "--arrays-only")
        {
            // A group has no per-role .hasset files to rebuild the arrays from (writeGroupArrays
            // builds placeholders, not a rebuild of what --pack wrote) — falling through to it here
            // would silently replace a group's real arrays with placeholders.
            std::fprintf(stderr, "landscape_tex_gen: --arrays-only is Mountains only; a group's arrays "
                                 "come straight from --pack, re-run that with %s's png-dir\n", group.name);
            return 2;
        }
        const int arrays = writeGroupArrays(outDir, group, variants);
        std::printf("landscape_tex_gen: wrote %d/%d %s texture arrays to %s\n", arrays, MapCount, group.name, outDir.c_str());
        return arrays == MapCount ? 0 : 1;
    }

    if (argc > 2 && std::string(argv[2]) == "--pack")
    {
        if (argc <= 3)
        {
            std::fprintf(stderr, "landscape_tex_gen: --pack needs a <png-dir>\n");
            return 2;
        }
        int size = 0;
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--size") size = std::atoi(argv[i + 1]);
        return packReal(outDir, argv[3], size);
    }

    if (argc > 2 && std::string(argv[2]) == "--loose")
    {
        if (argc <= 3)
        {
            std::fprintf(stderr, "landscape_tex_gen: --loose needs a <png-dir>\n");
            return 2;
        }
        int size = 0;
        for (int i = 4; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--size") size = std::atoi(argv[i + 1]);
        return writeLoose(outDir, argv[3], size);
    }

    if (argc > 2 && std::string(argv[2]) == "--material")
    {
        const bool ok = writeMaterial(outDir, group, false, gDisplacement, gSeasons);
        std::printf("landscape_tex_gen: %s the auto landscape material to %s\n",
                    ok ? "wrote" : "FAILED to write", outDir.c_str());
        return ok ? 0 : 1;
    }

    if (arraysOnly)
    {
        const int arrays = writeArrays(outDir, variants);
        std::printf("landscape_tex_gen: wrote %d/%d texture arrays to %s\n", arrays, MapCount, outDir.c_str());
        return arrays == MapCount ? 0 : 1;
    }

    ContentManager cm(outDir);

    const int total = static_cast<int>(std::size(kLayers)) * MapCount;
    int index = 0, ok = 0;
    for (const Layer& L : kLayers)
        for (int map = 0; map < MapCount; ++map, ++index)
        {
            const std::string name = assetName(L, map);

            TextureAsset a;
            a.type      = HE::AssetType::Texture;
            a.name      = name;
            a.path      = name + ".hasset";
            a.id        = HE::UUID{ kTexBaseHi + static_cast<uint64_t>(index), 0x0000000000000001ULL };
            a.width     = kSize;
            a.height    = kSize;
            a.channels  = 4;
            a.mipLevels = 1;             // level 0 only, like TextureImporter (GL/Metal mip at upload, D3D/Vulkan do not)
            a.format    = TextureFormat::RGBA8;
            a.srgb      = (map == Albedo);
            a.data      = makeMap(L, static_cast<Map>(map));

            if (!cm.saveAsset(a))
            {
                std::fprintf(stderr, "  FAILED to write %s.hasset\n", name.c_str());
                continue;
            }

            // Read it back through a fresh ContentManager: the file on disk, not
            // the copy in memory, is what the editor and the packer will see.
            ContentManager check(outDir);
            const TextureAsset* t = check.getTexture(check.loadAsset(a.path));
            if (!t || t->id != a.id || t->width != kSize || t->height != kSize ||
                t->srgb != a.srgb || t->data != a.data)
            {
                std::fprintf(stderr, "  %s.hasset does NOT read back as written\n", name.c_str());
                continue;
            }
            std::printf("  %-30s %dx%d %s\n", name.c_str(), kSize, kSize,
                        a.srgb ? "sRGB" : "linear");
            ++ok;
        }

    // The synthetic variants 2.. of the four painted layers (--variants N).
    int okVar = 0, totalVar = 0;
    for (int v = 1; v < variants; ++v)
        for (size_t li = 0; li < std::size(kLayers) && static_cast<int>(li) < HE::kAutoLandscapeRoleCount; ++li)
            for (int map = 0; map < MapCount; ++map)
            {
                ++totalVar;
                okVar += saveLayerTexture(outDir, variantAssetName(kLayers[li], map, v),
                                          static_cast<int>(variantUuidIndex(li, map, v)), kSize, kSize,
                                          map == Albedo, makeMap(kLayers[li], static_cast<Map>(map), v)) ? 1 : 0;
            }
    if (totalVar > 0)
        std::printf("landscape_tex_gen: wrote %d/%d variant textures to %s\n", okVar, totalVar, outDir.c_str());
    std::printf("landscape_tex_gen: wrote %d/%d textures to %s\n", ok, total, outDir.c_str());
    const int arrays = writeArrays(outDir, variants);
    std::printf("landscape_tex_gen: wrote %d/%d texture arrays to %s\n", arrays, MapCount, outDir.c_str());
    return ok == total && okVar == totalVar && arrays == MapCount ? 0 : 1;
}
