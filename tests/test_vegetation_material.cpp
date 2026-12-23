#include "doctest.h"
#include "VegetationMaterial.h"
#include "VegetationMesh.h"

#include <ContentManager/ContentManager.h>
#include <MaterialGraph/MatCpuEval.h>
#include <MaterialGraph/MaterialGraph.h>
#include <material/MaterialShaderLibrary.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#endif

namespace fs = std::filesystem;
using namespace HE;

namespace {

// The whole graph of one species, so the shader stays cheap: a plant is drawn thousands of times.
constexpr size_t kNodeBudget = 96;

MaterialAsset materialOf(const VegetationSpecies& species)
{
    return buildVegetationMaterial(species, buildVegetationMesh(species));
}

MaterialGraph graphOf(const MaterialAsset& material)
{
    MaterialGraph g;
    REQUIRE(materialGraphFromJson(material.nodeGraphJson, g));
    return g;
}

int idOf(const MaterialGraph& g, MatNodeType type)
{
    for (const MatGraphNode& n : g.nodes)
        if (n.type == type) return n.id;
    return 0;
}

// The material on one card, run on the CPU. That evaluator knows no mesh and no sun, so the
// Particle node becomes the UV node and two parameters, and the Emissive pin is let go.
struct CardShader
{
    MatCpuProgram program;

    explicit CardShader(const VegetationSpecies& species)
    {
        MaterialGraph g = graphOf(materialOf(species));
        const int particle = idOf(g, MatNodeType::ParticleData), out = idOf(g, MatNodeType::Output);
        int stand[3] = { g.addNode(MatNodeType::UV), g.addNode(MatNodeType::ParamFloat), g.addNode(MatNodeType::ParamFloat) };
        g.findNode(stand[0])->p[0] = g.findNode(stand[0])->p[1] = 1.0f; // tiling
        g.findNode(stand[1])->s = "Alpha";
        g.findNode(stand[2])->s = "Seed";
        for (MatGraphLink& l : g.links)
            if (l.srcNode == particle) { l.srcNode = stand[l.srcPin]; l.srcPin = 0; }
        g.disconnectInput(out, kMatOutputEmissivePin);
        g.findNode(out)->p[3] = static_cast<float>(MatDomain::UserInterface); // unlit: the base colour
        std::string error;
        REQUIRE_MESSAGE(program.compile(g, {}, nullptr, &error), error);
    }

    void card(float alpha, float seed) { program.bindParams({ "Alpha", "Seed" }, { alpha, 0, 0, 0, seed, 0, 0, 0 }); }

    bool visible(glm::vec2 uv, glm::vec3* color = nullptr) const
    {
        bool discarded = false;
        const glm::vec4 c = program.eval({}, uv, glm::vec3(1.0f), 0.0f, {}, discarded);
        if (color) *color = glm::vec3(c);
        return !discarded;
    }

    float coverage() const
    {
        constexpr int side = 64;
        int hits = 0;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                hits += visible((glm::vec2(x, y) + 0.5f) / float(side));
        return static_cast<float>(hits) / static_cast<float>(side * side);
    }
};

} // namespace

TEST_CASE("VegetationMaterial: small, masked, double-sided and without textures")
{
    for (const VegetationSpecies& species : vegetationPresets())
    {
        CAPTURE(species.name);
        const MaterialAsset material = materialOf(species);
        CHECK(material.doubleSided);
        const MaterialGraph g = graphOf(material);
        MESSAGE(species.name, ": ", g.nodes.size(), " nodes");
        CHECK(g.nodes.size() <= kNodeBudget);

        std::set<int> read;
        for (const MatGraphLink& l : g.links) read.insert(l.srcNode);
        for (const MatGraphNode& n : g.nodes)
            CHECK_MESSAGE((n.type == MatNodeType::Output || read.count(n.id)), "node ", n.id, " feeds nothing");

        const MatShaderGen gen = generateFragment(g);
        CHECK(gen.blendMode == static_cast<uint8_t>(MatBlendMode::Masked));
        CHECK(gen.textures.empty());
        CHECK(gen.vertexBody.find("heLight.camPos.w") != std::string::npos); // the wind
        CHECK(gen.vertexBody == generateFragment(graphOf(materialOf(species))).vertexBody);
        std::set<std::string> params;
        for (const MatParamSlot& s : gen.params) params.insert(s.name);
        std::set<std::string> expected{ "LeafColor", "Translucency", "Wind" };
        if (species.trunkHeight > 0.0f) expected.insert("BarkColor");
        CHECK(params == expected);
    }
}

TEST_CASE("VegetationMaterial: the defaults show leaves on every card and never cut the wood")
{
    for (const VegetationSpecies& species : vegetationPresets())
    {
        CAPTURE(species.name);
        CardShader shader(species);
        glm::vec3 pale, dark, bark;

        shader.card(0.0f, 1.0f);
        const float coverage = shader.coverage();
        CAPTURE(coverage);
        CHECK(coverage > 0.35f); // a plant, not a few specks
        CHECK(coverage < 0.75f); // leaves, not the card
        CHECK_FALSE(shader.visible({ 0.01f, 0.99f })); // the tip's corners would show the quad
        CHECK_FALSE(shader.visible({ 0.99f, 0.99f }));

        const glm::vec2 onLeaf(0.5f, 0.12f);
        REQUIRE(shader.visible(onLeaf, &pale));
        CHECK(pale.g > 1.3f * pale.r);
        CHECK(pale.g > 1.3f * pale.b);
        CHECK(pale.g > 0.15f); // not black
        shader.card(0.0f, 1.0f / 64.0f);
        REQUIRE(shader.visible(onLeaf, &dark));
        CHECK(dark.g < 0.8f * pale.g);

        if (species.trunkHeight <= 0.0f) continue;
        shader.card(37.0f, 0.0f); // Alpha is garbage on wood
        CHECK(shader.coverage() == 1.0f);
        shader.visible(onLeaf, &bark);
        CHECK(bark.r > bark.g);

        // The far crown card: four times the leaves, the same share of them, and round.
        const auto changes = [&] {
            int n = 0;
            for (int y = 1; y < 512; ++y)
                n += shader.visible({ 0.45f, (y + 0.5f) / 512.0f }) != shader.visible({ 0.45f, (y - 0.5f) / 512.0f });
            return n;
        };
        shader.card(0.5f, 1.0f);
        const int once = changes();
        shader.card(3.0f * kVegetationPhaseLevels + 0.5f, 1.0f);
        CHECK(changes() > 2 * once);
        CHECK(shader.coverage() == doctest::Approx(coverage).epsilon(0.1));
        for (const glm::vec2 corner : { glm::vec2(0.04f, 0.04f), glm::vec2(0.96f, 0.04f), glm::vec2(0.04f, 0.96f), glm::vec2(0.96f, 0.96f) })
            CHECK_FALSE(shader.visible(corner));
    }
}

// A species' file as the generator will write it, down to the shaders the renderers ask for.
TEST_CASE("VegetationMaterial: a saved species material loads and compiles for every backend")
{
    const fs::path root = fs::temp_directory_path() / "he_test_vegetation_material";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);

    for (const VegetationSpecies& species : vegetationPresets())
    {
        CAPTURE(species.name);
        MaterialAsset built = materialOf(species);
        built.path = species.name + ".hasset";
        built.id   = HE::UUID::generate();
        {
            ContentManager writer;
            writer.setContentRoot(root.string());
            REQUIRE(writer.saveAsset(built));
        }
        ContentManager reader;
        reader.setContentRoot(root.string());
        const MaterialAsset* m = reader.getMaterial(reader.loadAsset(built.path));
        REQUIRE(m); // doubleSided is in no material file: every backend draws both sides
        CHECK(m->blendMode == static_cast<uint8_t>(MatBlendMode::Masked));
        CHECK(m->customShaderFragGlsl.find("discard") != std::string::npos);
        CHECK(m->customShaderGBufGlsl.find("discard") != std::string::npos);
        REQUIRE_FALSE(m->customShaderVertGlsl.empty());

#if defined(HE_TESTS_HAVE_SHADERC)
        using B = MaterialShaderLibrary::Backend;
        MaterialShaderLibrary lib;
        const auto hash = [](const std::string& s) { return static_cast<uint64_t>(std::hash<std::string>{}(s)); };
        const std::string &frag = m->customShaderFragGlsl, &gbuf = m->customShaderGBufGlsl, &vert = m->customShaderVertGlsl;
        for (const B b : { B::Metal, B::GLSL410, B::GLSL430, B::GLSLES300, B::HLSL, B::SpirV })
        {
            CAPTURE(static_cast<int>(b));
            const auto& ps  = lib.fragment(hash(frag), frag, b);
            const auto& gb  = lib.fragment(hash(gbuf), gbuf, b);
            const auto& vs  = lib.customVertex(hash(vert), vert, b);
            const auto& vsi = lib.customVertexInstanced(hash(vert), vert, b);
            CHECK_MESSAGE(ps.ok, ps.log);
            CHECK_MESSAGE(gb.ok, gb.log);
            CHECK_MESSAGE(vs.ok, vs.log);
            CHECK_MESSAGE(vsi.ok, vsi.log);
            if (b == B::GLSL410 || b == B::GLSLES300) continue; // no clustered lights there
            const auto& cl = lib.fragmentClustered(hash(frag), frag, b);
            CHECK_MESSAGE(cl.ok, cl.log);
#if defined(_WIN32)
            if (b != B::HLSL) continue;
            const auto fxc = [](const std::string& source, const char* profile) {
                Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
                const HRESULT hr = D3DCompile(source.c_str(), source.size(), "vegetation", nullptr, nullptr, "main",
                                              profile, 0, 0, &code, &errors);
                return SUCCEEDED(hr) ? std::string()
                     : errors        ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize())
                                     : std::string("no message");
            };
            CHECK(fxc("float4 main() : SV_Target { return nonsense; }", "ps_5_0") != ""); // it does judge
            CHECK(fxc(ps.source, "ps_5_0") == "");
            CHECK(fxc(cl.source, "ps_5_0") == "");
            CHECK(fxc(gb.source, "ps_5_0") == "");
            CHECK(fxc(vs.source, "vs_5_0") == "");
            CHECK(fxc(vsi.source, "vs_5_0") == "");
#endif
        }
#endif
    }
    fs::remove_all(root, ec);
}
