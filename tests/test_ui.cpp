#include "doctest.h"
#include "TestFsUtil.h"
#include "ImGuiSoftwareRaster.h"          // writeBmp
#include <Backends/Software/SoftwareRaster.h>
#include <Engine/Engine.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/EngineApiCpp.h>    // CallerScope
#include <HorizonScene/SceneSystems.h>
#include <HorizonScene/UISystem.h>
#include <HorizonScene/UIInputSystem.h>
#include <Renderer/UIFont.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/EntityActive.h>
#include <HorizonScene/Components/UICanvasComponent.h>
#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UITextComponent.h>
#include <HorizonScene/Components/UIImageComponent.h>
#include <HorizonScene/Components/UIButtonComponent.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <UIWidget/UIWidgetTree.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

// ── Component default values ─────────────────────────────────────────────────

TEST_CASE("UICanvasComponent defaults")
{
    UICanvasComponent c;
    CHECK(c.width  == doctest::Approx(1920.0f));
    CHECK(c.height == doctest::Approx(1080.0f));
    CHECK(c.renderMode == UIRenderMode::ScreenSpace);
    CHECK(c.active);
}

TEST_CASE("UIElementComponent defaults")
{
    UIElementComponent e;
    CHECK(e.position.x == doctest::Approx(0.0f));
    CHECK(e.position.y == doctest::Approx(0.0f));
    CHECK(e.size.x     == doctest::Approx(100.0f));
    CHECK(e.size.y     == doctest::Approx(30.0f));
    CHECK(e.pivot.x    == doctest::Approx(0.5f));
    CHECK(e.pivot.y    == doctest::Approx(0.5f));
    CHECK(e.rotation   == doctest::Approx(0.0f));
    CHECK(e.anchor     == UIAnchor::TopLeft);
    CHECK(e.layer      == 0);
    CHECK(e.active);
}

TEST_CASE("UITextComponent defaults")
{
    UITextComponent t;
    CHECK(t.text     == "Text");
    CHECK(t.fontSize == doctest::Approx(14.0f));
    CHECK(t.color.r  == doctest::Approx(1.0f));
    CHECK(t.color.a  == doctest::Approx(1.0f));
    CHECK(t.font.empty());
    CHECK(t.fontAtlasKey == 0u);
    CHECK(t.resolvedFont.empty());
}

TEST_CASE("UIButtonComponent defaults")
{
    UIButtonComponent b;
    CHECK(b.state          == UIButtonState::Normal);
    CHECK(b.normalColor.r  == doctest::Approx(0.20f));
    CHECK(b.hoveredColor.r == doctest::Approx(0.30f));
    CHECK(b.pressedColor.r == doctest::Approx(0.10f));
    CHECK(b.onClickFunction.empty());
}

// ── UISystem::buildFontAtlas ─────────────────────────────────────────────────

TEST_CASE("UISystem::buildFontAtlas produces a non-empty bitmap")
{
    constexpr int W = 256, H = 256;
    std::vector<uint8_t> pixels;
    bool ok = UISystem::buildFontAtlas(W, H, 13.0f, pixels);
    REQUIRE(ok);
    CHECK(pixels.size() == static_cast<size_t>(W * H));
    // At least one non-zero alpha byte (font glyphs present).
    bool hasGlyph = false;
    for (uint8_t px : pixels) if (px > 0) { hasGlyph = true; break; }
    CHECK(hasGlyph);
}

TEST_CASE("UISystem::buildFontAtlas returns false for a zero-sized atlas")
{
    std::vector<uint8_t> pixels;
    bool ok = UISystem::buildFontAtlas(0, 0, 13.0f, pixels);
    CHECK(!ok);
}

// The shared runtime UI font (Roboto) must bake into its atlas and emit one
// glyph quad per visible character — guards the atlas size vs. bake resolution.
TEST_CASE("sharedUIFont bakes Roboto and emits glyph quads")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok); // the font fit the atlas at kBakePx
    CHECK(f.pixels.size() ==
          static_cast<size_t>(HE::BakedUIFont::kWidth) * HE::BakedUIFont::kHeight);

    std::vector<UIRenderObject> out;
    HE::emitUITextGlyphs("Hi", { 0.0f, 0.0f }, { 100.0f, 20.0f }, 16.0f,
                         { 1, 1, 1, 1 }, 0, /*centerH=*/false, out);
    CHECK(out.size() == 2);                 // one quad per visible glyph
    for (const auto& ro : out) CHECK(ro.type == 2); // glyph quads (atlas-sampled)
}

// ── UISystem::extract ────────────────────────────────────────────────────────

TEST_CASE("UISystem::extract produces no objects from empty world")
{
    HorizonWorld world;
    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.empty());
}

TEST_CASE("UISystem::extract skips inactive canvas")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    UICanvasComponent cv;
    cv.active = false;
    reg.emplace<UICanvasComponent>(ce, cv);

    auto ee = world.createEntity("elem");
    UIElementComponent el;
    reg.emplace<UIElementComponent>(ee, el);
    reg.emplace<UITextComponent>(ee);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.empty());
}

TEST_CASE("UISystem::extract skips inactive element")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);

    auto ee = world.createEntity("elem");
    UIElementComponent el;
    el.active = false;
    reg.emplace<UIElementComponent>(ee, el);
    reg.emplace<UITextComponent>(ee);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.empty());
}

TEST_CASE("UISystem::extract skips what the Details panel's Active switch turned off")
{
    // The entity-level switch, beside the canvas' and the element's own
    // flags: a canvas switched off draws nothing under it, an element
    // switched off draws nowhere, and both are inherited from a parent.
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);
    auto ee = world.createEntity("elem");
    reg.emplace<UIElementComponent>(ee);
    reg.emplace<UITextComponent>(ee);
    world.reparentEntity(ee, ce);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    REQUIRE_FALSE(out.empty());

    SUBCASE("element off") { HE::setEntityActive(reg, ee, false); }
    SUBCASE("canvas off")  { HE::setEntityActive(reg, ce, false); }
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.empty());

    // Back on: drawn again — the switch left nothing behind.
    HE::setEntityActive(reg, ee, true);
    HE::setEntityActive(reg, ce, true);
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK_FALSE(out.empty());
}

TEST_CASE("UISystem::extract text element at TopLeft anchor, zero offset")
{
    HorizonWorld world;
    auto& reg = world.registry();

    // Canvas: 1920×1080
    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);

    // Element at TopLeft (0,0), size 200×50, pivot (0,0)
    auto ee = world.createEntity("label");
    UIElementComponent el;
    el.position = {0.0f, 0.0f};
    el.size     = {200.0f, 50.0f};
    el.pivot    = {0.0f, 0.0f};
    el.anchor   = UIAnchor::TopLeft;
    reg.emplace<UIElementComponent>(ee, el);

    UITextComponent txt;
    txt.text = "Hello";
    reg.emplace<UITextComponent>(ee, txt);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    // Text is emitted as one font-atlas glyph quad per character (type 2).
    REQUIRE(out.size() == 5); // "Hello"
    for (const auto& ro : out)
    {
        CHECK(ro.type == 2);
        CHECK(ro.uvMax.x > ro.uvMin.x);
        // Every glyph lies inside the element's rect (200×50 at origin),
        // with a little slack for glyph overhang.
        CHECK(ro.position.x >= -1.0f);
        CHECK(ro.position.x < 200.0f);
    }
}

TEST_CASE("UISystem::extract resolves UITextComponent::font to a baked atlas key")
{
    // A real TTF, not synthetic bytes: UIFontCache::keyFor bakes it with
    // stb_truetype, which fails (and returns key 0) on anything that does not
    // parse as a font. Reused across many *_ui.cpp tests for the editor's own
    // font — on disk, so it is available without an HE_ENABLE_ASSIMP-style gate.
    const std::string ttfPath = std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf";
    std::ifstream ttfFile(ttfPath, std::ios::binary);
    REQUIRE(ttfFile.is_open());
    const std::vector<uint8_t> ttf((std::istreambuf_iterator<char>(ttfFile)),
                                    std::istreambuf_iterator<char>());
    REQUIRE_FALSE(ttf.empty());

    const auto dir = std::filesystem::temp_directory_path() / "he_ui_text_font_test";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cm(dir.string());

    // Saved like any other project asset — loadAsset below reads it back from
    // disk through the real import/load path, not a hand-built registration.
    FontAsset font;
    font.type = HE::AssetType::Font;
    font.name = "label_font";
    font.path = "label_font.hasset";
    font.size = 32;
    font.fontData = ttf;
    REQUIRE(cm.saveAsset(font));

    HorizonWorld world;
    auto& reg = world.registry();
    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);
    auto ee = world.createEntity("label");
    reg.emplace<UIElementComponent>(ee);

    UITextComponent txt;
    txt.text = "Hi";
    txt.font  = font.path;
    reg.emplace<UITextComponent>(ee, txt);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);

    REQUIRE(out.size() == 2); // "Hi"
    for (const auto& ro : out)
        CHECK(ro.fontAtlasKey != 0u);

    // The component's own transient key was written, not just the render
    // objects' — the same place a widget element's fontAtlasKey lives.
    const auto* stored = reg.try_get<UITextComponent>(ee);
    REQUIRE(stored != nullptr);
    CHECK(stored->fontAtlasKey != 0u);
    CHECK(HE::UIFontCache::find(stored->fontAtlasKey) != nullptr);

    // Without a ContentManager (no resolver passed) the font path is left
    // unresolved and the entity falls back to the shared default, same as
    // before this component had a font field at all.
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    REQUIRE(out.size() == 2);
    for (const auto& ro : out)
        CHECK(ro.fontAtlasKey == 0u);

    // That one no-ContentManager call must not be permanent: the font was
    // already resolved, so a stale resolvedFont would make the next call with
    // a ContentManager skip re-resolution and leave the key at 0 forever.
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);
    REQUIRE(out.size() == 2);
    CHECK(stored->fontAtlasKey != 0u);
    for (const auto& ro : out)
        CHECK(ro.fontAtlasKey != 0u);
}

TEST_CASE("UISystem::extract does not retry a font that failed to resolve")
{
    const auto dir = std::filesystem::temp_directory_path() / "he_ui_text_font_retry_test";
    he_test::removeAllQuiet(dir);
    std::filesystem::create_directories(dir);
    ContentManager cm(dir.string());

    HorizonWorld world;
    auto& reg = world.registry();
    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);
    auto ee = world.createEntity("label");
    reg.emplace<UIElementComponent>(ee);

    UITextComponent txt;
    txt.text = "Hi";
    txt.font = "missing_font.hasset"; // never saved: loadAsset fails every time it is tried
    reg.emplace<UITextComponent>(ee, txt);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);
    auto* stored = reg.try_get<UITextComponent>(ee);
    REQUIRE(stored != nullptr);
    CHECK(stored->fontAtlasKey == 0u);
    // The failed resolution was recorded, not just the key: this is what makes
    // the next extract() skip loadAsset instead of probing the (still missing)
    // path again.
    CHECK(stored->resolvedFont == "missing_font.hasset");

    // The asset exists now, where it did not a moment ago. A system that
    // re-resolves every call would pick it up on the very next extract(); one
    // that caches by path (as extract() now does) keeps the cached failure
    // until `font` itself changes — proven below by the key staying 0 even
    // though loadAsset would succeed if it were retried.
    const std::string ttfPath = std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf";
    std::ifstream ttfFile(ttfPath, std::ios::binary);
    REQUIRE(ttfFile.is_open());
    const std::vector<uint8_t> ttf((std::istreambuf_iterator<char>(ttfFile)),
                                    std::istreambuf_iterator<char>());
    REQUIRE_FALSE(ttf.empty());
    FontAsset font;
    font.type = HE::AssetType::Font;
    font.name = "late_font";
    font.path = "missing_font.hasset";
    font.size = 32;
    font.fontData = ttf;
    REQUIRE(cm.saveAsset(font));

    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);
    CHECK(stored->fontAtlasKey == 0u); // still the cached failure, not retried
    for (const auto& ro : out)
        CHECK(ro.fontAtlasKey == 0u);

    // Changing `font` is the real trigger for re-resolution (mirrors
    // WidgetManager::refreshElementAssets being called when its "Font"
    // property changes). First to empty (a trivial, always-successful
    // resolve)...
    stored->font.clear();
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);
    CHECK(stored->fontAtlasKey == 0u);
    CHECK(stored->resolvedFont.empty());

    // ...then back to the path that now resolves, proving the cache is a
    // "same value as last time" check and not a permanent lockout.
    stored->font = "missing_font.hasset";
    out.clear();
    UISystem::extract(world, 1920.0f, 1080.0f, out, &cm);
    CHECK(stored->fontAtlasKey != 0u);
    for (const auto& ro : out)
        CHECK(ro.fontAtlasKey != 0u);
}

TEST_CASE("UISystem::extract MiddleCenter anchor centers element")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);  // 1920×1080

    // Element at MiddleCenter, size 100×30, pivot (0.5, 0.5), zero offset
    auto ee = world.createEntity("btn");
    UIElementComponent el;
    el.position = {0.0f, 0.0f};
    el.size     = {100.0f, 30.0f};
    el.pivot    = {0.5f, 0.5f};
    el.anchor   = UIAnchor::MiddleCenter;
    reg.emplace<UIElementComponent>(ee, el);
    reg.emplace<UIImageComponent>(ee);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    REQUIRE(!out.empty());
    // anchorScreen = (960, 540). pivotOffset = (0.5*100, 0.5*30) = (50, 15).
    // screenPos = (960 - 50, 540 - 15) = (910, 525).
    CHECK(out[0].position.x == doctest::Approx(910.0f));
    CHECK(out[0].position.y == doctest::Approx(525.0f));
}

TEST_CASE("UISystem::extract layer sorting")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);

    for (int layer : {2, 0, 1})
    {
        auto ee = world.createEntity("e");
        UIElementComponent el;
        el.pivot  = {0.0f, 0.0f};
        el.layer  = layer;
        el.active = true;
        reg.emplace<UIElementComponent>(ee, el);
        reg.emplace<UIImageComponent>(ee);
    }

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    REQUIRE(out.size() == 3);
    CHECK(out[0].layer <= out[1].layer);
    CHECK(out[1].layer <= out[2].layer);
}

TEST_CASE("UISystem::extract button uses hovered color when hovered")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);

    auto ee = world.createEntity("btn");
    UIElementComponent el;
    el.pivot  = {0.0f, 0.0f};
    el.active = true;
    reg.emplace<UIElementComponent>(ee, el);

    UIButtonComponent btn;
    btn.state        = UIButtonState::Hovered;
    btn.hoveredColor = {0.9f, 0.8f, 0.7f, 1.0f};
    reg.emplace<UIButtonComponent>(ee, btn);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    REQUIRE(!out.empty());
    CHECK(out[0].color.r == doctest::Approx(0.9f));
    CHECK(out[0].color.g == doctest::Approx(0.8f));
}

// extract() used to iterate EVERY UIElementComponent for EVERY active canvas,
// so a second canvas doubled the whole UI — each element once more, laid out
// with the other canvas' scale. Elements now belong to the canvas they hang
// under in the hierarchy.
TEST_CASE("UISystem::extract emits an element only for its own canvas")
{
    HorizonWorld world;
    auto& reg = world.registry();

    // Canvas A is 1920×1080 (scale 1 at a 1920×1080 viewport), canvas B is
    // 960×540 (scale 2) — so the two canvases produce distinguishable rects.
    auto ca = world.createEntity("canvasA");
    reg.emplace<UICanvasComponent>(ca);
    auto cb = world.createEntity("canvasB");
    UICanvasComponent cvB;
    cvB.width  = 960.0f;
    cvB.height = 540.0f;
    reg.emplace<UICanvasComponent>(cb, cvB);

    auto makeElement = [&](const char* name, Entity canvas, glm::vec4 tint)
    {
        auto e = world.createEntity(name);
        UIElementComponent el;
        el.position = {100.0f, 0.0f};
        el.size     = {100.0f, 30.0f};
        el.pivot    = {0.0f, 0.0f};
        el.anchor   = UIAnchor::TopLeft;
        reg.emplace<UIElementComponent>(e, el);
        UIImageComponent img;
        img.tint = tint;
        reg.emplace<UIImageComponent>(e, img);
        CHECK(world.reparentEntity(e, canvas));
        return e;
    };
    makeElement("elemA", ca, {1.0f, 0.0f, 0.0f, 1.0f});
    makeElement("elemB", cb, {0.0f, 1.0f, 0.0f, 1.0f});

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    REQUIRE(out.size() == 2); // was 4 before the membership check
    int nA = 0, nB = 0;
    for (const auto& ro : out)
    {
        if (ro.color.r > 0.5f)
        {
            ++nA;
            CHECK(ro.position.x == doctest::Approx(100.0f)); // canvas A: scale 1
            CHECK(ro.size.x     == doctest::Approx(100.0f));
        }
        else
        {
            ++nB;
            CHECK(ro.position.x == doctest::Approx(200.0f)); // canvas B: scale 2
            CHECK(ro.size.x     == doctest::Approx(200.0f));
        }
    }
    CHECK(nA == 1);
    CHECK(nB == 1);
}

// Unparented elements (legacy scenes / the editor's add-component flow) have no
// canvas of their own; they must still render, but only once — under the first
// active canvas, not under every one.
TEST_CASE("UISystem::extract emits a canvas-less element exactly once")
{
    HorizonWorld world;
    auto& reg = world.registry();

    reg.emplace<UICanvasComponent>(world.createEntity("canvasA"));
    reg.emplace<UICanvasComponent>(world.createEntity("canvasB"));

    auto ee = world.createEntity("orphan"); // stays a child of the world root
    UIElementComponent el;
    el.pivot = {0.0f, 0.0f};
    reg.emplace<UIElementComponent>(ee, el);
    reg.emplace<UIImageComponent>(ee);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.size() == 1); // was 2 (once per canvas)
}

// An element under a disabled canvas is hidden — it must not fall through to
// the active canvas that happens to be the fallback for canvas-less elements.
TEST_CASE("UISystem::extract hides elements of an inactive canvas")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto active = world.createEntity("canvasActive");
    reg.emplace<UICanvasComponent>(active);

    auto off = world.createEntity("canvasOff");
    UICanvasComponent cvOff;
    cvOff.active = false;
    reg.emplace<UICanvasComponent>(off, cvOff);

    auto ee = world.createEntity("hidden");
    UIElementComponent el;
    el.pivot = {0.0f, 0.0f};
    reg.emplace<UIElementComponent>(ee, el);
    reg.emplace<UIImageComponent>(ee);
    REQUIRE(world.reparentEntity(ee, off));

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    CHECK(out.empty());
}

// The single-canvas layout/order path is unchanged: nested children still sort
// after their parent, and canvas-less siblings still render.
TEST_CASE("UISystem::extract single canvas keeps parent-before-child order")
{
    HorizonWorld world;
    auto& reg = world.registry();

    auto ce = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(ce);

    auto parent = world.createEntity("panel");
    UIElementComponent pel;
    pel.position = {0.0f, 0.0f};
    pel.size     = {400.0f, 200.0f};
    pel.pivot    = {0.0f, 0.0f};
    reg.emplace<UIElementComponent>(parent, pel);
    UIImageComponent pimg;
    pimg.tint = {1.0f, 0.0f, 0.0f, 1.0f};
    reg.emplace<UIImageComponent>(parent, pimg);
    REQUIRE(world.reparentEntity(parent, ce));

    auto child = world.createEntity("child");
    UIElementComponent cel;
    cel.position = {10.0f, 10.0f};
    cel.size     = {50.0f, 20.0f};
    cel.pivot    = {0.0f, 0.0f};
    reg.emplace<UIElementComponent>(child, cel);
    UIImageComponent cimg;
    cimg.tint = {0.0f, 1.0f, 0.0f, 1.0f};
    reg.emplace<UIImageComponent>(child, cimg);
    REQUIRE(world.reparentEntity(child, parent));

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);

    REQUIRE(out.size() == 2);
    CHECK(out[0].color.r == doctest::Approx(1.0f)); // panel first (depth 0)
    CHECK(out[1].color.g == doctest::Approx(1.0f)); // child over it (depth 1)
    CHECK(out[1].position.x == doctest::Approx(10.0f)); // anchored inside parent
    CHECK(out[0].layer < out[1].layer);
}

// ── Rotation, and a hit test that asks what was drawn ────────────────────────

namespace
{
    entt::entity addElement(HorizonWorld& w, const char* name, glm::vec2 pos, glm::vec2 size,
                            entt::entity parent = entt::null)
    {
        const entt::entity e = w.createEntity(name);
        UIElementComponent el;
        el.position = pos;
        el.size     = size;
        el.pivot    = { 0.0f, 0.0f };
        w.registry().emplace<UIElementComponent>(e, el);
        if (parent != entt::null) w.reparentEntity(e, parent);
        return e;
    }

    // The interactive element under the pointer, entt::null when there is none.
    entt::entity hovered(HorizonWorld& w, float vpW, float vpH, float x, float y)
    {
        UIInputSystem::InputState state;
        std::vector<UIInputSystem::PointerEvent> events;
        UIInputSystem::update(w, state, vpW, vpH, x, y, false, true, events);
        return state.hovered.empty() ? entt::entity{ entt::null }
                                     : static_cast<entt::entity>(*state.hovered.begin());
    }
}

TEST_CASE("UISystem::extract turns an image, a button and what hangs under them")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto canvas = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(canvas);

    const auto panel = addElement(world, "panel", { 400.0f, 300.0f }, { 200.0f, 100.0f }, canvas);
    reg.get<UIElementComponent>(panel).rotation = 90.0f;   // about its top-left corner
    reg.emplace<UIImageComponent>(panel);
    const auto button = addElement(world, "button", { 50.0f, 20.0f }, { 40.0f, 10.0f }, panel);
    reg.emplace<UIButtonComponent>(button);
    UITextComponent label;
    label.text = "Go";
    reg.emplace<UITextComponent>(button, label);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    REQUIRE(out.size() == 4);   // panel, button, two letters
    const float quarter = 3.14159265f * 0.5f;
    for (const UIRenderObject& ro : out) CHECK(ro.rotation == doctest::Approx(quarter));
    CHECK(out[0].rotationPivot.x == doctest::Approx(400.0f));
    CHECK(out[0].rotationPivot.y == doctest::Approx(300.0f));
    // The button's corner sits (50, 20) into the panel; a quarter turn clockwise
    // (y points down) carries it to (-20, 50).
    CHECK(out[1].rotationPivot.x == doctest::Approx(380.0f));
    CHECK(out[1].rotationPivot.y == doctest::Approx(350.0f));
    CHECK(out[1].position.x == doctest::Approx(380.0f));
    CHECK(out[1].position.y == doctest::Approx(350.0f));

    // It lies on screen as (370..380, 350..390), and that is where it is hit.
    CHECK(hovered(world, 1920.0f, 1080.0f, 375.0f, 370.0f) == button);
    CHECK(hovered(world, 1920.0f, 1080.0f, 470.0f, 325.0f) == entt::entity{ entt::null });
}

TEST_CASE("UIInputSystem hits an element where its own canvas draws it")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto big = world.createEntity("big");
    reg.emplace<UICanvasComponent>(big);                    // 1920x1080
    const auto coarse = world.createEntity("coarse");
    UICanvasComponent half;
    half.width = 960.0f; half.height = 540.0f;
    reg.emplace<UICanvasComponent>(coarse, half);

    // One button on each, so the test does not depend on which canvas comes first.
    const auto onBig = addElement(world, "onBig", { 100.0f, 100.0f }, { 50.0f, 50.0f }, big);
    reg.emplace<UIButtonComponent>(onBig);
    const auto onCoarse = addElement(world, "onCoarse", { 400.0f, 100.0f }, { 50.0f, 50.0f }, coarse);
    reg.emplace<UIButtonComponent>(onCoarse);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    REQUIRE(out.size() == 2);
    CHECK(hovered(world, 1920.0f, 1080.0f, 125.0f, 125.0f) == onBig);
    CHECK(hovered(world, 1920.0f, 1080.0f, 850.0f, 250.0f) == onCoarse);   // drawn at (800,200) 100x100
    CHECK(hovered(world, 1920.0f, 1080.0f, 425.0f, 125.0f) == entt::entity{ entt::null });
}

TEST_CASE("UIInputSystem hits nothing that is not drawn")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto shown = world.createEntity("shown");
    reg.emplace<UICanvasComponent>(shown);
    const auto hidden = world.createEntity("hidden");
    UICanvasComponent off;
    off.active = false;
    reg.emplace<UICanvasComponent>(hidden, off);

    const auto onHidden = addElement(world, "onHidden", { 100.0f, 100.0f }, { 50.0f, 50.0f }, hidden);
    reg.emplace<UIButtonComponent>(onHidden);
    const auto switchedOff = addElement(world, "switchedOff", { 300.0f, 100.0f }, { 50.0f, 50.0f }, shown);
    reg.emplace<UIButtonComponent>(switchedOff);
    HE::setEntityActive(reg, switchedOff, false);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1920.0f, 1080.0f, out);
    REQUIRE(out.empty());
    CHECK(hovered(world, 1920.0f, 1080.0f, 125.0f, 125.0f) == entt::entity{ entt::null });
    CHECK(hovered(world, 1920.0f, 1080.0f, 325.0f, 125.0f) == entt::entity{ entt::null });
}

// ── Textured images, aligned and outlined text, scale modes ──────────────────

TEST_CASE("UISystem::extract draws what it always drew while the new fields are untouched")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto canvas = world.createEntity("canvas");
    reg.emplace<UICanvasComponent>(canvas);

    const auto image = addElement(world, "image", { 30.0f, 40.0f }, { 200.0f, 100.0f }, canvas);
    UIImageComponent img;
    img.tint = { 0.2f, 0.4f, 0.6f, 0.8f };
    reg.emplace<UIImageComponent>(image, img);
    const auto button = addElement(world, "button", { 300.0f, 40.0f }, { 200.0f, 60.0f }, canvas);
    reg.get<UIElementComponent>(button).layer = 1;
    reg.emplace<UIButtonComponent>(button);
    UITextComponent words;
    words.text = "Two\nlines";
    reg.emplace<UITextComponent>(button, words);
    const auto text = addElement(world, "text", { 600.0f, 40.0f }, { 300.0f, 80.0f }, canvas);
    reg.get<UIElementComponent>(text).layer = 2;
    reg.emplace<UITextComponent>(text, words);

    // 16:10, where the two axes differ: 2/3 across, 5/6 down.
    const float sx = 1280.0f / 1920.0f, sy = 900.0f / 1080.0f;
    std::vector<UIRenderObject> want;
    UIRenderObject quad;
    quad.position = { 30.0f * sx, 40.0f * sy };
    quad.size     = { 200.0f * sx, 100.0f * sy };
    quad.color    = img.tint;
    quad.layer    = HE::uiSortKey(0, 0);
    want.push_back(quad);
    quad.position = { 300.0f * sx, 40.0f * sy };
    quad.size     = { 200.0f * sx, 60.0f * sy };
    quad.color    = UIButtonComponent{}.normalColor;
    quad.layer    = HE::uiSortKey(1, 0);
    want.push_back(quad);
    HE::emitUITextGlyphs(words.text, quad.position, quad.size, words.fontSize * sy, words.color,
                         quad.layer + 1, /*centerH*/ true, want);
    HE::emitUITextGlyphs(words.text, { 600.0f * sx, 40.0f * sy }, { 300.0f * sx, 80.0f * sy },
                         words.fontSize * sy, words.color, HE::uiSortKey(2, 0), false, want);

    std::vector<UIRenderObject> out;
    UISystem::extract(world, 1280.0f, 900.0f, out);
    CHECK(out == want);
}

namespace
{
    // A frame to slice: 32x32, corners of 8 in four colours (red, green over
    // blue, yellow), grey edges, a dark middle. Stored bottom row first, as the
    // importer stores every texture.
    HE::UUID registerFrame(ContentManager& cm)
    {
        TextureAsset t;
        t.type = HE::AssetType::Texture;
        t.name = "frame"; t.path = "frame.hasset";
        t.width = t.height = 32; t.channels = 4;
        t.data.resize(32 * 32 * 4);
        for (int y = 0; y < 32; ++y)       // the picture's own row, top first
            for (int x = 0; x < 32; ++x)
            {
                const bool l = x < 8, r = x >= 24, top = y < 8, bot = y >= 24;
                glm::ivec3 c(40, 40, 60);
                if (l && top) c = { 255, 0, 0 };      else if (r && top) c = { 0, 255, 0 };
                else if (l && bot) c = { 0, 0, 255 }; else if (r && bot) c = { 255, 255, 0 };
                else if (l || r || top || bot) c = { 170, 170, 170 };
                std::uint8_t* p = &t.data[static_cast<std::size_t>((31 - y) * 32 + x) * 4];
                p[0] = std::uint8_t(c.r); p[1] = std::uint8_t(c.g); p[2] = std::uint8_t(c.b); p[3] = 255;
            }
        return cm.registerTexture(std::move(t));
    }

    HE::sw::Image drawUI(HorizonWorld& w, ContentManager& cm, int width, int height)
    {
        std::vector<UIRenderObject> out;
        UISystem::extract(w, float(width), float(height), out, &cm);
        HE::sw::Image img;
        img.resize(width, height);
        img.clear(20, 24, 30, 255);
        HE::sw::draw(img, out, glm::vec4(0.0f),
            [](const HE::UUID& id, void* user) -> HE::sw::TextureView {
                const TextureAsset* t = static_cast<ContentManager*>(user)->getTexture(id);
                if (!t) return {};
                return { t->data.data(), int(t->width), int(t->height) };
            }, &cm);
        return img;
    }

    // "red", "green", … as the frame's corners are named; "" for anything else.
    std::string inkAt(const HE::sw::Image& img, int x, int y)
    {
        std::uint8_t r = 0, g = 0, b = 0, a = 0;
        img.pixel(x, y, r, g, b, a);
        const bool R = r > 200, G = g > 200, B = b > 200;
        if (R && G && B) return "white";
        if (R && G) return "yellow";
        if (R) return "red";
        if (G) return "green";
        if (B) return "blue";
        return {};
    }

    // HE_UI_DUMP_DIR set: leave the picture there to be looked at.
    void dump(const HE::sw::Image& img, const char* name)
    {
        if (const char* d = std::getenv("HE_UI_DUMP_DIR"); d && *d)
            he_ui::writeBmp({ img.width, img.height, img.rgba }, std::string(d) + "/" + name + ".bmp");
    }
}

TEST_CASE("UISystem::extract draws an image's texture: whole, a part of it, sliced")
{
    HorizonWorld world;
    auto& reg = world.registry();
    ContentManager cm(std::filesystem::temp_directory_path().string());
    UIImageComponent img;
    img.textureAssetId = registerFrame(cm);
    img.pixelated = true;
    const auto canvas = world.createEntity("canvas");
    UICanvasComponent cv;
    cv.width = 640.0f; cv.height = 360.0f;
    reg.emplace<UICanvasComponent>(canvas, cv);

    const auto whole = addElement(world, "whole", { 20.0f, 20.0f }, { 160.0f, 80.0f }, canvas);
    reg.emplace<UIImageComponent>(whole, img);
    // The right half of the picture: green over yellow at its right edge.
    const auto part = addElement(world, "part", { 200.0f, 20.0f }, { 80.0f, 80.0f }, canvas);
    img.uvMin = { 0.5f, 0.0f };
    reg.emplace<UIImageComponent>(part, img);
    img.uvMin = { 0.0f, 0.0f };
    const auto sliced = addElement(world, "sliced", { 20.0f, 120.0f }, { 260.0f, 80.0f }, canvas);
    img.slice = glm::vec4(8.0f);
    reg.emplace<UIImageComponent>(sliced, img);
    // Part AND slice: the top half alone, whose corners are red and green, with
    // an 8 pixel border at the top and none at the bottom.
    const auto both = addElement(world, "both", { 300.0f, 120.0f }, { 160.0f, 80.0f }, canvas);
    img.uvMax = { 1.0f, 0.5f };
    img.slice = { 8.0f, 8.0f, 8.0f, 0.0f };
    reg.emplace<UIImageComponent>(both, img);
    img.uvMax = { 1.0f, 1.0f };
    img.slice = glm::vec4(8.0f);
    const auto turned = addElement(world, "turned", { 560.0f, 60.0f }, { 160.0f, 60.0f }, canvas);
    reg.get<UIElementComponent>(turned).rotation = 90.0f;
    reg.emplace<UIImageComponent>(turned, img);
    const auto button = addElement(world, "button", { 60.0f, 240.0f }, { 180.0f, 60.0f }, canvas);
    reg.get<UIElementComponent>(button).rotation = 10.0f;
    reg.emplace<UIImageComponent>(button, img);
    UIButtonComponent lit;
    lit.normalColor = glm::vec4(1.0f);
    reg.emplace<UIButtonComponent>(button, lit);
    UITextComponent label;
    label.text = "Start"; label.fontSize = 28.0f; label.outlineWidth = 2.0f;
    reg.emplace<UITextComponent>(button, label);
    // Mirrored on both axes, with a border on the picture's left and top only.
    const auto mirrored = addElement(world, "mirrored", { 300.0f, 240.0f }, { 160.0f, 80.0f }, canvas);
    img.uvMin = { 1.0f, 1.0f };
    img.uvMax = { 0.0f, 0.0f };
    img.slice = { 8.0f, 8.0f, 0.0f, 0.0f };
    reg.emplace<UIImageComponent>(mirrored, img);

    const HE::sw::Image pic = drawUI(world, cm, 640, 360);
    dump(pic, "hud_images");
    // Stretched whole: corners are a quarter of the box, the picture upright.
    CHECK(inkAt(pic, 50, 35)  == "red");
    CHECK(inkAt(pic, 150, 35) == "green");
    CHECK(inkAt(pic, 50, 85)  == "blue");
    CHECK(inkAt(pic, 150, 85) == "yellow");
    CHECK(inkAt(pic, 205, 30) == "");          // the right half starts on the grey edge
    CHECK(inkAt(pic, 270, 30) == "green");
    CHECK(inkAt(pic, 270, 90) == "yellow");
    // Sliced: the corners keep their 8 pixels.
    CHECK(inkAt(pic, 24, 124)  == "red");
    CHECK(inkAt(pic, 32, 124)  == "");
    CHECK(inkAt(pic, 276, 124) == "green");
    CHECK(inkAt(pic, 24, 196)  == "blue");
    CHECK(inkAt(pic, 276, 196) == "yellow");
    CHECK(inkAt(pic, 304, 124) == "red");
    CHECK(inkAt(pic, 456, 124) == "green");
    CHECK(inkAt(pic, 304, 132) == "");         // one 8 pixel border, then the edge
    CHECK(inkAt(pic, 304, 196) == "");         // the bottom half is not in the part
    // A quarter turn clockwise about (560, 60): red goes to the top right.
    CHECK(inkAt(pic, 556, 64)  == "red");
    CHECK(inkAt(pic, 556, 216) == "green");
    CHECK(inkAt(pic, 504, 64)  == "blue");
    // The mirror takes the borders along: red ends bottom right, still 8 by 8.
    CHECK(inkAt(pic, 456, 316) == "red");
    CHECK(inkAt(pic, 444, 316) == "");
    CHECK(inkAt(pic, 456, 306) == "");
    CHECK(inkAt(pic, 330, 316) == "green");

    // A material owns the pixels: one quad with no texture, sliced or not.
    reg.get<UIImageComponent>(sliced).materialAssetId = HE::UUID{ 7, 7 };
    std::vector<UIRenderObject> out;
    UISystem::extract(world, 640.0f, 360.0f, out, &cm);
    int withMaterial = 0;
    for (const UIRenderObject& ro : out)
        if (ro.materialAssetId != HE::UUID{}) { ++withMaterial; CHECK(ro.textureAssetId == HE::UUID{}); }
    CHECK(withMaterial == 1);

    // What the scene packs and preloads names the texture.
    const std::vector<HE::UUID> refs = SceneSystems::collectAssetRefs(world);
    CHECK(std::find(refs.begin(), refs.end(), img.textureAssetId) != refs.end());
}

TEST_CASE("UISystem::extract aligns a text and draws its shadow and outline behind it")
{
    HorizonWorld world;
    auto& reg = world.registry();
    const auto canvas = world.createEntity("canvas");
    UICanvasComponent cv;
    cv.width = 640.0f; cv.height = 360.0f;
    reg.emplace<UICanvasComponent>(canvas, cv);
    const auto e = addElement(world, "text", { 100.0f, 50.0f }, { 400.0f, 200.0f }, canvas);
    UITextComponent t;
    t.text = "Score"; t.fontSize = 40.0f; t.color = { 1.0f, 1.0f, 1.0f, 0.5f };
    reg.emplace<UITextComponent>(e, t);
    auto& txt = reg.get<UITextComponent>(e);
    auto drawn = [&](float w = 640.0f, float h = 360.0f) {
        std::vector<UIRenderObject> out;
        UISystem::extract(world, w, h, out);
        return out;
    };

    const std::vector<UIRenderObject> left = drawn();
    REQUIRE(left.size() == 5);
    const glm::vec2 size = UISystem::textSize(world, e, nullptr);
    CHECK(size.y == doctest::Approx(40.0f));
    CHECK(size.x > 60.0f);
    CHECK(size.x < 130.0f);
    CHECK(UISystem::textSize(world, canvas, nullptr) == glm::vec2(0.0f));

    txt.alignH = 2; txt.alignV = 0;
    std::vector<UIRenderObject> moved = drawn();
    CHECK(moved[0].position.x - left[0].position.x == doctest::Approx(400.0f - size.x));
    CHECK(moved[0].position.y - left[0].position.y == doctest::Approx(-80.0f));
    txt.alignH = 1; txt.alignV = 2;
    moved = drawn();
    CHECK(moved[0].position.x - left[0].position.x == doctest::Approx((400.0f - size.x) * 0.5f));
    CHECK(moved[0].position.y - left[0].position.y == doctest::Approx(80.0f));
    // An explicit "left" holds on a button too, whose label centres by default.
    txt.alignH = 0; txt.alignV = 1;
    reg.emplace<UIButtonComponent>(e);
    CHECK(drawn()[1].position.x == doctest::Approx(left[0].position.x));
    reg.remove<UIButtonComponent>(e);

    // At twice the size: the offset and the width are canvas units.
    txt.shadow = true; txt.shadowOffset = { 3.0f, 4.0f }; txt.shadowColor = { 1.0f, 0.0f, 0.0f, 0.5f };
    std::vector<UIRenderObject> fx = drawn(1280.0f, 720.0f);
    REQUIRE(fx.size() == 10);
    CHECK(fx[0].position.x - fx[5].position.x == doctest::Approx(6.0f));
    CHECK(fx[0].position.y - fx[5].position.y == doctest::Approx(8.0f));
    CHECK(fx[0].color.r == doctest::Approx(1.0f));
    CHECK(fx[0].color.a == doctest::Approx(0.25f));   // fades with the letters
    CHECK(fx[5].color == txt.color);
    txt.outlineWidth = 2.0f;
    fx = drawn(1280.0f, 720.0f);
    REQUIRE(fx.size() == 5 * (1 + 8 + 1));
    CHECK(fx[5].position.x - fx[45].position.x == doctest::Approx(-4.0f));
    CHECK(fx[5].color == glm::vec4(0.0f, 0.0f, 0.0f, 0.5f));
    CHECK(fx[45].color == txt.color);                 // the letters last, on top
}

TEST_CASE("UICanvasComponent::scaleMode: the uniform modes keep the proportions, drawn and hit")
{
    HorizonWorld world;
    auto& reg = world.registry();
    ContentManager cm(std::filesystem::temp_directory_path().string());
    const auto canvas = world.createEntity("canvas");
    UICanvasComponent cv;
    cv.width = 640.0f; cv.height = 360.0f;
    reg.emplace<UICanvasComponent>(canvas, cv);
    // A square in the bottom right corner, 20 units off both edges.
    const auto e = addElement(world, "square", { -20.0f, -20.0f }, { 100.0f, 100.0f }, canvas);
    reg.get<UIElementComponent>(e).pivot  = { 1.0f, 1.0f };
    reg.get<UIElementComponent>(e).anchor = UIAnchor::BottomRight;
    UIImageComponent img;
    img.textureAssetId = registerFrame(cm);
    img.pixelated = true;
    reg.emplace<UIImageComponent>(e, img);
    reg.emplace<UIButtonComponent>(e);
    UITextComponent t;
    t.text = "Text"; t.fontSize = 40.0f; t.shadow = true; t.alignV = 2;
    reg.emplace<UITextComponent>(e, t);

    // 4:3 at 640x480: 1 across, 1.333 down. The widgets know the picture before this
    // world has been drawn once (a level's OnStart), and so does the text's size.
    std::vector<UIRenderObject> out;
    world.widgets().extract(0, 640.0f, 480.0f, out);
    const glm::vec2 stretched = UISystem::textSize(world, e, &cm);
    UISystem::extract(world, 640.0f, 480.0f, out, &cm);
    CHECK(out[0].size.x == doctest::Approx(100.0f));
    CHECK(out[0].size.y == doctest::Approx(400.0f / 3.0f));
    CHECK(hovered(world, 640.0f, 480.0f, 570.0f, 330.0f) == e);
    dump(drawUI(world, cm, 640, 480), "hud_stretch");

    reg.get<UICanvasComponent>(canvas).scaleMode = HE::UICanvasScaleMode::FitInside;
    out.clear();
    UISystem::extract(world, 640.0f, 480.0f, out, &cm);
    CHECK(out[0].size.x == doctest::Approx(100.0f));
    CHECK(out[0].size.y == doctest::Approx(100.0f));
    CHECK(out[0].position.x == doctest::Approx(520.0f));   // still 20 off the real corner
    CHECK(out[0].position.y == doctest::Approx(360.0f));
    CHECK(hovered(world, 640.0f, 480.0f, 570.0f, 365.0f) == e);
    CHECK(hovered(world, 640.0f, 480.0f, 570.0f, 330.0f) == entt::entity{ entt::null });
    dump(drawUI(world, cm, 640, 480), "hud_fit");

    // The letters are as wide as they are tall on screen in both modes, so on the
    // stretched canvas (100 units wide = 100 px, 40 units tall = 53 px) they take
    // a third more of its units.
    const glm::vec2 fit = UISystem::textSize(world, e, &cm);
    CHECK(fit.y == doctest::Approx(40.0f));
    CHECK(stretched.y == doctest::Approx(40.0f));
    CHECK(stretched.x == doctest::Approx(fit.x * 4.0f / 3.0f));

    // One unit is one device-independent pixel: two real ones on a 200 % display.
    reg.get<UICanvasComponent>(canvas).scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    world.widgets().setDisplayScale(2.0f);
    out.clear();
    UISystem::extract(world, 640.0f, 480.0f, out, &cm);
    CHECK(out[0].size.x == doctest::Approx(200.0f));
}

TEST_CASE("Engine::UI::Hud: setImage, rotation, textSize")
{
    HorizonWorld world;
    auto& reg = world.registry();
    ContentManager cm(std::filesystem::temp_directory_path().string());
    const HE::UUID frame = registerFrame(cm);
    const auto image = addElement(world, "image", { 0.0f, 0.0f }, { 10.0f, 10.0f });
    reg.emplace<UIImageComponent>(image);
    const auto text = addElement(world, "text", { 0.0f, 0.0f }, { 10.0f, 10.0f });
    reg.emplace<UITextComponent>(text);
    const auto plain = world.createEntity("plain");

    namespace Hud = Engine::UI::Hud;
    const Engine::Entity i(static_cast<uint32_t>(image)), t(static_cast<uint32_t>(text)),
                         p(static_cast<uint32_t>(plain));
    CHECK_FALSE(Hud::setImage(i, "frame.hasset"));   // no caller, no world
    HE::impl::Ctx c{ &world, nullptr, &cm };
    Engine::detail::CallerScope scope(c);

    CHECK(Hud::setImage(i, "frame.hasset"));
    CHECK(reg.get<UIImageComponent>(image).textureAssetId == frame);
    CHECK_FALSE(Hud::setImage(i, "missing.hasset"));
    CHECK(reg.get<UIImageComponent>(image).textureAssetId == frame);   // kept
    CHECK_FALSE(Hud::setImage(t, "frame.hasset"));                     // no Image on it
    CHECK(i.hud().setImage({}));
    CHECK(reg.get<UIImageComponent>(image).textureAssetId == HE::UUID{});

    i.hud().setRotation(45.0f);
    CHECK(i.hud().rotation() == doctest::Approx(45.0f));
    CHECK(reg.get<UIElementComponent>(image).rotation == doctest::Approx(45.0f));
    Hud::setRotation(p, 45.0f);
    CHECK(Hud::rotation(p) == doctest::Approx(0.0f));

    CHECK(t.hud().textSize().y == doctest::Approx(14.0f));
    CHECK(t.hud().textSize().x > 10.0f);
    CHECK(Hud::textSize(p) == Engine::Vec2(0.0f));
    CHECK(Hud::textSize({}) == Engine::Vec2(0.0f));
}

// ── Round-trip serialization ─────────────────────────────────────────────────

TEST_CASE("UICanvasComponent round-trips through SceneSerializer")
{
    HorizonWorld w1;
    auto& r1 = w1.registry();
    auto e1  = w1.createEntity("myCanvas");
    UICanvasComponent cv;
    cv.width  = 800.0f;
    cv.height = 600.0f;
    cv.active = false;
    r1.emplace<UICanvasComponent>(e1, cv);

    SceneSerializer ser;
    std::vector<uint8_t> blob;
    REQUIRE(ser.saveToMemory(w1, blob));
    CHECK(!blob.empty());

    HorizonWorld w2;
    REQUIRE(ser.loadFromMemory(w2, blob));
    auto& r2 = w2.registry();

    auto view = r2.view<UICanvasComponent>();
    bool found = false;
    for (auto [e, c] : view.each())
    {
        found = true;
        CHECK(c.width  == doctest::Approx(800.0f));
        CHECK(c.height == doctest::Approx(600.0f));
        CHECK(!c.active);
    }
    CHECK(found);
}
