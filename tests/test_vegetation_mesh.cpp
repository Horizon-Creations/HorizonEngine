#include "doctest.h"
#include "VegetationMesh.h"

#include <ContentManager/ContentManager.h>
#include <HorizonScene/AutoLodApply.h>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace HE;

namespace {

bool sameGeometry(const StaticMeshAsset& a, const StaticMeshAsset& b)
{
    return a.vertices == b.vertices && a.normals == b.normals && a.uvs == b.uvs && a.indices == b.indices;
}

size_t triangleCount(const StaticMeshAsset& mesh) { return mesh.indices.size() / 3; }

StaticMeshAsset buildWood(VegetationSpecies species)
{
    species.leafCards = 0;
    return buildVegetationMesh(species);
}

// One card as the material sees it: its corners (left and right root, right and left tip) and
// what the Particle node and the formulas in VegetationMesh.h make of its UVs.
struct CardView
{
    glm::vec3 corner[4];
    glm::vec2 uv[4];
    float     random, phase, height, repeats;
};

// The cards behind `wood`, checked; `why` is "" or the first defect.
std::vector<CardView> cardsOf(const StaticMeshAsset& mesh, const StaticMeshAsset& wood, std::string& why)
{
    std::vector<CardView> cards;
    const size_t firstVertex = wood.vertices.size() / 3, vertices = mesh.vertices.size() / 3;
    const auto fail = [&](const char* what) { why = what; return cards; };
    why.clear();

    if (mesh.normals.size() != vertices * 3 || mesh.uvs.size() != vertices * 2) return fail("attribute count mismatch");
    if (vertices < firstVertex || (vertices - firstVertex) % 4 != 0) return fail("not four vertices per card");
    if ((mesh.indices.size() - wood.indices.size()) / 6 != (vertices - firstVertex) / 4) return fail("not two triangles per card");
    if (!std::equal(wood.vertices.begin(), wood.vertices.end(), mesh.vertices.begin())
        || !std::equal(wood.indices.begin(), wood.indices.end(), mesh.indices.begin())) return fail("the cards changed the wood");

    for (size_t v = firstVertex; v < vertices; v += 4)
    {
        CardView card{};
        glm::vec2 data[4];
        for (size_t k = 0; k < 4; ++k)
        {
            card.corner[k] = glm::make_vec3(&mesh.vertices[(v + k) * 3]);
            const glm::vec2 packed = glm::make_vec2(&mesh.uvs[(v + k) * 2]);
            card.uv[k] = glm::fract(packed);
            data[k]    = (packed - card.uv[k]) / 64.0f; // Particle node: x = Seed, y = Alpha
            for (int c = 0; c < 3; ++c)
                if (!std::isfinite(card.corner[k][c])) return fail("position not finite");
            if (!(std::abs(glm::length(glm::make_vec3(&mesh.normals[(v + k) * 3])) - 1.0f) < 1e-3f)) return fail("normal not unit length");
            if (data[k] != data[0]) return fail("the data differs between the corners of a card");
            const glm::vec2 expected(k == 1 || k == 2 ? 1.0f : 0.0f, k >= 2 ? 1.0f : 0.0f);
            if (glm::length(card.uv[k] - expected) > 0.005f) return fail("UV does not span the quad");
        }
        card.random = data[0].x;
        const float phase = std::floor(data[0].y) / kVegetationPhaseLevels;
        card.phase   = glm::fract(phase);
        card.repeats = std::floor(phase);
        card.height  = glm::fract(data[0].y);
        if (!(card.repeats >= 0.0f && card.repeats <= 3.0f)) return fail("more than four leaf masks across");
        for (const float value : { card.random, card.phase, card.height })
            if (!(value >= 0.0f && value <= 1.0f)) return fail("vertex data outside 0..1");
        if (card.random == 0.0f) return fail("a card marked as wood");

        const size_t i = wood.indices.size() + (v - firstVertex) / 4 * 6;
        for (size_t t = i; t < i + 6; t += 3)
        {
            glm::vec3 p[3];
            for (size_t k = 0; k < 3; ++k)
            {
                if (mesh.indices[t + k] < v || mesh.indices[t + k] >= v + 4) return fail("a triangle leaves its card");
                p[k] = card.corner[mesh.indices[t + k] - v];
            }
            const glm::vec3 face = glm::cross(p[1] - p[0], p[2] - p[0]);
            if (!(glm::dot(face, glm::make_vec3(&mesh.normals[v * 3])) > 0.0f)) return fail("no area, or wound against its normal");
        }
        cards.push_back(card);
    }
    return cards;
}

// "" when every vertex and triangle is fit for the renderer, else the first defect.
std::string defect(const StaticMeshAsset& mesh)
{
    const size_t vertices = mesh.vertices.size() / 3;
    if (vertices == 0 || mesh.indices.empty()) return "empty mesh";
    if (mesh.normals.size() != vertices * 3 || mesh.uvs.size() != vertices * 2) return "attribute count mismatch";
    if (mesh.indices.size() % 3 != 0) return "index count not a multiple of 3";
    for (size_t v = 0; v < vertices; ++v)
    {
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(mesh.vertices[v * 3 + k])) return "position not finite";
        if (!(std::abs(glm::length(glm::make_vec3(&mesh.normals[v * 3])) - 1.0f) < 1e-3f)) return "normal not unit length";
        const float u = mesh.uvs[v * 2], along = mesh.uvs[v * 2 + 1];
        if (!(u >= 0.0f && u <= 1.0f) || !std::isfinite(along) || along < 0.0f) return "UV out of range";
    }
    for (size_t i = 0; i < mesh.indices.size(); i += 3)
    {
        glm::vec3 p[3], normalSum(0.0f);
        glm::vec2 uv[3];
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t v = mesh.indices[i + k];
            if (v >= vertices) return "index out of range";
            p[k]  = glm::make_vec3(&mesh.vertices[v * 3]);
            uv[k] = glm::make_vec2(&mesh.uvs[v * 2]);
            normalSum += glm::make_vec3(&mesh.normals[v * 3]);
        }
        const glm::vec3 face = glm::cross(p[1] - p[0], p[2] - p[0]);
        if (!(glm::length(face) > 0.0f)) return "triangle without area";
        if (!(glm::dot(face, normalSum) > 0.0f)) return "triangle wound against its normals";
        const glm::vec2 e1 = uv[1] - uv[0], e2 = uv[2] - uv[0];
        if (e1.x * e2.y - e1.y * e2.x == 0.0f) return "triangle without UV area";
    }
    return "";
}

} // namespace

TEST_CASE("VegetationMesh: the woody presets build valid wood inside their budget")
{
    for (VegetationSpecies species : vegetationPresets())
    {
        CAPTURE(species.name);
        const StaticMeshAsset mesh = buildWood(species);
        if (species.trunkHeight == 0.0f) { CHECK(mesh.indices.empty()); continue; }

        CHECK(defect(mesh) == "");
        CHECK(triangleCount(mesh) <= static_cast<size_t>(species.maxWoodTriangles));

        // A preset is drawn as it is described, not as the budget left it.
        species.maxWoodTriangles = 1000000;
        CHECK(sameGeometry(mesh, buildWood(species)));
    }
}

TEST_CASE("VegetationMesh: the seed alone decides the shape")
{
    VegetationSpecies species = vegetationPresets().front();
    const StaticMeshAsset first = buildWood(species);
    CHECK(sameGeometry(first, buildWood(species)));

    species.seed += 1;
    const StaticMeshAsset other = buildWood(species);
    CHECK(defect(other) == "");
    CHECK_FALSE(first.vertices == other.vertices);
}

TEST_CASE("VegetationMesh: a species over its budget is coarsened until it fits")
{
    VegetationSpecies species = vegetationPresets().front();
    const size_t described = triangleCount(buildWood(species));
    for (const int budget : { static_cast<int>(described) - 1, 300, 100, 64 })
    {
        CAPTURE(budget);
        species.maxWoodTriangles = budget;
        const StaticMeshAsset mesh = buildWood(species);
        CHECK(defect(mesh) == "");
        CHECK(triangleCount(mesh) <= static_cast<size_t>(budget));
        CHECK(triangleCount(mesh) > static_cast<size_t>(budget) / 2); // the budget is used, not thrown away
    }

    // The most a species file can ask for: 64^3 twigs. Counted, never built. The half turn
    // needs the most triangles at the coarse end.
    species.trunkSegments  = 64;
    species.radialSegments = 32;
    for (const float curve : { 30.0f, 180.0f })
        for (const int budget : { 64, 1000 })
        {
            CAPTURE(curve);
            CAPTURE(budget);
            const VegetationBranchLevel most{ 64, 1.0f, 45.0f, curve, 64 };
            species.trunkCurve       = curve;
            species.branches         = { most, most, most };
            species.maxWoodTriangles = budget;
            const StaticMeshAsset mesh = buildWood(species);
            CHECK(defect(mesh) == "");
            CHECK(triangleCount(mesh) <= static_cast<size_t>(budget));
        }
}

TEST_CASE("VegetationMesh: a bare trunk is a tapered tube that faces outwards")
{
    VegetationSpecies species{ .trunkHeight = 3.0f, .trunkRadius = 0.2f, .trunkTaper = 0.5f,
                               .trunkSegments = 2, .radialSegments = 8 };
    const StaticMeshAsset mesh = buildWood(species);
    CHECK(defect(mesh) == "");
    CHECK(triangleCount(mesh) == 2 * 2 * 8 + 6);
    for (size_t v = 0; v < mesh.vertices.size() / 3; ++v)
    {
        const glm::vec3 p = glm::make_vec3(&mesh.vertices[v * 3]), n = glm::make_vec3(&mesh.normals[v * 3]);
        CHECK(glm::length(glm::vec2(p.x, p.z)) == doctest::Approx(0.2f * (1.0f - 0.5f * p.y / 3.0f)));
        if (n.y < 0.99f) CHECK(n.x * p.x + n.z * p.z > 0.0f); // the rest is the cap, facing up
    }

    species.trunkTaper = 1.0f; // down to a point: no cap, and the last ring is one point
    const StaticMeshAsset pointed = buildWood(species);
    CHECK(defect(pointed) == "");
    CHECK(triangleCount(pointed) == 8 * 3);
}

// The corners of what a species file may hold.
TEST_CASE("VegetationMesh: values at the edge of their range still give valid wood")
{
    const VegetationSpecies tree = vegetationPresets().front();
    VegetationSpecies species = tree;

    species.branches = { { 5, 0.5f, 0.0f, 90.0f, 3 }, { 3, 0.5f, 180.0f, -90.0f, 1 } }; // along the trunk: no "upwards"
    CHECK(defect(buildWood(species)) == "");
    species.trunkCurve = -180.0f;
    CHECK(defect(buildWood(species)) == "");
    species.trunkSegments = 1; // a half turn in one piece would be flat
    species.branches      = { { 5, 0.5f, 45.0f, 180.0f, 1 } };
    CHECK(defect(buildWood(species)) == "");

    species = tree;
    species.branches[0].count = 0;
    const size_t trunkOnly = triangleCount(buildWood(species));
    CHECK(trunkOnly > 0);
    species = tree;
    species.branches[0].length = 0.0f;
    CHECK(triangleCount(buildWood(species)) == trunkOnly);

    species = tree;
    species.trunkRadius = 0.0f;
    CHECK(buildWood(species).indices.empty());
}

TEST_CASE("VegetationMesh: every plant gets its cards, inside the budget and with data in 0..1")
{
    for (VegetationSpecies species : vegetationPresets())
    {
        CAPTURE(species.name);
        const StaticMeshAsset wood = buildWood(species);
        for (const uint32_t v : wood.indices) REQUIRE(std::floor(wood.uvs[v * 2]) == 0.0f); // Seed 0

        for (const int budget : { species.leafCards, 0, 1, 7, 20000 })
        {
            CAPTURE(budget);
            species.leafCards = budget;
            const StaticMeshAsset mesh = buildVegetationMesh(species);
            std::string why;
            const std::vector<CardView> cards = cardsOf(mesh, wood, why);
            CHECK(why == "");
            CHECK(cards.size() == static_cast<size_t>(budget));
            CHECK(sameGeometry(mesh, buildVegetationMesh(species)));
        }
    }
}

TEST_CASE("VegetationMesh: cards are valid at the edge of a species' ranges, and on a bare trunk")
{
    const VegetationSpecies tree = vegetationPresets().front();
    const auto check = [](const VegetationSpecies& species)
    {
        std::string why;
        const std::vector<CardView> cards = cardsOf(buildVegetationMesh(species), buildWood(species), why);
        CHECK(why == "");
        CHECK(cards.size() == static_cast<size_t>(species.leafCards));
    };

    VegetationSpecies species = tree;
    species.branches = { { 5, 0.5f, 0.0f, 90.0f, 3 }, { 3, 0.5f, 180.0f, -180.0f, 1 } };
    species.trunkCurve = 180.0f;
    check(species);
    species.branches.clear();
    check(species);
    species.leafWidth  = 0.001f;
    species.leafHeight = 20.0f;
    check(species);

    species = tree;
    species.trunkHeight = 0.0f; // a tree without a stem stands on the ground
    check(species);
}

TEST_CASE("VegetationMesh: the card data tells the cards of a tree apart")
{
    const VegetationSpecies species = vegetationPresets().front();
    std::string why;
    const std::vector<CardView> cards = cardsOf(buildVegetationMesh(species), buildWood(species), why);
    REQUIRE(why == "");

    std::set<float> phases;
    float  low = 1.0f, high = 0.0f, lowTop = 1e9f, highTop = 0.0f;
    for (const CardView& card : cards)
    {
        phases.insert(card.phase);
        float top = 0.0f;
        for (const glm::vec3& p : card.corner) top = std::max(top, p.y);
        if (card.height < low)  { low = card.height;  lowTop = top; }
        if (card.height > high) { high = card.height; highTop = top; }
    }
    CHECK(phases.size() == static_cast<size_t>(kVegetationPhaseLevels)); // 36 twigs
    CHECK(high > 0.95f);
    CHECK(low < 0.5f);
    CHECK(lowTop / highTop == doctest::Approx(low).epsilon(0.05));
}

// A season thins the leaves by keeping the cards with random <= density.
TEST_CASE("VegetationMesh: the density keeps its share of the cards, on a small plant too")
{
    for (VegetationSpecies species : vegetationPresets())
        for (const uint32_t seed : { 1u, 2u, 3u, 4u, 5u })
        {
            species.seed = seed;
            CAPTURE(species.name);
            CAPTURE(seed);
            std::string why;
            const std::vector<CardView> cards = cardsOf(buildVegetationMesh(species), buildWood(species), why);
            REQUIRE(why == "");
            for (const float density : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
            {
                CAPTURE(density);
                const auto kept = std::count_if(cards.begin(), cards.end(), [&](const CardView& c) { return c.random <= density; });
                const float expected = density * static_cast<float>(cards.size());
                if (density == 0.0f || density == 1.0f) CHECK(static_cast<float>(kept) == expected);
                else CHECK(std::abs(static_cast<float>(kept) - expected) <= 2.0f + 0.03f * expected);
            }
        }
}

TEST_CASE("VegetationMesh: fewer cards are the first of many, none moves")
{
    for (VegetationSpecies species : vegetationPresets())
    {
        CAPTURE(species.name);
        const StaticMeshAsset many = buildVegetationMesh(species);
        species.leafCards /= 2;
        const StaticMeshAsset few = buildVegetationMesh(species);
        REQUIRE(few.vertices.size() < many.vertices.size());
        CHECK(std::equal(few.vertices.begin(), few.vertices.end(), many.vertices.begin()));
    }
}

TEST_CASE("VegetationMesh: grass is crossed quads on the ground, without a trunk")
{
    const auto grass = std::find_if(vegetationPresets().begin(), vegetationPresets().end(),
                                    [](const VegetationSpecies& s) { return s.kind == VegetationKind::Grass; });
    REQUIRE(grass != vegetationPresets().end());
    const StaticMeshAsset wood = buildWood(*grass);
    CHECK(wood.vertices.empty());

    const StaticMeshAsset mesh = buildVegetationMesh(*grass);
    std::string why;
    const std::vector<CardView> cards = cardsOf(mesh, wood, why);
    REQUIRE(why == "");
    REQUIRE(cards.size() >= 2);
    REQUIRE(cards.size() % 2 == 0);

    float plantHeight = 0.0f;
    for (size_t v = 1; v < mesh.vertices.size(); v += 3) plantHeight = std::max(plantHeight, mesh.vertices[v]);
    for (size_t i = 0; i < cards.size(); i += 2)
    {
        CAPTURE(i);
        const CardView& a = cards[i];
        const CardView& b = cards[i + 1];
        const glm::vec3 footA = 0.5f * (a.corner[0] + a.corner[1]), footB = 0.5f * (b.corner[0] + b.corner[1]);
        CHECK(glm::length(footA - footB) < 1e-5f);
        CHECK(std::abs(glm::dot(glm::normalize(a.corner[1] - a.corner[0]), glm::normalize(b.corner[1] - b.corner[0]))) < 1e-4f);
        CHECK(a.phase == b.phase); // the wind does not pull a cross apart
        for (const CardView& card : { a, b })
            for (int k = 0; k < 4; ++k) // the documented height within a card on the ground
                CHECK(std::abs(card.height * card.uv[k].y - card.corner[k].y / plantHeight) < 0.02f);
    }
}

namespace {

// The part of a plant that its Seed marks as wood; the cards follow it.
StaticMeshAsset woodOf(const StaticMeshAsset& mesh)
{
    size_t vertices = 0;
    while (vertices * 2 < mesh.uvs.size() && std::floor(mesh.uvs[vertices * 2]) == 0.0f) ++vertices;
    StaticMeshAsset wood;
    wood.vertices.assign(mesh.vertices.begin(), mesh.vertices.begin() + vertices * 3);
    wood.normals.assign(mesh.normals.begin(), mesh.normals.begin() + vertices * 3);
    wood.uvs.assign(mesh.uvs.begin(), mesh.uvs.begin() + vertices * 2);
    for (const uint32_t i : mesh.indices)
        if (i < vertices) wood.indices.push_back(i);
    return wood;
}

// The chain of `species`, every promise of buildVegetationLods checked.
AutoLod::Chain checkedLods(const VegetationSpecies& species, std::vector<StaticMeshAsset>* out = nullptr)
{
    const StaticMeshAsset lod0 = buildVegetationMesh(species);
    std::vector<StaticMeshAsset> meshes;
    const AutoLod::Chain chain = buildVegetationLods(species, lod0, meshes);

    CHECK(chain.error == "");
    REQUIRE(chain.levels.size() == meshes.size() + 1);
    CHECK(chain.levels.size() <= static_cast<size_t>(species.lodCount));
    CHECK(chain.levels[0].triangles == triangleCount(lod0));
    for (size_t i = 0; i < meshes.size(); ++i)
    {
        CAPTURE(i);
        const AutoLod::Level& level = chain.levels[i + 1];
        CHECK(level.triangles == triangleCount(meshes[i]));
        CHECK(level.triangles < chain.levels[i].triangles);
        CHECK(level.worldError >= chain.levels[i].worldError);
        CHECK(level.worldError > 0.0f);

        const StaticMeshAsset wood = woodOf(meshes[i]);
        if (!wood.vertices.empty()) CHECK(defect(wood) == "");
        std::string why;
        cardsOf(meshes[i], wood, why);
        CHECK(why == "");
    }
    if (species.lodCount > 1) CHECK(chain.levels.back().triangles <= 8);
    if (out) *out = std::move(meshes);
    return chain;
}

} // namespace

TEST_CASE("VegetationMesh: the triangles fall with every level, down to 8 at most")
{
    for (const VegetationSpecies& species : vegetationPresets())
    {
        CAPTURE(species.name);
        const AutoLod::Chain chain = checkedLods(species);
        CHECK(chain.levels.size() == static_cast<size_t>(species.lodCount)); // no level of a preset is lost
        for (const AutoLod::Level& level : chain.levels) MESSAGE(species.name << ": " << level.triangles << " triangles, off by " << level.worldError << " m");
    }
}

TEST_CASE("VegetationMesh: the levels are valid at the edge of a species' ranges")
{
    for (const VegetationSpecies& preset : vegetationPresets())
        for (const int lods : { 1, 2, 8 })
            for (const int cards : { 0, 1, 2, 3, 7, 400 })
            {
                CAPTURE(preset.name);
                CAPTURE(lods);
                CAPTURE(cards);
                VegetationSpecies species = preset;
                species.lodCount  = lods;
                species.leafCards = cards;
                checkedLods(species);
            }

    VegetationSpecies species = vegetationPresets().front();
    species.lodCount = 8;
    for (const float curve : { 180.0f, -180.0f }) // the last trunk is one piece all the same
    {
        CAPTURE(curve);
        species.trunkCurve = curve;
        checkedLods(species);
    }
    species.branches = { { 5, 0.5f, 0.0f, 90.0f, 3 }, { 3, 0.5f, 180.0f, -180.0f, 1 }, { 2, 0.5f, 45.0f, 0.0f, 1 } };
    checkedLods(species);
    species.branches.clear();
    checkedLods(species);
}

TEST_CASE("VegetationMesh: a level keeps the plant's size and the data of the cards it keeps")
{
    const auto extent = [](const StaticMeshAsset& mesh)
    {
        glm::vec3 lo(1e9f), hi(-1e9f);
        for (size_t v = 0; v < mesh.vertices.size(); v += 3)
        {
            lo = glm::min(lo, glm::make_vec3(&mesh.vertices[v]));
            hi = glm::max(hi, glm::make_vec3(&mesh.vertices[v]));
        }
        return hi - lo;
    };
    std::vector<VegetationSpecies> plants = vegetationPresets();
    plants.push_back(plants[2]); // a patch of grass: its levels must not shrink to its middle
    plants.back().name      = "Patch";
    plants.back().leafCards = 200;
    plants.back().lodCount  = 5;
    for (const VegetationSpecies& species : plants)
    {
        CAPTURE(species.name);
        const StaticMeshAsset lod0 = buildVegetationMesh(species);
        std::string why;
        const std::vector<CardView> all = cardsOf(lod0, woodOf(lod0), why);
        for (const CardView& card : all) CHECK(card.repeats == 0.0f);
        std::vector<StaticMeshAsset> meshes;
        checkedLods(species, &meshes);
        for (size_t i = 0; i < meshes.size(); ++i)
        {
            CAPTURE(i);
            const glm::vec3 a = extent(lod0), b = extent(meshes[i]);
            CHECK(b.y == doctest::Approx(a.y).epsilon(0.25));
            CHECK(std::max(b.x, b.z) > 0.6f * std::max(a.x, a.z));
            CHECK(std::max(b.x, b.z) < 1.4f * std::max(a.x, a.z));

            const bool crown = i + 1 == meshes.size() && species.trunkHeight > 0.0f;
            for (const CardView& card : cardsOf(meshes[i], woodOf(meshes[i]), why))
                if (crown) CHECK(card.repeats > 0.0f); // leaves near their size at LOD 0, not one mask over it all
                else CHECK(std::any_of(all.begin(), all.end(), [&](const CardView& c)
                                       { return c.random == card.random && c.phase == card.phase && card.repeats == 0.0f; }));
        }
    }
}

// The file that the Static Mesh tab, a mesh entity and a foliage layer read an Auto-LOD chain from.
TEST_CASE("VegetationMesh: the levels are stored and found like an Auto-LOD chain")
{
    const fs::path root = fs::temp_directory_path() / "he_test_vegetation_lods";
    std::error_code ec;
    for (VegetationSpecies species : vegetationPresets())
    {
        CAPTURE(species.name);
        fs::remove_all(root, ec);
        fs::create_directories(root);

        const auto store = [&]
        {
            StaticMeshAsset mesh = buildVegetationMesh(species);
            mesh.path         = "Plant.hasset";
            mesh.materialPath = "PlantMat.hasset";
            std::vector<StaticMeshAsset> meshes;
            const AutoLod::Chain chain = buildVegetationLods(species, mesh, meshes);
            return AutoLod::store(mesh, chain, std::move(meshes), root);
        };
        const AutoLod::Chain chain = store();
        REQUIRE(chain.error == "");

        std::vector<HE::AutoLodApply::Level> levels;
        for (const StaticMeshAsset::Lod& lod : AutoLod::levelsInFile(root, "Plant.hasset")) levels.push_back({ lod.id, lod.worldError });
        REQUIRE(levels.size() == static_cast<size_t>(species.lodCount) - 1);

        ContentManager content(root.string());
        content.scanContentDirectory();
        for (size_t i = 0; i < levels.size(); ++i)
        {
            CAPTURE(i);
            REQUIRE(content.ensureResident(levels[i].mesh));
            const StaticMeshAsset* level = content.getStaticMesh(levels[i].mesh);
            REQUIRE(level);
            CHECK(triangleCount(*level) == chain.levels[i + 1].triangles);
            CHECK(level->materialPath == "PlantMat.hasset");
            CHECK(content.lodBaseOf(levels[i].mesh) == content.idForPath("Plant.hasset"));
        }

        // A layer as it comes: no level starts behind its draw distance.
        FoliageLayer layer;
        CHECK(HE::AutoLodApply::fillFoliageLayer(layer, levels, {}) == levels.size());

        const AutoLod::Chain again = store();
        REQUIRE(again.levels.size() == chain.levels.size());
        for (size_t i = 1; i < chain.levels.size(); ++i) CHECK(again.levels[i].id == chain.levels[i].id);

        species.lodCount = 1; // the levels of the last run do not stay behind
        CHECK(store().error == "");
        CHECK(AutoLod::levelCount(root, "Plant.hasset") == 0);
    }
    fs::remove_all(root, ec);
}

// The way mesh_gen writes its meshes. The card data must come back to the bit.
TEST_CASE("VegetationMesh: a plant goes through a .hasset file unchanged")
{
    const fs::path root = fs::temp_directory_path() / "he_test_vegetation_mesh";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);

    StaticMeshAsset mesh = buildVegetationMesh(vegetationPresets().front());
    mesh.path = "Tree.hasset";
    mesh.id   = HE::UUID::generate();
    {
        ContentManager writer;
        writer.setContentRoot(root.string());
        REQUIRE(writer.saveAsset(mesh));
    }
    ContentManager reader;
    reader.setContentRoot(root.string());
    const StaticMeshAsset* loaded = reader.getStaticMesh(reader.loadAsset(mesh.path));
    REQUIRE(loaded);
    CHECK(loaded->name == mesh.name);
    CHECK(sameGeometry(*loaded, mesh));

    fs::remove_all(root, ec);
}
