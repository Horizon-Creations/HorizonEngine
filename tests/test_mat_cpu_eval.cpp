#include "doctest.h"

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <MaterialGraph/MatCpuEval.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/UIEffectMaterials.h>
#include <Backends/Software/SoftwareRenderer.h>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/WidgetManager.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// ── Material graphs evaluated on the CPU (the software renderer's materials) ──
// Each case states what the GPU computes for the same graph — the rule in
// generateFragment it follows — and asks the interpreter for the same number.
// The pixel-level comparison against Metal and GL is the UITEST material sheet
// (HE_DUMP_UITEST=materials); this file pins the rules one by one.

using HE::MaterialGraph;
using HE::MatNodeType;

namespace
{
    struct G
    {
        MaterialGraph g;
        int out = 0;
        explicit G(HE::MatBlendMode blend = HE::MatBlendMode::Translucent)
        {
            out = g.addNode(MatNodeType::Output);
            g.findNode(out)->p[1] = static_cast<float>(blend);
            g.findNode(out)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
        }
        int add(MatNodeType t, float a = 0, float b = 0, float c = 0, float d = 0)
        {
            const int id = g.addNode(t);
            auto* n = g.findNode(id);
            n->p[0] = a; n->p[1] = b; n->p[2] = c; n->p[3] = d;
            return id;
        }
        void link(int s, int sp, int d, int dp) { REQUIRE(g.connect(s, sp, d, dp)); }
    };

    glm::vec4 run(const HE::MatCpuProgram& p, glm::vec2 uv = { 0.5f, 0.5f },
                  HE::MatCpuElement e = {}, glm::vec3 color = glm::vec3(1.0f), float time = 0.0f)
    {
        bool discard = false;
        return p.eval(e, uv, color, time, HE::MatCpuHooks{}, discard);
    }

    bool approx(float a, float b) { return std::abs(a - b) < 1e-5f; }
}

TEST_CASE("CPU material: arithmetic and coercion follow the codegen")
{
    G m;
    // BaseColor = Lerp(red, blue, ElementUV) — a Vec2 into a Float pin is its .x.
    const int red = m.add(MatNodeType::ConstColor, 1, 0, 0);
    const int blue = m.add(MatNodeType::ConstColor, 0, 0, 1);
    const int euv = m.add(MatNodeType::ElementUV);
    const int lerp = m.add(MatNodeType::Lerp);
    m.link(red, 0, lerp, 0); m.link(blue, 0, lerp, 1); m.link(euv, 0, lerp, 2);
    m.link(lerp, 0, m.out, HE::kMatOutputBaseColorPin);
    // Opacity = Divide(1, 0): the guard divides by max(b, 1e-5), it never NaNs.
    const int one = m.add(MatNodeType::ConstFloat, 0.25f);
    const int zero = m.add(MatNodeType::ConstFloat, 0.0f);
    const int div = m.add(MatNodeType::Divide);
    m.link(one, 0, div, 0); m.link(zero, 0, div, 1);
    const int sat = m.add(MatNodeType::Saturate);
    m.link(div, 0, sat, 0);
    m.link(sat, 0, m.out, HE::kMatOutputOpacityPin);

    HE::MatCpuProgram p;
    std::string err;
    REQUIRE_MESSAGE(p.compile(m.g, {}, nullptr, &err), err);
    const glm::vec4 c = run(p, { 0.25f, 0.9f });
    CHECK(approx(c.r, 0.75f));
    CHECK(approx(c.b, 0.25f));
    CHECK(approx(c.a, 1.0f));          // 0.25 / 1e-5, saturated
}

TEST_CASE("CPU material: logic, Step, Smoothstep, Checker and If as the GPU computes them")
{
    G m;
    const int x = m.add(MatNodeType::ConstFloat, 0.3f);
    // Equal: |a-b| < 1e-4.
    const int y = m.add(MatNodeType::ConstFloat, 0.30005f);
    const int eq = m.add(MatNodeType::Equal);
    m.link(x, 0, eq, 0); m.link(y, 0, eq, 1);
    const int yes = m.add(MatNodeType::ConstColor, 0, 1, 0);
    const int no = m.add(MatNodeType::ConstColor, 1, 0, 0);
    const int iff = m.add(MatNodeType::If);
    m.link(eq, 0, iff, 0); m.link(yes, 0, iff, 1); m.link(no, 0, iff, 2);
    // Emissive.b = Checker(uv, 2): GLSL mod, so a negative cell is 0 or 1 too.
    const int chk = m.add(MatNodeType::Checker);
    const int sc = m.add(MatNodeType::ConstFloat, 2.0f);
    m.link(sc, 0, chk, 1);
    const int comb = m.add(MatNodeType::Combine3);
    m.link(chk, 0, comb, 2);
    m.link(iff, 0, m.out, HE::kMatOutputBaseColorPin);
    m.link(comb, 0, m.out, HE::kMatOutputEmissivePin);
    // Opacity = Smoothstep(0, 1, Step(0.5, 0.7)) = smoothstep(0, 1, 1) = 1.
    const int st = m.add(MatNodeType::Step);
    const int e = m.add(MatNodeType::ConstFloat, 0.5f), v = m.add(MatNodeType::ConstFloat, 0.7f);
    m.link(e, 0, st, 0); m.link(v, 0, st, 1);
    const int ss = m.add(MatNodeType::Smoothstep);
    m.link(st, 0, ss, 2);
    m.link(ss, 0, m.out, HE::kMatOutputOpacityPin);

    HE::MatCpuProgram p;
    REQUIRE(p.compile(m.g));
    const glm::vec4 a = run(p, { 0.1f, 0.1f });   // checker cell (0,0) → 0
    CHECK(approx(a.g, 1.0f));
    CHECK(approx(a.r, 0.0f));
    CHECK(approx(a.b, 0.0f));
    CHECK(approx(a.a, 1.0f));
    const glm::vec4 b = run(p, { 0.6f, 0.1f });   // cell (1,0) → 1
    CHECK(approx(b.b, 1.0f));
}

TEST_CASE("CPU material: functions inline with their authored defaults; switches resolve")
{
    // f(In) = In * 2, In defaults to 0.25 when the caller leaves it unwired.
    MaterialGraph fn;
    const int in = fn.addNode(MatNodeType::FnInput);
    fn.findNode(in)->s = "In"; fn.findNode(in)->p[0] = 0; fn.findNode(in)->p[1] = 0.25f; fn.findNode(in)->p[2] = 1;
    const int two = fn.addNode(MatNodeType::ConstFloat);
    fn.findNode(two)->p[0] = 2.0f;
    const int mul = fn.addNode(MatNodeType::Multiply);
    REQUIRE(fn.connect(in, 0, mul, 0));
    REQUIRE(fn.connect(two, 0, mul, 1));
    const int fo = fn.addNode(MatNodeType::FnOutput);
    fn.findNode(fo)->s = "Out"; fn.findNode(fo)->p[0] = 0;
    REQUIRE(fn.connect(mul, 0, fo, 0));
    const HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
    { return path == "F.hasset" ? &fn : nullptr; };

    G m;
    const int call = m.add(MatNodeType::FunctionCall);
    m.g.findNode(call)->s = "F.hasset";
    // A switch named "Flip": on takes pin 0 (the call), off pin 1 (black).
    const int sw = m.add(MatNodeType::StaticSwitch, 1.0f);
    m.g.findNode(sw)->s = "Flip";
    m.link(call, 0, sw, 0);
    m.link(sw, 0, m.out, HE::kMatOutputBaseColorPin);

    HE::MatCpuProgram p;
    REQUIRE(p.compile(m.g, loader));
    CHECK(approx(run(p).r, 0.5f));      // 0.25 * 2, splatted
    std::map<std::string, bool> off{ { "Flip", false } };
    REQUIRE(p.compile(m.g, loader, &off));
    CHECK(approx(run(p).r, 0.0f));
}

TEST_CASE("CPU material: parameters come from the asset by name, Bool thresholded")
{
    G m;
    const int col = m.add(MatNodeType::ParamColor, 0.1f, 0.2f, 0.3f);
    m.g.findNode(col)->s = "Tint";
    const int b = m.add(MatNodeType::ParamBool, 0.0f);
    m.g.findNode(b)->s = "On";
    m.link(col, 0, m.out, HE::kMatOutputBaseColorPin);
    m.link(b, 0, m.out, HE::kMatOutputOpacityPin);

    HE::MatCpuProgram p;
    REQUIRE(p.compile(m.g));
    CHECK(approx(run(p).g, 0.2f));    // authored default before anything is bound
    CHECK(approx(run(p).a, 0.0f));
    p.bindParams({ "On", "Tint" }, { 0.7f, 0, 0, 0,   0.9f, 0.8f, 0.7f, 0 });
    CHECK(approx(run(p).r, 0.9f));
    CHECK(approx(run(p).a, 1.0f));     // 0.7 → step(0.5, 0.7)
}

TEST_CASE("CPU material: the element inputs, Masked discard, and refusing what needs a world")
{
    G m(HE::MatBlendMode::Masked);
    // Mask = Rounded Rect SDF's Mask with radius 20 on a 100x100 element: the
    // corner pixel is outside the rounding, the middle inside.
    const int rr = m.add(MatNodeType::RoundedRectSDF);
    const int r20 = m.add(MatNodeType::ConstFloat, 20.0f);
    m.link(r20, 0, rr, 0);
    m.link(rr, 1, m.out, HE::kMatOutputOpacityPin);
    const int st = m.add(MatNodeType::ElementState);
    const int c3 = m.add(MatNodeType::Combine3);
    m.link(st, 0, c3, 0);           // Hovered
    m.link(st, 3, c3, 2);           // Disabled
    m.link(c3, 0, m.out, HE::kMatOutputBaseColorPin);

    HE::MatCpuProgram p;
    REQUIRE(p.compile(m.g));
    HE::MatCpuElement e;
    e.size = { 100.0f, 100.0f };
    e.state = { 1.0f, 0.0f, 0.0f, 0.5f };
    bool discard = false;
    const glm::vec4 mid = p.eval(e, { 0.5f, 0.5f }, glm::vec3(1.0f), 0.0f, {}, discard);
    CHECK_FALSE(discard);
    CHECK(approx(mid.r, 1.0f));
    CHECK(approx(mid.b, 0.5f));
    p.eval(e, { 0.005f, 0.005f }, glm::vec3(1.0f), 0.0f, {}, discard);
    CHECK(discard);

    // A node that needs a mesh is refused by name, not drawn wrong.
    G w;
    const int fr = w.add(MatNodeType::Fresnel, 5.0f);
    w.link(fr, 0, w.out, HE::kMatOutputBaseColorPin);
    HE::MatCpuProgram q;
    std::string err;
    CHECK_FALSE(q.compile(w.g, {}, nullptr, &err));
    CHECK(err == "Fresnel");
    CHECK_FALSE(HE::matCpuSupports(MatNodeType::NormalWS));
    CHECK(HE::matCpuSupports(MatNodeType::Backdrop));
}

#ifdef HE_EDITOR_DEPS_DIR
TEST_CASE("CPU material: every shipped UI effect compiles for the CPU")
{
    const std::filesystem::path dir =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "MaterialFunctions";
    REQUIRE(std::filesystem::is_directory(dir));
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(dir))
        if (entry.path().extension() == ".hasset") names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    REQUIRE(names.size() >= 9);

    // Load everything, then read: the next loadAsset moves every getter pointer.
    ContentManager cm(dir.string());
    std::vector<HE::UUID> ids;
    for (const std::string& f : names) ids.push_back(cm.loadAsset(f));
    std::map<std::string, MaterialGraph> fns;
    for (size_t i = 0; i < names.size(); ++i)
    {
        const MaterialFunctionAsset* fn = cm.getMaterialFunction(ids[i]);
        REQUIRE(fn);
        MaterialGraph g;
        REQUIRE(HE::materialGraphFromJson(fn->nodeGraphJson, g));
        fns.emplace(names[i], std::move(g));
    }
    const HE::MatFunctionLoader loader = [&](const std::string& path) -> const MaterialGraph*
    {
        const auto it = fns.find(path);
        return it == fns.end() ? nullptr : &it->second;
    };
    for (const std::string& name : names)
    {
        CAPTURE(name);
        G m;
        const int call = m.add(MatNodeType::FunctionCall);
        m.g.findNode(call)->s = name;
        m.link(call, 0, m.out, HE::kMatOutputBaseColorPin);
        HE::MatCpuProgram p;
        std::string err;
        CHECK_MESSAGE(p.compile(m.g, loader, nullptr, &err), err);
        if (name == "FrostedGlass.hasset") CHECK(p.usesBackdrop());
        if (name == "Sheen.hasset" || name == "Pulse.hasset") CHECK(p.usesTime());
    }
}
#endif

// The software renderer end to end: a material asset (graph → generated param
// block, as the editor saves it) on a quad, drawn through RasterizeUI. A
// parameter set later — what a script's setMaterialParam does — changes the
// picture while every quad stays the same, so the renderer must say so once
// (a frame painted whole), draw the new value, and then stop saying it.
TEST_CASE("CPU material: a changed parameter repaints, once")
{
    ContentManager cm;
    G m(HE::MatBlendMode::Opaque);
    const int col = m.add(MatNodeType::ParamColor, 1.0f, 0.0f, 0.0f);
    m.g.findNode(col)->s = "Tint";
    m.link(col, 0, m.out, HE::kMatOutputBaseColorPin);
    MaterialAsset ma;
    ma.name = "ParamWitness"; ma.path = "ParamWitness.hasset";
    ma.nodeGraphJson = HE::materialGraphToJson(m.g);
    const HE::UUID id = cm.registerMaterial(std::move(ma));
    REQUIRE(id != HE::UUID{});
    cm.regenerateMaterialFromGraph(id);
    REQUIRE(cm.getMaterial(id)->graphParamNames.size() == 1);

    SoftwareRenderer sw;
    sw.Initialize(nullptr);
    sw.SetContentManager(&cm);
    UIRenderObject q;
    q.position = { 0, 0 }; q.size = { 8, 8 }; q.materialAssetId = id;
    std::vector<uint8_t> px;
    bool animated = false;
    REQUIRE(sw.RasterizeUI({ q }, 8, 8, glm::vec4(0, 0, 0, 1), px, &animated));
    CHECK(animated);                 // first sight: compiled, a new picture
    CHECK(px[0] == 255);
    REQUIRE(sw.RasterizeUI({ q }, 8, 8, glm::vec4(0, 0, 0, 1), px, &animated));
    CHECK_FALSE(animated);           // nothing changed

    cm.getMaterialMutable(id)->shaderParamData[0] = 0.0f;   // Tint → blue
    cm.getMaterialMutable(id)->shaderParamData[2] = 1.0f;
    REQUIRE(sw.RasterizeUI({ q }, 8, 8, glm::vec4(0, 0, 0, 1), px, &animated));
    CHECK(animated);
    CHECK(px[0] == 0);
    CHECK(px[2] == 255);
    REQUIRE(sw.RasterizeUI({ q }, 8, 8, glm::vec4(0, 0, 0, 1), px, &animated));
    CHECK_FALSE(animated);
}

// A UI material reads a texture the way an Image shows it: the element's v
// runs top-down, the asset's rows bottom-up, so the read flips v — on the GPU
// (generateFragment) and here alike. A Surface material keeps mesh UVs.
TEST_CASE("CPU material: a UI-domain texture read is upright, a Surface one is not flipped")
{
    auto sampledV = [](HE::MatDomain domain)
    {
        G m;
        m.g.findNode(m.out)->p[3] = static_cast<float>(domain);
        m.g.findNode(m.out)->p[0] = 0.0f;   // unlit: the CPU runs no light
        const int tex = m.add(MatNodeType::TextureSample);
        m.g.findNode(tex)->s = "T.hasset";
        m.link(m.add(MatNodeType::ElementUV), 0, tex, 0);
        m.link(tex, 0, m.out, HE::kMatOutputBaseColorPin);
        HE::MatCpuProgram p;
        REQUIRE(p.compile(m.g));
        HE::MatCpuHooks h;
        float seen = -1.0f;
        h.user = &seen;
        h.sample = [](void* u, int, glm::vec2 uv) { *static_cast<float*>(u) = uv.y; return glm::vec4(1.0f); };
        bool discard = false;
        p.eval(HE::MatCpuElement{}, { 0.5f, 0.2f }, glm::vec3(1.0f), 0.0f, h, discard);
        return seen;
    };
    CHECK(approx(sampledV(HE::MatDomain::UserInterface), 0.8f));
    CHECK(approx(sampledV(HE::MatDomain::Surface), 0.2f));

    // …and the generated GLSL says the same.
    G m;
    const int tex = m.add(MatNodeType::TextureSample);
    m.g.findNode(tex)->s = "T.hasset";
    m.link(tex, 0, m.out, HE::kMatOutputBaseColorPin);
    CHECK(HE::generateFragment(m.g).glsl.find("1.0 - (") != std::string::npos);
}

// A widget whose element carries a material reading Time keeps an event-driven
// app drawing, as an indeterminate progress bar does: the picture changes with
// the clock and nothing else would ask for the frame.
TEST_CASE("CPU material: a Time material keeps the widget manager animating")
{
    ContentManager cm;
    auto materialPath = [&](bool time, const char* path)
    {
        G m(HE::MatBlendMode::Opaque);
        const int c3 = m.add(MatNodeType::Combine3);
        if (time) m.link(m.add(MatNodeType::Time), 0, c3, 0);
        m.link(c3, 0, m.out, HE::kMatOutputBaseColorPin);
        MaterialAsset ma;
        ma.name = path; ma.path = path;
        ma.nodeGraphJson = HE::materialGraphToJson(m.g);
        const HE::UUID id = cm.registerMaterial(std::move(ma));
        cm.regenerateMaterialFromGraph(id);
        return std::string(path);
    };
    auto animates = [&](const std::string& mat)
    {
        HE::UIWidgetTree t;
        HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::Panel));
        e.material = mat;
        UIWidgetAsset wa;
        wa.name = "W" + mat; wa.path = "W" + mat;
        wa.treeJson = HE::uiWidgetTreeToJson(t);
        REQUIRE(cm.registerWidget(std::move(wa)) != HE::UUID{});
        WidgetManager wm;
        const int id = wm.createWidget(cm, "W" + mat);
        REQUIRE(id != 0);
        wm.showWidget(id);
        wm.tick(0.016f);
        return wm.isAnimating();
    };
    CHECK(animates(materialPath(true, "Clock.hasset")));
    CHECK_FALSE(animates(materialPath(false, "Still.hasset")));
}

// ── The ready-made UI materials (Thema 342, UIEffectMaterials.h) ─────────────
// Their three rules, checked: each compiles for the GPU in the UI domain with
// exactly the knobs it promises and no texture, and each runs on the CPU.
TEST_CASE("UI effect materials: every one compiles for the GPU and for the software renderer")
{
    for (int i = 0; i < static_cast<int>(HE::UIEffectMaterial::COUNT); ++i)
    {
        const auto kind = static_cast<HE::UIEffectMaterial>(i);
        CAPTURE(std::string(HE::uiEffectMaterialName(kind)));
        const MaterialGraph g = HE::buildUIEffectMaterial(kind);

        const HE::MatShaderGen gen = HE::generateFragment(g);
        CHECK_FALSE(gen.glsl.empty());
        CHECK(gen.domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
        CHECK(gen.textures.empty());
        std::vector<std::string> got;
        for (const HE::MatParamSlot& s : gen.params) got.push_back(s.name);
        std::vector<std::string> want = HE::uiEffectMaterialParams(kind);
        std::sort(got.begin(), got.end());
        std::sort(want.begin(), want.end());
        CHECK(got == want);

        HE::MatCpuProgram p;
        std::string err;
        CHECK_MESSAGE(p.compile(g, {}, nullptr, &err), err);
    }
    CHECK(HE::uiEffectMaterialPath(HE::UIEffectMaterial::Glow) == "Engine/Materials/UI_Glow.hasset");
}

// The generated material is only the LIGHT, drawn on a quad over the element
// (it used to replace the element's surface, which cost the element its
// texture, border, gradient, corners and alpha): alpha 0 wherever no state
// asks for light, the light's own colour where one does.
TEST_CASE("UI radial fill material: a pie clockwise from the start, amount and alpha off the quad")
{
    const MaterialGraph g = HE::buildUIRadialFillMaterial();
    const HE::MatShaderGen gen = HE::generateFragment(g);
    CHECK_FALSE(gen.glsl.empty());
    CHECK(gen.params.empty());          // nothing shared between two bars
    HE::MatCpuProgram p;
    std::string err;
    REQUIRE_MESSAGE(p.compile(g, {}, nullptr, &err), err);

    const glm::vec3 fill(0.2f, 0.9f, 0.5f);
    // The four directions, 30 px out from the middle of a 100 px square.
    const glm::vec2 right(0.8f, 0.5f), left(0.2f, 0.5f);
    // Slightly off the axes, so no sample sits on a line's antialiased pixel.
    const glm::vec2 upRight(0.7f, 0.3f), downRight(0.7f, 0.7f), downLeft(0.3f, 0.7f), upLeft(0.3f, 0.3f);
    const auto at = [&](float amount, float startTurns, glm::vec2 uv, float alpha = 1.0f)
    {
        HE::MatCpuElement e; e.size = { 100.0f, 100.0f };
        e.state = { amount, startTurns, alpha, 0.0f };
        return run(p, uv, e, fill);
    };

    // A quarter from the top: only the upper right.
    CHECK(approx(at(0.25f, 0.0f, upRight).a, 1.0f));
    CHECK(approx(at(0.25f, 0.0f, downRight).a, 0.0f));
    CHECK(approx(at(0.25f, 0.0f, downLeft).a, 0.0f));
    CHECK(approx(at(0.25f, 0.0f, upLeft).a, 0.0f));
    // Half: the right side.
    CHECK(approx(at(0.5f, 0.0f, right).a, 1.0f));
    CHECK(approx(at(0.5f, 0.0f, left).a, 0.0f));
    // Three quarters: everything but the upper left (the union past half a turn).
    CHECK(approx(at(0.75f, 0.0f, upRight).a, 1.0f));
    CHECK(approx(at(0.75f, 0.0f, downRight).a, 1.0f));
    CHECK(approx(at(0.75f, 0.0f, downLeft).a, 1.0f));
    CHECK(approx(at(0.75f, 0.0f, upLeft).a, 0.0f));
    // Started a quarter turn on (from the right): a quarter is the lower right.
    CHECK(approx(at(0.25f, 0.25f, downRight).a, 1.0f));
    CHECK(approx(at(0.25f, 0.25f, upRight).a, 0.0f));
    // The colour is the quad's, the alpha is what the quad says.
    const glm::vec4 c = at(0.5f, 0.0f, right, 0.4f);
    CHECK(approx(c.g, 0.9f));
    CHECK(approx(c.a, 0.4f));
    // Outside the rounded outline there is nothing: a circle's corner.
    HE::MatCpuElement round; round.size = { 100.0f, 100.0f }; round.radius = glm::vec4(50.0f);
    round.state = { 0.75f, 0.0f, 1.0f, 0.0f };
    CHECK(approx(run(p, { 0.95f, 0.05f }, round, fill).a, 0.0f));
}

TEST_CASE("UI state effect material: light only, glow and sheen each answer to their own state")
{
    HE::UIStateEffect fx[static_cast<int>(HE::UIEffectState::COUNT)];
    CHECK(HE::uiStateEffectMaterialPath(fx).empty());            // nothing set, no material
    // Desaturate is done on the quad colours and needs no shader.
    fx[(int)HE::UIEffectState::Disabled].desaturate = 1.0f;
    CHECK(HE::uiStateEffectMaterialPath(fx).empty());
    fx[(int)HE::UIEffectState::Hovered].glow        = { 0.0f, 0.0f, 1.0f, 1.0f };
    fx[(int)HE::UIEffectState::Focused].sheen       = 0.5f;
    const std::string path = HE::uiStateEffectMaterialPath(fx);
    CHECK_FALSE(path.empty());

    const MaterialGraph g = HE::buildUIStateEffectMaterial(fx);
    const HE::MatShaderGen gen = HE::generateFragment(g);
    CHECK_FALSE(gen.glsl.empty());
    CHECK(gen.domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
    CHECK(gen.textures.empty());
    // The numbers are parameters, only what is ON shapes the shader: other
    // numbers on the same settings give the same source (one pipeline), and
    // the element's values are the defaults, so the graph alone shows them.
    CHECK(gen.params.size() == 3);                               // glow colour + strength, sheen
    {
        HE::UIStateEffect same[static_cast<int>(HE::UIEffectState::COUNT)];
        same[(int)HE::UIEffectState::Hovered].glow  = { 1.0f, 0.5f, 0.0f, 0.3f };
        same[(int)HE::UIEffectState::Focused].sheen = 0.9f;
        CHECK(HE::generateFragment(HE::buildUIStateEffectMaterial(same)).glsl == gen.glsl);
        int used = 0;
        for (const auto& k : HE::uiStateEffectMaterialParams(same)) used += k.used ? 1 : 0;
        CHECK(used == 3);
    }
    HE::MatCpuProgram p;
    std::string err;
    REQUIRE_MESSAGE(p.compile(g, {}, nullptr, &err), err);

    const glm::vec3 base(0.2f, 0.3f, 0.4f);                      // the quad's colour: must not show
    HE::MatCpuElement rest; rest.size = { 100.0f, 40.0f };
    const glm::vec2 edge(0.5f, 0.05f), middle(0.5f, 0.5f);       // 2 px and 20 px in

    // At rest nothing is drawn, anywhere and at any time.
    CHECK(approx(run(p, edge, rest, base, 1.0f).a, 0.0f));
    CHECK(approx(run(p, { 0.5f, 0.5f }, rest, base, 1.0f).a, 0.0f));

    HE::MatCpuElement hover = rest; hover.state.x = 1.0f;
    const glm::vec4 lit = run(p, edge, hover, base);
    CHECK(lit.a > 0.5f);                                         // light at the edge…
    CHECK(lit.b > 0.95f);                                        // …blue…
    CHECK(lit.r < 0.05f);                                        // …and only blue, not the quad's colour
    CHECK(approx(run(p, middle, hover, base).a, 0.0f));          // 12 px wide, the middle is past it
    // Half hovered is half the light: the Transition blend reaches the shader.
    HE::MatCpuElement half = rest; half.state.x = 0.5f;
    CHECK(approx(run(p, edge, half, base).a, lit.a * 0.5f));

    // Focused: the bar is at 0.7 at t = 1 s (the ready-made Sheen's timing);
    // u + 0.4 v = 0.7 in the middle row is u = 0.5.
    HE::MatCpuElement focus = rest; focus.state.z = 1.0f;
    const glm::vec4 band = run(p, middle, focus, base, 1.0f);
    CHECK(approx(band.a, 0.5f));
    CHECK(band.r > 0.95f);                                       // white
    CHECK(approx(run(p, { 0.1f, 0.5f }, focus, base, 1.0f).a, 0.0f));

    // Other values, another material; the same values, the same one.
    HE::UIStateEffect other[static_cast<int>(HE::UIEffectState::COUNT)];
    other[(int)HE::UIEffectState::Hovered].glow = { 0.0f, 0.0f, 1.0f, 0.5f };
    CHECK(HE::uiStateEffectMaterialPath(other) != path);
    CHECK(HE::uiStateEffectMaterialPath(fx) == path);
}

TEST_CASE("UI effect materials: each does what its name says, on the element's own colour")
{
    const glm::vec3 base(0.2f, 0.3f, 0.4f);
    const auto compiled = [](HE::UIEffectMaterial kind) {
        HE::MatCpuProgram p;
        std::string err;
        REQUIRE_MESSAGE(p.compile(HE::buildUIEffectMaterial(kind), {}, nullptr, &err), err);
        return p;
    };

    SUBCASE("Sheen: a band where the bar is, the plain colour everywhere else")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Sheen);
        // Speed 0.5, so at t = 1 s the cycle is half way: the bar sits at 0.7.
        const glm::vec4 on  = run(p, { 0.7f, 0.0f }, {}, base, 1.0f);
        const glm::vec4 off = run(p, { 0.1f, 0.0f }, {}, base, 1.0f);
        CHECK(approx(on.r, base.r + 0.4f));          // Strength, in full
        CHECK(approx(off.r, base.r));
        CHECK(approx(off.b, base.b));
        // …and at the start of a cycle the bar is off the element entirely.
        CHECK(approx(run(p, { 0.0f, 0.0f }, {}, base, 0.0f).r, base.r));
    }
    SUBCASE("Pulse: between Min and the full colour, one breath per second")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Pulse);
        CHECK(run(p, { 0.5f, 0.5f }, {}, base, 0.25f).g == doctest::Approx(base.g).epsilon(0.001));
        CHECK(run(p, { 0.5f, 0.5f }, {}, base, 0.75f).g == doctest::Approx(base.g * 0.6f).epsilon(0.001));
        CHECK(run(p, { 0.5f, 0.5f }, {}, base, 0.0f).g  == doctest::Approx(base.g * 0.8f).epsilon(0.001));
    }
    SUBCASE("Glow: along the edge, faint at rest and stronger under the pointer")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Glow);
        HE::MatCpuElement rest;  rest.size = { 100.0f, 40.0f };
        HE::MatCpuElement hover = rest; hover.state.x = 1.0f;
        const glm::vec2 edge(0.5f, 0.05f), middle(0.5f, 0.5f);   // 2 px and 20 px in
        CHECK(run(p, edge, rest, base).b  > base.b + 0.01f);
        CHECK(run(p, edge, hover, base).b > run(p, edge, rest, base).b + 0.1f);
        // Width is 12 px: the middle of a 40 px element is past it, hovered or not.
        CHECK(approx(run(p, middle, hover, base).b, base.b));
        CHECK(approx(run(p, middle, hover, base).r, base.r));
    }
    SUBCASE("Dissolve: Amount 0 keeps everything, 1 keeps nothing, in between a share")
    {
        HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Dissolve);
        // A real size: every sample is pixels inside the outline the material cuts to.
        HE::MatCpuElement big; big.size = { 200.0f, 200.0f };
        const auto kept = [&](float amount) {
            p.bindParams({ "Amount" }, { amount, 0, 0, 0 });
            int n = 0;
            for (int y = 0; y < 20; ++y)
                for (int x = 0; x < 20; ++x)
                    if (run(p, { (x + 0.5f) / 20.0f, (y + 0.5f) / 20.0f }, big, base).a > 0.5f) ++n;
            return n;
        };
        CHECK(kept(0.0f) == 400);
        CHECK(kept(1.0f) == 0);
        const int some = kept(0.3f);
        CHECK(some > 200);
        CHECK(some < 360);
        // The colour is the element's, untouched: only the alpha is the effect.
        CHECK(approx(run(p, { 0.5f, 0.5f }, {}, base).r, base.r));
    }
    SUBCASE("Glass: reads what is behind the element")
    {
        CHECK(compiled(HE::UIEffectMaterial::Glass).usesBackdrop());
    }
    SUBCASE("Stripes: a stripe every 2 x Size pixels along the diagonal, and it runs")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Stripes);
        HE::MatCpuElement el; el.size = { 100.0f, 20.0f };
        CHECK(approx(run(p, { 0.16f, 0.0f }, el, base, 0.0f).r, base.r + 0.25f));   // 16 px along: mid stripe
        CHECK(approx(run(p, { 0.0f, 0.0f }, el, base, 0.0f).r, base.r));            // between two
        // Speed 40 px/s: after 0.4 s the stripe that was 16 px away is here.
        CHECK(approx(run(p, { 0.0f, 0.0f }, el, base, 0.4f).r, base.r + 0.25f));
    }
    SUBCASE("Scanlines: dark on the line, the plain colour between two")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Scanlines);
        HE::MatCpuElement el; el.size = { 100.0f, 40.0f };
        CHECK(approx(run(p, { 0.5f, 0.0f }, el, base, 0.0f).g, base.g * 0.7f));
        // 2 px on, Spacing 4. Loose: the divisor's zero guard moves it a hair.
        CHECK(run(p, { 0.5f, 0.05f }, el, base, 0.0f).g == doctest::Approx(base.g).epsilon(0.001));
    }
    SUBCASE("Ripple: rings round the middle, round on an element that is not square")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Ripple);
        HE::MatCpuElement el; el.size = { 200.0f, 100.0f };
        CHECK(approx(run(p, { 0.5f, 0.5f }, el, base, 0.0f).r, base.r));            // the middle: between rings
        CHECK(run(p, { 0.6f, 0.5f }, el, base, 0.0f).r == doctest::Approx(base.r + 0.3f).epsilon(0.001));   // 20 px right: a crest
        CHECK(run(p, { 0.5f, 0.7f }, el, base, 0.0f).r == doctest::Approx(base.r + 0.3f).epsilon(0.001));   // 20 px down: the same crest
    }
    SUBCASE("Spinner: an arc on the largest ring that fits, going round, nothing in the middle")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Spinner);
        HE::MatCpuElement el; el.size = { 200.0f, 100.0f };
        // The ring is 48 px out (half the height less half of Thickness 4).
        const glm::vec2 right(0.74f, 0.5f), left(0.26f, 0.5f), bottom(0.5f, 0.98f), middle(0.5f, 0.5f);
        CHECK(run(p, right, el, base, 0.0f).a == doctest::Approx(1.0f).epsilon(0.001));   // the head starts on the right
        CHECK(approx(run(p, left,  el, base, 0.0f).a, 0.0f));
        CHECK(run(p, middle, el, base, 0.0f).a == 0.0f);          // and not a NaN
        CHECK(run(p, bottom, el, base, 0.25f).a == doctest::Approx(1.0f).epsilon(0.001));   // a quarter turn on (y runs down)
        CHECK(run(p, right, el, base, 0.25f).a < 0.2f);
    }
    SUBCASE("Wipe: Amount 0 shows nothing, 1 everything, in between the left part")
    {
        HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::Wipe);
        HE::MatCpuElement el; el.size = { 100.0f, 40.0f };
        const glm::vec2 leftEdge(0.01f, 0.5f), leftPart(0.2f, 0.5f), rightPart(0.8f, 0.5f), rightEdge(0.99f, 0.5f);
        CHECK(approx(run(p, leftPart,  el, base).a, 1.0f));       // Amount 0.5
        CHECK(approx(run(p, rightPart, el, base).a, 0.0f));
        p.bindParams({ "Amount" }, { 0.0f, 0, 0, 0 });
        CHECK(approx(run(p, leftEdge, el, base).a, 0.0f));
        p.bindParams({ "Amount" }, { 1.0f, 0, 0, 0 });
        CHECK(approx(run(p, rightEdge, el, base).a, 1.0f));
    }
    SUBCASE("Inner shadow: darker at the edge, the plain colour in the middle")
    {
        const HE::MatCpuProgram p = compiled(HE::UIEffectMaterial::InnerShadow);
        HE::MatCpuElement el; el.size = { 100.0f, 40.0f };
        // 2 px in with Width 10: four fifths of Strength 0.5.
        CHECK(run(p, { 0.5f, 0.05f }, el, base).g == doctest::Approx(base.g * 0.6f).epsilon(0.01));
        CHECK(approx(run(p, { 0.5f, 0.5f }, el, base).g, base.g));
    }
}
