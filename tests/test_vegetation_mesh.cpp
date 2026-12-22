#include "doctest.h"
#include "VegetationMesh.h"

#include <ContentManager/ContentManager.h>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <filesystem>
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
        const StaticMeshAsset mesh = buildVegetationWood(species);
        if (species.trunkHeight == 0.0f) { CHECK(mesh.indices.empty()); continue; }

        CHECK(defect(mesh) == "");
        CHECK(triangleCount(mesh) <= static_cast<size_t>(species.maxWoodTriangles));

        // A preset is drawn as it is described, not as the budget left it.
        species.maxWoodTriangles = 1000000;
        CHECK(sameGeometry(mesh, buildVegetationWood(species)));
    }
}

TEST_CASE("VegetationMesh: the seed alone decides the shape")
{
    VegetationSpecies species = vegetationPresets().front();
    const StaticMeshAsset first = buildVegetationWood(species);
    CHECK(sameGeometry(first, buildVegetationWood(species)));

    species.seed += 1;
    const StaticMeshAsset other = buildVegetationWood(species);
    CHECK(defect(other) == "");
    CHECK_FALSE(first.vertices == other.vertices);
}

TEST_CASE("VegetationMesh: a species over its budget is coarsened until it fits")
{
    VegetationSpecies species = vegetationPresets().front();
    const size_t described = triangleCount(buildVegetationWood(species));
    for (const int budget : { static_cast<int>(described) - 1, 300, 100, 64 })
    {
        CAPTURE(budget);
        species.maxWoodTriangles = budget;
        const StaticMeshAsset mesh = buildVegetationWood(species);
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
            const StaticMeshAsset mesh = buildVegetationWood(species);
            CHECK(defect(mesh) == "");
            CHECK(triangleCount(mesh) <= static_cast<size_t>(budget));
        }
}

TEST_CASE("VegetationMesh: a bare trunk is a tapered tube that faces outwards")
{
    VegetationSpecies species{ .trunkHeight = 3.0f, .trunkRadius = 0.2f, .trunkTaper = 0.5f,
                               .trunkSegments = 2, .radialSegments = 8 };
    const StaticMeshAsset mesh = buildVegetationWood(species);
    CHECK(defect(mesh) == "");
    CHECK(triangleCount(mesh) == 2 * 2 * 8 + 6);
    for (size_t v = 0; v < mesh.vertices.size() / 3; ++v)
    {
        const glm::vec3 p = glm::make_vec3(&mesh.vertices[v * 3]), n = glm::make_vec3(&mesh.normals[v * 3]);
        CHECK(glm::length(glm::vec2(p.x, p.z)) == doctest::Approx(0.2f * (1.0f - 0.5f * p.y / 3.0f)));
        if (n.y < 0.99f) CHECK(n.x * p.x + n.z * p.z > 0.0f); // the rest is the cap, facing up
    }

    species.trunkTaper = 1.0f; // down to a point: no cap, and the last ring is one point
    const StaticMeshAsset pointed = buildVegetationWood(species);
    CHECK(defect(pointed) == "");
    CHECK(triangleCount(pointed) == 8 * 3);
}

// The corners of what a species file may hold.
TEST_CASE("VegetationMesh: values at the edge of their range still give valid wood")
{
    const VegetationSpecies tree = vegetationPresets().front();
    VegetationSpecies species = tree;

    species.branches = { { 5, 0.5f, 0.0f, 90.0f, 3 }, { 3, 0.5f, 180.0f, -90.0f, 1 } }; // along the trunk: no "upwards"
    CHECK(defect(buildVegetationWood(species)) == "");
    species.trunkCurve = -180.0f;
    CHECK(defect(buildVegetationWood(species)) == "");
    species.trunkSegments = 1; // a half turn in one piece would be flat
    species.branches      = { { 5, 0.5f, 45.0f, 180.0f, 1 } };
    CHECK(defect(buildVegetationWood(species)) == "");

    species = tree;
    species.branches[0].count = 0;
    const size_t trunkOnly = triangleCount(buildVegetationWood(species));
    CHECK(trunkOnly > 0);
    species = tree;
    species.branches[0].length = 0.0f;
    CHECK(triangleCount(buildVegetationWood(species)) == trunkOnly);

    species = tree;
    species.trunkRadius = 0.0f;
    CHECK(buildVegetationWood(species).indices.empty());
}

// The way mesh_gen writes its meshes.
TEST_CASE("VegetationMesh: the wood goes through a .hasset file unchanged")
{
    const fs::path root = fs::temp_directory_path() / "he_test_vegetation_mesh";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);

    StaticMeshAsset mesh = buildVegetationWood(vegetationPresets().front());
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
