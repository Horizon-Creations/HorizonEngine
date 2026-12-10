// Container layout controls (Justify, Reverse Order, Padding per side) and the
// hierarchy moves that carry a whole subtree and keep it where it is
// (uiMoveElementKeepingRect, uiStepElement, refusesChildren).
#include "doctest.h"
#include <nlohmann/json.hpp>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/UILayoutScope.h>
#include <chrono>

using namespace HE;

namespace
{
    int child(UIWidgetTree& t, int parent, UIWidgetType type, float w, float h)
    {
        const int id = t.add(type);
        UIElement* e = t.find(id);
        e->parentId = parent;
        e->sizeX = w; e->sizeY = h;
        return id;
    }
    int placeTL(UIWidgetTree& t, UIWidgetType type, int parent, float x, float y, float w, float h)
    {
        const int id = child(t, parent, type, w, h);
        UIElement* e = t.find(id);
        e->pivotX = e->pivotY = 0.0f;
        uiSetAnchorPreset(*e, 0);
        e->posX = x; e->posY = y;
        return id;
    }
    UIWidgetRect rectOf(const UIWidgetTree& t, int id) { return uiElementRect(t, *t.find(id)); }
    bool same(const UIWidgetRect& a, const UIWidgetRect& b)
    {
        return a.x == doctest::Approx(b.x) && a.y == doctest::Approx(b.y)
            && a.w == doctest::Approx(b.w) && a.h == doctest::Approx(b.h);
    }

    // A 300-high vertical box at the top left with three 50-high children.
    struct VBox
    {
        UIWidgetTree t;
        int box = 0, a = 0, b = 0, c = 0;
        VBox()
        {
            t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
            box = placeTL(t, UIWidgetType::VerticalBox, 0, 0, 0, 100, 300);
            static_cast<UIBoxBase*>(t.find(box))->spacing = 10.0f;
            a = child(t, box, UIWidgetType::Panel, 100, 50);
            b = child(t, box, UIWidgetType::Panel, 100, 50);
            c = child(t, box, UIWidgetType::Panel, 100, 50);
        }
        UIBoxBase& bb() { return *static_cast<UIBoxBase*>(t.find(box)); }
        float y(int id) { return rectOf(t, id).y; }
    };
}

TEST_CASE("Justify: where the room nobody fills goes")
{
    // 3 x 50 + 2 x 10 = 170 of 300: 130 free.
    VBox v;
    CHECK(v.y(v.a) == doctest::Approx(0.0f));
    CHECK(v.y(v.c) == doctest::Approx(120.0f));

    v.bb().justify = static_cast<int>(UIBoxJustify::End);
    CHECK(v.y(v.a) == doctest::Approx(130.0f));
    CHECK(v.y(v.c) == doctest::Approx(250.0f));

    v.bb().justify = static_cast<int>(UIBoxJustify::Center);
    CHECK(v.y(v.a) == doctest::Approx(65.0f));

    v.bb().justify = static_cast<int>(UIBoxJustify::SpaceBetween);
    CHECK(v.y(v.a) == doctest::Approx(0.0f));
    CHECK(v.y(v.b) == doctest::Approx(125.0f));
    CHECK(v.y(v.c) == doctest::Approx(250.0f));

    v.bb().justify = static_cast<int>(UIBoxJustify::SpaceEvenly);
    // 130 / 4 = 32.5 before, between (on top of Spacing) and after.
    CHECK(v.y(v.a) == doctest::Approx(32.5f));
    CHECK(v.y(v.b) == doctest::Approx(32.5f + 50.0f + 10.0f + 32.5f));

    v.bb().justify = static_cast<int>(UIBoxJustify::SpaceAround);
    CHECK(v.y(v.a) == doctest::Approx(130.0f / 6.0f));

    // A filling child takes the room: nothing is left to distribute.
    v.t.find(v.b)->slotFill = 1.0f;
    v.bb().justify = static_cast<int>(UIBoxJustify::End);
    CHECK(v.y(v.a) == doctest::Approx(0.0f));
    CHECK(rectOf(v.t, v.c).y + 50.0f == doctest::Approx(300.0f));
}

TEST_CASE("Reverse Order mirrors the places, not the tree")
{
    VBox v;
    v.bb().reverse = true;
    // The first child lands last: at the far end, the last one at the start.
    CHECK(v.y(v.a) == doctest::Approx(250.0f));
    CHECK(v.y(v.b) == doctest::Approx(190.0f));
    CHECK(v.y(v.c) == doctest::Approx(130.0f));
    CHECK(v.t.childrenOf(v.box) == std::vector<int>{ v.a, v.b, v.c });
    // With End the stack moves back to the start, still reversed.
    v.bb().justify = static_cast<int>(UIBoxJustify::End);
    CHECK(v.y(v.c) == doctest::Approx(0.0f));
    CHECK(v.y(v.a) == doctest::Approx(120.0f));

    // Overflowing: reversed, still starting at the top, so a scroll box can
    // scroll it.
    UIWidgetTree t;
    const int box = placeTL(t, UIWidgetType::VerticalBox, 0, 0, 0, 100, 60);
    static_cast<UIBoxBase*>(t.find(box))->spacing = 0.0f;
    static_cast<UIBoxBase*>(t.find(box))->reverse = true;
    const int p = child(t, box, UIWidgetType::Panel, 100, 50);
    const int q = child(t, box, UIWidgetType::Panel, 100, 50);
    CHECK(rectOf(t, q).y == doctest::Approx(0.0f));
    CHECK(rectOf(t, p).y == doctest::Approx(50.0f));
}

TEST_CASE("Padding per side adds to Padding, and Size To Content counts it")
{
    VBox v;
    v.bb().padding = 5.0f;
    v.bb().padLeft = 20.0f;
    v.bb().padTop = 15.0f;
    const UIWidgetRect ra = rectOf(v.t, v.a);
    CHECK(ra.x == doctest::Approx(25.0f));
    CHECK(ra.y == doctest::Approx(20.0f));
    CHECK(ra.w == doctest::Approx(100.0f - 25.0f - 5.0f));

    v.bb().sizeToContent = true;
    uiApplyAutoSize(v.t);
    // 170 of content + 20 top + 5 bottom.
    CHECK(v.bb().sizeY == doctest::Approx(195.0f));

    // Grid and wrap box read the same four.
    UIWidgetTree t;
    const int g = placeTL(t, UIWidgetType::Grid, 0, 0, 0, 300, 300);
    auto* grid = static_cast<UIGrid*>(t.find(g));
    grid->padRight = 30.0f; grid->padLeft = 10.0f;
    grid->columns = { "*" }; grid->rows = { "*" }; grid->reparse();
    const int cell = child(t, g, UIWidgetType::Panel, 10, 10);
    CHECK(rectOf(t, cell).x == doctest::Approx(10.0f));
    CHECK(rectOf(t, cell).w == doctest::Approx(260.0f));
}

TEST_CASE("Wrap box justifies each line on its own")
{
    UIWidgetTree t;
    const int w = placeTL(t, UIWidgetType::WrapBox, 0, 0, 0, 100, 200);
    auto* wb = static_cast<UIWrapBox*>(t.find(w));
    wb->spacing = 0.0f; wb->lineSpacing = 0.0f;
    wb->justify = static_cast<int>(UIBoxJustify::Center);
    const int a = child(t, w, UIWidgetType::Panel, 40, 10);
    const int b = child(t, w, UIWidgetType::Panel, 40, 10);
    const int c = child(t, w, UIWidgetType::Panel, 60, 10);   // breaks
    CHECK(rectOf(t, a).x == doctest::Approx(10.0f));
    CHECK(rectOf(t, b).x == doctest::Approx(50.0f));
    CHECK(rectOf(t, c).x == doctest::Approx(20.0f));
    CHECK(rectOf(t, c).y == doctest::Approx(10.0f));
}

TEST_CASE("Layout controls: saved only when used, and read back")
{
    UIVerticalBox plain;
    nlohmann::json j;
    plain.writeJson(j);
    CHECK_FALSE(j.contains("paddingSides"));
    CHECK_FALSE(j.contains("justify"));
    CHECK_FALSE(j.contains("reverse"));
    // An old document (none of the keys) reads as the old layout.
    UIVerticalBox old;
    old.readJson(nlohmann::json{ { "padding", 3.0f }, { "spacing", 2.0f } });
    CHECK(old.justify == 0);
    CHECK_FALSE(old.reverse);
    CHECK(old.insetLeft() == doctest::Approx(3.0f));

    UIScrollBox set;
    set.padLeft = 1; set.padTop = 2; set.padRight = 3; set.padBottom = 4;
    set.justify = static_cast<int>(UIBoxJustify::SpaceEvenly);
    set.reverse = true;
    nlohmann::json k;
    set.writeJson(k);
    UIScrollBox back;
    back.readJson(k);
    CHECK(back.padLeft == 1.0f);
    CHECK(back.padBottom == 4.0f);
    CHECK(back.justify == set.justify);
    CHECK(back.reverse);
    // …and through the property table, the names graphs use.
    CHECK(back.getProp("Justify").i == set.justify);
    CHECK(back.getProp("Padding Right").f == doctest::Approx(3.0f));
    back.setProp("Reverse Order", UIPropValue::ofBool(false));
    CHECK_FALSE(back.reverse);
}

TEST_CASE("Any element may hold children; only a List View refuses")
{
    UIWidgetTree t;
    const int text  = t.add(UIWidgetType::Text);
    const int img   = t.add(UIWidgetType::Image);
    const int list  = t.add(UIWidgetType::ListView);
    const int badge = t.add(UIWidgetType::Panel);
    CHECK(t.canMoveElement(badge, text));
    CHECK(t.canMoveElement(badge, img));
    CHECK_FALSE(t.canMoveElement(badge, list));
    for (UIWidgetType ty : uiWidgetTypeRegistry())
    {
        auto e = makeUIElement(ty);
        INFO(e->typeName());
        CHECK(e->refusesChildren() == (ty == UIWidgetType::ListView));
        // What the designer nests into by default can always hold children.
        if (e->acceptsChildren()) CHECK_FALSE(e->refusesChildren());
    }
}

TEST_CASE("uiMoveElementKeepingRect: anchor kept, rect kept, subtree along")
{
    UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int from = placeTL(t, UIWidgetType::Panel, 0, 100, 100, 300, 200);
    const int to   = placeTL(t, UIWidgetType::Panel, 0, 400, 50, 300, 400);
    // A centre-anchored card with a child inside it.
    const int card = t.add(UIWidgetType::Panel);
    UIElement* c = t.find(card);
    c->parentId = from;
    uiSetAnchorPreset(*c, 5);   // middle centre
    c->posX = 10; c->posY = -5; c->sizeX = 80; c->sizeY = 40;
    const int kid = placeTL(t, UIWidgetType::Text, card, 5, 5, 30, 10);
    const UIWidgetRect rc = rectOf(t, card), rk = rectOf(t, kid);
    const int presetBefore = uiAnchorPresetOf(*c);

    REQUIRE(uiMoveElementKeepingRect(t, card, to));
    CHECK(t.find(card)->parentId == to);
    CHECK(uiAnchorPresetOf(*t.find(card)) == presetBefore);
    CHECK(same(rectOf(t, card), rc));
    CHECK(t.find(kid)->parentId == card);
    CHECK(same(rectOf(t, kid), rk));

    // A stretching anchor stays a stretching anchor, at the same place.
    const int band = t.add(UIWidgetType::Panel);
    UIElement* bd = t.find(band);
    bd->parentId = from;
    uiSetAnchorPreset(*bd, 3);    // the whole top side: stretches across
    bd->sizeX = -20.0f; bd->sizeY = 30.0f; bd->posY = 10.0f;
    const int bandPreset = uiAnchorPresetOf(*bd);
    const UIWidgetRect rb = rectOf(t, band);
    REQUIRE(uiMoveElementKeepingRect(t, band, to));
    CHECK(uiAnchorPresetOf(*t.find(band)) == bandPreset);
    CHECK(same(rectOf(t, band), rb));

    // Into a layout box: a stretched axis becomes a plain size (a box reads
    // "size" as a width, and an inset is no width).
    const int box = placeTL(t, UIWidgetType::VerticalBox, 0, 0, 0, 200, 300);
    REQUIRE(uiMoveElementKeepingRect(t, band, box));
    CHECK(t.find(band)->sizeX == doctest::Approx(rb.w));
    CHECK(t.find(band)->sizeY == doctest::Approx(30.0f));

    // Landing somewhere else on purpose (a canvas drag).
    const UIWidgetRect land{ 450.0f, 300.0f, 80.0f, 40.0f };
    REQUIRE(uiMoveElementKeepingRect(t, card, to, 0, nullptr, &land));
    CHECK(same(rectOf(t, card), land));

    // Refused moves leave everything alone.
    CHECK_FALSE(uiMoveElementKeepingRect(t, card, kid));      // into its own child
    CHECK(t.find(card)->parentId == to);
}

TEST_CASE("uiStepElement: up, down, out, in, each with the subtree")
{
    UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int panel = placeTL(t, UIWidgetType::Panel, 0, 50, 50, 400, 400);
    const int a = placeTL(t, UIWidgetType::Image, panel, 10, 10, 50, 50);
    const int b = placeTL(t, UIWidgetType::Text,  panel, 10, 80, 80, 20);
    const int bKid = placeTL(t, UIWidgetType::Panel, b, 2, 2, 8, 8);
    const UIWidgetRect rb = rectOf(t, b), rk = rectOf(t, bKid);

    CHECK_FALSE(uiCanStepElement(t, a, UIHierarchyStep::Up));
    CHECK_FALSE(uiCanStepElement(t, panel, UIHierarchyStep::Out));
    CHECK_FALSE(uiCanStepElement(t, a, UIHierarchyStep::In));

    REQUIRE(uiStepElement(t, b, UIHierarchyStep::Up));
    CHECK(t.childrenOf(panel) == std::vector<int>{ b, a });
    REQUIRE(uiStepElement(t, b, UIHierarchyStep::Down));
    CHECK(t.childrenOf(panel) == std::vector<int>{ a, b });

    // Into the Image above it: any element holds children now.
    REQUIRE(uiStepElement(t, b, UIHierarchyStep::In));
    CHECK(t.find(b)->parentId == a);
    CHECK(same(rectOf(t, b), rb));
    CHECK(same(rectOf(t, bKid), rk));

    // Out twice: behind the image, then behind the panel at the top level.
    REQUIRE(uiStepElement(t, b, UIHierarchyStep::Out));
    CHECK(t.childrenOf(panel) == std::vector<int>{ a, b });
    REQUIRE(uiStepElement(t, b, UIHierarchyStep::Out));
    CHECK(t.find(b)->parentId == 0);
    CHECK(t.childrenOf(0) == std::vector<int>{ panel, b });
    CHECK(same(rectOf(t, b), rb));
    CHECK(same(rectOf(t, bKid), rk));

    // Into a List View: refused, nothing moved.
    const int list = t.add(UIWidgetType::ListView);
    REQUIRE(t.moveElement(list, 0, b));
    CHECK_FALSE(uiStepElement(t, b, UIHierarchyStep::In));
    CHECK(t.find(b)->parentId == 0);
}

TEST_CASE("Box layout with Justify stays cheap on a long list")
{
    // Performance guard: a 400-child box with every new control switched on,
    // laid out the way a frame asks (one rect per child). The memoized walk
    // must keep this linear; a quadratic regression shows as seconds here.
    UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    const int box = placeTL(t, UIWidgetType::VerticalBox, 0, 0, 0, 300, 20000);
    auto& bb = *static_cast<UIBoxBase*>(t.find(box));
    bb.justify = static_cast<int>(UIBoxJustify::SpaceEvenly);
    bb.reverse = true;
    bb.padLeft = 4.0f; bb.padTop = 8.0f;
    std::vector<int> kids;
    for (int i = 0; i < 400; ++i) kids.push_back(child(t, box, UIWidgetType::Panel, 300, 30));
    const auto t0 = std::chrono::steady_clock::now();
    float sum = 0.0f;
    for (int frame = 0; frame < 10; ++frame)
    {
        UILayoutScope scope(t);
        for (int id : kids) sum += uiElementRect(t, *t.find(id)).y;
    }
    const double ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    MESSAGE("400-child justified box, 10 frames: " << ms << " ms");
    CHECK(sum > 0.0f);
    CHECK(ms < 2000.0);
}

TEST_CASE("uiCast answers what dynamic_cast answers, for every type")
{
    // The layout walks use uiCast instead of dynamic_cast (speed); a subclass
    // added to one of these classes without its UITypeTest would silently be
    // laid out as something else. This pins the two together.
    for (UIWidgetType ty : uiWidgetTypeRegistry())
    {
        auto p = makeUIElement(ty);
        UIElement* e = p.get();
        INFO(e->typeName());
        CHECK((uiCast<UIBoxBase>(e)   != nullptr) == (dynamic_cast<UIBoxBase*>(e)   != nullptr));
        CHECK((uiCast<UIScrollBox>(e) != nullptr) == (dynamic_cast<UIScrollBox*>(e) != nullptr));
        CHECK((uiCast<UIWrapBox>(e)   != nullptr) == (dynamic_cast<UIWrapBox*>(e)   != nullptr));
        CHECK((uiCast<UIGrid>(e)      != nullptr) == (dynamic_cast<UIGrid*>(e)      != nullptr));
        CHECK((uiCast<UITabBox>(e)    != nullptr) == (dynamic_cast<UITabBox*>(e)    != nullptr));
        CHECK((uiCast<UICarousel>(e)  != nullptr) == (dynamic_cast<UICarousel*>(e)  != nullptr));
        CHECK((uiCast<UIAccordion>(e) != nullptr) == (dynamic_cast<UIAccordion*>(e) != nullptr));
        CHECK((uiCast<UISplitter>(e)  != nullptr) == (dynamic_cast<UISplitter*>(e)  != nullptr));
        CHECK((uiCast<UIListView>(e)  != nullptr) == (dynamic_cast<UIListView*>(e)  != nullptr));
        CHECK((uiCast<UITreeView>(e)  != nullptr) == (dynamic_cast<UITreeView*>(e)  != nullptr));
        CHECK((uiCast<UIWidgetRef>(e) != nullptr) == (dynamic_cast<UIWidgetRef*>(e) != nullptr));
        CHECK((uiCast<UIText>(e)      != nullptr) == (dynamic_cast<UIText*>(e)      != nullptr));
        CHECK((uiCast<UICheckBox>(e) != nullptr) == (dynamic_cast<UICheckBox*>(e) != nullptr));
        CHECK((uiCast<UISlider>(e) != nullptr) == (dynamic_cast<UISlider*>(e) != nullptr));
        CHECK((uiCast<UIProgressBar>(e) != nullptr) == (dynamic_cast<UIProgressBar*>(e) != nullptr));
        CHECK((uiCast<UITextInput>(e) != nullptr) == (dynamic_cast<UITextInput*>(e) != nullptr));
        CHECK((uiCast<UIComboBox>(e) != nullptr) == (dynamic_cast<UIComboBox*>(e) != nullptr));
        CHECK((uiCast<UIContextMenu>(e) != nullptr) == (dynamic_cast<UIContextMenu*>(e) != nullptr));
        CHECK((uiCast<UIToast>(e) != nullptr) == (dynamic_cast<UIToast*>(e) != nullptr));
        CHECK((uiCast<UIDatePicker>(e) != nullptr) == (dynamic_cast<UIDatePicker*>(e) != nullptr));
        CHECK((uiCast<UIColorPicker>(e) != nullptr) == (dynamic_cast<UIColorPicker*>(e) != nullptr));
        CHECK((uiCast<UIRadioButton>(e) != nullptr) == (dynamic_cast<UIRadioButton*>(e) != nullptr));
        CHECK((uiCast<UINamedSlot>(e) != nullptr) == (dynamic_cast<UINamedSlot*>(e) != nullptr));
    }
}
