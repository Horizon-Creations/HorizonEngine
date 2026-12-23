// The description of one plant species: what the vegetation generator builds its
// meshes from. Plain data plus its JSON file form; no mesh or material code.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace HE
{

enum class VegetationKind : uint8_t { Tree, Bush, Grass, Fern };

// One level of branching: the branches that grow on each stem of the level above
// (the first level grows on the trunk).
struct VegetationBranchLevel
{
    int   count    = 8;     // branches per parent stem
    float length   = 0.5f;  // share of the parent's length (above 1: longer than the parent)
    float angle    = 45.0f; // degrees away from the parent's axis
    float curve    = 0.0f;  // degrees the branch bends over its length, positive = upwards
    int   segments = 3;     // rings along the branch

    bool operator==(const VegetationBranchLevel&) const = default;
};

struct VegetationSpecies
{
    std::string    name;
    VegetationKind kind = VegetationKind::Tree;
    uint32_t       seed = 1;

    // Trunk. trunkHeight 0 = no woody stem (grass, fern).
    float trunkHeight    = 4.0f;  // m
    float trunkRadius    = 0.15f; // m at the base
    float trunkTaper     = 0.7f;  // share of the radius lost from base to tip
    float trunkCurve     = 0.0f;  // degrees of bend over the height
    int   trunkSegments  = 5;     // rings along the trunk
    int   radialSegments = 6;     // sides of a trunk or branch cross section

    std::vector<VegetationBranchLevel> branches; // at most 3 levels

    // Triangle budget of the trunk and all branches at LOD 0. The leaf cards come on
    // top: leafCards is their budget.
    int maxWoodTriangles = 1000;

    // Cards of two triangles: twigs of leaves on a tree or bush, tufts of grass blades (two
    // cards cross), the fronds of a fern.
    int   leafCards  = 200;  // whole plant at LOD 0
    float leafWidth  = 0.4f; // m
    float leafHeight = 0.4f; // m

    int lodCount = 3; // meshes including LOD 0, at most 1 + FoliageLayer::kMaxLods

    bool operator==(const VegetationSpecies&) const = default;
};

// The built-in species, one per kind.
const std::vector<VegetationSpecies>& vegetationPresets();

// The species file is JSON with a "version". A missing field keeps the default
// above and an unknown one is ignored, so older and hand-written files load.
//
// Save refuses (false, the file on disk untouched) what load would not read back:
// a value outside its range or a name that is not UTF-8.
bool saveVegetationSpecies(const VegetationSpecies& species, const std::filesystem::path& path,
                           std::string* error = nullptr);

// False with `out` untouched and `error` (when given) saying why, when the file
// cannot be read, is not a species document, is of a newer version, or has a
// field of the wrong type or out of range.
bool loadVegetationSpecies(const std::filesystem::path& path, VegetationSpecies& out,
                           std::string* error = nullptr);

} // namespace HE
