#include "VegetationSpecies.h"

#include <ContentManager/Assets.h> // kLandscapeFoliageMaxLods
#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <stdexcept>
#include <type_traits>

namespace HE
{
namespace
{

using json = nlohmann::json;

constexpr int    kVersion         = 1;
constexpr size_t kMaxBranchLevels = 3;
constexpr const char* kKindNames[] = { "tree", "bush", "grass", "fern" }; // VegetationKind order

// The numeric fields, listed once for both directions: field(key, member, min, max).
// The ranges only keep a broken file from asking the generator for absurd geometry.
template <class Species, class Field>
void speciesFields(Species& s, Field&& field)
{
    field("seed", s.seed, 0, 4294967295.0);
    field("trunkHeight", s.trunkHeight, 0, 100);
    field("trunkRadius", s.trunkRadius, 0, 10);
    field("trunkTaper", s.trunkTaper, 0, 1);
    field("trunkCurve", s.trunkCurve, -180, 180);
    field("trunkSegments", s.trunkSegments, 1, 64);
    field("radialSegments", s.radialSegments, 3, 32);
    field("maxWoodTriangles", s.maxWoodTriangles, 64, 1000000); // 64: the coarsest plant (40) always fits
    field("leafCards", s.leafCards, 0, 20000);
    field("leafWidth", s.leafWidth, 0.001, 20);
    field("leafHeight", s.leafHeight, 0.001, 20);
    field("lodCount", s.lodCount, 1, 1 + kLandscapeFoliageMaxLods);
}

template <class Level, class Field>
void branchFields(Level& b, Field&& field)
{
    field("count", b.count, 0, 64);
    field("length", b.length, 0, 10);
    field("angle", b.angle, 0, 180);
    field("curve", b.curve, -180, 180);
    field("segments", b.segments, 1, 64);
}

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error(what); }

auto writer(json& j)
{
    return [&j](const char* key, const auto& value, double, double) { j[key] = value; };
}

auto reader(const json& j)
{
    return [&j](const char* key, auto& value, double min, double max)
    {
        using T = std::remove_reference_t<decltype(value)>;
        const auto it = j.find(key);
        if (it == j.end()) return;
        if (std::is_floating_point_v<T> ? !it->is_number() : !it->is_number_integer())
            fail(std::string("'") + key + "' is not " + (std::is_floating_point_v<T> ? "a number" : "a whole number"));
        const double d = it->template get<double>();
        // The bounds go through T: 0.001f is not the double 0.001.
        if (!(d >= static_cast<double>(static_cast<T>(min)) && d <= static_cast<double>(static_cast<T>(max))))
            fail(std::string("'") + key + "' is out of range");
        value = static_cast<T>(d);
    };
}

std::string toText(const VegetationSpecies& s)
{
    json root;
    root["version"] = kVersion;
    root["name"]    = s.name;
    root["kind"]    = kKindNames[static_cast<size_t>(s.kind)];
    speciesFields(s, writer(root));
    json& branches = root["branches"] = json::array();
    for (const VegetationBranchLevel& b : s.branches)
    {
        json level;
        branchFields(b, writer(level));
        branches.push_back(std::move(level));
    }
    return root.dump(2) + "\n";
}

VegetationSpecies fromText(const std::string& text)
{
    const json root = json::parse(text);
    if (!root.is_object()) fail("the document is not a JSON object");

    int version = 0;
    reader(root)("version", version, 1, kVersion);
    if (version == 0) fail("'version' is missing");

    VegetationSpecies s;
    if (const auto it = root.find("name"); it != root.end()) s.name = it->get<std::string>();
    if (const auto it = root.find("kind"); it != root.end())
    {
        const std::string kind = it->get<std::string>();
        size_t i = 0;
        while (i < std::size(kKindNames) && kind != kKindNames[i]) ++i;
        if (i == std::size(kKindNames)) fail("unknown kind '" + kind + "'");
        s.kind = static_cast<VegetationKind>(i);
    }
    speciesFields(s, reader(root));
    if (const auto it = root.find("branches"); it != root.end())
    {
        if (!it->is_array() || it->size() > kMaxBranchLevels)
            fail("'branches' is not an array of at most " + std::to_string(kMaxBranchLevels) + " levels");
        for (const json& level : *it)
        {
            if (!level.is_object()) fail("a branch level is not an object");
            branchFields(s.branches.emplace_back(), reader(level));
        }
    }
    return s;
}

} // namespace

const std::vector<VegetationSpecies>& vegetationPresets()
{
    using K = VegetationKind;
    static const std::vector<VegetationSpecies> presets = {
        { .name = "Broadleaf Tree", .kind = K::Tree, .trunkHeight = 4.0f, .trunkRadius = 0.18f,
          .trunkTaper = 0.9f, .trunkCurve = 4.0f, .trunkSegments = 6, .radialSegments = 7,
          .branches = { { 9, 0.65f, 55.0f, 20.0f, 4 }, { 4, 0.5f, 45.0f, 10.0f, 2 } },
          .leafCards = 220, .leafWidth = 0.5f, .leafHeight = 0.5f, .lodCount = 4 },
        { .name = "Bush", .kind = K::Bush, .trunkHeight = 0.25f, .trunkRadius = 0.06f,
          .trunkTaper = 0.3f, .trunkSegments = 1, .radialSegments = 5,
          .branches = { { 9, 3.0f, 40.0f, 20.0f, 3 }, { 3, 0.5f, 45.0f, 0.0f, 2 } },
          .leafCards = 120, .leafWidth = 0.25f, .leafHeight = 0.25f },
        { .name = "Grass", .kind = K::Grass, .trunkHeight = 0.0f, .trunkRadius = 0.0f,
          .leafCards = 14, .leafWidth = 0.03f, .leafHeight = 0.45f },
        { .name = "Fern", .kind = K::Fern, .trunkHeight = 0.0f, .trunkRadius = 0.0f,
          .leafCards = 9, .leafWidth = 0.25f, .leafHeight = 0.8f },
    };
    return presets;
}

bool saveVegetationSpecies(const VegetationSpecies& species, const std::filesystem::path& path,
                           std::string* error)
{
    try
    {
        const std::string text = toText(species);
        fromText(text); // never put a file on disk that would not load

        std::filesystem::path tmp = path;
        tmp += ".tmp";
        std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
        file << text;
        file.close();
        if (!file) fail("cannot write " + tmp.string());
        std::filesystem::rename(tmp, path); // a failed write never truncates the old file
        return true;
    }
    catch (const std::exception& e)
    {
        if (error) *error = e.what();
        return false;
    }
}

bool loadVegetationSpecies(const std::filesystem::path& path, VegetationSpecies& out,
                           std::string* error)
{
    try
    {
        std::ifstream file(path, std::ios::binary);
        if (!file) fail("cannot open " + path.string());
        out = fromText(std::string(std::istreambuf_iterator<char>(file), {}));
        return true;
    }
    catch (const std::exception& e)
    {
        if (error) *error = e.what();
        return false;
    }
}

} // namespace HE
