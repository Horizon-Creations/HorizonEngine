#include "doctest.h"
#include "VegetationSpecies.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <string>

namespace fs = std::filesystem;
using namespace HE;

namespace {

struct TempFile
{
    fs::path path = fs::temp_directory_path()
                    / ("he_species_" + std::to_string(std::random_device{}()) + ".json");
    ~TempFile()
    {
        std::error_code ec;
        fs::remove(path, ec);
    }
    void write(const std::string& text) const { std::ofstream(path, std::ios::binary) << text; }
};

} // namespace

TEST_CASE("VegetationSpecies: every preset survives save and load")
{
    std::set<VegetationKind> kinds;
    for (const VegetationSpecies& preset : vegetationPresets())
    {
        CAPTURE(preset.name);
        kinds.insert(preset.kind);
        const TempFile file;
        std::string error;
        REQUIRE_MESSAGE(saveVegetationSpecies(preset, file.path, &error), error);
        VegetationSpecies loaded;
        REQUIRE_MESSAGE(loadVegetationSpecies(file.path, loaded, &error), error);
        CHECK(loaded == preset);
    }
    CHECK(kinds.size() == 4);
}

// The presets leave many fields at their default, which a field missing from the
// file format would also come back as. Here none is.
TEST_CASE("VegetationSpecies: a species with no default value survives save and load")
{
    const VegetationSpecies species{
        .name = "Weide \xC3\xA4 \"x\"", .kind = VegetationKind::Fern, .seed = 4294967295u,
        .trunkHeight = 12.3f, .trunkRadius = 0.333f, .trunkTaper = 0.1f, .trunkCurve = -17.7f,
        .trunkSegments = 9, .radialSegments = 11,
        .branches = { { 3, 0.7f, 33.3f, -5.5f, 7 }, { 0, 1.9f, 180.0f, 0.1f, 1 }, { 64, 10.0f, 0.0f, 180.0f, 64 } },
        .maxWoodTriangles = 32,
        .leafCards = 20000, .leafWidth = 0.001f, .leafHeight = 20.0f, .lodCount = 8 };

    const TempFile file;
    std::string error;
    REQUIRE_MESSAGE(saveVegetationSpecies(species, file.path, &error), error);
    VegetationSpecies loaded;
    REQUIRE_MESSAGE(loadVegetationSpecies(file.path, loaded, &error), error);
    CHECK(loaded == species);
}

TEST_CASE("VegetationSpecies: unknown fields are ignored, missing ones keep their default")
{
    const TempFile file;
    file.write(R"({ "version": 1, "kind": "bush", "leafCards": 7, "barkColour": "brown",
                    "branches": [ { "count": 2, "twist": 3 } ] })");
    VegetationSpecies loaded;
    loaded.seed = 99; // nothing of the previous content may survive a load
    std::string error;
    REQUIRE_MESSAGE(loadVegetationSpecies(file.path, loaded, &error), error);

    VegetationSpecies expected;
    expected.kind      = VegetationKind::Bush;
    expected.leafCards = 7;
    expected.branches  = { { .count = 2 } };
    CHECK(loaded == expected);
}

TEST_CASE("VegetationSpecies: a file that cannot be read leaves the target untouched")
{
    const TempFile file;
    const VegetationSpecies before = vegetationPresets().front();
    VegetationSpecies target = before;

    CHECK_FALSE(loadVegetationSpecies(file.path, target)); // no such file
    for (const char* bad : { "not json", "[]", R"({})", R"({ "version": 2 })",
                             R"({ "version": 1, "kind": "cactus" })",
                             R"({ "version": 1, "leafCards": "many" })",
                             R"({ "version": 1, "leafCards": 1.5 })",
                             R"({ "version": 1, "leafCards": -1 })",
                             R"({ "version": 1, "lodCount": 9 })",
                             R"({ "version": 1, "seed": 4294967296 })",
                             R"({ "version": 1, "branches": [ {}, {}, {}, {} ] })" })
    {
        CAPTURE(bad);
        file.write(bad);
        std::string error;
        CHECK_FALSE(loadVegetationSpecies(file.path, target, &error));
        CHECK_FALSE(error.empty());
        CHECK(target == before);
    }
}

TEST_CASE("VegetationSpecies: save does not replace a file with one that would not load")
{
    const TempFile file;
    REQUIRE(saveVegetationSpecies(vegetationPresets().front(), file.path));

    VegetationSpecies broken = vegetationPresets().front();
    broken.leafCards = -1;
    std::string error;
    CHECK_FALSE(saveVegetationSpecies(broken, file.path, &error));
    CHECK_FALSE(error.empty());

    VegetationSpecies loaded;
    REQUIRE(loadVegetationSpecies(file.path, loaded));
    CHECK(loaded == vegetationPresets().front());
}
