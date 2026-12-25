#include "doctest.h"
#include <nlohmann/json.hpp>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/UIWidgetBinding.h>
#include <MaterialGraph/MaterialGraph.h>   // MatDomain, for the state effect material
#include <MaterialGraph/UIEffectMaterials.h>   // the radial fill's path
#include <HorizonCode/HorizonCode.h>
#include <Renderer/UIFont.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Scripting/ScriptEngine.h>
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/ScriptApi.h>
#include <HorizonScene/HorizonWorld.h>
#include <UIWidget/WidgetManager.h>
#include <UIWidget/UIShortcut.h>
#include <HorizonScene/EngineApi.h>
#include <Engine/Context.h>
#include <Engine/UI/Widget.h>
#include <HorizonScene/WorldWidgetSystem.h>
#include <HorizonRendering/WorldWidgetPlates.h>
#include <HorizonRendering/RenderExtractor.h>
#include <HorizonRendering/RenderWorld.h>
#include <ContentManager/DefaultAssets.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/Components/WorldWidgetComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/PhysicsWorld.h>
#include <glm/gtc/matrix_transform.hpp>
#include <Backends/Software/SoftwareRaster.h>
#include <Hpak/ProjectExporter.h>
#include <Hpak/ProjectConfig.h>
#include <Types/TypeRegistry.h>   // UI.WidgetProperty's entries, by value
#include <Diagnostics/Log.h>   // the circle guard is checked by what it does NOT say
#include "../src/HE_Editor/UITimelineMath.h"   // header-only: the timeline's seconds ⇄ pixels
#include <cmath>
#include <map>
#include <cstdio>
#include <fstream>
#include <algorithm>
#include <array>
#include <filesystem>

namespace
{
    // Create a widget AND put it on screen. Creating one no longer shows it —
    // Create Widget instantiates the class, Show Widget is what makes it appear,
    // the way every UI framework splits those two. Nearly every test below is
    // about what gets DRAWN or CLICKED, so they want both halves; the handful
    // that test visibility itself call the two steps apart on purpose.
    int createShown(WidgetManager& wm, ContentManager& cm, const char* path)
    {
        const int id = wm.createWidget(cm, path);
        if (id) wm.showWidget(id);
        return id;
    }

    struct TempWidgetDir
    {
        std::filesystem::path path;
        TempWidgetDir()
        {
            path = std::filesystem::temp_directory_path() / "he_test_uiwidgets";
            std::filesystem::remove_all(path);
            std::filesystem::create_directories(path);
        }
        ~TempWidgetDir() { std::filesystem::remove_all(path); }
    };

    int countGlyphs(const std::vector<UIRenderObject>& out)
    {
        int n = 0; for (const auto& ro : out) if (ro.type == 2) ++n; return n;
    }
    int countQuads(const std::vector<UIRenderObject>& out)
    {
        int n = 0; for (const auto& ro : out) if (ro.type == 0) ++n; return n;
    }
}

// ═══ Element hierarchy ═══════════════════════════════════════════════════════

// An event an element advertises has to be one the graph can listen for: Tab
// Box, Splitter and Accordion once listed names ("OnTabChanged",
// "OnSplitChanged", "OnSectionToggled") that nothing fired and no Event node knew.
TEST_CASE("every element's events are events the graph knows")
{
    for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
        for (const HE::UIEventDesc& ev : HE::makeUIElement(t)->allEvents())
        {
            INFO(HE::uiWidgetTypeName(t) << " " << ev.name);
            CHECK(HorizonCode::engineEventHasElement(ev.name));
            const HorizonCode::EngineEventDesc* known = HorizonCode::findEngineEvent(ev.name);
            CHECK(known != nullptr);
        }
}

TEST_CASE("makeUIElement produces the right subclass for every type")
{
    for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
    {
        auto e = HE::makeUIElement(t);
        REQUIRE(e);
        CHECK(e->type() == t);
        CHECK(std::string(e->typeName()) == HE::uiWidgetTypeName(t));
    }
    CHECK(HE::uiWidgetTypeFromName("Slider") == HE::UIWidgetType::Slider);
    CHECK(HE::uiWidgetTypeFromName("ComboBox") == HE::UIWidgetType::ComboBox);
    CHECK(HE::uiWidgetTypeFromName("nonsense") == HE::UIWidgetType::Panel); // fallback
}

TEST_CASE("clone() is a deep, independent copy")
{
    HE::UIText b;
    b.setProp("Text", HE::UIPropValue::ofString("original"));
    auto c = b.clone();
    c->setProp("Text", HE::UIPropValue::ofString("changed"));
    CHECK(b.getProp("Text").s == "original");
    CHECK(c->getProp("Text").s == "changed");
    CHECK(c->type() == HE::UIWidgetType::Text);
}

TEST_CASE("getProp/setProp round-trip per type")
{
    HE::UICheckBox cb;
    cb.setProp("Checked", HE::UIPropValue::ofBool(true));
    CHECK(cb.getProp("Checked").b);
    CHECK(cb.checked);

    HE::UISlider sl;
    sl.setProp("Min", HE::UIPropValue::ofFloat(10.0f));
    sl.setProp("Max", HE::UIPropValue::ofFloat(20.0f));
    sl.setProp("Value", HE::UIPropValue::ofFloat(15.0f));
    CHECK(sl.getProp("Value").f == doctest::Approx(15.0f));
    CHECK(sl.normalized() == doctest::Approx(0.5f));

    HE::UIComboBox combo;
    combo.setProp("Selected Index", HE::UIPropValue::ofInt(2));
    CHECK(combo.getProp("Selected Index").i == 2);
    CHECK(combo.currentText() == "Option C");

    HE::UITextInput ti;
    ti.setProp("Text", HE::UIPropValue::ofString("hello"));
    CHECK(ti.text == "hello");
}

// ╔══════════════════════════════════════════════════════════════════════════╗
// ║  The property NAMES and TYPES below are an ON-DISK FORMAT.               ║
// ║                                                                          ║
// ║  UI Widget assets are serialized with them and HorizonCode graphs store   ║
// ║  them verbatim in Get/Set Property nodes, so renaming or retyping a row   ║
// ║  silently breaks every saved widget and graph that touches it (a lookup   ║
// ║  miss just reads as the default value — no error anywhere).               ║
// ║                                                                          ║
// ║  If this test fails you changed the format. The fix is to put the name    ║
// ║  back, NOT to update the table below.                                     ║
// ╚══════════════════════════════════════════════════════════════════════════╝
TEST_CASE("element property tables are the pinned on-disk name/type list")
{
    using namespace HE;
    struct Row    { const char* name; UIPropType type; };
    struct Expect { UIWidgetType type; std::vector<Row> props; };

    const std::vector<Expect> kExpected = {
        { UIWidgetType::Panel, {
            { "Color", UIPropType::Color } } },
        { UIWidgetType::Image, {
            { "Tint", UIPropType::Color },
            { "Slice Left", UIPropType::Float },
            { "Slice Top", UIPropType::Float },
            { "Slice Right", UIPropType::Float },
            { "Slice Bottom", UIPropType::Float },
            { "Slice Fill Centre", UIPropType::Bool },
            { "Flip Horizontal", UIPropType::Bool },
            { "Flip Vertical", UIPropType::Bool },
            { "Pixelated", UIPropType::Bool },
            { "Sheet Columns", UIPropType::Int },
            { "Sheet Rows", UIPropType::Int },
            { "Sheet Frames", UIPropType::Int },
            { "Sheet FPS", UIPropType::Float } } },
        { UIWidgetType::Text, {
            { "Text", UIPropType::String },
            { "FontSize", UIPropType::Float },
            { "Color", UIPropType::Color },
            { "WordWrap", UIPropType::Bool },
            { "AutoSize", UIPropType::Bool },
            // Reads Text as markup instead of as words — off, so every label
            // written before it still shows the '<' it was given.
            { "RichText", UIPropType::Bool },
            // A reader may pick the words up and copy them — off, so nothing
            // written before it starts swallowing the presses meant for what it
            // sits on. Named the way the field names them.
            { "Selectable", UIPropType::Bool },
            { "Selection Color", UIPropType::Color },
            { "Align H", UIPropType::Int },
            { "Align V", UIPropType::Int },
            { "Text Shadow", UIPropType::Bool },
            { "Text Shadow Offset", UIPropType::Vec2 },
            { "Text Shadow Color", UIPropType::Color },
            { "Outline Width", UIPropType::Float },
            { "Outline Color", UIPropType::Color } } },
        // Three state colours and nothing else: a Button is a surface, and its
        // caption is a child element (Text/FontSize/Text Color went with it).
        { UIWidgetType::Button, {
            { "Normal Color", UIPropType::Color },
            { "Hovered Color", UIPropType::Color },
            { "Pressed Color", UIPropType::Color } } },
        { UIWidgetType::CheckBox, {
            { "Checked", UIPropType::Bool },
            { "Label", UIPropType::String },
            { "FontSize", UIPropType::Float },
            { "Box Color", UIPropType::Color },
            { "Check Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Switch", UIPropType::Bool },
            { "AutoSize", UIPropType::Bool } } },
        { UIWidgetType::Slider, {
            { "Value", UIPropType::Float },
            { "Min", UIPropType::Float },
            { "Max", UIPropType::Float },
            { "Step", UIPropType::Float },
            { "Vertical", UIPropType::Bool },
            { "Range", UIPropType::Bool },
            { "Value Low", UIPropType::Float },
            { "Track Color", UIPropType::Color },
            { "Fill Color", UIPropType::Color },
            { "Handle Color", UIPropType::Color } } },
        { UIWidgetType::ProgressBar, {
            { "Value", UIPropType::Float },
            { "Indeterminate", UIPropType::Bool },
            { "Radial", UIPropType::Bool },
            { "Start Angle", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Fill Color", UIPropType::Color } } },
        { UIWidgetType::TextInput, {
            { "Text", UIPropType::String },
            { "Placeholder", UIPropType::String },
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Selection Color", UIPropType::Color },
            { "Max Length", UIPropType::Int },
            { "Password", UIPropType::Bool },
            { "Editable", UIPropType::Bool },
            { "Selectable", UIPropType::Bool },
            { "Multiline", UIPropType::Bool },
            { "Wrap Text", UIPropType::Bool },
            { "Input Filter", UIPropType::Int },
            { "Allowed Characters", UIPropType::String },
            { "Clear Button", UIPropType::Bool },
            { "Steppers", UIPropType::Bool },
            { "Step", UIPropType::Float },
            { "Min Value", UIPropType::Float },
            { "Max Value", UIPropType::Float } } },
        { UIWidgetType::ComboBox, {
            { "Options", UIPropType::StringList },
            { "Selected Index", UIPropType::Int },
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Highlight Color", UIPropType::Color },
            { "AutoSize", UIPropType::Bool },
            { "Align H", UIPropType::Int },
            { "Align V", UIPropType::Int } } },
        // The layout boxes share one table: the slot algorithm reads these two
        // BY NAME (see boxSlotRect), so renaming them silently un-pads every
        // box in every saved widget.
        { UIWidgetType::VerticalBox, {
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Size To Content", UIPropType::Bool },
            { "Padding Left", UIPropType::Float },
            { "Padding Top", UIPropType::Float },
            { "Padding Right", UIPropType::Float },
            { "Padding Bottom", UIPropType::Float },
            { "Justify", UIPropType::Int },
            { "Reverse Order", UIPropType::Bool } } },
        { UIWidgetType::HorizontalBox, {
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Size To Content", UIPropType::Bool },
            { "Padding Left", UIPropType::Float },
            { "Padding Top", UIPropType::Float },
            { "Padding Right", UIPropType::Float },
            { "Padding Bottom", UIPropType::Float },
            { "Justify", UIPropType::Int },
            { "Reverse Order", UIPropType::Bool } } },
        { UIWidgetType::ScrollBox, {
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Size To Content", UIPropType::Bool },
            { "Bar Width", UIPropType::Float },
            { "Bar Color", UIPropType::Color },
            { "Padding Left", UIPropType::Float },
            { "Padding Top", UIPropType::Float },
            { "Padding Right", UIPropType::Float },
            { "Padding Bottom", UIPropType::Float },
            { "Justify", UIPropType::Int },
            { "Reverse Order", UIPropType::Bool } } },
        { UIWidgetType::WidgetRef, {
            { "Widget", UIPropType::String } } },
        // A Spacer is its rect and nothing else: the size on the box's axis and
        // Slot Fill are base properties, and it has no others by design.
        { UIWidgetType::Spacer, {} },
        // A ListView keeps the container names for Padding and Spacing, and
        // Item Count is here because a graph SETS it — it is runtime state that
        // is still a property, and only the serializer knows the difference.
        { UIWidgetType::ListView, {
            { "Row Widget", UIPropType::String },
            { "Row Height", UIPropType::Float },
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Row Hover Color", UIPropType::Color },
            { "Row Selected Color", UIPropType::Color },
            { "Selection", UIPropType::Int },
            { "Bar Width", UIPropType::Float },
            { "Bar Color", UIPropType::Color },
            // The header is what turns the same type into a table (plan 13.1):
            // one property and its trimmings, not a second element type.
            { "Show Header", UIPropType::Bool },
            { "Header Height", UIPropType::Float },
            { "Header Color", UIPropType::Color },
            { "Header Text Color", UIPropType::Color },
            { "Header Font Size", UIPropType::Float },
            { "Resizable Columns", UIPropType::Bool },
            { "Column Widths", UIPropType::String },
            { "Sort Column", UIPropType::Int },
            { "Sort Ascending", UIPropType::Bool },
            { "Item Count", UIPropType::Int } } },
        // A WrapBox is a box plus the one number a wrapping row has that a
        // straight one does not: the gap between LINES.
        { UIWidgetType::WrapBox, {
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Line Spacing", UIPropType::Float },
            { "Size To Content", UIPropType::Bool },
            { "Padding Left", UIPropType::Float },
            { "Padding Top", UIPropType::Float },
            { "Padding Right", UIPropType::Float },
            { "Padding Bottom", UIPropType::Float },
            { "Justify", UIPropType::Int } } },
        // A Grid's two track lists are its whole vocabulary; Row Spacing is the
        // gap between rows, `Spacing` the one between columns.
        { UIWidgetType::Grid, {
            { "Column Sizes", UIPropType::StringList },
            { "Row Sizes", UIPropType::StringList },
            { "Padding", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Row Spacing", UIPropType::Float },
            { "Size To Content", UIPropType::Bool },
            { "Padding Left", UIPropType::Float },
            { "Padding Top", UIPropType::Float },
            { "Padding Right", UIPropType::Float },
            { "Padding Bottom", UIPropType::Float } } },
        // A Tab Box's PAGES are its children and their names are the labels, so
        // there is no list property here — that is the whole point of the design.
        { UIWidgetType::TabBox, {
            { "Active Tab", UIPropType::Int },
            { "Tab Height", UIPropType::Float },
            { "FontSize", UIPropType::Float },
            { "Tab Padding", UIPropType::Float },
            { "Strip Color", UIPropType::Color },
            { "Tab Color", UIPropType::Color },
            { "Active Tab Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Page Color", UIPropType::Color } } },
        { UIWidgetType::Splitter, {
            { "Vertical", UIPropType::Bool },
            { "Ratio", UIPropType::Float },
            { "Divider Size", UIPropType::Float },
            { "Min First", UIPropType::Float },
            { "Min Second", UIPropType::Float },
            { "Divider Color", UIPropType::Color } } },
        // Three ints rather than one date string: a property is written by the
        // editor's number rows and by scripts, and a string would be parsed on
        // every one of those writes. The ISO form is the EVENT's payload.
        { UIWidgetType::DatePicker, {
            { "Year", UIPropType::Int },
            { "Month", UIPropType::Int },
            { "Day", UIPropType::Int },
            { "Monday First", UIPropType::Bool },
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Header Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Muted Color", UIPropType::Color },
            { "Selected Color", UIPropType::Color },
            { "Hover Color", UIPropType::Color } } },
        { UIWidgetType::ColorPicker, {
            { "Color", UIPropType::Color },
            { "Show Alpha", UIPropType::Bool },
            { "Bar Width", UIPropType::Float },
            { "Gap", UIPropType::Float },
            { "Back Color", UIPropType::Color } } },
        // An Accordion's SECTIONS are its children and their names are the
        // headings, so there is no list property here either — the Tab Box's
        // design, and the whole point of it.
        { UIWidgetType::Accordion, {
            { "Expanded", UIPropType::Int },
            { "Allow Multiple", UIPropType::Bool },
            { "Header Height", UIPropType::Float },
            { "FontSize", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Text Indent", UIPropType::Float },
            { "Header Color", UIPropType::Color },
            { "Open Header Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Body Color", UIPropType::Color },
            { "Bar Width", UIPropType::Float },
            { "Bar Color", UIPropType::Color } } },
        // The CheckBox's rows plus Group, minus Switch: a radio button is a
        // choice with the checkbox's picture, and the shared names are what
        // let one theme style and one graph serve both.
        { UIWidgetType::RadioButton, {
            { "Checked", UIPropType::Bool },
            { "Label", UIPropType::String },
            { "Group", UIPropType::String },
            { "FontSize", UIPropType::Float },
            { "Box Color", UIPropType::Color },
            { "Check Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "AutoSize", UIPropType::Bool } } },
        // The nodes are ONE string (Items), so a graph can write the tree;
        // Selected and Collapsed are the state a person leaves behind.
        { UIWidgetType::TreeView, {
            { "Items", UIPropType::String },
            { "Row Height", UIPropType::Float },
            { "Indent", UIPropType::Float },
            { "Padding", UIPropType::Float },
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Row Hover Color", UIPropType::Color },
            { "Row Selected Color", UIPropType::Color },
            { "Arrow Color", UIPropType::Color },
            { "Bar Width", UIPropType::Float },
            { "Bar Color", UIPropType::Color },
            { "Selected", UIPropType::Int },
            { "Collapsed", UIPropType::String } } },
        // A hole with a name on it — and the name is the base "Name" row.
        { UIWidgetType::NamedSlot, {} },
        { UIWidgetType::Separator, {
            { "Color", UIPropType::Color },
            { "Thickness", UIPropType::Float },
            { "Vertical", UIPropType::Bool } } },
        { UIWidgetType::ContextMenu, {
            { "Options", UIPropType::StringList },
            { "Row Height", UIPropType::Float },
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Highlight Color", UIPropType::Color },
            { "Open On Right Click", UIPropType::Bool } } },
        { UIWidgetType::InputGlyph, {
            { "Input Action", UIPropType::String },
            { "FontSize", UIPropType::Float },
            { "Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "AutoSize", UIPropType::Bool } } },
        { UIWidgetType::SafeArea, {
            { "Overscan", UIPropType::Float } } },
        { UIWidgetType::Toast, {
            { "FontSize", UIPropType::Float },
            { "Back Color", UIPropType::Color },
            { "Text Color", UIPropType::Color },
            { "Duration", UIPropType::Float },
            { "Fade", UIPropType::Float },
            { "Spacing", UIPropType::Float },
            { "Max Count", UIPropType::Int },
            { "Stack Up", UIPropType::Bool } } },
        { UIWidgetType::Carousel, {
            { "Page", UIPropType::Int },
            { "Wrap", UIPropType::Bool },
            { "Show Arrows", UIPropType::Bool },
            { "Show Dots", UIPropType::Bool },
            { "Arrow Size", UIPropType::Float },
            { "Dot Size", UIPropType::Float },
            { "Arrow Color", UIPropType::Color },
            { "Dot Color", UIPropType::Color },
            { "Active Dot Color", UIPropType::Color },
            { "Page Color", UIPropType::Color } } },
    };

    // Every registered type is covered, in registry order — a new widget type
    // must land here too, or its property names are unprotected.
    const std::vector<UIWidgetType>& reg = uiWidgetTypeRegistry();
    REQUIRE(kExpected.size() == reg.size());
    for (size_t i = 0; i < reg.size(); ++i) CHECK(kExpected[i].type == reg[i]);

    // Type-specific names must never shadow a base name (getPropAny checks the
    // base list FIRST, so a collision would make the subclass property
    // unreachable through the generic accessors).
    const std::vector<std::string> kBaseNames = {
        "Visible", "Hit Testable", "Position", "Size", "Layer",
        "Hover Cursor", "Material", "Font",
        "Grid Column", "Grid Row", "Column Span", "Row Span" };

    // A value that differs from `cur`, so "did the write land?" is unambiguous.
    auto probe = [](const UIPropValue& cur) {
        UIPropValue v = cur;
        switch (cur.type)
        {
            case UIPropType::Float:      v.f   = cur.f + 3.25f; break;
            case UIPropType::Int:        v.i   = cur.i + 5; break;
            case UIPropType::Bool:       v.b   = !cur.b; break;
            case UIPropType::String:     v.s   = cur.s + "_probe"; break;
            case UIPropType::Color:      v.col = cur.col + glm::vec4(0.125f); break;
            case UIPropType::Vec2:       v.v2  = cur.v2 + glm::vec2(1.5f); break;
            case UIPropType::StringList: v.list = { "probe" }; break;
        }
        return v;
    };
    auto same = [](const UIPropValue& a, const UIPropValue& b) {
        if (a.type != b.type) return false;
        switch (a.type)
        {
            case UIPropType::Float:      return a.f == doctest::Approx(b.f);
            case UIPropType::Int:        return a.i == b.i;
            case UIPropType::Bool:       return a.b == b.b;
            case UIPropType::String:     return a.s == b.s;
            case UIPropType::Color:      return a.col == b.col;
            case UIPropType::Vec2:       return a.v2 == b.v2;
            case UIPropType::StringList: return a.list == b.list;
        }
        return false;
    };

    for (const Expect& ex : kExpected)
    {
        auto e = makeUIElement(ex.type);
        REQUIRE(e != nullptr);
        CAPTURE(e->typeName());

        const std::vector<UIPropDesc> props = e->properties();
        REQUIRE(props.size() == ex.props.size());

        std::vector<std::string> seen;
        for (size_t i = 0; i < props.size(); ++i)
        {
            CAPTURE(ex.props[i].name);
            CHECK(props[i].name == ex.props[i].name);   // name AND order are the format
            CHECK(props[i].type == ex.props[i].type);

            // No duplicate names within a type (a duplicate makes the second row
            // dead — first match wins in every accessor).
            CHECK(std::find(seen.begin(), seen.end(), props[i].name) == seen.end());
            seen.push_back(props[i].name);
            CHECK(std::find(kBaseNames.begin(), kBaseNames.end(), props[i].name) == kBaseNames.end());

            // READABLE with the declared type…
            const UIPropValue cur = e->getProp(props[i].name);
            CHECK(cur.type == props[i].type);
            // …and WRITABLE. A property that is one but not the other is a bug:
            // the editor would show a value a graph cannot set, or vice versa.
            const UIPropValue want = probe(cur);
            e->setProp(props[i].name, want);
            CHECK(same(e->getProp(props[i].name), want));

            // The generic accessors reach the same row.
            CHECK(same(e->getPropAny(props[i].name), want));
        }

        // An unknown name reads as a default value and writes nowhere.
        CHECK(e->getProp("NoSuchProperty").type == UIPropType::Float);
        e->setProp("NoSuchProperty", UIPropValue::ofFloat(1.0f));
        CHECK(e->getProp("NoSuchProperty").f == doctest::Approx(0.0f));
    }
}

TEST_CASE("interactive types declare events; Button fires OnClicked")
{
    HE::UIButton b;
    bool hasClicked = false;
    for (const auto& e : b.events()) if (e.name == "OnClicked") hasClicked = true;
    CHECK(hasClicked);

    HE::UICheckBox cb;
    bool hasCheckChanged = false;
    for (const auto& e : cb.events())
        if (e.name == "OnCheckChanged") { hasCheckChanged = true; CHECK(e.hasArg); CHECK(e.argType == HE::UIPropType::Bool); }
    CHECK(hasCheckChanged);

    // A bar does not change, so its own list is empty. A TEXT has exactly one
    // of its own since rich text: a link inside a label is clicked, and that is
    // a thing only a label can report. It used to be in this line as an example
    // of an element with nothing to say, and that stopped being true.
    CHECK(HE::UIProgressBar{}.events().empty());
    REQUIRE(HE::UIText{}.events().size() == 1);
    CHECK(HE::UIText{}.events()[0].name == "OnLinkClicked");
    CHECK(HE::UIText{}.events()[0].argType == HE::UIPropType::String);
    // …but every element has the base list under it, and since animations
    // exist there is one thing anything can report. This used to say "a Text
    // has no events" and that stopped being true the day a Text could fade.
    bool textCanFinish = false;
    for (const auto& e : HE::UIText{}.allEvents())
        if (e.name == "OnAnimationFinished")
        { textCanFinish = true; CHECK(e.hasArg); CHECK(e.argType == HE::UIPropType::String); }
    CHECK(textCanFinish);
    // The second one of those: anything can be a drop zone, so anything can be
    // told that a file was let go over it.
    bool textCanTakeAFile = false;
    for (const auto& e : HE::UIText{}.allEvents())
        if (e.name == "OnFileDropped")
        { textCanTakeAFile = true; CHECK(e.hasArg); CHECK(e.argType == HE::UIPropType::String); }
    CHECK(textCanTakeAFile);
    // Eight on the base — animation, file drop, and the six of the drag (three
    // for the source: started, moved, ended; three for the target: enter,
    // leave, drop) — plus whatever the type adds, which for a Text is its link.
    CHECK(HE::UIText{}.allEvents().size() == HE::UIText{}.events().size() + 8);
    CHECK(HE::UIButton{}.allEvents().size() == HE::UIButton{}.events().size() + 8);
    // The moved event carries a POINT, the one base event that does: the pin
    // has to come out as Vec2 or a Set Position cannot take it.
    bool textCanBeCarried = false;
    for (const auto& e : HE::UIText{}.allEvents())
        if (e.name == "OnDragMoved")
        { textCanBeCarried = true; CHECK(e.hasArg); CHECK(e.argType == HE::UIPropType::Vec2); }
    CHECK(textCanBeCarried);
    CHECK(HE::UIButton{}.interactive());
    CHECK(!HE::UIText{}.interactive());
}

// ═══ Tree ════════════════════════════════════════════════════════════════════

TEST_CASE("UIWidgetTree add / hierarchy / removeSubtree")
{
    HE::UIWidgetTree t;
    const int panel = t.add(HE::UIWidgetType::Panel);
    REQUIRE(t.find(panel));
    CHECK(t.find(panel)->name == "Panel");

    auto btn = HE::makeUIElement(HE::UIWidgetType::Button);
    btn->parentId = panel;
    const int b = t.add(std::move(btn));
    auto txt = HE::makeUIElement(HE::UIWidgetType::Text);
    txt->parentId = b;
    const int tx = t.add(std::move(txt));

    CHECK(t.childrenOf(0) == std::vector<int>{ panel });
    CHECK(t.childrenOf(panel) == std::vector<int>{ b });
    CHECK(t.isDescendantOf(tx, panel));
    CHECK(!t.isDescendantOf(panel, tx));

    t.removeSubtree(panel);
    CHECK(t.find(panel) == nullptr);
    CHECK(t.find(b) == nullptr);
    CHECK(t.find(tx) == nullptr);
}

TEST_CASE("UIWidgetTree deep copy is independent")
{
    HE::UIWidgetTree a;
    const int b = a.add(HE::UIWidgetType::Text);
    a.find(b)->setProp("Text", HE::UIPropValue::ofString("A"));

    HE::UIWidgetTree copy = a;
    copy.find(b)->setProp("Text", HE::UIPropValue::ofString("B"));
    CHECK(a.find(b)->getProp("Text").s == "A");
    CHECK(copy.find(b)->getProp("Text").s == "B");
}

TEST_CASE("UIWidgetTree JSON round-trip preserves type-specific fields")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1280.0f;

    const int b = t.add(HE::UIWidgetType::Button);
    t.find(b)->name = "Play";
    t.find(b)->setProp("Normal Color", HE::UIPropValue::ofColor({ 0.9f, 0.1f, 0.2f, 1.0f }));
    t.find(b)->material = "Materials/Glow.hasset";

    const int cb = t.add(HE::UIWidgetType::CheckBox);
    t.find(cb)->parentId = b;
    t.find(cb)->setProp("Checked", HE::UIPropValue::ofBool(true));

    const int sl = t.add(HE::UIWidgetType::Slider);
    t.find(sl)->setProp("Value", HE::UIPropValue::ofFloat(0.75f));

    const int combo = t.add(HE::UIWidgetType::ComboBox);
    { HE::UIPropValue v; v.type = HE::UIPropType::StringList; v.list = { "X", "Y" };
      t.find(combo)->setProp("Options", v); }

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.canvasWidth == doctest::Approx(1280.0f));
    REQUIRE(r.elements.size() == 4);
    CHECK(r.find(b)->type() == HE::UIWidgetType::Button);
    CHECK(r.find(b)->getProp("Normal Color").col.r == doctest::Approx(0.9f));
    CHECK(r.find(b)->material == "Materials/Glow.hasset");
    CHECK(r.find(cb)->parentId == b);
    CHECK(r.find(cb)->getProp("Checked").b);
    CHECK(r.find(sl)->getProp("Value").f == doctest::Approx(0.75f));
    CHECK(r.find(combo)->getProp("Options").list == std::vector<std::string>{ "X", "Y" });
}

// ═══ HorizonCode ═════════════════════════════════════════════════════════════

using HorizonCode::NodeType;
using HorizonCode::PinType;

TEST_CASE("HorizonCode signatures reflect node instance fields")
{
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.hasArg = true; ev.propType = PinType::Float;
    const auto es = HorizonCode::signatureOf(ev);
    CHECK(es.execOuts.size() == 1);
    CHECK(es.dataOuts.size() == 1);
    CHECK(es.dataOuts[0].type == PinType::Float);

    HorizonCode::Node ev2; ev2.type = NodeType::Event; ev2.hasArg = false;
    CHECK(HorizonCode::signatureOf(ev2).dataOuts.empty());

    HorizonCode::Node br; br.type = NodeType::Branch;
    const auto bs = HorizonCode::signatureOf(br);
    CHECK(bs.execIns.size() == 1);
    CHECK(bs.execOuts.size() == 2);
    CHECK(bs.dataIns.size() == 1);
    CHECK(bs.dataIns[0].type == PinType::Bool);
}

TEST_CASE("HorizonCode connect validates pin direction and type")
{
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = 5;
    const int evId = g.addNode(ev);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = 5; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "hi";
    const int litId = g.addNode(lit);
    HorizonCode::Node num; num.type = NodeType::ConstFloat;
    const int numId = g.addNode(num);

    CHECK(g.connect(evId, 0, setId, 0));   // exec → exec
    CHECK(g.connect(litId, 0, setId, 2));  // String → String value-in
    CHECK(!g.connect(numId, 0, setId, 2)); // Float → String rejected

    HorizonCode::Graph r;
    REQUIRE(HorizonCode::fromJson(HorizonCode::toJson(g), r));
    CHECK(r.nodes.size() == 4);
    CHECK(r.links.size() == 2);
}

TEST_CASE("HorizonCode Runner fires generic events into the Context")
{
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = 1;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "clicked";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = 2; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));

    std::string written; int writtenElem = 0; std::string writtenProp;
    HorizonCode::Context ctx;
    ctx.setProperty = [&](int elem, const std::string& prop, const HorizonCode::Value& v)
    { writtenElem = elem; writtenProp = prop; written = v.s; };

    HorizonCode::Runner runner(g, ctx);
    runner.fireEvent("OnClicked", 99); // wrong element
    CHECK(written.empty());
    runner.fireEvent("OnClicked", 1);
    CHECK(written == "clicked");
    CHECK(writtenElem == 2);
    CHECK(writtenProp == "Text");
}

TEST_CASE("HorizonCode Runner: Branch + GetProperty via Context")
{
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "Tick"; ev.elem = 0;
    const int evId = g.addNode(ev);
    HorizonCode::Node get; get.type = NodeType::GetProperty; get.elem = 1; get.s = "Value"; get.propType = PinType::Float;
    const int getId = g.addNode(get);
    HorizonCode::Node five; five.type = NodeType::ConstFloat; five.f[0] = 5.0f;
    const int fiveId = g.addNode(five);
    HorizonCode::Node gt; gt.type = NodeType::Greater;
    const int gtId = g.addNode(gt);
    HorizonCode::Node br; br.type = NodeType::Branch;
    const int brId = g.addNode(br);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "big";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = 1; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);

    REQUIRE(g.connect(evId, 0, brId, 0));
    REQUIRE(g.connect(getId, 0, gtId, 0));
    REQUIRE(g.connect(fiveId, 0, gtId, 1));
    REQUIRE(g.connect(gtId, 2, brId, 3));
    REQUIRE(g.connect(brId, 1, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));

    float propValue = 10.0f;
    std::string written;
    HorizonCode::Context ctx;
    ctx.getProperty = [&](int, const std::string&){ return HorizonCode::Value::ofFloat(propValue); };
    ctx.setProperty = [&](int, const std::string&, const HorizonCode::Value& v){ written = v.s; };

    HorizonCode::Runner runner(g, ctx);
    runner.fireEvent("Tick", 0);
    CHECK(written == "big");
    written.clear();
    propValue = 2.0f;
    runner.fireEvent("Tick", 0);
    CHECK(written.empty());
}

TEST_CASE("HorizonCode functions honor the access modifier")
{
    HorizonCode::Graph g;
    HorizonCode::Node pub; pub.type = NodeType::FunctionEntry; pub.s = "Open"; pub.access = 0;
    const int pubId = g.addNode(pub);
    HorizonCode::Node priv; priv.type = NodeType::FunctionEntry; priv.s = "Secret"; priv.access = 1;
    g.addNode(priv);
    HorizonCode::Node show; show.type = NodeType::ShowSelf;
    const int showId = g.addNode(show);
    REQUIRE(g.connect(pubId, 0, showId, 0));

    bool shown = false;
    HorizonCode::Context ctx;
    ctx.showSelf = [&]{ shown = true; };
    HorizonCode::Runner runner(g, ctx);

    CHECK(!runner.callFunction("Secret", true));
    CHECK(runner.callFunction("Secret", false));
    CHECK(!runner.callFunction("Missing", true));
    CHECK(runner.callFunction("Open", true));
    CHECK(shown);
}

// ═══ WidgetManager ═══════════════════════════════════════════════════════════

namespace
{
HE::UUID registerWidget(ContentManager& cm, const HE::UIWidgetTree& tree,
                        const HorizonCode::Graph* graph = nullptr,
                        const char* path = "mem://w.hasset")
{
    UIWidgetAsset a;
    a.treeJson = HE::uiWidgetTreeToJson(tree);
    if (graph) a.graphJson = HorizonCode::toJson(*graph);
    a.path = path;
    return cm.registerWidget(std::move(a));
}
}

TEST_CASE("WidgetManager lifecycle and z-order")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.add(HE::UIWidgetType::Button);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    CHECK(wm.isAlive(id));
    CHECK(wm.isVisible(id));
    CHECK(wm.count() == 1);

    wm.setZOrder(id, 7);
    CHECK(wm.zOrder(id) == 7);
    wm.hideWidget(id);
    CHECK(!wm.isVisible(id));

    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(out.empty());
    wm.showWidget(id);
    out.clear();
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(!out.empty());

    wm.destroyWidget(id);
    CHECK(!wm.isAlive(id));
    CHECK(wm.createWidget(cm, "mem://missing.hasset") == 0);
}

// The "Created widget" line names the kind of logic the widget got. It used to
// read the graph AFTER handing it to the runtime by std::move, found it empty
// every time, and so called every interpreted widget "compiled/no".
TEST_CASE("WidgetManager: the create log names interpreted logic as interpreted")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int btn = t.add(HE::UIWidgetType::Button);
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    g.addNode(ev);
    registerWidget(cm, t, &g, "mem://scripted.hasset");
    registerWidget(cm, t, nullptr, "mem://plain.hasset");

    // Info may be filtered away by HE_LOG; this test needs the line it asks about.
    const HE::Log::Level before = HE::Log::verbosity(HE::Log::Cat::Widget);
    HE::Log::setVerbosity(HE::Log::Cat::Widget, HE::Log::Level::Info);
    std::vector<std::string> lines;
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void* user)
    {
        if (r.category == HE::Log::Cat::Widget && r.message &&
            std::string(r.message).find("Created widget") != std::string::npos)
            static_cast<std::vector<std::string>*>(user)->push_back(r.message);
    }, &lines);

    WidgetManager wm;
    const int scripted = wm.createWidget(cm, "mem://scripted.hasset");
    const int plain    = wm.createWidget(cm, "mem://plain.hasset");
    HE::Log::removeSink(sink);
    HE::Log::setVerbosity(HE::Log::Cat::Widget, before);
    REQUIRE(scripted != 0);
    REQUIRE(plain != 0);

    REQUIRE(lines.size() == 2);
    CHECK(lines[0].find("scripted.hasset") != std::string::npos);
    CHECK(lines[0].find("interpreted logic") != std::string::npos);
    CHECK(lines[1].find("plain.hasset") != std::string::npos);
    CHECK(lines[1].find("no logic") != std::string::npos);
    // Neither is "compiled": nothing here was in the compiled-class table.
    CHECK(lines[0].find("compiled") == std::string::npos);
    CHECK(lines[1].find("compiled") == std::string::npos);
}

TEST_CASE("HorizonWorld: injected app-level WidgetManager persists across clear()")
{
    // The game's GameInstance UI lives in an APP-LEVEL WidgetManager that each
    // world borrows (setWidgetManager). A world clear()/scene switch must NOT drop
    // it — a HUD created in OnInit stays up — whereas a world-OWNED WM clears as
    // before (PIE stop / scene load discard play-created widgets).
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t; t.add(HE::UIWidgetType::Button);
    registerWidget(cm, t);

    // World-owned WM: created in the world, dropped with it.
    {
        HorizonWorld w;
        REQUIRE(w.widgets().createWidget(cm, "mem://w.hasset") != 0);
        CHECK(w.widgets().count() == 1);
        w.clear();
        CHECK(w.widgets().count() == 0);
    }

    // Injected app-level WM: identity preserved, survives the world's clear().
    {
        WidgetManager app;
        HorizonWorld w;
        w.setWidgetManager(&app);
        CHECK(&w.widgets() == &app);
        REQUIRE(w.widgets().createWidget(cm, "mem://w.hasset") != 0);
        CHECK(app.count() == 1);
        w.clear();
        CHECK(&w.widgets() == &app);   // still the same external WM
        CHECK(app.count() == 1);       // app-level UI NOT dropped by the world
    }
}

TEST_CASE("WidgetManager renders every element type")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    for (HE::UIWidgetType ty : HE::uiWidgetTypeRegistry()) t.add(ty);
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countQuads(out) > 0);
    CHECK(countGlyphs(out) > 0);
}

TEST_CASE("WidgetManager button click fires OnClicked -> SetProperty")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));
    const int btn = t.add(HE::UIWidgetType::Button);
    t.find(btn)->setProp("Text", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(*t.find(btn), 0);
    t.find(btn)->pivotX = 0; t.find(btn)->pivotY = 0;
    t.find(btn)->posX = 0; t.find(btn)->posY = 0;
    t.find(btn)->sizeX = 200; t.find(btn)->sizeY = 50;

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 0);

    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true));

    out.clear();
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 2); // "OK"
}

// A Button is a surface and its caption is a child ON it. Clicking the caption
// is clicking the button — the pointer goes to the topmost element, and from
// there the event bubbles UP to the first thing that reacts. Without that, a
// button with a label is a button with a hole in it.
TEST_CASE("A click on a button's child is a click on the button")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::uiSetAnchorPreset(*t.find(btn), 0);
    t.find(btn)->pivotX = 0; t.find(btn)->pivotY = 0;
    t.find(btn)->posX = 0;   t.find(btn)->posY = 0;
    t.find(btn)->sizeX = 200; t.find(btn)->sizeY = 50;
    // The caption, stretched across the whole button and hit-testable — so it
    // really is the element the pointer lands on.
    const int cap = t.add(HE::UIWidgetType::Text);
    t.find(cap)->parentId = btn;
    HE::uiSetAnchorPreset(*t.find(cap), 15);
    t.find(cap)->posX = t.find(cap)->posY = 0.0f;
    t.find(cap)->sizeX = t.find(cap)->sizeY = 0.0f;
    t.find(cap)->hitTestable = true;
    t.find(cap)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(cap)->setProp("AutoSize", HE::UIPropValue::ofBool(false));

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = cap;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // Dead centre of the button, which is dead centre of the caption too.
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true));

    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 2); // "OK" — the button fired
}

// The other half of the same rule: topmost wins, so something drawn OVER a
// button takes the pointer even when it does nothing with it. A menu that
// covers the screen must not be a menu you can click straight through.
TEST_CASE("An element drawn over a button swallows the click")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::uiSetAnchorPreset(*t.find(btn), 0);
    t.find(btn)->pivotX = 0; t.find(btn)->pivotY = 0;
    t.find(btn)->posX = 0;   t.find(btn)->posY = 0;
    t.find(btn)->sizeX = 200; t.find(btn)->sizeY = 50;
    // A sibling added AFTER the button: same depth, so it paints on top of it.
    const int cover = t.add(HE::UIWidgetType::Panel);
    HE::uiSetAnchorPreset(*t.find(cover), 0);
    t.find(cover)->pivotX = 0; t.find(cover)->pivotY = 0;
    t.find(cover)->posX = 0;   t.find(cover)->posY = 0;
    t.find(cover)->sizeX = 200; t.find(cover)->sizeY = 50;

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // The pointer IS over the UI (the panel took it) …
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true));
    // … and the button underneath never heard about it.
    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 0);

    // Turn the cover transparent to the pointer and the button is reachable
    // again — that is what the flag is for.
    wm.clear();
    t.find(cover)->hitTestable = false;
    registerWidget(cm, t, &g);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK(wm.processPointer(1920.0f, 1080.0f, 100.0f, 25.0f, false, true));
    out.clear();
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 2);
}

// A drag belongs to whatever the press landed on, all the way to the release.
// Now that every hit-testable element blocks the pointer, one lying across the
// track would otherwise take it away mid-drag and the handle would stop dead
// under the cursor.
TEST_CASE("A drag is not stolen by something the pointer crosses")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sl = t.add(HE::UIWidgetType::Slider);
    { HE::UIElement& e = *t.find(sl);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 30.0f;
      e.setProp("Value", HE::UIPropValue::ofFloat(0.0f)); }
    // A label lying across the right half of the track, added after the slider
    // so it paints — and hit-tests — on top of it.
    const int over = t.add(HE::UIWidgetType::Text);
    { HE::UIElement& e = *t.find(over);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 100.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 30.0f;
      e.hitTestable = true;
      e.setProp("AutoSize", HE::UIPropValue::ofBool(false)); }
    registerWidget(cm, t);

    WidgetManager wm;
    const int wid = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(wid != 0);

    // Press on the left half (the slider is the topmost there) …
    wm.processPointer(400.0f, 400.0f, 20.0f, 15.0f, true, true);
    // … then drag right, under the label, without letting go.
    wm.processPointer(400.0f, 400.0f, 150.0f, 15.0f, true, true);
    const HE::UIWidgetTree* live = wm.tree(wid);
    REQUIRE(live != nullptr);
    CHECK(live->find(sl)->getProp("Value").f == doctest::Approx(0.75f));
    wm.processPointer(400.0f, 400.0f, 150.0f, 15.0f, false, true);
}

// ── Building the interface while it runs ─────────────────────────────────────
// The one thing the widget system could not do: every element had to exist in
// the designer, so a list of unknown length was N pre-made rows with a ceiling.
TEST_CASE("A widget can be grafted into a running one, and taken out again")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The row, its own asset with its own label — authored once, used N times.
    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    const int label = row.add(HE::UIWidgetType::Text);
    row.find(label)->name = "Label";
    row.find(label)->setProp("Text", HE::UIPropValue::ofString("row"));
    registerWidget(cm, row, nullptr, "mem://row.hasset");

    // The page: a vertical box named "List" and nothing else.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 600.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = page.add(HE::UIWidgetType::VerticalBox);
    {
        HE::UIElement& e = *page.find(box);
        e.name = "List";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 600.0f;
    }
    registerWidget(cm, page, nullptr, "mem://page.hasset");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    const std::size_t bare = wm.tree(id)->elements.size();

    // Three rows, added one at a time.
    std::vector<int> rows;
    for (int i = 0; i < 3; ++i)
    {
        const int child = (int)wm.addChild(cm, id, "List", "mem://row.hasset");
        CHECK(child != 0);
        rows.push_back(child);
    }
    // Each brought its own elements in: the ref it hangs under plus the row.
    CHECK(wm.tree(id)->elements.size() > bare + 3);
    // …and every one of them is its own instance, not three names for one.
    CHECK(rows[0] != rows[1]);
    CHECK(rows[1] != rows[2]);

    // The box stacks them: three rows, three different y positions, in order.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 600.0f, out);
    const int glyphs = countGlyphs(out);
    CHECK(glyphs > 0);          // "row" three times over

    // Out again, by the id the add returned.
    CHECK(wm.removeChild(id, rows[1]));
    CHECK_FALSE(wm.removeChild(id, rows[1]));   // …and only once
    const std::size_t afterOne = wm.tree(id)->elements.size();

    out.clear();
    wm.extract(400.0f, 600.0f, out);
    CHECK(countGlyphs(out) < glyphs);           // one row's text is gone

    // The rest at once.
    CHECK(wm.clearChildren(id, "List") == 2);
    CHECK(wm.tree(id)->elements.size() == bare);
    CHECK(afterOne > bare);
    out.clear();
    wm.extract(400.0f, 600.0f, out);
    CHECK(countGlyphs(out) == 0);
}

TEST_CASE("Grafting refuses what it cannot do, and leaves nothing behind")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree page;
    const int box = page.add(HE::UIWidgetType::VerticalBox);
    page.find(box)->name = "List";
    registerWidget(cm, page, nullptr, "mem://page.hasset");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    const std::size_t bare = wm.tree(id)->elements.size();

    // No such asset, no such element, no such widget — all three answer 0, and
    // none of them may leave an empty slot taking up space in the box.
    CHECK(wm.addChild(cm, id, "List", "mem://missing.hasset") == 0);
    CHECK(wm.addChild(cm, id, "Nope", "mem://page.hasset") == 0);
    CHECK(wm.addChild(cm, 999, "List", "mem://page.hasset") == 0);
    CHECK(wm.tree(id)->elements.size() == bare);

    // A widget that grafts ITSELF is a circle, and the graft guard catches it.
    CHECK(wm.addChild(cm, id, "List", "mem://page.hasset") == 0);
    CHECK(wm.tree(id)->elements.size() == bare);
}

// The designer's containment rule. A Button says yes here, which is what lets a
// caption, an icon and a badge live on the same button.
TEST_CASE("Exactly the container types accept children")
{
    const std::vector<HE::UIWidgetType> containers = {
        HE::UIWidgetType::Panel, HE::UIWidgetType::Button,
        HE::UIWidgetType::VerticalBox, HE::UIWidgetType::HorizontalBox,
        HE::UIWidgetType::ScrollBox, HE::UIWidgetType::WrapBox,
        HE::UIWidgetType::Grid,
        // A Tab Box takes children because its children ARE its pages, and a
        // Splitter because its two are its panes.
        // …and an Accordion because its children are its sections.
        HE::UIWidgetType::TabBox, HE::UIWidgetType::Splitter,
        HE::UIWidgetType::Accordion, HE::UIWidgetType::Carousel,
        // A NamedSlot is a hole: what is in it is its default content. And a
        // WidgetRef takes children because they are what the page puts INTO
        // the component's slots — the graft moves them there.
        HE::UIWidgetType::NamedSlot, HE::UIWidgetType::WidgetRef,
        // …and a SafeArea because keeping its children out of the notch is all it does.
        HE::UIWidgetType::SafeArea };
    for (HE::UIWidgetType ty : HE::uiWidgetTypeRegistry())
    {
        auto e = HE::makeUIElement(ty);
        REQUIRE(e);
        const bool want = std::find(containers.begin(), containers.end(), ty)
                          != containers.end();
        INFO("type ", e->typeName());
        CHECK(e->acceptsChildren() == want);
        // Anything that PLACES its children must obviously also take them —
        // except a ListView, which places rows it MAKES ITSELF from its template.
        // Dropping an element into one in the designer would create something
        // the next sync throws away, so it says no on purpose.
        if (e->laysOutChildren() && ty != HE::UIWidgetType::ListView)
            CHECK(e->acceptsChildren());
    }
}

TEST_CASE("WidgetManager checkbox click toggles its checked visual")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int cb = t.add(HE::UIWidgetType::CheckBox);
    t.find(cb)->setProp("Label", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(*t.find(cb), 0);
    t.find(cb)->pivotX = 0; t.find(cb)->pivotY = 0;
    t.find(cb)->posX = 0; t.find(cb)->posY = 0; t.find(cb)->sizeX = 200; t.find(cb)->sizeY = 28;
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    const int base = countQuads(out);

    wm.processPointer(1920.0f, 1080.0f, 10.0f, 14.0f, true,  true);
    wm.processPointer(1920.0f, 1080.0f, 10.0f, 14.0f, false, true);
    out.clear();
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countQuads(out) == base + 1);
}

TEST_CASE("WidgetManager routes public function calls only")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));

    HorizonCode::Graph g;
    HorizonCode::Node fn; fn.type = NodeType::FunctionEntry; fn.s = "Fill"; fn.access = 0;
    const int fnId = g.addNode(fn);
    HorizonCode::Node priv; priv.type = NodeType::FunctionEntry; priv.s = "Hidden"; priv.access = 1;
    g.addNode(priv);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "ABC";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(fnId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    CHECK(!wm.callFunction(id, "Hidden"));
    CHECK(!wm.callFunction(id, "Nope"));
    CHECK(wm.callFunction(id, "Fill"));

    std::vector<UIRenderObject> out;
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 3); // "ABC"
}

// ═══ Scripting ═══════════════════════════════════════════════════════════════

TEST_CASE("Lua creates, drives and destroys a widget; world.clear() cleans up")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));
    HorizonCode::Graph g;
    HorizonCode::Node fn; fn.type = NodeType::FunctionEntry; fn.s = "Go"; fn.access = 0;
    const int fnId = g.addNode(fn);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "ok";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt; set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(fnId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g, "mem://hud.hasset");

    HorizonWorld world;
    ScriptContext ctx(world);
    ctx.setContentManager(&cm);
    REQUIRE(ctx.loadScript("hud", R"lua(
local M = {}
function M.onBeginPlay(self)
    local w = Engine.UI.Widget.create("mem://hud.hasset")
    -- Creating instantiates; showing is the second step (see createShown above).
    w:show()
    w:setZOrder(3)
    okPub  = w:callFunction("Go")
    okNone = w:callFunction("Missing")
    vis    = w:isVisible()
    wid    = w.id
end
return M
)lua", HE::ScriptLanguage::Lua));
    auto e = world.createEntity("driver");
    const auto inst = ctx.createInstance("hud", e, HE::ScriptLanguage::Lua);
    REQUIRE(inst != ScriptEngine::kInvalidInstance);
    REQUIRE(ctx.callOnStart(inst));

    ScriptEngine& lua = ctx.engine();
    const int w = (int)lua.getGlobalNumber("wid");
    CHECK(w != 0);
    CHECK(world.widgets().isAlive(w));
    CHECK(world.widgets().zOrder(w) == 3);
    CHECK(lua.exec("assert(okPub == true)"));
    CHECK(lua.exec("assert(okNone == false)"));
    CHECK(lua.exec("assert(vis == true)"));

    std::vector<UIRenderObject> out;
    world.widgets().extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 2); // "ok"

    lua.exec("Engine.UI.Widget.create('mem://hud.hasset')");
    CHECK(world.widgets().count() == 2);
    world.clear();
    CHECK(world.widgets().count() == 0);
}

TEST_CASE("Engine.UI.Cursor.setVisible routes through the host-app hook")
{
    bool visible = false; int calls = 0;
    ScriptApi::setCursorHook([&](bool show){ visible = show; ++calls; });

    HorizonWorld world;
    ScriptContext ctx(world);
    REQUIRE(ctx.loadScript("cur", R"lua(
local M = {}
function M.onBeginPlay(self) Engine.UI.Cursor.setVisible(true) end
function M.onTick(self, dt) Engine.UI.Cursor.setVisible(false) end
return M
)lua", HE::ScriptLanguage::Lua));
    auto e = world.createEntity("driver");
    const auto inst = ctx.createInstance("cur", e, HE::ScriptLanguage::Lua);
    REQUIRE(ctx.callOnStart(inst));
    CHECK(visible); CHECK(calls == 1);
    REQUIRE(ctx.callOnUpdate(inst, 0.016f));
    CHECK(!visible); CHECK(calls == 2);

    ScriptApi::setCursorHook(nullptr);
    ScriptApi::setCursorVisible(true);
    CHECK(calls == 2);
}

// ═══ HorizonCode variables ═══════════════════════════════════════════════════

TEST_CASE("HorizonCode variables round-trip through JSON")
{
    HorizonCode::Graph g;
    HorizonCode::Variable a; a.name = "score"; a.type = PinType::Int; a.f[0] = 5.0f;
    HorizonCode::Variable b; b.name = "label"; b.type = PinType::String; b.s = "hi";
    g.variables.push_back(a);
    g.variables.push_back(b);

    HorizonCode::Graph r;
    REQUIRE(HorizonCode::fromJson(HorizonCode::toJson(g), r));
    REQUIRE(r.variables.size() == 2);
    const HorizonCode::Variable* rs = r.findVariable("score");
    REQUIRE(rs);
    CHECK(rs->type == PinType::Int);
    CHECK(rs->f[0] == doctest::Approx(5.0f));
    const HorizonCode::Variable* rl = r.findVariable("label");
    REQUIRE(rl);
    CHECK(rl->type == PinType::String);
    CHECK(rl->s == "hi");
    // Default value helper.
    CHECK(HorizonCode::variableDefaultValue(*rs).i == 5);
    CHECK(HorizonCode::variableDefaultValue(*rl).s == "hi");
}

TEST_CASE("HorizonCode Runner reads/writes variables via the Context")
{
    HorizonCode::Graph g;
    // Event "Set" → SetVariable("x", 42).
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "Set"; ev.elem = 0;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstFloat; lit.f[0] = 42.0f;
    const int litId = g.addNode(lit);
    HorizonCode::Node setv; setv.type = NodeType::SetVariable; setv.s = "x"; setv.propType = PinType::Float;
    const int setId = g.addNode(setv);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2)); // value in

    // Event "Read" → SetProperty(1,"Text", ToString(GetVariable("x"))).
    HorizonCode::Node ev2; ev2.type = NodeType::Event; ev2.s = "Read"; ev2.elem = 0;
    const int ev2Id = g.addNode(ev2);
    HorizonCode::Node getv; getv.type = NodeType::GetVariable; getv.s = "x"; getv.propType = PinType::Float;
    const int getId = g.addNode(getv);
    HorizonCode::Node ts; ts.type = NodeType::ToString;
    const int tsId = g.addNode(ts);
    HorizonCode::Node setp; setp.type = NodeType::SetProperty; setp.elem = 1; setp.s = "Text"; setp.propType = PinType::String;
    const int setpId = g.addNode(setp);
    REQUIRE(g.connect(ev2Id, 0, setpId, 0));
    REQUIRE(g.connect(getId, 0, tsId, 0));
    REQUIRE(g.connect(tsId, 1, setpId, 2)); // ToString: dataIn 0, dataOut 1

    std::unordered_map<std::string, HorizonCode::Value> store;
    std::string written;
    HorizonCode::Context ctx;
    ctx.getVariable = [&](const std::string& v){ auto it = store.find(v); return it != store.end() ? it->second : HorizonCode::Value{}; };
    ctx.setVariable = [&](const std::string& v, const HorizonCode::Value& val){ store[v] = val; };
    ctx.setProperty = [&](int, const std::string&, const HorizonCode::Value& val){ written = val.s; };

    HorizonCode::Runner runner(g, ctx);
    runner.fireEvent("Read", 0);
    CHECK(written == "0");     // unset variable → default 0
    runner.fireEvent("Set", 0);
    runner.fireEvent("Read", 0);
    CHECK(written == "42");
}

TEST_CASE("WidgetManager variables persist across separate function calls")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));

    HorizonCode::Graph g;
    HorizonCode::Variable msg; msg.name = "msg"; msg.type = PinType::String; msg.s = "";
    g.variables.push_back(msg);

    // "SetIt": SetVariable("msg", "hello").
    HorizonCode::Node fn1; fn1.type = NodeType::FunctionEntry; fn1.s = "SetIt"; fn1.access = 0;
    const int fn1Id = g.addNode(fn1);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "hello";
    const int litId = g.addNode(lit);
    HorizonCode::Node sv; sv.type = NodeType::SetVariable; sv.s = "msg"; sv.propType = PinType::String;
    const int svId = g.addNode(sv);
    REQUIRE(g.connect(fn1Id, 0, svId, 0));
    REQUIRE(g.connect(litId, 0, svId, 2));

    // "ShowIt": SetProperty(txt,"Text", GetVariable("msg")).
    HorizonCode::Node fn2; fn2.type = NodeType::FunctionEntry; fn2.s = "ShowIt"; fn2.access = 0;
    const int fn2Id = g.addNode(fn2);
    HorizonCode::Node gv; gv.type = NodeType::GetVariable; gv.s = "msg"; gv.propType = PinType::String;
    const int gvId = g.addNode(gv);
    HorizonCode::Node sp; sp.type = NodeType::SetProperty; sp.elem = txt; sp.s = "Text"; sp.propType = PinType::String;
    const int spId = g.addNode(sp);
    REQUIRE(g.connect(fn2Id, 0, spId, 0));
    REQUIRE(g.connect(gvId, 0, spId, 2));

    registerWidget(cm, t, &g);
    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    std::vector<UIRenderObject> out;
    wm.callFunction(id, "ShowIt");                 // reads the default ""
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 0);

    CHECK(wm.callFunction(id, "SetIt"));           // writes msg = "hello"
    CHECK(wm.callFunction(id, "ShowIt"));          // reads it back in a SEPARATE run
    out.clear();
    wm.extract(1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 5);                  // "hello" persisted across calls
}

// ── Shared base properties (getPropAny/setPropAny/allProperties) ─────────────

TEST_CASE("base properties are gettable and settable on every element type")
{
    using namespace HE;
    for (UIWidgetType t : uiWidgetTypeRegistry())
    {
        auto e = makeUIElement(t);
        REQUIRE(e != nullptr);

        // Visible / Hit Testable round-trip
        e->setPropAny("Visible", UIPropValue::ofBool(false));
        CHECK(!e->getPropAny("Visible").b);
        CHECK(!e->visible);
        e->setPropAny("Hit Testable", UIPropValue::ofBool(false));
        CHECK(!e->getPropAny("Hit Testable").b);
        CHECK(!e->hitTestable);

        // Position / Size / Layer
        e->setPropAny("Position", UIPropValue::ofVec2({ 11.0f, 22.0f }));
        CHECK(e->posX == doctest::Approx(11.0f));
        CHECK(e->posY == doctest::Approx(22.0f));
        e->setPropAny("Size", UIPropValue::ofVec2({ 200.0f, 40.0f }));
        CHECK(e->getPropAny("Size").v2.x == doctest::Approx(200.0f));
        e->setPropAny("Layer", UIPropValue::ofInt(7));
        CHECK(e->getPropAny("Layer").i == 7);

        // Hover Cursor: valid index sticks, out-of-range falls back to Default
        e->setPropAny("Hover Cursor", UIPropValue::ofInt((int)UICursor::Hand));
        CHECK(e->hoverCursor == UICursor::Hand);
        e->setPropAny("Hover Cursor", UIPropValue::ofInt(999));
        CHECK(e->hoverCursor == UICursor::Default);

        // Base names must be listed by allProperties (after the type's own)
        const auto all = e->allProperties();
        auto has = [&](const char* n) {
            for (const auto& pd : all) if (pd.name == n) return true;
            return false;
        };
        CHECK(has("Visible"));
        CHECK(has("Hit Testable"));
        CHECK(has("Position"));
        CHECK(has("Size"));
        CHECK(has("Layer"));
        CHECK(has("Hover Cursor"));
        CHECK(has("Material") == e->hasMaterialSlot());

        // Type-specific props still route through the Any accessors
        for (const auto& pd : e->properties())
            CHECK(e->getPropAny(pd.name).type == e->getProp(pd.name).type);
    }
}

TEST_CASE("Material/Font base properties round-trip as strings")
{
    using namespace HE;
    auto e = makeUIElement(UIWidgetType::Image);   // has a material slot
    e->setPropAny("Material", UIPropValue::ofString("Content/M.hasset"));
    CHECK(e->getPropAny("Material").s == "Content/M.hasset");
    CHECK(e->material == "Content/M.hasset");
    e->setPropAny("Font", UIPropValue::ofString("Content/F.hasset"));
    CHECK(e->getPropAny("Font").s == "Content/F.hasset");
    CHECK(e->font == "Content/F.hasset");

    // Font is enumerated only for text-bearing types. A Button is no longer one
    // of them: its caption is a child element, and that child carries the font.
    auto hasFont = [](const UIElement& el) {
        for (const auto& pd : el.allProperties()) if (pd.name == "Font") return true;
        return false;
    };
    CHECK(hasFont(*makeUIElement(UIWidgetType::Text)));
    CHECK(!hasFont(*makeUIElement(UIWidgetType::Panel)));
    CHECK(!hasFont(*makeUIElement(UIWidgetType::Button)));
}

// ── Rich text markup ─────────────────────────────────────────────────────────
// This is a FILE FORMAT: what a saved label means must not shift under it. The
// rules for everything malformed are therefore assertions and not implementation
// details — and there is only one of them, which is why they all fit here.

TEST_CASE("Rich text: the tags, and what they leave behind")
{
    const HE::UIRichText r = HE::uiParseRichText(
        "Hello <color=#ff8800>world</>, read the <link=terms>terms</>.");
    // The tags are gone from the text: what a person reads is what is left.
    CHECK(r.text == "Hello world, read the terms.");
    CHECK(r.hasLinks);
    // The runs cover it exactly once, in order, with no gaps and no empties.
    REQUIRE(r.runs.size() >= 3);
    std::size_t at = 0;
    for (const HE::UITextRun& run : r.runs)
    {
        CHECK(run.begin == at);
        CHECK(run.end > run.begin);
        at = run.end;
    }
    CHECK(at == r.text.size());
    // …and each says what it is.
    auto runAt = [&](const char* needle) {
        const std::size_t pos = r.text.find(needle);
        REQUIRE(pos != std::string::npos);
        for (const HE::UITextRun& run : r.runs)
            if (pos >= run.begin && pos < run.end) return run;
        return HE::UITextRun{};
    };
    CHECK(runAt("world").color == "#ff8800");
    CHECK(runAt("terms").link == "terms");
    CHECK(runAt("Hello").color.empty());
    CHECK(runAt("Hello").link.empty());
}

TEST_CASE("Rich text: nesting is a stack, and a plain label is one run")
{
    const HE::UIRichText r = HE::uiParseRichText("<link=x><color=#ff0000>a</>b</>");
    CHECK(r.text == "ab");
    REQUIRE(r.runs.size() == 2);
    // "a" carries both, "b" only the one still open. That is what a stack means,
    // and anyone who has written markup expects exactly this.
    CHECK(r.runs[0].link == "x");
    CHECK(r.runs[0].color == "#ff0000");
    CHECK(r.runs[1].link == "x");
    CHECK(r.runs[1].color.empty());

    // A label with no markup is ONE run over the whole string — that is what
    // lets every consumer treat plain and rich text with the same code.
    const HE::UIRichText plain = HE::uiParseRichText("just words");
    CHECK(plain.text == "just words");
    REQUIRE(plain.runs.size() == 1);
    CHECK_FALSE(plain.hasLinks);
    CHECK(plain.runs[0].sizeScale == doctest::Approx(1.0f));

    // An empty string has no runs and no text, and nothing downstream may crash
    // on that — it is what a freshly added Text holds before anyone types.
    CHECK(HE::uiParseRichText("").runs.empty());
}

TEST_CASE("Rich text: a tag that is not fully understood IS text")
{
    // The whole malformed-input contract, one rule, every case. The alternative
    // is a table of special cases nobody can remember, and a label that silently
    // loses characters somebody meant to see.
    struct Case { const char* markup; const char* text; };
    const Case cases[] = {
        { "a <unknown=1>b",      "a <unknown=1>b" },   // unknown name
        { "a <color=nope>b",     "a <color=nope>b" },  // the value is not a colour
        { "a <color=#ff00>b",    "a <color=#ff00>b" }, // …nor is a short hex
        { "a <color>b",          "a <color>b" },       // no value at all
        { "a <=red>b",           "a <=red>b" },        // no name at all
        { "a </>b",              "a </>b" },           // closes nothing
        { "a <color=#ff0000 b",  "a <color=#ff0000 b" },// never closed with '>'
        { "5 << 6",              "5 < 6" },            // the escape, the one way in
    };
    for (const Case& c : cases)
        CHECK_MESSAGE(HE::uiParseRichText(c.markup).text == c.text, c.markup);

    // …and an unclosed tag runs to the end rather than dropping the text after it.
    const HE::UIRichText open = HE::uiParseRichText("plain <color=#00ff00>green");
    CHECK(open.text == "plain green");
    REQUIRE(open.runs.size() == 2);
    CHECK(open.runs[1].color == "#00ff00");
}

TEST_CASE("Rich text: size is a SCALE, and colours parse the way the tag promised")
{
    const HE::UIRichText r = HE::uiParseRichText("a<size=2.5>big</>");
    REQUIRE(r.runs.size() == 2);
    CHECK(r.runs[0].sizeScale == doctest::Approx(1.0f));
    CHECK(r.runs[1].sizeScale == doctest::Approx(2.5f));

    glm::vec4 c{};
    REQUIRE(HE::uiParseRichColor("#ff8800", c));
    CHECK(c.r == doctest::Approx(1.0f));
    CHECK(c.g == doctest::Approx(0.533f).epsilon(0.01));
    CHECK(c.b == doctest::Approx(0.0f));
    CHECK(c.a == doctest::Approx(1.0f));       // no alpha given = opaque
    REQUIRE(HE::uiParseRichColor("#00000080", c));
    CHECK(c.a == doctest::Approx(0.502f).epsilon(0.01));
    CHECK_FALSE(HE::uiParseRichColor("#gg0000", c));
    CHECK_FALSE(HE::uiParseRichColor("ff8800", c));    // '#' is not optional
}

TEST_CASE("Rich text: one layout, and plain text lands exactly where it always did")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    const glm::vec2 pos{ 10.0f, 20.0f }, size{ 300.0f, 80.0f };
    HE::UITextLayout opts;

    // The claim that makes this safe to switch on: with one size throughout, the
    // rich path's mixed-size arithmetic has to collapse to the plain path's
    // formula. If it does not, turning Rich Text on moves every label a little,
    // which is the kind of change nobody can attribute later.
    std::vector<UIRenderObject> plain;
    HE::emitUITextGlyphs(f, 0, "Hello world", pos, size, 24.0f,
                         glm::vec4(1.0f), 0, opts, plain);
    const HE::UIRichText rt = HE::uiParseRichText("Hello world");
    const HE::UIRichLayout lay = HE::uiLayoutRichText(f, rt, pos, size, 24.0f, opts);
    std::vector<UIRenderObject> rich;
    HE::uiEmitRichText(f, 0, rt, lay, glm::vec4(1.0f), 0, rich);
    REQUIRE(rich.size() == plain.size());
    for (std::size_t i = 0; i < rich.size(); ++i)
    {
        CHECK(rich[i].position.x == doctest::Approx(plain[i].position.x));
        CHECK(rich[i].position.y == doctest::Approx(plain[i].position.y));
        CHECK(rich[i].size.x == doctest::Approx(plain[i].size.x));
    }
}

TEST_CASE("Rich text: a bigger word sits ON the line, not above it")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    HE::UITextLayout opts;
    const HE::UIRichText rt = HE::uiParseRichText("small <size=2>BIG</> small");
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 600.0f, 100.0f }, 20.0f, opts);
    REQUIRE(lay.pieces.size() >= 3);
    // Every piece of one line shares one baseline. Without that the big word
    // floats and the line reads as two lines badly overlapping — the single
    // most visible way mixed-size text goes wrong.
    const float base = lay.pieces[0].baseline;
    bool sawBig = false;
    for (const HE::UIRichPiece& pc : lay.pieces)
    {
        CHECK(pc.baseline == doctest::Approx(base));
        if (pc.sizePx > 30.0f) sawBig = true;
    }
    CHECK(sawBig);                       // the <size=2> run really is bigger
    // …and the line is as tall as its tallest run, so the block does not clip it.
    CHECK(lay.size.y >= 40.0f);
    // The pieces run left to right without gaps or overlaps.
    for (std::size_t i = 1; i < lay.pieces.size(); ++i)
        if (lay.pieces[i].line == lay.pieces[i - 1].line)
            CHECK(lay.pieces[i].x ==
                  doctest::Approx(lay.pieces[i - 1].x + lay.pieces[i - 1].width));
}

TEST_CASE("Rich text: wrapping breaks inside a run, and the link comes with it")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    HE::UITextLayout opts; opts.wrap = true;
    const HE::UIRichText rt =
        HE::uiParseRichText("<link=go>one two three four five six seven</>");
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 120.0f, 200.0f }, 18.0f, opts);
    REQUIRE(!lay.pieces.empty());
    int lastLine = 0;
    for (const HE::UIRichPiece& pc : lay.pieces) lastLine = std::max(lastLine, pc.line);
    CHECK(lastLine > 0);                       // it really did wrap
    // No line runs past the rect, which is what wrapping is for.
    for (const HE::UIRichPiece& pc : lay.pieces)
        CHECK(pc.x + pc.width <= doctest::Approx(120.0f).epsilon(0.02));
    // …and the link survives the break: it is clickable on every line it covers.
    for (const HE::UIRichPiece& pc : lay.pieces)
        CHECK(HE::uiRichLinkAt(rt, lay, pc.x + pc.width * 0.5f,
                               pc.top + pc.height * 0.5f) == "go");
}

TEST_CASE("Rich text: the hit test answers where the link is DRAWN, and nowhere else")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    HE::UITextLayout opts;
    const HE::UIRichText rt = HE::uiParseRichText("plain <link=terms>terms</> plain");
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 20.0f, opts);

    const HE::UIRichPiece* link = nullptr;
    for (const HE::UIRichPiece& pc : lay.pieces)
        if (pc.run < rt.runs.size() && rt.runs[pc.run].link == "terms") link = &pc;
    REQUIRE(link != nullptr);
    const float cy = link->top + link->height * 0.5f;
    CHECK(HE::uiRichLinkAt(rt, lay, link->x + link->width * 0.5f, cy) == "terms");
    // Just outside it on either side is the plain text around it, which is not
    // a link — a link you can click next to is worse than one you cannot click.
    CHECK(HE::uiRichLinkAt(rt, lay, link->x - 2.0f, cy).empty());
    CHECK(HE::uiRichLinkAt(rt, lay, link->x + link->width + 2.0f, cy).empty());
    // …and above/below the line it is on.
    CHECK(HE::uiRichLinkAt(rt, lay, link->x + 1.0f, link->top - 5.0f).empty());
    CHECK(HE::uiRichLinkAt(rt, lay, link->x + 1.0f, link->top + link->height + 5.0f).empty());
}

TEST_CASE("Rich text: a label is inert until its markup says otherwise")
{
    HE::UIText t;
    t.text = "plain <link=go>go</> plain";
    // Off: markup is not read at all, so there is nothing to click and the
    // '<' is a '<'. This is what every label written before today means.
    CHECK_FALSE(t.richText);
    CHECK_FALSE(t.interactive());
    // …and it DRAWS the markup as the characters it is, which is the promise
    // that matters: a label written before today may hold a '<' that means a
    // '<'. (parsed() would strip the tags either way — it is simply not asked
    // while the flag is off, and asserting on it would test the wrong thing.)
    {
        const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 40.0f };
        std::vector<UIRenderObject> drawn, literal;
        t.render(px, {}, {}, 1.0f, drawn);
        HE::UITextLayout o; o.alignH = t.alignH; o.alignV = t.alignV;
        HE::emitUITextGlyphs(HE::sharedUIFont(), 0, t.text, { px.x, px.y },
                             { px.w, px.h }, t.fontSize, t.color, t.layer, o, literal);
        CHECK(drawn.size() == literal.size());
    }

    // On, with a link: clickable.
    t.richText = true;
    CHECK(t.interactive());

    // On, without a link: still inert. A rich label that merely has a colour in
    // it must not swallow the clicks meant for whatever is behind it, which is
    // why the flag alone is not the question.
    t.text = "just <color=#ff0000>red</>";
    CHECK_FALSE(t.interactive());

    // The parse follows the text rather than being cached once — the text is set
    // from six places and a stale cache is a label showing the last thing
    // somebody typed.
    t.text = "<link=a>a</>";
    CHECK(t.interactive());
}

TEST_CASE("Rich text: what a label is sized for is what it SHOWS")
{
    HE::UIText plain, rich;
    plain.autoSize = rich.autoSize = true;
    plain.wordWrap = rich.wordWrap = false;
    plain.fontSize = rich.fontSize = 20.0f;
    // The same words, one written as markup. Sized for the tags, the rich one
    // would come out much wider than the words it shows.
    plain.text = "Hello world";
    rich.text  = "Hello <color=#ff8800>world</>";
    rich.richText = true;
    plain.applyAutoSize(0.0f);
    rich.applyAutoSize(0.0f);
    CHECK(rich.sizeX == doctest::Approx(plain.sizeX).epsilon(0.02));

    // …and a bigger run really does ask for more room.
    HE::UIText big;
    big.autoSize = true; big.richText = true; big.fontSize = 20.0f;
    big.text = "Hello <size=2>world</>";
    big.applyAutoSize(0.0f);
    CHECK(big.sizeX > plain.sizeX);
    CHECK(big.sizeY > plain.sizeY);
}

TEST_CASE("Rich text: clicking a link fires with its id, clicking the words beside it fires nothing")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = t.add(HE::UIWidgetType::Text);
    {
        auto* e = dynamic_cast<HE::UIText*>(t.find(label));
        e->name = "Label";
        e->richText = true;
        e->autoSize = false;
        e->fontSize = 20.0f;
        e->setProp("Text", HE::UIPropValue::ofString("plain <link=terms>terms</> tail"));
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 400.0f; e->sizeY = 60.0f;
    }
    // What the graph does with it: write the id it was handed into a variable.
    HorizonCode::Graph g;
    HorizonCode::Variable v; v.name = "clicked"; v.type = PinType::String;
    g.variables.push_back(v);
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnLinkClicked";
    ev.elem = label; ev.hasArg = true; ev.propType = PinType::String;
    const int evId = g.addNode(ev);
    HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "clicked";
    set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(evId, 1, setId, 2));
    registerWidget(cm, t, &g);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);

    // Where the link actually IS, asked of the same layout the draw uses.
    const auto* live = dynamic_cast<const HE::UIText*>(wm.tree(id)->find(label));
    REQUIRE(live);
    const HE::UIRichLayout lay = HE::uiLayoutRichText(
        HE::sharedUIFont(), live->parsed(), { 0.0f, 0.0f }, { 400.0f, 60.0f },
        20.0f, [&]{ HE::UITextLayout o; o.alignH = live->alignH;
                    o.alignV = live->alignV; o.wrap = live->wordWrap; return o; }());
    const HE::UIRichPiece* link = nullptr;
    for (const HE::UIRichPiece& pc : lay.pieces)
        if (pc.run < live->parsed().runs.size() &&
            live->parsed().runs[pc.run].link == "terms") link = &pc;
    REQUIRE(link != nullptr);
    const float lx = link->x + link->width * 0.5f;
    const float ly = link->top + link->height * 0.5f;

    auto clickAt = [&](float x, float y) {
        wm.processPointer(400.0f, 200.0f, x, y, true,  true);
        wm.processPointer(400.0f, 200.0f, x, y, false, true);
        return rt.getVariable(inst, "clicked").s;
    };
    CHECK(clickAt(lx, ly) == "terms");

    // The plain words before it are not a button, and a label that fired for
    // them would make every sentence a click target.
    rt.setVariable(inst, "clicked", HorizonCode::Value::ofString(""));
    CHECK(clickAt(2.0f, ly).empty());

    // …and the pointer says so before the click does: hand on the link, plain
    // arrow beside it.
    wm.processPointer(400.0f, 200.0f, lx, ly, false, true);
    CHECK(wm.hoverCursor() == HE::UICursor::Hand);
    wm.processPointer(400.0f, 200.0f, 2.0f, ly, false, true);
    CHECK(wm.hoverCursor() != HE::UICursor::Hand);
}

// ── A label somebody may select in (plan B6, the rest) ───────────────────────

TEST_CASE("Selectable label: off is off, and off is what every existing label is")
{
    HE::UIText t;
    t.text = "Hello world";
    CHECK_FALSE(t.selectable);
    CHECK_FALSE(t.selectionEnabled());
    // Not interactive: a caption on a button must not eat the press meant for
    // the button, and a heading must not take the keyboard focus.
    CHECK_FALSE(t.interactive());
    // …and it has no rows to select in, so nothing downstream can act as if it
    // did.
    CHECK(t.selectRows({ 0.0f, 0.0f, 400.0f, 40.0f }, 1.0f).empty());

    // The file it saves is the file it always saved: neither key is written.
    nlohmann::json j;
    t.writeJson(j);
    CHECK_FALSE(j.contains("selectable"));
    CHECK_FALSE(j.contains("selectionColor"));

    // On, it is interactive — and that is the ONLY thing the flag changes about
    // what a label is.
    t.selectable = true;
    CHECK(t.selectionEnabled());
    CHECK(t.interactive());
    nlohmann::json j2;
    t.writeJson(j2);
    CHECK(j2.value("selectable", false));
    HE::UIText back;
    back.readJson(j2);
    CHECK(back.selectable);
    CHECK(back.selectionColor.r == doctest::Approx(t.selectionColor.r));

    // Rich text WINS. Markup lays out in runs of several sizes and a hit test
    // over those is a different problem; half-built it would highlight one word
    // and copy another.
    t.richText = true;
    CHECK(t.selectable);            // the flag is still what the author set
    CHECK_FALSE(t.selectionEnabled());
    CHECK(t.selectRows({ 0.0f, 0.0f, 400.0f, 40.0f }, 1.0f).empty());
}

TEST_CASE("Selectable label: the rows the glyphs are drawn from are the rows the caret is found in")
{
    REQUIRE(HE::sharedUIFont().ok);
    HE::UIText t;
    t.selectable = true;
    t.autoSize   = false;
    t.fontSize   = 20.0f;
    t.alignV     = 0;                  // top, so row 0 starts at the rect's top
    t.text = "one two three four five six seven eight nine";
    t.wordWrap = true;
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 160.0f, 200.0f };

    const std::vector<HE::UITextSelectRow> rows = t.selectRows(px, 1.0f);
    REQUIRE(rows.size() > 1);          // it really did wrap
    // The rows partition the text: no gap and no overlap, and the last one ends
    // at the end. A split that lost a byte is a word you cannot select.
    CHECK(rows.front().begin == 0);
    CHECK(rows.back().end == t.text.size());
    for (size_t i = 1; i < rows.size(); ++i)
        CHECK(rows[i].begin == rows[i - 1].next);

    // Aiming at the middle of a character on row 1 lands INSIDE row 1 — the
    // whole point of one split: with two, the caret would come from a row the
    // glyphs were never drawn on.
    const HE::UITextSelectRow& r1 = rows[1];
    const float midY = r1.top + t.fontSize * 0.5f;
    const size_t at = t.caretAtPoint(px, 1.0f, r1.x + 1.0f, midY);
    CHECK(at >= r1.begin);
    CHECK(at <= r1.end);

    // Far left of a row is its start, far right its end.
    CHECK(t.caretAtPoint(px, 1.0f, -50.0f, midY) == r1.begin);
    CHECK(t.caretAtPoint(px, 1.0f, 1000.0f, midY) == r1.end);
    // Above the first row lands on it, below the last on that one: dragging off
    // the edge of a paragraph must not drop the selection.
    CHECK(t.caretAtPoint(px, 1.0f, -50.0f, -500.0f) == rows.front().begin);
    CHECK(t.caretAtPoint(px, 1.0f, 1000.0f, 5000.0f) == rows.back().end);
}

TEST_CASE("Selectable label: a centred label is hit where it is drawn, not where it would start")
{
    REQUIRE(HE::sharedUIFont().ok);
    // The trap alignment brings: the glyphs of a centred or right-aligned label
    // do not begin at the rect's left edge, so a hit test that assumed they did
    // would answer several characters out on every label that is not left-aligned.
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 40.0f };
    for (int align : { 0, 1, 2 })
    {
        HE::UIText t;
        t.selectable = true;
        t.autoSize   = false;
        t.fontSize   = 20.0f;
        t.alignH     = align;
        t.text       = "abcdef";
        const std::vector<HE::UITextSelectRow> rows = t.selectRows(px, 1.0f);
        REQUIRE(rows.size() == 1);
        const float y = rows[0].top + 1.0f;
        // Left of the glyphs is offset 0 whatever the alignment, and one pixel
        // into them is still 0 — the midpoint rule.
        CHECK(t.caretAtPoint(px, 1.0f, rows[0].x - 5.0f, y) == 0u);
        // Past the last glyph is the end of the text, and the x that means
        // "past" moves with the alignment. Asking at the rect's right edge is
        // what a right-aligned label would fail if x were ignored.
        CHECK(t.caretAtPoint(px, 1.0f, rows[0].x + rows[0].width + 5.0f, y) == t.text.size());
        // A centred label really is centred: its glyphs start away from 0.
        if (align == 1) CHECK(rows[0].x > 1.0f);
        if (align == 2) CHECK(rows[0].x > 1.0f);
        if (align == 0) CHECK(rows[0].x == doctest::Approx(0.0f));
    }
}

TEST_CASE("Selectable label: drawing it is drawing the same glyphs, plus a selection behind them")
{
    REQUIRE(HE::sharedUIFont().ok);
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 60.0f };
    HE::UIText plain, sel;
    for (HE::UIText* t : { &plain, &sel })
    {
        t->autoSize = false; t->fontSize = 20.0f;
        t->text = "Hello world";
    }
    sel.selectable = true;

    std::vector<UIRenderObject> a, b;
    plain.render(px, {}, {}, 1.0f, a);
    sel.render(px, {}, {}, 1.0f, b);
    // Same glyphs in the same places: the row path exists to agree with the
    // block path, not to move the text.
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i)
    {
        CHECK(a[i].position.x == doctest::Approx(b[i].position.x));
        CHECK(a[i].position.y == doctest::Approx(b[i].position.y));
    }

    // With something selected there is one quad more, and it is BEHIND the
    // glyphs — a highlight drawn over the words is a highlight that hides them.
    sel.selAnchor = 0; sel.caret = 5;
    HE::UIElementRenderState focused; focused.focused = true;
    std::vector<UIRenderObject> c;
    sel.render(px, focused, {}, 1.0f, c);
    CHECK(c.size() == b.size() + 1);
    CHECK(c.front().type != 2);          // the quad, before any glyph
    CHECK(c.front().color.a == doctest::Approx(sel.selectionColor.a));

    // …and NOT while the focus is somewhere else. A paragraph somebody selected
    // in and then clicked away from would otherwise stay highlighted for the
    // rest of the run, and two of them at once would claim the reader has two
    // selections. The offsets survive, so coming back finds what was left.
    std::vector<UIRenderObject> d;
    sel.render(px, {}, {}, 1.0f, d);
    CHECK(d.size() == b.size());
    CHECK(sel.hasSelection());
}

TEST_CASE("Selectable label: the hit test holds up when the canvas is not 1:1")
{
    REQUIRE(HE::sharedUIFont().ok);
    // Every other case here runs at scale 1, and step 20 found real bugs in
    // exactly this gap: the glyphs are laid out at the scaled size and a hit
    // test that measured at the authored one lands several characters short.
    HE::UIText t;
    t.selectable = true; t.autoSize = false; t.fontSize = 20.0f; t.alignH = 1;
    t.text = "alpha beta";

    for (float scale : { 1.0f, 2.0f, 0.75f })
    {
        // The rect arrives in PIXELS, so it scales with everything else.
        const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f * scale, 40.0f * scale };
        const std::vector<HE::UITextSelectRow> rows = t.selectRows(px, scale);
        REQUIRE(rows.size() == 1);
        const float y = rows[0].top + t.fontSize * scale * 0.5f;
        // The whole run, from in front of the first glyph to past the last.
        CHECK(t.caretAtPoint(px, scale, rows[0].x - 4.0f, y) == 0u);
        CHECK(t.caretAtPoint(px, scale, rows[0].x + rows[0].width + 4.0f, y) == t.text.size());
        // …and the boundary between the two words is where the words meet,
        // whatever the scale: measured, not assumed.
        const float mid = rows[0].x + t.caretXInRow({ 0, t.text.size(), t.text.size(), true }, 5);
        CHECK(t.caretAtPoint(px, scale, mid + 1.0f, y) == 5u);
        // The row really did grow with the scale, or the check above proves
        // nothing about scaling.
        CHECK(rows[0].width == doctest::Approx(t.fontSize * scale * 0.5f * 10.0f).epsilon(0.6));
    }
}

TEST_CASE("Selectable label: a multi-line selection is one run, not several unrelated ones")
{
    REQUIRE(HE::sharedUIFont().ok);
    HE::UIText t;
    t.selectable = true; t.autoSize = false; t.fontSize = 18.0f; t.alignV = 0;
    t.text = "first\n\nthird";
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 120.0f };
    const std::vector<HE::UITextSelectRow> rows = t.selectRows(px, 1.0f);
    REQUIRE(rows.size() == 3);           // the blank line in the middle is a row

    t.selAnchor = 0; t.caret = t.text.size();
    HE::UIElementRenderState focused; focused.focused = true;
    std::vector<UIRenderObject> out;
    t.render(px, focused, {}, 1.0f, out);
    int quads = 0;
    for (const UIRenderObject& o : out) if (o.type != 2) ++quads;
    // One per row INCLUDING the empty one: a selected blank line drawn as
    // nothing makes a run read as two.
    CHECK(quads == 3);
}

TEST_CASE("Selectable label: a trailing newline does not push the text half a line up")
{
    REQUIRE(HE::sharedUIFont().ok);
    // layoutUITextLines drops exactly one trailing empty line, because an empty
    // last row is half the block's height. The row split has to drop the same
    // one, or ticking Selectable would move a centred label.
    HE::UIText a, b;
    for (HE::UIText* t : { &a, &b })
    { t->selectable = true; t->autoSize = false; t->fontSize = 18.0f; }
    a.text = "Option 2";
    b.text = "Option 2\n";
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 300.0f, 60.0f };
    CHECK(a.selectRows(px, 1.0f).size() == 1);
    CHECK(b.selectRows(px, 1.0f).size() == 1);
    CHECK(a.selectRows(px, 1.0f)[0].top == doctest::Approx(b.selectRows(px, 1.0f)[0].top));
    // …but a DELIBERATE blank line survives: only one is dropped.
    HE::UIText c;
    c.selectable = true; c.autoSize = false; c.fontSize = 18.0f;
    c.text = "a\n\n";
    CHECK(c.selectRows(px, 1.0f).size() == 2);
}

TEST_CASE("Selectable label: what a reader selects with the pointer is what lands in the clipboard")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = t.add(HE::UIWidgetType::Text);
    {
        auto* e = dynamic_cast<HE::UIText*>(t.find(label));
        e->name = "Label"; e->selectable = true; e->autoSize = false;
        e->fontSize = 20.0f; e->alignV = 0;
        e->setProp("Text", HE::UIPropValue::ofString("alpha beta gamma"));
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 400.0f; e->sizeY = 60.0f;
    }
    registerWidget(cm, t);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto* live = dynamic_cast<const HE::UIText*>(wm.tree(id)->find(label));
    REQUIRE(live);

    // Where the row actually is, asked of the same list the draw uses.
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 60.0f };
    const std::vector<HE::UITextSelectRow> rows = live->selectRows(px, 1.0f);
    REQUIRE(rows.size() == 1);
    const float y = rows[0].top + live->fontSize * 0.5f;
    const float xEnd = rows[0].x + rows[0].width;

    // Press at the start, drag to the end: that is a selection, and it is what
    // a copy would take.
    wm.processPointer(400.0f, 200.0f, rows[0].x, y, true, true);
    CHECK(wm.isSelectingText());
    CHECK(wm.focusedElement() == label);
    // …and NOT "editing": a label has nothing to type into, and a host that
    // routed every key here would let it swallow Return.
    CHECK_FALSE(wm.isEditingText());
    wm.processPointer(400.0f, 200.0f, xEnd, y, true, true);
    wm.processPointer(400.0f, 200.0f, xEnd, y, false, true);
    CHECK(wm.focusedSelection() == "alpha beta gamma");

    // The pointer says so before the press does.
    wm.processPointer(400.0f, 200.0f, rows[0].x + 5.0f, y, false, true);
    CHECK(wm.hoverCursor() == HE::UICursor::Text);

    // A double-click takes the word under it, not the line.
    wm.processPointer(400.0f, 200.0f, rows[0].x + 2.0f, y, true, true);
    wm.processPointer(400.0f, 200.0f, rows[0].x + 2.0f, y, false, true);
    CHECK(wm.selectWordAtPointer(400.0f, 200.0f, rows[0].x + 2.0f, y));
    CHECK(wm.focusedSelection() == "alpha");

    // Ctrl+A takes all of it; the caret keys move without changing a character.
    CHECK(wm.selectAllFocused());
    CHECK(wm.focusedSelection() == "alpha beta gamma");
    CHECK(wm.editFocusedText(WidgetManager::TextEdit::Home, false));
    CHECK(wm.focusedSelection().empty());
    CHECK(wm.editFocusedText(WidgetManager::TextEdit::WordRight, true));
    CHECK(wm.focusedSelection() == "alpha");
    CHECK(wm.editFocusedText(WidgetManager::TextEdit::End, true));
    CHECK(wm.focusedSelection() == "alpha beta gamma");
    // The text itself never moved.
    CHECK(live->text == "alpha beta gamma");
    // …and nothing that would edit it answers at all.
    CHECK_FALSE(wm.editFocusedText(WidgetManager::TextEdit::Delete, false));
    CHECK_FALSE(wm.deleteFocusedSelection());
    CHECK(live->text == "alpha beta gamma");
}

TEST_CASE("Selectable label: static text is not on the Tab route")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 300.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto place = [&](int id, float y, float h)
    {
        HE::UIElement* e = t.find(id);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = y; e->sizeX = 380.0f; e->sizeY = h;
    };
    const int f1 = t.add(HE::UIWidgetType::TextInput);
    place(f1, 0.0f, 30.0f);
    const int para = t.add(HE::UIWidgetType::Text);
    {
        auto* e = dynamic_cast<HE::UIText*>(t.find(para));
        e->selectable = true; e->autoSize = false;
        e->setProp("Text", HE::UIPropValue::ofString("a paragraph between two fields"));
        place(para, 40.0f, 40.0f);
    }
    const int f2 = t.add(HE::UIWidgetType::TextInput);
    place(f2, 90.0f, 30.0f);
    registerWidget(cm, t);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Tab walks the two FIELDS and steps over the paragraph — no toolkit puts
    // static text in a form's tab order, and paying a Tab per paragraph is what
    // makes a keyboard user give up on a page.
    REQUIRE(wm.setFocus(id, f1));
    CHECK(wm.focusNext(false, 400.0f, 300.0f));
    CHECK(wm.focusedElement() == f2);

    // …and so do the ARROW keys, which matters more than Tab does. A focused
    // label swallows them to move its own caret, so landing on one with Down
    // would be landing somewhere only Tab gets you out of again.
    REQUIRE(wm.setFocus(id, f1));
    CHECK(wm.navigate(WidgetManager::NavDir::Down, 400.0f, 300.0f));
    CHECK(wm.focusedElement() == f2);

    // But it is still reachable — by a click, and by setFocus, which is the
    // difference between "not on the route" and "not focusable".
    CHECK(wm.setFocus(id, para));
    CHECK(wm.isSelectingText());
    // …and Tab from there goes on to the next field rather than back to the top.
    CHECK(wm.focusNext(false, 400.0f, 300.0f));
    CHECK(wm.focusedElement() == f2);
}

TEST_CASE("Selectable label: the up arrow keeps the column it left from")
{
    REQUIRE(HE::sharedUIFont().ok);
    HE::UIText t;
    t.selectable = true; t.autoSize = false; t.fontSize = 18.0f; t.alignV = 0;
    t.text = "aaaaaaaaaa\nbb\ncccccccccc";
    // Never drawn: nothing has been measured, so the arrows say so rather than
    // jumping to the start of the row above.
    CHECK(t.rowSizePx == doctest::Approx(0.0f));
    CHECK(t.rowRanges().size() == 3);

    // Drawn once — that is what remembers the width and the size.
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 120.0f };
    std::vector<UIRenderObject> out;
    t.render(px, {}, {}, 1.0f, out);
    CHECK(t.rowSizePx == doctest::Approx(18.0f));

    const std::vector<HE::UITextVisualLine> rows = t.rowRanges();
    REQUIRE(rows.size() == 3);
    // Column eight of row one, down through the SHORT row, and back up: a walk
    // that forgot the column would come back at the end of "bb" instead.
    const float col = t.caretXInRow(rows[0], 8);
    CHECK(t.byteAtRowX(rows[2], col) == rows[2].begin + 8);
    // The short row has nowhere near that column and clamps to its own end.
    CHECK(t.byteAtRowX(rows[1], col) == rows[1].end);
}

TEST_CASE("Selectable label: byteAtRowX and caretAtPoint follow the midpoint rule at every column")
{
    REQUIRE(HE::sharedUIFont().ok);
    HE::UIText t;
    t.selectable = true; t.autoSize = false; t.fontSize = 18.0f; t.alignV = 0;
    t.text = "Hello w\xC3\xB6rld \xE6\x97\xA5 end\nsecond row";
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 120.0f };
    std::vector<UIRenderObject> out;
    t.render(px, {}, {}, 1.0f, out);

    const std::vector<HE::UITextVisualLine> rows = t.rowRanges();
    REQUIRE(rows.size() == 2);
    const auto sel = t.selectRows(px, 1.0f, 1.0f);
    REQUIRE(sel.size() == 2);
    for (size_t r = 0; r < rows.size(); ++r)
        for (float x = -2.0f; x < 220.0f; x += 0.5f)
        {
            // The definition: the first boundary whose midpoint with the next
            // one lies beyond x, measured from the row start each time.
            size_t want = rows[r].begin;
            if (x > 0.0f)
            {
                want = rows[r].end;
                for (size_t i = rows[r].begin; i < rows[r].end; )
                {
                    const size_t nx = HE::uiUtf8Next(t.text, i);
                    if (x < (t.caretXInRow(rows[r], i) + t.caretXInRow(rows[r], nx)) * 0.5f)
                    {
                        want = i;
                        break;
                    }
                    i = nx;
                }
            }
            CHECK(t.byteAtRowX(rows[r], x) == want);
            const float y = sel[r].top + 9.0f;
            CHECK(t.caretAtPoint(px, 1.0f, sel[r].x + x, y) == want);
        }
}

// ── Multi-line text ───────────────────────────────────────────────────────────
// emitUITextGlyphs used to lay out strictly one line and DROP every byte < 32,
// so '\n' silently vanished and the whole string ran together.

TEST_CASE("layoutUITextLines splits on newlines")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    const auto lines = HE::layoutUITextLines(f, "one\ntwo\nthree", 20.0f, 0.0f, false);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "one");
    CHECK(lines[1] == "two");
    CHECK(lines[2] == "three");
    // CRLF must not leave a stray carriage return in the run.
    const auto crlf = HE::layoutUITextLines(f, "a\r\nb", 20.0f, 0.0f, false);
    REQUIRE(crlf.size() == 2);
    CHECK(crlf[0] == "a");
    CHECK(crlf[1] == "b");
}

TEST_CASE("layoutUITextLines word-wraps within the width and never overflows")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    const float sizePx = 20.0f, wrapW = 90.0f;
    const auto lines = HE::layoutUITextLines(
        f, "alpha beta gamma delta epsilon", sizePx, wrapW, true);
    CHECK(lines.size() > 1);
    const float scale = sizePx / f.bakePx;
    for (const std::string& l : lines)
    {
        float w = 0.0f;
        for (size_t i = 0; i < l.size(); )
            if (const HE::BakedGlyph* g = f.glyph(HE::uiUtf8Decode(l, i))) w += g->xadvance * scale;
        CHECK(w <= wrapW + 0.01f);
    }
    // Wrapping off leaves the run on one line.
    CHECK(HE::layoutUITextLines(f, "alpha beta gamma delta epsilon",
                                sizePx, wrapW, false).size() == 1);
}

TEST_CASE("layoutUITextLines hard-breaks a word wider than the line")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    const auto lines = HE::layoutUITextLines(f, "supercalifragilistic", 24.0f, 40.0f, true);
    CHECK(lines.size() > 1);
    // Every character survives the break (no glyphs dropped).
    std::string joined;
    for (const std::string& l : lines) joined += l;
    CHECK(joined == "supercalifragilistic");
}

// ── The atlas beyond ASCII ────────────────────────────────────────────────────
TEST_CASE("A word with umlauts is drawn and measured as the word it is")
{
    // "Größe": six characters, eight bytes. Before the atlas carried Latin-1 the
    // three non-ASCII ones were skipped by BOTH the glyph loop and the width, so
    // the label read "Gre" and everything aligned to it sat too far left.
    const std::string umlaut = "Gr\xc3\xb6\xc3\x9f" "e";     // Größe
    std::vector<UIRenderObject> out;
    HE::emitUITextGlyphs(umlaut, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 22.0f,
                         { 1, 1, 1, 1 }, 0, false, out);
    CHECK(out.size() == 5);

    HE::UITextLayout opts;
    const float wide   = HE::measureUIText(umlaut, 22.0f, 0.0f, opts).x;
    const float narrow = HE::measureUIText("Gre", 22.0f, 0.0f, opts).x;
    CHECK(wide > narrow);
    // Width and glyphs have to agree, or the caret lands beside the character.
    float advances = 0.0f;
    const HE::BakedUIFont& f = HE::sharedUIFont();
    for (size_t i = 0; i < umlaut.size(); )
        if (const HE::BakedGlyph* g = f.glyph(HE::uiUtf8Decode(umlaut, i)))
            advances += g->xadvance * (22.0f / f.bakePx);
    CHECK(advances == doctest::Approx(wide));
}

TEST_CASE("A password field draws its dots")
{
    // The dot is U+2022, three bytes, none of them ASCII. With an ASCII-only
    // atlas the field drew NOTHING and measured zero, so the caret could not
    // move either — a login screen with no visible input and no test that said so.
    HE::UITextInput ti;
    ti.text     = "abc";
    ti.password = true;
    std::vector<UIRenderObject> out;
    ti.render({ 0.0f, 0.0f, 200.0f, 30.0f }, {}, HE::UUID{}, 1.0f, out);
    int glyphs = 0;
    for (const UIRenderObject& o : out) if (o.type == 2) ++glyphs;
    CHECK(glyphs == 3);
    CHECK(ti.caretAtPoint(200.0f, 15.0f, 1.0f) == 3);   // click past the end → after the last
}

TEST_CASE("A character the atlas does not carry costs nothing, and costs it once")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    // U+4E00 is outside every baked range; the font's own missing glyph must not
    // stand in for it, because a box would claim the character was drawn.
    HE::uiUseSystemFonts(false);   // a machine that has Chinese would draw it (uiGlyphFor)
    CHECK(f.glyph(0x4E00) == nullptr);
    HE::UITextLayout opts;
    const float withCjk = HE::measureUIText("a\xE4\xB8\x80" "b", 20.0f, 0.0f, opts).x;
    const float without = HE::measureUIText("ab", 20.0f, 0.0f, opts).x;
    CHECK(withCjk == doctest::Approx(without));
    HE::uiUseSystemFonts(true);
}

TEST_CASE("Wrapping breaks between characters, never inside one")
{
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    // One long word of two-byte characters, hard-broken because it cannot fit.
    std::string word;
    for (int i = 0; i < 20; ++i) word += "\xc3\xa4";      // ä
    const auto lines = HE::layoutUITextLines(f, word, 24.0f, 40.0f, true);
    CHECK(lines.size() > 1);
    std::string joined;
    for (const std::string& l : lines)
    {
        // Every line is whole characters: walking it by codepoint has to land
        // exactly on its end. Half an ä is not a narrow ä, it is nothing at all.
        size_t i = 0;
        while (i < l.size()) i = HE::uiUtf8Next(l, i);
        CHECK(i == l.size());
        CHECK(l.size() % 2 == 0);
        joined += l;
    }
    CHECK(joined == word);
}

TEST_CASE("Rich text measures a character once, not once per byte")
{
    // The rich path walks bytes to know which run a character belongs to, so it
    // is the one most easily made to count a two-byte character twice: the
    // second byte of an ä is 0xA4, which the Latin-1 range now carries a glyph
    // for. Stepping by byte would draw it AND add its width.
    const HE::BakedUIFont& f = HE::sharedUIFont();
    REQUIRE(f.ok);
    const std::string s = "\xc3\xa4\xc3\xa4";              // ää
    const HE::UIRichText rt = HE::uiParseRichText(s);
    HE::UITextLayout opts;
    const HE::UIRichLayout rl =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 22.0f, opts);
    // The same two characters through the plain path, which is the reference the
    // whole rich layout is held to.
    const float plain = HE::measureUIText(s, 22.0f, 0.0f, opts).x;
    CHECK(rl.size.x == doctest::Approx(plain));
    // …and the pieces the layout hands the renderer are that same width: the
    // block and the piece are measured by two loops, and the day they disagree
    // is the day a coloured run is drawn wider than the text under it.
    float pieces = 0.0f;
    for (const HE::UIRichPiece& p : rl.pieces) pieces += p.width;
    CHECK(pieces == doctest::Approx(plain));

    std::vector<UIRenderObject> out;
    HE::uiEmitRichText(f, 0, rt, rl, { 1, 1, 1, 1 }, 0, out);
    CHECK(out.size() == 2);
}

TEST_CASE("<b> is a scope like every other, and closes like every other")
{
    const HE::UIRichText rt = HE::uiParseRichText("plain <b>bold</> plain");
    CHECK(rt.text == "plain bold plain");
    REQUIRE(rt.runs.size() == 3);
    CHECK(rt.runs[0].face == HE::UIFontFace::Base);
    CHECK(rt.runs[1].face == HE::UIFontFace::Bold);
    CHECK(rt.runs[2].face == HE::UIFontFace::Base);

    // It nests with the others rather than beside them: a bold link stays a link.
    const HE::UIRichText both = HE::uiParseRichText("<link=x>see <b>this</></>");
    REQUIRE(both.runs.size() == 2);
    CHECK(both.runs[1].face == HE::UIFontFace::Bold);
    CHECK(both.runs[1].link == "x");

    // And the format's one rule still holds: a tag that is not understood is
    // text, so a `<bb>` in a sentence is a `<bb>`.
    CHECK(HE::uiParseRichText("a<bb>c").text == "a<bb>c");
}

TEST_CASE("With bold as the base weight, <b> is a visible no-op")
{
    // The engine's default weight IS bold, and there is nothing bolder. Saying so
    // by drawing the same atlas is the honest answer; the alternative is a second
    // atlas holding identical glyphs and a tag that pretends to do something.
    //
    // The weight is per PROCESS, and ctest gives this file one of its own. Run
    // the binary by hand with test_ui_font_weight.cpp in the same run and that
    // file may have got there first, so step aside rather than report its choice
    // as this file's failure.
    if (!HE::uiFontWeightBold())
    {
        MESSAGE("this process was baked regular — the no-op only exists with bold as the base");
        return;
    }
    CHECK(HE::uiEngineFaceKey(HE::UIFontFace::Bold) == 0u);

    const HE::BakedUIFont& f = HE::sharedUIFont();
    const HE::UIRichText rt = HE::uiParseRichText("a<b>a</>a");
    HE::UITextLayout opts;
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 24.0f, opts);
    REQUIRE(lay.pieces.size() == 3);
    CHECK(lay.pieces[1].width == doctest::Approx(lay.pieces[0].width));
    std::vector<UIRenderObject> out;
    HE::uiEmitRichText(f, 0, rt, lay, { 1, 1, 1, 1 }, 0, out);
    REQUIRE(out.size() == 3);
    CHECK(out[1].fontAtlasKey == out[0].fontAtlasKey);
}

TEST_CASE("An icon is a name, and a name the font does not have is text")
{
    CHECK(HE::uiIconCodepoint("home") == 0xE88A);
    CHECK(HE::uiIconCodepoint("settings") == 0xE8B8);
    CHECK(HE::uiIconCodepoint("no_such_icon") == 0u);
    CHECK(HE::uiIconCount() > 2000);

    // The tag INSERTS a character rather than colouring the next ones, which is
    // what makes it the only self-contained tag in the format.
    const HE::UIRichText rt = HE::uiParseRichText("a<icon=home>b");
    REQUIRE(rt.runs.size() == 3);
    CHECK(rt.runs[1].face == HE::UIFontFace::Icon);
    CHECK(rt.text.size() == 5);                       // 'a' + three bytes + 'b'
    std::size_t at = rt.runs[1].begin;
    CHECK(HE::uiUtf8Decode(rt.text, at) == 0xE88A);
    CHECK(at == rt.runs[1].end);                      // exactly one character

    // A misspelled name falls under the format's one rule, like every other tag
    // that is not fully understood: it is the text somebody typed.
    CHECK(HE::uiParseRichText("a<icon=hmoe>b").text == "a<icon=hmoe>b");
}

TEST_CASE("An icon is drawn from its own atlas, measured at its own bake size")
{
    const HE::BakedUIFont& base = HE::sharedUIFont();
    const std::uint32_t iconKey = HE::uiEngineFaceKey(HE::UIFontFace::Icon);
    REQUIRE(iconKey != 0);
    const HE::BakedUIFont* icons = HE::UIFontCache::find(iconKey);
    REQUIRE(icons != nullptr);
    REQUIRE(icons->ok);
    // Its own atlas, at its own size: the icons are baked smaller than the text,
    // which is exactly why the layout has to divide by the FACE's bake size.
    CHECK(icons->bakePx != base.bakePx);
    CHECK(icons->glyph(0xE88A) != nullptr);

    const HE::UIRichText rt = HE::uiParseRichText("<icon=home> Start");
    HE::UITextLayout opts;
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(base, rt, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 24.0f, opts);
    REQUIRE(lay.pieces.size() >= 2);
    CHECK(lay.pieces[0].face == HE::UIFontFace::Icon);
    CHECK(lay.pieces[0].width ==
          doctest::Approx(icons->glyph(0xE88A)->xadvance * (24.0f / icons->bakePx)));
    // Same line, same baseline as the words beside it.
    CHECK(lay.pieces[0].baseline == doctest::Approx(lay.pieces[1].baseline));

    std::vector<UIRenderObject> out;
    HE::uiEmitRichText(base, 0, rt, lay, { 1, 1, 1, 1 }, 0, out);
    REQUIRE(out.size() >= 2);
    CHECK(out[0].fontAtlasKey == iconKey);
    CHECK(out[1].fontAtlasKey == 0u);
}

TEST_CASE("An icon inside a link is part of the link")
{
    // It inherits colour, size and link from where it stands. Anything else would
    // need a rule about which attributes reach an icon and which do not, and
    // nobody would remember that rule.
    const HE::BakedUIFont& f = HE::sharedUIFont();
    const HE::UIRichText rt =
        HE::uiParseRichText("<link=save><color=#ff8800><icon=save> Speichern</></>");
    REQUIRE(rt.hasLinks);
    REQUIRE(rt.runs.size() >= 2);
    CHECK(rt.runs[0].face == HE::UIFontFace::Icon);
    CHECK(rt.runs[0].link == "save");
    CHECK(rt.runs[0].color == "#ff8800");

    HE::UITextLayout opts;
    const HE::UIRichLayout lay =
        HE::uiLayoutRichText(f, rt, { 0.0f, 0.0f }, { 400.0f, 40.0f }, 24.0f, opts);
    REQUIRE_FALSE(lay.pieces.empty());
    const HE::UIRichPiece& icon = lay.pieces[0];
    CHECK(HE::uiRichLinkAt(rt, lay, icon.x + icon.width * 0.5f,
                           icon.top + icon.height * 0.5f) == "save");
}

TEST_CASE("The chosen scripts travel into the exported application")
{
    // The shipped app bakes its own atlas on a machine that never saw the
    // editor, so the answer has to be in project.hcfg — and it rides in the
    // existing flags word, which means no format version moves and an older
    // runtime reads the same file it always did.
    const auto dir = std::filesystem::temp_directory_path() / "he_fontscripts_hcfg";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    ProjectConfig cfg;
    cfg.projectName = "Greek";
    cfg.fontScripts = HE::UIFontScriptGreek | HE::UIFontScriptCyrillic;
    REQUIRE(ProjectConfigLoader::save(dir, cfg));
    ProjectConfig back;
    REQUIRE(ProjectConfigLoader::load(dir, back));
    CHECK(back.fontScripts == (HE::UIFontScriptGreek | HE::UIFontScriptCyrillic));

    // A build written before this existed has the bits clear, and clear is also
    // what it should mean: the base set, which is what it had.
    ProjectConfig plain;
    plain.projectName = "Plain";
    REQUIRE(ProjectConfigLoader::save(dir, plain));
    ProjectConfig plainBack;
    REQUIRE(ProjectConfigLoader::load(dir, plainBack));
    CHECK(plainBack.fontScripts == 0u);
    CHECK(plainBack.allowFiles == false);      // the neighbouring bits are unmoved
    // The weight rides in the same word, negated: absent means bold, which is
    // what a build written before the setting existed drew.
    CHECK(plainBack.fontWeightBold);
    cfg.fontWeightBold = false;
    REQUIRE(ProjectConfigLoader::save(dir, cfg));
    ProjectConfig regular;
    REQUIRE(ProjectConfigLoader::load(dir, regular));
    CHECK_FALSE(regular.fontWeightBold);
    CHECK(regular.fontScripts == (HE::UIFontScriptGreek | HE::UIFontScriptCyrillic));
    std::filesystem::remove_all(dir);
}

TEST_CASE("The scripts are chosen before the first bake, and say so afterwards")
{
    // The backends upload each atlas once per key. A mask that changed after the
    // shared font was baked would leave them holding a texture whose glyphs have
    // moved, so the request is refused rather than half-applied — and the caller
    // can tell, which is what lets the settings page say "after a restart".
    REQUIRE(HE::sharedUIFont().ok);                       // forces the bake
    const std::uint32_t now = HE::uiFontScripts();
    CHECK(HE::uiSetFontScripts(now));                     // asking for what it has
    CHECK_FALSE(HE::uiSetFontScripts(now ^ HE::UIFontScriptGreek));
    CHECK(HE::uiFontScripts() == now);                    // and nothing moved
}

TEST_CASE("emitUITextGlyphs emits both lines of a two-line run")
{
    std::vector<UIRenderObject> one, two;
    HE::emitUITextGlyphs("ab", { 0.0f, 0.0f }, { 200.0f, 60.0f }, 16.0f,
                         { 1, 1, 1, 1 }, 0, false, one);
    HE::emitUITextGlyphs("ab\ncd", { 0.0f, 0.0f }, { 200.0f, 60.0f }, 16.0f,
                         { 1, 1, 1, 1 }, 0, false, two);
    CHECK(one.size() == 2);
    CHECK(two.size() == 4);              // the newline is no longer swallowed
    // The second line sits BELOW the first.
    CHECK(two[2].position.y > two[0].position.y);
    // A single line still lays out exactly where it always did.
    CHECK(two[0].position.y < one[0].position.y);   // block centred → line 1 moves up
}

// ── Auto-size ─────────────────────────────────────────────────────────────────
TEST_CASE("UIText auto-size grows the element with the font size")
{
    HE::UIText t;
    t.text = "Hello";
    t.autoSize = true;
    t.fontSize = 20.0f;
    t.applyAutoSize(t.sizeX);
    const float w20 = t.sizeX, h20 = t.sizeY;
    CHECK(w20 > 0.0f);
    CHECK(h20 > 0.0f);

    t.fontSize = 60.0f;
    t.applyAutoSize(t.sizeX);
    CHECK(t.sizeX > w20);
    CHECK(t.sizeY > h20);

    // More lines → taller, same width class.
    t.text = "Hello\nWorld";
    t.applyAutoSize(t.sizeX);
    CHECK(t.sizeY > 60.0f);

    // Off = the authored box is left alone.
    HE::UIText fixed;
    fixed.autoSize = false;
    fixed.fontSize = 80.0f;
    const float sx = fixed.sizeX, sy = fixed.sizeY;
    fixed.applyAutoSize(fixed.sizeX);
    CHECK(fixed.sizeX == doctest::Approx(sx));
    CHECK(fixed.sizeY == doctest::Approx(sy));
}

TEST_CASE("UIText auto-size with WordWrap keeps the authored width")
{
    HE::UIText t;
    t.text     = "a long sentence that certainly wraps at this width";
    t.autoSize = true;
    t.wordWrap = true;
    t.sizeX    = 120.0f;
    t.fontSize = 18.0f;
    t.applyAutoSize(t.sizeX);
    CHECK(t.sizeX == doctest::Approx(120.0f)); // width is the wrap column
    CHECK(t.sizeY > 18.0f);                    // height grew to hold the lines
}

TEST_CASE("UIText multi-line properties round-trip through JSON")
{
    HE::UIText t;
    t.text = "a\nb"; t.wordWrap = true; t.autoSize = true; t.alignH = 1;
    nlohmann::json j;
    t.writeJson(j);
    HE::UIText r;
    r.readJson(j);
    CHECK(r.text == "a\nb");
    CHECK(r.wordWrap);
    CHECK(r.autoSize);
    CHECK(r.alignH == 1);

    // Pre-auto-size widgets keep their hand-set box (autoSize defaults off).
    nlohmann::json legacy = { { "text", "x" }, { "fontSize", 22.0f } };
    HE::UIText old;
    old.readJson(legacy);
    CHECK(!old.autoSize);
}

// ═══ Tree container semantics ════════════════════════════════════════════════

TEST_CASE("UIWidgetTree never reuses an element id after removeSubtree")
{
    // Same rule as the node graphs (GraphCommon/GraphModel.h): nextId only moves
    // forward, so a stale id can never re-bind to a different element.
    HE::UIWidgetTree t;
    const int a = t.add(HE::UIWidgetType::Panel);
    const int b = t.add(HE::UIWidgetType::Text);
    t.removeSubtree(a);
    t.removeSubtree(b);
    const int c = t.add(HE::UIWidgetType::Image);
    CHECK(c != a);
    CHECK(c != b);
    CHECK(c > b);
}

TEST_CASE("uiWidgetTreeFromJson loads a hand-written OLD-format document")
{
    // The shape uiWidgetTreeToJson writes: pretty dump, element type by NAME,
    // pos/size/pivot as 2-arrays, optional material/font/hitTestable/hoverCursor
    // keys omitted at their defaults. Kept as a literal so refactoring the writer
    // can never quietly redefine what still loads.
    const std::string old =
        R"J({"canvasWidth":1280.0,"canvasHeight":720.0,"nextId":3,)J"
        R"J("elements":[{"id":1,"parent":0,"type":"Panel","name":"Root","pos":[0.0,0.0],)J"
        R"J("size":[400.0,300.0],"pivot":[0.0,0.0],"anchor":0,"layer":0,"visible":true},)J"
        R"J({"id":2,"parent":1,"type":"Text","name":"Label","pos":[10.0,10.0],)J"
        R"J("size":[100.0,24.0],"pivot":[0.0,0.0],"anchor":4,"layer":1,"visible":false,)J"
        R"J("text":"hi"}]})J";

    HE::UIWidgetTree t;
    REQUIRE(HE::uiWidgetTreeFromJson(old, t));
    CHECK(t.canvasWidth == doctest::Approx(1280.0f));
    REQUIRE(t.elements.size() == 2);
    CHECK(t.find(1) != nullptr);
    CHECK(t.find(2)->parentId == 1);
    // The 9-point "anchor" field still reads as the point anchor it named.
    CHECK(HE::uiAnchorLegacyPointOf(*t.find(2)) == 4);
    CHECK(t.find(2)->anchorMinX == doctest::Approx(0.5f));
    CHECK(t.find(2)->anchorMaxY == doctest::Approx(0.5f));
    CHECK(t.find(2)->layer == 1);
    CHECK_FALSE(t.find(2)->visible);
    CHECK(t.find(1)->hitTestable);                             // absent key → default
    CHECK(t.find(1)->hoverCursor == HE::UICursor::Default);    // absent key → default
    CHECK(t.nextId == 3);
    const std::vector<int> kids = t.childrenOf(1);
    REQUIRE(kids.size() == 1);
    CHECK(kids[0] == 2);
}

TEST_CASE("uiWidgetTreeFromJson repairs nextId when a saved id is >= it")
{
    const std::string json =
        R"J({"canvasWidth":1920.0,"canvasHeight":1080.0,"nextId":1,)J"
        R"J("elements":[{"id":9,"parent":0,"type":"Panel","name":"A"}]})J";
    HE::UIWidgetTree t;
    REQUIRE(HE::uiWidgetTreeFromJson(json, t));
    CHECK(t.nextId == 10);
    CHECK(t.add(HE::UIWidgetType::Panel) == 10);
}

// ═══ HorizonCode ⇄ UI property coercion ══════════════════════════════════════

TEST_CASE("uiHcValueToProp follows HorizonCode's coercion rule")
{
    using HCV = HorizonCode::Value;
    // Only Float↔Int↔Bool convert.
    CHECK(HE::uiHcValueToProp(HCV::ofInt(3),      HE::UIPropType::Float).f == doctest::Approx(3.0f));
    CHECK(HE::uiHcValueToProp(HCV::ofBool(true),  HE::UIPropType::Float).f == doctest::Approx(1.0f));
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(2.7f), HE::UIPropType::Int).i == 2);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(0.0f), HE::UIPropType::Bool).b == false);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(0.5f), HE::UIPropType::Bool).b == true);
    // Any other mismatch yields the target's zero.
    CHECK(HE::uiHcValueToProp(HCV::ofString("x"), HE::UIPropType::Float).f == doctest::Approx(0.0f));
}

TEST_CASE("uiHcValueToProp converts every Float/Double/Int/Bool pair, and the target's own raw field otherwise")
{
    using HCV = HorizonCode::Value;
    using T   = HE::UIPropType;
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(2.5),  T::Float).f == 2.5f);
    CHECK(HE::uiHcValueToProp(HCV::ofBool(false),  T::Float).f == 0.0f);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(1.25f), T::Float).f == 1.25f);

    CHECK(HE::uiHcValueToProp(HCV::ofFloat(-2.7f), T::Int).i == -2);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(9.99), T::Int).i == 9);
    CHECK(HE::uiHcValueToProp(HCV::ofBool(true),   T::Int).i == 1);
    CHECK(HE::uiHcValueToProp(HCV::ofInt(-4),      T::Int).i == -4);

    CHECK(HE::uiHcValueToProp(HCV::ofInt(0),       T::Bool).b == false);
    CHECK(HE::uiHcValueToProp(HCV::ofInt(-3),      T::Bool).b == true);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(0.0),  T::Bool).b == false);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(1e-9), T::Bool).b == true);
    CHECK(HE::uiHcValueToProp(HCV::ofBool(true),   T::Bool).b == true);

    CHECK(HE::uiHcValueToProp(HCV::ofString("x"),  T::Int).i == 0);
    CHECK(HE::uiHcValueToProp(HCV::ofString("x"),  T::Bool).b == false);
}

TEST_CASE("uiHcValueToProp saturates a Float or Double that does not fit an Int, and maps NaN to 0")
{
    // A bare (int) cast of these is undefined behaviour.
    using HCV = HorizonCode::Value;
    using T   = HE::UIPropType;
    constexpr int   kMax = std::numeric_limits<int>::max();
    constexpr int   kMin = std::numeric_limits<int>::min();
    constexpr float fNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float fInf = std::numeric_limits<float>::infinity();
    constexpr double dNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double dInf = std::numeric_limits<double>::infinity();

    CHECK(HE::uiHcValueToProp(HCV::ofFloat(fNaN),    T::Int).i == 0);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(fInf),    T::Int).i == kMax);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(-fInf),   T::Int).i == kMin);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(3.0e9f),  T::Int).i == kMax);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(-3.0e9f), T::Int).i == kMin);
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(2147483648.0f), T::Int).i == kMax);

    CHECK(HE::uiHcValueToProp(HCV::ofDouble(dNaN),    T::Int).i == 0);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(dInf),    T::Int).i == kMax);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(-dInf),   T::Int).i == kMin);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(1.0e12),  T::Int).i == kMax);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(-1.0e12), T::Int).i == kMin);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(2147483647.9),  T::Int).i == kMax);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(-2147483648.0), T::Int).i == kMin);

    // Values that fit still truncate toward zero.
    CHECK(HE::uiHcValueToProp(HCV::ofFloat(-0.9f),   T::Int).i == 0);
    CHECK(HE::uiHcValueToProp(HCV::ofDouble(-2147483647.5), T::Int).i == -2147483647);
}

TEST_CASE("uiHcValueToProp passes ARRAYS through uncoerced")
{
    // REGRESSION: arrays are never scalar-coerced (HorizonCode.cpp `coerce`, and
    // hc::coerce* in HorizonCodeGenSupport.h) — the wanted type's RAW field is
    // read. `type` on an array names the ELEMENT type, so cross-converting off it
    // produced garbage: an Int-element array landing on a Float property used to
    // be read as (float)v.i instead of v.f.
    HorizonCode::Value arr;
    arr.isArray = true;
    arr.type    = HorizonCode::PinType::Int;   // element type
    arr.i       = 42;                          // would leak in via the old Int→Float rule
    arr.f       = 1.5f;                        // the raw field a passthrough must read
    arr.items   = { HorizonCode::Value::ofInt(1), HorizonCode::Value::ofInt(2) };

    CHECK(HE::uiHcValueToProp(arr, HE::UIPropType::Float).f == doctest::Approx(1.5f));

    HorizonCode::Value arrF;
    arrF.isArray = true;
    arrF.type    = HorizonCode::PinType::Float;
    arrF.f       = 3.9f;
    arrF.i       = 7;
    arrF.b       = true;
    CHECK(HE::uiHcValueToProp(arrF, HE::UIPropType::Int).i == 7);
    CHECK(HE::uiHcValueToProp(arrF, HE::UIPropType::Bool).b == true);
}

// ═══ Anchors ═════════════════════════════════════════════════════════════════
// An anchor used to be one of nine POINTS: an element hung off it and kept its
// own size, so a menu bar meant to span its parent had to be resized by hand
// every time the parent changed. The anchor is a RECTANGLE now — a point when
// its two corners meet, a whole side when it spans one axis, the whole parent
// when it spans both — and an element anchored to a span grows with it.

namespace
{
    // A tree with one panel, so a child has a parent whose size can change
    // under it. Returns the panel's id.
    int panelTree(HE::UIWidgetTree& t, float w = 400.0f, float h = 300.0f)
    {
        t.canvasWidth = 1000.0f; t.canvasHeight = 800.0f;
        const int p = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& pe = *t.find(p);
        HE::uiSetAnchorPreset(pe, 0);          // top-left point
        pe.pivotX = pe.pivotY = 0.0f;
        pe.posX = 100.0f; pe.posY = 50.0f;
        pe.sizeX = w;     pe.sizeY = h;
        return p;
    }
}

TEST_CASE("uiElementRect: a point anchor lays out exactly as it always did")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);
    const int c = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(c);
    e.parentId = p;
    HE::uiSetAnchorPreset(e, 5);               // middle centre
    e.pivotX = e.pivotY = 0.5f;
    e.posX = 0.0f; e.posY = 0.0f;
    e.sizeX = 100.0f; e.sizeY = 40.0f;

    // Parent spans (100,50)-(500,350); its centre is (300,200).
    const HE::UIWidgetRect r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(250.0f));
    CHECK(r.y == doctest::Approx(180.0f));
    CHECK(r.w == doctest::Approx(100.0f));
    CHECK(r.h == doctest::Approx(40.0f));

    // A point anchor ignores the parent's size: it only moves with the point.
    t.find(p)->sizeX = 800.0f;
    const HE::UIWidgetRect r2 = HE::uiElementRect(t, e);
    CHECK(r2.w == doctest::Approx(100.0f));
    CHECK(r2.x == doctest::Approx(450.0f));
}

TEST_CASE("uiElementRect: an element anchored to a whole side grows with it")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);
    const int c = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& e = *t.find(c);
    e.parentId = p;
    HE::uiSetAnchorPreset(e, 3);               // the parent's whole TOP side
    e.pivotX = e.pivotY = 0.0f;
    HE::uiSetAnchorInsetsX(e, 20.0f, 30.0f);   // 20 in from the left, 30 from the right
    e.posY = 0.0f; e.sizeY = 48.0f;            // the Y axis is still a point

    HE::UIWidgetRect r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(120.0f));     // parent.x + 20
    CHECK(r.w == doctest::Approx(350.0f));     // parent.w - 20 - 30
    CHECK(r.y == doctest::Approx(50.0f));
    CHECK(r.h == doctest::Approx(48.0f));

    // The whole point: widen the parent and the bar follows, margins intact.
    t.find(p)->sizeX = 900.0f;
    r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(120.0f));
    CHECK(r.w == doctest::Approx(850.0f));
    CHECK(r.h == doctest::Approx(48.0f));      // …and nothing happened to Y

    // The insets read back as they were set, whatever the pivot is.
    e.pivotX = 0.3f;
    HE::uiSetAnchorInsetsX(e, 12.0f, 34.0f);
    float left = 0.0f, right = 0.0f;
    HE::uiAnchorInsetsX(e, left, right);
    CHECK(left  == doctest::Approx(12.0f));
    CHECK(right == doctest::Approx(34.0f));
    r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(112.0f));
    CHECK(r.w == doctest::Approx(900.0f - 12.0f - 34.0f));
}

TEST_CASE("uiElementRect: the fill anchor takes the whole available space")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);
    const int c = t.add(HE::UIWidgetType::Image);
    HE::UIElement& e = *t.find(c);
    e.parentId = p;
    HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
    HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
    HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);

    HE::UIWidgetRect r = HE::uiElementRect(t, e);
    const HE::UIWidgetRect pr = HE::uiElementRect(t, *t.find(p));
    CHECK(r.x == doctest::Approx(pr.x));
    CHECK(r.y == doctest::Approx(pr.y));
    CHECK(r.w == doctest::Approx(pr.w));
    CHECK(r.h == doctest::Approx(pr.h));

    // With a margin all round, and through a parent resize.
    HE::uiSetAnchorInsetsX(e, 10.0f, 10.0f);
    HE::uiSetAnchorInsetsY(e, 10.0f, 10.0f);
    t.find(p)->sizeX = 640.0f; t.find(p)->sizeY = 480.0f;
    r = HE::uiElementRect(t, e);
    CHECK(r.w == doctest::Approx(620.0f));
    CHECK(r.h == doctest::Approx(460.0f));

    // A root element fills the CANVAS the same way — "the whole available
    // space" is the canvas for anything not inside a panel.
    const int root = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& re = *t.find(root);
    HE::uiSetAnchorPreset(re, HE::kUIAnchorFill);
    HE::uiSetAnchorInsetsX(re, 0.0f, 0.0f);
    HE::uiSetAnchorInsetsY(re, 0.0f, 0.0f);
    const HE::UIWidgetRect rr = HE::uiElementRect(t, re);
    CHECK(rr.x == doctest::Approx(0.0f));
    CHECK(rr.y == doctest::Approx(0.0f));
    CHECK(rr.w == doctest::Approx(t.canvasWidth));
    CHECK(rr.h == doctest::Approx(t.canvasHeight));
}

TEST_CASE("uiElementRect: a stretched element carries its children along")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);
    const int bar = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& b = *t.find(bar);
    b.parentId = p;
    HE::uiSetAnchorPreset(b, 3);                  // whole top side
    HE::uiSetAnchorInsetsX(b, 0.0f, 0.0f);
    b.pivotY = 0.0f; b.posY = 0.0f; b.sizeY = 60.0f;

    const int btn = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(btn);
    e.parentId = bar;
    HE::uiSetAnchorPreset(e, 6);                  // its parent's top-RIGHT corner
    e.pivotX = 1.0f; e.pivotY = 0.0f;
    e.posX = -10.0f; e.posY = 10.0f;
    e.sizeX = 80.0f; e.sizeY = 30.0f;

    HE::UIWidgetRect r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(410.0f));        // parent right (500) - 10 - 80
    t.find(p)->sizeX = 900.0f;
    r = HE::uiElementRect(t, e);
    CHECK(r.x == doctest::Approx(910.0f));        // the bar grew, the button rode along
}

TEST_CASE("uiAnchorPreset: the sixteen rectangles name themselves")
{
    HE::UIWidgetTree t;
    const int c = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& e = *t.find(c);
    for (int p = 0; p < HE::kUIAnchorPresetCount; ++p)
    {
        HE::uiSetAnchorPreset(e, p);
        CHECK(HE::uiAnchorPresetOf(e) == p);
    }
    // The nine points keep the legacy numbering the "anchor" field spells.
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
        {
            HE::uiSetAnchorPreset(e, row * 4 + col);
            CHECK(HE::uiAnchorLegacyPointOf(e) == row * 3 + col);
        }
    // A span has no 9-point name — and must not be given one.
    HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
    CHECK(HE::uiAnchorLegacyPointOf(e) == -1);
    HE::uiSetAnchorPreset(e, 3);
    CHECK(HE::uiAnchorLegacyPointOf(e) == -1);
    // A rectangle none of them names stays unnamed rather than being rounded
    // to the nearest button.
    e.anchorMinX = 0.2f; e.anchorMaxX = 0.7f;
    CHECK(HE::uiAnchorPresetOf(e) == -1);
    // Out of range is the top-left point, never a crash.
    HE::uiSetAnchorPreset(e, 99);
    CHECK(HE::uiAnchorPresetOf(e) == 0);
}

TEST_CASE("uiReanchorKeepingRect: re-anchoring does not move the element")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);
    const int c = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(c);
    e.parentId = p;
    e.pivotX = 0.25f; e.pivotY = 0.75f;
    e.posX = 40.0f; e.posY = 30.0f;
    e.sizeX = 120.0f; e.sizeY = 32.0f;

    const HE::UIWidgetRect before = HE::uiElementRect(t, e);
    for (int preset = 0; preset < HE::kUIAnchorPresetCount; ++preset)
    {
        HE::uiReanchorKeepingRect(t, e, preset);
        const HE::UIWidgetRect after = HE::uiElementRect(t, e);
        CHECK(after.x == doctest::Approx(before.x));
        CHECK(after.y == doctest::Approx(before.y));
        CHECK(after.w == doctest::Approx(before.w));
        CHECK(after.h == doctest::Approx(before.h));
        CHECK(HE::uiAnchorPresetOf(e) == preset);
    }
    // …and once it is anchored to the whole parent, THEN the parent's size
    // starts to matter.
    HE::uiReanchorKeepingRect(t, e, HE::kUIAnchorFill);
    t.find(p)->sizeX = 800.0f;
    const HE::UIWidgetRect grown = HE::uiElementRect(t, e);
    CHECK(grown.w == doctest::Approx(before.w + 400.0f));
}

TEST_CASE("UIWidgetTree JSON: a span anchor round-trips, a point one stays old-format")
{
    HE::UIWidgetTree t;
    const int a = t.add(HE::UIWidgetType::Panel);
    HE::uiSetAnchorPreset(*t.find(a), 5);            // the middle-centre POINT
    const std::string pointOnly = HE::uiWidgetTreeToJson(t);
    // Nothing new is written for a document of point anchors — an existing
    // asset saves byte-identical to what earlier versions wrote, down to the
    // 9-point number (grid preset 5 is the old anchor 4).
    CHECK(pointOnly.find("anchorMin") == std::string::npos);
    CHECK(pointOnly.find("\"anchor\": 4") != std::string::npos);

    const int b = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& be = *t.find(b);
    HE::uiSetAnchorPreset(be, HE::kUIAnchorFill);
    HE::uiSetAnchorInsetsX(be, 8.0f, 12.0f);
    HE::uiSetAnchorInsetsY(be, 4.0f, 6.0f);

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(HE::uiAnchorPresetOf(*r.find(a)) == 5);
    CHECK(HE::uiAnchorPresetOf(*r.find(b)) == HE::kUIAnchorFill);
    float left = 0.0f, right = 0.0f;
    HE::uiAnchorInsetsX(*r.find(b), left, right);
    CHECK(left  == doctest::Approx(8.0f));
    CHECK(right == doctest::Approx(12.0f));

    // The single-element form collaboration sends carries it too.
    const std::unique_ptr<HE::UIElement> one =
        HE::uiElementFromJson(HE::uiElementToJson(be));
    REQUIRE(one != nullptr);
    CHECK(HE::uiAnchorPresetOf(*one) == HE::kUIAnchorFill);
}

// ═══ Canvas scale modes ══════════════════════════════════════════════════════
// The runtime used to scale the canvas per axis so it always covered the
// viewport exactly — which distorts every element the moment the screen's
// aspect differs from the authored one. Every mode but Stretch scales both axes
// by ONE factor and hands the layout a canvas as large as the screen actually
// is, so nothing is squashed and an edge-anchored element still reaches the
// edge.

TEST_CASE("uiResolveCanvas: Stretch is the old per-axis fit")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    REQUIRE(t.scaleMode == HE::UICanvasScaleMode::Stretch);

    const HE::UIWidgetCanvas c = HE::uiResolveCanvas(t, 2560.0f, 1080.0f);
    CHECK(c.width  == doctest::Approx(1920.0f));   // the canvas IS the authored one
    CHECK(c.height == doctest::Approx(1080.0f));
    CHECK(c.scaleX == doctest::Approx(2560.0f / 1920.0f));
    CHECK(c.scaleY == doctest::Approx(1.0f));
    CHECK(c.scaleX != doctest::Approx(c.scaleY));  // …and that is the distortion
}

TEST_CASE("uiResolveCanvas: the uniform modes never distort")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    const float vw = 2560.0f, vh = 1080.0f;   // 21:9, wider than authored

    t.scaleMode = HE::UICanvasScaleMode::FitInside;
    HE::UIWidgetCanvas c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.scaleX == doctest::Approx(c.scaleY));
    CHECK(c.scaleX == doctest::Approx(1.0f));                 // min(1.333, 1.0)
    CHECK(c.width  == doctest::Approx(2560.0f));              // the canvas GREW sideways
    CHECK(c.height == doctest::Approx(1080.0f));

    t.scaleMode = HE::UICanvasScaleMode::FillOutside;
    c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.scaleX == doctest::Approx(c.scaleY));
    CHECK(c.scaleX == doctest::Approx(2560.0f / 1920.0f));     // max
    CHECK(c.width  == doctest::Approx(1920.0f));
    CHECK(c.height == doctest::Approx(810.0f));               // less canvas vertically

    t.scaleMode = HE::UICanvasScaleMode::MatchWidth;
    c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.width == doctest::Approx(1920.0f));               // authored width fits

    t.scaleMode = HE::UICanvasScaleMode::MatchHeight;
    c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.height == doctest::Approx(1080.0f));              // authored height fits

    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.scaleX == doctest::Approx(1.0f));
    CHECK(c.width  == doctest::Approx(vw));                   // one unit = one pixel
    CHECK(c.height == doctest::Approx(vh));

    // A degenerate viewport resolves to something usable rather than dividing
    // by zero — the editor asks for one every time a panel is dragged shut.
    t.scaleMode = HE::UICanvasScaleMode::FitInside;
    c = HE::uiResolveCanvas(t, 0.0f, 0.0f);
    CHECK(c.scaleX > 0.0f);
    CHECK(c.width  > 0.0f);
}

// ── HiDPI (docs/he-apps-plan.md F2) ─────────────────────────────────────────
// A display at 200% is two things at once, and SDL keeps them apart: the window
// may simply HAVE twice the pixels (macOS Retina, pixel density 2), or it may
// have the same pixels and a content scale of 2 telling the app to draw bigger
// (Windows, X11). SDL_GetWindowDisplayScale is the product, and it is the only
// number a layout needs.
//
// Five of the six modes measure against the viewport, so more pixels is all
// they ever see and the scaling arrives on its own. ConstantPixel is the one
// that has to be told — and it was the one that was wrong on EVERY platform,
// macOS included: "one unit is one pixel" drew a 200% display's UI at half
// size, which is the "ignoring the content scale makes graphics appear tiny"
// case SDL's own README-highdpi warns about.
TEST_CASE("Canvas scale: only ConstantPixel reads the display scale")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    const float vw = 3840.0f, vh = 2160.0f;   // a 4K panel at 200%

    // The five viewport-relative modes are byte-identical either way: they
    // already counted the pixels, and counting the scaling too would double it.
    for (const HE::UICanvasScaleMode m : { HE::UICanvasScaleMode::Stretch,
                                           HE::UICanvasScaleMode::FitInside,
                                           HE::UICanvasScaleMode::FillOutside,
                                           HE::UICanvasScaleMode::MatchWidth,
                                           HE::UICanvasScaleMode::MatchHeight })
    {
        t.scaleMode = m;
        const HE::UIWidgetCanvas a = HE::uiResolveCanvas(t, vw, vh, 1.0f);
        const HE::UIWidgetCanvas b = HE::uiResolveCanvas(t, vw, vh, 2.0f);
        CHECK(a.scaleX == doctest::Approx(b.scaleX));
        CHECK(a.scaleY == doctest::Approx(b.scaleY));
        CHECK(a.width  == doctest::Approx(b.width));
        CHECK(a.height == doctest::Approx(b.height));
    }

    // ConstantPixel: one unit is one DEVICE-INDEPENDENT pixel. At 200% it is
    // worth two real ones, so a 100-unit button covers 200 pixels and keeps the
    // width the author drew instead of shrinking to half of it.
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    HE::UIWidgetCanvas c = HE::uiResolveCanvas(t, vw, vh, 2.0f);
    CHECK(c.scaleX == doctest::Approx(2.0f));
    CHECK(c.scaleY == doctest::Approx(2.0f));
    CHECK(c.width  == doctest::Approx(1920.0f));   // …and the canvas is in DIPs,
    CHECK(c.height == doctest::Approx(1080.0f));   // so anchors still reach the edge

    // Windows' 150% is the common case, not the tidy 2×.
    c = HE::uiResolveCanvas(t, 2880.0f, 1620.0f, 1.5f);
    CHECK(c.scaleX == doctest::Approx(1.5f));
    CHECK(c.width  == doctest::Approx(1920.0f));

    // An unscaled display is what the default argument means, and it has to be
    // exactly what the mode did before any of this existed.
    c = HE::uiResolveCanvas(t, vw, vh);
    CHECK(c.scaleX == doctest::Approx(1.0f));
    CHECK(c.width  == doctest::Approx(vw));

    // A platform that answers 0 (or worse) must not collapse the layout into a
    // single point: the clamp is the difference between a wrong size and a
    // division that takes the canvas with it.
    c = HE::uiResolveCanvas(t, vw, vh, 0.0f);
    CHECK(c.scaleX > 0.0f);
    CHECK(c.width  > 0.0f);
    CHECK(std::isfinite(c.width));
}

TEST_CASE("Canvas scale: an embedded ConstantPixel widget inherits, it does not re-apply")
{
    // A WidgetRef's slot is measured in the HOST's canvas units, not in pixels,
    // so a nested ConstantPixel widget means "unscaled relative to whoever
    // embedded me". The host's own factor already carries the display scale;
    // handing it to the slot as well would apply 200% twice and draw the
    // embedded component at four times its size.
    HE::UIWidgetTree page;
    page.canvasWidth = 1920.0f; page.canvasHeight = 1080.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

    const int refId = page.add(HE::UIWidgetType::WidgetRef);
    auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(refId));
    REQUIRE(r != nullptr);
    HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
    r->posX = 0.0f; r->posY = 0.0f; r->sizeX = 400.0f; r->sizeY = 200.0f;
    r->contentW = 400.0f; r->contentH = 200.0f;
    r->contentMode = HE::UICanvasScaleMode::ConstantPixel;

    const int childId = page.add(HE::UIWidgetType::Button);
    page.find(childId)->parentId = refId;

    const HE::UIWidgetCanvas hostAt2 = HE::uiResolveCanvas(page, 3840.0f, 2160.0f, 2.0f);
    float us = 0.0f, vs = 0.0f;
    HE::uiElementUnitScale(page, *page.find(childId), us, vs, &hostAt2);
    CHECK(us == doctest::Approx(1.0f));   // one sub-unit is one HOST unit…
    CHECK(vs == doctest::Approx(1.0f));
    // …and the host unit is worth two pixels, so the composition is 2, not 4.
    CHECK(us * hostAt2.scaleX == doctest::Approx(2.0f));
}

TEST_CASE("Canvas scale: a square stays square, and the edge stays the edge")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    t.scaleMode = HE::UICanvasScaleMode::FitInside;

    // A square badge in the middle…
    const int badge = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(badge);
      HE::uiSetAnchorPreset(e, 5);
      e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 200.0f; }
    // …and a bar pinned to the whole bottom side.
    const int bar = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(bar);
      HE::uiSetAnchorPreset(e, 11);                  // bottom row, stretched width
      HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
      e.pivotY = 1.0f; e.posY = 0.0f; e.sizeY = 80.0f; }

    const float vw = 2560.0f, vh = 1080.0f;
    const HE::UIWidgetCanvas c = HE::uiResolveCanvas(t, vw, vh);

    const HE::UIWidgetRect b = HE::uiElementRect(t, *t.find(badge), &c);
    CHECK(b.w * c.scaleX == doctest::Approx(b.h * c.scaleY));  // square on screen
    CHECK(b.w * c.scaleX == doctest::Approx(200.0f));          // and its authored size

    const HE::UIWidgetRect r = HE::uiElementRect(t, *t.find(bar), &c);
    CHECK(r.x * c.scaleX == doctest::Approx(0.0f));            // reaches the left edge
    CHECK((r.x + r.w) * c.scaleX == doctest::Approx(vw));      // …and the right one
    CHECK((r.y + r.h) * c.scaleY == doctest::Approx(vh));      // sits on the bottom
    CHECK(r.h * c.scaleY == doctest::Approx(80.0f));           // authored thickness

    // Under Stretch the same bar is just as wide, but the badge is an egg.
    t.scaleMode = HE::UICanvasScaleMode::Stretch;
    const HE::UIWidgetCanvas s = HE::uiResolveCanvas(t, vw, vh);
    const HE::UIWidgetRect bs = HE::uiElementRect(t, *t.find(badge), &s);
    CHECK(bs.w * s.scaleX != doctest::Approx(bs.h * s.scaleY));
}

TEST_CASE("UIWidgetTree JSON: the scale mode survives, Stretch writes nothing")
{
    HE::UIWidgetTree t;
    t.add(HE::UIWidgetType::Panel);
    CHECK(HE::uiWidgetTreeToJson(t).find("scaleMode") == std::string::npos);

    t.scaleMode = HE::UICanvasScaleMode::FitInside;
    const std::string json = HE::uiWidgetTreeToJson(t);
    CHECK(json.find("scaleMode") != std::string::npos);
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(json, r));
    CHECK(r.scaleMode == HE::UICanvasScaleMode::FitInside);

    // A copy carries it (the runtime holds a deep copy per live widget).
    HE::UIWidgetTree copy = t;
    CHECK(copy.scaleMode == HE::UICanvasScaleMode::FitInside);

    // Nonsense in the file reads as the default rather than as an enum that
    // does not exist.
    HE::UIWidgetTree bad;
    REQUIRE(HE::uiWidgetTreeFromJson(
        R"J({"canvasWidth":800.0,"canvasHeight":600.0,"scaleMode":99,"nextId":1,"elements":[]})J", bad));
    CHECK(bad.scaleMode == HE::UICanvasScaleMode::Stretch);
}

TEST_CASE("WidgetManager: the hit test follows the canvas scale mode")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    t.scaleMode = HE::UICanvasScaleMode::FitInside;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(btn);
    e.setProp("Text", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(e, 0);                    // top-left point anchor
    e.pivotX = e.pivotY = 0.0f;
    e.posX = 0.0f; e.posY = 0.0f;
    e.sizeX = 200.0f; e.sizeY = 100.0f;
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // On a 21:9 screen the uniform factor is 1.0, so the button covers exactly
    // its authored 200x100 pixels — a per-axis stretch would have made it 266
    // wide and the point at (240, 50) would have been inside it.
    CHECK(wm.processPointer(2560.0f, 1080.0f, 190.0f, 50.0f, true, true));
    CHECK_FALSE(wm.processPointer(2560.0f, 1080.0f, 240.0f, 50.0f, true, true));
}

// ═══ Texture on a quad ═══════════════════════════════════════════════════════
// An Image element had a tint and a material slot and nothing else, so showing
// a PNG in the UI meant authoring a material graph with a texture node in it.
// The texture slot is the plain path; a material still wins where both are set.

TEST_CASE("UIElement: the texture slot round-trips and reaches the quad")
{
    HE::UIWidgetTree t;
    const int img = t.add(HE::UIWidgetType::Image);
    HE::UIElement& e = *t.find(img);
    CHECK(e.hasTextureSlot());
    CHECK(t.find(t.add(HE::UIWidgetType::Panel))->hasTextureSlot());
    CHECK(t.find(t.add(HE::UIWidgetType::Button))->hasTextureSlot());
    // A text run has no quad to put a picture on.
    CHECK_FALSE(t.find(t.add(HE::UIWidgetType::Text))->hasTextureSlot());

    // Nothing is written while it is empty.
    CHECK(HE::uiWidgetTreeToJson(t).find("texture") == std::string::npos);
    e.texture = "Textures/Logo.hasset";
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.find(img)->texture == "Textures/Logo.hasset");

    // By name, like every other asset slot (HorizonCode, scripts) …
    e.setPropAny("Texture", HE::UIPropValue::ofString("Textures/Other.hasset"));
    CHECK(e.getPropAny("Texture").s == "Textures/Other.hasset");
    // … and it is offered as a property only where the slot exists.
    auto has = [](const HE::UIElement& el, const char* name)
    {
        for (const HE::UIPropDesc& d : el.allProperties()) if (d.name == name) return true;
        return false;
    };
    CHECK(has(e, "Texture"));
    CHECK_FALSE(has(*t.find(4), "Texture"));   // the Text element added above

    // The resolved id is what render() puts on the quad — the path is authoring
    // data, the id is what the backend can bind.
    e.textureAssetId = HE::UUID{ 7, 9 };
    std::vector<UIRenderObject> out;
    e.render({ 0.0f, 0.0f, 64.0f, 64.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].textureAssetId == HE::UUID{ 7, 9 });
    CHECK(out[0].uvMax.x == doctest::Approx(1.0f));   // full source rect
    // v runs the other way on a textured quad: the asset stores its rows
    // bottom-up, so the quad's bottom edge reads v = 0 (test_texture_orientation).
    CHECK(out[0].uvMax.y == doctest::Approx(0.0f));
    // A clone carries both (the runtime renders from a deep copy).
    CHECK(e.clone()->textureAssetId == HE::UUID{ 7, 9 });
    CHECK(e.clone()->texture == "Textures/Other.hasset");
}

TEST_CASE("WidgetManager: an element's texture path is resolved for the draw")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 100.0f; t.canvasHeight = 100.0f;
    const int img = t.add(HE::UIWidgetType::Image);
    { HE::UIElement& e = *t.find(img);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 100.0f;
      // A path that resolves to nothing must leave a NIL id rather than a
      // stale/garbage one — the backend then draws the plain tint.
      e.texture = "Textures/DoesNotExist.hasset"; }
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(100.0f, 100.0f, out);
    REQUIRE(out.size() >= 1);
    CHECK(out[0].textureAssetId == HE::UUID{});
}

// ═══ Layout boxes ════════════════════════════════════════════════════════════
// Everything used to be placed by hand: a menu of five buttons was five sets of
// coordinates, and inserting one meant moving four. A box places its children
// itself — they keep their own size along its axis unless they fill, and they
// span it across.

namespace
{
    // A vertical box at (0,0) 200x400 in a 1000x1000 canvas, plus `n` children
    // of the given height. Returns the box id; children follow it in the tree.
    int boxWithChildren(HE::UIWidgetTree& t, HE::UIWidgetType boxType,
                        int n, float childExtent, float padding, float spacing)
    {
        t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;
        const int box = t.add(boxType);
        HE::UIElement& b = *t.find(box);
        HE::uiSetAnchorPreset(b, 0);
        b.pivotX = b.pivotY = 0.0f;
        b.posX = 0.0f; b.posY = 0.0f; b.sizeX = 200.0f; b.sizeY = 400.0f;
        b.setProp("Padding", HE::UIPropValue::ofFloat(padding));
        b.setProp("Spacing", HE::UIPropValue::ofFloat(spacing));
        for (int i = 0; i < n; ++i)
        {
            const int c = t.add(HE::UIWidgetType::Panel);
            HE::UIElement& e = *t.find(c);
            e.parentId = box;
            e.sizeX = e.sizeY = childExtent;
            // Deliberately absurd anchors and position: a box child must ignore
            // both, and this is what proves it.
            HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
            e.posX = 999.0f; e.posY = -999.0f;
        }
        return box;
    }
}

TEST_CASE("VerticalBox: children stack in order and ignore their own anchors")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 50.0f,
                                    /*padding=*/10.0f, /*spacing=*/5.0f);
    const std::vector<int> kids = t.childrenOf(box);
    REQUIRE(kids.size() == 3);

    for (size_t i = 0; i < kids.size(); ++i)
    {
        const HE::UIWidgetRect r = HE::uiElementRect(t, *t.find(kids[i]));
        CHECK(r.x == doctest::Approx(10.0f));            // padded from the left…
        CHECK(r.w == doctest::Approx(180.0f));           // …and spanning the rest
        CHECK(r.h == doctest::Approx(50.0f));            // its own height
        CHECK(r.y == doctest::Approx(10.0f + static_cast<float>(i) * 55.0f));
    }

    // Hiding one closes the gap instead of leaving a hole.
    t.find(kids[0])->visible = false;
    CHECK(HE::uiElementRect(t, *t.find(kids[1])).y == doctest::Approx(10.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[2])).y == doctest::Approx(65.0f));
}

TEST_CASE("HorizontalBox: the same, along the other axis")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::HorizontalBox, 2, 40.0f,
                                    /*padding=*/0.0f, /*spacing=*/10.0f);
    const std::vector<int> kids = t.childrenOf(box);
    REQUIRE(kids.size() == 2);

    const HE::UIWidgetRect a = HE::uiElementRect(t, *t.find(kids[0]));
    const HE::UIWidgetRect b = HE::uiElementRect(t, *t.find(kids[1]));
    CHECK(a.x == doctest::Approx(0.0f));
    CHECK(a.w == doctest::Approx(40.0f));
    CHECK(a.h == doctest::Approx(400.0f));   // spans the box across the axis
    CHECK(b.x == doctest::Approx(50.0f));    // 40 + spacing
}

// A Spacer is a gap that is an element: nothing on screen, nothing to click,
// and its whole effect is on where its siblings end up.
TEST_CASE("Spacer: it pushes its siblings along and draws nothing")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 2, 50.0f,
                                    /*padding=*/0.0f, /*spacing=*/0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    REQUIRE(kids.size() == 2);
    CHECK(HE::uiElementRect(t, *t.find(kids[1])).y == doctest::Approx(50.0f));

    // Slide a 30-unit spacer in between them.
    const int sp = t.add(HE::UIWidgetType::Spacer);
    { HE::UIElement& e = *t.find(sp);
      e.parentId = box; e.sizeX = e.sizeY = 30.0f; }
    // It is added last, so it lands after both — the second child does not move.
    CHECK(HE::uiElementRect(t, *t.find(kids[1])).y == doctest::Approx(50.0f));
    CHECK(HE::uiElementRect(t, *t.find(sp)).y == doctest::Approx(100.0f));
    CHECK(HE::uiElementRect(t, *t.find(sp)).h == doctest::Approx(30.0f));

    // In a horizontal box the very same element pushes along x instead — the
    // box's axis decides, which is what makes one Spacer type enough.
    t.find(box)->setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
    HE::UIWidgetTree h;
    const int hbox = boxWithChildren(h, HE::UIWidgetType::HorizontalBox, 1, 50.0f, 0.0f, 0.0f);
    const int hsp  = h.add(HE::UIWidgetType::Spacer);
    { HE::UIElement& e = *h.find(hsp); e.parentId = hbox; e.sizeX = e.sizeY = 30.0f; }
    const int after = h.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *h.find(after); e.parentId = hbox; e.sizeX = e.sizeY = 20.0f; }
    CHECK(HE::uiElementRect(h, *h.find(hsp)).x   == doctest::Approx(50.0f));
    CHECK(HE::uiElementRect(h, *h.find(after)).x == doctest::Approx(80.0f));

    // Nothing of it reaches the screen, and nothing of it takes a click.
    auto e = HE::makeUIElement(HE::UIWidgetType::Spacer);
    REQUIRE(e);
    CHECK_FALSE(e->hitTestable);
    CHECK_FALSE(e->interactive());
    CHECK_FALSE(e->hasMaterialSlot());
    CHECK_FALSE(e->hasSurfaceStyle());
    std::vector<UIRenderObject> out;
    e->render({ 0.0f, 0.0f, 40.0f, 40.0f }, HE::UIElementRenderState{}, HE::UUID{}, 1.0f, out);
    CHECK(out.empty());
}

TEST_CASE("Layout box: filling slots share what is left over")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 100.0f,
                                    /*padding=*/0.0f, /*spacing=*/0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    // One fixed 100, two filling 1 and 3 → 300 left, split 75 / 225.
    t.find(kids[1])->slotFill = 1.0f;
    t.find(kids[2])->slotFill = 3.0f;

    const HE::UIWidgetRect a = HE::uiElementRect(t, *t.find(kids[0]));
    const HE::UIWidgetRect b = HE::uiElementRect(t, *t.find(kids[1]));
    const HE::UIWidgetRect c = HE::uiElementRect(t, *t.find(kids[2]));
    CHECK(a.h == doctest::Approx(100.0f));
    CHECK(b.h == doctest::Approx(75.0f));
    CHECK(c.h == doctest::Approx(225.0f));
    CHECK(b.y == doctest::Approx(100.0f));
    CHECK(c.y == doctest::Approx(175.0f));
    // Together they fill the box exactly — no rounding hole at the bottom.
    CHECK(c.y + c.h == doctest::Approx(400.0f));

    // Overfilled: the fixed children already exceed the box, so there is
    // nothing to share and a filling slot collapses instead of going negative.
    t.find(kids[0])->sizeY = 900.0f;
    CHECK(HE::uiElementRect(t, *t.find(kids[1])).h == doctest::Approx(0.0f));
}

// ── Slot alignment and slot margins ──────────────────────────────────────────
// The container decides the slot; the child decides where it sits in it. Fill
// is what every box child did before this existed, so the default has to leave
// the rects above untouched — and it does, the test above is unchanged.

TEST_CASE("Slot align: across a vertical box a child keeps its own width when asked")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 50.0f,
                                    /*padding=*/10.0f, /*spacing=*/0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    // Inner width 180 at x 10; a 50-wide child.
    auto rect = [&](int i){ return HE::uiElementRect(t, *t.find(kids[i])); };

    t.find(kids[0])->slotHAlign = HE::UISlotHAlign::Left;
    t.find(kids[1])->slotHAlign = HE::UISlotHAlign::Center;
    t.find(kids[2])->slotHAlign = HE::UISlotHAlign::Right;
    CHECK(rect(0).x == doctest::Approx(10.0f));   CHECK(rect(0).w == doctest::Approx(50.0f));
    CHECK(rect(1).x == doctest::Approx(75.0f));   CHECK(rect(1).w == doctest::Approx(50.0f));
    CHECK(rect(2).x == doctest::Approx(140.0f));  CHECK(rect(2).w == doctest::Approx(50.0f));
    // Along the axis nothing changed: the box still stacks them.
    CHECK(rect(1).y == doctest::Approx(60.0f));
    CHECK(rect(2).h == doctest::Approx(50.0f));

    // Fill is the old behaviour, byte for byte.
    t.find(kids[0])->slotHAlign = HE::UISlotHAlign::Fill;
    CHECK(rect(0).w == doctest::Approx(180.0f));
}

TEST_CASE("Slot align: along the axis it only matters for a filling child")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 2, 50.0f, 0.0f, 0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    auto rect = [&](int i){ return HE::uiElementRect(t, *t.find(kids[i])); };

    // A fixed child's slot IS its own height, so Bottom moves nothing.
    t.find(kids[0])->slotVAlign = HE::UISlotVAlign::Bottom;
    CHECK(rect(0).y == doctest::Approx(0.0f));
    CHECK(rect(0).h == doctest::Approx(50.0f));

    // A filling child's slot is the 350 left over; Bottom pins its own 50 to
    // the end of that, Center to the middle, Fill takes all of it.
    HE::UIElement& f = *t.find(kids[1]);
    f.slotFill = 1.0f;
    f.slotVAlign = HE::UISlotVAlign::Bottom;
    CHECK(rect(1).y == doctest::Approx(350.0f));
    CHECK(rect(1).h == doctest::Approx(50.0f));
    f.slotVAlign = HE::UISlotVAlign::Center;
    CHECK(rect(1).y == doctest::Approx(50.0f + 150.0f));
    f.slotVAlign = HE::UISlotVAlign::Fill;
    CHECK(rect(1).y == doctest::Approx(50.0f));
    CHECK(rect(1).h == doctest::Approx(350.0f));
}

TEST_CASE("Slot padding: a margin costs the box along its axis and shrinks the child")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 50.0f, 0.0f, 0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    auto rect = [&](int i){ return HE::uiElementRect(t, *t.find(kids[i])); };

    HE::UIElement& a = *t.find(kids[0]);
    a.slotPadLeft = 5.0f; a.slotPadTop = 10.0f; a.slotPadRight = 15.0f; a.slotPadBottom = 20.0f;
    // Inset on all four sides, its own height kept…
    CHECK(rect(0).x == doctest::Approx(5.0f));
    CHECK(rect(0).y == doctest::Approx(10.0f));
    CHECK(rect(0).w == doctest::Approx(200.0f - 5.0f - 15.0f));
    CHECK(rect(0).h == doctest::Approx(50.0f));
    // …and the next child starts after the whole slot, margins included.
    CHECK(rect(1).y == doctest::Approx(50.0f + 10.0f + 20.0f));
    CHECK(rect(2).y == doctest::Approx(130.0f));

    // A filling child's margins are inside its share, not charged to the
    // siblings: two fillers still split the leftover evenly.
    HE::UIElement& b = *t.find(kids[1]);
    HE::UIElement& c = *t.find(kids[2]);
    b.slotFill = c.slotFill = 1.0f;
    c.slotPadTop = 30.0f;
    // 400 - 80 = 320 left, 160 each; c's content is 160 - 30 at 30 down.
    CHECK(rect(1).h == doctest::Approx(160.0f));
    CHECK(rect(2).y == doctest::Approx(80.0f + 160.0f + 30.0f));
    CHECK(rect(2).h == doctest::Approx(130.0f));

    // Size To Content and the scroll box count the same margins the walk does.
    auto* bb = dynamic_cast<HE::UIBoxBase*>(t.find(box));
    REQUIRE(bb != nullptr);
    b.slotFill = c.slotFill = 0.0f;
    bb->sizeToContent = true;
    HE::uiApplyAutoSize(t);
    CHECK(bb->sizeY == doctest::Approx(80.0f + 50.0f + 80.0f));   // 10+50+20, 50, 30+50
    CHECK(bb->sizeX == doctest::Approx(50.0f + 5.0f + 15.0f));     // widest slot across

    HE::UIWidgetTree s;
    const int sbox = boxWithChildren(s, HE::UIWidgetType::ScrollBox, 4, 100.0f, 0.0f, 0.0f);
    s.find(s.childrenOf(sbox)[0])->slotPadBottom = 50.0f;
    HE::uiUpdateScrollExtents(s);
    CHECK(dynamic_cast<HE::UIScrollBox*>(s.find(sbox))->contentExtent == doctest::Approx(450.0f));
}

TEST_CASE("Slot align: a horizontal box mirrors it on the other axis")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::HorizontalBox, 2, 40.0f, 0.0f, 0.0f);
    const std::vector<int> kids = t.childrenOf(box);
    auto rect = [&](int i){ return HE::uiElementRect(t, *t.find(kids[i])); };

    HE::UIElement& a = *t.find(kids[0]);
    a.slotVAlign = HE::UISlotVAlign::Bottom;      // box is 400 tall, child 40
    a.slotPadLeft = 8.0f; a.slotPadRight = 2.0f;
    CHECK(rect(0).y == doctest::Approx(360.0f));
    CHECK(rect(0).h == doctest::Approx(40.0f));
    CHECK(rect(0).x == doctest::Approx(8.0f));
    CHECK(rect(0).w == doctest::Approx(40.0f));
    CHECK(rect(1).x == doctest::Approx(50.0f));   // 8 + 40 + 2
    CHECK(rect(1).h == doctest::Approx(400.0f));  // its own slot still fills
}

TEST_CASE("Slot align: the properties, the clamp, the clone and the file")
{
    HE::UIPanel e;
    // Offered under the shared names, with the enum as a number.
    e.setPropAny("Slot Align H", HE::UIPropValue::ofInt((int)HE::UISlotHAlign::Right));
    e.setPropAny("Slot Align V", HE::UIPropValue::ofInt((int)HE::UISlotVAlign::Center));
    CHECK(e.slotHAlign == HE::UISlotHAlign::Right);
    CHECK(e.getPropAny("Slot Align V").i == (int)HE::UISlotVAlign::Center);
    // Out of range lands on Fill, the value that means "as before".
    e.setPropAny("Slot Align H", HE::UIPropValue::ofInt(99));
    CHECK(e.slotHAlign == HE::UISlotHAlign::Fill);
    // "Slot Padding" writes all four sides, the named rows one each; negative
    // is floored at 0 like every other margin here.
    e.setPropAny("Slot Padding", HE::UIPropValue::ofFloat(7.0f));
    CHECK(e.slotPadLeft == doctest::Approx(7.0f));
    CHECK(e.slotPadBottom == doctest::Approx(7.0f));
    e.setPropAny("Slot Padding Right", HE::UIPropValue::ofFloat(-3.0f));
    CHECK(e.slotPadRight == doctest::Approx(0.0f));
    CHECK(e.getPropAny("Slot Padding Top").f == doctest::Approx(7.0f));

    // The names round-trip, and a name nobody knows reads as Fill.
    for (int i = 0; i < (int)HE::UISlotHAlign::COUNT; ++i)
        CHECK(HE::uiSlotHAlignFromName(HE::uiSlotHAlignName((HE::UISlotHAlign)i)) == (HE::UISlotHAlign)i);
    for (int i = 0; i < (int)HE::UISlotVAlign::COUNT; ++i)
        CHECK(HE::uiSlotVAlignFromName(HE::uiSlotVAlignName((HE::UISlotVAlign)i)) == (HE::UISlotVAlign)i);
    CHECK(HE::uiSlotHAlignFromName("Sideways") == HE::UISlotHAlign::Fill);

    // Through the file, and through a clone.
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& p = *t.find(id);
    p.slotHAlign = HE::UISlotHAlign::Center; p.slotVAlign = HE::UISlotVAlign::Bottom;
    p.slotPadLeft = 1.0f; p.slotPadTop = 2.0f; p.slotPadRight = 3.0f; p.slotPadBottom = 4.0f;
    const std::string json = HE::uiWidgetTreeToJson(t);
    CHECK(json.find("\"slotAlignH\": \"Center\"") != std::string::npos);
    CHECK(json.find("\"slotAlignV\": \"Bottom\"") != std::string::npos);
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(json, r));
    CHECK(r.find(id)->slotHAlign == HE::UISlotHAlign::Center);
    CHECK(r.find(id)->slotVAlign == HE::UISlotVAlign::Bottom);
    CHECK(r.find(id)->slotPadRight == doctest::Approx(3.0f));
    CHECK(r.find(id)->slotPadBottom == doctest::Approx(4.0f));
    auto cl = r.find(id)->clone();
    CHECK(cl->slotVAlign == HE::UISlotVAlign::Bottom);
    CHECK(cl->slotPadTop == doctest::Approx(2.0f));

    // An element that never asked writes none of the keys: every widget
    // authored before this saves byte-identically.
    HE::UIWidgetTree plain;
    plain.add(HE::UIWidgetType::Panel);
    const std::string pj = HE::uiWidgetTreeToJson(plain);
    CHECK(pj.find("slotAlign") == std::string::npos);
    CHECK(pj.find("slotPadding") == std::string::npos);
}

TEST_CASE("Layout box: it follows its own anchors, and its children follow it")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 1, 50.0f, 0.0f, 0.0f);
    // Anchor the box itself to the whole canvas: the box is placed the ordinary
    // way, it is only its CHILDREN that give up their anchors.
    HE::UIElement& b = *t.find(box);
    HE::uiSetAnchorPreset(b, HE::kUIAnchorFill);
    HE::uiSetAnchorInsetsX(b, 100.0f, 100.0f);
    HE::uiSetAnchorInsetsY(b, 0.0f, 0.0f);

    const HE::UIWidgetRect br = HE::uiElementRect(t, b);
    CHECK(br.x == doctest::Approx(100.0f));
    CHECK(br.w == doctest::Approx(800.0f));

    const HE::UIWidgetRect kid = HE::uiElementRect(t, *t.find(t.childrenOf(box)[0]));
    CHECK(kid.x == doctest::Approx(100.0f));
    CHECK(kid.w == doctest::Approx(800.0f));   // rode along with the box
}

TEST_CASE("Layout box: boxes nest, and a box draws nothing itself")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int outer = t.add(HE::UIWidgetType::VerticalBox);
    { HE::UIElement& e = *t.find(outer);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 400.0f;
      e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f)); }
    const int row = t.add(HE::UIWidgetType::HorizontalBox);
    { HE::UIElement& e = *t.find(row);
      e.parentId = outer; e.sizeY = 100.0f;
      e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f)); }
    const int cell = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(cell); e.parentId = row; e.sizeX = 60.0f; }

    const HE::UIWidgetRect r = HE::uiElementRect(t, *t.find(row));
    CHECK(r.h == doctest::Approx(100.0f));
    CHECK(r.w == doctest::Approx(400.0f));
    const HE::UIWidgetRect c = HE::uiElementRect(t, *t.find(cell));
    CHECK(c.w == doctest::Approx(60.0f));
    CHECK(c.h == doctest::Approx(100.0f));     // the row's full height

    // The boxes themselves emit nothing — only the panel does.
    std::vector<UIRenderObject> out;
    t.find(outer)->render({ 0,0,10,10 }, {}, HE::UUID{}, 1.0f, out);
    t.find(row)->render({ 0,0,10,10 }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.empty());
    t.find(cell)->render({ 0,0,10,10 }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.size() == 1);
}

TEST_CASE("Layout box: Size To Content measures the box, Min is the floor")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 50.0f,
                                    /*padding=*/10.0f, /*spacing=*/5.0f);
    auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(box));
    REQUIRE(b != nullptr);
    b->sizeToContent = true;
    b->minSizeX = b->minSizeY = 0.0f;
    // The children are 50x50 each (boxWithChildren makes them square).
    HE::uiApplyAutoSize(t);
    // 3 x 50 + 2 gaps of 5 + 2 x 10 padding.
    CHECK(b->sizeY == doctest::Approx(3 * 50.0f + 2 * 5.0f + 20.0f));
    // Across: the widest child plus the padding.
    CHECK(b->sizeX == doctest::Approx(50.0f + 20.0f));

    // One entry more and it grows; one hidden and it shrinks. That is the point
    // — a menu is not a rectangle a sixth entry falls out of.
    const std::vector<int> kids = t.childrenOf(box);
    t.find(kids[0])->visible = false;
    HE::uiApplyAutoSize(t);
    CHECK(b->sizeY == doctest::Approx(2 * 50.0f + 5.0f + 20.0f));

    // The floor holds.
    b->minSizeY = 400.0f;
    HE::uiApplyAutoSize(t);
    CHECK(b->sizeY == doctest::Approx(400.0f));

    // A filling child measures as nothing on the axis (its size IS the leftover
    // this is computing) but still counts across it.
    b->minSizeY = 0.0f;
    t.find(kids[0])->visible = true;
    t.find(kids[1])->slotFill = 1.0f;
    t.find(kids[1])->sizeX = 200.0f;
    HE::uiApplyAutoSize(t);
    CHECK(b->sizeY == doctest::Approx(2 * 50.0f + 2 * 5.0f + 20.0f));
    CHECK(b->sizeX == doctest::Approx(200.0f + 20.0f));

    // Off again: the authored size is the box's own business once more.
    b->sizeToContent = false;
    b->sizeY = 777.0f;
    HE::uiApplyAutoSize(t);
    CHECK(b->sizeY == doctest::Approx(777.0f));
}

TEST_CASE("Layout box: nested Size To Content measures inside out")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;
    const int outer = t.add(HE::UIWidgetType::VerticalBox);
    { auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(outer));
      b->padding = 0.0f; b->spacing = 0.0f; b->sizeToContent = true; }
    const int inner = t.add(HE::UIWidgetType::VerticalBox);
    { auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(inner));
      b->parentId = outer; b->padding = 0.0f; b->spacing = 0.0f; b->sizeToContent = true; }
    for (int i = 0; i < 2; ++i)
    {
        const int c = t.add(HE::UIWidgetType::Panel);
        t.find(c)->parentId = inner;
        t.find(c)->sizeY = 30.0f;
        t.find(c)->sizeX = 40.0f;
    }

    HE::uiApplyAutoSize(t);
    // The inner box measures its two panels…
    CHECK(t.find(inner)->sizeY == doctest::Approx(60.0f));
    CHECK(t.find(inner)->sizeX == doctest::Approx(40.0f));
    // …and the outer one measures the inner box, in the SAME pass. Measured
    // outside-in it would have been one frame behind.
    CHECK(t.find(outer)->sizeY == doctest::Approx(60.0f));
    CHECK(t.find(outer)->sizeX == doctest::Approx(40.0f));
}

TEST_CASE("Layout box: Size To Content round-trips, off by default")
{
    HE::UIWidgetTree t;
    const int v = t.add(HE::UIWidgetType::VerticalBox);
    auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(v));
    REQUIRE(b != nullptr);
    CHECK_FALSE(b->sizeToContent);
    CHECK(HE::uiWidgetTreeToJson(t).find("sizeToContent") == std::string::npos);

    b->sizeToContent = true;
    b->minSizeX = 120.0f; b->minSizeY = 60.0f;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    auto* back = dynamic_cast<HE::UIBoxBase*>(r.find(v));
    REQUIRE(back != nullptr);
    CHECK(back->sizeToContent);
    CHECK(back->minSizeX == doctest::Approx(120.0f));
    CHECK(back->minSizeY == doctest::Approx(60.0f));
    // By name too — a script can switch it on for a menu that just grew.
    back->setPropAny("Size To Content", HE::UIPropValue::ofBool(false));
    CHECK_FALSE(back->sizeToContent);
    CHECK(back->getPropAny("Min Size").v2.x == doctest::Approx(120.0f));
}

TEST_CASE("Layout box: the new types round-trip by name and carry their slots")
{
    HE::UIWidgetTree t;
    const int v = t.add(HE::UIWidgetType::VerticalBox);
    const int h = t.add(HE::UIWidgetType::HorizontalBox);
    t.find(h)->parentId = v;
    t.find(h)->slotFill = 2.5f;
    t.find(v)->setProp("Padding", HE::UIPropValue::ofFloat(7.0f));
    t.find(v)->setProp("Spacing", HE::UIPropValue::ofFloat(3.0f));

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    REQUIRE(r.find(v) != nullptr);
    CHECK(r.find(v)->type() == HE::UIWidgetType::VerticalBox);
    CHECK(r.find(h)->type() == HE::UIWidgetType::HorizontalBox);
    CHECK(r.find(h)->slotFill == doctest::Approx(2.5f));
    CHECK(r.find(v)->getProp("Padding").f == doctest::Approx(7.0f));
    CHECK(r.find(v)->getProp("Spacing").f == doctest::Approx(3.0f));
    CHECK(r.find(v)->laysOutChildren());
    CHECK(r.find(v)->stacksVertically());
    CHECK_FALSE(r.find(h)->stacksVertically());
    // …and slotFill is reachable by name like every other base property.
    r.find(h)->setPropAny("Slot Fill", HE::UIPropValue::ofFloat(-4.0f));
    CHECK(r.find(h)->slotFill == doctest::Approx(0.0f));   // clamped, never negative
}

TEST_CASE("WidgetManager: a box lays its children out at runtime too")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 200.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 400.0f;
      e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f)); }
    for (int i = 0; i < 2; ++i)
    {
        const int b = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(b);
        e.parentId = box;
        e.setProp("Text", HE::UIPropValue::ofString(""));
        e.sizeY = 100.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    // The second button sits at y 100..200 — that is where the click lands,
    // and nowhere near the (999, -999) its own position claims.
    CHECK(wm.processPointer(200.0f, 400.0f, 100.0f, 150.0f, true, true));
    CHECK_FALSE(wm.processPointer(200.0f, 400.0f, 100.0f, 300.0f, true, true));
}

// ═══ Widget in widget ════════════════════════════════════════════════════════
// A health bar or a settings row had to be copied into every page that wanted
// one. A WidgetRef embeds another asset instead: its tree is grafted in (with
// renumbered ids, so two copies never collide) and its logic runs as its own
// script instance, which is what keeps events going to the right graph.

namespace
{
    // Register a widget asset under a given mem:// path so it can be embedded.
    HE::UUID registerWidgetAs(ContentManager& cm, const std::string& path,
                              const HE::UIWidgetTree& tree,
                              const HorizonCode::Graph* graph = nullptr)
    {
        UIWidgetAsset a;
        a.type = HE::AssetType::Widget;
        a.name = path;
        a.path = path;
        a.treeJson  = HE::uiWidgetTreeToJson(tree);
        a.graphJson = graph ? HorizonCode::toJson(*graph) : std::string();
        return cm.registerWidget(std::move(a));
    }

    // A tiny "row" widget: one button filling a 100x40 canvas.
    HE::UIWidgetTree rowWidget()
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 100.0f; t.canvasHeight = 40.0f;
        const int b = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(b);
        e.setProp("Text", HE::UIPropValue::ofString(""));
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
        return t;
    }
}

TEST_CASE("WidgetRef: the embedded tree is grafted in and laid out in its slot")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://row.hasset", rowWidget());

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 50.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 60.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://row.hasset")); }
    registerWidget(cm, page);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // The button came in and fills the ref element's rect — not the canvas of
    // the widget it was authored in.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    bool found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(200.0f) && o.size.y == doctest::Approx(60.0f) &&
            o.position.x == doctest::Approx(50.0f) && o.position.y == doctest::Approx(100.0f))
            found = true;
    CHECK(found);
    // …and it is clickable there.
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 120.0f, true, true));
    CHECK_FALSE(wm.processPointer(400.0f, 400.0f, 300.0f, 300.0f, true, true));
}

TEST_CASE("WidgetRef: the slot is the embedded widget's screen")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A widget authored on 1000x1000 with a button at an absolute (800, 800):
    // dropped into a 200x200 slot it must be FITTED, not hung inside, or that
    // button would sit four times outside its own frame.
    HE::UIWidgetTree big;
    big.canvasWidth = 1000.0f; big.canvasHeight = 1000.0f;   // Stretch by default
    const int b = big.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *big.find(b);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 800.0f; e.posY = 800.0f; e.sizeX = 100.0f; e.sizeY = 100.0f; }
    registerWidgetAs(cm, "mem://big.hasset", big);

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://big.hasset")); }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // Scaled by 200/1000: the button lands at (160, 160), 20x20 — inside the
    // 200x200 slot, where it belongs.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    bool found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(20.0f) && o.size.y == doctest::Approx(20.0f) &&
            o.position.x == doctest::Approx(160.0f) && o.position.y == doctest::Approx(160.0f))
            found = true;
    CHECK(found);
    // Nothing it emitted leaves the frame.
    for (const UIRenderObject& o : out)
    {
        CHECK(o.position.x >= -0.01f);
        CHECK(o.position.x + o.size.x <= doctest::Approx(200.0f));
        CHECK(o.position.y + o.size.y <= doctest::Approx(200.0f));
    }
    // …and it is clickable where it is drawn.
    CHECK(wm.processPointer(400.0f, 400.0f, 170.0f, 170.0f, true, true));
    CHECK_FALSE(wm.processPointer(400.0f, 400.0f, 850.0f, 850.0f, true, true));

    // Growing the slot scales EVERYTHING in it, not just some of it.
    page.find(ref)->sizeX = 400.0f;
    page.find(ref)->sizeY = 400.0f;
    registerWidget(cm, page);
    WidgetManager wide;
    REQUIRE(createShown(wide, cm, "mem://w.hasset") != 0);
    out.clear();
    wide.extract(400.0f, 400.0f, out);
    found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(40.0f) && o.position.x == doctest::Approx(320.0f))
            found = true;
    CHECK(found);
}

TEST_CASE("WidgetRef: an embedded widget's own scale mode decides")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The same widget, but authored to keep its units: its anchors do the
    // placing inside the slot and nothing is scaled — which is exactly what
    // anchors are for, and what ConstantPixel means.
    HE::UIWidgetTree fixed;
    fixed.canvasWidth = 1000.0f; fixed.canvasHeight = 1000.0f;
    fixed.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int b = fixed.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *fixed.find(b);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 2);                 // top-RIGHT corner
      e.pivotX = 1.0f; e.pivotY = 0.0f;
      e.posX = -10.0f; e.posY = 10.0f; e.sizeX = 80.0f; e.sizeY = 30.0f; }
    registerWidgetAs(cm, "mem://fixed.hasset", fixed);

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 300.0f; e.sizeY = 200.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://fixed.hasset")); }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    // Its own size in pixels, hung on the slot's right edge: 300 - 10 - 80.
    bool found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(80.0f) && o.size.y == doctest::Approx(30.0f) &&
            o.position.x == doctest::Approx(210.0f) && o.position.y == doctest::Approx(10.0f))
            found = true;
    CHECK(found);

    // A wider slot pushes it further out and does NOT stretch it — the anchor
    // does the work, which is the whole point of the mode.
    page.find(ref)->sizeX = 380.0f;
    registerWidget(cm, page);
    WidgetManager wider;
    REQUIRE(createShown(wider, cm, "mem://w.hasset") != 0);
    out.clear();
    wider.extract(400.0f, 400.0f, out);
    found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(80.0f) && o.position.x == doctest::Approx(290.0f))
            found = true;
    CHECK(found);
}

TEST_CASE("WidgetRef: the slot is measured in canvas units, not in pixels")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The page itself is scaled (a bigger screen, or the designer zoomed in).
    // An embedded ConstantPixel widget keeps its units relative to the PAGE and
    // is then carried to the screen by the page's factor — it must not read
    // "one unit is one screen pixel" and come out 1/scale too big.
    HE::UIWidgetTree sub;
    sub.canvasWidth = 1000.0f; sub.canvasHeight = 1000.0f;
    sub.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int b = sub.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *sub.find(b);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 50.0f; }
    registerWidgetAs(cm, "mem://sub.hasset", sub);

    HE::UIWidgetTree page;
    page.canvasWidth = 1000.0f; page.canvasHeight = 1000.0f;
    page.scaleMode = HE::UICanvasScaleMode::MatchWidth;    // a factor of 2 below
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 500.0f; e.sizeY = 500.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://sub.hasset")); }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(2000.0f, 2000.0f, out);       // page scale = 2000/1000 = 2
    REQUIRE_FALSE(out.empty());
    // 100x50 of ITS units = 100x50 page units = 200x100 pixels.
    bool found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(200.0f) && o.size.y == doctest::Approx(100.0f))
            found = true;
    CHECK(found);

    // The same widget authored as Stretch is fitted into the slot instead:
    // 500/1000 → 50x25 page units → 100x50 pixels.
    sub.scaleMode = HE::UICanvasScaleMode::Stretch;
    registerWidgetAs(cm, "mem://sub.hasset", sub);
    registerWidget(cm, page);
    WidgetManager fitted;
    REQUIRE(createShown(fitted, cm, "mem://w.hasset") != 0);
    out.clear();
    fitted.extract(2000.0f, 2000.0f, out);
    found = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(100.0f) && o.size.y == doctest::Approx(50.0f))
            found = true;
    CHECK(found);
}

TEST_CASE("WidgetRef: text inside an embedded widget scales with it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The one part of an element that is not a rectangle: a font size is
    // authored in the widget's own units, so it has to be carried by the same
    // factor its rect is. A checkbox in a half-size slot whose label stayed
    // full size is exactly what this catches.
    HE::UIWidgetTree sub;
    sub.canvasWidth = 1000.0f; sub.canvasHeight = 1000.0f;
    const int txt = sub.add(HE::UIWidgetType::Text);
    { HE::UIElement& e = *sub.find(txt);
      e.setProp("Text", HE::UIPropValue::ofString("Ay"));
      e.setProp("FontSize", HE::UIPropValue::ofFloat(100.0f));
      e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 200.0f; }
    registerWidgetAs(cm, "mem://sub.hasset", sub);

    // Straight up: the same tree as a page of its own, one unit = one pixel.
    HE::UIWidgetTree direct = sub;
    direct.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    registerWidget(cm, direct);
    WidgetManager plain;
    REQUIRE(createShown(plain, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> a;
    plain.extract(1000.0f, 1000.0f, a);
    float glyphH = 0.0f;
    for (const UIRenderObject& o : a) if (o.type == 2) glyphH = std::max(glyphH, o.size.y);
    REQUIRE(glyphH > 0.0f);

    // Embedded into a slot half the size: every glyph must be half as tall.
    HE::UIWidgetTree page;
    page.canvasWidth = 1000.0f; page.canvasHeight = 1000.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 500.0f; e.sizeY = 500.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://sub.hasset")); }
    registerWidget(cm, page);
    WidgetManager embedded;
    REQUIRE(createShown(embedded, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> b;
    embedded.extract(1000.0f, 1000.0f, b);
    float embeddedGlyphH = 0.0f;
    for (const UIRenderObject& o : b)
        if (o.type == 2) embeddedGlyphH = std::max(embeddedGlyphH, o.size.y);
    REQUIRE(embeddedGlyphH > 0.0f);
    CHECK(embeddedGlyphH == doctest::Approx(glyphH * 0.5f).epsilon(0.02));
}

// ═══ Text field editing ══════════════════════════════════════════════════════
// The field could append and backspace, nothing else: no caret, no selection,
// no way to fix a typo in the middle of a name. All of it is byte offsets on
// character boundaries, so an accented letter moves as one thing.

namespace
{
    // A widget with one focused text field, ready to be typed into.
    struct TextFieldFixture
    {
        TempWidgetDir dir;
        ContentManager cm{ dir.path.string() };
        HE::UIWidgetTree authored;
        WidgetManager wm;
        int elem = 0, widget = 0;

        explicit TextFieldFixture(const std::string& initial = "",
                                  int maxLength = 0, bool editable = true,
                                  bool selectable = true)
        {
            authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
            authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
            elem = authored.add(HE::UIWidgetType::TextInput);
            auto* e = dynamic_cast<HE::UITextInput*>(authored.find(elem));
            e->text = initial;
            e->maxLength = maxLength;
            e->editable = editable;
            e->selectable = selectable;
            HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
            e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 400.0f; e->sizeY = 40.0f;
            registerWidget(cm, authored);
            widget = createShown(wm, cm, "mem://w.hasset");
            REQUIRE(widget != 0);
            // Click it to take the focus, at the far right so the caret lands
            // at the end of the text.
            REQUIRE(wm.processPointer(400.0f, 200.0f, 395.0f, 20.0f, true, true));
            wm.processPointer(400.0f, 200.0f, 395.0f, 20.0f, false, true);
            REQUIRE(wm.hasFocusedTextField());
        }
        const HE::UITextInput* field() const
        {
            const HE::UIWidgetTree* t = wm.tree(widget);
            return t ? dynamic_cast<const HE::UITextInput*>(t->find(elem)) : nullptr;
        }
        std::string text() const { const auto* f = field(); return f ? f->text : std::string(); }
        size_t caret() const     { const auto* f = field(); return f ? f->caret : 0; }
        float  scrollPx() const  { const auto* f = field(); return f ? f->scrollPx : 0.0f; }

        // The live field, to switch it to multiline or read its vertical scroll.
        HE::UITextInput* live()
        {
            auto* t = const_cast<HE::UIWidgetTree*>(wm.tree(widget));
            return t ? dynamic_cast<HE::UITextInput*>(t->find(elem)) : nullptr;
        }
    };
}

// ═══ B10: the reader's text size ═════════════════════════════════════════════
// One factor on every authored font size. The whole risk of the feature is that
// it reaches SOME of the places a font size is used: then the glyphs are one
// size and the arithmetic about them another, and the caret lands beside the
// character it was aimed at while everything still looks fine.

TEST_CASE("The text size is clamped where it stops being a text size")
{
    WidgetManager wm;
    CHECK(wm.fontScale() == doctest::Approx(1.0f));   // the default draws what was drawn
    wm.setFontScale(1.25f);
    CHECK(wm.fontScale() == doctest::Approx(1.25f));
    // 0 and negative are not "smaller", they are text that has stopped existing.
    wm.setFontScale(0.0f);
    CHECK(wm.fontScale() == doctest::Approx(1.0f));
    wm.setFontScale(-3.0f);
    CHECK(wm.fontScale() == doctest::Approx(1.0f));
    wm.setFontScale(0.1f);
    CHECK(wm.fontScale() == doctest::Approx(0.5f));
    wm.setFontScale(99.0f);
    CHECK(wm.fontScale() == doctest::Approx(3.0f));
}

TEST_CASE("Auto-size fits the text as DRAWN, not as authored")
{
    // The first of the two quiet breakers: a box that fits at 100 % cuts the
    // label in half at 150 %, and nothing about the picture says why.
    HE::UIText t;
    t.text = "Hello";
    t.autoSize = true;
    t.fontSize = 20.0f;
    t.applyAutoSize(t.sizeX);
    const float w1 = t.sizeX, h1 = t.sizeY;

    t.applyAutoSize(t.sizeX, 1.5f);
    CHECK(t.sizeX > w1);
    CHECK(t.sizeY > h1);
    // …and it is exactly the box a 30 px label gets, because 20 at 150 % IS 30.
    HE::UIText ref;
    ref.text = "Hello";
    ref.autoSize = true;
    ref.fontSize = 30.0f;
    ref.applyAutoSize(ref.sizeX);
    CHECK(t.sizeX == doctest::Approx(ref.sizeX));
    CHECK(t.sizeY == doctest::Approx(ref.sizeY));
}

TEST_CASE("The caret is measured at the size the glyphs were drawn at")
{
    // The second quiet breaker. Wider glyphs mean fewer of them fit under the
    // same click, so the answer has to MOVE — and it has to move to exactly the
    // answer a field with that font size would have given.
    HE::UITextInput ti;
    ti.text     = "abcdefghij";
    ti.fontSize = 20.0f;
    const size_t at100 = ti.caretAtPoint(60.0f, 0.0f, 1.0f);
    const size_t at200 = ti.caretAtPoint(60.0f, 0.0f, 1.0f, 2.0f);
    REQUIRE(at100 > 0);
    CHECK(at200 < at100);

    HE::UITextInput big;
    big.text     = "abcdefghij";
    big.fontSize = 40.0f;
    CHECK(at200 == big.caretAtPoint(60.0f, 0.0f, 1.0f));
}

TEST_CASE("Text field: a click lands on the first boundary whose midpoint it has not passed")
{
    REQUIRE(HE::sharedUIFont().ok);
    const std::string content = "Hello w\xC3\xB6rld \xE6\x97\xA5 end";
    for (bool password : { false, true })
    {
        CAPTURE(password);
        HE::UITextInput ti;
        ti.text = content; ti.fontSize = 18.0f; ti.password = password;
        // What the walk measures: the dots for a password, the text otherwise.
        auto widthOfPrefix = [&](size_t bytes)
        {
            std::string run = content.substr(0, bytes);
            if (password)
            {
                std::string dots;
                for (size_t i = 0; i < run.size(); i = HE::uiUtf8Next(run, i)) dots += "\xE2\x80\xA2";
                run = dots;
            }
            return run.empty() ? 0.0f : HE::measureUIText(run, 18.0f, 0.0f, HE::UITextLayout{}).x;
        };
        for (float x = -2.0f; x < 200.0f; x += 0.5f)
        {
            size_t want = 0;
            if (x > 0.0f)
            {
                want = content.size();
                for (size_t i = 0; i < content.size(); )
                {
                    const size_t next = HE::uiUtf8Next(content, i);
                    if (x < (widthOfPrefix(i) + widthOfPrefix(next)) * 0.5f) { want = i; break; }
                    i = next;
                }
            }
            CHECK(ti.caretAtPoint(x, 0.0f, 1.0f) == want);
        }
    }
}

TEST_CASE("The reader's text size reaches the picture AND the pointer")
{
    // The end-to-end one: through the manager, which is the only place that
    // knows the setting. If the two halves ever disagree, this is what says so.
    auto firstGlyphHeight = [](const std::vector<UIRenderObject>& v)
    {
        for (const UIRenderObject& o : v) if (o.type == 2) return o.size.y;
        return 0.0f;
    };

    TextFieldFixture f("abcdefghij");
    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);
    const float h100 = firstGlyphHeight(out);
    REQUIRE(h100 > 0.0f);
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 60.0f, 20.0f));
    const size_t caret100 = f.caret();
    REQUIRE(caret100 > 0);

    f.wm.setFontScale(1.5f);
    out.clear();
    f.wm.extract(400.0f, 200.0f, out);
    // The picture.
    CHECK(firstGlyphHeight(out) > h100);
    // …and the pointer, in the same breath.
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 60.0f, 20.0f));
    CHECK(f.caret() < caret100);
    // Not merely "different": the same offset the field itself works out at
    // that size, 6 being the field's own padding.
    CHECK(f.caret() == f.live()->caretAtPoint(60.0f - 6.0f, 20.0f - 6.0f, 1.0f, 1.5f));
}

TEST_CASE("A tab is hit where it is drawn, on a canvas that scales")
{
    // The tab strip asked its hit test with the element's units and drew with
    // canvas pixels, so on any canvas other than 1:1 a click landed on the tab
    // NEXT to the one under the pointer. Found while threading the text size
    // through the same three numbers.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int tabs = t.add(HE::UIWidgetType::TabBox);
    auto* tb = dynamic_cast<HE::UITabBox*>(t.find(tabs));
    HE::uiSetAnchorPreset(*tb, 0); tb->pivotX = tb->pivotY = 0.0f;
    tb->posX = 0.0f; tb->posY = 0.0f; tb->sizeX = 380.0f; tb->sizeY = 180.0f;
    for (int i = 0; i < 3; ++i)
    {
        const int page = t.add(HE::UIWidgetType::Panel);
        t.find(page)->parentId = tabs;
        t.find(page)->name = i == 0 ? "One" : (i == 1 ? "Two" : "Three");
    }
    registerWidget(cm, t);

    WidgetManager wm;
    wm.setDisplayScale(2.0f);          // one unit is two pixels
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(800.0f, 400.0f, out);

    // Where the SECOND tab was drawn, asked of the same layout the draw used —
    // of the LIVE tree, because that is the one on screen.
    const HE::UIWidgetTree& lt = *wm.tree(id);
    const auto* ltb = dynamic_cast<const HE::UITabBox*>(lt.find(tabs));
    REQUIRE(ltb != nullptr);
    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(lt, 800.0f, 400.0f, 2.0f);
    const HE::UIWidgetRect r = HE::uiElementRect(lt, *ltb, &canvas);
    const HE::UIWidgetRect pxr{ r.x * canvas.scaleX, r.y * canvas.scaleY,
                                r.w * canvas.scaleX, r.h * canvas.scaleY };
    std::vector<float> tx, tw;
    HE::UITabBox::tabLayout(pxr, ltb->fontSize * canvas.scaleY,
                            ltb->tabPadding * canvas.scaleY,
                            { "One", "Two", "Three" }, ltb->fontAtlasKey, tx, tw);
    REQUIRE(tx.size() == 3);
    const float midX = tx[1] + tw[1] * 0.5f;
    const float midY = pxr.y + ltb->tabHeight * canvas.scaleY * 0.5f;

    REQUIRE(wm.processPointer(800.0f, 400.0f, midX, midY, true, true));
    wm.processPointer(800.0f, 400.0f, midX, midY, false, true);
    const auto* live = dynamic_cast<const HE::UITabBox*>(wm.tree(id)->find(tabs));
    REQUIRE(live != nullptr);
    CHECK(live->activeTab == 1);
}

// ═══ B1b: more than one line ═════════════════════════════════════════════════
// A field that holds newlines. Everything below is about the two things that
// makes hard: a caret is a byte offset and has to survive being talked about in
// lines and columns, and a click has to land on the line it was aimed at.

TEST_CASE("Text lines: the ranges partition the string, and keep the last empty one")
{
    // Every byte belongs to exactly one line, and the ranges never include the
    // '\n' — that is what lets a caret address any position in the text.
    {
        const auto ls = HE::uiTextLineRanges("ab\ncd");
        REQUIRE(ls.size() == 2);
        CHECK(ls[0].begin == 0); CHECK(ls[0].end == 2);
        CHECK(ls[1].begin == 3); CHECK(ls[1].end == 5);
    }
    // The divergence from the label splitter, and the reason this function
    // exists: pressing Enter at the end must leave somewhere to put the caret.
    {
        const auto ls = HE::uiTextLineRanges("ab\n");
        REQUIRE(ls.size() == 2);
        CHECK(ls[1].begin == 3); CHECK(ls[1].end == 3);   // the empty last line
        // …and layoutUITextLines still drops it, on purpose — a label ending in
        // a stray newline must not be drawn half a line too high.
        CHECK(HE::layoutUITextLines(HE::sharedUIFont(), "ab\n", 16.0f, 0.0f, false).size() == 1);
    }
    // An empty string is one empty line, the way an empty field still has a
    // place for the caret.
    {
        const auto ls = HE::uiTextLineRanges("");
        REQUIRE(ls.size() == 1);
        CHECK(ls[0].begin == 0); CHECK(ls[0].end == 0);
    }
    // A blank line in the middle survives as a line of its own.
    {
        const auto ls = HE::uiTextLineRanges("a\n\nb");
        REQUIRE(ls.size() == 3);
        CHECK(ls[1].begin == ls[1].end);
    }
    // CRLF: the '\r' is not part of the line's TEXT but the next line still
    // starts after the '\n', so the ranges stay a partition.
    {
        const auto ls = HE::uiTextLineRanges("ab\r\ncd");
        REQUIRE(ls.size() == 2);
        CHECK(ls[0].end == 2);      // without the '\r'
        CHECK(ls[1].begin == 4);
    }
    // A caret at the END of a line belongs to that line, not to the start of
    // the next — the position it sits in most often.
    {
        const auto ls = HE::uiTextLineRanges("ab\ncd");
        CHECK(HE::uiLineOfOffset(ls, 0) == 0);
        CHECK(HE::uiLineOfOffset(ls, 2) == 0);
        CHECK(HE::uiLineOfOffset(ls, 3) == 1);
        CHECK(HE::uiLineOfOffset(ls, 99) == 1);   // past the end still lands
    }
}

TEST_CASE("Multiline: Enter inserts a line instead of committing")
{
    TextFieldFixture f("ab");
    // Single-line first: Enter commits and changes nothing about the text.
    f.wm.inputSubmit();
    CHECK(f.text() == "ab");

    f.live()->multiline = true;
    f.live()->caret = f.live()->selAnchor = 1;
    f.wm.inputSubmit();
    CHECK(f.text() == "a\nb");
    CHECK(f.caret() == 2);

    // The filter still applies. A field that only takes digits must not gain a
    // newline through the one key that skipped the check.
    f.live()->text = "12"; f.live()->caret = f.live()->selAnchor = 1;
    f.live()->inputFilter = HE::UITextInput::FilterInteger;
    f.wm.inputSubmit();
    CHECK(f.text() == "12");
}

TEST_CASE("Multiline: the caret walks up and down, and remembers its column")
{
    TextFieldFixture f("long line here\nx\nanother long one");
    f.live()->multiline = true;
    // Column 9 on the first line.
    f.live()->caret = f.live()->selAnchor = 9;

    f.wm.editFocusedText(WidgetManager::TextEdit::Down, false);
    // The middle line is one character long, so the caret lands at its end.
    CHECK(f.caret() == 16);

    // …and down again returns to column 9, not to column 1. Without a
    // remembered goal, three presses of Down would walk the caret to the left
    // edge and stay there.
    f.wm.editFocusedText(WidgetManager::TextEdit::Down, false);
    CHECK(f.caret() == 17 + 9);

    // Any other move forgets the goal.
    f.wm.editFocusedText(WidgetManager::TextEdit::Home, false);
    CHECK(f.caret() == 17);
    f.wm.editFocusedText(WidgetManager::TextEdit::Up, false);
    CHECK(f.caret() == 15);        // column 0 of the middle line
}

TEST_CASE("Multiline: Home and End are per line, and single-line is unchanged")
{
    TextFieldFixture f("abc\ndefgh");
    f.live()->multiline = true;
    f.live()->caret = f.live()->selAnchor = 6;      // inside "defgh"
    f.wm.editFocusedText(WidgetManager::TextEdit::Home, false);
    CHECK(f.caret() == 4);
    f.wm.editFocusedText(WidgetManager::TextEdit::End, false);
    CHECK(f.caret() == 9);

    // The very same operations on a single-line field still mean the whole
    // field, because one line IS the whole field.
    TextFieldFixture g("abcdef");
    g.wm.editFocusedText(WidgetManager::TextEdit::Home, false);
    CHECK(g.caret() == 0);
    g.wm.editFocusedText(WidgetManager::TextEdit::End, false);
    CHECK(g.caret() == 6);
    // And Up/Down do nothing at all there.
    CHECK_FALSE(g.wm.editFocusedText(WidgetManager::TextEdit::Up, false));
    CHECK(g.caret() == 6);
}

TEST_CASE("Multiline: a click lands on the line it was aimed at")
{
    TextFieldFixture f("first\nsecond\nthird");
    f.live()->multiline = true;
    f.live()->sizeY = 120.0f;     // room for three lines
    f.live()->caret = f.live()->selAnchor = 0;

    // Draw once so the field measures itself (render is what works out the
    // line step and the scroll).
    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);

    const float step = f.live()->fontSize * 1.15f;
    // Click near the left edge of the third line. 6 is the field's own padding.
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 8.0f, 6.0f + step * 2.0f + step * 0.5f));
    const auto ls = HE::uiTextLineRanges(f.text());
    CHECK(HE::uiLineOfOffset(ls, f.caret()) == 2);

    // …and the first line, to prove the arithmetic is not simply "the last one".
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 8.0f, 6.0f + step * 0.5f));
    CHECK(HE::uiLineOfOffset(ls, f.caret()) == 0);
}

TEST_CASE("Multiline: it draws every line, and scrolls to keep the caret in view")
{
    TextFieldFixture f("one\ntwo\nthree\nfour\nfive\nsix\nseven\neight");
    f.live()->multiline = true;
    f.live()->sizeY = 60.0f;      // shows two or three lines of eight
    // The fixture focuses by clicking at the far right, which leaves the caret
    // at the END — and a multiline field then rightly scrolls down to it. Start
    // from the top, which is what this case is about.
    f.live()->caret = f.live()->selAnchor = 0;

    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);
    const int shownAtTop = countGlyphs(out);
    // Not all of it: a field this short cannot be showing thirty-odd characters.
    CHECK(shownAtTop > 0);
    CHECK(shownAtTop < 30);
    CHECK(f.live()->scrollPxY == doctest::Approx(0.0f));

    // Put the caret on the last line and draw again — the field has to scroll
    // down to it rather than leaving it below the edge.
    f.live()->caret = f.live()->selAnchor = f.text().size();
    out.clear();
    f.wm.extract(400.0f, 200.0f, out);
    CHECK(f.live()->scrollPxY > 0.0f);

    // A multiline field is a scrolling container as far as the wheel is
    // concerned — that is what makes the wheel and the preview's state capture
    // work with no wiring of their own.
    CHECK(f.live()->scrollOffsetPtr() != nullptr);
    CHECK(f.live()->maxScrollAmount() > 0.0f);
    // …and a single-line one is not.
    TextFieldFixture g("plain");
    CHECK(g.live()->scrollOffsetPtr() == nullptr);
}

TEST_CASE("Multiline: a selection across lines is drawn as one run per line")
{
    TextFieldFixture f("aaa\nbbb\nccc");
    f.live()->multiline = true;
    f.live()->sizeY = 120.0f;
    f.live()->selAnchor = 1;                  // inside line 0
    f.live()->caret     = 9;                  // inside line 2

    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);

    // Three highlight quads, one per line the selection touches: a partial
    // first, a whole middle, a partial last. One quad spanning the block would
    // paint over the margins of the lines it does not actually cover.
    const glm::vec4 sel = f.live()->selectionColor;
    int highlights = 0;
    for (const auto& ro : out)
        if (ro.type == 0 && ro.color == sel) ++highlights;
    CHECK(highlights == 3);
}

TEST_CASE("Multiline: the caret is reachable on the empty line a trailing Enter makes")
{
    TextFieldFixture f("ab");
    f.live()->multiline = true;
    f.live()->caret = f.live()->selAnchor = 2;
    f.wm.inputSubmit();                        // Enter at the very end
    REQUIRE(f.text() == "ab\n");
    CHECK(f.caret() == 3);
    // The line the caret sits on has to exist. The label splitter drops exactly
    // this line, which is why the editor has its own.
    const auto ls = HE::uiTextLineRanges(f.text());
    REQUIRE(ls.size() == 2);
    CHECK(HE::uiLineOfOffset(ls, f.caret()) == 1);
    // …and typing there lands on the new line rather than on the old one.
    f.wm.inputText("c");
    CHECK(f.text() == "ab\nc");
}

// ═══ B1b, the rest: breaking a line the author did not break ═════════════════
// A wrapped row is not an authored line, and the whole difficulty is that a
// caret cannot tell the two apart by itself. Every case below is about a byte
// staying reachable across a break the author never typed.

TEST_CASE("Wrapped rows: the break eats the spaces and leaves no byte between rows")
{
    const HE::BakedUIFont& font = HE::sharedUIFont();
    REQUIRE(font.ok);
    HE::UITextLayout opts;
    const float sizePx = 16.0f;
    const std::string text = "alpha beta gamma";
    // A width that takes two of the three words. Measured with the same
    // function the splitter measures with, so this cannot drift with the font.
    const float w2 = HE::measureUIText(font, "alpha beta", sizePx, 0.0f, opts).x;
    const float w3 = HE::measureUIText(font, text, sizePx, 0.0f, opts).x;
    REQUIRE(w3 > w2);
    const float wrapAt = (w2 + w3) * 0.5f;

    const auto rows = HE::uiTextWrapRanges(font, text, sizePx, wrapAt);
    REQUIRE(rows.size() == 2);
    // The row stops IN FRONT of the space the break ate, and the next one
    // starts behind it. That is the whole contract: `end` is what gets drawn,
    // `next` is where the row below begins, and the bytes in between are still
    // addressable rather than lost at a seam.
    CHECK(rows[0].begin == 0);
    CHECK(rows[0].end   == 10);              // "alpha beta"
    CHECK(rows[0].next  == 11);              // past the one space
    CHECK_FALSE(rows[0].hard);               // nobody typed this break
    CHECK(rows[1].begin == 11);
    CHECK(rows[1].end   == text.size());
    CHECK(rows[1].hard);                     // …but the end of the text is hard

    // Said as a rule rather than as three numbers: every offset in the text,
    // the one past the end included, lands on a row that actually contains it.
    for (std::size_t b = 0; b <= text.size(); ++b)
    {
        const std::size_t r = HE::uiVisualLineOfOffset(rows, b);
        CHECK(b >= rows[r].begin);
        CHECK((b <= rows[r].end || b < rows[r].next));
    }
    // The row a caret at the break belongs to is the one it was typed on…
    CHECK(HE::uiVisualLineOfOffset(rows, 10) == 0);
    // …and the row below starts one byte later.
    CHECK(HE::uiVisualLineOfOffset(rows, 11) == 1);
}

TEST_CASE("Wrapped rows: a word wider than the field breaks INSIDE, by characters")
{
    const HE::BakedUIFont& font = HE::sharedUIFont();
    REQUIRE(font.ok);
    HE::UITextLayout opts;
    const float sizePx = 16.0f;
    const std::string text = "unbrechbaresmonsterwort";
    const float wrapAt = HE::measureUIText(font, "unbre", sizePx, 0.0f, opts).x;

    const auto rows = HE::uiTextWrapRanges(font, text, sizePx, wrapAt);
    REQUIRE(rows.size() > 2);
    // Nothing is dropped and nothing is duplicated: the rows follow one another
    // without a gap. A word broken by bytes rather than by rows is the way this
    // goes wrong, and it goes wrong silently.
    CHECK(rows.front().begin == 0);
    CHECK(rows.back().end == text.size());
    for (std::size_t i = 0; i + 1 < rows.size(); ++i)
    {
        CHECK(rows[i].end > rows[i].begin);      // never an empty row
        CHECK(rows[i].next == rows[i + 1].begin);
    }

    // A two-byte character is never split down the middle — neither half is
    // anything, and the atlas draws a box for both.
    const std::string umlauts = "ääääääääääääääää";
    const auto urows = HE::uiTextWrapRanges(font, umlauts, sizePx,
                                            HE::measureUIText(font, "ää", sizePx, 0.0f, opts).x);
    REQUIRE(urows.size() > 1);
    for (const auto& r : urows)
    {
        CHECK(r.begin % 2 == 0);
        CHECK(r.end % 2 == 0);
    }
}

TEST_CASE("Wrapped rows: an authored break stays an authored break")
{
    const HE::BakedUIFont& font = HE::sharedUIFont();
    REQUIRE(font.ok);
    // Wide enough that nothing wraps: what comes back has to be exactly the
    // authored lines, or turning Wrap Text on would move text in a field that
    // is not too narrow for anything.
    const auto rows = HE::uiTextWrapRanges(font, "ab\ncd", 16.0f, 10000.0f);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].end == 2); CHECK(rows[0].next == 3); CHECK(rows[0].hard);
    CHECK(rows[1].begin == 3); CHECK(rows[1].end == 5);

    // CRLF: two bytes sit between the rows, and `next` knows it.
    const auto crlf = HE::uiTextWrapRanges(font, "ab\r\ncd", 16.0f, 10000.0f);
    REQUIRE(crlf.size() == 2);
    CHECK(crlf[0].end == 2);          // without the '\r'
    CHECK(crlf[0].next == 4);
    CHECK(crlf[1].begin == 4);

    // An unusable width answers like the plain splitter rather than by
    // wrapping everything into nothing.
    CHECK(HE::uiTextWrapRanges(font, "ab\ncd", 16.0f, 0.0f).size() == 2);
    // …and the trailing empty line survives here too, for the same reason it
    // does in uiTextLineRanges: Enter at the end needs somewhere to stand.
    REQUIRE(HE::uiTextVisualLines("ab\n").size() == 2);
    CHECK(HE::uiTextVisualLines("ab\n")[1].begin == 3);
}

TEST_CASE("Wrapping field: Down walks the ROW below, inside one paragraph")
{
    TextFieldFixture f("");
    f.live()->multiline = true;
    f.live()->sizeY = 120.0f;
    // One paragraph and not a single newline in it: without wrapping this is
    // one line, and there is no row for Down to go to.
    f.live()->text = "alpha beta gamma delta epsilon zeta eta theta iota kappa"
                     " lambda mu nu xi omicron pi rho sigma tau upsilon";
    f.live()->caret = f.live()->selAnchor = 0;

    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);
    // Wrap Text off: one row, and the text runs off the right edge as before.
    CHECK(f.live()->visualLines().size() == 1);

    f.live()->wrapText = true;
    out.clear();
    f.wm.extract(400.0f, 200.0f, out);      // …this is where the width is learnt
    const std::size_t rowCount = f.live()->visualLines().size();
    REQUIRE(rowCount > 1);

    // Down moves, and it moves WITHIN the paragraph — the text is untouched.
    REQUIRE(f.wm.editFocusedText(WidgetManager::TextEdit::Down, false));
    CHECK(f.caret() > 0);
    CHECK(f.text().find('\n') == std::string::npos);
    CHECK(HE::uiVisualLineOfOffset(f.live()->visualLines(), f.caret()) == 1);
    // …and back up again lands on the row it started from.
    REQUIRE(f.wm.editFocusedText(WidgetManager::TextEdit::Up, false));
    CHECK(HE::uiVisualLineOfOffset(f.live()->visualLines(), f.caret()) == 0);

    // End is the ROW's edge, not the paragraph's. If it overshot onto the row
    // below, End-then-Down would skip a row — which is how this goes wrong
    // without anybody noticing the End itself was wrong.
    f.live()->caret = f.live()->selAnchor = 0;
    REQUIRE(f.wm.editFocusedText(WidgetManager::TextEdit::End, false));
    const auto rows = f.live()->visualLines();
    CHECK(f.caret() == rows[0].end);
    CHECK(f.caret() < f.text().size());
    CHECK(HE::uiVisualLineOfOffset(rows, f.caret()) == 0);
    // Home comes back to the row's start, which for row zero is the text's.
    REQUIRE(f.wm.editFocusedText(WidgetManager::TextEdit::Home, false));
    CHECK(f.caret() == 0);
}

TEST_CASE("Wrapping field: a click lands on the row it was aimed at")
{
    TextFieldFixture f("");
    f.live()->multiline = true;
    f.live()->wrapText  = true;
    f.live()->sizeY = 120.0f;
    f.live()->text = "alpha beta gamma delta epsilon zeta eta theta iota kappa"
                     " lambda mu nu xi omicron pi rho sigma tau upsilon";
    f.live()->caret = f.live()->selAnchor = 0;

    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);
    REQUIRE(f.live()->visualLines().size() > 1);

    const float step = f.live()->fontSize * 1.15f;
    // The middle of the second row, near its left edge. 6 is the field's own
    // padding, the same number render() draws with.
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 8.0f, 6.0f + step * 1.5f));
    CHECK(HE::uiVisualLineOfOffset(f.live()->visualLines(), f.caret()) == 1);
    // …and the first row, so this is not simply "wherever the last one was".
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 8.0f, 6.0f + step * 0.5f));
    CHECK(HE::uiVisualLineOfOffset(f.live()->visualLines(), f.caret()) == 0);
}

TEST_CASE("Wrapping field: a password field and a field never drawn keep the old answer")
{
    // Before the first draw nothing knows the field's pixel width, and a guess
    // would be a layout that changes the moment it is actually shown.
    TextFieldFixture f("alpha beta gamma delta epsilon zeta eta theta iota kappa"
                       " lambda mu nu xi omicron pi rho sigma tau upsilon");
    f.live()->multiline = true;
    f.live()->wrapText  = true;
    CHECK(f.live()->visualLines().size() == 1);

    // A password is drawn as dots and addressed in bytes; wrapping measured on
    // the one and cut in the other would be two answers to where row two is.
    std::vector<UIRenderObject> out;
    f.wm.extract(400.0f, 200.0f, out);
    REQUIRE(f.live()->visualLines().size() > 1);
    f.live()->password = true;
    CHECK(f.live()->visualLines().size() == 1);
}

TEST_CASE("uiUtf8: cursor movement never lands inside a character")
{
    const std::string s = "aä€b";       // 1 + 2 + 3 + 1 bytes
    CHECK(HE::uiUtf8Next(s, 0) == 1);
    CHECK(HE::uiUtf8Next(s, 1) == 3);   // over the 2-byte ä
    CHECK(HE::uiUtf8Next(s, 3) == 6);   // over the 3-byte €
    CHECK(HE::uiUtf8Next(s, 6) == 7);
    CHECK(HE::uiUtf8Next(s, 7) == 7);   // at the end it stays
    CHECK(HE::uiUtf8Prev(s, 7) == 6);
    CHECK(HE::uiUtf8Prev(s, 6) == 3);
    CHECK(HE::uiUtf8Prev(s, 3) == 1);
    CHECK(HE::uiUtf8Prev(s, 0) == 0);
    // A byte offset in the middle of a character snaps back to its start.
    CHECK(HE::uiUtf8Clamp(s, 2) == 1);
    CHECK(HE::uiUtf8Clamp(s, 4) == 3);
    CHECK(HE::uiUtf8Clamp(s, 99) == s.size());
}

TEST_CASE("UITextInput: selection, deletion and the character count")
{
    HE::UITextInput ti;
    ti.text = "hello";
    ti.caret = 1; ti.selAnchor = 4;
    CHECK(ti.hasSelection());
    CHECK(ti.selMin() == 1);
    CHECK(ti.selMax() == 4);
    CHECK(ti.selectedText() == "ell");
    CHECK(ti.deleteSelection());
    CHECK(ti.text == "ho");
    CHECK(ti.caret == 1);
    CHECK_FALSE(ti.hasSelection());
    CHECK_FALSE(ti.deleteSelection());

    // maxLength counts characters, not bytes.
    ti.text = "aä€";
    CHECK(ti.charCount() == 3);
    CHECK(ti.text.size() == 6);

    // Offsets left pointing anywhere by a script are pulled back onto
    // boundaries rather than splitting a character.
    ti.caret = 2; ti.selAnchor = 99;
    ti.clampCaret();
    CHECK(ti.caret == 1);
    CHECK(ti.selAnchor == 6);
}

TEST_CASE("Text field: typing lands at the caret, not at the end")
{
    TextFieldFixture f("hello");
    using TE = WidgetManager::TextEdit;
    REQUIRE(f.text() == "hello");
    CHECK(f.caret() == 5);                       // clicked past the end

    // Move into the middle and type there.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    CHECK(f.caret() == 0);
    CHECK(f.wm.editFocusedText(TE::Right, false));
    f.wm.inputText("X");
    CHECK(f.text() == "hXello");
    CHECK(f.caret() == 2);

    // Backspace takes the character BEFORE the caret, not the last one.
    f.wm.inputBackspace();
    CHECK(f.text() == "hello");
    // …and Delete the one after it.
    CHECK(f.wm.editFocusedText(TE::Delete, false));
    CHECK(f.text() == "hllo");
    CHECK(f.caret() == 1);

    // End, and the edges do nothing but say so.
    CHECK(f.wm.editFocusedText(TE::End, false));
    CHECK(f.caret() == 4);
    CHECK_FALSE(f.wm.editFocusedText(TE::Right, false));
    CHECK_FALSE(f.wm.editFocusedText(TE::Delete, false));
}

TEST_CASE("Text field: selecting, replacing, and the clipboard's half of it")
{
    TextFieldFixture f("hello world");
    using TE = WidgetManager::TextEdit;

    CHECK(f.wm.editFocusedText(TE::SelectAll, false));
    CHECK(f.wm.focusedSelection() == "hello world");
    // Typing over a selection replaces it.
    f.wm.inputText("bye");
    CHECK(f.text() == "bye");
    CHECK(f.wm.focusedSelection().empty());

    // Shift-arrows extend from the caret; a plain arrow collapses to the near
    // end instead of moving off it.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    CHECK(f.wm.editFocusedText(TE::Right, true));
    CHECK(f.wm.editFocusedText(TE::Right, true));
    CHECK(f.wm.focusedSelection() == "by");
    CHECK(f.wm.editFocusedText(TE::Right, false));
    CHECK(f.wm.focusedSelection().empty());
    CHECK(f.caret() == 2);

    // The cut half: hand out the selection, then drop it.
    CHECK(f.wm.editFocusedText(TE::SelectAll, false));
    CHECK(f.wm.focusedSelection() == "bye");
    CHECK(f.wm.deleteFocusedSelection());
    CHECK(f.text().empty());
    CHECK_FALSE(f.wm.deleteFocusedSelection());
}

// ─── Visual invalidation ─────────────────────────────────────────────────────
// What an event-driven application sleeps on. The interesting half is the
// NEGATIVE case: if this flag were raised unconditionally the app would redraw
// every frame and the whole mechanism would be decoration.

TEST_CASE("Widgets report what changed the picture, and only that")
{
    TextFieldFixture f("hello");
    using TE = WidgetManager::TextEdit;

    // Creation and the first frame are a change by definition.
    CHECK(f.wm.consumeVisualDirty());
    CHECK_FALSE(f.wm.consumeVisualDirty());   // consuming clears

    // Typing changes the glyphs.
    f.wm.inputText("!");
    CHECK(f.wm.consumeVisualDirty());

    // So does moving the caret — the bar is drawn.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    CHECK(f.wm.consumeVisualDirty());

    // Pointer motion that changes NO drawn state must not ask for a frame. Two
    // moves inside the same element: the first settles the hover, the second
    // finds everything already where it was.
    f.wm.processPointer(400.0f, 200.0f, 100.0f, 20.0f, false, true);
    f.wm.consumeVisualDirty();
    f.wm.processPointer(400.0f, 200.0f, 104.0f, 20.0f, false, true);
    CHECK_FALSE(f.wm.consumeVisualDirty());

    // Hiding the widget obviously changes it.
    f.wm.hideWidget(f.widget);
    CHECK(f.wm.consumeVisualDirty());

    // A wheel notch that no scroll box takes is not a change either.
    f.wm.processWheel(400.0f, 200.0f, 100.0f, 20.0f, 0.0f);
    CHECK_FALSE(f.wm.consumeVisualDirty());
}

TEST_CASE("Text field: the input filter judges each character in context")
{
    SUBCASE("whole numbers")
    {
        TextFieldFixture f;
        auto* ti = const_cast<HE::UITextInput*>(f.field());
        REQUIRE(ti);
        ti->inputFilter = HE::UITextInput::FilterInteger;

        f.wm.inputText("12a3");            // letters simply do not arrive
        CHECK(f.text() == "123");

        // A minus is a sign, not a character: only in front, and only one.
        CHECK(f.wm.editFocusedText(WidgetManager::TextEdit::Home, false));
        f.wm.inputText("-");
        CHECK(f.text() == "-123");
        f.wm.inputText("-");
        CHECK(f.text() == "-123");         // a second one is refused
        CHECK(f.wm.editFocusedText(WidgetManager::TextEdit::End, false));
        f.wm.inputText("-");
        CHECK(f.text() == "-123");         // and never in the middle or the end

        f.wm.inputText(".5");              // no decimal point in a whole number
        CHECK(f.text() == "-1235");
    }

    SUBCASE("decimals take exactly one point")
    {
        TextFieldFixture f;
        auto* ti = const_cast<HE::UITextInput*>(f.field());
        REQUIRE(ti);
        ti->inputFilter = HE::UITextInput::FilterDecimal;

        f.wm.inputText("3.14");
        CHECK(f.text() == "3.14");
        f.wm.inputText(".");
        CHECK(f.text() == "3.14");         // the second point is refused
    }

    SUBCASE("a paste keeps what fits instead of being refused whole")
    {
        TextFieldFixture f;
        auto* ti = const_cast<HE::UITextInput*>(f.field());
        REQUIRE(ti);
        ti->inputFilter = HE::UITextInput::FilterInteger;
        // One call, the way a paste arrives — and the judgement is made per
        // character against the text as it grows, so the second '-' is refused
        // even though it is in the same paste as the first.
        f.wm.inputText("-12-34");
        CHECK(f.text() == "-1234");
    }

    SUBCASE("a custom list, and an empty one means no rule")
    {
        TextFieldFixture f;
        auto* ti = const_cast<HE::UITextInput*>(f.field());
        REQUIRE(ti);
        ti->inputFilter  = HE::UITextInput::FilterCustom;
        ti->allowedChars = "ABCDEF0123456789";
        f.wm.inputText("CAFEbabe99");
        CHECK(f.text() == "CAFE99");

        ti->allowedChars.clear();          // no list = nothing to enforce
        f.wm.inputText("xyz");
        CHECK(f.text() == "CAFE99xyz");
    }
}

TEST_CASE("Text field: an input method's unfinished text is held apart from the value")
{
    // The fixture clicks past the right edge, so the caret already sits at the
    // end of this short text — no need to move it there.
    TextFieldFixture f("ab");
    REQUIRE(f.caret() == 2);

    // While composing, the preedit run is NOT part of the field's value — it is
    // the input method's, and only it decides when it becomes text.
    f.wm.inputComposition("nihao", 5);
    CHECK(f.wm.hasComposition());
    CHECK(f.text() == "ab");

    // It IS drawn, though, or the user types into a field that shows nothing:
    // the composing frame emits more glyphs than the quiet one.
    std::vector<UIRenderObject> quiet, composing;
    f.wm.extract(400.0f, 200.0f, composing);
    f.wm.inputComposition("", -1);
    CHECK_FALSE(f.wm.hasComposition());
    f.wm.extract(400.0f, 200.0f, quiet);
    CHECK(countGlyphs(composing) > countGlyphs(quiet));

    // Committing: the OS sends the finished characters as ordinary input, and
    // that has to end the composition or they would be drawn twice.
    f.wm.inputComposition("nihao", 5);
    REQUIRE(f.wm.hasComposition());
    f.wm.inputText("\xE4\xBD\xA0\xE5\xA5\xBD");   // 你好
    CHECK_FALSE(f.wm.hasComposition());
    CHECK(f.text() == "ab\xE4\xBD\xA0\xE5\xA5\xBD");

    // A read-only field refuses a composition too — preedit text that could
    // never land is worse than none.
    TextFieldFixture ro("locked", 0, /*editable=*/false);
    ro.wm.inputComposition("nihao", 5);
    CHECK_FALSE(ro.wm.hasComposition());
}

TEST_CASE("Text field: the caret sits where the IME put its own, in both layouts")
{
    REQUIRE(HE::sharedUIFont().ok);
    const std::string preedit = "xyz\xC3\xA9";   // 5 bytes
    for (bool multiline : { false, true })
    {
        CAPTURE(multiline);
        HE::UITextInput ti;
        ti.text = "abc"; ti.caret = ti.selAnchor = 3; ti.fontSize = 18.0f;
        ti.multiline = multiline;
        ti.composition = preedit;
        const HE::UIWidgetRect px{ 0.0f, 0.0f, 300.0f, 60.0f };
        HE::UIElementRenderState st; st.editing = true;
        auto caretX = [&](int cursor)
        {
            ti.compositionCursor = cursor;
            std::vector<UIRenderObject> out;
            ti.render(px, st, {}, 1.0f, out);
            REQUIRE_FALSE(out.empty());
            return out.back().position.x;   // the caret is drawn last
        };
        const float atStart = caretX(0);
        // A byte offset into the preedit: the caret moves by the width of what
        // precedes it, nothing more.
        for (int c : { 1, 3, 5 })
        {
            CAPTURE(c);
            const float want = HE::measureUIText(preedit.substr(0, static_cast<size_t>(c)),
                                                 18.0f, 0.0f, HE::UITextLayout{}).x;
            CHECK(caretX(c) - atStart == doctest::Approx(want).epsilon(1e-4));
        }
        // -1 = unspecified: the end of the preedit. Past the end clamps to it.
        CHECK(caretX(-1) == doctest::Approx(caretX(5)));
        CHECK(caretX(99) == doctest::Approx(caretX(5)));
    }
}

// ─── Undo and redo, per field ────────────────────────────────────────────────
// The last thing on the B1 list. Everything else about it is arithmetic on two
// stacks; what has to be pinned down is where one step ENDS, because a history
// that takes typing back one letter at a time is not one anybody would use.

TEST_CASE("Text field: a run of typing is one undo step, and a caret move ends it")
{
    TextFieldFixture f;
    using TE = WidgetManager::TextEdit;

    f.wm.inputText("a"); f.wm.inputText("b"); f.wm.inputText("c");
    REQUIRE(f.text() == "abc");
    // One step, not three.
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text().empty());
    CHECK_FALSE(f.wm.undoFocusedText());

    // Redo puts the whole run back, caret included.
    CHECK(f.wm.redoFocusedText());
    CHECK(f.text() == "abc");
    CHECK(f.caret() == 3);
    CHECK_FALSE(f.wm.redoFocusedText());

    // A caret move between two runs makes them two steps.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    f.wm.inputText("x"); f.wm.inputText("y");
    REQUIRE(f.text() == "xyabc");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "abc");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text().empty());
}

TEST_CASE("Text field: deleting is its own run, and a new edit drops the redo stack")
{
    TextFieldFixture f("hello");
    f.wm.inputBackspace(); f.wm.inputBackspace();
    REQUIRE(f.text() == "hel");
    // Typing and deleting are different kinds, so they never merge.
    f.wm.inputText("p");
    REQUIRE(f.text() == "help");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "hel");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "hello");

    // There is a redo waiting — until something new is typed over it.
    f.wm.inputText("!");
    CHECK(f.text() == "hello!");
    CHECK_FALSE(f.wm.redoFocusedText());
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "hello");
}

TEST_CASE("Text field: undo restores the selection a step was taken over")
{
    TextFieldFixture f("hello world");
    using TE = WidgetManager::TextEdit;
    CHECK(f.wm.editFocusedText(TE::SelectAll, false));
    REQUIRE(f.wm.focusedSelection() == "hello world");
    // Typing over a selection is one step of its own, never folded into a run.
    f.wm.inputText("z");
    REQUIRE(f.text() == "z");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "hello world");
    CHECK(f.wm.focusedSelection() == "hello world");

    // A cut is a step as well.
    CHECK(f.wm.deleteFocusedSelection());
    CHECK(f.text().empty());
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "hello world");

    // The most ordinary edit there is: select something and type over it. The
    // letters that follow belong to the same step, so one Ctrl+Z brings the
    // original back rather than the first letter of the replacement.
    TextFieldFixture g("hello world");
    CHECK(g.wm.editFocusedText(TE::SelectAll, false));
    g.wm.inputText("a"); g.wm.inputText("b"); g.wm.inputText("c");
    REQUIRE(g.text() == "abc");
    CHECK(g.wm.undoFocusedText());
    CHECK(g.text() == "hello world");
}

TEST_CASE("Text field: a paste comes back in one step, and a word delete in another")
{
    TextFieldFixture f;
    f.wm.inputText("one two");           // a paste: more than one character
    f.wm.inputText("!");                 // a keystroke after it
    REQUIRE(f.text() == "one two!");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "one two");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text().empty());

    TextFieldFixture g("alpha beta");
    CHECK(g.wm.editFocusedText(WidgetManager::TextEdit::DeleteWordLeft, false));
    REQUIRE(g.text() == "alpha ");
    CHECK(g.wm.undoFocusedText());
    CHECK(g.text() == "alpha beta");
}

TEST_CASE("Text field: a read-only field has no history, and a filtered keystroke leaves none")
{
    TextFieldFixture ro("locked", 0, /*editable=*/false);
    ro.wm.inputText("x");
    CHECK(ro.text() == "locked");
    CHECK_FALSE(ro.wm.undoFocusedText());
    CHECK_FALSE(ro.wm.redoFocusedText());

    // A character the filter refuses changed nothing, so there is nothing to
    // take back — an undo step for a keystroke that never landed would take
    // back the one before it instead.
    TextFieldFixture f;
    f.live()->inputFilter = HE::UITextInput::FilterInteger;
    f.wm.inputText("4");
    f.wm.inputText("q");
    REQUIRE(f.text() == "4");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text().empty());
    CHECK_FALSE(f.wm.undoFocusedText());
}

TEST_CASE("Text field: a new line is one step of its own")
{
    TextFieldFixture f;
    f.live()->multiline = true;
    f.wm.inputText("one");
    f.wm.inputSubmit();                  // Enter, which here means a new line
    f.wm.inputText("two");
    REQUIRE(f.text() == "one\ntwo");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "one\n");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text() == "one");
    CHECK(f.wm.undoFocusedText());
    CHECK(f.text().empty());
}

// ─── Schicht 0: borders ──────────────────────────────────────────────────────
// A border is an element-level style, so no widget type knows about it: the
// manager stamps it onto the SURFACE the element drew. The interesting half is
// which quad counts as the surface — a progress bar's fill must not be outlined
// along with its track.

TEST_CASE("Surface styling is offered exactly where it would land")
{
    using namespace HE;
    // The pinned list. Adding a type here without giving it a real background
    // (or the other way round) is the bug this test exists to catch: the
    // properties would be offered and quietly do nothing, or an element with a
    // perfectly good surface would never be offered them.
    const std::vector<UIWidgetType> kSurfaces = {
        UIWidgetType::Panel, UIWidgetType::Image, UIWidgetType::Button,
        UIWidgetType::ProgressBar, UIWidgetType::TextInput, UIWidgetType::ComboBox,
        // A list is a panel with rows in it: it draws its own rectangle first
        // (even fully transparent) so the border and the rounding have something
        // to land on.
        UIWidgetType::ListView,
        // Both pickers draw their own rectangle first, for the same reason: a
        // calendar and a colour field are cards, and a card without a rounding
        // or a border is not what anybody puts in a dialog.
        UIWidgetType::DatePicker, UIWidgetType::ColorPicker,
        // An accordion, for the list's reason: it emits its own rectangle first
        // so the heading bands have a card to sit on.
        UIWidgetType::Accordion,
        // …and a tree, for the list's reason exactly: rows on a card.
        UIWidgetType::TreeView,
    };

    for (int t = 0; t < static_cast<int>(UIWidgetType::COUNT); ++t)
    {
        UIWidgetTree tree;
        tree.canvasWidth = 400.0f; tree.canvasHeight = 200.0f;
        tree.scaleMode = UICanvasScaleMode::ConstantPixel;
        const int id = tree.add(static_cast<UIWidgetType>(t));
        UIElement* e = tree.find(id);
        REQUIRE(e);
        uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 60.0f;

        const bool expected =
            std::find(kSurfaces.begin(), kSurfaces.end(),
                      static_cast<UIWidgetType>(t)) != kSurfaces.end();
        CAPTURE(e->typeName());
        CHECK(e->hasSurfaceStyle() == expected);

        // The rows that ride on a surface, pinned by name. They appear together
        // and nowhere else, so a new "Schicht 0" property has to be added here
        // on purpose rather than quietly showing up on a Text label.
        static const std::vector<std::string> kSurfaceRows = {
            "Corner Radius", "Corner TL", "Corner TR", "Corner BR", "Corner BL",
            "Border Width", "Border Color",
            "Gradient", "Gradient Color", "Gradient Angle", "Gradient Shape",
            "Shadow", "Shadow Color", "Shadow Blur", "Shadow Offset",
            "Inner Shadow", "Inner Shadow Color", "Inner Shadow Blur" };
        const std::vector<UIPropDesc> all = e->allProperties();
        for (const std::string& row : kSurfaceRows)
        {
            CAPTURE(row);
            CHECK(std::any_of(all.begin(), all.end(),
                              [&](const UIPropDesc& d){ return d.name == row; }) == expected);
        }

        // …and the claim has to be TRUE: whatever says it has a surface must
        // actually draw one that covers its whole rect, or the stamp misses it.
        std::vector<UIRenderObject> out;
        UIElementRenderState st;
        UIWidgetRect px{ 0.0f, 0.0f, 200.0f, 60.0f };
        e->render(px, st, UUID{}, 1.0f, out);
        if (!e->hasSurfaceStyle()) continue;
        REQUIRE_FALSE(out.empty());
        CHECK(out[0].type == 0);
        CHECK(out[0].size.x == doctest::Approx(px.w));
        CHECK(out[0].size.y == doctest::Approx(px.h));
    }
}

TEST_CASE("A border lands on the element's surface and nowhere else")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

    const int panel = authored.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement* e = authored.find(panel);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 100.0f;
        e->borderWidth = 2.0f;
        e->borderColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
    }
    // A progress bar draws a track AND a fill on top of it. Only the track is
    // the surface; outlining the fill would draw a box around a moving bar.
    const int bar = authored.add(HE::UIWidgetType::ProgressBar);
    {
        HE::UIElement* e = authored.find(bar);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 120.0f; e->sizeX = 200.0f; e->sizeY = 20.0f;
        e->borderWidth = 3.0f;
        if (auto* pb = dynamic_cast<HE::UIProgressBar*>(e)) pb->value = 0.5f;
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);

    int bordered = 0;
    for (const UIRenderObject& o : out)
        if (o.borderWidth > 0.0f) ++bordered;
    // One per element, not one per quad: the panel's background and the bar's
    // track. The fill drawn on top of the track is NOT the surface.
    CHECK(bordered == 2);

    // The panel's own quad carries the authored width and colour.
    bool sawPanel = false;
    for (const UIRenderObject& o : out)
        if (o.borderWidth > 0.0f && o.size.x == doctest::Approx(200.0f) &&
            o.size.y == doctest::Approx(100.0f))
        {
            sawPanel = true;
            CHECK(o.borderWidth == doctest::Approx(2.0f));
            CHECK(o.borderColor.r == doctest::Approx(1.0f));
            CHECK(o.borderColor.g == doctest::Approx(0.0f));
        }
    CHECK(sawPanel);

    // Glyph quads never carry one — an outlined letter is not a border.
    for (const UIRenderObject& o : out)
        if (o.type == 2) CHECK(o.borderWidth == doctest::Approx(0.0f));
}

// ─── A button is a surface with children ─────────────────────────────────────

TEST_CASE("A button's old caption becomes a Text child, once")
{
    // A widget authored under the old rule: the caption lives on the Button.
    const std::string legacy = R"({
        "canvasWidth": 400, "canvasHeight": 200, "scaleMode": 5, "nextId": 2,
        "elements": [ { "id": 1, "type": "Button", "x": 0, "y": 0, "w": 200, "h": 60,
                        "text": "PLAY", "fontSize": 24,
                        "textColor": [1.0, 0.5, 0.25, 1.0] } ]
    })";

    HE::UIWidgetTree t;
    REQUIRE(HE::uiWidgetTreeFromJson(legacy, t));
    REQUIRE(t.elements.size() == 2);           // the button, plus its new label

    const HE::UIElement* label = nullptr;
    for (const auto& e : t.elements)
        if (e->type() == HE::UIWidgetType::Text) label = e.get();
    REQUIRE(label);
    CHECK(label->parentId == 1);               // a child OF the button
    CHECK_FALSE(label->hitTestable);           // and never steals its click
    const auto* txt = dynamic_cast<const HE::UIText*>(label);
    REQUIRE(txt);
    CHECK(txt->text == "PLAY");
    CHECK(txt->fontSize == doctest::Approx(24.0f));
    CHECK(txt->color.g == doctest::Approx(0.5f));

    // Saving drops the legacy keys, so loading the result again must NOT add a
    // second label. Running twice is the classic migration bug.
    const std::string resaved = HE::uiWidgetTreeToJson(t);
    HE::UIWidgetTree again;
    REQUIRE(HE::uiWidgetTreeFromJson(resaved, again));
    int labels = 0;
    for (const auto& e : again.elements)
        if (e->type() == HE::UIWidgetType::Text) ++labels;
    CHECK(labels == 1);
}

TEST_CASE("A button draws only its surface, and its children draw on it")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

    const int btn = authored.add(HE::UIWidgetType::Button);
    {
        HE::UIElement* e = authored.find(btn);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 60.0f;
    }
    // Two children, anchored inside the button — an icon left, a caption filling
    // the rest. This is the layout a built-in centred string could never do.
    const int icon = authored.add(HE::UIWidgetType::Image);
    {
        HE::UIElement* e = authored.find(icon);
        e->parentId = btn;
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 8.0f; e->posY = 14.0f; e->sizeX = 32.0f; e->sizeY = 32.0f;
    }
    const int label = authored.add(HE::UIWidgetType::Text);
    {
        HE::UIElement* e = authored.find(label);
        e->parentId = btn;
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 48.0f; e->posY = 18.0f; e->sizeX = 140.0f; e->sizeY = 24.0f;
        if (auto* t = dynamic_cast<HE::UIText*>(e)) { t->text = "Go"; t->autoSize = false; }
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);

    // The icon is positioned RELATIVE to the button, not to the canvas.
    bool sawIcon = false;
    for (const UIRenderObject& o : out)
        if (o.type == 0 && o.size.x == doctest::Approx(32.0f) &&
            o.size.y == doctest::Approx(32.0f))
        {
            sawIcon = true;
            CHECK(o.position.x == doctest::Approx(8.0f));
            CHECK(o.position.y == doctest::Approx(14.0f));
        }
    CHECK(sawIcon);
    // …and the caption's glyphs are there, drawn by the Text child.
    CHECK(countGlyphs(out) == 2);   // "Go"

    // The click still belongs to the button: a Text child is not interactive, so
    // it is transparent to the pointer.
    CHECK(wm.processPointer(400.0f, 200.0f, 100.0f, 30.0f, false, true));
}

TEST_CASE("The corner radius is authored, and old widgets keep their look")
{
    // The types that used to hard-code one keep it as their default, so a widget
    // saved before the radius was a property renders unchanged.
    // Every corner, because the default is one number on all four.
    auto allFour = [](const HE::UIElement& e, float v)
    {
        CHECK(e.cornerRadius.x == doctest::Approx(v));
        CHECK(e.cornerRadius.y == doctest::Approx(v));
        CHECK(e.cornerRadius.z == doctest::Approx(v));
        CHECK(e.cornerRadius.w == doctest::Approx(v));
        CHECK(e.uniformCornerRadius());
    };
    allFour(HE::UIButton(),      6.0f);
    allFour(HE::UITextInput(),   4.0f);
    allFour(HE::UIComboBox(),    4.0f);
    allFour(HE::UIProgressBar(), 4.0f);
    // A Panel could not be rounded at all before; it starts square.
    allFour(HE::UIPanel(), 0.0f);

    // An element whose JSON predates the property must not read back as 0 —
    // absent means "the type's default", not "square".
    HE::UIWidgetTree t;
    const int b = t.add(HE::UIWidgetType::Button);
    const std::string json = HE::uiWidgetTreeToJson(t);
    CHECK(json.find("cornerRadius") == std::string::npos);  // 6 is the default, not written
    HE::UIWidgetTree loaded;
    REQUIRE(HE::uiWidgetTreeFromJson(json, loaded));
    allFour(*loaded.find(b), 6.0f);

    // …and an authored one round-trips, still through the ORIGINAL scalar key:
    // one rounding on all four corners is what nearly every widget has, and it
    // must not start costing a four-element array on disk.
    t.find(b)->cornerRadius = glm::vec4(12.0f);
    const std::string uniform = HE::uiWidgetTreeToJson(t);
    CHECK(uniform.find("\"cornerRadius\"") != std::string::npos);
    CHECK(uniform.find("cornerRadii")      == std::string::npos);
    HE::UIWidgetTree loaded2;
    REQUIRE(HE::uiWidgetTreeFromJson(uniform, loaded2));
    allFour(*loaded2.find(b), 12.0f);
}

TEST_CASE("Corners round one at a time")
{
    HE::UIWidgetTree t;
    const int b = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(b);

    // The single name is all four at once — what a script or a theme means when
    // it says "round this" — and reads back as the corner it would have set.
    e.setPropAny("Corner Radius", HE::UIPropValue::ofFloat(9.0f));
    CHECK(e.uniformCornerRadius());
    CHECK(e.getPropAny("Corner Radius").f == doctest::Approx(9.0f));

    // The four named rows address one corner each, in CSS order.
    e.setPropAny("Corner TR", HE::UIPropValue::ofFloat(0.0f));
    e.setPropAny("Corner BR", HE::UIPropValue::ofFloat(0.0f));
    CHECK(e.cornerRadius.x == doctest::Approx(9.0f));   // TL
    CHECK(e.cornerRadius.y == doctest::Approx(0.0f));   // TR
    CHECK(e.cornerRadius.z == doctest::Approx(0.0f));   // BR
    CHECK(e.cornerRadius.w == doctest::Approx(9.0f));   // BL
    CHECK_FALSE(e.uniformCornerRadius());
    CHECK(e.maxCornerRadius() == doctest::Approx(9.0f));

    // Four different corners are the one case that costs the array, and it
    // round-trips.
    const std::string json = HE::uiWidgetTreeToJson(t);
    CHECK(json.find("cornerRadii") != std::string::npos);
    HE::UIWidgetTree loaded;
    REQUIRE(HE::uiWidgetTreeFromJson(json, loaded));
    const HE::UIElement& r = *loaded.find(b);
    CHECK(r.cornerRadius.x == doctest::Approx(9.0f));
    CHECK(r.cornerRadius.y == doctest::Approx(0.0f));
    CHECK(r.cornerRadius.z == doctest::Approx(0.0f));
    CHECK(r.cornerRadius.w == doctest::Approx(9.0f));

    // A widget written before the array existed carries the scalar key, and it
    // still means all four corners.
    HE::UIWidgetTree old;
    REQUIRE(HE::uiWidgetTreeFromJson(
        R"({"canvasWidth":100,"canvasHeight":100,"nextId":2,"elements":[
            {"id":1,"parent":0,"type":"Panel","cornerRadius":7.0}]})", old));
    const HE::UIElement& o = *old.find(1);
    CHECK(o.uniformCornerRadius());
    CHECK(o.cornerRadius.x == doctest::Approx(7.0f));
}

TEST_CASE("The corner radius reaches the quad exactly once")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = authored.add(HE::UIWidgetType::Button);
    {
        HE::UIElement* e = authored.find(btn);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 60.0f;
        e->cornerRadius = glm::vec4(10.0f);
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);

    // The background carries the authored radius — the element's render() no
    // longer passes one of its own, so this cannot be a doubled value.
    REQUIRE_FALSE(out.empty());
    bool sawSurface = false;
    for (const UIRenderObject& o : out)
        if (o.type == 0 && o.size.x == doctest::Approx(200.0f) &&
            o.size.y == doctest::Approx(60.0f))
        {
            sawSurface = true;
            CHECK(o.cornerRadius.x == doctest::Approx(10.0f));
            CHECK(o.cornerRadius.z == doctest::Approx(10.0f));
        }
    CHECK(sawSurface);
}

TEST_CASE("A gradient rides on the same surface as the border")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

    const int panel = authored.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement* e = authored.find(panel);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 100.0f;
        e->gradient      = true;
        e->gradientColor = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
        e->gradientAngle = 90.0f;
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);

    int gradients = 0;
    for (const UIRenderObject& o : out)
        if (o.gradient)
        {
            ++gradients;
            CHECK(o.gradientColor.g == doctest::Approx(1.0f));
            // The angle is not a length: a scaled canvas must not turn it.
            CHECK(o.gradientAngleDeg == doctest::Approx(90.0f));
        }
    CHECK(gradients == 1);
}

// The second gradient shape. Linear is what every gradient authored so far is,
// so "absent" has to keep meaning exactly that on disk.
TEST_CASE("A gradient can be radial instead of linear")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& e = *t.find(id);
    e.gradient = true;
    e.gradientColor = glm::vec4(0.1f, 0.2f, 0.3f, 1.0f);
    CHECK(e.gradientShape == 0);                       // linear by default

    const std::string linear = HE::uiWidgetTreeToJson(t);
    CHECK(linear.find("gradientShape") == std::string::npos);

    e.setPropAny("Gradient Shape", HE::UIPropValue::ofInt(1));
    CHECK(e.gradientShape == 1);
    // Anything that is not the radial one is the linear one — the shape is a
    // choice of two, not an int a graph can put 7 into.
    e.setPropAny("Gradient Shape", HE::UIPropValue::ofInt(7));
    CHECK(e.gradientShape == 0);
    e.setPropAny("Gradient Shape", HE::UIPropValue::ofInt(1));

    HE::UIWidgetTree loaded;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), loaded));
    CHECK(loaded.find(id)->gradientShape == 1);
    CHECK(loaded.find(id)->getPropAny("Gradient Shape").i == 1);
}

// A drop shadow is one more quad, emitted UNDER the element and grown by its
// own blur so the falloff is not cut off at the shape's edge.
TEST_CASE("A drop shadow is a quad of its own, under the element")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = authored.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement* e = authored.find(panel);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 50.0f; e->posY = 40.0f; e->sizeX = 200.0f; e->sizeY = 60.0f;
        e->cornerRadius = glm::vec4(6.0f);
        e->shadow = true;
        e->shadowColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.5f);
        e->shadowBlur = 8.0f;
        e->shadowOffsetX = 2.0f; e->shadowOffsetY = 4.0f;
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);
    REQUIRE(out.size() >= 2);

    // First the shadow, then the surface — painter order, no insert.
    const UIRenderObject& sh = out[0];
    const UIRenderObject& surf = out[1];
    CHECK(sh.blur == doctest::Approx(8.0f));
    CHECK(sh.color.a == doctest::Approx(0.5f));
    // Offset applied, then grown by the blur on every side.
    CHECK(sh.position.x == doctest::Approx(50.0f + 2.0f - 8.0f));
    CHECK(sh.position.y == doctest::Approx(40.0f + 4.0f - 8.0f));
    CHECK(sh.size.x == doctest::Approx(200.0f + 16.0f));
    CHECK(sh.size.y == doctest::Approx(60.0f + 16.0f));
    // Same rounding as the thing casting it.
    CHECK(sh.cornerRadius.x == doctest::Approx(6.0f));
    // The element itself is untouched by any of it.
    CHECK(surf.blur == doctest::Approx(0.0f));
    CHECK(surf.position.x == doctest::Approx(50.0f));
    CHECK(surf.size.x == doctest::Approx(200.0f));

    // Switched off, there is no extra quad at all — a shadow nobody asked for
    // must not cost a draw.
    wm.clear();
    authored.find(panel)->shadow = false;
    registerWidget(cm, authored);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    out.clear();
    wm.extract(400.0f, 200.0f, out);
    CHECK(out.size() == 1);
    CHECK(out[0].blur == doctest::Approx(0.0f));
}

// The inner one is not a second quad: it has to be cut off by the surface's own
// shape, so it rides on the surface quad like the border and the gradient do.
TEST_CASE("An inner shadow rides on the surface it darkens")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // A progress bar draws a track AND a fill. Only the track is the surface.
    const int bar = authored.add(HE::UIWidgetType::ProgressBar);
    {
        HE::UIElement* e = authored.find(bar);
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 200.0f; e->sizeY = 20.0f;
        e->innerShadow = true;
        e->innerShadowBlur = 5.0f;
        e->innerShadowColor = glm::vec4(0.0f, 0.0f, 0.0f, 0.6f);
        if (auto* pb = dynamic_cast<HE::UIProgressBar*>(e)) pb->value = 0.5f;
    }
    registerWidget(cm, authored);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);

    int shaded = 0;
    for (const UIRenderObject& o : out)
        if (o.innerShadowBlur > 0.0f)
        {
            ++shaded;
            CHECK(o.innerShadowBlur == doctest::Approx(5.0f));
            CHECK(o.innerShadowColor.a == doctest::Approx(0.6f));
            CHECK(o.size.x == doctest::Approx(200.0f));   // the track, not the fill
        }
    CHECK(shaded == 1);
}

TEST_CASE("Both shadows survive a save and a load")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& e = *t.find(id);

    // Nothing switched on writes nothing — an old widget saves byte-identically.
    CHECK(HE::uiWidgetTreeToJson(t).find("shadow") == std::string::npos);

    e.setPropAny("Shadow", HE::UIPropValue::ofBool(true));
    e.setPropAny("Shadow Blur", HE::UIPropValue::ofFloat(12.0f));
    e.setPropAny("Shadow Offset", HE::UIPropValue::ofVec2({ 3.0f, -2.0f }));
    e.setPropAny("Shadow Color", HE::UIPropValue::ofColor({ 0.1f, 0.2f, 0.3f, 0.7f }));
    e.setPropAny("Inner Shadow", HE::UIPropValue::ofBool(true));
    e.setPropAny("Inner Shadow Blur", HE::UIPropValue::ofFloat(4.0f));
    // A blur is a distance and cannot be negative, whoever asks.
    e.setPropAny("Shadow Blur", HE::UIPropValue::ofFloat(-5.0f));
    CHECK(e.shadowBlur == doctest::Approx(0.0f));
    e.setPropAny("Shadow Blur", HE::UIPropValue::ofFloat(12.0f));

    HE::UIWidgetTree loaded;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), loaded));
    const HE::UIElement& r = *loaded.find(id);
    CHECK(r.shadow);
    CHECK(r.shadowBlur == doctest::Approx(12.0f));
    CHECK(r.shadowOffsetX == doctest::Approx(3.0f));
    CHECK(r.shadowOffsetY == doctest::Approx(-2.0f));
    CHECK(r.shadowColor.a == doctest::Approx(0.7f));
    CHECK(r.innerShadow);
    CHECK(r.innerShadowBlur == doctest::Approx(4.0f));
}

TEST_CASE("A border survives a save and a load")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::Panel);
    t.find(id)->borderWidth = 4.0f;
    t.find(id)->borderColor = glm::vec4(0.2f, 0.4f, 0.6f, 0.8f);

    HE::UIWidgetTree loaded;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), loaded));
    const HE::UIElement* e = loaded.find(id);
    REQUIRE(e);
    CHECK(e->borderWidth == doctest::Approx(4.0f));
    CHECK(e->borderColor.b == doctest::Approx(0.6f));
    CHECK(e->borderColor.a == doctest::Approx(0.8f));

    // A gradient round-trips the same way.
    HE::UIWidgetTree g;
    const int gid = g.add(HE::UIWidgetType::Panel);
    g.find(gid)->gradient      = true;
    g.find(gid)->gradientColor = glm::vec4(0.1f, 0.2f, 0.3f, 0.4f);
    g.find(gid)->gradientAngle = 45.0f;
    HE::UIWidgetTree gLoaded;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(g), gLoaded));
    REQUIRE(gLoaded.find(gid));
    CHECK(gLoaded.find(gid)->gradient);
    CHECK(gLoaded.find(gid)->gradientAngle == doctest::Approx(45.0f));
    CHECK(gLoaded.find(gid)->gradientColor.b == doctest::Approx(0.3f));

    // An element without either writes nothing, so a widget authored before
    // these existed saves byte-identically.
    HE::UIWidgetTree plainTree;
    plainTree.add(HE::UIWidgetType::Panel);
    const std::string json = HE::uiWidgetTreeToJson(plainTree);
    CHECK(json.find("borderWidth") == std::string::npos);
    CHECK(json.find("gradient") == std::string::npos);
}

TEST_CASE("Creating a widget does not show it")
{
    TempWidgetDir dir;
    ContentManager cm{ dir.path.string() };
    HE::UIWidgetTree authored;
    authored.canvasWidth = 400.0f; authored.canvasHeight = 200.0f;
    authored.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = authored.add(HE::UIWidgetType::Panel);
    HE::uiSetAnchorPreset(*authored.find(panel), 0);
    authored.find(panel)->posX = authored.find(panel)->posY = 0.0f;
    authored.find(panel)->sizeX = authored.find(panel)->sizeY = 100.0f;
    registerWidget(cm, authored);

    WidgetManager wm;
    const int id = wm.createWidget(cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // It exists…
    CHECK(wm.count() == 1);
    CHECK(wm.isAlive(id));
    // …and it is NOT on screen, which is the whole point: Create Widget makes an
    // instance of the class, Show Widget is what puts it up.
    CHECK_FALSE(wm.isVisible(id));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);
    CHECK(out.empty());

    wm.showWidget(id);
    CHECK(wm.isVisible(id));
    out.clear();
    wm.extract(400.0f, 200.0f, out);
    CHECK_FALSE(out.empty());
}

TEST_CASE("Text field: word-wise movement and deletion")
{
    TextFieldFixture f("the quick brown fox");
    using TE = WidgetManager::TextEdit;
    REQUIRE(f.caret() == 19);

    // Ctrl+Left walks back over whole words, including the separator it starts in.
    CHECK(f.wm.editFocusedText(TE::WordLeft, false));
    CHECK(f.caret() == 16);                       // start of "fox"
    CHECK(f.wm.editFocusedText(TE::WordLeft, false));
    CHECK(f.caret() == 10);                       // start of "brown"

    // …and Ctrl+Right forward to the END of a word, not to the next start —
    // that is the difference nobody notices until the caret lands wrong.
    CHECK(f.wm.editFocusedText(TE::WordRight, false));
    CHECK(f.caret() == 15);                       // end of "brown"

    // With shift it drags a selection along instead of collapsing it.
    CHECK(f.wm.editFocusedText(TE::WordRight, true));
    CHECK(f.wm.focusedSelection() == " fox");

    // The edges say "nothing happened" rather than pretending.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    CHECK_FALSE(f.wm.editFocusedText(TE::WordLeft, false));
    CHECK(f.wm.editFocusedText(TE::End, false));
    CHECK_FALSE(f.wm.editFocusedText(TE::WordRight, false));

    // Ctrl+Backspace takes the word before the caret.
    CHECK(f.wm.editFocusedText(TE::DeleteWordLeft, false));
    CHECK(f.text() == "the quick brown ");
    CHECK(f.caret() == 16);
    CHECK(f.wm.editFocusedText(TE::DeleteWordLeft, false));
    CHECK(f.text() == "the quick ");
}

TEST_CASE("Text field: dragging selects, double-click takes a word")
{
    TextFieldFixture f("hello world");
    // The fixture's click left the caret at the end. Press near the left edge to
    // put the anchor there, then drag right without releasing.
    REQUIRE(f.wm.processPointer(400.0f, 200.0f, 8.0f, 20.0f, true, true));
    const std::string dragged = [&] {
        // A held pointer that moves extends the selection; the anchor stays put.
        f.wm.processPointer(400.0f, 200.0f, 60.0f, 20.0f, true, true);
        return f.wm.focusedSelection();
    }();
    CHECK_FALSE(dragged.empty());
    CHECK(std::string("hello world").rfind(dragged, 0) == 0);   // a prefix of the text
    f.wm.processPointer(400.0f, 200.0f, 60.0f, 20.0f, false, true);

    // A double-click selects the word under it rather than a run of pixels.
    REQUIRE(f.wm.selectWordAtPointer(400.0f, 200.0f, 8.0f, 20.0f));
    CHECK(f.wm.focusedSelection() == "hello");

    // …and the triple-click path takes everything.
    CHECK(f.wm.selectAllFocused());
    CHECK(f.wm.focusedSelection() == "hello world");
}

TEST_CASE("Text field: long text scrolls under the caret and clicks still land")
{
    // A field far narrower than its text: 400 px of canvas, and enough text that
    // the end of it cannot be on screen at the same time as the start.
    // ~740 px of Roboto at the field's 18 px against 388 px of visible strip:
    // comfortably past the edge, so the scroll cannot be an accident of rounding.
    TextFieldFixture f("the quick brown fox jumps over the lazy dog again and again, "
                       "and once more for good measure, and then a little further");
    using TE = WidgetManager::TextEdit;
    std::vector<UIRenderObject> out;
    // The fixture's click landed wherever 395 px into the text is, which for a
    // string this long is the middle — so the caret is asked to the END first.
    // That is the position the field cannot show without scrolling.
    CHECK(f.wm.editFocusedText(TE::End, false));
    f.wm.extract(400.0f, 200.0f, out);
    CHECK(f.scrollPx() > 0.0f);

    // Every glyph the field emits is clipped to the field, so nothing spills out
    // sideways over whatever sits next to it.
    bool sawClippedGlyph = false;
    for (const UIRenderObject& o : out)
        if (o.type == 2 && o.clipRect.z > 0.0f) sawClippedGlyph = true;
    CHECK(sawClippedGlyph);

    // Home brings it back to the start on the next draw.
    CHECK(f.wm.editFocusedText(TE::Home, false));
    out.clear();
    f.wm.extract(400.0f, 200.0f, out);
    CHECK(f.scrollPx() == doctest::Approx(0.0f));

    // Back to the end, then click near the right edge: the caret must land in
    // the LAST word, not where that pixel would be in unscrolled text.
    CHECK(f.wm.editFocusedText(TE::End, false));
    out.clear();
    f.wm.extract(400.0f, 200.0f, out);
    REQUIRE(f.scrollPx() > 0.0f);
    REQUIRE(f.wm.setCaretFromPointer(400.0f, 200.0f, 390.0f, 20.0f));
    CHECK(f.caret() > 40);
}

TEST_CASE("Text field: multi-byte characters move and delete as one")
{
    TextFieldFixture f("aäb");
    using TE = WidgetManager::TextEdit;
    CHECK(f.text().size() == 4);                 // a + 2-byte ä + b

    CHECK(f.wm.editFocusedText(TE::Home, false));
    CHECK(f.wm.editFocusedText(TE::Right, false));
    CHECK(f.caret() == 1);
    CHECK(f.wm.editFocusedText(TE::Right, false));
    CHECK(f.caret() == 3);                       // stepped OVER the ä, not into it
    f.wm.inputBackspace();
    CHECK(f.text() == "ab");                     // the whole ä went

    // Typing one is one character too.
    f.wm.inputText("ü");
    CHECK(f.text() == "aüb");
    CHECK(f.caret() == 3);
}

TEST_CASE("Text field: Max Length counts characters, and stops typing")
{
    TextFieldFixture f("", /*maxLength=*/3);
    f.wm.inputText("ab");
    f.wm.inputText("cd");                        // only "c" fits
    CHECK(f.text() == "abc");
    f.wm.inputText("x");
    CHECK(f.text() == "abc");

    // Characters, not bytes: three accented letters fit just as three plain
    // ones do.
    TextFieldFixture g("", 3);
    g.wm.inputText("äöüß");
    CHECK(g.text() == "äöü");
}

TEST_CASE("Text field: Editable and Selectable are switches, not decoration")
{
    using TE = WidgetManager::TextEdit;
    // Read-only: shows and selects, takes nothing in.
    TextFieldFixture ro("locked", 0, /*editable=*/false, /*selectable=*/true);
    ro.wm.inputText("x");
    CHECK(ro.text() == "locked");
    ro.wm.inputBackspace();
    CHECK(ro.text() == "locked");
    CHECK_FALSE(ro.wm.editFocusedText(TE::Delete, false));
    CHECK(ro.wm.editFocusedText(TE::SelectAll, false));      // …but selecting works
    CHECK(ro.wm.focusedSelection() == "locked");
    CHECK_FALSE(ro.wm.deleteFocusedSelection());             // and cutting does not
    CHECK(ro.text() == "locked");
    // The caret still moves — that is what makes it readable rather than dead.
    CHECK(ro.wm.editFocusedText(TE::Home, false));
    CHECK(ro.caret() == 0);

    // Selection off: typing works, selecting does not.
    TextFieldFixture ns("abc", 0, true, /*selectable=*/false);
    CHECK_FALSE(ns.wm.editFocusedText(TE::SelectAll, false));
    CHECK(ns.wm.focusedSelection().empty());
    CHECK(ns.wm.editFocusedText(TE::Home, false));
    CHECK(ns.wm.editFocusedText(TE::Right, true));           // shift does not extend
    CHECK(ns.wm.focusedSelection().empty());
    CHECK(ns.caret() == 1);
    ns.wm.inputText("Z");
    CHECK(ns.text() == "aZbc");
}

TEST_CASE("UITextInput: the new switches round-trip, defaults write nothing")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::TextInput);
    auto* ti = dynamic_cast<HE::UITextInput*>(t.find(id));
    REQUIRE(ti != nullptr);
    CHECK(ti->editable);
    CHECK(ti->selectable);
    CHECK_FALSE(ti->password);
    const std::string plain = HE::uiWidgetTreeToJson(t);
    CHECK(plain.find("password") == std::string::npos);
    CHECK(plain.find("editable") == std::string::npos);
    CHECK(plain.find("selectable") == std::string::npos);
    CHECK(plain.find("maxLength") == std::string::npos);

    ti->password = true; ti->editable = false; ti->selectable = false;
    ti->maxLength = 12;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    auto* back = dynamic_cast<HE::UITextInput*>(r.find(id));
    REQUIRE(back != nullptr);
    CHECK(back->password);
    CHECK_FALSE(back->editable);
    CHECK_FALSE(back->selectable);
    CHECK(back->maxLength == 12);
    // …and by name, so a script can lock a field while a dialog is busy.
    back->setPropAny("Editable", HE::UIPropValue::ofBool(true));
    CHECK(back->editable);
    CHECK(back->getPropAny("Password").b);
}

TEST_CASE("UICheckBox: the tick box is sized by the label, not by the element")
{
    HE::UICheckBox cb;
    cb.label = "";
    cb.fontSize = 20.0f;

    // A checkbox stretched over a whole side — to place its label, say — used
    // to grow a tick box as tall as the element, which is what a stretched
    // anchor makes it. It stays label-sized.
    std::vector<UIRenderObject> tall;
    cb.render({ 0.0f, 0.0f, 400.0f, 300.0f }, {}, HE::UUID{}, 1.0f, tall);
    REQUIRE_FALSE(tall.empty());
    CHECK(tall[0].size.x == doctest::Approx(23.0f));   // 20 * 1.15
    CHECK(tall[0].size.y == doctest::Approx(23.0f));
    // …and it sits in the middle of the element rather than at its top.
    CHECK(tall[0].position.y == doctest::Approx((300.0f - 23.0f) * 0.5f));

    // A deliberately tiny one is still capped by the element.
    std::vector<UIRenderObject> small;
    cb.render({ 0.0f, 0.0f, 100.0f, 10.0f }, {}, HE::UUID{}, 1.0f, small);
    REQUIRE_FALSE(small.empty());
    CHECK(small[0].size.y == doctest::Approx(10.0f));

    // The pixel scale reaches it too: at half scale the box halves with the
    // text instead of staying put.
    std::vector<UIRenderObject> scaled;
    cb.render({ 0.0f, 0.0f, 400.0f, 300.0f }, {}, HE::UUID{}, 0.5f, scaled);
    REQUIRE_FALSE(scaled.empty());
    CHECK(scaled[0].size.x == doctest::Approx(11.5f));
}

TEST_CASE("WidgetRef: a same-size slot draws exactly what the widget draws alone")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The strongest statement there is about embedding: put a widget in a slot
    // the size of its own canvas and every quad has to land where it lands when
    // that widget IS the page. A checkbox anchored to the whole right side is
    // in here on purpose — a stretched anchor is where an off-by-a-factor hides.
    HE::UIWidgetTree sub;
    sub.canvasWidth = 1000.0f; sub.canvasHeight = 600.0f;
    sub.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    {
        const int cb = sub.add(HE::UIWidgetType::CheckBox);
        HE::UIElement& e = *sub.find(cb);
        e.setProp("Label", HE::UIPropValue::ofString("Ay"));
        HE::uiSetAnchorPreset(e, 14);                 // right edge, stretched down
        HE::uiSetAnchorInsetsY(e, 280.0f, 280.0f);    // → 40 tall
        e.pivotX = 1.0f;
        e.posX = -20.0f; e.sizeX = 160.0f;
        const int b = sub.add(HE::UIWidgetType::Button);
        HE::UIElement& eb = *sub.find(b);
        eb.setProp("Text", HE::UIPropValue::ofString("Go"));
        HE::uiSetAnchorPreset(eb, 5);                 // centre point
        eb.posX = 0.0f; eb.posY = 0.0f; eb.sizeX = 200.0f; eb.sizeY = 60.0f;
    }
    registerWidgetAs(cm, "mem://sub.hasset", sub);

    // …as a page of its own.
    registerWidget(cm, sub);
    WidgetManager alone;
    REQUIRE(createShown(alone, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> a;
    alone.extract(1000.0f, 600.0f, a);
    REQUIRE_FALSE(a.empty());

    // …and embedded in a slot of exactly that size, at an offset.
    HE::UIWidgetTree page;
    page.canvasWidth = 2000.0f; page.canvasHeight = 1000.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { HE::UIElement& e = *page.find(ref);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 100.0f; e.posY = 50.0f; e.sizeX = 1000.0f; e.sizeY = 600.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://sub.hasset")); }
    registerWidget(cm, page);
    WidgetManager embedded;
    REQUIRE(createShown(embedded, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> b;
    embedded.extract(2000.0f, 1000.0f, b);

    REQUIRE(b.size() == a.size());
    for (size_t i = 0; i < a.size(); ++i)
    {
        INFO("quad ", i);
        CHECK(b[i].size.x == doctest::Approx(a[i].size.x));
        CHECK(b[i].size.y == doctest::Approx(a[i].size.y));
        CHECK(b[i].position.x == doctest::Approx(a[i].position.x + 100.0f));
        CHECK(b[i].position.y == doctest::Approx(a[i].position.y + 50.0f));
    }
}

TEST_CASE("WidgetRef: two copies of one widget do not share element ids")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://row.hasset", rowWidget());

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    for (int i = 0; i < 2; ++i)
    {
        const int ref = page.add(HE::UIWidgetType::WidgetRef);
        HE::UIElement& e = *page.find(ref);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = static_cast<float>(i) * 100.0f;
        e.sizeX = 200.0f; e.sizeY = 60.0f;
        e.setProp("Widget", HE::UIPropValue::ofString("mem://row.hasset"));
    }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // Both rows exist and answer at their own place — if the ids had collided,
    // the second graft would have overwritten the first.
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f,  30.0f, true, true));
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 130.0f, true, true));
    CHECK_FALSE(wm.processPointer(400.0f, 400.0f, 100.0f, 250.0f, true, true));
}

// Two copies of one component beside each other are two copies, not a circle.
// The guard used to keep ONE chain and push a path before recursing — but the
// recursion re-scanned the whole tree, so it met the SIBLING references of the
// one it had just expanded while that one's path was still on the chain. Two
// cards of the same component on one page was enough, and the second one was
// refused with its content dropped.
TEST_CASE("WidgetRef: the same component twice on a page is not a circle")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://row.hasset", rowWidget());

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    for (int i = 0; i < 3; ++i)
    {
        const int ref = page.add(HE::UIWidgetType::WidgetRef);
        HE::UIElement& e = *page.find(ref);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = static_cast<float>(i) * 100.0f;
        e.sizeX = 200.0f; e.sizeY = 60.0f;
        e.setProp("Widget", HE::UIPropValue::ofString("mem://row.hasset"));
    }
    registerWidget(cm, page);

    // What actually broke was the MESSAGE, so that is what this asks about.
    // The old code recovered — a reference refused inside the recursion was
    // grafted anyway by the outer loop on its next turn — so every count and
    // every hit test came out right while the console filled with reports of a
    // circle that was not there. A false alarm about a broken document is worse
    // than a quiet bug: it sends somebody looking for damage that never
    // happened.
    int circleErrors = 0;
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void* user)
    {
        if (r.level >= HE::Log::Level::Error && r.message &&
            std::string(r.message).find("embeds itself") != std::string::npos)
            ++*static_cast<int*>(user);
    }, &circleErrors);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    HE::Log::removeSink(sink);
    REQUIRE(id != 0);
    CHECK(circleErrors == 0);

    // …and all three really are there, which is the half the old code also got
    // right and which must not regress while fixing the half it did not.
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f,  30.0f, true, true));
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 130.0f, true, true));
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 230.0f, true, true));
}

// …and one component embedding another, twice over, still is not. A page with
// two Cards where a Card holds a Section Header is the ordinary shape of the
// component library, and it exercises the chain two levels down.
TEST_CASE("WidgetRef: a component that embeds a component, used twice")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://leaf.hasset", rowWidget());

    // The middle widget: a page-sized panel holding one leaf.
    HE::UIWidgetTree mid;
    mid.canvasWidth = 200.0f; mid.canvasHeight = 60.0f;
    mid.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    { const int r = mid.add(HE::UIWidgetType::WidgetRef);
      HE::UIElement& e = *mid.find(r);
      HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
      HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
      HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
      e.setProp("Widget", HE::UIPropValue::ofString("mem://leaf.hasset")); }
    registerWidgetAs(cm, "mem://mid.hasset", mid);

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    for (int i = 0; i < 2; ++i)
    {
        const int ref = page.add(HE::UIWidgetType::WidgetRef);
        HE::UIElement& e = *page.find(ref);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posY = static_cast<float>(i) * 100.0f;
        e.sizeX = 200.0f; e.sizeY = 60.0f;
        e.setProp("Widget", HE::UIPropValue::ofString("mem://mid.hasset"));
    }
    registerWidget(cm, page);

    int circleErrors = 0;
    const int sink = HE::Log::addSink([](const HE::Log::Record& r, void* user)
    {
        if (r.level >= HE::Log::Level::Error && r.message &&
            std::string(r.message).find("embeds itself") != std::string::npos)
            ++*static_cast<int*>(user);
    }, &circleErrors);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    HE::Log::removeSink(sink);
    REQUIRE(id != 0);
    CHECK(circleErrors == 0);

    // FOUR grafts: two mids, and the leaf each of them brings. A chain that
    // described "what is open" instead of "what am I inside of" refused one of
    // them and left its page a row short.
    const HE::UIWidgetTree* t = wm.tree(id);
    REQUIRE(t);
    int refs = 0, embedded = 0;
    for (const auto& ep : t->elements)
        if (const auto* r = dynamic_cast<const HE::UIWidgetRef*>(ep.get()))
        { ++refs; if (r->embedded) ++embedded; }
    CHECK(refs == 4);
    CHECK(embedded == 4);
}

TEST_CASE("WidgetRef: nesting works and a circle is refused")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // inner ← middle ← page, three levels deep.
    registerWidgetAs(cm, "mem://inner.hasset", rowWidget());
    HE::UIWidgetTree middle;
    middle.canvasWidth = 200.0f; middle.canvasHeight = 100.0f;
    { const int r = middle.add(HE::UIWidgetType::WidgetRef);
      HE::UIElement& e = *middle.find(r);
      HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
      HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
      HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
      e.setProp("Widget", HE::UIPropValue::ofString("mem://inner.hasset")); }
    registerWidgetAs(cm, "mem://middle.hasset", middle);

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    { const int r = page.add(HE::UIWidgetType::WidgetRef);
      HE::UIElement& e = *page.find(r);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 100.0f;
      e.setProp("Widget", HE::UIPropValue::ofString("mem://middle.hasset")); }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    // The button three levels down arrived and fills the outermost slot.
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 50.0f, true, true));

    // A widget that embeds ITSELF is refused instead of expanding forever.
    HE::UIWidgetTree loop;
    loop.canvasWidth = 100.0f; loop.canvasHeight = 100.0f;
    { const int r = loop.add(HE::UIWidgetType::WidgetRef);
      loop.find(r)->setProp("Widget", HE::UIPropValue::ofString("mem://loop.hasset")); }
    registerWidgetAs(cm, "mem://loop.hasset", loop);
    WidgetManager wm2;
    const int loopId = wm2.createWidget(cm, "mem://loop.hasset");
    CHECK(loopId != 0);        // it still exists…
    std::vector<UIRenderObject> out;
    wm2.extract(400.0f, 400.0f, out);
    CHECK(out.empty());        // …it just brought nothing in
}

TEST_CASE("WidgetRef: a missing or empty reference is survivable")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    const int empty = page.add(HE::UIWidgetType::WidgetRef);   // no path at all
    const int gone  = page.add(HE::UIWidgetType::WidgetRef);
    page.find(gone)->setProp("Widget", HE::UIPropValue::ofString("mem://nope.hasset"));
    (void)empty;
    registerWidget(cm, page);

    WidgetManager wm;
    CHECK(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    CHECK(out.empty());
}

TEST_CASE("WidgetRef: each copy's logic runs on its own copy")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A row that reacts to itself: clicking its button writes "OK" into its own
    // text. Two copies of it must not write into each other.
    HE::UIWidgetTree row;
    row.canvasWidth = 200.0f; row.canvasHeight = 100.0f;
    const int txt = row.add(HE::UIWidgetType::Text);
    { HE::UIElement& e = *row.find(txt);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 50.0f; }
    const int btn = row.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *row.find(btn);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 50.0f; e.sizeX = 200.0f; e.sizeY = 50.0f; }

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidgetAs(cm, "mem://row.hasset", row, &g);

    // Two of them, stacked. The page itself has no logic at all.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    for (int i = 0; i < 2; ++i)
    {
        const int r = page.add(HE::UIWidgetType::WidgetRef);
        HE::UIElement& e = *page.find(r);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = static_cast<float>(i) * 100.0f;
        e.sizeX = 200.0f; e.sizeY = 100.0f;
        e.setProp("Widget", HE::UIPropValue::ofString("mem://row.hasset"));
    }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    CHECK(countGlyphs(out) == 0);        // both texts still empty

    // Click the FIRST row's button (y 50..100 of the first slot).
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 75.0f, true,  true));
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 75.0f, false, true));
    out.clear();
    wm.extract(400.0f, 400.0f, out);
    // Exactly one "OK" — the embedded graph wrote into ITS copy's text and not
    // into the other one's, which is the whole point of a script instance per
    // embed.
    CHECK(countGlyphs(out) == 2);

    // Now the second row: two "OK"s in total, not three.
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 175.0f, true,  true));
    CHECK(wm.processPointer(400.0f, 400.0f, 100.0f, 175.0f, false, true));
    out.clear();
    wm.extract(400.0f, 400.0f, out);
    CHECK(countGlyphs(out) == 4);
}

TEST_CASE("WidgetRef: the type round-trips and keeps its path")
{
    HE::UIWidgetTree t;
    const int r = t.add(HE::UIWidgetType::WidgetRef);
    t.find(r)->setProp("Widget", HE::UIPropValue::ofString("UI/HealthBar.hasset"));

    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.find(r) != nullptr);
    CHECK(back.find(r)->type() == HE::UIWidgetType::WidgetRef);
    CHECK(back.find(r)->getProp("Widget").s == "UI/HealthBar.hasset");
    // It draws nothing of its own — what shows up is the embedded tree.
    std::vector<UIRenderObject> out;
    back.find(r)->render({ 0,0,10,10 }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.empty());
}

// ═══ Keyboard / gamepad navigation ═══════════════════════════════════════════
// A menu has to be usable without a mouse. The focus moves SPATIALLY — the
// nearest interactive element in the pressed direction — so a grid of buttons
// navigates the way it looks instead of in the order it was authored in.

namespace
{
    // Four buttons at the corners of a 400x400 canvas, ids returned in the
    // order top-left, top-right, bottom-left, bottom-right.
    std::array<int, 4> cornerButtons(HE::UIWidgetTree& t)
    {
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const float xs[4] = { 20.0f, 250.0f, 20.0f, 250.0f };
        const float ys[4] = { 20.0f,  20.0f, 250.0f, 250.0f };
        std::array<int, 4> ids{};
        for (int i = 0; i < 4; ++i)
        {
            const int b = t.add(HE::UIWidgetType::Button);
            HE::UIElement& e = *t.find(b);
            e.setProp("Text", HE::UIPropValue::ofString(""));
            HE::uiSetAnchorPreset(e, 0);
            e.pivotX = e.pivotY = 0.0f;
            e.posX = xs[i]; e.posY = ys[i];
            e.sizeX = 120.0f; e.sizeY = 60.0f;
            ids[i] = b;
        }
        return ids;
    }
}

TEST_CASE("Navigation: the focus goes where the direction points")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const std::array<int, 4> b = cornerButtons(t);
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    using Nav = WidgetManager::NavDir;

    // Nothing focused yet: the first press takes the top-left one.
    CHECK(wm.focusedElement() == 0);
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[0]);

    CHECK(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[1]);
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[3]);
    CHECK(wm.navigate(Nav::Left, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[2]);
    CHECK(wm.navigate(Nav::Up, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[0]);

    // At the edge there is nothing in that direction: the key is NOT consumed,
    // which is how a caller knows it may still act on it.
    CHECK_FALSE(wm.navigate(Nav::Up, 400.0f, 400.0f));
    CHECK_FALSE(wm.navigate(Nav::Left, 400.0f, 400.0f));

    // A diagonal jumps across the corner instead of going round it.
    CHECK(wm.navigate(Nav::DownRight, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[3]);
    CHECK(wm.navigate(Nav::UpLeft, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[0]);
    CHECK_FALSE(wm.navigate(Nav::UpLeft, 400.0f, 400.0f));   // nothing lies that way

    // The stick: pushed out is ONE step however long it is held, and it steps
    // again once it has been let go (or points somewhere else).
    CHECK(wm.navigateStick(0.8f, 0.8f, 400.0f, 400.0f));       // down-right (y runs down)
    CHECK(wm.focusedElement() == b[3]);
    CHECK_FALSE(wm.navigateStick(0.8f, 0.8f, 400.0f, 400.0f));
    CHECK_FALSE(wm.navigateStick(0.4f, 0.4f, 400.0f, 400.0f));  // half way back: still held
    CHECK(wm.navigateStick(-1.0f, 0.05f, 400.0f, 400.0f));      // swept to the left: a step
    CHECK(wm.focusedElement() == b[2]);
    CHECK_FALSE(wm.navigateStick(0.0f, 0.0f, 400.0f, 400.0f));  // let go moves nothing…
    CHECK(wm.navigateStick(0.0f, -1.0f, 400.0f, 400.0f));       // …and arms the next push
    CHECK(wm.focusedElement() == b[0]);
    // Held on the line between two directions it does not flip back and forth:
    // 20° is "right", 25° is past the border but not by enough, 130° is a turn.
    wm.navigateStick(0.0f, 0.0f, 400.0f, 400.0f);
    CHECK(wm.navigateStick(0.940f, 0.342f, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[1]);
    CHECK_FALSE(wm.navigateStick(0.906f, 0.423f, 400.0f, 400.0f));
    CHECK_FALSE(wm.navigateStick(0.940f, 0.342f, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[1]);
    CHECK(wm.navigateStick(-0.643f, 0.766f, 400.0f, 400.0f));   // 130°: down-left, to the far corner
    CHECK(wm.focusedElement() == b[2]);
}

TEST_CASE("Navigation: disabled, hidden and clipped-away elements are skipped")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const std::array<int, 4> b = cornerButtons(t);
    // The one to the right is disabled; the far one below it is hidden.
    t.find(b[1])->enabled = false;
    t.find(b[3])->visible = false;
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    using Nav = WidgetManager::NavDir;

    REQUIRE(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[0]);
    // Right is disabled → nothing to go to.
    CHECK_FALSE(wm.navigate(Nav::Right, 400.0f, 400.0f));
    // Down still works: b[2] is neither disabled nor hidden.
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b[2]);
    // …and from there, right would be the hidden one.
    CHECK_FALSE(wm.navigate(Nav::Right, 400.0f, 400.0f));
}

TEST_CASE("Navigation: activating does what a click does")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int cb = t.add(HE::UIWidgetType::CheckBox);
    { HE::UIElement& e = *t.find(cb);
      e.setProp("Label", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f; }
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // Nothing focused → nothing happens.
    CHECK_FALSE(wm.activateFocused());
    REQUIRE(wm.navigate(WidgetManager::NavDir::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == cb);
    // The checkbox toggles, exactly as a click would toggle it.
    CHECK(wm.activateFocused());
    CHECK(wm.activateFocused());
}

// ═══ Animation ═══════════════════════════════════════════════════════════════
// docs/he-apps-plan.md B8. An interface without transitions reads as cheap, and
// not because it is undecorated: a value that JUMPS makes the eye ask what
// happened, a value that moves answers it on the way.

TEST_CASE("Easing: the curve names are pinned, and every curve starts and ends where it must")
{
    // ╔══════════════════════════════════════════════════════════════════════╗
    // ║  A graph node stores the easing by NAME. Renaming one here turns     ║
    // ║  every animation that used it into Linear, silently.                 ║
    // ╚══════════════════════════════════════════════════════════════════════╝
    const std::array<const char*, 8> kNames = {
        "Linear", "In Quad", "Out Quad", "In Out Quad",
        "In Cubic", "Out Cubic", "In Out Cubic", "Out Back",
    };
    REQUIRE(static_cast<int>(HE::UIEase::COUNT) == static_cast<int>(kNames.size()));
    for (int i = 0; i < static_cast<int>(kNames.size()); ++i)
    {
        const auto e = static_cast<HE::UIEase>(i);
        CAPTURE(i);
        CHECK(std::string(HE::uiEaseName(e)) == kNames[i]);
        CHECK(HE::uiEaseFromName(kNames[i]) == e);
        // Both ends are exact, whatever the curve does between them: an
        // animation that starts at 0.001 of the way there has already jumped.
        CHECK(HE::uiEaseApply(e, 0.0f) == doctest::Approx(0.0f));
        CHECK(HE::uiEaseApply(e, 1.0f) == doctest::Approx(1.0f));
        // Out of range is clamped on the way IN, so a caller cannot drive a
        // curve past its own end by handing it a t that ran over.
        CHECK(HE::uiEaseApply(e, -1.0f) == doctest::Approx(0.0f));
        CHECK(HE::uiEaseApply(e, 2.0f) == doctest::Approx(1.0f));
    }
    // A name that no longer resolves is Linear, not nothing: an animation with
    // a misspelled curve should still play.
    CHECK(HE::uiEaseFromName("Ease In Out Sine") == HE::UIEase::Linear);
    CHECK(HE::uiEaseFromName("") == HE::UIEase::Linear);

    // The curves differ where it matters — halfway. An "eased" set that is
    // eight names for a straight line is the failure this catches.
    CHECK(HE::uiEaseApply(HE::UIEase::Linear,  0.5f) == doctest::Approx(0.5f));
    CHECK(HE::uiEaseApply(HE::UIEase::InQuad,  0.5f) == doctest::Approx(0.25f));
    CHECK(HE::uiEaseApply(HE::UIEase::OutQuad, 0.5f) == doctest::Approx(0.75f));
    CHECK(HE::uiEaseApply(HE::UIEase::InOutQuad, 0.5f) == doctest::Approx(0.5f));
    // Out Back overshoots on purpose — that is what makes a dialog LAND.
    CHECK(HE::uiEaseApply(HE::UIEase::OutBack, 0.7f) > 1.0f);
}

TEST_CASE("Animation: a property moves along its curve and reports when it lands")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 0.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };

    CHECK_FALSE(wm.isAnimating());
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f),
                       1.0f, HE::UIEase::Linear));
    CHECK(wm.isAnimating());
    // Nothing has moved before the first tick: starting an animation is not
    // the same as playing one frame of it.
    CHECK(opacity() == doctest::Approx(0.0f));

    wm.tick(0.25f);
    CHECK(opacity() == doctest::Approx(0.25f));
    wm.tick(0.25f);
    CHECK(opacity() == doctest::Approx(0.5f));

    // …and the whole time it is running, the picture is changing, which an
    // event-driven application only finds out because the flag says so.
    wm.consumeVisualDirty();
    wm.tick(0.1f);
    CHECK(wm.consumeVisualDirty());

    wm.tick(1.0f);                      // past the end
    CHECK(opacity() == doctest::Approx(1.0f));
    CHECK_FALSE(wm.isAnimating());
    // Ticking after the end does nothing at all — no drift past the target.
    wm.tick(1.0f);
    CHECK(opacity() == doctest::Approx(1.0f));

}

TEST_CASE("Animation: colours, positions, and what cannot be animated at all")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    const int text  = t.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.setProp("Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 0.0f, 1.0f }));
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // A colour, both ends of it.
    REQUIRE(wm.animate(id, panel, "Color", HE::UIPropValue::ofColor({1.0f, 0.0f, 0.0f, 1.0f}),
                       1.0f, HE::UIEase::Linear));
    wm.tick(0.5f);
    CHECK(wm.tree(id)->find(panel)->getPropAny("Color").col.r == doctest::Approx(0.5f));

    // A position — a Vec2, which is the type "slide it in" needs and the reason
    // three kinds are interpolated instead of one.
    REQUIRE(wm.animate(id, panel, "Position", HE::UIPropValue::ofVec2({ 200.0f, 100.0f }),
                       1.0f, HE::UIEase::Linear));
    wm.tick(0.5f);
    CHECK(wm.tree(id)->find(panel)->posX == doctest::Approx(100.0f));
    CHECK(wm.tree(id)->find(panel)->posY == doctest::Approx(50.0f));

    // What has no halfway is refused rather than snapped at the end: a string,
    // a bool, and a property this element does not have at all.
    CHECK_FALSE(wm.animate(id, text, "Text", HE::UIPropValue::ofString("x"), 1.0f));
    CHECK_FALSE(wm.animate(id, text, "WordWrap", HE::UIPropValue::ofBool(true), 1.0f));
    CHECK_FALSE(wm.animate(id, text, "Normal Color",
                           HE::UIPropValue::ofColor({1,1,1,1}), 1.0f));   // a Button's
    // A target of the wrong type for a real property is refused too — that is
    // the same check, and it is what catches "fade the Text" (a String).
    CHECK_FALSE(wm.animate(id, panel, "Color", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    CHECK_FALSE(wm.animate(id, 999, "Color", HE::UIPropValue::ofColor({1,1,1,1}), 1.0f));
    CHECK_FALSE(wm.animate(0, panel, "Color", HE::UIPropValue::ofColor({1,1,1,1}), 1.0f));
}

// "Fade it out, then hide it" is the first thing anybody builds with this, and
// it needs an end that can be reacted to. The payload is the PROPERTY, because
// an element being faded AND slid ends twice and a graph has to tell them apart.
TEST_CASE("Animation: the end fires an event, and a cancelled one does not")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 0.0f;
    }
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));

    // OnAnimationFinished on the panel writes the property (the engine enum
    // UI.WidgetProperty) into a variable, so the test can read BOTH that it
    // fired and what it said.
    (void)HE::impl::registry();   // registers UI.WidgetProperty with the TypeRegistry
    HorizonCode::Graph g;
    HorizonCode::Variable said_; said_.name = "said"; said_.type = PinType::Enum;
    said_.typeName = "engine:UI.WidgetProperty";
    g.variables.push_back(said_);
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnAnimationFinished"; ev.elem = panel;
    const int evId = g.addNode(ev);
    HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "said";
    set.propType = PinType::Enum; set.typeName = "engine:UI.WidgetProperty";
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));   // exec → exec
    REQUIRE(g.connect(evId, 1, setId, 2));   // the event's Property → the value
    registerWidget(cm, t, &g);
    (void)txt;

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    // The entry's name, as the designer's row without the spaces.
    auto said = [&]() -> std::string {
        const HorizonCode::Value v = rt.getVariable(static_cast<HorizonCode::InstanceId>(id), "said");
        HE::EnumDef def;
        if (v.type != PinType::Enum || !HE::TypeRegistry::instance().getEnum("engine:UI.WidgetProperty", def)) return {};
        for (const auto& e : def.entries) if (e.value == v.i) return e.name;
        return {};
    };

    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    REQUIRE(wm.animate(id, panel, "Corner Radius", HE::UIPropValue::ofFloat(4.0f), 0.3f));
    wm.tick(0.5f);
    CHECK(said() == "CornerRadius");     // the short one ended first
    wm.tick(0.6f);
    CHECK(said() == "RenderOpacity");    // …and it names which one ended

    // A cancelled one reports nothing. Cancelled is not finished, and a graph
    // that hides the dialog "when the fade ends" must not hide it because
    // somebody interrupted the fade. Asked by "did anything ELSE arrive": the
    // Text is written by the event itself and the test cannot clear it, so the
    // question is whether a SECOND report ever lands.
    REQUIRE(wm.animate(id, panel, "Color", HE::UIPropValue::ofColor({1,0,0,1}), 1.0f));
    wm.tick(0.5f);
    CHECK(wm.stopAnimations(id, panel, "Color") == 1);
    wm.tick(1.0f);
    CHECK(said() == "RenderOpacity");    // still the FIRST one's name

    // Replacing one mid-flight is a cancel too, and only the REPLACEMENT's end
    // is announced — once, not twice.
    REQUIRE(wm.animate(id, panel, "Color", HE::UIPropValue::ofColor({0,1,0,1}), 1.0f));
    wm.tick(0.5f);
    REQUIRE(wm.animate(id, panel, "Color", HE::UIPropValue::ofColor({0,0,1,1}), 1.0f));
    CHECK(said() == "RenderOpacity");    // the replaced one said nothing
    wm.tick(1.5f);
    CHECK(said() == "Color");            // the replacement did

    // Zero seconds still announces: a duration turned down to nothing is still
    // an animation that ended, and a graph waiting on it must not hang.
    REQUIRE(wm.animate(id, panel, "Corner Radius", HE::UIPropValue::ofFloat(8.0f), 0.0f));
    CHECK(said() == "CornerRadius");
}

TEST_CASE("Animation: retargeting is smooth, stopping is not a rewind, zero is instant")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 0.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };

    // Halfway to 1, then told to go to 0 instead: the new one starts from 0.5,
    // where the value actually IS, not from where the first one began.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.5f));
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(0.0f), 1.0f));
    // Only ONE is running — asked BEFORE the next tick, because a tick would
    // retire the stacked leftover and the count would look right either way.
    // A retarget replaces; it does not stack a second writer on the property.
    CHECK(wm.stopAnimations(id, panel, "Render Opacity") == 1);
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(0.0f), 1.0f));
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.25f));   // half of the way from 0.5 to 0
    CHECK(wm.stopAnimations(id, panel, "Render Opacity") == 1);
    CHECK_FALSE(wm.isAnimating());
    // A stop leaves the value where it got to. Rewinding would undo a fade
    // somebody interrupted on purpose.
    CHECK(opacity() == doctest::Approx(0.25f));

    // Zero seconds writes at once — a duration is a knob you can turn to zero.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 0.0f));
    CHECK(opacity() == doctest::Approx(1.0f));
    CHECK_FALSE(wm.isAnimating());

    // Stopping by element and by widget, not only by property.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(0.0f), 1.0f));
    REQUIRE(wm.animate(id, panel, "Color", HE::UIPropValue::ofColor({1,0,0,1}), 1.0f));
    CHECK(wm.stopAnimations(id, panel) == 2);
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(0.0f), 1.0f));
    CHECK(wm.stopAnimations(id) == 1);
    CHECK_FALSE(wm.isAnimating());

    // A destroyed widget takes its animations with it — they live on the
    // instance, so nothing has to remember to sweep.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    CHECK(wm.isAnimating());
    wm.destroyWidget(id);
    CHECK_FALSE(wm.isAnimating());
    wm.tick(1.0f);   // must not touch freed memory
}

// ── Clips: an animation you author instead of one you write ──────────────────

namespace
{
    // A clip with one Float track, the shape almost every test below wants.
    HE::UIAnimClip fadeClip(int elem, const char* name = "FadeIn",
                            float from = 0.0f, float to = 1.0f, float dur = 1.0f)
    {
        HE::UIAnimClip c;
        c.name = name; c.duration = dur;
        HE::UIAnimTrack tr;
        tr.element = elem; tr.prop = "Render Opacity";
        tr.keys.push_back({ 0.0f,   HE::UIPropValue::ofFloat(from), HE::UIEase::Linear });
        tr.keys.push_back({ dur,    HE::UIPropValue::ofFloat(to),   HE::UIEase::Linear });
        c.tracks.push_back(std::move(tr));
        return c;
    }
}

TEST_CASE("Clips: what a timeline says at a moment, including the boring ends")
{
    HE::UIAnimClip c = fadeClip(1);
    std::vector<HE::UIAnimSample> s;

    auto at = [&](float t) { s.clear(); HE::uiAnimEvaluate(c, t, s); REQUIRE(s.size() == 1);
                             return s[0].value.f; };
    CHECK(at(0.0f)  == doctest::Approx(0.0f));
    CHECK(at(0.5f)  == doctest::Approx(0.5f));
    CHECK(at(1.0f)  == doctest::Approx(1.0f));
    // Before the first key and after the last one: HOLD, not the element's own
    // value — scrubbing to 0 and back would otherwise quietly lose it.
    CHECK(at(-1.0f) == doctest::Approx(0.0f));
    CHECK(at(99.0f) == doctest::Approx(1.0f));
    CHECK(s[0].element == 1);
    CHECK(s[0].prop == "Render Opacity");

    // The easing belongs to the key being moved TO: "slow at the end" is a
    // property of the arrival, not of the departure.
    c.tracks[0].keys[1].ease = HE::UIEase::InQuad;
    CHECK(at(0.5f) == doctest::Approx(0.25f));

    // One key is a constant, not a jump at the end.
    c.tracks[0].keys.pop_back();
    CHECK(at(0.0f) == doctest::Approx(0.0f));
    CHECK(at(9.0f) == doctest::Approx(0.0f));

    // Two keys at one time evaluate deterministically — the later in the list
    // wins — because a hand-edited file must not read differently twice.
    c.tracks[0].keys.push_back({ 0.5f, HE::UIPropValue::ofFloat(0.2f), HE::UIEase::Linear });
    c.tracks[0].keys.push_back({ 0.5f, HE::UIPropValue::ofFloat(0.8f), HE::UIEase::Linear });
    CHECK(at(0.5f) == doctest::Approx(0.8f));
    CHECK(at(0.6f) == doctest::Approx(0.8f));

    // A track with no keys says nothing at all rather than a default.
    HE::UIAnimClip empty;
    empty.tracks.push_back({ 1, "Render Opacity", {} });
    s.clear(); HE::uiAnimEvaluate(empty, 0.5f, s);
    CHECK(s.empty());

    CHECK(HE::uiAnimFind({ c }, "FadeIn") != nullptr);
    CHECK(HE::uiAnimFind({ c }, "fadein") == nullptr);   // names are exact
}

TEST_CASE("Clips: keys out of time order evaluate by time, not by list position")
{
    // A hand-edited file need not be sorted, and the editor indexes keys by list
    // position, so evaluation has to cope instead of the loader sorting.
    HE::UIAnimClip c;
    c.name = "Unsorted"; c.duration = 1.0f;
    HE::UIAnimTrack tr;
    tr.element = 1; tr.prop = "Render Opacity";
    tr.keys.push_back({ 0.0f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });   // A
    tr.keys.push_back({ 0.3f, HE::UIPropValue::ofFloat(0.6f), HE::UIEase::Linear });   // B
    tr.keys.push_back({ 0.1f, HE::UIPropValue::ofFloat(0.2f), HE::UIEase::Linear });   // C
    c.tracks.push_back(std::move(tr));
    std::vector<HE::UIAnimSample> s;
    auto at = [&](float t) { s.clear(); HE::uiAnimEvaluate(c, t, s); REQUIRE(s.size() == 1);
                             return s[0].value.f; };

    // Time order is A(0) C(0.1) B(0.3).
    CHECK(at(0.35f) == doctest::Approx(0.6f));    // after the last by time: B, not C
    CHECK(at(0.2f)  == doctest::Approx(0.4f));    // halfway from C to B
    CHECK(at(0.05f) == doctest::Approx(0.1f));    // halfway from A to C
    CHECK(at(-1.0f) == doctest::Approx(0.0f));    // before the first by time

    // Before the first when the earliest key is not at the front of the list.
    c.tracks[0].keys.erase(c.tracks[0].keys.begin());
    CHECK(at(0.0f) == doctest::Approx(0.2f));     // C (0.1), not B (0.3)

    // Two keys at the earliest time: the earlier in the list holds, as front() did.
    c.tracks[0].keys.push_back({ 0.1f, HE::UIPropValue::ofFloat(0.9f), HE::UIEase::Linear });
    CHECK(at(0.0f) == doctest::Approx(0.2f));
}

TEST_CASE("Clips: they survive a save, and a widget without any saves as before")
{
    HE::UIWidgetTree t;
    const int panel = t.add(HE::UIWidgetType::Panel);
    CHECK(HE::uiWidgetTreeToJson(t).find("animations") == std::string::npos);

    HE::UIAnimClip c = fadeClip(panel, "FadeIn", 0.0f, 1.0f, 2.5f);
    c.loop = true;
    c.tracks[0].keys[1].ease = HE::UIEase::OutBack;
    // A second track, on a colour, so the round-trip covers more than one type.
    HE::UIAnimTrack col;
    col.element = panel; col.prop = "Color";
    col.keys.push_back({ 0.0f, HE::UIPropValue::ofColor({1,0,0,1}), HE::UIEase::Linear });
    col.keys.push_back({ 2.5f, HE::UIPropValue::ofColor({0,0,1,1}), HE::UIEase::OutQuad });
    c.tracks.push_back(std::move(col));
    t.animations.push_back(std::move(c));

    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.animations.size() == 1);
    const HE::UIAnimClip& r = back.animations[0];
    CHECK(r.name == "FadeIn");
    CHECK(r.duration == doctest::Approx(2.5f));
    CHECK(r.loop);
    REQUIRE(r.tracks.size() == 2);
    CHECK(r.tracks[0].element == panel);
    CHECK(r.tracks[0].keys[1].ease == HE::UIEase::OutBack);
    REQUIRE(r.tracks[1].keys.size() == 2);
    CHECK(r.tracks[1].keys[1].value.col.b == doctest::Approx(1.0f));
    CHECK(r.tracks[1].keys[1].ease == HE::UIEase::OutQuad);

    // Junk is dropped rather than loaded as something that cannot be played: a
    // clip with no name has no identity, one with no duration has no timeline,
    // and a track with no keys is a row the editor could not evaluate.
    HE::UIWidgetTree junk;
    REQUIRE(HE::uiWidgetTreeFromJson(
        R"({"canvasWidth":100,"canvasHeight":100,"elements":[],"animations":[
            {"name":"","duration":1},
            {"name":"Zero","duration":0},
            {"name":"Empty","duration":1,"tracks":[{"elem":1,"prop":"X","keys":[]}]}]})",
        junk));
    REQUIRE(junk.animations.size() == 1);
    CHECK(junk.animations[0].name == "Empty");
    CHECK(junk.animations[0].tracks.empty());
}

TEST_CASE("Clips: playing one moves the widget, and looping never ends")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 0.5f;      // deliberately NOT where the clip starts
    }
    t.animations.push_back(fadeClip(panel));
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };

    CHECK_FALSE(wm.isPlayingAnimation(id));
    CHECK_FALSE(wm.playAnimation(id, "Nope"));
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(wm.isAnimating());              // the frame pump has to keep running
    // Starting writes the clip's first frame at once: the frame drawn before the
    // next tick shows where the clip starts, not the authored 0.5.
    CHECK(opacity() == doctest::Approx(0.0f));

    wm.tick(0.25f);
    CHECK(opacity() == doctest::Approx(0.25f));
    CHECK(wm.animationTime(id, "FadeIn") == doctest::Approx(0.25f));
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.75f));

    wm.tick(0.5f);                        // past the end
    CHECK(opacity() == doctest::Approx(1.0f));
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(wm.animationTime(id, "FadeIn") == doctest::Approx(-1.0f));

    // Playing it again rewinds rather than stacking a second player.
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    wm.tick(0.5f);
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    CHECK(wm.animationTime(id, "FadeIn") == doctest::Approx(0.0f));
    CHECK(wm.stopAnimationClip(id, "FadeIn") == 1);
    CHECK_FALSE(wm.isAnimating());

    // A looping clip wraps instead of ending, and keeps the pump alive.
    const bool loop = true;
    REQUIRE(wm.playAnimation(id, "FadeIn", &loop));
    wm.tick(1.25f);
    CHECK(wm.animationTime(id, "FadeIn") == doctest::Approx(0.25f));   // wrapped
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    wm.tick(10.0f);
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(wm.stopAnimationClip(id) == 1);
}

// Thema 118: a fade-in played from Event Construct showed the element fully
// opaque for one frame and then dropped it to 0 to fade it in. playAnimation
// only queued the clip; the first value was written by the NEXT tick (and at
// t=dt, not 0), and the editor ticks widgets before the scripts that create
// them, so one whole frame was drawn as authored.
TEST_CASE("Clips: the first frame drawn after Play Animation is the clip's start")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    t.find(panel)->renderOpacity = 1.0f;         // authored visible, as a fade-in's target is
    t.animations.push_back(fadeClip(panel, "FadeIn", 0.0f, 1.0f, 1.0f));
    registerWidget(cm, t);

    WidgetManager wm;
    auto opacity = [&](int id){ return wm.tree(id)->find(panel)->renderOpacity; };

    // What Construct does: created, the clip started, shown — and drawn before
    // any tick has run.
    const int id = wm.createWidget(cm, "mem://w.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Forward,
                             /*restore=*/true));
    wm.showWidget(id);
    CHECK(opacity(id) == doctest::Approx(0.0f));
    wm.tick(0.25f);
    CHECK(opacity(id) == doctest::Approx(0.25f));   // and on from there, no jump back

    // Rewinding mid-flight lands on the start at once too.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Forward, true));
    CHECK(opacity(id) == doctest::Approx(0.0f));

    // The start of a backwards play is the clip's END.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Backward, true));
    CHECK(opacity(id) == doctest::Approx(1.0f));
    wm.tick(0.25f);
    CHECK(opacity(id) == doctest::Approx(0.75f));

    // The immediate write is not what Restore puts back: the original was
    // recorded before it, so the authored 1.0 comes back, not the clip's 0.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Forward, true));
    CHECK(opacity(id) == doctest::Approx(0.0f));
    wm.tick(2.0f);
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(opacity(id) == doctest::Approx(1.0f));
    CHECK(wm.restoreOriginalState(id) == 0);
}

// An animation is over when its last key is, not when its length is. The tail
// after it is a wait with nothing in it: nothing moves there, and a clip that
// reported finished a second late would make every graph waiting on it late.
TEST_CASE("Clips: playing stops at the last key, not at the authored length")
{
    HE::UIAnimClip c = fadeClip(1, "FadeIn", 0.0f, 1.0f, /*dur=*/0.25f);
    c.duration = 4.0f;                       // room to work in, not what plays
    CHECK(HE::uiAnimPlayEnd(c) == doctest::Approx(0.25f));

    // A second track pushes the end out; the LAST key of any track decides.
    HE::UIAnimTrack tr;
    tr.element = 1; tr.prop = "Render Opacity";
    tr.keys.push_back({ 1.5f, HE::UIPropValue::ofFloat(0.0f), HE::UIEase::Linear });
    c.tracks.push_back(tr);
    CHECK(HE::uiAnimPlayEnd(c) == doctest::Approx(1.5f));

    // A key hidden past the length cannot stretch playback past it — hiding is
    // what shortening a clip means.
    c.duration = 1.0f;
    CHECK(HE::uiAnimPlayEnd(c) == doctest::Approx(1.0f));

    // Nothing keyed at all ends at zero, so playing it is a no-op that reports
    // finished at once rather than an empty wait of `duration` seconds.
    HE::UIAnimClip empty;
    empty.name = "Empty"; empty.duration = 3.0f;
    CHECK(HE::uiAnimPlayEnd(empty) == doctest::Approx(0.0f));
}

// The repair for Thema 107: a fade keyed 0 → 50 ms in a one-second clip plays as
// a pop. Stretching puts the last key on the length and keeps the proportions.
TEST_CASE("Clips: stretching to the length puts the last key on the end")
{
    // The user's clip: Render Opacity 0 at 0 s, 1 at 0.0503 s, length 1 s.
    HE::UIAnimClip c = fadeClip(1, "Blend", 0.0f, 1.0f, /*dur=*/0.0503144654f);
    c.duration = 1.0f;
    // A second track with a key in the middle of the motion, to see that the
    // gaps keep their proportions across tracks.
    HE::UIAnimTrack tr;
    tr.element = 1; tr.prop = "Render Opacity";
    tr.keys.push_back({ 0.0251572327f, HE::UIPropValue::ofFloat(0.5f), HE::UIEase::Linear });
    c.tracks.push_back(tr);
    REQUIRE(HE::uiAnimPlayEnd(c) == doctest::Approx(0.0503144654f));

    REQUIRE(HE::uiAnimStretchToLength(c));
    CHECK(c.tracks[0].keys.front().time == 0.0f);
    CHECK(c.tracks[0].keys.back().time == 1.0f);          // exactly, not a hair short
    CHECK(c.tracks[1].keys[0].time == doctest::Approx(0.5f));
    CHECK(HE::uiAnimPlayEnd(c) == 1.0f);
    // Values are untouched: halfway through the length is halfway through the fade.
    std::vector<HE::UIAnimSample> s;
    HE::uiAnimEvaluate(c, 0.5f, s);
    REQUIRE_FALSE(s.empty());
    CHECK(s[0].value.f == doctest::Approx(0.5f));

    // Already on the end: nothing to do, and nothing moved.
    CHECK_FALSE(HE::uiAnimStretchToLength(c));
    CHECK(c.tracks[0].keys.back().time == 1.0f);

    // Nothing past zero (only a key at 0, or no keys) has no motion to spread,
    // and dividing by that zero must not happen.
    HE::UIAnimClip still = fadeClip(1, "Still", 0.0f, 1.0f, 0.0f);
    still.duration = 2.0f;
    CHECK_FALSE(HE::uiAnimStretchToLength(still));
    CHECK(still.tracks[0].keys.back().time == 0.0f);
    HE::UIAnimClip empty; empty.duration = 2.0f;
    CHECK_FALSE(HE::uiAnimStretchToLength(empty));
}

// ═══ Thema 108: switches on the timeline ═════════════════════════════════════
// Visible and Enabled as tracks. A Bool has no halfway, so it STEPS: the key
// before the playhead holds until the next one is reached.

namespace
{
    HE::UIAnimTrack boolTrack(int elem, const char* prop,
                              std::initializer_list<std::pair<float, bool>> keys)
    {
        HE::UIAnimTrack tr;
        tr.element = elem; tr.prop = prop;
        for (const auto& [t, b] : keys)
            tr.keys.push_back({ t, HE::UIPropValue::ofBool(b), HE::UIEase::Linear });
        return tr;
    }
}

TEST_CASE("Clips: a Bool track steps — the earlier key holds until the next")
{
    HE::UIAnimClip c;
    c.name = "Blink"; c.duration = 1.0f;
    c.tracks.push_back(boolTrack(1, "Visible", { { 0.2f, true }, { 0.5f, false }, { 0.8f, true } }));
    std::vector<HE::UIAnimSample> s;
    auto at = [&](float t)
    {
        s.clear(); HE::uiAnimEvaluate(c, t, s);
        REQUIRE(s.size() == 1);
        REQUIRE(s[0].value.type == HE::UIPropType::Bool);
        return s[0].value.b;
    };
    CHECK(at(0.0f));            // before the first key: the first key's value
    CHECK(at(0.2f));            // exactly on a key: that key
    CHECK(at(0.3f));
    // The bug the concept found: the old default returned the NEXT key, which
    // switched this off the moment 0.2 was passed.
    CHECK(at(0.4999f));
    CHECK_FALSE(at(0.5f));      // on the "off" key: off
    CHECK_FALSE(at(0.79f));
    CHECK(at(0.8f));
    CHECK(at(5.0f));            // after the last: the last

    // The ease on a key is meaningless for a step and must not change anything:
    // OutBack would push k past 1 if it were used to pick a side.
    c.tracks[0].keys[1].ease = HE::UIEase::OutBack;
    CHECK(at(0.4999f));
    CHECK_FALSE(at(0.5f));

    // Two keys at one time: the later in the list, as for every other type.
    c.tracks[0].keys.push_back({ 0.8f, HE::UIPropValue::ofBool(false), HE::UIEase::Linear });
    CHECK_FALSE(at(0.8f));
    CHECK_FALSE(at(0.9f));
}

TEST_CASE("Clips: whatever cannot be interpolated holds, Int and mixed types too")
{
    HE::UIAnimClip c;
    c.name = "Odd"; c.duration = 1.0f;
    HE::UIAnimTrack tr;
    tr.element = 1; tr.prop = "Whatever";
    tr.keys.push_back({ 0.0f, HE::UIPropValue::ofInt(3), HE::UIEase::Linear });
    tr.keys.push_back({ 1.0f, HE::UIPropValue::ofInt(9), HE::UIEase::Linear });
    c.tracks.push_back(tr);
    std::vector<HE::UIAnimSample> s;
    HE::uiAnimEvaluate(c, 0.9f, s);
    REQUIRE(s.size() == 1);
    CHECK(s[0].value.i == 3);          // held, not jumped ahead to 9
    s.clear(); HE::uiAnimEvaluate(c, 1.0f, s);
    CHECK(s[0].value.i == 9);

    // A hand-edited track with two types on it: nothing to blend, so it holds
    // the earlier key like any other value that cannot be blended.
    c.tracks[0].keys[1].value = HE::UIPropValue::ofFloat(1.0f);
    s.clear(); HE::uiAnimEvaluate(c, 0.5f, s);
    CHECK(s[0].value.type == HE::UIPropType::Int);
    CHECK(s[0].value.i == 3);

    CHECK(HE::uiAnimTypeInterpolates(HE::UIPropType::Float));
    CHECK(HE::uiAnimTypeInterpolates(HE::UIPropType::Vec2));
    CHECK(HE::uiAnimTypeInterpolates(HE::UIPropType::Color));
    CHECK_FALSE(HE::uiAnimTypeInterpolates(HE::UIPropType::Bool));
    CHECK_FALSE(HE::uiAnimTypeInterpolates(HE::UIPropType::Int));
    CHECK_FALSE(HE::uiAnimTypeInterpolates(HE::UIPropType::String));
}

TEST_CASE("Clips: a Bool track played backwards and ping-pong reads the same keys")
{
    HE::UIAnimClip c;
    c.name = "Gate"; c.duration = 1.0f;
    // Off, on at 0.4, and a closing key at the end so the clip plays to 1 s.
    c.tracks.push_back(boolTrack(1, "Enabled", { { 0.0f, false }, { 0.4f, true }, { 1.0f, true } }));
    const float end = HE::uiAnimPlayEnd(c);
    REQUIRE(end == doctest::Approx(1.0f));
    std::vector<HE::UIAnimSample> s;
    auto at = [&](HE::UIAnimDirection dir, float elapsed)
    {
        s.clear();
        HE::uiAnimEvaluate(c, HE::uiAnimDirectedTime(dir, elapsed, end), s);
        REQUIRE(s.size() == 1);
        return s[0].value.b;
    };
    CHECK_FALSE(at(HE::UIAnimDirection::Forward, 0.3f));
    CHECK(at(HE::UIAnimDirection::Forward, 0.5f));
    // Backward starts at the far end (on) and reaches "off" 0.4 s before zero.
    CHECK(at(HE::UIAnimDirection::Backward, 0.0f));
    CHECK(at(HE::UIAnimDirection::Backward, 0.5f));    // clip time 0.5
    CHECK_FALSE(at(HE::UIAnimDirection::Backward, 0.7f)); // clip time 0.3
    // Ping-pong: out and back, off at both ends.
    CHECK_FALSE(at(HE::UIAnimDirection::PingPong, 0.1f));
    CHECK(at(HE::UIAnimDirection::PingPong, 1.0f));
    CHECK_FALSE(at(HE::UIAnimDirection::PingPong, 1.7f)); // clip time 0.3
}

TEST_CASE("Clips: a Bool key survives a save as a Bool")
{
    HE::UIWidgetTree t;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::UIAnimClip c;
    c.name = "Unlock"; c.duration = 1.0f;
    c.tracks.push_back(boolTrack(btn, "Enabled", { { 0.0f, false }, { 0.75f, true } }));
    c.tracks.push_back(boolTrack(btn, "Visible", { { 0.25f, true } }));
    t.animations.push_back(c);

    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.animations.size() == 1);
    const HE::UIAnimClip& r = back.animations[0];
    REQUIRE(r.tracks.size() == 2);
    CHECK(r.tracks[0].prop == "Enabled");
    REQUIRE(r.tracks[0].keys.size() == 2);
    CHECK(r.tracks[0].keys[0].value.type == HE::UIPropType::Bool);
    CHECK_FALSE(r.tracks[0].keys[0].value.b);
    CHECK(r.tracks[0].keys[1].value.type == HE::UIPropType::Bool);
    CHECK(r.tracks[0].keys[1].value.b);
    CHECK(r.tracks[0].keys[1].time == doctest::Approx(0.75f));
    CHECK(r.tracks[1].prop == "Visible");
    REQUIRE(r.tracks[1].keys.size() == 1);
    CHECK(r.tracks[1].keys[0].value.b);
}

// What the timeline's Add Track list offers. Visible on everything; Enabled
// where it can switch something off (the element takes input, or holds
// children it reaches), greyed out elsewhere; no other Bool at all.
TEST_CASE("Clips: which properties a track may be made of")
{
    HE::UIWidgetTree t;
    auto offer = [&](int id, const char* prop)
    {
        const HE::UIElement* e = t.find(id);
        REQUIRE(e);
        for (const HE::UIPropDesc& pd : e->allProperties())
            if (pd.name == prop) return HE::uiAnimTrackOffer(*e, pd);
        FAIL("no property " << prop);
        return HE::UIAnimTrackOffer::No;
    };
    using O = HE::UIAnimTrackOffer;
    const int panel = t.add(HE::UIWidgetType::Panel);
    const int btn   = t.add(HE::UIWidgetType::Button);
    const int img   = t.add(HE::UIWidgetType::Image);
    const int box   = t.add(HE::UIWidgetType::VerticalBox);
    const int chk   = t.add(HE::UIWidgetType::CheckBox);
    const int label = t.add(HE::UIWidgetType::Text);
    const int sel   = t.add(HE::UIWidgetType::Text);
    dynamic_cast<HE::UIText*>(t.find(sel))->selectable = true;

    // What was offered before stays offered.
    CHECK(offer(img, "Render Opacity") == O::Offer);
    CHECK(offer(img, "Tint") == O::Offer);
    CHECK(offer(panel, "Color") == O::Offer);

    for (int id : { panel, btn, img, box, chk, label, sel })
        CHECK(offer(id, "Visible") == O::Offer);

    CHECK(offer(btn,   "Enabled") == O::Offer);   // takes input
    CHECK(offer(chk,   "Enabled") == O::Offer);
    CHECK(offer(panel, "Enabled") == O::Offer);   // reaches its children
    CHECK(offer(box,   "Enabled") == O::Offer);
    CHECK(offer(img,   "Enabled") == O::NoEffect);
    // A Text is per instance: selectable text takes the pointer, a plain label
    // does not — and Enabled on it means exactly that much.
    CHECK(offer(label, "Enabled") == O::NoEffect);
    CHECK(offer(sel,   "Enabled") == O::Offer);

    // Every other Bool stays out of the list, and so does anything else that
    // cannot be keyed usefully.
    CHECK(offer(btn, "Hit Testable") == O::No);
    CHECK(offer(chk, "Checked") == O::No);
    CHECK(offer(panel, "Clip Children") == O::No);
    CHECK(offer(label, "Text") == O::No);
}

TEST_CASE("Clips: Visible and Enabled tracks switch the running widget")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 50.0f;
    }
    HE::UIAnimClip c;
    c.name = "Intro"; c.duration = 1.0f;
    // Hidden at first, shown at 0.25; locked until 0.75, free until 0.9, then
    // locked again — so the clip ENDS on a value the authored one is not, and
    // restore has something to put back.
    c.tracks.push_back(boolTrack(btn, "Visible", { { 0.0f, false }, { 0.25f, true }, { 1.0f, true } }));
    c.tracks.push_back(boolTrack(btn, "Enabled", { { 0.0f, false }, { 0.75f, true }, { 0.9f, false } }));
    t.animations.push_back(c);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto live = [&]() -> const HE::UIElement& { return *wm.tree(id)->find(btn); };
    // Does a press on the button land on the UI at all?
    auto takesClick = [&]
    {
        const bool hit = wm.processPointer(400.0f, 400.0f, 100.0f, 25.0f, true, true);
        wm.processPointer(400.0f, 400.0f, 100.0f, 25.0f, false, true);
        return hit;
    };
    REQUIRE(takesClick());                  // the control: authored, it is live

    REQUIRE(wm.playAnimation(id, "Intro", nullptr, HE::UIAnimDirection::Forward,
                             /*restore=*/true));
    wm.tick(0.1f);
    CHECK_FALSE(live().visible);
    CHECK_FALSE(live().enabled);
    wm.tick(0.2f);                          // 0.3: shown, still locked
    CHECK(live().visible);
    CHECK_FALSE(live().enabled);
    CHECK_FALSE(takesClick());              // shown but inert: the press falls through
    wm.tick(0.5f);                          // 0.8: free
    CHECK(live().visible);
    CHECK(live().enabled);
    CHECK(takesClick());

    wm.tick(0.15f);                         // 0.95: locked again by the last key
    CHECK_FALSE(live().enabled);

    // restore puts the authored value back once it finishes: the clip ended
    // on "locked", the button was authored enabled.
    wm.tick(1.0f);
    CHECK_FALSE(wm.isPlayingAnimation(id, "Intro"));
    CHECK(live().visible);
    CHECK(live().enabled);
    CHECK(takesClick());

    // Without restore the last key stands: "lock it after the intro" stays locked.
    REQUIRE(wm.playAnimation(id, "Intro"));
    wm.tick(2.0f);
    CHECK_FALSE(wm.isPlayingAnimation(id, "Intro"));
    CHECK_FALSE(live().enabled);
}

// A field that had the focus when a clip (or a script) switched it off or hid
// it takes no more keystrokes until it is back.
TEST_CASE("Clips: a focused field switched off by a track stops taking keys")
{
    TextFieldFixture f("ab");
    f.wm.inputText("c");
    REQUIRE(f.text() == "abc");

    f.live()->enabled = false;
    f.wm.inputText("d");
    CHECK(f.text() == "abc");
    CHECK_FALSE(f.wm.hasFocusedTextField());   // the keyboard goes back to the game

    f.live()->enabled = true;
    f.live()->visible = false;
    f.wm.inputText("e");
    CHECK(f.text() == "abc");

    // Back on: typing carries on where it was, without a second click.
    f.live()->visible = true;
    CHECK(f.wm.hasFocusedTextField());
    f.wm.inputText("f");
    CHECK(f.text() == "abcf");
}

TEST_CASE("Clips: the runtime ends one at its last key, and loops there too")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 100.0f;
    }
    // Keyed over a quarter second, inside a clip four seconds long.
    HE::UIAnimClip c = fadeClip(panel, "FadeIn", 0.0f, 1.0f, 0.25f);
    c.duration = 4.0f;
    t.animations.push_back(c);
    // A clip with no keys at all, to check that playing one is not a four
    // second silence with a pump running behind it.
    HE::UIAnimClip hollow; hollow.name = "Hollow"; hollow.duration = 4.0f;
    t.animations.push_back(hollow);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };

    REQUIRE(wm.playAnimation(id, "FadeIn"));
    wm.tick(0.125f);
    CHECK(opacity() == doctest::Approx(0.5f));
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));

    // One more tick past the last key: over, at the last key's value. Under the
    // old rule this widget would have gone on "playing" for another 3.6 s.
    wm.tick(0.2f);
    CHECK(opacity() == doctest::Approx(1.0f));
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK_FALSE(wm.isAnimating());

    // Looping wraps at the last key as well, so a pulse authored in 250 ms
    // pulses four times a second instead of once every four.
    const bool loop = true;
    REQUIRE(wm.playAnimation(id, "FadeIn", &loop));
    wm.tick(0.3f);
    CHECK(wm.animationTime(id, "FadeIn") == doctest::Approx(0.05f));
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(wm.stopAnimationClip(id, "FadeIn") == 1);

    // And a clip with nothing in it finishes on the first tick, looping or not:
    // there is nothing to loop, and a widget looping over nothing would ask for
    // frames forever.
    REQUIRE(wm.playAnimation(id, "Hollow", &loop));
    wm.tick(0.016f);
    CHECK_FALSE(wm.isPlayingAnimation(id, "Hollow"));
    CHECK_FALSE(wm.isAnimating());
}

// The stored names, pinned like the easing ones: a graph node keeps the
// direction by NAME, so renaming one silently turns every animation that used
// it into Forward.
TEST_CASE("Clips: the play directions are a closed, named vocabulary")
{
    CHECK(std::string(HE::uiAnimDirectionName(HE::UIAnimDirection::Forward)) == "Forward");
    CHECK(std::string(HE::uiAnimDirectionName(HE::UIAnimDirection::Backward)) == "Backward");
    CHECK(std::string(HE::uiAnimDirectionName(HE::UIAnimDirection::PingPong)) == "Ping Pong");
    for (int i = 0; i < (int)HE::UIAnimDirection::COUNT; ++i)
    {
        const auto d = (HE::UIAnimDirection)i;
        CHECK(HE::uiAnimDirectionFromName(HE::uiAnimDirectionName(d)) == d);
    }
    // Unknown plays forwards rather than nothing, like an unknown easing.
    CHECK(HE::uiAnimDirectionFromName("sideways") == HE::UIAnimDirection::Forward);
    CHECK(HE::uiAnimDirectionFromName("") == HE::UIAnimDirection::Forward);

    // One pass: the clip's length, or twice it out and back.
    CHECK(HE::uiAnimPlaySpan(HE::UIAnimDirection::Forward, 0.5f) == doctest::Approx(0.5f));
    CHECK(HE::uiAnimPlaySpan(HE::UIAnimDirection::Backward, 0.5f) == doctest::Approx(0.5f));
    CHECK(HE::uiAnimPlaySpan(HE::UIAnimDirection::PingPong, 0.5f) == doctest::Approx(1.0f));

    // Which moment of the clip a pass is showing.
    auto at = [](HE::UIAnimDirection d, float t){ return HE::uiAnimDirectedTime(d, t, 1.0f); };
    CHECK(at(HE::UIAnimDirection::Forward, 0.25f)  == doctest::Approx(0.25f));
    CHECK(at(HE::UIAnimDirection::Backward, 0.0f)  == doctest::Approx(1.0f));
    CHECK(at(HE::UIAnimDirection::Backward, 0.25f) == doctest::Approx(0.75f));
    CHECK(at(HE::UIAnimDirection::Backward, 1.0f)  == doctest::Approx(0.0f));
    CHECK(at(HE::UIAnimDirection::PingPong, 0.5f)  == doctest::Approx(0.5f));
    CHECK(at(HE::UIAnimDirection::PingPong, 1.0f)  == doctest::Approx(1.0f));
    CHECK(at(HE::UIAnimDirection::PingPong, 1.5f)  == doctest::Approx(0.5f));
    CHECK(at(HE::UIAnimDirection::PingPong, 2.0f)  == doctest::Approx(0.0f));
    // Past the pass, and before it: clamped into the clip, never outside it.
    CHECK(at(HE::UIAnimDirection::Forward, 99.0f)  == doctest::Approx(1.0f));
    CHECK(at(HE::UIAnimDirection::Backward, -9.0f) == doctest::Approx(1.0f));
}

TEST_CASE("Clips: backwards, out and back, and putting it back afterwards")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 100.0f;
        e.renderOpacity = 0.3f;      // the authored value, and what a restore owes
    }
    t.animations.push_back(fadeClip(panel, "FadeIn", 0.0f, 1.0f, 1.0f));
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };

    // Backwards: the clip read from its end towards zero.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Backward));
    wm.tick(0.25f);
    CHECK(opacity() == doctest::Approx(0.75f));
    wm.tick(0.75f);
    CHECK(opacity() == doctest::Approx(0.0f));
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));

    // Out and back: twice as long, and it ends where it started.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::PingPong));
    wm.tick(1.0f);
    CHECK(opacity() == doctest::Approx(1.0f));   // the far end
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.5f));   // on the way back
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.0f));
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));

    // Restore After Completed: back to 0.3, the value the widget was AUTHORED
    // with — not the 0.0 the last two plays left behind. That is the whole
    // difference between "the way it was" and "the way it was a moment ago".
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Forward,
                             /*restore=*/true));
    wm.tick(0.5f);
    CHECK(opacity() == doctest::Approx(0.5f));
    wm.tick(0.6f);
    CHECK(opacity() == doctest::Approx(0.3f));
    CHECK_FALSE(wm.isPlayingAnimation(id, "FadeIn"));

    // A clip STOPPED by hand did not finish, so it does not restore: that is
    // what the explicit Restore Original State node is for.
    REQUIRE(wm.playAnimation(id, "FadeIn", nullptr, HE::UIAnimDirection::Forward, true));
    wm.tick(0.5f);
    CHECK(wm.stopAnimationClip(id, "FadeIn") == 1);
    CHECK(opacity() == doctest::Approx(0.5f));
    CHECK(wm.restoreOriginalState(id) == 1);
    CHECK(opacity() == doctest::Approx(0.3f));
    // Nothing left to remember once it has been put back.
    CHECK(wm.restoreOriginalState(id) == 0);
}

TEST_CASE("Clips: stop all, and what 'original' means after two animations")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    const int label = t.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 100.0f;
        e.renderOpacity = 0.4f;
    }
    t.find(label)->rotation = 10.0f;
    t.animations.push_back(fadeClip(panel, "FadeIn", 0.0f, 1.0f, 1.0f));
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto opacity  = [&]{ return wm.tree(id)->find(panel)->renderOpacity; };
    auto rotation = [&]{ return wm.tree(id)->find(label)->rotation; };

    // A clip and a tween on two different properties: Stop All takes both, and
    // does not need to be told what is running.
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    REQUIRE(wm.animate(id, label, "Rotation", HE::UIPropValue::ofFloat(90.0f), 1.0f));
    wm.tick(0.5f);
    CHECK(wm.stopAllAnimations(id) == 2);
    CHECK_FALSE(wm.isAnimating());
    // Stopped, not rewound.
    CHECK(opacity() == doctest::Approx(0.5f));
    CHECK(rotation() > 10.0f);

    // A SECOND animation on a property must not record the first one's
    // mid-flight value as the original — the memory is of the widget, not of
    // the last thing that touched it.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    wm.tick(0.5f);
    CHECK(wm.restoreOriginalState(id) == 2);
    CHECK(opacity() == doctest::Approx(0.4f));
    CHECK(rotation() == doctest::Approx(10.0f));
}

TEST_CASE("Clips: a clip and a tween never write the same property at once")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
    }
    t.animations.push_back(fadeClip(panel));
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // A tween is running; the clip that drives the same property takes it over.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 10.0f));
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    CHECK(wm.stopAnimations(id, panel, "Render Opacity") == 0);   // the clip took it

    // …and a tween started afterwards wins the property back, while the clip
    // keeps playing its other tracks. Two writers on one property is the fight
    // this rule exists to prevent, whichever side starts second.
    REQUIRE(wm.animate(id, panel, "Render Opacity", HE::UIPropValue::ofFloat(0.0f), 1.0f));
    CHECK(wm.isPlayingAnimation(id, "FadeIn"));
    CHECK(wm.stopAnimations(id, panel, "Render Opacity") == 1);
}

// The loop the whole feature closes: authored in the timeline, played from a
// graph. Through the registry rows a graph actually calls, not the manager
// directly — a row that compiles and does nothing is the failure this catches.
TEST_CASE("Clips: a graph plays one by name through the engine API")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HorizonWorld world;
    WidgetManager wm;
    world.setWidgetManager(&wm);

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 1.0f;
    }
    t.animations.push_back(fadeClip(panel, "FadeIn", 0.0f, 1.0f, 1.0f));
    registerWidget(cm, t);

    const int id = wm.createWidget(cm, "mem://w.hasset");
    REQUIRE(id != 0);
    wm.showWidget(id);

    HE::impl::Ctx c;
    c.world = &world;
    c.content = &cm;
    CHECK_FALSE(HE::impl::widget::isPlayingAnimation(c, id, "FadeIn"));
    CHECK_FALSE(HE::impl::widget::playAnimation(c, id, "Nope"));
    REQUIRE(HE::impl::widget::playAnimation(c, id, "FadeIn"));
    CHECK(HE::impl::widget::isPlayingAnimation(c, id, "FadeIn"));
    wm.tick(0.5f);
    CHECK(wm.tree(id)->find(panel)->renderOpacity == doctest::Approx(0.5f));
    CHECK(HE::impl::widget::stopAnimationClip(c, id, "FadeIn") == 1);
    CHECK_FALSE(HE::impl::widget::isPlayingAnimation(c, id, "FadeIn"));

    // The looped row overrides what the clip says, which is the only reason it
    // exists beside the plain one.
    REQUIRE(HE::impl::widget::playAnimationLooped(c, id, "FadeIn", true));
    wm.tick(2.5f);
    CHECK(HE::impl::widget::isPlayingAnimation(c, id, "FadeIn"));   // still going
    CHECK(HE::impl::widget::stopAnimationClip(c, id, "") == 1);

    // Stop All and Restore, through the rows a graph calls. Restore puts the
    // opacity back to the 1.0 the widget was authored with, from wherever the
    // half-played clip left it.
    REQUIRE(HE::impl::widget::playAnimation(c, id, "FadeIn"));
    wm.tick(0.5f);
    CHECK(HE::impl::widget::stopAllAnimations(c, id) == 1);
    CHECK(wm.tree(id)->find(panel)->renderOpacity == doctest::Approx(0.5f));
    CHECK(HE::impl::widget::restoreOriginalState(c, id) == 1);
    CHECK(wm.tree(id)->find(panel)->renderOpacity == doctest::Approx(1.0f));

    // Backwards and "put it back afterwards", the two knobs the Play node has,
    // through the row rather than through the manager.
    REQUIRE(HE::impl::widget::playAnimation(c, id, "FadeIn", /*restore=*/true, "Backward"));
    wm.tick(0.25f);
    CHECK(wm.tree(id)->find(panel)->renderOpacity == doctest::Approx(0.75f));
    wm.tick(1.0f);
    CHECK(wm.tree(id)->find(panel)->renderOpacity == doctest::Approx(1.0f));   // restored

    // Nobody wired the Widget pin: with no calling instance either, there is no
    // widget to guess and the call is a no-op rather than a wrong guess.
    CHECK_FALSE(HE::impl::widget::playAnimation(c, 0, "FadeIn"));
    CHECK(HE::impl::widget::stopAllAnimations(c, 0) == 0);
}

// A component's clips are the component's: its tracks name elements by the ids
// they had in ITS asset, and a graft renumbers everything. Without the offset a
// clip inside an embedded widget animates whatever now happens to have id 1.
TEST_CASE("Clips: an embedded component's animation plays on its own elements")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The component: one panel, one clip that fades it.
    HE::UIWidgetTree comp;
    comp.canvasWidth = 100.0f; comp.canvasHeight = 100.0f;
    comp.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int inner = comp.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *comp.find(inner);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 1.0f;
    }
    comp.animations.push_back(fadeClip(inner, "FadeIn", 1.0f, 0.0f, 1.0f));
    registerWidgetAs(cm, "mem://comp.hasset", comp);

    // The page: something else with id 1, then the component. If the offset were
    // forgotten, the clip would fade THIS panel instead.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int decoy = page.add(HE::UIWidgetType::Panel);
    page.find(decoy)->name = "Slot";   // somewhere for addChild to graft into
    {
        HE::UIElement& e = *page.find(decoy);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 200.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        e.renderOpacity = 1.0f;
    }
    const int refId = page.add(HE::UIWidgetType::WidgetRef);
    {
        auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(refId));
        r->widgetPath = "mem://comp.hasset";
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->posX = 0.0f; r->posY = 0.0f; r->sizeX = 100.0f; r->sizeY = 100.0f;
    }
    registerWidgetAs(cm, "mem://page.hasset", page);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(decoy == 1);   // the whole point: local id 1 exists in BOTH trees

    // The page does not own the clip, but the component it embeds does, and
    // playing by name finds it there.
    REQUIRE(wm.playAnimation(id, "FadeIn"));
    wm.tick(0.5f);
    // The component's panel moved…
    const HE::UIElement* grafted = nullptr;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->id > refId) { grafted = ep.get(); break; }
    REQUIRE(grafted);
    CHECK(grafted->renderOpacity == doctest::Approx(0.5f));
    // …and the page's own panel, which has the id the clip names, did not.
    CHECK(wm.tree(id)->find(decoy)->renderOpacity == doctest::Approx(1.0f));

    // "This widget" for an engine call with the Widget pin left unwired. For an
    // EMBEDDED component's graph that is the page it was grafted into: the page
    // is what owns the elements and the clips its offset points at, so playing
    // its own "FadeIn" from inside the component has to land on the same tree.
    const HorizonCode::InstanceId embedded =
        wm.addChild(cm, id, "Slot", "mem://comp.hasset");
    CHECK(embedded != 0);
    CHECK(wm.widgetIdForScript(embedded) == id);
    // Nothing to resolve is not a wrong guess: no instance, no widget.
    CHECK(wm.widgetIdForScript(0) == 0);
    CHECK(wm.widgetIdForScript(999999) == 0);
}

// Get/Set Property reach an element of the widget the graph belongs to, by the
// id it has there. The by-REFERENCE pair reaches one through a widget reference
// and by NAME, which is what lets a graph act on a widget it did not author —
// and what makes the id offset of an embedded component matter again.
TEST_CASE("Get/Set Property (Ref): by name, inside whatever the reference points at")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A component with a "Title" of its own…
    HE::UIWidgetTree comp;
    comp.canvasWidth = 100.0f; comp.canvasHeight = 100.0f;
    comp.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int compTitle = comp.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *comp.find(compTitle);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 20.0f;
        e.name = "Title";
        e.renderOpacity = 1.0f;
    }
    // Its graph: two functions, one writing an element that exists in it and one
    // writing a name that does not. Both leave Target unwired, which means the
    // instance that is running — the component, not the page it sits in.
    HorizonCode::Graph cg;
    {
        HorizonCode::Node entry; entry.type = NodeType::FunctionEntry; entry.s = "Go";
        const int entryId = cg.addNode(entry);
        HorizonCode::Node set; set.type = NodeType::SetPropertyOn;
        set.s = "Render Opacity"; set.propType = PinType::Float;
        HorizonCode::Value nameV; nameV.type = PinType::String; nameV.s = "Title";
        set.pinDefaults[1] = nameV;
        const int setId = cg.addNode(set);
        HorizonCode::Node lit; lit.type = NodeType::ConstFloat; lit.f[0] = 0.25f;
        const int litId = cg.addNode(lit);
        REQUIRE(cg.connect(entryId, 0, setId, 0));   // exec
        // Unified pin index: [exec in][exec out][Target][Element][Value].
        REQUIRE(cg.connect(litId, 0, setId, 4));

        HorizonCode::Node entry2; entry2.type = NodeType::FunctionEntry; entry2.s = "Missing";
        const int entry2Id = cg.addNode(entry2);
        HorizonCode::Node set2; set2.type = NodeType::SetPropertyOn;
        set2.s = "Render Opacity"; set2.propType = PinType::Float;
        HorizonCode::Value nope; nope.type = PinType::String; nope.s = "Nope";
        set2.pinDefaults[1] = nope;
        const int set2Id = cg.addNode(set2);
        HorizonCode::Node lit2; lit2.type = NodeType::ConstFloat; lit2.f[0] = 0.0f;
        const int lit2Id = cg.addNode(lit2);
        REQUIRE(cg.connect(entry2Id, 0, set2Id, 0));
        REQUIRE(cg.connect(lit2Id, 0, set2Id, 4));
    }
    registerWidgetAs(cm, "mem://comp.hasset", comp, &cg);

    // …inside a page that also has one. Same name, two trees: the whole reason
    // the lookup is scoped to what the reference stands for.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int pageTitle = page.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *page.find(pageTitle);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 200.0f; e.sizeX = 100.0f; e.sizeY = 20.0f;
        e.name = "Title";
        e.renderOpacity = 1.0f;
    }
    // The slot, placed in the designer: a WidgetRef with a NAME, which is what
    // makes the component in it addressable from the graph.
    const int slot = page.add(HE::UIWidgetType::WidgetRef);
    {
        auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(slot));
        r->widgetPath = "mem://comp.hasset";
        r->name = "Card";
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->posX = 0.0f; r->posY = 0.0f; r->sizeX = 100.0f; r->sizeY = 100.0f;
    }
    registerWidgetAs(cm, "mem://page.hasset", page);

    // The runtime is held here so the test can call the COMPONENT's own
    // function: its graph is its own instance, which nothing outside reaches
    // through the page.
    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    const HorizonCode::InstanceId child = wm.childInstance(id, "Card");
    REQUIRE(child != 0);

    // The page's own "Title" and the component's are two different elements
    // with one name; the grafted one sits past the page's ids.
    const HE::UIElement* grafted = nullptr;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "Title" && ep->id != pageTitle) grafted = ep.get();
    REQUIRE(grafted);

    // The component's own graph, run through the runtime: Target left unwired,
    // so it means the instance that is calling — the COMPONENT, whose "Title"
    // is not the page's. Get the value back the same way and compare, so the
    // read is checked against the same scoping as the write.
    REQUIRE(rt.callFunction(child, "Go"));
    CHECK(grafted->renderOpacity == doctest::Approx(0.25f));
    CHECK(wm.tree(id)->find(pageTitle)->renderOpacity == doctest::Approx(1.0f));

    // A name that is not in THAT tree writes nothing: a graph pointed at the
    // wrong widget must not be able to invent an element in it.
    REQUIRE(rt.callFunction(child, "Missing"));
    CHECK(grafted->renderOpacity == doctest::Approx(0.25f));
    CHECK(wm.tree(id)->find(pageTitle)->renderOpacity == doctest::Approx(1.0f));

    // The other kind of reference: what SITS IN the slot. A component is an
    // instance, so the slot's name yields the handle its functions and its
    // public variables are reached through — and, wired into a Set Property
    // (Ref), the page can drive the component's element from outside.
    HorizonWorld world;
    world.setWidgetManager(&wm);
    HE::impl::Ctx c;
    c.world = &world;
    c.content = &cm;
    CHECK(HE::impl::widget::childRef(c, id, "Card") == child);
    // The slot has to be a slot: a plain element is not an instance, and a name
    // nobody carries is not one either.
    CHECK(HE::impl::widget::childRef(c, id, "Title") == 0u);
    CHECK(HE::impl::widget::childRef(c, id, "Nope") == 0u);
    CHECK(HE::impl::widget::childRef(c, id, "") == 0u);
    CHECK(HE::impl::widget::childRef(c, 0, "Card") == 0u);
}

// The layer decides what the arrows MEAN. With a list hanging open, up and down
// step through its entries; moving the focus to the next button would be
// answering a question nobody asked — and that button is not even reachable,
// because the open list has taken the whole input.
TEST_CASE("Navigation: an open list takes the arrows, the buttons behind it do not")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 800.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int combo = t.add(HE::UIWidgetType::ComboBox);
    {
        auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(combo));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 0.0f; cb->posY = 0.0f; cb->sizeX = 200.0f; cb->sizeY = 20.0f;
        cb->options = { "Zero", "One", "Two", "Three" };
        cb->selectedIndex = 1;
    }
    // Something to navigate to, so "the focus did not move" means something.
    const int below = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(below);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 400.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    using Nav = WidgetManager::NavDir;
    auto box = [&]{ return dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo)); };

    // Open it with the keyboard, which is the case this is about.
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(wm.focusedElement() == combo);
    CHECK(wm.activateFocused());
    REQUIRE(box()->open);
    CHECK(wm.hasOpenDropdown());
    // Opening highlights what is already selected, so the first arrow steps
    // from there rather than from the top of the list.
    CHECK(box()->hoverIndex == 1);

    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 2);
    // …and the focus did NOT go to the button below. That is the whole point.
    CHECK(wm.focusedElement() == combo);

    CHECK(wm.navigate(Nav::Up, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 1);
    // Left and right belong to nobody here: refused rather than falling through
    // to the elements underneath the open list.
    CHECK_FALSE(wm.navigate(Nav::Left, 400.0f, 800.0f));
    CHECK_FALSE(wm.navigate(Nav::Right, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 1);

    // Clamped at both ends, not wrapped: a highlight that reappears at the other
    // end is a jump you have to watch to understand.
    CHECK(wm.navigate(Nav::Up, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 0);
    CHECK_FALSE(wm.navigate(Nav::Up, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 0);

    // Enter takes the highlighted entry and closes the list — the same thing
    // letting the button go over it does.
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 1);
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(wm.activateFocused());
    CHECK(box()->selectedIndex == 2);
    CHECK_FALSE(box()->open);
    CHECK_FALSE(wm.hasOpenDropdown());

    // With the list shut, the arrows are the focus's again.
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(wm.focusedElement() == below);

    // ── Tab belongs to the list too ─────────────────────────────────────────
    // The layer on top decides what a key means, and that is as true of Tab as
    // of the arrows: it used to close the list and move on, which walked out of
    // a list somebody had just opened. Inside one it is simply the down arrow.
    CHECK(wm.setFocus(id, combo));
    CHECK(wm.activateFocused());
    REQUIRE(box()->open);
    const int from = box()->hoverIndex;
    CHECK(wm.focusNext(false, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == from + 1);
    CHECK(box()->open);                        // …and it is still open
    CHECK(wm.focusedElement() == combo);       // …and the focus never left
    CHECK(wm.focusNext(true, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == from);
    // Escape is still how you leave without choosing.
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(box()->open);
    CHECK(wm.focusNext(false, 400.0f, 800.0f));
    CHECK(wm.focusedElement() == below);
}

// A focus ring made of four edge quads can only draw a square, so a rounded
// search field wore a square ring with its corners poking out of it. A ring
// whose shape disagrees with the thing it marks reads as a drawing mistake, not
// as focus.
TEST_CASE("Focus: the ring follows the field's own corners")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int field = t.add(HE::UIWidgetType::TextInput);
    {
        HE::UIElement& e = *t.find(field);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
        e.cornerRadius = glm::vec4(12.0f);   // a search field, as they are drawn
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setFocus(id, field));

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // Exactly ONE outlined object — the shared ring, and no second one of the
    // field's own — round, and drawn ON the element's edge rather than outside
    // it: a text field clips its own glyphs to its rect, so a ring two pixels
    // beyond that edge is two pixels of clipped-away nothing.
    int rings = 0;
    for (const UIRenderObject& ro : out)
    {
        if (ro.borderWidth <= 0.0f || ro.color.a > 0.001f) continue;
        CHECK(ro.position.x == doctest::Approx(0.0f));
        CHECK(ro.position.y == doctest::Approx(0.0f));
        CHECK(ro.size.x == doctest::Approx(200.0f));
        CHECK(ro.size.y == doctest::Approx(40.0f));
        CHECK(ro.cornerRadius.x == doctest::Approx(12.0f));
        CHECK(ro.borderColor.r > ro.borderColor.b);   // the focus amber
        ++rings;
    }
    CHECK(rings == 1);

    // …and none of the old edge slivers: a 2 px band the width of the field is
    // what a square ring is made of, and there must not be one left.
    int slivers = 0;
    for (const UIRenderObject& ro : out)
        if (ro.type == 0 && std::fabs(ro.size.y - 2.0f) < 0.01f &&
            ro.size.x > 100.0f)
        {
            ++slivers;
            MESSAGE("sliver at " << ro.position.x << "," << ro.position.y
                    << " size " << ro.size.x << "x" << ro.size.y
                    << " colour a=" << ro.color.a);
        }
    CHECK(slivers == 0);

    // ── …and around the FRAME when an ancestor claims to be the control ──────
    // A search field is a rounded frame with an icon and a text field inset
    // between them. The field takes the keyboard, so the ring landed on the
    // field: a small rectangle floating inside a pill, marking a part nobody
    // thinks of as the control.
    {
        HE::UIWidgetTree st;
        st.canvasWidth = 400.0f; st.canvasHeight = 400.0f;
        st.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int frame = st.add(HE::UIWidgetType::Panel);
        {
            HE::UIElement& e = *st.find(frame);
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 300.0f; e.sizeY = 34.0f;
            e.cornerRadius = glm::vec4(17.0f);   // the pill
            e.focusFrame = true;
        }
        const int inner = st.add(HE::UIWidgetType::TextInput);
        {
            HE::UIElement& e = *st.find(inner);
            e.parentId = frame;
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 14.0f; e.posY = 2.0f; e.sizeX = 272.0f; e.sizeY = 30.0f;
        }
        TempWidgetDir dir2;
        ContentManager cm2(dir2.path.string());
        registerWidgetAs(cm2, "mem://search.hasset", st);

        WidgetManager wm2;
        const int sid = createShown(wm2, cm2, "mem://search.hasset");
        REQUIRE(sid != 0);
        REQUIRE(wm2.setFocus(sid, inner));

        std::vector<UIRenderObject> so;
        wm2.extract(400.0f, 400.0f, so);
        int framed = 0;
        for (const UIRenderObject& ro : so)
        {
            if (ro.borderWidth <= 0.0f || ro.color.a > 0.001f) continue;
            // The frame's rect, not the field's — and the frame's rounding.
            CHECK(ro.position.x == doctest::Approx(0.0f));
            CHECK(ro.size.x == doctest::Approx(300.0f));
            CHECK(ro.size.y == doctest::Approx(34.0f));
            CHECK(ro.cornerRadius.x == doctest::Approx(17.0f));
            ++framed;
        }
        CHECK(framed == 1);
    }

    // Nothing of the sort while it is not focused.
    REQUIRE(wm.setFocus(id, 0));
    out.clear();
    wm.extract(400.0f, 400.0f, out);
    for (const UIRenderObject& ro : out)
    {
        const bool outlined = ro.borderWidth > 0.0f && ro.color.a <= 0.001f;
        CHECK_FALSE(outlined);
    }
}

// An application calls processPointer every frame whether the mouse stirred or
// not. The open list took "where the mouse is" from every one of those calls,
// so the arrow keys set the highlight and the very next frame put it back — the
// row flashed and the selection snapped home, which is what it looked like.
TEST_CASE("Navigation: a mouse that has not moved does not take the highlight back")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 800.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int combo = t.add(HE::UIWidgetType::ComboBox);
    {
        auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(combo));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 0.0f; cb->posY = 0.0f; cb->sizeX = 200.0f; cb->sizeY = 20.0f;
        cb->options = { "Zero", "One", "Two", "Three" };
        cb->selectedIndex = 0;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    using Nav = WidgetManager::NavDir;
    auto box = [&]{ return dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo)); };
    // The pointer parked well away from the list, which is where it is when
    // somebody is using the keyboard.
    auto idleFrame = [&]{ wm.processPointer(400.0f, 800.0f, 380.0f, 700.0f, false, true); };

    idleFrame();
    REQUIRE(wm.setFocus(id, combo));
    REQUIRE(wm.activateFocused());   // the keyboard's way of opening one
    REQUIRE(box()->open);
    CHECK(box()->hoverIndex == 0);

    // Two arrows and a frame between them, exactly as an application runs it.
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    CHECK(box()->hoverIndex == 1);
    idleFrame();
    CHECK(box()->hoverIndex == 1);   // …and it stays there
    CHECK(wm.navigate(Nav::Down, 400.0f, 800.0f));
    idleFrame();
    idleFrame();
    CHECK(box()->hoverIndex == 2);

    // A mouse that MOVES takes it back, because then it is the mouse's again.
    // Over the second row of the list, which hangs under the closed box.
    wm.processPointer(400.0f, 800.0f, 100.0f, 30.0f, false, true);
    CHECK(box()->hoverIndex == 0);
    wm.processPointer(400.0f, 800.0f, 100.0f, 50.0f, false, true);
    CHECK(box()->hoverIndex == 1);
}

// "Something is focused" and "a text field owns the keyboard" are different
// questions, and answering the second with the first is why menu navigation
// worked exactly once: both apps gate the arrow keys on this, the first press
// focused a button, and from then on every key was routed into the widget as if
// somebody were typing. It also started SDL text input, and swallowed the
// movement keys from gameplay, for a focused BUTTON.
TEST_CASE("Navigation: a focused button does not claim the keyboard")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    const int field = t.add(HE::UIWidgetType::TextInput);
    {
        HE::UIElement& e = *t.find(field);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    const int readOnly = t.add(HE::UIWidgetType::TextInput);
    {
        auto* e = dynamic_cast<HE::UITextInput*>(t.find(readOnly));
        e->editable = false;                 // still selectable
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 200.0f; e->sizeX = 200.0f; e->sizeY = 40.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    CHECK_FALSE(wm.hasFocusedTextField());
    wm.setFocus(id, btn);
    CHECK(wm.focusedElement() == btn);
    CHECK_FALSE(wm.hasFocusedTextField());   // a button is not a text field

    wm.setFocus(id, field);
    CHECK(wm.hasFocusedTextField());
    // Read-only but selectable: it takes the arrows to move its selection and
    // Ctrl+C to copy out, so it owns the keyboard just as much.
    wm.setFocus(id, readOnly);
    CHECK(wm.hasFocusedTextField());

    // …and back to a button, which hands the keyboard back. The arrows keep
    // working, which is the behaviour this whole thing is about.
    wm.setFocus(id, btn);
    CHECK_FALSE(wm.hasFocusedTextField());
    CHECK(wm.navigate(WidgetManager::NavDir::Down, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == field);
}

// Standing on a field and typing into it are two states, and the tab order dies
// in the first search box it meets unless they are. Reaching one with Tab used
// to hand it the keyboard on the spot, so every key after that was text — Tab
// included, which is why there was no way back out.
TEST_CASE("Navigation: a field takes the keyboard only when it is confirmed")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int field = t.add(HE::UIWidgetType::TextInput);
    {
        HE::UIElement& e = *t.find(field);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto text = [&]{ return dynamic_cast<const HE::UITextInput*>(wm.tree(id)->find(field))->text; };

    // Tab onto it: focused, ringed, and NOT taking keystrokes.
    REQUIRE(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == field);
    CHECK(wm.hasFocusedTextField());     // a text field HAS the focus…
    CHECK_FALSE(wm.isEditingText());     // …and does not own the keyboard
    wm.inputText("no");
    CHECK(text().empty());

    // …so Tab still means Tab. This is the bug: it used to stay here for ever.
    REQUIRE(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == btn);

    // Back, and confirmed this time.
    REQUIRE(wm.focusNext(true, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == field);
    CHECK(wm.activateFocused());
    CHECK(wm.isEditingText());
    wm.inputText("yes");
    CHECK(text() == "yes");

    // Escape leaves the field WITHOUT moving the focus, so the next Tab carries
    // on from here rather than from the top of the form.
    CHECK(wm.stopEditingText());
    CHECK_FALSE(wm.isEditingText());
    CHECK(wm.focusedElement() == field);
    CHECK_FALSE(wm.stopEditingText());   // nothing left to leave
    wm.inputText("!");
    CHECK(text() == "yes");
    REQUIRE(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == btn);

    // A CLICK is its own confirmation: pointing at a field and pressing is
    // nobody's idea of "select it for later".
    wm.processPointer(400.0f, 400.0f, 100.0f, 20.0f, true, true);
    CHECK(wm.focusedElement() == field);
    CHECK(wm.isEditingText());
    wm.processPointer(400.0f, 400.0f, 100.0f, 20.0f, false, true);

    // And walking away drops it again, whatever it was doing.
    REQUIRE(wm.focusNext(false, 400.0f, 400.0f));
    CHECK_FALSE(wm.isEditingText());
}

TEST_CASE("Navigation: Tab walks the form in hierarchy order and wraps")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // Built so that HIERARCHY order and ID order disagree, which is the whole
    // claim: the box comes first in the tree but its children are created last,
    // so walking the element vector would visit the loose button before them.
    // Ids: box 1, loose 2, first 3, second 4, hidden 5.
    // Hierarchy: first, second, then loose.  Ids: loose, first, second.
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    {
        HE::UIElement& e = *t.find(box);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
    }
    const int loose = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(loose);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 300.0f; e.sizeX = 100.0f; e.sizeY = 40.0f;
    }
    const int first  = t.add(HE::UIWidgetType::Button);
    const int second = t.add(HE::UIWidgetType::CheckBox);
    const int hidden = t.add(HE::UIWidgetType::Button);
    for (int c : { first, second, hidden }) t.find(c)->parentId = box;
    t.find(hidden)->visible = false;   // not reachable, so not in the order
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Nothing focused: the first Tab takes the first element of the TREE, which
    // is the box's first child — not the loose button, which has the lower id.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == first);
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == second);
    // Out of the box and on to the next root. The hidden one is skipped.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == loose);
    // The end wraps round to the beginning: a form is a ring you cycle through.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == first);
    // Shift+Tab goes back, and wraps the other way.
    CHECK(wm.focusNext(true, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == loose);
    CHECK(wm.focusNext(true, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == second);
    // The box itself is not in the order: a container takes no input, so it is
    // not a stop on the way through.
    CHECK(wm.focusedElement() != box);
}

// Tab Index is the override on top of that order, for the two cases the tree
// cannot express: "this one first, whatever the tree says" and "skip this on the
// way through". Both are checked against the SAME tree as the test above, so a
// difference here can only be the index.
TEST_CASE("Navigation: Tab Index reorders the route and takes elements off it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    {
        HE::UIElement& e = *t.find(box);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
    }
    const int loose = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(loose);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 300.0f; e.sizeX = 100.0f; e.sizeY = 40.0f;
    }
    const int first  = t.add(HE::UIWidgetType::Button);
    const int second = t.add(HE::UIWidgetType::CheckBox);
    const int third  = t.add(HE::UIWidgetType::Button);
    for (int c : { first, second, third }) t.find(c)->parentId = box;

    // The loose button is LAST in the tree and asked to be first; the third
    // child asks to be second, though the tree puts it behind both its
    // siblings; the check box asks to be left out. `first` stays at 0 and keeps
    // the place the tree gave it, which is now the back of the route.
    t.find(loose)->tabIndex  = 1;
    t.find(third)->tabIndex  = 2;
    t.find(second)->tabIndex = -1;
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Ahead of every 0, so the first Tab lands on it and not on the box's child.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == loose);
    // Two positives sort against each other, ascending, and that beats the tree.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == third);
    // Then the un-indexed remainder, in tree order.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == first);
    // …and round again: the check box behind it is off the route, so the ring
    // wraps past it rather than stopping there.
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == loose);
    // Backwards skips it too, rather than sticking on it.
    CHECK(wm.focusNext(true, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == first);

    // Off the route is not out of reach: setFocus (and a click, which is the
    // same door) still gets there, and Tab from there carries on from HERE
    // rather than starting the form over.
    CHECK(wm.setFocus(id, second));
    CHECK(wm.focusedElement() == second);
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == loose);
}

// Text Align for the text a control draws itself: saved only once set, a check
// box's label and a field's content move with it, and a click in a right-aligned
// field still lands on the character under it.
TEST_CASE("Text Align: a control's own text takes left, centre or right")
{
    HE::UIWidgetTree t;
    const int c = t.add(HE::UIWidgetType::CheckBox);
    CHECK(HE::uiWidgetTreeToJson(t).find("textAlign") == std::string::npos);
    t.find(c)->setPropAny("Text Align", HE::UIPropValue::ofInt(2));
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.find(c)->textAlign == 2);

    // The label: its first glyph is the first quad after the box and the tick.
    auto lastGlyphRight = [](const HE::UIElement& e)
    {
        std::vector<UIRenderObject> q;
        e.render({ 0.0f, 0.0f, 300.0f, 40.0f }, {}, {}, 1.0f, q);
        REQUIRE_FALSE(q.empty());
        return q.back().position.x + q.back().size.x;
    };
    HE::UICheckBox box;
    box.label = "Sound";
    const float left = lastGlyphRight(box);
    box.textAlign = 1;
    const float centre = lastGlyphRight(box);
    box.textAlign = 2;
    const float right = lastGlyphRight(box);
    CHECK(centre > left + 20.0f);
    CHECK(right > centre + 20.0f);
    CHECK(right <= 300.5f);

    // The field: the text moves, and the click that aims at its last letter
    // puts the caret after it, as it does when the text is on the left.
    HE::UITextInput field;
    field.text = "abc";
    auto textRight = [&]
    {
        std::vector<UIRenderObject> q;
        field.render({ 0.0f, 0.0f, 300.0f, 40.0f }, {}, {}, 1.0f, q);
        float r = 0.0f;
        for (const UIRenderObject& o : q)
            if (o.type == 2) r = std::max(r, o.position.x + o.size.x);   // glyph quads
        return r;
    };
    const float fieldLeft = textRight();
    CHECK(field.alignShiftPx == doctest::Approx(0.0f));
    field.textAlign = 2;
    const float fieldRight = textRight();
    CHECK(fieldRight > fieldLeft + 100.0f);
    CHECK(field.alignShiftPx > 100.0f);
    // caretAtPoint takes x relative to the text area: the far right is past "c",
    // the shifted start is before "a".
    CHECK(field.caretAtPoint(field.alignShiftPx + 500.0f, 20.0f, 1.0f, 1.0f) == 3);
    CHECK(field.caretAtPoint(field.alignShiftPx + 1.0f, 20.0f, 1.0f, 1.0f) == 0);
    CHECK(field.caretAtPoint(1.0f, 20.0f, 1.0f, 1.0f) == 0);

    // Several lines: each line goes to the right edge by itself, and a click
    // on the second line finds its letters where they now are.
    HE::UITextInput area;
    area.multiline = true;
    area.text = "ab\nabcdef";
    auto lineRights = [&]
    {
        std::vector<UIRenderObject> q;
        area.render({ 0.0f, 0.0f, 300.0f, 120.0f }, {}, {}, 1.0f, q);
        std::map<long, float> byRow;   // glyph row (rounded baseline band) → right edge
        float top = 1e9f;
        for (const UIRenderObject& o : q) if (o.type == 2) top = std::min(top, o.position.y);
        for (const UIRenderObject& o : q)
            if (o.type == 2)
            {
                const long row = static_cast<long>(std::floor((o.position.y - top) / area.fontSize));
                byRow[row] = std::max(byRow[row], o.position.x + o.size.x);
            }
        return byRow;
    };
    const std::map<long, float> leftRows = lineRights();
    REQUIRE(leftRows.size() == 2);
    area.textAlign = 2;
    const std::map<long, float> rightRows = lineRights();
    REQUIRE(rightRows.size() == 2);
    CHECK(rightRows.begin()->second > leftRows.begin()->second + 100.0f);
    CHECK(rightRows.begin()->second == doctest::Approx(rightRows.rbegin()->second).epsilon(0.02));
    const float secondLineY = area.fontSize * 1.7f;
    CHECK(area.caretAtPoint(1.0f, secondLineY, 1.0f, 1.0f) == 3);       // left of the line: its start
    CHECK(area.caretAtPoint(5000.0f, secondLineY, 1.0f, 1.0f) == 9);    // right of it: its end
    area.textAlign = 0;
    lineRights();
    const size_t mid = area.caretAtPoint(leftRows.rbegin()->second * 0.5f, secondLineY, 1.0f, 1.0f);
    area.textAlign = 2;
    lineRights();
    // The same letters, moved: the old middle of the line is now left of it.
    CHECK(mid > 3);
    CHECK(area.caretAtPoint(leftRows.rbegin()->second * 0.5f, secondLineY, 1.0f, 1.0f) == 3);
}

// Every type that offers Text Align moves its text with it (a Tab Box's tab is
// as wide as its label, so there is no room to move in), and a Date Picker's
// day cells stay centred whatever it says.
TEST_CASE("Text Align: every type that offers it honours it")
{
    int moved = 0;
    for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
    {
        auto e = HE::makeUIElement(t);
        bool offered = false;
        for (const HE::UIPropDesc& d : e->allProperties()) offered |= d.name == "Text Align";
        if (!offered) continue;
        auto glyphs = [&]
        {
            std::vector<UIRenderObject> q, g;
            e->render({ 0.0f, 0.0f, 600.0f, 300.0f }, {}, {}, 1.0f, q);
            for (const UIRenderObject& o : q) if (o.type == 2) g.push_back(o);
            return g;
        };
        e->textAlign = 0;
        const std::vector<UIRenderObject> left = glyphs();
        e->textAlign = 2;
        const std::vector<UIRenderObject> right = glyphs();
        if (left.empty()) continue;   // draws no text until it is given some
        INFO(HE::uiWidgetTypeName(t));
        REQUIRE(right.size() == left.size());
        bool any = false;
        for (size_t i = 0; i < left.size(); ++i) any |= right[i].position.x > left[i].position.x + 1.0f;
        if (t != HE::UIWidgetType::TabBox) { CHECK(any); }
        if (any) ++moved;
        if (t == HE::UIWidgetType::DatePicker)
            CHECK(right.back().position.x == doctest::Approx(left.back().position.x));
    }
    CHECK(moved >= 4);
}

// A base property that is not saved when it is at its default is a base property
// that costs nothing: every widget authored before it existed writes the same
// bytes it always did.
TEST_CASE("Tab Index: written only once set, read back as authored")
{
    HE::UIWidgetTree t;
    const int b = t.add(HE::UIWidgetType::Button);
    const std::string plain = HE::uiWidgetTreeToJson(t);
    CHECK(plain.find("tabIndex") == std::string::npos);

    t.find(b)->tabIndex = -1;
    const std::string withIt = HE::uiWidgetTreeToJson(t);
    CHECK(withIt.find("tabIndex") != std::string::npos);

    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(withIt, back));
    CHECK(back.find(b)->tabIndex == -1);

    // …and through the property table, which is how a script and a theme reach
    // it. Negative on purpose: nothing clamps it, all three ranges mean something.
    back.find(b)->setPropAny("Tab Index", HE::UIPropValue::ofInt(3));
    CHECK(back.find(b)->getPropAny("Tab Index").i == 3);
    CHECK(back.find(b)->clone()->tabIndex == 3);
}

TEST_CASE("Navigation: Tab shuts an open list, and stays inside a dialog")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The page behind, with a button of its own to escape to.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int pageBtn = page.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *page.find(pageBtn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 40.0f;
    }
    registerWidgetAs(cm, "mem://page.hasset", page);

    HE::UIWidgetTree dlg;
    dlg.canvasWidth = 400.0f; dlg.canvasHeight = 400.0f;
    dlg.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int combo = dlg.add(HE::UIWidgetType::ComboBox);
    {
        auto* cb = dynamic_cast<HE::UIComboBox*>(dlg.find(combo));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 100.0f; cb->posY = 100.0f; cb->sizeX = 200.0f; cb->sizeY = 20.0f;
        cb->options = { "A", "B", "C" };
        cb->selectedIndex = 0;
    }
    const int ok = dlg.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *dlg.find(ok);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 100.0f; e.posY = 200.0f; e.sizeX = 100.0f; e.sizeY = 40.0f;
    }
    registerWidgetAs(cm, "mem://dlg.hasset", dlg);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://page.hasset") != 0);
    const int dialog = wm.createWidget(cm, "mem://dlg.hasset");
    REQUIRE(dialog != 0);
    wm.showModal(dialog);

    // Tab stays in the dialog — it never reaches the page's button, which is
    // the focus trap the layer exists for. Asked by WIDGET, not by element id:
    // ids are per widget, so the page's button and the dialog's combo are both
    // element 1 and comparing those would prove nothing.
    for (int i = 0; i < 6; ++i)
    {
        CHECK(wm.focusNext(false, 400.0f, 400.0f));
        CHECK(wm.focusedWidget() == dialog);
    }
    (void)pageBtn;

    // Open the list, then Tab: it steps through the LIST and stays open. The
    // layer on top decides what a key means, and walking out of a list somebody
    // has just opened is answering a question nobody asked — the same reason
    // the arrows belong to it.
    wm.setFocus(dialog, combo);
    CHECK(wm.activateFocused());
    REQUIRE(wm.hasOpenDropdown());
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.hasOpenDropdown());
    CHECK(wm.focusedElement() == combo);
    // Stepping is not choosing: nothing is taken until Enter.
    CHECK(dynamic_cast<const HE::UIComboBox*>(wm.tree(dialog)->find(combo))->selectedIndex == 0);
    // …and once it is shut, Tab is the form's again.
    CHECK(wm.closeTopLayer());
    CHECK(wm.focusNext(false, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == ok);
}

TEST_CASE("Navigation: left and right step a focused slider instead of leaving it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sl = t.add(HE::UIWidgetType::Slider);
    { HE::UIElement& e = *t.find(sl);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 30.0f;
      e.setProp("Value", HE::UIPropValue::ofFloat(0.5f)); }
    const int btn = t.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *t.find(btn);
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 250.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 30.0f; }
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    using Nav = WidgetManager::NavDir;
    REQUIRE(wm.navigate(Nav::Down, 400.0f, 400.0f));
    REQUIRE(wm.focusedElement() == sl);

    // Right steps the value and keeps the focus — the button next to it does
    // NOT steal it, which is the whole point.
    CHECK(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == sl);
    for (int i = 0; i < 40; ++i) wm.navigate(Nav::Right, 400.0f, 400.0f);
    // At the maximum the key stops being consumed.
    CHECK_FALSE(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == sl);
}

TEST_CASE("Slider: a Step snaps drag and keys, Vertical runs bottom to top; neither is saved unset")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sl = t.add(HE::UIWidgetType::Slider);
    { HE::UIElement& e = *t.find(sl);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 30.0f; e.sizeY = 200.0f;
      // As authored before the two existed: nothing of them in the file.
      nlohmann::json was; e.writeJson(was);
      CHECK_FALSE(was.contains("step"));
      CHECK_FALSE(was.contains("vertical"));
      e.setProp("Max", HE::UIPropValue::ofFloat(10.0f));
      e.setProp("Value", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Step", HE::UIPropValue::ofFloat(2.0f));
      e.setProp("Vertical", HE::UIPropValue::ofBool(true));
      nlohmann::json now; e.writeJson(now);
      HE::UISlider back; back.readJson(now);
      CHECK(back.step == doctest::Approx(2.0f));
      CHECK(back.vertical); }
    registerWidget(cm, t);

    WidgetManager wm;
    const int wid = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(wid != 0);
    const HE::UIWidgetTree* live = wm.tree(wid);
    REQUIRE(live != nullptr);
    auto value = [&] { return live->find(sl)->getProp("Value").f; };

    // 70 px below the top of 200 = 65% up = 6.5, which the grid of 2 makes 6
    // (and the same x on a horizontal slider would have been 50%).
    wm.processPointer(400.0f, 400.0f, 15.0f, 190.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 15.0f, 70.0f, true, true);
    CHECK(value() == doctest::Approx(6.0f));
    wm.processPointer(400.0f, 400.0f, 15.0f, 70.0f, false, true);

    // Up is one Step more; at the top the key is no longer the slider's.
    using Nav = WidgetManager::NavDir;
    REQUIRE(wm.navigate(Nav::Down, 400.0f, 400.0f));
    REQUIRE(wm.focusedElement() == sl);
    CHECK(wm.navigate(Nav::Up, 400.0f, 400.0f));
    CHECK(value() == doctest::Approx(8.0f));
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(value() == doctest::Approx(6.0f));

    // The fill stands on the bottom edge and is as tall as the value.
    std::vector<UIRenderObject> quads;
    live->find(sl)->render({ 0.0f, 0.0f, 30.0f, 200.0f }, {}, {}, 1.0f, quads);
    REQUIRE(quads.size() == 3);
    CHECK(quads[1].size.y == doctest::Approx(120.0f));
    CHECK(quads[1].position.y + quads[1].size.y == doctest::Approx(200.0f));

    // A Step that does not divide the range: the last grid value is the end,
    // for the drag and for the keys alike (0 3 6 9, never 10).
    HE::UISlider odd; odd.maxValue = 10.0f; odd.step = 3.0f;
    CHECK(odd.snapped(10.0f) == doctest::Approx(9.0f));
    CHECK(odd.snapped(9.0f + 3.0f) == doctest::Approx(9.0f));
    HE::UISlider fine; fine.step = 0.1f;   // 1.0 is ON this grid, float or not
    CHECK(fine.snapped(1.0f) == doctest::Approx(1.0f));
}

TEST_CASE("Slider: Range has two handles that never cross, by mouse and by keys; unset it saves nothing")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sl = t.add(HE::UIWidgetType::Slider);
    { HE::UIElement& e = *t.find(sl);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 20.0f;
      nlohmann::json was; e.writeJson(was);
      CHECK_FALSE(was.contains("range"));
      CHECK_FALSE(was.contains("valueLow"));
      // …and the picture of a plain slider is the three quads it always was.
      std::vector<UIRenderObject> plain;
      e.render({ 0.0f, 0.0f, 200.0f, 20.0f }, {}, {}, 1.0f, plain);
      REQUIRE(plain.size() == 3);
      CHECK(plain[1].position.x == doctest::Approx(0.0f));
      CHECK(plain[1].size.x == doctest::Approx(100.0f));
      e.setProp("Max", HE::UIPropValue::ofFloat(10.0f));
      e.setProp("Value", HE::UIPropValue::ofFloat(8.0f));
      e.setProp("Range", HE::UIPropValue::ofBool(true));
      e.setProp("Value Low", HE::UIPropValue::ofFloat(2.0f));
      nlohmann::json now; e.writeJson(now);
      HE::UISlider back; back.readJson(now);
      CHECK(back.range);
      CHECK(back.valueLow == doctest::Approx(2.0f));
      // A file that has them the wrong way round is read as a span all the same.
      now["valueLow"] = 9.0f;
      HE::UISlider crossed; crossed.readJson(now);
      CHECK(crossed.low() == doctest::Approx(8.0f)); }
    registerWidget(cm, t);

    WidgetManager wm;
    const int wid = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(wid != 0);
    auto hi = [&] { return wm.tree(wid)->find(sl)->getProp("Value").f; };
    auto lo = [&] { return static_cast<const HE::UISlider*>(wm.tree(wid)->find(sl))->low(); };
    const auto drag = [&](float fromX, float toX)
    {
        wm.processPointer(400.0f, 400.0f, fromX, 10.0f, true, true);
        wm.processPointer(400.0f, 400.0f, toX, 10.0f, true, true);
        wm.processPointer(400.0f, 400.0f, toX, 10.0f, false, true);
    };

    // The fill lies between the handles, and there are two of those.
    { std::vector<UIRenderObject> quads;
      wm.tree(wid)->find(sl)->render({ 0.0f, 0.0f, 200.0f, 20.0f }, {}, {}, 1.0f, quads);
      REQUIRE(quads.size() == 4);
      CHECK(quads[1].position.x == doctest::Approx(40.0f));
      CHECK(quads[1].size.x == doctest::Approx(120.0f)); }

    // A press near the lower handle takes that one; it stops at the upper.
    drag(50.0f, 100.0f);
    CHECK(lo() == doctest::Approx(5.0f));
    CHECK(hi() == doctest::Approx(8.0f));
    drag(100.0f, 190.0f);
    CHECK(lo() == doctest::Approx(8.0f));
    CHECK(hi() == doctest::Approx(8.0f));
    // Both on one spot: the side the pointer is on decides.
    drag(170.0f, 200.0f);
    CHECK(hi() == doctest::Approx(10.0f));
    CHECK(lo() == doctest::Approx(8.0f));
    drag(165.0f, 200.0f);               // nearer the lower one, up to the end
    CHECK(lo() == doctest::Approx(10.0f));
    // Both at Max: a press there has to free the lower one, or nothing moves.
    drag(200.0f, 100.0f);
    CHECK(lo() == doctest::Approx(5.0f));
    CHECK(hi() == doctest::Approx(10.0f));
    // The upper one stops at the lower.
    drag(190.0f, 20.0f);
    CHECK(hi() == doctest::Approx(5.0f));
    CHECK(lo() == doctest::Approx(5.0f));
    drag(120.0f, 160.0f);
    CHECK(hi() == doctest::Approx(8.0f));

    // Keys: the arrows move the handle last taken (the upper), Enter switches.
    using Nav = WidgetManager::NavDir;
    REQUIRE(wm.setFocus(wid, sl));
    CHECK(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK(hi() == doctest::Approx(8.5f));
    CHECK(wm.activateFocused());
    CHECK(wm.navigate(Nav::Left, 400.0f, 400.0f));
    CHECK(lo() == doctest::Approx(4.5f));
    CHECK(hi() == doctest::Approx(8.5f));

    // A Value written below the lower end (a script, a binding) takes it along.
    wm.tree(wid);
    const_cast<HE::UIElement*>(wm.tree(wid)->find(sl))->setProp("Value", HE::UIPropValue::ofFloat(3.0f));
    CHECK(lo() == doctest::Approx(3.0f));
}

TEST_CASE("Navigation: the focused element gets a ring drawn around it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const std::array<int, 4> b = cornerButtons(t);
    (void)b;
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<UIRenderObject> before;
    wm.extract(400.0f, 400.0f, before);
    REQUIRE(wm.navigate(WidgetManager::NavDir::Down, 400.0f, 400.0f));
    std::vector<UIRenderObject> after;
    wm.extract(400.0f, 400.0f, after);
    // One object more than before: the ring is a single outlined rectangle that
    // follows the element's corners, not four hairlines that can only be square.
    CHECK(after.size() == before.size() + 1);

    // Clearing the focus takes them away again.
    CHECK(wm.setFocus(1, 0));
    std::vector<UIRenderObject> cleared;
    wm.extract(400.0f, 400.0f, cleared);
    CHECK(cleared.size() == before.size());
    CHECK(wm.focusedElement() == 0);
}

// ═══ ScrollBox ═══════════════════════════════════════════════════════════════
// A vertical box whose content may be taller than it is: it clips and shifts
// the stack up by the current offset. The offset is runtime state — a menu that
// reopens where it was last scrolled to would be a bug.

namespace
{
    // A 200x200 scroll box at the canvas origin with `n` children of `h` each.
    int scrollBoxWith(HE::UIWidgetTree& t, int n, float h)
    {
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        const int box = t.add(HE::UIWidgetType::ScrollBox);
        HE::UIElement& b = *t.find(box);
        HE::uiSetAnchorPreset(b, 0);
        b.pivotX = b.pivotY = 0.0f;
        b.posX = b.posY = 0.0f; b.sizeX = 200.0f; b.sizeY = 200.0f;
        b.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
        b.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f));
        b.setProp("Bar Width", HE::UIPropValue::ofFloat(0.0f)); // measured separately
        for (int i = 0; i < n; ++i)
        {
            const int c = t.add(HE::UIWidgetType::Panel);
            HE::UIElement& e = *t.find(c);
            e.parentId = box;
            e.sizeY = h;
        }
        return box;
    }
}

TEST_CASE("ScrollBox: the offset moves the stack and is clamped to the content")
{
    HE::UIWidgetTree t;
    const int box = scrollBoxWith(t, 5, 100.0f);   // 500 of content in 200
    const std::vector<int> kids = t.childrenOf(box);
    HE::uiUpdateScrollExtents(t);

    auto* sb = dynamic_cast<HE::UIScrollBox*>(t.find(box));
    REQUIRE(sb != nullptr);
    CHECK(sb->contentExtent == doctest::Approx(500.0f));
    CHECK(sb->maxScroll() == doctest::Approx(300.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[0])).y == doctest::Approx(0.0f));

    // Scrolling shifts every child up by the same amount.
    CHECK(HE::uiScrollBy(t, box, 150.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[0])).y == doctest::Approx(-150.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[2])).y == doctest::Approx(50.0f));

    // It stops at the end, and says so by returning false — that is how the
    // caller knows the wheel was not consumed.
    CHECK(HE::uiScrollBy(t, box, 1000.0f));
    CHECK(sb->scrollOffset == doctest::Approx(300.0f));
    CHECK_FALSE(HE::uiScrollBy(t, box, 10.0f));
    CHECK_FALSE(HE::uiScrollBy(t, box, 0.0f));
    // …and at the top the same.
    CHECK(HE::uiScrollBy(t, box, -1000.0f));
    CHECK(sb->scrollOffset == doctest::Approx(0.0f));
    CHECK_FALSE(HE::uiScrollBy(t, box, -5.0f));

    // Content that fits scrolls not at all.
    for (size_t i = 1; i < kids.size(); ++i) t.find(kids[i])->visible = false;
    HE::uiUpdateScrollExtents(t);
    CHECK(sb->maxScroll() == doctest::Approx(0.0f));
    CHECK_FALSE(HE::uiScrollBy(t, box, 50.0f));

    // A box that shrank below its offset is pulled back, not left past its end.
    for (size_t i = 1; i < kids.size(); ++i) t.find(kids[i])->visible = true;
    HE::uiUpdateScrollExtents(t);
    REQUIRE(HE::uiScrollBy(t, box, 300.0f));
    t.find(kids[4])->visible = false;
    t.find(kids[3])->visible = false;
    HE::uiUpdateScrollExtents(t);
    CHECK(sb->scrollOffset == doctest::Approx(100.0f));   // the new maximum

    // Not a scroll box → nothing to scroll, and no crash on an unknown id.
    CHECK_FALSE(HE::uiScrollBy(t, kids[0], 10.0f));
    CHECK_FALSE(HE::uiScrollBy(t, 9999, 10.0f));
}

TEST_CASE("ScrollBox: it clips by default and draws a bar only when it can scroll")
{
    HE::UIWidgetTree t;
    const int box = scrollBoxWith(t, 4, 100.0f);
    auto* sb = dynamic_cast<HE::UIScrollBox*>(t.find(box));
    REQUIRE(sb != nullptr);
    CHECK(sb->clipChildren);              // the whole point of the type
    CHECK(sb->laysOutChildren());
    CHECK(sb->stacksVertically());

    sb->barWidth = 8.0f;
    std::vector<UIRenderObject> out;
    HE::uiUpdateScrollExtents(t);
    sb->render({ 0.0f, 0.0f, 200.0f, 200.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE(out.size() == 1);             // the thumb
    const float topY = out[0].position.y;
    CHECK(out[0].position.x == doctest::Approx(192.0f));   // right edge, inset by the bar
    CHECK(out[0].size.x == doctest::Approx(8.0f));

    // Scrolled to the end the thumb sits at the bottom of the track.
    REQUIRE(HE::uiScrollBy(t, box, 1000.0f));
    out.clear();
    sb->render({ 0.0f, 0.0f, 200.0f, 200.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].position.y > topY);
    CHECK(out[0].position.y + out[0].size.y == doctest::Approx(200.0f));

    // Nothing to scroll → no bar at all, rather than a bar that does nothing.
    for (int id : t.childrenOf(box)) t.find(id)->visible = false;
    HE::uiUpdateScrollExtents(t);
    out.clear();
    sb->render({ 0.0f, 0.0f, 200.0f, 200.0f }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.empty());
}

TEST_CASE("ScrollBox: the offset is runtime state, the look is authored")
{
    HE::UIWidgetTree t;
    const int box = scrollBoxWith(t, 4, 100.0f);
    auto* sb = dynamic_cast<HE::UIScrollBox*>(t.find(box));
    REQUIRE(sb != nullptr);
    sb->barWidth = 9.0f;
    sb->barColor = glm::vec4(0.1f, 0.2f, 0.3f, 0.4f);
    HE::uiUpdateScrollExtents(t);
    REQUIRE(HE::uiScrollBy(t, box, 100.0f));

    const std::string json = HE::uiWidgetTreeToJson(t);
    CHECK(json.find("scrollOffset") == std::string::npos);
    CHECK(json.find("contentExtent") == std::string::npos);

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(json, r));
    auto* rb = dynamic_cast<HE::UIScrollBox*>(r.find(box));
    REQUIRE(rb != nullptr);
    CHECK(rb->barWidth == doctest::Approx(9.0f));
    CHECK(rb->barColor.b == doctest::Approx(0.3f));
    CHECK(rb->scrollOffset == doctest::Approx(0.0f));   // reopened at the top
}

TEST_CASE("WidgetManager: the wheel scrolls the box under the cursor")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::ScrollBox);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
      e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f)); }
    for (int i = 0; i < 4; ++i)
    {
        const int b = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(b);
        e.parentId = box;
        e.setProp("Text", HE::UIPropValue::ofString(""));
        e.sizeY = 100.0f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    // The second button covers y 100..200 before scrolling…
    CHECK(wm.processPointer(400.0f, 400.0f, 50.0f, 150.0f, true, true));
    // At the top, a notch AWAY from the user (positive, "scroll up") has
    // nowhere to go and is left for whoever else wants the wheel.
    CHECK_FALSE(wm.processWheel(400.0f, 400.0f, 50.0f, 150.0f, 1.0f));
    // Towards the user scrolls down: the content moves up by 48 units.
    CHECK(wm.processWheel(400.0f, 400.0f, 50.0f, 150.0f, -1.0f));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    // Everything the box emitted is clipped to it — including the parts that
    // are now scrolled out of view.
    for (const UIRenderObject& o : out)
        if (o.clipRect.z > 0.0f)
        {
            CHECK(o.clipRect.w == doctest::Approx(200.0f));
            CHECK(o.position.y >= -200.0f);
        }

    // The wheel outside the box is not consumed — it belongs to the camera.
    CHECK_FALSE(wm.processWheel(400.0f, 400.0f, 350.0f, 350.0f, -1.0f));
    // Scrolled to the end, the wheel stops being consumed too.
    for (int i = 0; i < 20; ++i) wm.processWheel(400.0f, 400.0f, 50.0f, 150.0f, -1.0f);
    CHECK_FALSE(wm.processWheel(400.0f, 400.0f, 50.0f, 150.0f, -1.0f));
}

// ── B9: the number field ─────────────────────────────────────────────────────

TEST_CASE("TextInput: the steppers step, clamp, and stay out of the text's way")
{
    HE::UITextInput ti;
    ti.sizeX = 120.0f; ti.sizeY = 24.0f;
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 120.0f, 24.0f };
    HE::UIWidgetRect up{}, down{};

    // Off by default, and off means there is nothing there to click.
    CHECK_FALSE(ti.stepperRects(px, up, down));
    CHECK_FALSE(ti.applyStep(1));

    ti.steppers = true;
    REQUIRE(ti.stepperRects(px, up, down));
    // Stacked, at the right edge, inside the field.
    CHECK(up.y < down.y);
    CHECK(up.x == doctest::Approx(down.x));
    CHECK(up.x + up.w <= 120.0f);
    CHECK(up.x > 60.0f);

    // An empty field steps from zero rather than refusing to move.
    CHECK(ti.applyStep(1));
    CHECK(ti.text == "1");
    CHECK(ti.caret == ti.text.size());
    ti.step = 0.25f;
    CHECK(ti.applyStep(1));
    CHECK(ti.text == "1.25");      // no trailing zeros, and no locale comma
    CHECK(ti.applyStep(-1));
    CHECK(ti.text == "1");         // …and no decimal tail on a whole number

    // A range clamps, and a step that would not move it reports nothing.
    ti.step = 10.0f; ti.minValue = 0.0f; ti.maxValue = 5.0f;
    CHECK(ti.applyStep(1));
    CHECK(ti.text == "5");
    CHECK_FALSE(ti.applyStep(1));

    // Text that is not a number steps from zero too, rather than being kept.
    ti.text = "abc"; ti.step = 1.0f; ti.minValue = ti.maxValue = 0.0f;
    CHECK(ti.applyStep(1));
    CHECK(ti.text == "1");

    // A number field has one line, so a multiline one has no arrows.
    ti.multiline = true;
    CHECK_FALSE(ti.stepperRects(px, up, down));
    CHECK_FALSE(ti.applyStep(1));
    ti.multiline = false;

    // Written only when it is on, like every other switch on this type.
    nlohmann::json j;
    HE::UITextInput plain;
    plain.writeJson(j);
    CHECK_FALSE(j.contains("steppers"));
    j = nlohmann::json{};
    ti.step = 0.5f; ti.minValue = -2.0f; ti.maxValue = 2.0f;
    ti.writeJson(j);
    HE::UITextInput back;
    back.readJson(j);
    CHECK(back.steppers);
    CHECK(back.step == doctest::Approx(0.5f));
    CHECK(back.minValue == doctest::Approx(-2.0f));
    CHECK(back.maxValue == doctest::Approx(2.0f));
}

// ── B9: the cross that empties a field ───────────────────────────────────────

TEST_CASE("TextInput: the clear cross appears only when there is something to clear")
{
    HE::UITextInput ti;
    ti.sizeX = 200.0f; ti.sizeY = 28.0f;
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 200.0f, 28.0f };
    HE::UIWidgetRect cr{};

    // Off by default, and off means nothing to click even with text in it.
    ti.text = "hello";
    CHECK_FALSE(ti.clearButtonRect(px, cr));

    ti.clearButton = true;
    REQUIRE(ti.clearButtonRect(px, cr));
    CHECK(cr.x + cr.w <= 200.0f);
    CHECK(cr.x > 100.0f);              // at the right edge, out of the way
    CHECK(cr.y >= 0.0f);
    CHECK(cr.y + cr.h <= 28.0f);

    // The three states in which there is none, each for its own reason: an
    // empty field has nothing to clear, a read-only one cannot be emptied by
    // anybody, and a multiline field is a little document.
    ti.text.clear();
    CHECK_FALSE(ti.clearButtonRect(px, cr));
    ti.text = "hello";
    ti.editable = false;
    CHECK_FALSE(ti.clearButtonRect(px, cr));
    ti.editable = true;
    ti.multiline = true;
    CHECK_FALSE(ti.clearButtonRect(px, cr));
    ti.multiline = false;

    // With arrows as well, the cross sits to their LEFT rather than on them.
    ti.steppers = true;
    HE::UIWidgetRect up{}, down{};
    REQUIRE(ti.stepperRects(px, up, down));
    REQUIRE(ti.clearButtonRect(px, cr));
    CHECK(cr.x + cr.w <= up.x);
    ti.steppers = false;

    // Clearing is ONE undo step, and it gives the whole sentence back rather
    // than its last letter.
    ti.caret = ti.selAnchor = 3;
    CHECK(ti.applyClear());
    CHECK(ti.text.empty());
    CHECK(ti.caret == 0);
    CHECK_FALSE(ti.applyClear());      // nothing left to clear
    CHECK(ti.undoEdit());
    CHECK(ti.text == "hello");

    // The text ends where the cross begins: a word running underneath it is the
    // first thing a field with one gets wrong.
    HE::UIElementRenderState st;
    std::vector<UIRenderObject> without, with;
    ti.clearButton = false;
    ti.render(px, st, {}, 1.0f, without);
    ti.clearButton = true;
    ti.render(px, st, {}, 1.0f, with);
    CHECK(with.size() > without.size());     // the cross is drawn
    // Every glyph in the version with a cross stops short of it.
    REQUIRE(ti.clearButtonRect(px, cr));
    for (const UIRenderObject& o : with)
        if (o.type == 2) CHECK(o.position.x + o.size.x <= cr.x + 0.001f);

    // Written only when it is on, like every other switch on this type.
    nlohmann::json j;
    HE::UITextInput plain;
    plain.writeJson(j);
    CHECK_FALSE(j.contains("clearButton"));
    j = nlohmann::json{};
    ti.writeJson(j);
    HE::UITextInput back;
    back.readJson(j);
    CHECK(back.clearButton);
}

TEST_CASE("A click on the clear cross empties the field and does not move the caret")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    const int field = tree.add(HE::UIWidgetType::TextInput);
    {
        auto* ti = dynamic_cast<HE::UITextInput*>(tree.find(field));
        REQUIRE(ti);
        ti->posX = 40.0f; ti->posY = 40.0f; ti->sizeX = 200.0f; ti->sizeY = 28.0f;
        ti->text = "search term";
        ti->clearButton = true;
    }
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Asked of the tree rather than assumed: the field's rect is what the
    // anchors made of the numbers above, and a click aimed at a guess would
    // pass for the wrong reason.
    HE::UIWidgetRect pxr{};
    HE::UIWidgetRect cr{};
    {
        const auto* ti = dynamic_cast<const HE::UITextInput*>(
            wm.tree(id)->find(field));
        REQUIRE(ti);
        pxr = HE::uiElementRect(*wm.tree(id), *ti, nullptr);
        REQUIRE(ti->clearButtonRect(pxr, cr));
    }
    // A press somewhere in the TEXT puts the caret there, as it always did.
    wm.processPointer(400.0f, 300.0f, 60.0f, 54.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 60.0f, 54.0f, false, true);
    {
        const auto* ti = dynamic_cast<const HE::UITextInput*>(
            wm.tree(id)->find(field));
        CHECK(ti->text == "search term");
    }
    // …and a press on the cross empties it instead.
    wm.processPointer(400.0f, 300.0f, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f, true, true);
    wm.processPointer(400.0f, 300.0f, cr.x + cr.w * 0.5f, cr.y + cr.h * 0.5f, false, true);
    {
        const auto* ti = dynamic_cast<const HE::UITextInput*>(
            wm.tree(id)->find(field));
        REQUIRE(ti);
        CHECK(ti->text.empty());
        // The caret went with the text. Left where it was it would point past
        // the end of a field that no longer has one.
        CHECK(ti->caret == 0);
        CHECK(ti->selAnchor == 0);
        // …and there is no cross any more, because there is nothing to clear.
        HE::UIWidgetRect gone{};
        CHECK_FALSE(ti->clearButtonRect(pxr, gone));
    }

    // The promise the shipped component's help text makes: Ctrl+Z brings the
    // words back. Checked through the manager and not only through applyClear,
    // because undo walks the FOCUSED field's history — a press that cleared the
    // field but left the focus somewhere else would take the sentence away with
    // no way back to it.
    CHECK(wm.undoFocusedText());
    {
        const auto* ti = dynamic_cast<const HE::UITextInput*>(
            wm.tree(id)->find(field));
        REQUIRE(ti);
        CHECK(ti->text == "search term");
    }
}

// ── B9: a bar with no end to report ──────────────────────────────────────────

TEST_CASE("ProgressBar: indeterminate slides instead of filling")
{
    HE::UIProgressBar pb;
    pb.sizeX = 200.0f; pb.sizeY = 20.0f;
    pb.value = 0.25f;
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 200.0f, 20.0f };

    // Determinate: the track, then a fill that IS the fraction.
    HE::UIElementRenderState st;
    std::vector<UIRenderObject> det;
    pb.render(px, st, {}, 1.0f, det);
    REQUIRE(det.size() == 2);
    CHECK(det[1].size.x == doctest::Approx(50.0f));
    CHECK(det[1].position.x == doctest::Approx(0.0f));

    // Indeterminate: a segment a third of the track wide, and where it is
    // depends on the clock and on nothing else.
    pb.indeterminate = true;
    std::vector<UIRenderObject> early, later;
    st.time = 0.5f;
    pb.render(px, st, {}, 1.0f, early);
    st.time = 0.9f;
    pb.render(px, st, {}, 1.0f, later);
    REQUIRE(early.size() == 2);
    REQUIRE(later.size() == 2);
    CHECK(early[1].size.x == doctest::Approx(200.0f * 0.33f));
    CHECK(later[1].position.x > early[1].position.x);
    // Never outside its own track, at any moment of the cycle: an element's own
    // quads are not covered by clipChildren.
    for (float t = 0.0f; t < 3.0f; t += 0.05f)
    {
        std::vector<UIRenderObject> o;
        st.time = t;
        pb.render(px, st, {}, 1.0f, o);
        for (const UIRenderObject& q : o)
        {
            CHECK(q.position.x >= -0.001f);
            CHECK(q.position.x + q.size.x <= 200.001f);
        }
    }

    // The value it was showing before is still there when it comes back: a
    // graph writing progress into a bar nobody has switched over yet must not
    // lose the writes.
    CHECK(pb.value == doctest::Approx(0.25f));
    // And it only reaches the file when it is on, so every bar authored before
    // this saves byte for byte what it saved yesterday.
    nlohmann::json j;
    HE::UIProgressBar plain;
    plain.writeJson(j);
    CHECK_FALSE(j.contains("indeterminate"));
    j = nlohmann::json{};
    pb.writeJson(j);
    CHECK(j.value("indeterminate", false));
    HE::UIProgressBar back;
    back.readJson(j);
    CHECK(back.indeterminate);
}

TEST_CASE("CheckBox: the switch is the same value with a second picture")
{
    HE::UICheckBox cb;
    cb.sizeX = 200.0f; cb.sizeY = 28.0f; cb.label.clear();
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 200.0f, 28.0f };
    const HE::UIElementRenderState st;

    // A box is a square; a switch is a track and a knob, and the track is
    // wider than the box would have been.
    std::vector<UIRenderObject> box;
    cb.render(px, st, {}, 1.0f, box);
    REQUIRE(box.size() == 1);            // unchecked box: no tick
    const float boxW = box[0].size.x;

    cb.switchStyle = true;
    std::vector<UIRenderObject> off;
    cb.render(px, st, {}, 1.0f, off);
    REQUIRE(off.size() == 2);            // track + knob, in both states
    CHECK(off[0].size.x == doctest::Approx(boxW * 1.8f));
    CHECK(off[0].cornerRadius.x == doctest::Approx(off[0].size.y * 0.5f));

    cb.checked = true;
    std::vector<UIRenderObject> on;
    cb.render(px, st, {}, 1.0f, on);
    REQUIRE(on.size() == 2);
    // The knob is at the far end and the track has taken the check colour: the
    // TRACK carries the state, which reads from across the room.
    CHECK(on[1].position.x > off[1].position.x);
    CHECK(on[0].color.g == doctest::Approx(cb.checkColor.g));
    // The knob is the one part that does not change colour.
    CHECK(on[1].color.r == doctest::Approx(off[1].color.r));

    // Same rule as the spinner's: only written when it is on.
    nlohmann::json j;
    HE::UICheckBox plain;
    plain.writeJson(j);
    CHECK_FALSE(j.contains("switch"));
    j = nlohmann::json{};
    cb.writeJson(j);
    HE::UICheckBox back;
    back.readJson(j);
    CHECK(back.switchStyle);
}

// ── B9: the glide, and the bar as a handle ───────────────────────────────────
// Four buttons of 100 in a box of 200: the content is 400 units tall, so it can
// be scrolled by 200. The same shape as the wheel test above, and the two things
// the wheel test does not ask about.

namespace {

// The box the two cases below share: 200×200 at the origin, no padding, four
// 100-tall buttons in it.
int makeScrollFixture(ContentManager& cm, WidgetManager& wm, int& boxOut)
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::ScrollBox);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
      e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
      e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f)); }
    for (int i = 0; i < 4; ++i)
    {
        const int b = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(b);
        e.parentId = box;
        e.setProp("Text", HE::UIPropValue::ofString(""));
        e.sizeY = 100.0f;
    }
    registerWidget(cm, t);
    boxOut = box;
    return createShown(wm, cm, "mem://w.hasset");
}

float scrollOf(WidgetManager& wm, int widget, int box)
{
    auto* live = const_cast<HE::UIWidgetTree*>(wm.tree(widget));
    if (!live) return -1.0f;
    HE::UIElement* e = live->find(box);
    const float* off = e ? e->scrollOffsetPtr() : nullptr;
    return off ? *off : -1.0f;
}

} // namespace

TEST_CASE("WidgetManager: a notch keeps moving after the wheel has stopped")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    WidgetManager wm;
    int box = 0;
    const int wid = makeScrollFixture(cm, wm, box);
    REQUIRE(wid != 0);

    // The notch moves it NOW — a wheel that only started a glide would feel
    // like lag, and this is the number the wheel test above pins.
    CHECK(wm.processWheel(400.0f, 400.0f, 50.0f, 150.0f, -1.0f));
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(48.0f));
    // …and it is still moving with nobody touching the machine, which is what
    // an event-driven application has to be told so it does not fall asleep in
    // the middle of the throw.
    CHECK(wm.isAnimating());

    wm.tick(1.0f / 60.0f);
    const float afterOne = scrollOf(wm, wid, box);
    CHECK(afterOne > 48.0f);

    // A second of frames is far longer than the damping takes: it settles, the
    // entry is swept, and nothing asks for another frame.
    for (int i = 0; i < 60; ++i) wm.tick(1.0f / 60.0f);
    const float settled = scrollOf(wm, wid, box);
    CHECK(settled > afterOne);
    CHECK(settled < 100.0f);          // a glide, not a jump to the end
    CHECK_FALSE(wm.isAnimating());
    wm.tick(1.0f / 60.0f);
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(settled));
}

TEST_CASE("WidgetManager: the scrollbar thumb is a handle, not a picture")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    WidgetManager wm;
    int box = 0;
    const int wid = makeScrollFixture(cm, wm, box);
    REQUIRE(wid != 0);

    // One frame first. How tall the content is is a MEASUREMENT the layout
    // takes, so a box that has never been drawn does not know it has anything
    // to scroll — and a bar nobody has drawn yet is nothing to grab either.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // The bar sits in the last 6 units of the box's width, and the thumb is
    // half the track (200 of 400 units of content are in view), so it covers
    // y 0..100 while the box is at the top.
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 200.0f, 200.0f };
    HE::UIWidgetRect th{};
    const auto* live = wm.tree(wid);
    REQUIRE(live != nullptr);
    REQUIRE(HE::uiScrollThumbRect(*live->find(box), px, th));
    CHECK(th.x == doctest::Approx(194.0f));
    CHECK(th.w == doctest::Approx(6.0f));
    CHECK(th.y == doctest::Approx(0.0f));
    CHECK(th.h == doctest::Approx(100.0f));

    // Take hold of it 50 pixels below its top, then pull down by 50. The thumb
    // top follows the pointer minus that grab, and the offset that puts it at
    // 50 in a 100-pixel travel is half of the 200 units it can scroll.
    wm.processPointer(400.0f, 400.0f, 197.0f, 50.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 197.0f, 100.0f, true, true);
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(100.0f));

    // Past the end of the track is the end of the track, not past it.
    wm.processPointer(400.0f, 400.0f, 197.0f, 900.0f, true, true);
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(200.0f));

    // Letting go leaves it exactly where the hand put it: a bar that threw the
    // list on afterwards would undo the aim the drag just took.
    wm.processPointer(400.0f, 400.0f, 197.0f, 900.0f, false, true);
    CHECK_FALSE(wm.isAnimating());
    for (int i = 0; i < 10; ++i) wm.tick(1.0f / 60.0f);
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(200.0f));

    // And the pointer moving on with the button up does not still scroll it.
    wm.processPointer(400.0f, 400.0f, 197.0f, 20.0f, false, true);
    CHECK(scrollOf(wm, wid, box) == doctest::Approx(200.0f));
}

// ═══ Opacity + enabled ═══════════════════════════════════════════════════════
// Fading a menu meant animating every colour in it, and a button could only be
// "disabled" by a script remembering not to react. Both are inherited now: one
// value on the root panel decides for the whole subtree.

TEST_CASE("uiElementEffectiveOpacity: the chain multiplies, and clamps")
{
    HE::UIWidgetTree t;
    const int root  = t.add(HE::UIWidgetType::Panel);
    const int mid   = t.add(HE::UIWidgetType::Panel);
    const int leaf  = t.add(HE::UIWidgetType::Text);
    t.find(mid)->parentId  = root;
    t.find(leaf)->parentId = mid;

    CHECK(HE::uiElementEffectiveOpacity(t, *t.find(leaf)) == doctest::Approx(1.0f));
    t.find(root)->renderOpacity = 0.5f;
    t.find(mid)->renderOpacity  = 0.5f;
    CHECK(HE::uiElementEffectiveOpacity(t, *t.find(root)) == doctest::Approx(0.5f));
    CHECK(HE::uiElementEffectiveOpacity(t, *t.find(mid))  == doctest::Approx(0.25f));
    CHECK(HE::uiElementEffectiveOpacity(t, *t.find(leaf)) == doctest::Approx(0.25f));

    // Values outside 0..1 cannot brighten anything.
    t.find(root)->renderOpacity = 4.0f;
    t.find(mid)->renderOpacity  = -1.0f;
    CHECK(HE::uiElementEffectiveOpacity(t, *t.find(leaf)) == doctest::Approx(0.0f));
}

TEST_CASE("uiElementEffectiveEnabled: a disabled ancestor disables the subtree")
{
    HE::UIWidgetTree t;
    const int root = t.add(HE::UIWidgetType::Panel);
    const int leaf = t.add(HE::UIWidgetType::Button);
    t.find(leaf)->parentId = root;

    CHECK(HE::uiElementEffectiveEnabled(t, *t.find(leaf)));
    t.find(root)->enabled = false;
    CHECK_FALSE(HE::uiElementEffectiveEnabled(t, *t.find(root)));
    CHECK_FALSE(HE::uiElementEffectiveEnabled(t, *t.find(leaf)));
    t.find(root)->enabled = true;
    t.find(leaf)->enabled = false;
    CHECK(HE::uiElementEffectiveEnabled(t, *t.find(root)));   // …and only downward
    CHECK_FALSE(HE::uiElementEffectiveEnabled(t, *t.find(leaf)));
}

TEST_CASE("WidgetManager: opacity fades the quads, disabled dims and deadens them")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 200.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int root = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(root);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 200.0f;
      e.setProp("Color", HE::UIPropValue::ofColor({ 1.0f, 1.0f, 1.0f, 1.0f })); }
    const int btn = t.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *t.find(btn);
      e.parentId = root;
      e.setProp("Text", HE::UIPropValue::ofString(""));
      e.setProp("Normal Color", HE::UIPropValue::ofColor({ 1.0f, 1.0f, 1.0f, 1.0f }));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 100.0f; }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    std::vector<UIRenderObject> out;
    wm.extract(200.0f, 200.0f, out);
    REQUIRE(out.size() >= 2);
    for (const UIRenderObject& o : out)
    {
        CHECK(o.color.a == doctest::Approx(1.0f));
        CHECK(o.color.r == doctest::Approx(1.0f));
    }
    CHECK(wm.processPointer(200.0f, 200.0f, 50.0f, 50.0f, true, true));  // button answers

    // Half opacity on the ROOT reaches the button's own quads: the fade is
    // inherited, not a property of the panel that happens to be behind them.
    t.find(root)->renderOpacity = 0.5f;
    registerWidget(cm, t);
    WidgetManager faded;
    REQUIRE(createShown(faded, cm, "mem://w.hasset") != 0);
    out.clear();
    faded.extract(200.0f, 200.0f, out);
    REQUIRE(out.size() >= 2);
    for (const UIRenderObject& o : out)
    {
        CHECK(o.color.a == doctest::Approx(0.5f));
        CHECK(o.color.r == doctest::Approx(1.0f));   // faded, not darkened
    }
    // Opacity alone does not stop the clicks — only 0 does.
    CHECK(faded.processPointer(200.0f, 200.0f, 50.0f, 50.0f, true, true));

    t.find(root)->renderOpacity = 0.0f;
    registerWidget(cm, t);
    WidgetManager gone;
    REQUIRE(createShown(gone, cm, "mem://w.hasset") != 0);
    CHECK_FALSE(gone.processPointer(200.0f, 200.0f, 50.0f, 50.0f, true, true));

    // Disabled on the root: dimmed instead of faded, and inert all the way down.
    t.find(root)->renderOpacity = 1.0f;
    t.find(root)->enabled = false;
    registerWidget(cm, t);
    WidgetManager off;
    REQUIRE(createShown(off, cm, "mem://w.hasset") != 0);
    out.clear();
    off.extract(200.0f, 200.0f, out);
    REQUIRE(out.size() >= 2);
    for (const UIRenderObject& o : out)
    {
        CHECK(o.color.a == doctest::Approx(1.0f));                 // still opaque
        CHECK(o.color.r == doctest::Approx(HE::kUIDisabledDim));   // …but knocked back
    }
    CHECK_FALSE(off.processPointer(200.0f, 200.0f, 50.0f, 50.0f, true, true));
}

TEST_CASE("UIElement: opacity and enabled round-trip and are scriptable")
{
    HE::UIWidgetTree t;
    const int p = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& e = *t.find(p);
    CHECK(e.enabled);
    CHECK(e.renderOpacity == doctest::Approx(1.0f));
    // Defaults write nothing — an existing widget saves byte-identical.
    CHECK(HE::uiWidgetTreeToJson(t).find("renderOpacity") == std::string::npos);
    CHECK(HE::uiWidgetTreeToJson(t).find("enabled") == std::string::npos);

    e.renderOpacity = 0.25f;
    e.enabled = false;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.find(p)->renderOpacity == doctest::Approx(0.25f));
    CHECK_FALSE(r.find(p)->enabled);

    // By name, and clamped where a script hands over nonsense.
    e.setPropAny("Render Opacity", HE::UIPropValue::ofFloat(2.0f));
    CHECK(e.renderOpacity == doctest::Approx(1.0f));
    e.setPropAny("Render Opacity", HE::UIPropValue::ofFloat(-3.0f));
    CHECK(e.renderOpacity == doctest::Approx(0.0f));
    e.setPropAny("Enabled", HE::UIPropValue::ofBool(true));
    CHECK(e.getPropAny("Enabled").b);
    CHECK(e.clone()->renderOpacity == doctest::Approx(0.0f));
}

// ═══ Rotation ════════════════════════════════════════════════════════════════
// A render transform: layout stays unrotated (a tilted element does not shove
// its neighbours around) and the finished rect is turned about the pivot. It is
// inherited, and a chain of rotations about different points is again ONE
// rotation about a point — which is why two numbers per quad are enough.

TEST_CASE("uiElementRotation: nothing rotating costs nothing")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int p = t.add(HE::UIWidgetType::Panel);
    const int c = t.add(HE::UIWidgetType::Panel);
    t.find(c)->parentId = p;

    HE::UIRotation r;
    CHECK_FALSE(HE::uiElementRotation(t, *t.find(c), r));
    CHECK_FALSE(HE::uiElementRotation(t, *t.find(p), r));
}

TEST_CASE("uiElementRotation: a quarter turn about the pivot, and back")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int e = t.add(HE::UIWidgetType::Panel);
    HE::UIElement& el = *t.find(e);
    HE::uiSetAnchorPreset(el, 0);
    el.pivotX = el.pivotY = 0.0f;          // top-left corner is the centre of the turn
    el.posX = 100.0f; el.posY = 100.0f; el.sizeX = 200.0f; el.sizeY = 100.0f;
    el.rotation = 90.0f;

    HE::UIRotation r;
    REQUIRE(HE::uiElementRotation(t, el, r));
    CHECK(r.degrees == doctest::Approx(90.0f));
    // Nothing above it rotates, so the pivot stays where it is.
    CHECK(r.srcX == doctest::Approx(100.0f));
    CHECK(r.srcY == doctest::Approx(100.0f));
    CHECK(r.dstX == doctest::Approx(r.srcX));
    CHECK(r.dstY == doctest::Approx(r.srcY));

    // A point 200 to the right of the pivot ends up 200 BELOW it (clockwise, y
    // down) — and unrotating that point gives the original back.
    float ux = 0.0f, uy = 0.0f;
    HE::uiUnrotatePoint(r, 100.0f, 300.0f, ux, uy);
    CHECK(ux == doctest::Approx(300.0f));
    CHECK(uy == doctest::Approx(100.0f));
}

TEST_CASE("uiElementRotation: it is inherited, and the angles add up")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int outer = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(outer);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
      e.rotation = 30.0f; }
    const int inner = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(inner);
      e.parentId = outer;
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 50.0f; e.posY = 0.0f; e.sizeX = 50.0f; e.sizeY = 50.0f;
      e.rotation = 60.0f; }

    HE::UIRotation r;
    REQUIRE(HE::uiElementRotation(t, *t.find(inner), r));
    CHECK(r.degrees == doctest::Approx(90.0f));          // 30 + 60
    // Its own pivot is at (50, 0) unrotated; the parent's 30° about the origin
    // carries it to (50cos30, 50sin30).
    CHECK(r.srcX == doctest::Approx(50.0f));
    CHECK(r.srcY == doctest::Approx(0.0f));
    CHECK(r.dstX == doctest::Approx(50.0f * std::cos(30.0f * 3.14159265f / 180.0f)));
    CHECK(r.dstY == doctest::Approx(50.0f * std::sin(30.0f * 3.14159265f / 180.0f)));

    // A child that does not rotate itself still inherits the parent's turn.
    const int plain = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(plain);
      e.parentId = outer; e.rotation = 0.0f; }
    HE::UIRotation r2;
    REQUIRE(HE::uiElementRotation(t, *t.find(plain), r2));
    CHECK(r2.degrees == doctest::Approx(30.0f));

    // Layout itself is untouched: the rect is the unrotated one.
    const HE::UIWidgetRect rect = HE::uiElementRect(t, *t.find(inner));
    CHECK(rect.x == doctest::Approx(50.0f));
    CHECK(rect.y == doctest::Approx(0.0f));
}

TEST_CASE("WidgetManager: rotation reaches the quads and the pointer follows it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(btn);
    e.setProp("Text", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(e, 0);
    e.pivotX = e.pivotY = 0.0f;
    e.posX = 100.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    registerWidget(cm, t);

    WidgetManager upright;
    REQUIRE(createShown(upright, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    upright.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    for (const UIRenderObject& o : out) CHECK(o.rotation == doctest::Approx(0.0f));
    // A wide, short button covering x 100..300, y 100..140. This point is
    // inside it upright…
    CHECK(upright.processPointer(400.0f, 400.0f, 280.0f, 120.0f, true, true));
    // …and this one is not.
    CHECK_FALSE(upright.processPointer(400.0f, 400.0f, 80.0f, 280.0f, true, true));

    // Turned a quarter about its top-left corner, both statements swap.
    e.rotation = 90.0f;
    registerWidget(cm, t);
    WidgetManager turned;
    REQUIRE(createShown(turned, cm, "mem://w.hasset") != 0);
    out.clear();
    turned.extract(400.0f, 400.0f, out);
    REQUIRE_FALSE(out.empty());
    bool anyRotated = false;
    for (const UIRenderObject& o : out)
        if (o.rotation != 0.0f)
        {
            anyRotated = true;
            CHECK(o.rotation == doctest::Approx(90.0f * 3.14159265f / 180.0f));
            CHECK(o.rotationPivot.x == doctest::Approx(100.0f));
            CHECK(o.rotationPivot.y == doctest::Approx(100.0f));
        }
    CHECK(anyRotated);
    // Turned about its top-left corner it now covers x 60..100, y 100..300 —
    // so the two statements above swap over.
    CHECK_FALSE(turned.processPointer(400.0f, 400.0f, 280.0f, 120.0f, true, true));
    CHECK(turned.processPointer(400.0f, 400.0f, 80.0f, 280.0f, true, true));
}

TEST_CASE("UIElement: rotation round-trips and is scriptable")
{
    HE::UIWidgetTree t;
    const int p = t.add(HE::UIWidgetType::Panel);
    CHECK(HE::uiWidgetTreeToJson(t).find("rotation") == std::string::npos);

    t.find(p)->rotation = 45.0f;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.find(p)->rotation == doctest::Approx(45.0f));

    HE::UIElement& e = *t.find(p);
    e.setPropAny("Rotation", HE::UIPropValue::ofFloat(-90.0f));
    CHECK(e.getPropAny("Rotation").f == doctest::Approx(-90.0f));
    CHECK(e.clone()->rotation == doctest::Approx(-90.0f));
}

// ═══ 9-slice ═════════════════════════════════════════════════════════════════
// One 64x64 texture has to be able to be a frame, a button and a panel at any
// size. Stretched as a single quad it smears; sliced, the corners keep their
// pixel size and only what is between them grows.

TEST_CASE("UIImage 9-slice: nine pieces, corners at their source size")
{
    HE::UIImage img;
    img.textureAssetId = HE::UUID{ 1, 2 };
    img.textureW = img.textureH = 64;
    img.sliceLeft = img.sliceTop = img.sliceRight = img.sliceBottom = 16.0f;

    std::vector<UIRenderObject> out;
    img.render({ 0.0f, 0.0f, 200.0f, 100.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE(out.size() == 9);

    // Top-left corner: 16x16 of destination, and the top-left quarter of the
    // picture in UVs — which, rows being stored bottom-up, is v 1 → 0.75.
    const UIRenderObject& tl = out[0];
    CHECK(tl.position.x == doctest::Approx(0.0f));
    CHECK(tl.size.x == doctest::Approx(16.0f));
    CHECK(tl.size.y == doctest::Approx(16.0f));
    CHECK(tl.uvMin.x == doctest::Approx(0.0f));
    CHECK(tl.uvMax.x == doctest::Approx(0.25f));
    CHECK(tl.uvMin.y == doctest::Approx(1.0f));
    CHECK(tl.uvMax.y == doctest::Approx(0.75f));

    // The top edge between the corners stretches on X only.
    const UIRenderObject& top = out[1];
    CHECK(top.position.x == doctest::Approx(16.0f));
    CHECK(top.size.x == doctest::Approx(168.0f));   // 200 - 16 - 16
    CHECK(top.size.y == doctest::Approx(16.0f));
    CHECK(top.uvMin.x == doctest::Approx(0.25f));
    CHECK(top.uvMax.x == doctest::Approx(0.75f));

    // Bottom-right corner sits at the far end, still 16x16.
    const UIRenderObject& br = out[8];
    CHECK(br.position.x == doctest::Approx(184.0f));
    CHECK(br.position.y == doctest::Approx(84.0f));
    CHECK(br.size.x == doctest::Approx(16.0f));
    CHECK(br.uvMax.x == doctest::Approx(1.0f));

    // Growing the element does not grow the corners — that is the whole point.
    out.clear();
    img.render({ 0.0f, 0.0f, 600.0f, 400.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE(out.size() == 9);
    CHECK(out[0].size.x == doctest::Approx(16.0f));
    CHECK(out[8].size.x == doctest::Approx(16.0f));
    CHECK(out[4].size.x == doctest::Approx(568.0f));   // the middle took the rest
}

TEST_CASE("UIImage 9-slice: the degenerate cases stay sane")
{
    HE::UIImage img;
    img.textureAssetId = HE::UUID{ 1, 2 };
    img.textureW = img.textureH = 64;
    std::vector<UIRenderObject> out;

    // No margins → one stretched quad, exactly as before slicing existed.
    img.render({ 0.0f, 0.0f, 200.0f, 100.0f }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.size() == 1);

    // Margins but no texture size known (not loaded yet) → still one quad.
    out.clear();
    img.sliceLeft = img.sliceRight = 16.0f;
    img.textureW = img.textureH = 0;
    img.render({ 0.0f, 0.0f, 200.0f, 100.0f }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.size() == 1);

    // Margins wider than the element: they shrink together instead of
    // overlapping into a flipped corner, and the middle collapses.
    out.clear();
    img.textureW = img.textureH = 64;
    img.sliceLeft = img.sliceRight = 80.0f;   // 160 across a 100-wide element
    img.render({ 0.0f, 0.0f, 100.0f, 40.0f }, {}, HE::UUID{}, 1.0f, out);
    REQUIRE_FALSE(out.empty());
    for (const UIRenderObject& o : out)
    {
        CHECK(o.size.x >= 0.0f);
        CHECK(o.size.y >= 0.0f);
        CHECK(o.position.x >= -0.001f);
        CHECK(o.position.x + o.size.x <= doctest::Approx(100.0f));
    }

    // A frame: the middle piece is left out.
    out.clear();
    img.sliceLeft = img.sliceTop = img.sliceRight = img.sliceBottom = 16.0f;
    img.sliceFillCentre = false;
    img.render({ 0.0f, 0.0f, 200.0f, 100.0f }, {}, HE::UUID{}, 1.0f, out);
    CHECK(out.size() == 8);
}

TEST_CASE("UIImage 9-slice: the margins round-trip, an unsliced image writes none")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::Image);
    CHECK(HE::uiWidgetTreeToJson(t).find("slice") == std::string::npos);

    auto* img = dynamic_cast<HE::UIImage*>(t.find(id));
    REQUIRE(img != nullptr);
    img->sliceLeft = 4.0f; img->sliceTop = 5.0f;
    img->sliceRight = 6.0f; img->sliceBottom = 7.0f;
    img->sliceFillCentre = false;

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    auto* back = dynamic_cast<HE::UIImage*>(r.find(id));
    REQUIRE(back != nullptr);
    CHECK(back->sliceLeft == doctest::Approx(4.0f));
    CHECK(back->sliceBottom == doctest::Approx(7.0f));
    CHECK_FALSE(back->sliceFillCentre);
    // The source size is transient: it is measured, not authored.
    CHECK(back->textureW == 0);
}

namespace
{
    // A two-element document: a Panel, and an Image under it. The extra keys
    // land on the Image; the colour is the Panel's.
    std::string panelAndImageDoc(const std::string& panelColor, const std::string& imageExtra)
    {
        return std::string(R"J({"canvasWidth":1280.0,"canvasHeight":720.0,"nextId":3,"elements":[)J")
            + R"J({"id":1,"parent":0,"type":"Panel","name":"P","pos":[0.0,0.0],"size":[40.0,30.0],)J"
            + R"J("pivot":[0.0,0.0],"anchor":0,"layer":0,"visible":true,"color":)J" + panelColor + "},"
            + R"J({"id":2,"parent":1,"type":"Image","name":"I","pos":[0.0,0.0],"size":[40.0,30.0],)J"
            + R"J("pivot":[0.0,0.0],"anchor":0,"layer":0,"visible":true)J" + imageExtra + "}]}";
    }
}

TEST_CASE("A colour that is not four numbers loads as the default instead of throwing")
{
    // The loader reports failure by its return value, so a type_error out of an
    // element's readJson would be an exception in the caller's lap instead.
    const HE::UIPanel defPanel;
    const HE::UIImage defImage;

    SUBCASE("a string among the colour channels")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc(R"(["a",0,0,1])", ""), t));
        auto* p = dynamic_cast<HE::UIPanel*>(t.find(1));
        REQUIRE(p != nullptr);
        CHECK(p->color == defPanel.color);
    }
    SUBCASE("a boolean and a null among the colour channels")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc("[1,true,0,1]", R"(,"tint":[1,0,null,1])"), t));
        CHECK(dynamic_cast<HE::UIPanel*>(t.find(1))->color == defPanel.color);
        CHECK(dynamic_cast<HE::UIImage*>(t.find(2))->tint == defImage.tint);
    }
    SUBCASE("four numbers still load")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc("[0.25,0.5,0.75,1]", ""), t));
        const glm::vec4 c = dynamic_cast<HE::UIPanel*>(t.find(1))->color;
        CHECK(c.x == doctest::Approx(0.25f));
        CHECK(c.z == doctest::Approx(0.75f));
    }
}

TEST_CASE("A slice that is not four numbers loads as no slice instead of throwing")
{
    const HE::UIImage defImage;

    SUBCASE("given as an object")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(
            panelAndImageDoc("[1,1,1,1]", R"(,"slice":{"a":1,"b":2,"c":3,"d":4})"), t));
        auto* img = dynamic_cast<HE::UIImage*>(t.find(2));
        REQUIRE(img != nullptr);
        CHECK(img->sliceLeft == doctest::Approx(defImage.sliceLeft));
        CHECK(img->sliceBottom == doctest::Approx(defImage.sliceBottom));
    }
    SUBCASE("given as a string")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc("[1,1,1,1]", R"(,"slice":"4,5,6,7")"), t));
        CHECK(dynamic_cast<HE::UIImage*>(t.find(2))->sliceTop == doctest::Approx(defImage.sliceTop));
    }
    SUBCASE("with a non-number entry")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc("[1,1,1,1]", R"(,"slice":[4,"x",6,7])"), t));
        auto* img = dynamic_cast<HE::UIImage*>(t.find(2));
        REQUIRE(img != nullptr);
        // All four stay: a half-read slice would be a margin nobody authored.
        CHECK(img->sliceLeft == doctest::Approx(defImage.sliceLeft));
        CHECK(img->sliceRight == doctest::Approx(defImage.sliceRight));
    }
    SUBCASE("four numbers still load")
    {
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(panelAndImageDoc("[1,1,1,1]", R"(,"slice":[4,5,6,7])"), t));
        auto* img = dynamic_cast<HE::UIImage*>(t.find(2));
        REQUIRE(img != nullptr);
        CHECK(img->sliceLeft == doctest::Approx(4.0f));
        CHECK(img->sliceBottom == doctest::Approx(7.0f));
    }
}

// ═══ Clipping ════════════════════════════════════════════════════════════════
// "Clip children" cuts a subtree off at the clipping element's own rect. It is
// what a list longer than its box, a text wider than its field and eventually a
// scroll box all rest on — and it has to hold for the POINTER too, or half a
// row is invisible but still clickable.

TEST_CASE("uiElementClipRect: only a clipping ancestor clips, and they intersect")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;

    auto addBox = [&](int parent, float x, float y, float w, float h, bool clip)
    {
        const int id = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *t.find(id);
        e.parentId = parent;
        HE::uiSetAnchorPreset(e, 0);
        e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
        e.clipChildren = clip;
        return id;
    };

    const int outer = addBox(0,     0.0f,   0.0f, 400.0f, 400.0f, true);
    const int inner = addBox(outer, 100.0f, 0.0f, 400.0f, 200.0f, true);
    const int leaf  = addBox(inner, 0.0f,   0.0f, 400.0f, 400.0f, false);
    const int loose = addBox(0,     0.0f,   0.0f, 100.0f, 100.0f, false);

    HE::UIWidgetRect c{};
    // Nothing above it clips → not clipped at all.
    CHECK_FALSE(HE::uiElementClipRect(t, *t.find(loose), c));
    // An element's OWN flag never clips itself.
    CHECK_FALSE(HE::uiElementClipRect(t, *t.find(outer), c));
    // One clipping ancestor: its rect.
    REQUIRE(HE::uiElementClipRect(t, *t.find(inner), c));
    CHECK(c.x == doctest::Approx(0.0f));
    CHECK(c.w == doctest::Approx(400.0f));
    // Two of them: the intersection, not the nearest one.
    REQUIRE(HE::uiElementClipRect(t, *t.find(leaf), c));
    CHECK(c.x == doctest::Approx(100.0f));         // inner starts at 100…
    CHECK(c.w == doctest::Approx(300.0f));         // …and outer ends at 400
    CHECK(c.y == doctest::Approx(0.0f));
    CHECK(c.h == doctest::Approx(200.0f));         // inner is the shorter one
}

TEST_CASE("uiElementClipRect: disjoint clippers hide the element entirely")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;
    auto addBox = [&](int parent, float x, float w, bool clip)
    {
        const int id = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *t.find(id);
        e.parentId = parent;
        HE::uiSetAnchorPreset(e, 0);
        e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = 0.0f; e.sizeX = w; e.sizeY = 100.0f;
        e.clipChildren = clip;
        return id;
    };
    const int a = addBox(0, 0.0f,   100.0f, true);
    const int b = addBox(a, 300.0f, 100.0f, true);   // starts past a's right edge
    const int c = addBox(b, 0.0f,   100.0f, false);

    HE::UIWidgetRect r{};
    REQUIRE(HE::uiElementClipRect(t, *t.find(c), r));
    CHECK(r.w <= 0.0f);     // nothing survives → the caller drops the element
}

TEST_CASE("WidgetManager: clipped quads carry the scissor, clipped pixels are dead")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;   // 1 unit = 1 pixel

    const int box = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 100.0f;
      e.clipChildren = true; }

    // A button twice as tall as the box it sits in: the lower half is cut off.
    const int btn = t.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *t.find(btn);
      e.parentId = box;
      e.setProp("Text", HE::UIPropValue::ofString(""));
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f; }

    // …and one entirely below it, which must not be drawn at all.
    const int gone = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(gone);
      e.parentId = box;
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 400.0f; e.sizeX = 50.0f; e.sizeY = 50.0f; }

    registerWidget(cm, t);
    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<UIRenderObject> out;
    wm.extract(1000.0f, 1000.0f, out);

    int clipped = 0, unclipped = 0;
    for (const UIRenderObject& o : out)
    {
        if (o.clipRect.z > 0.0f)
        {
            ++clipped;
            CHECK(o.clipRect.x == doctest::Approx(0.0f));
            CHECK(o.clipRect.y == doctest::Approx(0.0f));
            CHECK(o.clipRect.z == doctest::Approx(200.0f));
            CHECK(o.clipRect.w == doctest::Approx(100.0f));
        }
        else ++unclipped;
    }
    CHECK(clipped   >= 1);   // the button's quads inherited the box's rect
    CHECK(unclipped >= 1);   // the box itself is not clipped by anything

    // An element completely outside its clipper is not emitted at all: the
    // panel below the box would have been one more unclipped-looking quad.
    for (const UIRenderObject& o : out)
        CHECK(o.position.y < 400.0f);

    // The pointer obeys the same cut: inside the box the button answers, in the
    // half that is clipped away it does not.
    CHECK(wm.processPointer(1000.0f, 1000.0f, 100.0f,  50.0f, true, true));
    CHECK_FALSE(wm.processPointer(1000.0f, 1000.0f, 100.0f, 150.0f, true, true));
}

TEST_CASE("UIElement: clipChildren round-trips and is scriptable")
{
    HE::UIWidgetTree t;
    const int p = t.add(HE::UIWidgetType::Panel);
    CHECK_FALSE(t.find(p)->clipChildren);              // off by default
    CHECK(HE::uiWidgetTreeToJson(t).find("clipChildren") == std::string::npos);

    t.find(p)->clipChildren = true;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.find(p)->clipChildren);

    // Reachable by name, like every other base property (HorizonCode, scripts).
    HE::UIElement& e = *t.find(p);
    e.setPropAny("Clip Children", HE::UIPropValue::ofBool(false));
    CHECK_FALSE(e.clipChildren);
    CHECK_FALSE(e.getPropAny("Clip Children").b);
    e.setPropAny("Clip Children", HE::UIPropValue::ofBool(true));
    CHECK(e.getPropAny("Clip Children").b);
    // …and a clone carries it (the runtime holds a deep copy).
    CHECK(e.clone()->clipChildren);
}

TEST_CASE("uiApplyAutoSize: content does not resize an axis the anchor stretches")
{
    HE::UIWidgetTree t;
    const int p = panelTree(t);

    const int fixed = t.add(HE::UIWidgetType::Text);
    { HE::UIElement& e = *t.find(fixed);
      e.parentId = p;
      HE::uiSetAnchorPreset(e, 0);
      e.setProp("Text", HE::UIPropValue::ofString("a short label"));
      e.setProp("AutoSize", HE::UIPropValue::ofBool(true)); }

    const int spanning = t.add(HE::UIWidgetType::Text);
    { HE::UIElement& e = *t.find(spanning);
      e.parentId = p;
      HE::uiSetAnchorPreset(e, 3);                 // the parent's whole top side
      HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
      e.setProp("Text", HE::UIPropValue::ofString("a short label"));
      e.setProp("AutoSize", HE::UIPropValue::ofBool(true)); }

    HE::uiApplyAutoSize(t);

    // The point-anchored one fits its text, as it always did…
    const HE::UIWidgetRect a = HE::uiElementRect(t, *t.find(fixed));
    CHECK(a.w > 1.0f);
    CHECK(a.w < 400.0f);
    // …the anchored-to-a-side one keeps the side's width. Measured against its
    // parent rather than a fixed number, so the font never decides the case.
    const HE::UIWidgetRect b = HE::uiElementRect(t, *t.find(spanning));
    const HE::UIWidgetRect pr = HE::uiElementRect(t, *t.find(p));
    CHECK(b.w == doctest::Approx(pr.w));
    CHECK(b.h > 1.0f);          // the height is still the text's own
}

TEST_CASE("WidgetManager: a filled element is hit across the whole viewport")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 1920.0f; t.canvasHeight = 1080.0f;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::UIElement& e = *t.find(btn);
    e.setProp("Text", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
    HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
    HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    // The far corner of the viewport is inside it, which for the old
    // point-anchored 120×32 default it never was.
    CHECK(wm.processPointer(1920.0f, 1080.0f, 1900.0f, 1050.0f, true, true));
    CHECK(wm.processPointer(1920.0f, 1080.0f,   20.0f,   20.0f, true, true));
}

// ═══ ListView (docs/he-apps-plan.md B2) ══════════════════════════════════════
// The whole claim of this type is a NEGATIVE one — "ten thousand rows are not
// ten thousand elements" — so most of what follows counts things that must NOT
// happen: elements that are not created, rows that are not rebuilt, frames that
// are not redrawn.

TEST_CASE("ListView: the arithmetic it is all derived from")
{
    HE::UIListView lv;
    lv.sizeY = 200.0f; lv.padding = 0.0f; lv.spacing = 0.0f; lv.rowHeight = 20.0f;
    lv.itemCount = 100;

    CHECK(lv.rowStep() == doctest::Approx(20.0f));
    CHECK(lv.innerHeight() == doctest::Approx(200.0f));
    CHECK(lv.measuredExtent() == doctest::Approx(2000.0f));
    CHECK(lv.maxScroll() == doctest::Approx(1800.0f));

    // The gaps are BETWEEN: five rows have four of them, not five.
    lv.spacing = 4.0f;
    lv.itemCount = 5;
    CHECK(lv.measuredExtent() == doctest::Approx(5 * 20.0f + 4 * 4.0f));
    // …and everything fits, so it does not scroll at all.
    CHECK(lv.maxScroll() == doctest::Approx(0.0f));

    // rowAt: a gap is NOTHING, not the nearest row. Two pixels of background
    // must not pick a neighbour.
    lv.itemCount = 100; lv.spacing = 4.0f; lv.scrollOffset = 0.0f;
    CHECK(lv.rowAt(0.0f) == 0);
    CHECK(lv.rowAt(19.0f) == 0);
    CHECK(lv.rowAt(22.0f) == -1);     // in the 4-unit gap after row 0
    CHECK(lv.rowAt(24.0f) == 1);
    CHECK(lv.rowAt(-3.0f) == -1);
    // Scrolled, the same point is a different item — that is what scrolling is.
    lv.scrollOffset = 24.0f;
    CHECK(lv.rowAt(0.0f) == 1);

    // scrollToItem moves only when it has to, and to the near edge.
    lv.scrollOffset = 0.0f;
    CHECK_FALSE(lv.scrollToItem(2));            // already fully in view
    CHECK(lv.scrollOffset == doctest::Approx(0.0f));
    CHECK(lv.scrollToItem(20));
    // Its bottom lands on the view's bottom edge.
    CHECK(lv.scrollOffset == doctest::Approx(20 * 24.0f + 20.0f - 200.0f));
    CHECK(lv.scrollToItem(0));
    CHECK(lv.scrollOffset == doctest::Approx(0.0f));
    CHECK_FALSE(lv.scrollToItem(-1));
    CHECK_FALSE(lv.scrollToItem(100));
}

TEST_CASE("ListView: what the three selection modes mean")
{
    HE::UIListView lv;
    lv.itemCount = 10;

    lv.selectionMode = 0;                       // none
    CHECK_FALSE(lv.setSelected(3, true));
    CHECK(lv.firstSelected() == -1);

    lv.selectionMode = 1;                       // single: picking REPLACES
    CHECK(lv.setSelected(3, true));
    CHECK(lv.firstSelected() == 3);
    CHECK_FALSE(lv.setSelected(3, true));       // already picked: no change
    CHECK(lv.setSelected(5, true));
    CHECK(lv.selection.size() == 1);
    CHECK(lv.firstSelected() == 5);

    lv.selectionMode = 2;                       // multiple: picking ADDS
    CHECK(lv.setSelected(2, true));
    CHECK(lv.selection.size() == 2);
    CHECK(lv.firstSelected() == 2);             // ascending, so the lowest
    CHECK(lv.setSelected(5, false));
    CHECK(lv.selection.size() == 1);
    CHECK(lv.clearSelection());
    CHECK_FALSE(lv.clearSelection());

    // Out of range is not a selection of anything.
    CHECK_FALSE(lv.setSelected(-1, true));
    CHECK_FALSE(lv.setSelected(10, true));
}

TEST_CASE("ListView: the count, the offset and the selection are runtime state")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::ListView);
    auto* lv = dynamic_cast<HE::UIListView*>(t.find(id));
    REQUIRE(lv);
    lv->rowWidget = "mem://row.hasset";
    lv->rowHeight = 33.0f;
    lv->selectionMode = 2;
    // …and the things a run puts there.
    lv->itemCount = 5000;
    lv->scrollOffset = 400.0f;
    lv->setSelected(12, true);

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    auto* rl = dynamic_cast<HE::UIListView*>(r.find(id));
    REQUIRE(rl);
    CHECK(rl->rowWidget == "mem://row.hasset");
    CHECK(rl->rowHeight == doctest::Approx(33.0f));
    CHECK(rl->selectionMode == 2);
    // A list that reopened pre-scrolled to row 400 of data nobody has loaded yet
    // would be a picture of the last run.
    CHECK(rl->itemCount == 0);
    CHECK(rl->scrollOffset == doctest::Approx(0.0f));
    CHECK(rl->selection.empty());
}

namespace
{
    // A page with one ListView called "List", filling a 400×400 canvas, and a
    // one-label row asset at mem://row.hasset. Rows are 40 tall with no gap and
    // no padding, so exactly ten fit and the arithmetic in the tests is legible.
    void buildListPage(ContentManager& cm)
    {
        HE::UIWidgetTree row;
        row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
        row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int label = row.add(HE::UIWidgetType::Text);
        row.find(label)->name = "Label";
        row.find(label)->setProp("Text", HE::UIPropValue::ofString("x"));
        registerWidget(cm, row, nullptr, "mem://row.hasset");

        HE::UIWidgetTree page;
        page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
        page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int list = page.add(HE::UIWidgetType::ListView);
        {
            auto* lv = dynamic_cast<HE::UIListView*>(page.find(list));
            lv->name = "List";
            HE::uiSetAnchorPreset(*lv, 0); lv->pivotX = lv->pivotY = 0.0f;
            lv->posX = 0.0f; lv->posY = 0.0f; lv->sizeX = 400.0f; lv->sizeY = 400.0f;
            lv->rowWidget = "mem://row.hasset";
            lv->rowHeight = 40.0f; lv->spacing = 0.0f; lv->padding = 0.0f;
        }
        registerWidget(cm, page, nullptr, "mem://page.hasset");
    }
}

// The sentence the whole type exists for, as an assertion.
TEST_CASE("ListView: ten thousand items are not ten thousand elements")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildListPage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    const std::size_t bare = wm.tree(id)->elements.size();

    CHECK(wm.setListCount(id, "List", 10000));
    CHECK(wm.listCount(id, "List") == 10000);

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // Ten rows fit, plus the one spare for the sliver at the bottom edge. Each
    // brings its ref element and the row asset's own elements — a handful, and
    // nowhere near four figures.
    const std::size_t elems = wm.tree(id)->elements.size();
    CHECK(elems > bare);
    CHECK(elems - bare < 40);
    // …and it says so about itself: the count is what it was told, not what it
    // built.
    CHECK(wm.listCount(id, "List") == 10000);

    // The rows on screen are the ones at the top, and nothing beyond them.
    CHECK(wm.listRow(id, "List", 0) != 0);
    CHECK(wm.listRow(id, "List", 9) != 0);
    CHECK(wm.listRow(id, "List", 500) == 0);
    CHECK(wm.listRow(id, "List", 9999) == 0);
}

TEST_CASE("ListView: scrolling re-points the rows it already has")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildListPage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 10000));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // Every row instance that exists right now.
    std::set<int> before;
    for (int i = 0; i < 12; ++i)
        if (const int r = (int)wm.listRow(id, "List", i)) before.insert(r);
    REQUIRE(before.size() >= 10);
    const std::size_t elemsBefore = wm.tree(id)->elements.size();

    // Jump a long way down.
    CHECK(wm.scrollListToItem(id, "List", 400));
    out.clear();
    wm.extract(400.0f, 400.0f, out);

    std::set<int> after;
    for (int i = 380; i < 405; ++i)
        if (const int r = (int)wm.listRow(id, "List", i)) after.insert(r);
    CHECK(after.size() >= 10);
    // THE point: the same handful of live widgets, pointed at different items.
    // Rebuilding them would allocate new instances and new element ids, and a
    // list that does that at 60 Hz is a list that stutters while it scrolls.
    CHECK(after == before);
    CHECK(wm.tree(id)->elements.size() == elemsBefore);
    // The top of the list is no longer realized, which is what "virtualized"
    // means and what a plain vertical box could never do.
    CHECK(wm.listRow(id, "List", 0) == 0);
}

TEST_CASE("ListView: a list that is not moving does not redraw")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildListPage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 500));

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    wm.consumeVisualDirty();          // settle whatever the setup raised

    // A second frame with nothing happening: no row changed the item it stands
    // on, so nothing was bound again and there is nothing to draw. This is the
    // real proof that the sync is idempotent — a rebind raises the flag, so a
    // false here means it did not happen.
    out.clear();
    wm.extract(400.0f, 400.0f, out);
    CHECK_FALSE(wm.consumeVisualDirty());

    // Scrolling does move rows onto other items, and that IS a redraw.
    CHECK(wm.processWheel(400.0f, 400.0f, 200.0f, 200.0f, -3.0f));
    CHECK(wm.consumeVisualDirty());
}

TEST_CASE("ListView: the click picks the row under the pointer")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildListPage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 100));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    CHECK(wm.listSelected(id, "List") == -1);

    // Rows are 40 tall from the top: y=100 is inside row 2.
    CHECK(wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, true, true));
    CHECK(wm.listSelected(id, "List") == 2);
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, false, true);

    // Single mode replaces rather than adds.
    wm.processPointer(400.0f, 400.0f, 200.0f, 220.0f, true, true);
    CHECK(wm.listSelected(id, "List") == 5);
    wm.processPointer(400.0f, 400.0f, 200.0f, 220.0f, false, true);

    // Scrolled, the same pixel is a different item — the pick follows what is
    // DRAWN there, not what index the row happens to be counted at.
    REQUIRE(wm.scrollListToItem(id, "List", 50));
    wm.extract(400.0f, 400.0f, out);
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, true, true);
    CHECK(wm.listSelected(id, "List") > 5);
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, false, true);

    // …and by hand, which is what a script does.
    CHECK(wm.setListSelected(id, "List", 7, true));
    CHECK(wm.listSelected(id, "List") == 7);
    CHECK(wm.setListSelected(id, "List", -1, true));    // -1 clears
    CHECK(wm.listSelected(id, "List") == -1);
}

// The other half of the contract: the list holds no items, so it has to ASK.
TEST_CASE("ListView: the owner is asked to fill in each row it puts up")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The page's own graph: On Row Bind → write into a label on the page. It
    // proves the event arrives, addressed by the element the list was authored
    // as. Built by hand rather than by the helper, because the graph has to name
    // that element id and a marker label has to exist beside it.
    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    row.add(HE::UIWidgetType::Text);
    registerWidget(cm, row, nullptr, "mem://row.hasset");

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int list = page.add(HE::UIWidgetType::ListView);
    {
        auto* lv = dynamic_cast<HE::UIListView*>(page.find(list));
        lv->name = "List";
        HE::uiSetAnchorPreset(*lv, 0); lv->pivotX = lv->pivotY = 0.0f;
        lv->posX = 0.0f; lv->posY = 0.0f; lv->sizeX = 400.0f; lv->sizeY = 400.0f;
        lv->rowWidget = "mem://row.hasset";
        lv->rowHeight = 40.0f; lv->spacing = 0.0f; lv->padding = 0.0f;
    }
    // A label OFF the list, so its glyphs cannot be confused with a row's.
    const int mark = page.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *page.find(mark);
        e.setProp("Text", HE::UIPropValue::ofString(""));
        e.hitTestable = false;
    }

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnRowBind"; ev.elem = list;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "BOUND";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = mark;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, page, &g, "mem://page.hasset");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    CHECK(wm.tree(id)->find(mark)->getProp("Text").s.empty());

    REQUIRE(wm.setListCount(id, "List", 50));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    // The list asked, and the owner answered.
    CHECK(wm.tree(id)->find(mark)->getProp("Text").s == "BOUND");

    // And the row it asked about is reachable, which is how the answer is
    // written into the row in a real application.
    CHECK(wm.listRow(id, "List", 0) != 0);

    // Refresh asks again for everything on screen without moving anything: the
    // list never saw the data, so an edit to it is invisible until told.
    CHECK(wm.refreshList(id, "List"));
    CHECK(wm.consumeVisualDirty());
    CHECK(wm.listRow(id, "List", 0) != 0);
}

// OnRowBind runs the OWNER'S GRAPH, and the most ordinary thing for that graph
// to do is change the list: a filter that shrinks the count, or "the last row
// was bound, so load fifty more". Both land back in setListCount — which syncs —
// while the sync that fired the bind is still walking its rows. Removing a row
// destroys elements, so without a latch this is a use-after-free anybody could
// author by accident.
TEST_CASE("ListView: a bind that changes the list does not eat the rows it is walking")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    row.add(HE::UIWidgetType::Text);
    registerWidget(cm, row, nullptr, "mem://row.hasset");

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int list = page.add(HE::UIWidgetType::ListView);
    {
        auto* lv = dynamic_cast<HE::UIListView*>(page.find(list));
        lv->name = "List";
        HE::uiSetAnchorPreset(*lv, 0); lv->pivotX = lv->pivotY = 0.0f;
        lv->posX = 0.0f; lv->posY = 0.0f; lv->sizeX = 400.0f; lv->sizeY = 400.0f;
        lv->rowWidget = "mem://row.hasset";
        lv->rowHeight = 40.0f; lv->spacing = 0.0f; lv->padding = 0.0f;
    }

    // On Row Bind → Refresh List(self, "List"). A refresh asks every row to be
    // filled in again — from inside the very walk that is filling them in. It is
    // the graph a filter or a sort is written with, and without a latch it is
    // also the graph that never returns: each refresh binds, each bind refreshes.
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnRowBind"; ev.elem = list;
    ev.hasArg = true; ev.propType = PinType::Int;
    const int evId = g.addNode(std::move(ev));

    const HE::impl::ApiFn* fn = HE::impl::find("UI.Widget.refreshList");
    REQUIRE(fn != nullptr);
    HorizonCode::Node call; call.type = NodeType::EngineCall; call.s = fn->id;
    call.hasArg = fn->isExec;
    for (const auto& p : fn->params)  call.params.push_back({ p.name, p.type, p.isArray });
    for (const auto& r : fn->results) call.results.push_back({ r.name, r.type, r.isArray });
    const int callId = g.addNode(std::move(call));
    {
        // Inline pin values are keyed by PARAMETER index (0 = widget, wired
        // below), while a LINK names the absolute pin. The two numberings differ
        // by the exec pins, and mixing them up hands the call a string where it
        // wanted a number — silently, as a zero.
        HorizonCode::Node* n = g.findNode(callId);
        n->pinDefaults[1] = HorizonCode::Value::ofString("List");
    }
    HorizonCode::Node self; self.type = NodeType::GetSelf;
    const int selfId = g.addNode(std::move(self));
    REQUIRE(g.connect(evId, 0, callId, 0));     // exec
    // An exec call's pins run exec-in, exec-out, then the data inputs — so the
    // first parameter is pin 2, while pinDefaults above are indexed by parameter.
    REQUIRE(g.connect(selfId, 0, callId, 2));   // the widget this graph runs on
    registerWidget(cm, page, &g, "mem://page.hasset");

    WidgetManager wm;
    int id = 0;
    // The dispatch an application installs, standing in for the world the
    // registry row would otherwise need: an Engine Call node lands on the same
    // WidgetManager method HE::impl::widget::setListCount lands on. That is the
    // whole point of the test — the call arrives from INSIDE a bind.
    HorizonCode::Runtime rt;
    int calls = 0;
    {
        HorizonCode::Runtime::Services svc;
        svc.callApi = [&](HorizonCode::InstanceId, const std::string& apiId,
                          const std::vector<HorizonCode::Value>& args)
            -> std::vector<HorizonCode::Value>
        {
            if (apiId != "UI.Widget.refreshList" || args.size() < 2) return {};
            // A runaway must fail the test, not hang the suite.
            if (++calls > 200) return {};
            return { HorizonCode::Value::ofBool(wm.refreshList(id, args[1].s)) };
        };
        rt.setServices(std::move(svc));
    }
    wm.setRuntime(&rt);

    id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);

    // Two hundred items: ten rows go up, and the first of them asks the list to
    // start over while the sync that put it there is still walking its rows.
    REQUIRE(wm.setListCount(id, "List", 200));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    CHECK(calls > 0);            // the bind really did run
    // THE assertion. The refresh is recorded and acted on by the NEXT sync, so
    // this frame binds each row it put up once. Without the latch the first
    // bind's refresh re-enters, that sync binds every row again, each of those
    // refreshes again, and it does not stop — the number runs straight into the
    // guard above.
    CHECK(calls < 100);

    // Two more frames, and it is still a list rather than a recursion.
    out.clear(); wm.extract(400.0f, 400.0f, out);
    out.clear(); wm.extract(400.0f, 400.0f, out);
    CHECK(calls < 100);
    CHECK(wm.listCount(id, "List") == 200);
    CHECK(wm.listRow(id, "List", 0) != 0);
    CHECK(wm.listRow(id, "List", 2) != 0);

    // …and it still takes instructions from outside afterwards, rather than
    // being a heap full of holes.
    CHECK(wm.setListSelected(id, "List", 1, true));
    CHECK(wm.listSelected(id, "List") == 1);
}

TEST_CASE("ListView: a row is placed by the item it shows, not by stacking")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildListPage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 1000));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // Scroll to the middle: the realized rows are somewhere around item 300,
    // and each one sits at its OWN item's offset — not at the offset it would
    // have if the rows before it had been stacked, because they do not exist.
    REQUIRE(wm.scrollListToItem(id, "List", 300));
    wm.extract(400.0f, 400.0f, out);

    const HE::UIWidgetTree* tree = wm.tree(id);
    REQUIRE(tree);
    const HE::UIListView* lv = nullptr;
    for (const auto& ep : tree->elements)
        if (ep && ep->name == "List") lv = dynamic_cast<const HE::UIListView*>(ep.get());
    REQUIRE(lv);

    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*tree, 400.0f, 400.0f);
    int checked = 0;
    for (const auto& ep : tree->elements)
    {
        const auto* r = dynamic_cast<const HE::UIWidgetRef*>(ep.get());
        if (!r || r->parentId != lv->id || r->rowIndex < 0) continue;
        const HE::UIWidgetRect rect = HE::uiElementRect(*tree, *r, &canvas);
        CHECK(rect.y == doctest::Approx(r->rowIndex * lv->rowStep() - lv->scrollOffset));
        CHECK(rect.h == doctest::Approx(lv->rowHeight));
        ++checked;
    }
    CHECK(checked >= 10);
}

// ═══ The header that makes it a table (docs/he-apps-plan.md 13.1) ════════════
// One property on the same type, not a second type. What follows therefore
// mostly checks that the band SHIFTS everything it should: a header that moves
// four of the five things is an offset nobody sees until a click lands on the
// row above the one under the pointer.

TEST_CASE("Table: the header takes its band off the top, everywhere")
{
    HE::UIListView lv;
    lv.sizeY = 200.0f; lv.padding = 0.0f; lv.spacing = 0.0f; lv.rowHeight = 20.0f;
    lv.itemCount = 100;
    REQUIRE(lv.innerHeight() == doctest::Approx(200.0f));
    REQUIRE(lv.rowAt(0.0f) == 0);

    lv.showHeader = true;
    lv.headerHeight = 30.0f;
    CHECK(lv.headerExtent() == doctest::Approx(30.0f));
    // 1. the room the rows have…
    CHECK(lv.innerHeight() == doctest::Approx(170.0f));
    // …and therefore how far it scrolls.
    CHECK(lv.maxScroll() == doctest::Approx(2000.0f - 170.0f));
    // 2. where the first row starts. The band itself is not a row.
    CHECK(lv.rowAt(0.0f) == -1);
    CHECK(lv.rowAt(29.0f) == -1);
    CHECK(lv.rowAt(30.0f) == 0);
    CHECK(lv.rowAt(49.0f) == 0);
    CHECK(lv.rowAt(50.0f) == 1);
    // 3. the scrollbar's top, which is its own number now that the two ends of
    //    the track are not the same inset.
    lv.padding = 4.0f;
    HE::UIScrollBarStyle sb;
    REQUIRE(lv.scrollBar(sb));
    CHECK(sb.inset == doctest::Approx(4.0f));
    CHECK(sb.topInset == doctest::Approx(34.0f));
    // 4. and how far in from its own top edge the rows are cut off, so a row
    //    scrolled half out of view cannot paint over the titles.
    CHECK(lv.childClipTopInset() == doctest::Approx(34.0f));

    // Off again and every one of them is what it was.
    lv.showHeader = false;
    lv.padding = 0.0f;
    CHECK(lv.innerHeight() == doctest::Approx(200.0f));
    CHECK(lv.rowAt(0.0f) == 0);
    CHECK(lv.childClipTopInset() == doctest::Approx(0.0f));
    REQUIRE(lv.scrollBar(sb));
    CHECK(sb.topInset == doctest::Approx(0.0f));
}

TEST_CASE("Table: Column Widths is read as proportions and repairs itself")
{
    HE::UIListView lv;
    lv.showHeader = true;
    lv.headerLabels = { "A", "B", "C" };

    // Nothing said: equal shares.
    auto fr = lv.columnFractions();
    REQUIRE(fr.size() == 3);
    for (const float f : fr) CHECK(f == doctest::Approx(1.0f / 3.0f));

    // Proportions, not pixels: the same string on a list of any width gives the
    // same shares, and they always add up to the whole.
    lv.columnWidths = "100,50,50";
    fr = lv.columnFractions();
    REQUIRE(fr.size() == 3);
    CHECK(fr[0] == doctest::Approx(0.5f));
    CHECK(fr[1] == doctest::Approx(0.25f));
    CHECK(fr[2] == doctest::Approx(0.25f));

    // Too many entries fall away — the same repair a selection past the end
    // gets, and the string is not refused for it.
    lv.columnWidths = "100,50,50,999,999";
    fr = lv.columnFractions();
    REQUIRE(fr.size() == 3);
    CHECK(fr[0] == doctest::Approx(0.5f));

    // Too few: the missing ones take the average share of the ones that ARE
    // there, so a cell added to the row template arrives the size of its
    // neighbours instead of hair-thin.
    lv.columnWidths = "100,100";
    fr = lv.columnFractions();
    REQUIRE(fr.size() == 3);
    for (const float f : fr) CHECK(f == doctest::Approx(1.0f / 3.0f));

    // Rubbish is the same as absent, entry by entry.
    lv.columnWidths = "100,,-4,abc,100";
    fr = lv.columnFractions();
    REQUIRE(fr.size() == 3);
    CHECK(fr[0] == doctest::Approx(1.0f / 3.0f));

    // No columns at all: no shares, and nothing divides by zero on the way.
    lv.headerLabels.clear();
    CHECK(lv.columnFractions().empty());
}

TEST_CASE("Table: the titles, the seams and the hits come from one arithmetic")
{
    HE::UIListView lv;
    lv.sizeX = 400.0f; lv.sizeY = 200.0f;
    lv.padding = 0.0f; lv.showHeader = true; lv.headerHeight = 30.0f;
    lv.headerLabels = { "Name", "Size", "Kind" };
    lv.columnWidths = "200,100,100";
    lv.columnCanvasW = 400.0f;

    // At its authored size first.
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 200.0f };
    std::vector<float> hx, hw;
    lv.headerLayout(px, hx, hw);
    REQUIRE(hx.size() == 3);
    CHECK(hx[0] == doctest::Approx(0.0f));
    CHECK(hw[0] == doctest::Approx(200.0f));
    CHECK(hx[1] == doctest::Approx(200.0f));
    CHECK(hw[1] == doctest::Approx(100.0f));
    CHECK(hx[2] == doctest::Approx(300.0f));
    // They fill the width exactly — there is no sideways scrolling for a
    // leftover to go into.
    CHECK(hx[2] + hw[2] == doctest::Approx(400.0f));

    // A press in the band is the header's, whether or not it found a title.
    CHECK(lv.headerAtPoint(px, 100.0f, 15.0f).column == 0);
    CHECK(lv.headerAtPoint(px, 250.0f, 15.0f).column == 1);
    CHECK(lv.headerAtPoint(px, 250.0f, 15.0f).inBand);
    CHECK_FALSE(lv.headerAtPoint(px, 250.0f, 15.0f).divider);
    // Below the band is a row, not a title.
    CHECK_FALSE(lv.headerAtPoint(px, 100.0f, 60.0f).inBand);
    // The seam wins over the titles either side of it, or a divider a few
    // pixels wide could never be grabbed.
    CHECK(lv.headerAtPoint(px, 200.0f, 15.0f).divider);
    CHECK(lv.headerAtPoint(px, 200.0f, 15.0f).column == 0);
    // …but not after the last column: there is nothing on the other side of it.
    CHECK_FALSE(lv.headerAtPoint(px, 400.0f, 15.0f).divider);

    // AT SCALE. The rect is twice as big, so every answer is, and a hit test
    // that had its own copy of the sums would be a column out here.
    const HE::UIWidgetRect px2{ 0.0f, 0.0f, 800.0f, 400.0f };
    lv.headerLayout(px2, hx, hw);
    REQUIRE(hx.size() == 3);
    CHECK(hw[0] == doctest::Approx(400.0f));
    CHECK(hx[1] == doctest::Approx(400.0f));
    CHECK(lv.headerAtPoint(px2, 200.0f, 30.0f).column == 0);
    CHECK(lv.headerAtPoint(px2, 500.0f, 30.0f).column == 1);
    CHECK_FALSE(lv.headerAtPoint(px2, 200.0f, 70.0f).inBand);   // below the band
    CHECK(lv.headerAtPoint(px2, 400.0f, 30.0f).divider);
}

TEST_CASE("Table: dragging a seam moves it and keeps the total")
{
    HE::UIListView lv;
    lv.sizeX = 400.0f; lv.sizeY = 200.0f;
    lv.padding = 0.0f; lv.showHeader = true; lv.headerHeight = 30.0f;
    lv.headerLabels = { "A", "B", "C" };
    lv.columnWidths = "200,100,100";
    lv.columnCanvasW = 400.0f;
    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 200.0f };

    CHECK(lv.dragColumnDivider(px, 0, 150.0f));
    std::vector<float> hx, hw;
    lv.headerLayout(px, hx, hw);
    REQUIRE(hw.size() == 3);
    CHECK(hw[0] == doctest::Approx(150.0f));
    // What the first column lost, the second one got. Nothing else moved.
    CHECK(hw[1] == doctest::Approx(150.0f));
    CHECK(hw[2] == doctest::Approx(100.0f));
    CHECK(hw[0] + hw[1] + hw[2] == doctest::Approx(400.0f));

    // Dragged past its neighbour, the neighbour keeps a minimum rather than
    // disappearing: a column dragged to nothing is one nobody can get back.
    CHECK(lv.dragColumnDivider(px, 0, 5000.0f));
    lv.headerLayout(px, hx, hw);
    CHECK(hw[1] > 0.0f);
    CHECK(hw[0] + hw[1] == doctest::Approx(300.0f));

    // A seam that does not exist is not a drag, and neither is one that moved
    // nowhere.
    CHECK_FALSE(lv.dragColumnDivider(px, 2, 380.0f));
    CHECK_FALSE(lv.dragColumnDivider(px, -1, 100.0f));
    lv.headerLayout(px, hx, hw);
    CHECK_FALSE(lv.dragColumnDivider(px, 0, hx[0] + hw[0]));
}

TEST_CASE("Table: a list with the header off saves exactly what it always did")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::ListView);
    auto* lv = dynamic_cast<HE::UIListView*>(t.find(id));
    REQUIRE(lv);
    lv->rowWidget = "mem://row.hasset";

    // Not one of the nine keys while it is off, so every widget authored before
    // tables existed writes byte-identical.
    nlohmann::json j;
    lv->writeJson(j);
    for (const char* k : { "showHeader", "headerHeight", "headerColor",
                           "headerTextColor", "headerFontSize", "resizableColumns",
                           "columnWidths", "sortColumn", "sortAscending" })
        CHECK_FALSE(j.contains(k));

    lv->showHeader = true;
    lv->headerHeight = 33.0f;
    lv->columnWidths = "120,80,200";
    lv->resizableColumns = false;
    // The owner's two, set per run like the item count.
    lv->sortColumn = 1;
    lv->sortAscending = false;

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    auto* rl = dynamic_cast<HE::UIListView*>(r.find(id));
    REQUIRE(rl);
    CHECK(rl->showHeader);
    CHECK(rl->headerHeight == doctest::Approx(33.0f));
    CHECK(rl->columnWidths == "120,80,200");
    CHECK_FALSE(rl->resizableColumns);
    // A table that reopened sorted by a column nobody sorted would be a picture
    // of the last run, exactly like a pre-scrolled offset.
    CHECK(rl->sortColumn == -1);
    CHECK(rl->sortAscending);
}

namespace
{
    // The same page buildListPage makes, but with a row template shaped like a
    // table row: a Horizontal Box whose three children are the columns. Their
    // NAMES are the column titles — there is no second list of them.
    void buildTablePage(ContentManager& cm, int badCell = 0,   // 0 none, 1 Slot Fill, 2 Auto Size
                        float rootPadding = 0.0f, float rootSpacing = 0.0f,
                        float rowSpacing = 0.0f)
    {
        HE::UIWidgetTree row;
        row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
        row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int box = row.add(HE::UIWidgetType::HorizontalBox);
        {
            HE::UIElement& e = *row.find(box);
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 40.0f;
            e.setProp("Padding", HE::UIPropValue::ofFloat(rootPadding));
            e.setProp("Spacing", HE::UIPropValue::ofFloat(rootSpacing));
        }
        const char* names[3] = { "Name", "Size", "Kind" };
        for (int i = 0; i < 3; ++i)
        {
            const int cell = row.add(HE::UIWidgetType::Text);
            HE::UIElement& e = *row.find(cell);
            e.parentId = box;
            e.name = names[i];
            e.sizeX = 100.0f; e.sizeY = 40.0f;
            // A cell is a COLUMN, so it does not get to decide its own width.
            // Auto Size is on by default for a text element, which is exactly
            // the trap the precondition below exists to name.
            e.setProp("AutoSize", HE::UIPropValue::ofBool(badCell == 2 && i == 1));
            if (badCell == 1 && i == 1) e.slotFill = 1.0f;
            e.setProp("Text", HE::UIPropValue::ofString(names[i]));
        }
        registerWidget(cm, row, nullptr, "mem://row.hasset");

        HE::UIWidgetTree page;
        page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
        page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int list = page.add(HE::UIWidgetType::ListView);
        {
            auto* lv = dynamic_cast<HE::UIListView*>(page.find(list));
            lv->name = "List";
            HE::uiSetAnchorPreset(*lv, 0); lv->pivotX = lv->pivotY = 0.0f;
            lv->posX = 0.0f; lv->posY = 0.0f; lv->sizeX = 400.0f; lv->sizeY = 400.0f;
            lv->rowWidget = "mem://row.hasset";
            lv->rowHeight = 40.0f; lv->spacing = rowSpacing; lv->padding = 0.0f;
            lv->showHeader = true; lv->headerHeight = 40.0f;
            lv->columnWidths = "200,100,100";
        }
        registerWidget(cm, page, nullptr, "mem://page.hasset");
    }
}

TEST_CASE("Table: the columns are the row template's cells, read from the asset")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildTablePage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    const HE::UIListView* lv = nullptr;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "List") lv = dynamic_cast<const HE::UIListView*>(ep.get());
    REQUIRE(lv);
    // A table with NO items still has a header: the titles come from the asset,
    // not from a realized row, or a table you have not filled yet would have no
    // shape to look at.
    CHECK(lv->itemCount == 0);
    REQUIRE(lv->headerLabels.size() == 3);
    CHECK(lv->headerLabels[0] == "Name");
    CHECK(lv->headerLabels[2] == "Kind");

    // …and with items, the cells of every realized row are given the width of
    // the column above them.
    REQUIRE(wm.setListCount(id, "List", 20));
    wm.extract(400.0f, 400.0f, out);
    const int rowRef = wm.listRow(id, "List", 0);
    REQUIRE(rowRef != 0);
    const HE::UIWidgetTree& t = *wm.tree(id);
    const HE::UIElement* rowRoot = nullptr;
    for (const auto& ep : t.elements)
        if (ep && ep->parentId == rowRef) { rowRoot = ep.get(); break; }
    REQUIRE(rowRoot);
    std::vector<float> cellW;
    for (const auto& ep : t.elements)
        if (ep && ep->parentId == rowRoot->id) cellW.push_back(ep->sizeX);
    REQUIRE(cellW.size() == 3);
    CHECK(cellW[0] == doctest::Approx(200.0f));
    CHECK(cellW[1] == doctest::Approx(100.0f));
    CHECK(cellW[2] == doctest::Approx(100.0f));
}

// The titles are parsed once per template PATH and then kept, and the designer's
// preview destroys and recreates its widgets on the SAME manager. A cache that
// outlived that would show the old column title after the cell was renamed, and
// go on showing it until somebody restarted the editor.
TEST_CASE("Table: renaming a cell and running again renames the column")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildTablePage(cm);

    WidgetManager wm;
    const int first = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(first != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    auto titleOf = [&](int id, int col) -> std::string
    {
        for (const auto& ep : wm.tree(id)->elements)
            if (ep && ep->name == "List")
                if (const auto* lv = dynamic_cast<const HE::UIListView*>(ep.get());
                    lv && col < static_cast<int>(lv->headerLabels.size()))
                    return lv->headerLabels[static_cast<std::size_t>(col)];
        return {};
    };
    CHECK(titleOf(first, 1) == "Size");

    // The author renames the cell in the row template and runs the preview
    // again: same manager, same path, a different asset behind it.
    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = row.add(HE::UIWidgetType::HorizontalBox);
    {
        HE::UIElement& e = *row.find(box);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 40.0f;
        e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
        e.setProp("Spacing", HE::UIPropValue::ofFloat(0.0f));
    }
    const char* renamed[3] = { "Name", "Bytes", "Kind" };
    for (int i = 0; i < 3; ++i)
    {
        const int cell = row.add(HE::UIWidgetType::Text);
        HE::UIElement& e = *row.find(cell);
        e.parentId = box;
        e.name = renamed[i];
        e.sizeX = 100.0f; e.sizeY = 40.0f;
        e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
        e.setProp("Text", HE::UIPropValue::ofString(renamed[i]));
    }
    registerWidget(cm, row, nullptr, "mem://row.hasset");

    wm.destroyWidget(first);
    const int again = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(again != 0);
    wm.extract(400.0f, 400.0f, out);
    CHECK(titleOf(again, 1) == "Bytes");
}

TEST_CASE("Table: a row template that cannot carry columns says so and shows none")
{
    // Both ways a cell can insist on its own width. Slot Fill takes a share of
    // what is left over; Auto Size measures the text in it — and Auto Size is
    // ON by default for a text element, so it is the one an author meets first.
    for (const int bad : { 1, 2 })
    {
        TempWidgetDir dir;
        ContentManager cm(dir.path.string());
        buildTablePage(cm, bad);

        WidgetManager wm;
        const int id = createShown(wm, cm, "mem://page.hasset");
        REQUIRE(id != 0);
        REQUIRE(wm.setListCount(id, "List", 20));
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);

        const HE::UIListView* lv = nullptr;
        for (const auto& ep : wm.tree(id)->elements)
            if (ep && ep->name == "List") lv = dynamic_cast<const HE::UIListView*>(ep.get());
        REQUIRE(lv);
        // No columns, and the list is otherwise exactly the list it always was.
        CHECK(lv->headerLabels.empty());
        CHECK(lv->columnFractions().empty());
        CHECK(wm.listRow(id, "List", 0) != 0);
    }
}

TEST_CASE("Table: a press on the header is the header's, not the first row's")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildTablePage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 50));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // The band is the top 40; row 0 starts under it. Picking row 0 first, so
    // "nothing changed" cannot be confused with "nothing was picked".
    wm.processPointer(400.0f, 400.0f, 300.0f, 60.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 300.0f, 60.0f, false, true);
    CHECK(wm.listSelected(id, "List") == 0);

    // A press on a column TITLE leaves it alone. Without the header taking the
    // press first, rowAt would answer -1 up there and clear the selection every
    // time somebody reached for a title.
    wm.processPointer(400.0f, 400.0f, 100.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 100.0f, 20.0f, false, true);
    CHECK(wm.listSelected(id, "List") == 0);

    // And a drag on the seam between the first two columns moves it — the
    // widths are rewritten, and by the same arithmetic that drew them.
    wm.processPointer(400.0f, 400.0f, 200.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 140.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 140.0f, 20.0f, false, true);

    const HE::UIListView* lv = nullptr;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "List") lv = dynamic_cast<const HE::UIListView*>(ep.get());
    REQUIRE(lv);
    const auto fr = lv->columnFractions();
    REQUIRE(fr.size() == 3);
    CHECK(fr[0] == doctest::Approx(140.0f / 400.0f));
    CHECK(fr[0] + fr[1] + fr[2] == doctest::Approx(1.0f));
    // …and the selection survived the whole gesture.
    CHECK(wm.listSelected(id, "List") == 0);
}

// A seam is a few pixels wide and sits on the edge of two titles. With the drag
// turned off it has to belong to the title it is on, or a table with fixed
// columns has a dead strip beside every one of them that answers nothing.
TEST_CASE("Table: a seam that cannot be dragged is still part of its title")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildTablePage(cm);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    HE::UIListView* lv = nullptr;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "List")
            lv = const_cast<HE::UIListView*>(dynamic_cast<const HE::UIListView*>(ep.get()));
    REQUIRE(lv);
    lv->resizableColumns = false;
    REQUIRE(wm.setListCount(id, "List", 50));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    const std::string before = lv->columnWidths;
    // Right on the seam, then pulled: nothing may move, and nothing may be
    // selected either — a press in the band is still the header's.
    wm.processPointer(400.0f, 400.0f, 300.0f, 60.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 300.0f, 60.0f, false, true);
    REQUIRE(wm.listSelected(id, "List") == 0);
    wm.processPointer(400.0f, 400.0f, 200.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 120.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 120.0f, 20.0f, false, true);
    CHECK(lv->columnWidths == before);
    CHECK(wm.listSelected(id, "List") == 0);
}

TEST_CASE("Table: a row scrolled half out of view stops below the titles")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    buildTablePage(cm, /*badCell=*/0, 0.0f, 0.0f, /*rowSpacing=*/6.0f);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 200));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    // Scrolled to an item whose top does NOT land on the band, so the row at the
    // top is cut by the header rather than sitting neatly under it.
    REQUIRE(wm.scrollListToItem(id, "List", 12));
    wm.extract(400.0f, 400.0f, out);

    const HE::UIWidgetTree& t = *wm.tree(id);
    const HE::UIListView* lv = nullptr;
    for (const auto& ep : t.elements)
        if (ep && ep->name == "List") lv = dynamic_cast<const HE::UIListView*>(ep.get());
    REQUIRE(lv);
    const HE::UIWidgetCanvas canvas =
        HE::uiResolveCanvas(t, 400.0f, 400.0f);
    const HE::UIWidgetRect lr = HE::uiElementRect(t, *lv, &canvas);
    const float bandBottom = lr.y + lv->padding + lv->headerExtent();

    // Every realized row is clipped to below the band. The element itself draws
    // the titles BEFORE its children, so without this a row would paint on top
    // of the column it belongs to.
    int checked = 0;
    for (const auto& ep : t.elements)
    {
        const auto* ref = dynamic_cast<const HE::UIWidgetRef*>(ep.get());
        if (!ref || ref->rowIndex < 0 || ref->parentId != lv->id) continue;
        HE::UIWidgetRect clip{};
        REQUIRE(HE::uiElementClipRect(t, *ref, clip, &canvas));
        CHECK(clip.y >= doctest::Approx(bandBottom));
        ++checked;
    }
    CHECK(checked > 0);
}

// ═══ Layers: dialogs, popups, menus (docs/he-apps-plan.md B4) ════════════════
// Three things that look different and are one thing: while a layer is up, the
// input belongs to it. Most of what follows therefore counts arrivals that must
// NOT happen — the click that does not reach the page behind the dialog, the
// wheel that does not scroll it, the focus that does not walk out of it.

namespace
{
    // A page with one full-width button called "Btn" whose click writes "HIT"
    // into a label. Reading that label afterwards is how these tests ask
    // "did the click arrive?" without needing to see anything drawn.
    void buildClickPage(ContentManager& cm, const char* path, int& outLabel,
                        float bx = 0.0f, float by = 0.0f,
                        float bw = 400.0f, float bh = 400.0f,
                        bool withScroll = false)
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int label = t.add(HE::UIWidgetType::Text);
        t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
        t.find(label)->hitTestable = false;
        const int btn = t.add(HE::UIWidgetType::Button);
        {
            HE::UIElement& e = *t.find(btn);
            e.name = "Btn";
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = bx; e.posY = by; e.sizeX = bw; e.sizeY = bh;
        }
        // A scroll box with more in it than fits, for the tests that ask whether
        // the WHEEL got through as well as the click. Without content taller
        // than the box, uiScrollBy refuses on its own and the question is never
        // really asked.
        if (withScroll)
        {
            const int sb = t.add(HE::UIWidgetType::ScrollBox);
            {
                HE::UIElement& e = *t.find(sb);
                HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
                e.posX = 200.0f; e.posY = 200.0f; e.sizeX = 180.0f; e.sizeY = 180.0f;
            }
            for (int i = 0; i < 12; ++i)
            {
                const int row = t.add(HE::UIWidgetType::Panel);
                t.find(row)->parentId = sb;
                t.find(row)->sizeY = 40.0f;
            }
        }

        HorizonCode::Graph g;
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
        const int evId = g.addNode(ev);
        HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "HIT";
        const int litId = g.addNode(lit);
        HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
        set.s = "Text"; set.propType = PinType::String;
        const int setId = g.addNode(set);
        g.connect(evId, 0, setId, 0);
        g.connect(litId, 0, setId, 2);
        registerWidget(cm, t, &g, path);
        outLabel = label;
    }

    void clickAt(WidgetManager& wm, float x, float y)
    {
        wm.processPointer(400.0f, 400.0f, x, y, true,  true);
        wm.processPointer(400.0f, 400.0f, x, y, false, true);
    }
}

TEST_CASE("Modal: nothing underneath is reachable, by any route in")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int pageLabel = 0, dlgLabel = 0;
    buildClickPage(cm, "mem://page.hasset", pageLabel,
                   0.0f, 0.0f, 400.0f, 400.0f, /*withScroll=*/true);
    // The dialog is SMALL and in the corner. That is the whole design of this
    // test: if it covered the screen it would take every click by being on top,
    // and the test would pass without the input trap existing at all.
    buildClickPage(cm, "mem://dialog.hasset", dlgLabel, 0.0f, 0.0f, 80.0f, 80.0f);

    WidgetManager wm;
    const int page = createShown(wm, cm, "mem://page.hasset");
    const int dlg  = wm.createWidget(cm, "mem://dialog.hasset");
    REQUIRE(page != 0);
    REQUIRE(dlg  != 0);

    // Without a dialog the page takes its click AND its wheel, which is the
    // baseline the rest of this test is measured against.
    // The click lands on the button clear of the scroll box; the wheel lands
    // inside the box. Two different points, because they are two questions.
    clickAt(wm, 300.0f, 100.0f);
    CHECK(wm.tree(page)->find(pageLabel)->getProp("Text").s == "HIT");
    CHECK(wm.processWheel(400.0f, 400.0f, 300.0f, 300.0f, -1.0f));

    wm.showModal(dlg);
    CHECK(wm.hasModal());
    // Showing it also PUT IT UP: a dialog that blocks the input while drawing
    // behind something is the worst of both.
    CHECK(wm.isVisible(dlg));
    CHECK(wm.zOrder(dlg) > wm.zOrder(page));

    // A click INSIDE the dialog reaches it.
    clickAt(wm, 40.0f, 40.0f);
    CHECK(wm.tree(dlg)->find(dlgLabel)->getProp("Text").s == "HIT");

    // …and a click OUTSIDE it, where the page's own button plainly is, reaches
    // nothing at all. Reset first so this cannot pass on the baseline's "HIT".
    {
        HE::UIWidgetTree* live = const_cast<HE::UIWidgetTree*>(wm.tree(page));
        live->find(pageLabel)->setProp("Text", HE::UIPropValue::ofString(""));
    }
    clickAt(wm, 300.0f, 100.0f);
    CHECK(wm.tree(page)->find(pageLabel)->getProp("Text").s.empty());

    // The dim covers the whole screen and is drawn by the manager, so there is
    // no element under that click — and something still has to say it belonged
    // to the UI, or it fires into the game behind the dialog.
    CHECK(wm.pointerOverUI());

    // The wheel is the same question asked a different way: the page's scroll
    // box is under the pointer and must not move.
    CHECK_FALSE(wm.processWheel(400.0f, 400.0f, 300.0f, 300.0f, 1.0f));

    // And it draws the scrim: a full-screen quad, before the dialog's own.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    bool scrim = false;
    for (const UIRenderObject& ro : out)
        if (ro.size.x >= 400.0f && ro.size.y >= 400.0f && ro.color.a > 0.1f &&
            ro.color.r < 0.1f && ro.color.g < 0.1f)
            { scrim = true; break; }
    CHECK(scrim);
}

// The OK button everybody writes is "OnClicked -> Hide Widget (Get Self)".
// Hiding a dialog is closing it, and if the grab outlived the picture the whole
// application would be inert with nothing on screen to blame for it.
TEST_CASE("Modal: hiding it lets go of the input, like closing it does")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int pageLabel = 0, dlgLabel = 0;
    buildClickPage(cm, "mem://page.hasset", pageLabel);
    buildClickPage(cm, "mem://dialog.hasset", dlgLabel, 0.0f, 0.0f, 80.0f, 80.0f);

    WidgetManager wm;
    const int page = createShown(wm, cm, "mem://page.hasset");
    const int dlg  = wm.createWidget(cm, "mem://dialog.hasset");
    REQUIRE(page != 0);
    REQUIRE(dlg  != 0);

    wm.showModal(dlg);
    clickAt(wm, 300.0f, 300.0f);
    CHECK(wm.tree(page)->find(pageLabel)->getProp("Text").s.empty());   // blocked

    // Hidden, not closed — the difference the manager must not care about.
    wm.hideWidget(dlg);
    CHECK_FALSE(wm.hasLayer());
    CHECK_FALSE(wm.hasModal());

    clickAt(wm, 300.0f, 300.0f);
    CHECK(wm.tree(page)->find(pageLabel)->getProp("Text").s == "HIT");
}

TEST_CASE("Popup: a root anchored to fill its widget still gets a size")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A root anchored to fill with a 50-unit inset on every side — ordinary
    // authoring, and the case that breaks a naive placement. On a stretched axis
    // sizeX/sizeY are not a size at all: they are the DIFFERENCE to the anchored
    // span, so here they are -100. Re-anchoring to a point makes the span zero,
    // and a width of "span + size" is then NEGATIVE. It has to be measured
    // before the anchors are touched.
    HE::UIWidgetTree menu;
    menu.canvasWidth = 400.0f; menu.canvasHeight = 400.0f;
    menu.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int root = menu.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *menu.find(root);
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 50.0f, 50.0f);
        HE::uiSetAnchorInsetsY(e, 50.0f, 50.0f);
        CHECK(e.sizeX < 0.0f);          // the thing that makes this test the test
    }
    registerWidget(cm, menu, nullptr, "mem://menu.hasset");

    WidgetManager wm;
    const int pop = wm.createWidget(cm, "mem://menu.hasset");
    REQUIRE(pop != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    wm.openPopupAt(pop, 30.0f, 40.0f);
    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*wm.tree(pop), 400.0f, 400.0f);
    const HE::UIWidgetRect r =
        HE::uiElementRect(*wm.tree(pop), *wm.tree(pop)->find(root), &canvas);
    CHECK(r.w == doctest::Approx(300.0f));
    CHECK(r.h == doctest::Approx(300.0f));
    CHECK(r.x == doctest::Approx(30.0f));
    CHECK(r.y == doctest::Approx(40.0f));
}

TEST_CASE("Layers: a dialog can be cancelled from inside its own text field")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int pageLabel = 0;
    buildClickPage(cm, "mem://page.hasset", pageLabel);

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int field = t.add(HE::UIWidgetType::TextInput);
    {
        HE::UIElement& e = *t.find(field);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
    }
    registerWidget(cm, t, nullptr, "mem://ask.hasset");

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://page.hasset") != 0);
    const int dlg = wm.createWidget(cm, "mem://ask.hasset");
    REQUIRE(dlg != 0);

    wm.showModal(dlg);
    clickAt(wm, 100.0f, 20.0f);            // into the field
    CHECK(wm.hasFocusedTextField());
    // The manager's half of it: Escape has something to close even while a field
    // holds the keyboard. (The apps' half is that the key is not routed behind
    // the same "is something typing?" gate — see GameApplication/EditorApplication.)
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.hasLayer());
}

TEST_CASE("Layers: Escape closes one, and the focus goes back where it was")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int a = 0, b = 0, c = 0;
    buildClickPage(cm, "mem://page.hasset", a);
    buildClickPage(cm, "mem://one.hasset", b);
    buildClickPage(cm, "mem://two.hasset", c);

    WidgetManager wm;
    const int page = createShown(wm, cm, "mem://page.hasset");
    const int one  = wm.createWidget(cm, "mem://one.hasset");
    const int two  = wm.createWidget(cm, "mem://two.hasset");
    REQUIRE(page != 0);
    REQUIRE(one  != 0);
    REQUIRE(two  != 0);

    // The focus is somewhere on the page before any of this.
    const int pageBtn = wm.tree(page)->elements.back()->id;
    REQUIRE(wm.setFocus(page, pageBtn));
    CHECK(wm.focusedElement() == pageBtn);

    wm.showModal(one);
    wm.showModal(two);            // a confirmation over a settings dialog
    CHECK(wm.hasLayer());

    // One at a time, top first. A stack that closed wholesale would take the
    // settings dialog away with the confirmation that was asked about it.
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.isVisible(two));
    CHECK(wm.isVisible(one));
    CHECK(wm.hasLayer());

    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.isVisible(one));
    CHECK_FALSE(wm.hasLayer());
    // Back where it started, rather than nowhere.
    CHECK(wm.focusedElement() == pageBtn);

    // Nothing open: the key belongs to whoever asked, which is what lets a game
    // keep Escape for its own pause menu.
    CHECK_FALSE(wm.closeTopLayer());
}

TEST_CASE("Popup: placed at a point, kept on screen, dismissed by looking away")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int pageLabel = 0;
    buildClickPage(cm, "mem://page.hasset", pageLabel);

    // The menu: one small panel, deliberately anchored in the MIDDLE and
    // stretched, so the placement cannot be passing by accident of authoring.
    HE::UIWidgetTree menu;
    menu.canvasWidth = 400.0f; menu.canvasHeight = 400.0f;
    menu.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int root = menu.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *menu.find(root);
        HE::uiSetAnchorPreset(e, 5);              // centre
        e.pivotX = e.pivotY = 0.5f;
        e.sizeX = 120.0f; e.sizeY = 80.0f;
    }
    // …and a label on it, so its own graph has something to answer with.
    const int tag = menu.add(HE::UIWidgetType::Text);
    menu.find(tag)->parentId = root;
    menu.find(tag)->setProp("Text", HE::UIPropValue::ofString(""));
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnDismissed";
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "GONE";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = tag;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, menu, &g, "mem://menu.hasset");

    WidgetManager wm;
    const int page = createShown(wm, cm, "mem://page.hasset");
    const int pop  = wm.createWidget(cm, "mem://menu.hasset");
    REQUIRE(page != 0);
    REQUIRE(pop  != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);           // so the manager knows the viewport

    // Opened at a point: the root lands THERE, whatever it was anchored to.
    wm.openPopupAt(pop, 40.0f, 60.0f);
    CHECK(wm.isVisible(pop));
    {
        const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*wm.tree(pop), 400.0f, 400.0f);
        const HE::UIWidgetRect r =
            HE::uiElementRect(*wm.tree(pop), *wm.tree(pop)->find(root), &canvas);
        CHECK(r.x == doctest::Approx(40.0f));
        CHECK(r.y == doctest::Approx(60.0f));
    }
    CHECK(wm.closeTopLayer());

    // Opened in the bottom-right corner: pushed back so all of it is on screen.
    // A menu that opens off the edge is a menu with no last entry.
    wm.openPopupAt(pop, 395.0f, 395.0f);
    {
        const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*wm.tree(pop), 400.0f, 400.0f);
        const HE::UIWidgetRect r =
            HE::uiElementRect(*wm.tree(pop), *wm.tree(pop)->find(root), &canvas);
        CHECK(r.x + r.w <= doctest::Approx(400.0f));
        CHECK(r.y + r.h <= doctest::Approx(400.0f));
        CHECK(r.x >= 0.0f);
        CHECK(r.y >= 0.0f);
    }

    // A click on the menu does NOT dismiss it…
    {
        const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*wm.tree(pop), 400.0f, 400.0f);
        const HE::UIWidgetRect r =
            HE::uiElementRect(*wm.tree(pop), *wm.tree(pop)->find(root), &canvas);
        clickAt(wm, (r.x + r.w * 0.5f) * canvas.scaleX, (r.y + r.h * 0.5f) * canvas.scaleY);
    }
    CHECK(wm.hasLayer());

    // …and a click anywhere else does, exactly once, and tells its own graph.
    clickAt(wm, 5.0f, 5.0f);
    CHECK_FALSE(wm.hasLayer());
    CHECK_FALSE(wm.isVisible(pop));
    CHECK(wm.tree(pop)->find(tag)->getProp("Text").s == "GONE");
    // …and the click that dismissed it did not also press the page underneath.
    CHECK(wm.tree(page)->find(pageLabel)->getProp("Text").s.empty());
}

TEST_CASE("ComboBox: it opens a list and you pick an entry, instead of cycling")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 800.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int combo = t.add(HE::UIWidgetType::ComboBox);
    {
        auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(combo));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 0.0f; cb->posY = 0.0f; cb->sizeX = 200.0f; cb->sizeY = 20.0f;
        cb->options.clear();
        for (int i = 0; i < 20; ++i) cb->options.push_back("Option " + std::to_string(i));
        cb->selectedIndex = 0;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 800.0f, out);
    const std::size_t closedQuads = out.size();

    // Click the box: it OPENS. It used to advance to option 1, which is the
    // counter-baseline for this whole test — with twenty entries, cycling means
    // fifteen clicks to reach the fifteenth, and no way back.
    clickAt(wm, 100.0f, 10.0f);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo));
        REQUIRE(cb);
        CHECK(cb->open);
        CHECK(cb->selectedIndex == 0);      // opening picks nothing
    }
    // The list is drawn, and it is drawn by the MANAGER: it hangs below the
    // element's own rect, where no element could put it.
    out.clear();
    wm.extract(400.0f, 800.0f, out);
    CHECK(out.size() > closedQuads);

    // Row 15 sits at y = box bottom + the 4-unit gap + 15 rows, each as tall as
    // the box. Pressed and released as two separate steps, because THAT is the
    // thing under test: pressing aims, letting go decides.
    const float row15 = 20.0f + 4.0f + 15.0f * 20.0f + 10.0f;
    wm.processPointer(400.0f, 800.0f, 100.0f, row15, true, true);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo));
        // Still open, still nothing chosen: the button is down, not lifted.
        CHECK(cb->open);
        CHECK(cb->selectedIndex == 0);
    }
    // …and moving before letting go changes the mind, which is the whole reason
    // a choice belongs on the release.
    wm.processPointer(400.0f, 800.0f, 100.0f, row15 - 20.0f, true, true);
    wm.processPointer(400.0f, 800.0f, 100.0f, row15 - 20.0f, false, true);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo));
        REQUIRE(cb);
        CHECK(cb->selectedIndex == 14);
        CHECK_FALSE(cb->open);              // picking closes it
    }
    // Put it back on 15 with a plain click, for what follows.
    clickAt(wm, 100.0f, 10.0f);
    clickAt(wm, 100.0f, row15);
    CHECK(dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo))->selectedIndex == 15);

    // Open again and click somewhere else: closed, and nothing picked.
    clickAt(wm, 100.0f, 10.0f);
    CHECK(dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo))->open);
    clickAt(wm, 350.0f, 700.0f);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo));
        CHECK_FALSE(cb->open);
        CHECK(cb->selectedIndex == 15);
    }
}

// The real project this was reported from authors on a 1280x720 canvas with
// Fit Inside, so nothing is at scale 1 and the list geometry has to survive
// going through the canvas twice: once to place the rows, once to decide which
// row the pointer is over. Those are two call sites of the same arithmetic, and
// two call sites are where a scale factor gets applied once or three times.
TEST_CASE("ComboBox: the open list still picks the right row on a scaled canvas")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 1280.0f; t.canvasHeight = 720.0f;
    t.scaleMode = HE::UICanvasScaleMode::FitInside;
    const int combo = t.add(HE::UIWidgetType::ComboBox);
    {
        auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(combo));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 100.0f; cb->posY = 100.0f; cb->sizeX = 220.0f; cb->sizeY = 32.0f;
        cb->options.clear();
        for (int i = 0; i < 8; ++i) cb->options.push_back("Option " + std::to_string(i));
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Half size: every canvas unit is half a pixel, so anything that forgot the
    // factor lands one whole list away from where it looks.
    const float vpW = 640.0f, vpH = 360.0f;
    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*wm.tree(id), vpW, vpH);
    REQUIRE(canvas.scaleX == doctest::Approx(0.5f));

    std::vector<UIRenderObject> out;
    wm.extract(vpW, vpH, out);
    // Open it: press and release on the closed box, in PIXELS.
    wm.processPointer(vpW, vpH, 150.0f * 0.5f, 110.0f * 0.5f, true,  true);
    wm.processPointer(vpW, vpH, 150.0f * 0.5f, 110.0f * 0.5f, false, true);
    REQUIRE(dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo))->open);

    // Row 5 sits five rows below the box's bottom edge, in canvas units, then
    // halved into pixels.
    const float rowY = (100.0f + 32.0f) + 5.0f * 32.0f + 16.0f;
    wm.processPointer(vpW, vpH, 150.0f * 0.5f, rowY * 0.5f, true,  true);
    wm.processPointer(vpW, vpH, 150.0f * 0.5f, rowY * 0.5f, false, true);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo));
        CHECK(cb->selectedIndex == 5);
        CHECK_FALSE(cb->open);
    }
}

TEST_CASE("UI sounds: hover, click and focus each hand their asset to the sink, a disabled element none")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto button = [&](float y, const char* tag)
    {
        const int id = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 200.0f; e.sizeY = 50.0f;
        e.setPropAny("Hover Sound", HE::UIPropValue::ofString(std::string("hover-") + tag));
        e.setPropAny("Click Sound", HE::UIPropValue::ofString(std::string("click-") + tag));
        e.setPropAny("Focus Sound", HE::UIPropValue::ofString(std::string("focus-") + tag));
        return id;
    };
    const int a = button(0.0f, "a");
    const int b = button(100.0f, "b");
    t.find(b)->enabled = false;
    // Offered where there is something to use, and in the file only when set.
    {
        const auto props = t.find(a)->allProperties();
        CHECK(std::any_of(props.begin(), props.end(), [](const HE::UIPropDesc& d){ return d.name == "Click Sound"; }));
        const auto panel = HE::makeUIElement(HE::UIWidgetType::Panel)->allProperties();
        CHECK_FALSE(std::any_of(panel.begin(), panel.end(), [](const HE::UIPropDesc& d){ return d.name == "Click Sound"; }));
        HE::UIWidgetTree plain; plain.add(HE::UIWidgetType::Button);
        CHECK(HE::uiWidgetTreeToJson(plain).find("Sound") == std::string::npos);
        HE::UIWidgetTree back;
        REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
        CHECK(back.find(a)->focusSound == "focus-a");
    }
    registerWidget(cm, t);

    WidgetManager wm;
    std::vector<std::string> heard;
    wm.setSoundSink([&](const std::string& p) { heard.push_back(p); });
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Onto the button: its hover sound, once — resting there is not hovering again.
    wm.processPointer(400.0f, 400.0f, 50.0f, 25.0f, false, true);
    wm.processPointer(400.0f, 400.0f, 60.0f, 25.0f, false, true);
    CHECK(heard == std::vector<std::string>{ "hover-a" });
    heard.clear();
    clickAt(wm, 50.0f, 25.0f);
    CHECK(std::count(heard.begin(), heard.end(), "click-a") == 1);
    heard.clear();
    wm.setFocus(id, a);
    CHECK(std::count(heard.begin(), heard.end(), "focus-a") == 1);

    // The disabled one makes no sound, whatever is done to it.
    heard.clear();
    wm.processPointer(400.0f, 400.0f, 50.0f, 125.0f, false, true);
    clickAt(wm, 50.0f, 125.0f);
    for (const std::string& s : heard) CHECK(s.back() != 'b');
}

TEST_CASE("Start Focus: shown with it focused; uiNavTarget is the walk the arrows take")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto button = [&](float x, float y)
    {
        const int id = t.add(HE::UIWidgetType::Button);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = y; e.sizeX = 100.0f; e.sizeY = 40.0f;
        return id;
    };
    // An L: a over b, c to the right of b.
    const int a = button(0.0f, 0.0f), b = button(0.0f, 100.0f), c = button(200.0f, 100.0f);
    const auto any = [](const HE::UIElement& e) { return e.interactive(); };
    CHECK(HE::uiNavTarget(t, nullptr, a, 1, any) == b);       // down
    CHECK(HE::uiNavTarget(t, nullptr, b, 0, any) == a);       // up
    CHECK(HE::uiNavTarget(t, nullptr, b, 3, any) == c);       // right
    CHECK(HE::uiNavTarget(t, nullptr, c, 2, any) == b);       // left
    CHECK(HE::uiNavTarget(t, nullptr, a, 0, any) == 0);       // nothing above
    CHECK(HE::uiNavTarget(t, nullptr, 0, 1, any) == a);       // from nowhere: top-left
    CHECK(HE::uiNavTarget(t, nullptr, a, 1, [&](const HE::UIElement& e) { return e.id == c; }) == c);

    // Unset it is not in the file; set, it survives it.
    CHECK(HE::uiWidgetTreeToJson(t).find("startFocus") == std::string::npos);
    t.startFocus = c;
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.startFocus == c);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = wm.createWidget(cm, "mem://w.hasset");
    REQUIRE(id != 0);
    CHECK(wm.focusedElement() == 0);
    wm.showWidget(id);
    CHECK(wm.focusedElement() == c);
    // Showing it again does not drag the focus back.
    REQUIRE(wm.setFocus(id, a));
    wm.showWidget(id);
    CHECK(wm.focusedElement() == a);
    // With the focus dropped, the first arrow lands on the start, whatever its direction.
    wm.setFocus(id, 0);
    CHECK(wm.navigate(WidgetManager::NavDir::Up, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == c);
    CHECK(wm.navigate(WidgetManager::NavDir::Left, 400.0f, 400.0f));
    CHECK(wm.focusedElement() == b);

    // A second one shown BEHIND an open dialog leaves the focus in the dialog.
    wm.showModal(id);
    REQUIRE(wm.setFocus(id, a));
    const int hud = wm.createWidget(cm, "mem://w.hasset");
    REQUIRE(hud != 0);
    wm.showWidget(hud);
    CHECK(wm.focusedElement() == a);
}

namespace
{
    // A page of buttons at (0, 0), (0, 100), …, each 200 x 50, on a 400 x 400
    // canvas drawn one to one.
    HE::UIWidgetTree buttonPage(int count)
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        for (int i = 0; i < count; ++i)
        {
            HE::UIElement& e = *t.find(t.add(HE::UIWidgetType::Button));
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 0.0f; e.posY = 100.0f * i; e.sizeX = 200.0f; e.sizeY = 50.0f;
            e.name = "B" + std::to_string(i);
        }
        return t;
    }
    HE::UUID registerNamedTexture(ContentManager& cm, const char* path)
    {
        TextureAsset a;
        a.type = HE::AssetType::Texture; a.name = path; a.path = path;
        a.width = a.height = 1; a.channels = 4;
        a.data = { 255, 255, 255, 255 };
        return cm.registerTexture(std::move(a));
    }
    bool drawsWith(WidgetManager& wm, HE::UUID UIRenderObject::*slot, const HE::UUID& id)
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        return std::any_of(out.begin(), out.end(), [&](const UIRenderObject& o) { return o.*slot == id; });
    }
}

// The path is what a script writes; the picture is the asset it names. Writing
// one without looking up the other left the old picture on screen for good.
TEST_CASE("A texture or material set at run time is what the element draws with, from C++ and from a graph")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    const HE::UUID red  = registerNamedTexture(cm, "mem://tex/red.hasset");
    const HE::UUID blue = registerNamedTexture(cm, "mem://tex/blue.hasset");
    MaterialAsset m;
    m.type = HE::AssetType::Material; m.name = "Glass"; m.path = "mem://mats/glass.hasset";
    m.customShaderFragGlsl = "// shader";
    const HE::UUID glass = cm.registerMaterial(std::move(m));

    HE::UIWidgetTree t = buttonPage(1);
    const int btn = t.elements[0]->id;
    const int img = t.add(HE::UIWidgetType::Image);
    HE::UIElement& e = *t.find(img);
    HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
    e.posX = 0.0f; e.posY = 200.0f;
    e.texture = "mem://tex/red.hasset";

    // Clicking the button writes the blue one, the way a Set Property node does.
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "mem://tex/blue.hasset";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = img; set.s = "Texture"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    REQUIRE(drawsWith(wm, &UIRenderObject::textureAssetId, red));

    clickAt(wm, 50.0f, 25.0f);
    CHECK(drawsWith(wm, &UIRenderObject::textureAssetId, blue));
    CHECK_FALSE(drawsWith(wm, &UIRenderObject::textureAssetId, red));

    REQUIRE(wm.setElementProp(id, img, "Texture", HE::UIPropValue::ofString("mem://tex/red.hasset")));
    CHECK(drawsWith(wm, &UIRenderObject::textureAssetId, red));

    REQUIRE(wm.setElementProp(id, img, "Material", HE::UIPropValue::ofString("mem://mats/glass.hasset")));
    CHECK(drawsWith(wm, &UIRenderObject::materialAssetId, glass));
    REQUIRE(wm.setElementProp(id, img, "Material", HE::UIPropValue::ofString("")));
    CHECK_FALSE(drawsWith(wm, &UIRenderObject::materialAssetId, glass));

    // A glow is a material the engine makes: Animate Color over zero seconds is
    // how a script sets a colour, and it has to reach that one too.
    const auto anyMaterial = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        return std::any_of(out.begin(), out.end(),
                           [](const UIRenderObject& o) { return o.materialAssetId != HE::UUID{}; });
    };
    REQUIRE_FALSE(anyMaterial());
    REQUIRE(wm.animate(id, btn, "Hovered Glow", HE::UIPropValue::ofColor({ 1.0f, 0.5f, 0.0f, 1.0f }), 0.0f));
    CHECK(anyMaterial());
}

TEST_CASE("Focus: a menu put up again gets the keyboard back on the element it already had")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    const HE::UIWidgetTree t = buttonPage(2);
    const int first = t.elements[0]->id;
    registerWidget(cm, t);

    WidgetManager wm;
    const int menu    = createShown(wm, cm, "mem://w.hasset");
    const int options = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(menu != 0);
    REQUIRE(options != 0);
    REQUIRE(wm.setFocus(menu, first));
    REQUIRE(wm.setFocus(options, first));
    REQUIRE(wm.focusedWidget() == options);
    // Back to the menu, whose own element never lost the focus within it.
    CHECK(wm.setFocus(menu, first));
    CHECK(wm.focusedWidget() == menu);
}

TEST_CASE("Focus: Enter on a hidden widget's button presses nothing")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    const HE::UIWidgetTree t = buttonPage(1);
    registerWidget(cm, t);

    WidgetManager wm;
    const int menu = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(menu != 0);
    REQUIRE(wm.setFocus(menu, t.elements[0]->id));
    REQUIRE(wm.activateFocused());
    // The game runs now, and its jump button is the same key.
    wm.hideWidget(menu);
    CHECK_FALSE(wm.activateFocused());
    wm.showWidget(menu);
    CHECK(wm.activateFocused());
}

TEST_CASE("Focus: a hidden widget's text field takes no keys until it is back")
{
    TextFieldFixture f;
    REQUIRE(f.wm.isEditingText());
    f.wm.hideWidget(f.widget);
    CHECK_FALSE(f.wm.isEditingText());      // or the game never gets its keys back
    f.wm.inputText("x");
    CHECK(f.text().empty());
    f.wm.showWidget(f.widget);
    f.wm.inputText("y");
    CHECK(f.text() == "y");
}

TEST_CASE("Focus: clicking what a widget already had focused takes the keyboard back from another widget")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidget(cm, buttonPage(1), nullptr, "mem://menu.hasset");
    HE::UIWidgetTree t = buttonPage(0);
    const auto place = [&](HE::UIWidgetType type, float y) -> HE::UIElement&
    {
        HE::UIElement& e = *t.find(t.add(type));
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 200.0f; e.sizeY = 50.0f;
        return e;
    };
    place(HE::UIWidgetType::TextInput, 0.0f);
    auto& label = static_cast<HE::UIText&>(place(HE::UIWidgetType::Text, 100.0f));
    label.selectable = true;
    label.text = "Some text to copy";
    registerWidget(cm, t);

    WidgetManager wm;
    const int chat = createShown(wm, cm, "mem://w.hasset");
    const int menu = wm.createWidget(cm, "mem://menu.hasset");
    REQUIRE(chat != 0);
    REQUIRE(menu != 0);
    // A menu that is opened, focused by its script, and closed again.
    const auto menuInBetween = [&]
    {
        wm.showWidget(menu);
        REQUIRE(wm.setFocus(menu, wm.tree(menu)->elements[0]->id));
        wm.hideWidget(menu);
    };
    clickAt(wm, 50.0f, 25.0f);
    REQUIRE(wm.isEditingText());
    menuInBetween();
    clickAt(wm, 50.0f, 25.0f);
    CHECK(wm.isEditingText());

    clickAt(wm, 20.0f, 125.0f);
    REQUIRE(wm.isSelectingText());
    menuInBetween();
    clickAt(wm, 20.0f, 125.0f);
    CHECK(wm.isSelectingText());
    wm.hideWidget(chat);
    CHECK_FALSE(wm.isSelectingText());      // the arrow keys are the game's again
}

TEST_CASE("Start Focus: a menu shown again after another one gets the keyboard back")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t = buttonPage(1);
    t.startFocus = t.elements[0]->id;
    registerWidget(cm, t);

    WidgetManager wm;
    const int menu    = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(wm.focusedWidget() == menu);
    wm.hideWidget(menu);
    const int options = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(wm.focusedWidget() == options);
    wm.hideWidget(options);
    wm.showWidget(menu);
    CHECK(wm.focusedWidget() == menu);
    CHECK(wm.activateFocused());
    // Showing what is on screen anyway takes the keyboard from nobody.
    wm.showWidget(options);
    REQUIRE(wm.focusedWidget() == options);
    wm.showWidget(menu);
    CHECK(wm.focusedWidget() == options);
}

TEST_CASE("Focus: an OnUnfocused handler may create widgets, or put the focus somewhere itself")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    const HE::UIWidgetTree t = buttonPage(3);
    const int b0 = t.elements[0]->id, b1 = t.elements[1]->id, b2 = t.elements[2]->id;
    registerWidget(cm, t);

    SUBCASE("creating widgets moves every widget the manager holds")
    {
        WidgetManager wm;
        const int menu = createShown(wm, cm, "mem://w.hasset");
        REQUIRE(wm.setFocus(menu, b0));
        wm.setScriptEventSink([&](int, uint32_t, const char* event, const HorizonCode::Value&)
        {
            if (std::string(event) == "OnUnfocused")
                for (int i = 0; i < 40; ++i) wm.createWidget(cm, "mem://w.hasset");
        });
        CHECK(wm.setFocus(menu, b1));
        CHECK(wm.focusedElement() == b1);
        CHECK(wm.setFocus(menu, 0));
        CHECK(wm.focusedElement() == 0);
    }
    SUBCASE("back to the first button: heard once, and its choice stands")
    {
        WidgetManager wm;
        const int menu = createShown(wm, cm, "mem://w.hasset");
        REQUIRE(wm.setFocus(menu, b1));
        int heard = 0;
        wm.setScriptEventSink([&](int, uint32_t, const char* event, const HorizonCode::Value&)
        { if (std::string(event) == "OnUnfocused" && ++heard < 10) wm.setFocus(menu, b0); });
        CHECK_FALSE(wm.setFocus(menu, b2));
        CHECK(heard == 1);
        CHECK(wm.focusedElement() == b0);
    }
    SUBCASE("back to whatever just lost it: the focus stays put, without going round")
    {
        WidgetManager wm;
        const int menu = createShown(wm, cm, "mem://w.hasset");
        REQUIRE(wm.setFocus(menu, b1));
        std::vector<std::pair<std::string, int>> heard;
        wm.setScriptEventSink([&](int, uint32_t element, const char* event, const HorizonCode::Value&)
        {
            int widget = 0, elem = 0;
            WidgetManager::elementOfHandle(element, widget, elem);
            heard.emplace_back(event, elem);
            if (heard.back().first == "OnUnfocused" && heard.size() < 10) wm.setFocus(widget, elem);
        });
        CHECK_FALSE(wm.setFocus(menu, b2));
        CHECK(wm.focusedElement() == b1);
        // b2 was only passed through and hears neither of the two.
        CHECK(heard == std::vector<std::pair<std::string, int>>{ { "OnUnfocused", b1 }, { "OnFocused", b1 } });
    }
    SUBCASE("a dialog it opens keeps the keyboard, and gives it back when it closes")
    {
        WidgetManager wm;
        const int menu   = createShown(wm, cm, "mem://w.hasset");
        const int dialog = wm.createWidget(cm, "mem://w.hasset");
        REQUIRE(wm.setFocus(menu, b0));
        wm.setScriptEventSink([&](int widget, uint32_t, const char* event, const HorizonCode::Value&)
        { if (widget == menu && std::string(event) == "OnUnfocused") wm.showModal(dialog); });
        CHECK_FALSE(wm.setFocus(menu, b1));
        CHECK(wm.focusedWidget() == dialog);
        CHECK_FALSE(wm.activateFocused());
        REQUIRE(wm.closeTopLayer());
        CHECK(wm.focusedWidget() == menu);
        CHECK(wm.focusedElement() == b1);
    }
    SUBCASE("so does another widget it moves the focus to")
    {
        WidgetManager wm;
        const int menu  = createShown(wm, cm, "mem://w.hasset");
        const int other = createShown(wm, cm, "mem://w.hasset");
        REQUIRE(wm.setFocus(menu, b0));
        wm.setScriptEventSink([&](int widget, uint32_t, const char* event, const HorizonCode::Value&)
        { if (widget == menu && std::string(event) == "OnUnfocused") wm.setFocus(other, b2); });
        CHECK_FALSE(wm.setFocus(menu, b1));
        CHECK(wm.focusedWidget() == other);
        CHECK(wm.focusedElement() == b2);
    }
}

TEST_CASE("Engine::UI::WidgetElement: picture, material, font, enabled, opacity and focus from a script")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    const HE::UUID red = registerNamedTexture(cm, "mem://tex/red.hasset");
    MaterialAsset m;
    m.type = HE::AssetType::Material; m.name = "Glass"; m.path = "mem://mats/glass.hasset";
    m.customShaderFragGlsl = "// shader";
    const HE::UUID glass = cm.registerMaterial(std::move(m));

    HE::UIWidgetTree t = buttonPage(2);
    const auto addNamed = [&](HE::UIWidgetType type, const char* name)
    {
        HE::UIElement& e = *t.find(t.add(type));
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 200.0f;
        e.name = name;
        return e.id;
    };
    addNamed(HE::UIWidgetType::Image, "Pic");
    const int label = addNamed(HE::UIWidgetType::Text, "Label");
    registerWidget(cm, t);

    HorizonWorld world;
    HE::impl::Ctx c{ &world, nullptr, &cm };
    Engine::detail::CallerScope scope(c);
    WidgetManager& wm = world.widgets();
    const Engine::Widget w = Engine::UI::Widget::create("mem://w.hasset");
    REQUIRE(w.isValid());
    const int wid = static_cast<int>(w.id());
    const Engine::WidgetElement b0 = w.element("B0"), b1 = w.element("B1"),
                                pic = w.element("Pic"), text = w.element("Label");

    // ── Focus ── a hidden menu does not take the keyboard, a shown one does.
    CHECK_FALSE(b0.focus());
    w.show();
    CHECK_FALSE(w.focusedElement().isValid());
    CHECK(b0.focus());
    CHECK(w.focusedElement() == b0);
    CHECK_FALSE(text.focus());                    // nothing to press on a label
    CHECK(w.focusedElement() == b0);
    CHECK_FALSE(Engine::WidgetElement{}.focus());
    w.hide();
    CHECK_FALSE(w.focusedElement().isValid());
    w.show();
    CHECK(w.focusedElement() == b0);

    // ── Enabled ── dimmed, and no click, key or focus.
    int clicks = 0;
    wm.setScriptEventSink([&](int, uint32_t, const char* event, const HorizonCode::Value&)
    { if (std::string(event) == "OnClicked") ++clicks; });
    const auto colourOfB0 = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        for (const UIRenderObject& o : out)
            if (o.position.x == 0.0f && o.position.y == 0.0f && o.size.x == 200.0f) return o.color;
        return glm::vec4(-1.0f);
    };
    CHECK(b0.isEnabled());
    clickAt(wm, 50.0f, 25.0f);
    CHECK(clicks == 1);
    const float usable = colourOfB0().r;
    REQUIRE(usable > 0.0f);
    b0.setEnabled(false);
    CHECK_FALSE(b0.isEnabled());
    CHECK(colourOfB0().r == doctest::Approx(usable * HE::kUIDisabledDim));
    clickAt(wm, 50.0f, 25.0f);
    CHECK_FALSE(wm.activateFocused());
    CHECK(clicks == 1);
    CHECK(b1.focus());
    CHECK_FALSE(b0.focus());
    b0.setEnabled(true);
    clickAt(wm, 50.0f, 25.0f);
    CHECK(clicks == 2);

    // ── A dialog above holds the input ── the page behind cannot take it.
    const Engine::Widget dialog = Engine::UI::Widget::create("mem://w.hasset");
    dialog.showModal();
    CHECK_FALSE(b0.focus());
    CHECK(dialog.element("B0").focus());
    CHECK(dialog.focusedElement() == dialog.element("B0"));
    CHECK_FALSE(w.focusedElement().isValid());    // one keyboard, one place
    dialog.destroy();

    // ── Opacity ── clamped, and a fade under way does not write over it.
    CHECK(b0.opacity() == doctest::Approx(1.0f));
    REQUIRE(b0.animate(Engine::UI::WidgetProperty::RenderOpacity, 0.0f, 1.0f));
    b0.setOpacity(0.5f);
    wm.tick(0.5f);
    CHECK(b0.opacity() == doctest::Approx(0.5f));
    CHECK(colourOfB0().a == doctest::Approx(0.5f));
    b0.setOpacity(3.0f);
    CHECK(b0.opacity() == doctest::Approx(1.0f));

    // ── Picture, material, font ── only where there is a slot for one.
    CHECK(pic.setImage("mem://tex/red.hasset"));
    CHECK(drawsWith(wm, &UIRenderObject::textureAssetId, red));
    CHECK(pic.setMaterial("mem://mats/glass.hasset"));
    CHECK(drawsWith(wm, &UIRenderObject::materialAssetId, glass));
    CHECK(pic.setMaterial(""));
    CHECK_FALSE(pic.setImage("mem://tex/none.hasset"));   // the old picture stays
    CHECK(drawsWith(wm, &UIRenderObject::textureAssetId, red));
    CHECK(pic.setImage(""));
    CHECK_FALSE(drawsWith(wm, &UIRenderObject::textureAssetId, red));
    CHECK_FALSE(text.setImage("mem://tex/red.hasset"));
    CHECK_FALSE(text.setMaterial("mem://mats/glass.hasset"));
    CHECK(wm.tree(wid)->find(label)->texture.empty());
    CHECK_FALSE(text.setFont("mem://fonts/none.hasset"));
    CHECK(wm.tree(wid)->find(label)->font.empty());
    CHECK(text.setFont(""));
    CHECK_FALSE(b0.setFont(""));                  // the caption is an element of its own
    // An asset that loads but is another kind of thing changes nothing either.
    REQUIRE(pic.setImage("mem://tex/red.hasset"));
    CHECK_FALSE(pic.setImage("mem://mats/glass.hasset"));
    CHECK_FALSE(pic.setMaterial("mem://tex/red.hasset"));
    CHECK_FALSE(text.setFont("mem://tex/red.hasset"));
    CHECK(drawsWith(wm, &UIRenderObject::textureAssetId, red));
    CHECK(wm.tree(wid)->find(label)->font.empty());
    {
        std::ifstream ttf(std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf", std::ios::binary);
        FontAsset font;
        font.type = HE::AssetType::Font; font.name = "label_font"; font.path = "label_font.hasset"; font.size = 32;
        font.fontData.assign(std::istreambuf_iterator<char>(ttf), std::istreambuf_iterator<char>());
        REQUIRE_FALSE(font.fontData.empty());
        REQUIRE(cm.saveAsset(font));
    }
    REQUIRE(wm.tree(wid)->find(label)->fontAtlasKey == 0);
    CHECK(text.setFont("label_font.hasset"));
    CHECK(wm.tree(wid)->find(label)->fontAtlasKey != 0);
    CHECK(text.setFont(""));
    CHECK(wm.tree(wid)->find(label)->fontAtlasKey == 0);

    // A handle to nothing is harmless.
    const Engine::WidgetElement none;
    none.setEnabled(true); none.setOpacity(1.0f);
    CHECK_FALSE(none.isEnabled());
    CHECK_FALSE(none.setImage("mem://tex/red.hasset"));
}

TEST_CASE("Text: shadow and outline sit behind the letters, however the label draws, and are saved only once touched")
{
    enum Way { Plain, Rich, Selectable };
    for (const Way way : { Plain, Rich, Selectable })
    {
        INFO("way " << static_cast<int>(way));
        HE::UIText t;
        t.text = "Hi";
        t.color = { 1.0f, 1.0f, 1.0f, 0.5f };
        t.richText   = way == Rich;
        t.selectable = way == Selectable;
        const auto draw = [&]
        {
            std::vector<UIRenderObject> out;
            // Twice the canvas' size on screen, so canvas units show as doubled.
            t.render({ 10.0f, 10.0f, 200.0f, 60.0f }, HE::UIElementRenderState{}, HE::UUID{}, 2.0f, out);
            return out;
        };
        const std::vector<UIRenderObject> bare = draw();
        REQUIRE(bare.size() == 2);

        t.setPropAny("Text Shadow", HE::UIPropValue::ofBool(true));
        t.setPropAny("Text Shadow Offset", HE::UIPropValue::ofVec2({ 3.0f, 1.0f }));
        t.setPropAny("Text Shadow Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 0.5f }));
        std::vector<UIRenderObject> out = draw();
        REQUIRE(out.size() == 4);
        CHECK(out[0].position.x == doctest::Approx(bare[0].position.x + 6.0f));
        CHECK(out[0].position.y == doctest::Approx(bare[0].position.y + 2.0f));
        CHECK(out[0].color == glm::vec4(1.0f, 0.0f, 0.0f, 0.25f));   // fades with the letters
        CHECK(out[2].position == bare[0].position);                  // the letters, last
        CHECK(out[3].color == bare[1].color);

        t.setPropAny("Outline Width", HE::UIPropValue::ofFloat(1.0f));
        CHECK(draw().size() == 2 + 2 + 8 * 2);
        t.setPropAny("Text Shadow", HE::UIPropValue::ofBool(false));
        out = draw();
        REQUIRE(out.size() == 8 * 2 + 2);
        CHECK(out[0].position.x == doctest::Approx(bare[0].position.x - 2.0f));
        CHECK(out[16].position == bare[0].position);
    }

    HE::UIWidgetTree tree;
    const int id = tree.add(HE::UIWidgetType::Text);
    const std::string untouched = HE::uiWidgetTreeToJson(tree);
    CHECK(untouched.find("textShadow") == std::string::npos);
    CHECK(untouched.find("outline") == std::string::npos);
    {
        // A widget saved before the fields existed: it loads without either effect.
        HE::UIWidgetTree old;
        REQUIRE(HE::uiWidgetTreeFromJson(untouched, old));
        const auto& o = static_cast<const HE::UIText&>(*old.find(id));
        CHECK_FALSE(o.textShadow);
        CHECK(o.textShadowOffset == glm::vec2(2.0f, 2.0f));
        CHECK(o.textShadowColor == glm::vec4(0.0f, 0.0f, 0.0f, 0.6f));
        CHECK(o.outlineWidth == 0.0f);
        CHECK(o.outlineColor == glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
    }
    auto& t = static_cast<HE::UIText&>(*tree.find(id));
    t.textShadow = true;
    t.textShadowOffset = { -1.0f, 4.0f };
    t.textShadowColor = { 0.1f, 0.2f, 0.3f, 0.4f };
    t.outlineWidth = 1.5f;
    t.outlineColor = { 0.5f, 0.6f, 0.7f, 0.8f };
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(tree), back));
    const auto& r = static_cast<const HE::UIText&>(*back.find(id));
    CHECK(r.textShadow);
    CHECK(r.textShadowOffset == t.textShadowOffset);
    CHECK(r.textShadowColor == t.textShadowColor);
    CHECK(r.outlineWidth == t.outlineWidth);
    CHECK(r.outlineColor == t.outlineColor);
}

TEST_CASE("Variable bindings: a bound property follows the graph's variable every tick, with no node")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int label = t.add(HE::UIWidgetType::Text);
    const int bar   = t.add(HE::UIWidgetType::ProgressBar);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString("authored"));
    t.find(label)->setVarBinding("Text", "Score");
    t.find(label)->setVarBinding("Color", "Tint");
    t.find(bar)->setVarBinding("Value", "Health");
    t.find(bar)->setVarBinding("Visible", "Score");      // a number is not a switch: ignored
    // Nothing bound, nothing in the file; bound, it comes back.
    {
        HE::UIWidgetTree plain; plain.add(HE::UIWidgetType::Text);
        CHECK(HE::uiWidgetTreeToJson(plain).find("varBindings") == std::string::npos);
        HE::UIWidgetTree back;
        REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
        CHECK(back.find(label)->varBindingFor("Text") == "Score");
        CHECK(back.find(bar)->varBindingFor("Value") == "Health");
        back.find(bar)->setVarBinding("Value", "");
        CHECK(back.find(bar)->varBindingFor("Value").empty());
    }
    HorizonCode::Graph g;
    auto var = [&](const char* name, PinType type)
    { HorizonCode::Variable v; v.name = name; v.type = type; g.variables.push_back(v); };
    var("Score", PinType::Int); var("Health", PinType::Float); var("Tint", PinType::Color);
    registerWidget(cm, t, &g);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);
    auto text = [&] { return wm.tree(id)->find(label)->getProp("Text").s; };

    // Until the first tick it shows what was authored.
    CHECK(text() == "authored");
    HorizonCode::Value score; score.type = PinType::Int; score.i = 12;
    HorizonCode::Value health; health.type = PinType::Float; health.f = 0.25f;
    HorizonCode::Value tint; tint.type = PinType::Color; tint.col = { 1.0f, 0.0f, 0.0f, 1.0f };
    rt.setVariable(inst, "Score", score);
    rt.setVariable(inst, "Health", health);
    rt.setVariable(inst, "Tint", tint);
    wm.tick(0.016f);
    CHECK(text() == "12");                                // a whole number, no tail
    CHECK(wm.tree(id)->find(bar)->getProp("Value").f == doctest::Approx(0.25f));
    CHECK(wm.tree(id)->find(label)->getProp("Color").col == glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));
    CHECK(wm.tree(id)->find(bar)->visible);

    score.i = 13;
    rt.setVariable(inst, "Score", score);
    wm.tick(0.016f);
    CHECK(text() == "13");

    // What goes with what.
    HE::UIPropValue out;
    HorizonCode::Value f; f.type = PinType::Float; f.f = 1.5f;
    CHECK(uiPropFromScriptValue(f, HE::UIPropType::String, out));
    CHECK(out.s == "1.5");
    CHECK(uiPropFromScriptValue(f, HE::UIPropType::Int, out));
    CHECK(out.i == 2);
    CHECK_FALSE(uiPropFromScriptValue(f, HE::UIPropType::Bool, out));
    CHECK_FALSE(uiPropFromScriptValue(f, HE::UIPropType::Color, out));
    f.isArray = true;
    CHECK_FALSE(uiPropFromScriptValue(f, HE::UIPropType::Float, out));
}

TEST_CASE("SafeArea: its children stay out of the device's insets and the Overscan, the larger winning per edge")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int safe = t.add(HE::UIWidgetType::SafeArea);
    const int fill = t.add(HE::UIWidgetType::Panel);
    const glm::vec4 red(1.0f, 0.0f, 0.0f, 1.0f);
    {
        HE::UIElement& p = *t.find(fill);
        p.parentId = safe;
        p.anchorMinX = p.anchorMinY = 0.0f; p.anchorMaxX = p.anchorMaxY = 1.0f;
        p.posX = p.posY = p.sizeX = p.sizeY = 0.0f;
        p.setProp("Color", HE::UIPropValue::ofColor(red));
    }
    // With nothing cut off it is its parent, and nothing of it is in the file.
    CHECK(HE::uiWidgetTreeToJson(t).find("overscan") == std::string::npos);
    {
        const HE::UIWidgetRect r = HE::uiElementRect(t, *t.find(fill));
        CHECK(r.x == doctest::Approx(0.0f));
        CHECK(r.w == doctest::Approx(400.0f));
    }
    // Overscan alone works without any device (the designer): 10 % a side.
    t.find(safe)->setProp("Overscan", HE::UIPropValue::ofFloat(10.0f));
    {
        const HE::UIWidgetRect r = HE::uiElementRect(t, *t.find(fill));
        CHECK(r.x == doctest::Approx(40.0f));
        CHECK(r.y == doctest::Approx(20.0f));
        CHECK(r.w == doctest::Approx(320.0f));
        CHECK(r.h == doctest::Approx(160.0f));
    }
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.find(safe)->getProp("Overscan").f == doctest::Approx(10.0f));
    registerWidget(cm, t);

    // On a device: a 60 px notch on the left beats the 40 of the overscan,
    // a 5 px bar at the bottom loses to its 20.
    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    wm.setSafeInsets(60.0f, 0.0f, 0.0f, 5.0f);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 200.0f, out);
    const UIRenderObject* q = nullptr;
    for (const UIRenderObject& o : out) if (o.type == 0 && o.color == red) q = &o;
    REQUIRE(q != nullptr);
    CHECK(q->position.x == doctest::Approx(60.0f));
    CHECK(q->position.y == doctest::Approx(20.0f));
    CHECK(q->size.x == doctest::Approx(300.0f));
    CHECK(q->size.y == doctest::Approx(160.0f));

    // The insets are PIXELS: on a screen twice the canvas a 100 px notch is
    // 50 canvas units (more than the overscan's 40) and lands at pixel 100.
    wm.setSafeInsets(100.0f, 0.0f, 0.0f, 0.0f);
    out.clear();
    wm.extract(800.0f, 400.0f, out);
    q = nullptr;
    for (const UIRenderObject& o : out) if (o.type == 0 && o.color == red) q = &o;
    REQUIRE(q != nullptr);
    CHECK(q->position.x == doctest::Approx(100.0f));
    CHECK(q->position.y == doctest::Approx(40.0f));
}

TEST_CASE("InputGlyph: the keycap carries what the source answers for its action, the action's name without one")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int g = t.add(HE::UIWidgetType::InputGlyph);
    const glm::vec4 cap(0.0f, 1.0f, 0.0f, 1.0f);
    t.find(g)->setProp("Input Action", HE::UIPropValue::ofString("Input/Jump.hasset"));
    t.find(g)->setProp("Color", HE::UIPropValue::ofColor(cap));
    registerWidget(cm, t);

    // The file holds the action, never what was last shown.
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    const auto* saved = dynamic_cast<const HE::UIInputGlyph*>(back.find(g));
    REQUIRE(saved != nullptr);
    CHECK(saved->inputAction == "Input/Jump.hasset");
    CHECK(saved->actionName() == "Jump");
    CHECK(HE::UIInputGlyph().label() == "?");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto live = [&] { return dynamic_cast<const HE::UIInputGlyph*>(wm.tree(id)->find(g)); };
    auto capWidth = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        for (const UIRenderObject& o : out) if (o.type == 0 && o.color == cap) return o.size.x;
        return -1.0f;
    };
    // Nobody to ask: the action's name, so the keycap is never empty.
    wm.tick(0.0f);
    CHECK(live()->label() == "Jump");

    std::string asked, answer = "E";
    wm.setInputGlyphSource([&](const std::string& a) { asked = a; return answer; });
    wm.tick(0.0f);
    CHECK(asked == "Jump");
    CHECK(live()->label() == "E");
    const float one = capWidth();
    CHECK(one > 0.0f);
    // A single letter sits in a square.
    CHECK(one == doctest::Approx(live()->sizeY));

    // The player picks up the pad: the next tick shows it, and the keycap grows.
    answer = "Left Shoulder";
    wm.tick(0.0f);
    CHECK(live()->label() == "Left Shoulder");
    CHECK(capWidth() > one * 2.0f);

    // An action nothing is bound to falls back to its name.
    answer.clear();
    wm.tick(0.0f);
    CHECK(live()->label() == "Jump");
}

TEST_CASE("ContextMenu: a right-click on its parent opens it at the pointer, a pick fires every time")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(label)->hitTestable = false;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 400.0f;
    }
    const int menu = t.add(HE::UIWidgetType::ContextMenu);
    {
        HE::UIElement& e = *t.find(menu);
        e.parentId = panel; e.name = "Menu";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.sizeX = 100.0f;
        HE::UIPropValue opts; opts.type = HE::UIPropType::StringList; opts.list = { "Cut", "Copy", "Paste" };
        e.setProp("Options", opts);
        e.setProp("Row Height", HE::UIPropValue::ofFloat(30.0f));
    }

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnSelectionChanged"; ev.elem = menu;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "PICK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto live = [&] { return dynamic_cast<const HE::UIContextMenu*>(wm.tree(id)->find(menu)); };
    auto text = [&] { return wm.tree(id)->find(label)->getProp("Text").s; };
    auto clearText = [&] {
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(label)->setProp("Text", HE::UIPropValue::ofString("")); };
    auto rightClick = [&](float x, float y) {
        wm.processPointer(400.0f, 400.0f, x, y, false, true, /*secondary=*/true);
        wm.processPointer(400.0f, 400.0f, x, y, false, true, false); };
    // The card: the first quad the open list draws.
    auto card = [&] {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        UIRenderObject found{};
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.size.x == doctest::Approx(100.0f) && o.size.y == doctest::Approx(90.0f)) found = o;
        return found; };

    // Closed, it is not there: nothing drawn, and a left click opens nothing.
    CHECK(card().size.x == 0.0f);
    clickAt(wm, 200.0f, 200.0f);
    CHECK_FALSE(live()->open);

    // The right button, released: the card hangs from the pointer and STAYS.
    rightClick(200.0f, 200.0f);
    REQUIRE(live()->open);
    CHECK(card().position.x == doctest::Approx(200.0f));
    CHECK(card().position.y == doctest::Approx(200.0f));
    wm.processPointer(400.0f, 400.0f, 210.0f, 245.0f, false, true);   // moved onto the second row
    CHECK(live()->hoverIndex == 1);
    clickAt(wm, 210.0f, 245.0f);
    CHECK_FALSE(live()->open);
    CHECK(text() == "PICK");
    CHECK(live()->selectedIndex == -1);          // a menu keeps no selection…

    // …so the same entry again is a second command.
    clearText();
    rightClick(200.0f, 200.0f);
    clickAt(wm, 210.0f, 245.0f);
    CHECK(text() == "PICK");

    // A click beside the card closes it and picks nothing.
    clearText();
    rightClick(200.0f, 200.0f);
    clickAt(wm, 50.0f, 50.0f);
    CHECK_FALSE(live()->open);
    CHECK(text().empty());

    // Near the bottom right corner it grows the other way and stays on screen.
    rightClick(380.0f, 380.0f);
    REQUIRE(live()->open);
    CHECK(card().position.x == doctest::Approx(280.0f));
    CHECK(card().position.y == doctest::Approx(290.0f));
    // Enter takes what the arrows walked to.
    using Nav = WidgetManager::NavDir;
    wm.navigate(Nav::Down, 400.0f, 400.0f);
    wm.navigate(Nav::Down, 400.0f, 400.0f);
    CHECK(live()->hoverIndex == 1);
    CHECK(wm.activateFocused());
    CHECK_FALSE(live()->open);
    CHECK(text() == "PICK");

    // A graph opens it by name, at the pointer; with the switch off, only a graph does.
    CHECK(wm.openContextMenu(id, "Menu"));
    CHECK_FALSE(wm.openContextMenu(id, "Menu"));   // open already
    clickAt(wm, 50.0f, 50.0f);
    CHECK_FALSE(wm.openContextMenu(id, "Nope"));
    const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(menu)->setProp("Open On Right Click", HE::UIPropValue::ofBool(false));
    rightClick(200.0f, 200.0f);
    CHECK_FALSE(live()->open);
}

TEST_CASE("Tooltip: the wait is the feature, and waiting is a redraw")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 60.0f;
        e.tooltip = "Saves the document";
    }
    // A caption ON the button, hit-testable, so the walk upwards is exercised:
    // the pointer lands on the label and the tooltip belongs to the button.
    const int cap = t.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *t.find(cap);
        e.parentId = btn;
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
        e.setProp("Text", HE::UIPropValue::ofString("Save"));
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    auto glyphsNow = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        return countGlyphs(out);
    };

    // Hover the caption. Nothing yet: a hint that appears the moment the pointer
    // crosses a button is a hint in the way of using it.
    wm.processPointer(400.0f, 400.0f, 100.0f, 30.0f, false, true);
    const int bare = glyphsNow();
    wm.tick(0.2f);
    CHECK(glyphsNow() == bare);

    // Past the delay it appears — and the frame it appears in must be a frame
    // the application knows to draw. An event-driven app redraws on CHANGE, and
    // the change here is time passing, which nothing but the tick reports.
    wm.consumeVisualDirty();
    wm.tick(0.4f);
    CHECK(wm.consumeVisualDirty());
    CHECK(glyphsNow() > bare);

    // Still hovering, nothing moving: nothing to redraw.
    wm.processPointer(400.0f, 400.0f, 100.0f, 30.0f, false, true);
    wm.consumeVisualDirty();
    wm.tick(0.4f);
    CHECK_FALSE(wm.consumeVisualDirty());

    // Off the button: gone again, and that too is a change.
    wm.processPointer(400.0f, 400.0f, 350.0f, 350.0f, false, true);
    CHECK(wm.consumeVisualDirty());
    wm.tick(1.0f);
    CHECK(glyphsNow() == bare);
}

TEST_CASE("Right-click is its own event, and reaches the element that listens")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(label)->hitTestable = false;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 400.0f;
    }
    // Something ON the panel that takes the hit, so the walk upwards matters.
    const int inner = t.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *t.find(inner);
        e.parentId = panel;
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
        e.setProp("Text", HE::UIPropValue::ofString("x"));
    }

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnRightClicked"; ev.elem = panel;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "MENU";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // A LEFT click is not a right click, however many of them there are.
    clickAt(wm, 200.0f, 200.0f);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s.empty());

    // The right button, landing on the inner text and bubbling to the panel that
    // listens for it.
    wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, false, true, /*secondary=*/true);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s == "MENU");

    // Held, not pressed again: one menu per press, not one per frame.
    {
        HE::UIWidgetTree* live = const_cast<HE::UIWidgetTree*>(wm.tree(id));
        live->find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    }
    wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, false, true, true);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s.empty());
}

// From a real project (AppTest/RootWidget.hasset): two buttons in a vertical
// box, each with a Text child anchored middle-left, authored identically — and
// the second one drawn hard against the top of its button. The two labels
// differed in exactly one byte: the second ended in a newline.
//
// An empty last line is half a two-line block's height, so centring puts the
// visible line in the upper half. Pressing Enter in the Text box to mean "done"
// is how one gets there — and the designer showed it correctly because ImGui
// drops a trailing break, which made the designer disagree with the engine.
TEST_CASE("A label's trailing newline does not push it to the top")
{
    HE::UITextLayout opts; opts.alignV = 1;
    const glm::vec2 plain = HE::measureUIText("Option 2",   20.0f, 0.0f, opts);
    const glm::vec2 tail  = HE::measureUIText("Option 2\n", 20.0f, 0.0f, opts);
    CHECK(tail.y == doctest::Approx(plain.y));
    CHECK(tail.x == doctest::Approx(plain.x));

    // …and a deliberate blank line still counts, so this is not "newlines are
    // ignored" — exactly one trailing one is.
    const glm::vec2 two = HE::measureUIText("a\nb", 20.0f, 0.0f, opts);
    CHECK(two.y > plain.y);
    const glm::vec2 gap = HE::measureUIText("a\n\n", 20.0f, 0.0f, opts);
    CHECK(gap.y == doctest::Approx(two.y));
    // An empty label is still one (empty) line, not none.
    CHECK(HE::measureUIText("", 20.0f, 0.0f, opts).y == doctest::Approx(plain.y));

    // The whole point, in the terms the bug was reported in: the same label with
    // and without the stray break lands in the same place inside a 48-unit
    // button, and that place is the middle.
    for (const char* text : { "Option 2", "Option 2\n" })
    {
        std::vector<UIRenderObject> out;
        HE::emitUITextGlyphs(HE::sharedUIFont(), 0, text, { 0.0f, 0.0f }, { 180.0f, 48.0f },
                             20.0f, glm::vec4(1.0f), 0, opts, out);
        REQUIRE_FALSE(out.empty());
        float top = 1e9f;
        for (const UIRenderObject& ro : out) top = std::min(top, ro.position.y);
        INFO("text := ", text);
        CHECK(top > 10.0f);      // not jammed against the top edge
        CHECK(top < 24.0f);
    }
}

// ── The open list at three roundings, looked at ──────────────────────────────
// Reported from a running app: with a heavily rounded ComboBox the list looked
// wrong and the option text hung out over the left curve. Two causes, one
// assumption — the list copied the box's rounding verbatim, and the text inset
// was a fixed number. This renders the whole thing through the real extract path
// and rasterizes it, because "does it look right" is a question about an image.
TEST_CASE("ComboBox: the open list survives a pill-shaped box")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 640.0f; t.canvasHeight = 300.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // The third asks for MORE rounding than half a row — the case the clamp
    // exists for, and the one an author reaches by typing a big number or by
    // binding the radius to a theme's Large step.
    const float radii[3] = { 4.0f, 12.0f, 40.0f };   // subtle, round, over the top
    int combo[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        combo[i] = t.add(HE::UIWidgetType::ComboBox);
        auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(combo[i]));
        HE::uiSetAnchorPreset(*cb, 0); cb->pivotX = cb->pivotY = 0.0f;
        cb->posX = 20.0f + 210.0f * i; cb->posY = 20.0f;
        cb->sizeX = 190.0f; cb->sizeY = 44.0f;
        cb->cornerRadius = glm::vec4(radii[i]);
        cb->options = { "Option A", "Option B", "Option C" };
        // The LAST one is picked and the FIRST is hovered below, so the sheet
        // shows both ends of the card — where a row's corners have to follow the
        // card's or it pokes out of it.
        cb->selectedIndex = 2;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(640.0f, 300.0f, out);
    // Open the pill-shaped one and hover its middle row.
    clickAt(wm, 20.0f + 420.0f + 90.0f, 40.0f);
    {
        const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo[2]));
        REQUIRE(cb->open);
    }
    wm.processPointer(640.0f, 300.0f, 20.0f + 420.0f + 90.0f, 20.0f + 44.0f + 4.0f + 22.0f,
                      false, true);

    out.clear();
    wm.extract(640.0f, 300.0f, out);

    // The two claims that are not a matter of taste.
    const auto* cb = dynamic_cast<const HE::UIComboBox*>(wm.tree(id)->find(combo[2]));
    REQUIRE(cb);
    // 1. The card is never rounder than half a row, whatever the box asked for.
    const float rowH = cb->optionHeight();
    const float rad  = HE::UIComboBox::listRadius(cb->maxCornerRadius(), rowH, rowH * 3.0f);
    CHECK(rad == doctest::Approx(rowH * 0.5f));
    CHECK(rad < cb->maxCornerRadius());          // it really was cut down
    // 2. The text starts clear of that curve rather than at a fixed inset.
    CHECK(HE::UIComboBox::contentInset(rad, rowH) > 6.0f);
    CHECK(HE::UIComboBox::contentInset(0.0f, rowH) == doctest::Approx(6.0f));
    // 3. …and stops where the rounding stops: a radius past half the box's
    //    height changes neither the shape nor where the text begins.
    CHECK(HE::UIComboBox::contentInset(500.0f, 40.0f)
          == doctest::Approx(HE::UIComboBox::contentInset(20.0f, 40.0f)));
    {
        HE::UIComboBox box;
        box.sizeX = 200.0f; box.sizeY = 40.0f;
        auto firstGlyphX = [&](float radius, int alignH)
        {
            box.cornerRadius = glm::vec4(radius);
            box.alignH = alignH;
            std::vector<UIRenderObject> q;
            box.render({ 0.0f, 0.0f, 200.0f, 40.0f }, {}, {}, 1.0f, q);
            REQUIRE(q.size() > 2);
            return q[1].position.x;   // q[0] is the box
        };
        CHECK(firstGlyphX(20.0f, 0) == doctest::Approx(firstGlyphX(500.0f, 0)));
        // Align H moves the text: centred starts further right than left.
        CHECK(firstGlyphX(4.0f, 1) > firstGlyphX(4.0f, 0) + 10.0f);
        CHECK(firstGlyphX(4.0f, 2) > firstGlyphX(4.0f, 1) + 10.0f);
        // Saved only when it is not the default, and read back.
        box.alignH = 2; box.alignV = 0;
        nlohmann::json j; box.writeJson(j);
        HE::UIComboBox back; back.readJson(j);
        CHECK(back.alignH == 2);
        CHECK(back.alignV == 0);
        nlohmann::json plain; HE::UIComboBox{}.writeJson(plain);
        CHECK_FALSE(plain.contains("alignH"));
        HE::UIComboBox old; old.readJson(plain);   // a file from before the property
        CHECK(old.alignH == 0);
        CHECK(old.alignV == 1);
    }

    HE::sw::Image img;
    img.resize(640, 300);
    img.clear(24, 26, 32, 255);
    HE::sw::draw(img, out);
    const std::filesystem::path shot =
        std::filesystem::temp_directory_path() / "he_combo_rounding.ppm";
    if (FILE* f = std::fopen(shot.string().c_str(), "wb"))
    {
        std::fprintf(f, "P6\n%d %d\n255\n", img.width, img.height);
        for (std::size_t i = 0; i + 3 < img.rgba.size(); i += 4)
            std::fwrite(&img.rgba[i], 1, 3, f);
        std::fclose(f);
        MESSAGE("rounding sheet written to " << shot.string());
    }
}

// ═══ WrapBox (docs/he-apps-plan.md B3) ═══════════════════════════════════════
// A row until it cannot be one. The assertions are all about the BREAK: where it
// happens, what it costs in height, and what it does when a child disappears.

namespace
{
    // A wrap box `w` wide with `n` children of the given size, in a canvas that
    // does not scale. Returns the tree plus the child ids in order.
    struct WrapCase { HE::UIWidgetTree t; int box = 0; std::vector<int> kids; };
    WrapCase makeWrap(float boxW, float boxH, int n, float kidW, float kidH,
                      float spacing = 10.0f, float lineSpacing = 20.0f,
                      float padding = 0.0f)
    {
        WrapCase c;
        c.t.canvasWidth = 800.0f; c.t.canvasHeight = 600.0f;
        c.t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        c.box = c.t.add(HE::UIWidgetType::WrapBox);
        {
            auto* wb = dynamic_cast<HE::UIWrapBox*>(c.t.find(c.box));
            HE::uiSetAnchorPreset(*wb, 0); wb->pivotX = wb->pivotY = 0.0f;
            wb->posX = 0.0f; wb->posY = 0.0f; wb->sizeX = boxW; wb->sizeY = boxH;
            wb->spacing = spacing; wb->lineSpacing = lineSpacing; wb->padding = padding;
        }
        for (int i = 0; i < n; ++i)
        {
            const int k = c.t.add(HE::UIWidgetType::Panel);
            c.t.find(k)->parentId = c.box;
            c.t.find(k)->sizeX = kidW; c.t.find(k)->sizeY = kidH;
            c.kids.push_back(k);
        }
        return c;
    }
}

TEST_CASE("WrapBox: it breaks when the next child would not fit")
{
    // 320 wide, children 100 wide with a 10 gap: they sit at 0, 110 and 220,
    // the third ending exactly on the edge. The fourth would end at 330 and
    // goes to the next line.
    WrapCase c = makeWrap(320.0f, 400.0f, 5, 100.0f, 40.0f);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };

    CHECK(rect(0).x == doctest::Approx(0.0f));
    CHECK(rect(1).x == doctest::Approx(110.0f));
    CHECK(rect(2).x == doctest::Approx(220.0f));
    // All three on the first line…
    CHECK(rect(0).y == doctest::Approx(0.0f));
    CHECK(rect(2).y == doctest::Approx(0.0f));
    // …and the fourth starts a new one, at the line's height plus the LINE gap
    // (20), not the item gap (10). Two numbers because a row of chips wants
    // tighter spacing sideways than downwards.
    CHECK(rect(3).x == doctest::Approx(0.0f));
    CHECK(rect(3).y == doctest::Approx(60.0f));
    CHECK(rect(4).x == doctest::Approx(110.0f));
    CHECK(rect(4).y == doctest::Approx(60.0f));
    // Every child keeps its own size on BOTH axes — that is the difference to a
    // stacked box, where the cross axis belongs to the box.
    CHECK(rect(0).w == doctest::Approx(100.0f));
    CHECK(rect(0).h == doctest::Approx(40.0f));
}

TEST_CASE("WrapBox: a line is as tall as its own tallest child")
{
    WrapCase c = makeWrap(300.0f, 400.0f, 4, 100.0f, 40.0f);
    // One tall child on the FIRST line only.
    c.t.find(c.kids[1])->sizeY = 90.0f;
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    // The fourth child drops below the tall one, not below a 40-tall line.
    CHECK(rect(3).y == doctest::Approx(110.0f));

    // Move the tall one to the second line instead: the first line is short
    // again, so the break comes earlier. A single tall child must not push every
    // other line apart as well — that is what "as tall as ITS OWN line" means.
    c.t.find(c.kids[1])->sizeY = 40.0f;
    c.t.find(c.kids[3])->sizeY = 90.0f;
    CHECK(rect(3).y == doctest::Approx(60.0f));
}

TEST_CASE("WrapBox: a slot's margins run along the line, and VAlign pins within it")
{
    // 320 wide, children 100 wide: three fit. Give the first 10 on each side
    // and the third no longer does — the slot is the child plus its margins.
    WrapCase c = makeWrap(320.0f, 400.0f, 4, 100.0f, 40.0f);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    HE::UIElement& a = *c.t.find(c.kids[0]);
    a.slotPadLeft = a.slotPadRight = 10.0f;
    CHECK(rect(0).x == doctest::Approx(10.0f));
    CHECK(rect(0).w == doctest::Approx(100.0f));
    CHECK(rect(1).x == doctest::Approx(130.0f));
    CHECK(rect(2).y  > 0.0f);                     // broke to the second line

    // On a 90-tall line a 40-tall child keeps its height (Fill means "your
    // own height, at the top" here — a tall neighbour must not stretch it) and
    // Bottom/Center pin it within the line.
    a.slotPadLeft = a.slotPadRight = 0.0f;
    c.t.find(c.kids[1])->sizeY = 90.0f;
    CHECK(rect(0).h == doctest::Approx(40.0f));
    CHECK(rect(0).y == doctest::Approx(0.0f));
    a.slotVAlign = HE::UISlotVAlign::Bottom;
    CHECK(rect(0).y == doctest::Approx(50.0f));
    CHECK(rect(0).h == doctest::Approx(40.0f));
    a.slotVAlign = HE::UISlotVAlign::Center;
    CHECK(rect(0).y == doctest::Approx(25.0f));
    // Margins on the line's axis are part of the line's height too.
    a.slotVAlign = HE::UISlotVAlign::Fill;
    a.slotPadTop = 60.0f;                          // 40 + 60 = 100 > 90
    CHECK(rect(0).y == doctest::Approx(60.0f));
    CHECK(rect(3).y == doctest::Approx(100.0f + 20.0f));
}

TEST_CASE("WrapBox: a hidden child closes the gap, like everywhere else")
{
    WrapCase c = makeWrap(320.0f, 400.0f, 4, 100.0f, 40.0f);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    REQUIRE(rect(3).y == doctest::Approx(60.0f));   // on the second line

    // Hide the first: everything moves up one slot and the fourth comes back
    // onto the first line. The box invariant, and the reason it is tested here
    // too: a wrap walk that counted invisible children would leave a hole.
    c.t.find(c.kids[0])->visible = false;
    CHECK(rect(1).x == doctest::Approx(0.0f));
    CHECK(rect(3).x == doctest::Approx(220.0f));
    CHECK(rect(3).y == doctest::Approx(0.0f));
}

TEST_CASE("WrapBox: a child wider than the box gets its own line, not an empty one")
{
    WrapCase c = makeWrap(300.0f, 400.0f, 3, 100.0f, 40.0f);
    c.t.find(c.kids[1])->sizeX = 500.0f;   // wider than the whole box
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    CHECK(rect(0).y == doctest::Approx(0.0f));
    // It breaks once (something was already on the line) and then does NOT break
    // again on itself — otherwise it would sit under an empty line.
    CHECK(rect(1).x == doctest::Approx(0.0f));
    CHECK(rect(1).y == doctest::Approx(60.0f));
    CHECK(rect(2).y == doctest::Approx(120.0f));
}

TEST_CASE("WrapBox: Size To Content measures the HEIGHT, never the width")
{
    WrapCase c = makeWrap(300.0f, 400.0f, 5, 100.0f, 40.0f, 10.0f, 20.0f, /*padding=*/8.0f);
    auto* wb = dynamic_cast<HE::UIWrapBox*>(c.t.find(c.box));
    REQUIRE(wb);
    wb->sizeToContent = true;

    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(c.t, 800.0f, 600.0f);
    HE::uiApplyAutoSize(c.t, &canvas);

    // 300 wide minus 8 padding on each side = 284 of room: two children per line
    // (100, 110, and 220 would exceed 284), so three lines for five children.
    // Height = 3*40 + 2*20 line gaps + 2*8 padding.
    CHECK(wb->sizeY == doctest::Approx(3 * 40.0f + 2 * 20.0f + 2 * 8.0f));
    // The width is what the children were wrapped AGAINST, so measuring it from
    // them would be the question answering itself. It stays as authored.
    CHECK(wb->sizeX == doctest::Approx(300.0f));
}

TEST_CASE("WrapBox: it round-trips, and an old asset is untouched")
{
    HE::UIWidgetTree t;
    const int box = t.add(HE::UIWidgetType::WrapBox);
    auto* wb = dynamic_cast<HE::UIWrapBox*>(t.find(box));
    REQUIRE(wb);
    wb->padding = 7.0f; wb->spacing = 3.0f; wb->lineSpacing = 11.0f;
    wb->sizeToContent = true; wb->minSizeY = 40.0f;

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    const auto* rb = dynamic_cast<const HE::UIWrapBox*>(r.find(box));
    REQUIRE(rb);
    CHECK(rb->padding == doctest::Approx(7.0f));
    CHECK(rb->spacing == doctest::Approx(3.0f));
    CHECK(rb->lineSpacing == doctest::Approx(11.0f));
    CHECK(rb->sizeToContent);
    CHECK(rb->minSizeY == doctest::Approx(40.0f));
    CHECK(rb->type() == HE::UIWidgetType::WrapBox);
}

// ═══ Grid (docs/he-apps-plan.md B3) ══════════════════════════════════════════
// The container a form is made of. Every assertion below is about a CELL: which
// one a child ends up in, how big it came out, and what happens when the answer
// is contested — a span in the way, a pinned neighbour, a hidden sibling.

namespace
{
    struct GridCase { HE::UIWidgetTree t; int grid = 0; std::vector<int> kids; };
    GridCase makeGrid(std::vector<std::string> cols, std::vector<std::string> rows,
                      int n, float w = 400.0f, float h = 300.0f,
                      float spacing = 0.0f, float rowSpacing = 0.0f)
    {
        GridCase c;
        c.t.canvasWidth = 800.0f; c.t.canvasHeight = 600.0f;
        c.t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        c.grid = c.t.add(HE::UIWidgetType::Grid);
        {
            auto* g = dynamic_cast<HE::UIGrid*>(c.t.find(c.grid));
            HE::uiSetAnchorPreset(*g, 0); g->pivotX = g->pivotY = 0.0f;
            g->posX = 0.0f; g->posY = 0.0f; g->sizeX = w; g->sizeY = h;
            g->padding = 0.0f; g->spacing = spacing; g->rowSpacing = rowSpacing;
            g->columns = std::move(cols); g->rows = std::move(rows);
            g->reparse();
        }
        for (int i = 0; i < n; ++i)
        {
            const int k = c.t.add(HE::UIWidgetType::Panel);
            c.t.find(k)->parentId = c.grid;
            c.t.find(k)->sizeX = 50.0f; c.t.find(k)->sizeY = 20.0f;
            c.kids.push_back(k);
        }
        return c;
    }
}

// The one that goes red if the dispatch is missing and children fall through to
// a box-ish path: in a grid the second child sits BESIDE the first, not below.
TEST_CASE("Grid: the second child is beside the first, not under it")
{
    GridCase c = makeGrid({ "*", "*" }, { "*" }, 2);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    CHECK(rect(0).x == doctest::Approx(0.0f));
    CHECK(rect(1).x == doctest::Approx(200.0f));
    CHECK(rect(0).y == doctest::Approx(rect(1).y));
}

TEST_CASE("Grid: the track grammar, including what it does with nonsense")
{
    using K = HE::UIGridTrack::Kind;
    CHECK(HE::uiParseGridTrack("120").kind == K::Fixed);
    CHECK(HE::uiParseGridTrack("120").value == doctest::Approx(120.0f));
    CHECK(HE::uiParseGridTrack("*").kind == K::Weight);
    CHECK(HE::uiParseGridTrack("*").value == doctest::Approx(1.0f));
    CHECK(HE::uiParseGridTrack("2*").value == doctest::Approx(2.0f));
    CHECK(HE::uiParseGridTrack("auto").kind == K::Auto);
    CHECK(HE::uiParseGridTrack("  Auto ").kind == K::Auto);   // trimmed, folded

    // Anything unreadable is ONE SHARE, never nothing. A track you can see and
    // fix beats one that collapsed and hid the typo — the same rule a theme role
    // that no longer resolves obeys.
    for (const char* junk : { "", "12px", "abc", "-5", "1.2.3", "**" })
    {
        INFO("token := ", junk);
        CHECK(HE::uiParseGridTrack(junk).kind == K::Weight);
        CHECK(HE::uiParseGridTrack(junk).value == doctest::Approx(1.0f));
    }
}

TEST_CASE("Grid: fixed, weighted and auto tracks, side by side")
{
    // 400 wide: a 100 fixed column, an auto column, and the rest.
    GridCase c = makeGrid({ "100", "auto", "*" }, { "*" }, 3);
    c.t.find(c.kids[1])->sizeX = 60.0f;      // the auto column's only occupant
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };

    CHECK(rect(0).x == doctest::Approx(0.0f));
    CHECK(rect(0).w == doctest::Approx(100.0f));
    CHECK(rect(1).x == doctest::Approx(100.0f));
    CHECK(rect(1).w == doctest::Approx(60.0f));      // as wide as what is in it
    CHECK(rect(2).x == doctest::Approx(160.0f));
    CHECK(rect(2).w == doctest::Approx(240.0f));     // whatever is left

    // Two shares against one: the weighted column takes twice as much.
    auto* g = dynamic_cast<HE::UIGrid*>(c.t.find(c.grid));
    g->columns = { "*", "2*" }; g->reparse();
    CHECK(rect(0).w == doctest::Approx(400.0f / 3.0f));
    CHECK(rect(1).w == doctest::Approx(800.0f / 3.0f));
}

TEST_CASE("Grid: the cell is the slot — margins come off it and alignment sits in it")
{
    // Two 200-wide columns, one 300-tall row; children 50x20.
    GridCase c = makeGrid({ "*", "*" }, { "*" }, 2);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    HE::UIElement& a = *c.t.find(c.kids[0]);
    HE::UIElement& b = *c.t.find(c.kids[1]);

    a.slotHAlign = HE::UISlotHAlign::Right; a.slotVAlign = HE::UISlotVAlign::Bottom;
    CHECK(rect(0).x == doctest::Approx(150.0f));
    CHECK(rect(0).y == doctest::Approx(280.0f));
    CHECK(rect(0).w == doctest::Approx(50.0f));
    CHECK(rect(0).h == doctest::Approx(20.0f));

    b.slotPadLeft = 10.0f; b.slotPadTop = 20.0f; b.slotPadRight = 30.0f; b.slotPadBottom = 40.0f;
    CHECK(rect(1).x == doctest::Approx(210.0f));
    CHECK(rect(1).y == doctest::Approx(20.0f));
    CHECK(rect(1).w == doctest::Approx(160.0f));
    CHECK(rect(1).h == doctest::Approx(240.0f));
    b.slotHAlign = HE::UISlotHAlign::Center;
    CHECK(rect(1).x == doctest::Approx(210.0f + (160.0f - 50.0f) * 0.5f));

    // An auto track is as wide as its occupant PLUS the occupant's margins:
    // the same sum a box charges along its axis.
    auto* g = dynamic_cast<HE::UIGrid*>(c.t.find(c.grid));
    g->columns = { "auto", "*" }; g->reparse();
    a.slotHAlign = HE::UISlotHAlign::Fill;
    b.slotHAlign = HE::UISlotHAlign::Fill;
    a.slotPadLeft = 5.0f; a.slotPadRight = 15.0f;
    CHECK(rect(0).w == doctest::Approx(50.0f));   // its own 50 inside a 70 track
    CHECK(rect(1).x == doctest::Approx(70.0f + 10.0f));
    CHECK(rect(1).w == doctest::Approx(330.0f - 10.0f - 30.0f));
}

TEST_CASE("Grid: a span takes the cells it covers, and the gap between them")
{
    GridCase c = makeGrid({ "100", "100" }, { "50", "50" }, 3,
                          400.0f, 300.0f, /*spacing=*/10.0f, /*rowSpacing=*/6.0f);
    c.t.find(c.kids[0])->gridColumnSpan = 2;
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };

    // Two 100 columns plus the 10 between them: a span of two is 210, not 200.
    CHECK(rect(0).w == doctest::Approx(210.0f));
    CHECK(rect(0).y == doctest::Approx(0.0f));
    // …and the next two children were pushed onto the second row by it.
    CHECK(rect(1).y == doctest::Approx(56.0f));
    CHECK(rect(1).x == doctest::Approx(0.0f));
    CHECK(rect(2).x == doctest::Approx(110.0f));
    CHECK(rect(2).y == doctest::Approx(56.0f));
}

TEST_CASE("Grid: a pinned child keeps its cell whoever else wants it")
{
    GridCase c = makeGrid({ "100", "100" }, { "50", "50" }, 3);
    // The LAST child names cell (0,0) — the one the first would otherwise take.
    c.t.find(c.kids[2])->gridColumn = 0;
    c.t.find(c.kids[2])->gridRow    = 0;
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };

    // Pinned children are placed FIRST, whatever their order in the tree.
    CHECK(rect(2).x == doctest::Approx(0.0f));
    CHECK(rect(2).y == doctest::Approx(0.0f));
    // The automatic ones step over the taken cell.
    CHECK(rect(0).x == doctest::Approx(100.0f));
    CHECK(rect(0).y == doctest::Approx(0.0f));
    CHECK(rect(1).x == doctest::Approx(0.0f));
    CHECK(rect(1).y == doctest::Approx(50.0f));
}

TEST_CASE("Grid: more children than declared rows grows more of the last one")
{
    // One declared row of 40. Five children in two columns need three rows, and
    // the two it did not declare are 40 as well — a settings form with twenty
    // rows must not have to declare twenty.
    GridCase c = makeGrid({ "*", "*" }, { "40" }, 5);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    CHECK(rect(0).y == doctest::Approx(0.0f));
    CHECK(rect(2).y == doctest::Approx(40.0f));
    CHECK(rect(4).y == doctest::Approx(80.0f));
    CHECK(rect(4).h == doctest::Approx(40.0f));
}

TEST_CASE("Grid: a hidden child gives its cell back")
{
    GridCase c = makeGrid({ "100", "100" }, { "50", "50" }, 3);
    auto rect = [&](int i){ return HE::uiElementRect(c.t, *c.t.find(c.kids[i])); };
    REQUIRE(rect(2).y == doctest::Approx(50.0f));     // third child, second row

    // Hiding the first moves everything up one cell — the box invariant, and it
    // has to hold here too or a form with an optional field leaves a hole.
    c.t.find(c.kids[0])->visible = false;
    CHECK(rect(1).x == doctest::Approx(0.0f));
    CHECK(rect(1).y == doctest::Approx(0.0f));
    CHECK(rect(2).x == doctest::Approx(100.0f));
    CHECK(rect(2).y == doctest::Approx(0.0f));
}

TEST_CASE("Grid: Size To Content adds up the tracks it can measure")
{
    GridCase c = makeGrid({ "100", "auto", "*" }, { "40", "30" }, 2,
                          400.0f, 300.0f, /*spacing=*/10.0f, /*rowSpacing=*/6.0f);
    auto* g = dynamic_cast<HE::UIGrid*>(c.t.find(c.grid));
    g->padding = 5.0f;
    g->sizeToContent = true;
    c.t.find(c.kids[1])->sizeX = 60.0f;      // fills the auto column

    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(c.t, 800.0f, 600.0f);
    HE::uiApplyAutoSize(c.t, &canvas);

    // 100 + 60 for the two measurable columns, two gaps of 10, padding twice.
    // The weighted column counts as NOTHING — a share of the leftover is what
    // this measurement is trying to produce, exactly as with a filling child.
    CHECK(g->sizeX == doctest::Approx(100.0f + 60.0f + 2 * 10.0f + 2 * 5.0f));
    CHECK(g->sizeY == doctest::Approx(40.0f + 30.0f + 6.0f + 2 * 5.0f));
}

TEST_CASE("Grid: it round-trips, and a cell-less element saves nothing extra")
{
    HE::UIWidgetTree t;
    const int grid = t.add(HE::UIWidgetType::Grid);
    {
        auto* g = dynamic_cast<HE::UIGrid*>(t.find(grid));
        g->columns = { "auto", "2*", "80" };
        g->rows = { "30" };
        g->rowSpacing = 9.0f;
        g->reparse();
    }
    const int pinned = t.add(HE::UIWidgetType::Panel);
    t.find(pinned)->parentId = grid;
    t.find(pinned)->gridColumn = 1; t.find(pinned)->gridRow = 2;
    t.find(pinned)->gridColumnSpan = 2;
    const int plain = t.add(HE::UIWidgetType::Panel);
    t.find(plain)->parentId = grid;

    const std::string json = HE::uiWidgetTreeToJson(t);
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(json, r));
    const auto* rg = dynamic_cast<const HE::UIGrid*>(r.find(grid));
    REQUIRE(rg);
    CHECK(rg->columns == std::vector<std::string>{ "auto", "2*", "80" });
    CHECK(rg->rowSpacing == doctest::Approx(9.0f));
    // The parsed tracks come back with them — a load that forgot to re-parse
    // would lay the grid out on the DEFAULT columns and look almost right.
    REQUIRE(rg->colTracks.size() == 3);
    CHECK(rg->colTracks[0].kind == HE::UIGridTrack::Kind::Auto);
    CHECK(rg->colTracks[1].value == doctest::Approx(2.0f));
    CHECK(rg->colTracks[2].kind == HE::UIGridTrack::Kind::Fixed);

    CHECK(r.find(pinned)->gridColumn == 1);
    CHECK(r.find(pinned)->gridRow == 2);
    CHECK(r.find(pinned)->gridColumnSpan == 2);
    CHECK(r.find(plain)->gridColumn == -1);
    CHECK(r.find(plain)->gridRowSpan == 1);
    // An element that names no cell writes no cell keys at all, so every widget
    // authored before grids existed saves byte-identical.
    CHECK(json.find("gridColSpan") != std::string::npos);   // the pinned one did
    CHECK(json.find("\"gridRowSpan\"") == std::string::npos);
}

// A cell IS the slot, exactly as a box's slot is: the child's own anchors and
// position are not consulted. One placement rule for every container, or an
// author has to learn which container reads which fields.
TEST_CASE("Grid: a cell is the slot, and anchors inside it are ignored")
{
    GridCase c = makeGrid({ "100", "100" }, { "50" }, 1);
    HE::UIElement& k = *c.t.find(c.kids[0]);
    HE::uiSetAnchorPreset(k, 10);          // middle-right, if it were consulted
    k.posX = 999.0f; k.posY = -999.0f;
    k.sizeX = 7.0f;  k.sizeY = 7.0f;

    const HE::UIWidgetRect r = HE::uiElementRect(c.t, k);
    CHECK(r.x == doctest::Approx(0.0f));
    CHECK(r.y == doctest::Approx(0.0f));
    CHECK(r.w == doctest::Approx(100.0f));
    CHECK(r.h == doctest::Approx(50.0f));
}

// ═══ Component parameters (D2) ═══════════════════════════════════════════════
// A WidgetRef grafts another asset in. Until now it grafted it EXACTLY as it was
// authored, which makes a component library a catalogue of screenshots: a form
// row with a baked-in label is one form row, not a form row.
//
// A parameter names one property of one element inside the component and gives
// that pair a name of its own. The host stores the NAME — which is the whole
// point, because it means the component may be rebuilt inside without breaking
// a single page that uses it.

namespace
{
    // A component with one knob: a label whose Text is exposed as "Label".
    HE::UIWidgetTree labelledRow(const char* authoredText = "Default")
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 200.0f; t.canvasHeight = 40.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int txt = t.add(HE::UIWidgetType::Text);
        HE::UIElement& e = *t.find(txt);
        e.name = "Caption";
        e.setProp("Text", HE::UIPropValue::ofString(authoredText));
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);

        HE::UIWidgetParam p;
        p.name = "Label"; p.elementId = txt; p.property = "Text";
        p.help = "What the row says.";
        t.params.push_back(p);
        return t;
    }

    // How many glyphs were drawn between two heights. The live tree is the
    // manager's own business (Instance is private, and rightly so), so what a
    // parameter did is asked of the PICTURE — which is the only place it has to
    // be true anyway, and it walks the whole path from the stored value through
    // the graft to the renderer instead of stopping halfway.
    int glyphsBetween(const std::vector<UIRenderObject>& out, float y0, float y1)
    {
        int n = 0;
        for (const auto& ro : out)
            if (ro.type == 2 && ro.position.y >= y0 && ro.position.y < y1) ++n;
        return n;
    }
}

// uiBaseProperties() is the same list getBaseProp/setBaseProp spell as an
// if-chain, written a second time so something can enumerate it. A name added
// to one and not the other would simply never be offered as a parameter — a
// gap that looks exactly like "that property does not exist", which is the
// hardest kind of nothing to notice.
TEST_CASE("Base properties: the enumerable list and the if-chain agree")
{
    HE::UIPanel e;
    for (const HE::UIPropDesc& d : HE::uiBaseProperties())
    {
        // Readable under that name, and answering with the type the list
        // promises — the type is what decides which editor the panel draws.
        const HE::UIPropValue v = e.getPropAny(d.name);
        CHECK_MESSAGE(v.type == d.type, d.name);
        // …and writable: a knob that reads but does not write is worse than one
        // that is not offered.
        e.setPropAny(d.name, v);
    }
    // Not in either list, so it falls through to the TYPE's table and misses
    // there too — which is what the panel reports as "no longer exists".
    CHECK(HE::uiBaseProperties().size() == 82);
}

// allProperties() and uiBaseProperties() are cut from one table (CORE-603).
// Before, allProperties kept its own copy: it did not offer the drag rows, so
// WidgetManager's "is this a property?" test (rememberOriginal) said no to
// them, and its Gradient Angle / Shape carried ranges the shared list lacked.
TEST_CASE("Base properties: allProperties offers the shared rows exactly as uiBaseProperties describes them")
{
    HE::UIPanel e;   // has a surface, so the border/gradient/shadow rows are in
    const std::vector<HE::UIPropDesc> all = e.allProperties();
    auto find = [&](const std::string& n) -> const HE::UIPropDesc* {
        for (const HE::UIPropDesc& d : all) if (d.name == n) return &d;
        return nullptr;
    };
    int offered = 0;
    for (const HE::UIPropDesc& base : HE::uiBaseProperties())
    {
        const HE::UIPropDesc* d = find(base.name);
        if (!d) continue;   // an asset slot this type does not have
        ++offered;
        CAPTURE(base.name);
        CHECK(d->type == base.type);
        CHECK(d->minV == base.minV);
        CHECK(d->maxV == base.maxV);
    }
    // A panel has the material and texture slots; it lacks Font and Text Align
    // (it draws no text) and, not being interactive, the three sound slots.
    CHECK(offered == static_cast<int>(HE::uiBaseProperties().size()) - 5);
    CHECK(find("Font") == nullptr);
    CHECK(find("Text Align") == nullptr);
    // Text Align is for controls without an Align H of their own.
    CHECK(HE::UICheckBox{}.allProperties().size() > 0);
    {
        auto offers = [](const HE::UIElement& el)
        { for (const HE::UIPropDesc& d : el.allProperties()) if (d.name == "Text Align") return true; return false; };
        CHECK(offers(HE::UICheckBox{}));
        CHECK(offers(HE::UITextInput{}));
        CHECK_FALSE(offers(HE::UIText{}));
        CHECK_FALSE(offers(HE::UIComboBox{}));
    }
    CHECK(find("Click Sound") == nullptr);    CHECK(find("Accepts Drop") != nullptr);
    CHECK(find("Draggable") != nullptr);
    CHECK(find("Drag Payload") != nullptr);

    // A Text label has no surface: none of the surface rows, the drag rows still.
    HE::UIText t;
    const std::vector<HE::UIPropDesc> textAll = t.allProperties();
    auto textHas = [&](const char* n) {
        return std::any_of(textAll.begin(), textAll.end(),
                           [&](const HE::UIPropDesc& d) { return d.name == n; });
    };
    CHECK_FALSE(textHas("Corner Radius"));
    CHECK_FALSE(textHas("Inner Shadow Blur"));
    CHECK(textHas("Draggable"));
    CHECK(textHas("Font"));
}

TEST_CASE("Parameters: a declaration writes the property it names")
{
    HE::UIWidgetTree t = labelledRow();
    CHECK(HE::uiApplyWidgetParams(t, { { "Label", HE::UIPropValue::ofString("Name") } }) == 1);
    CHECK(t.find(1)->getProp("Text").s == "Name");
}

// The rule that makes a component's insides its own business: what the host
// stored is a NAME, and a name nobody declares any more is dropped rather than
// guessed at. Writing it into whatever now sits in that place would be worse
// than a label that stays as its author left it.
TEST_CASE("Parameters: a value nobody declares is dropped, not guessed at")
{
    HE::UIWidgetTree t = labelledRow("Authored");
    CHECK(HE::uiApplyWidgetParams(t, { { "Titel", HE::UIPropValue::ofString("x") } }) == 0);
    CHECK(t.find(1)->getProp("Text").s == "Authored");

    // …and a declaration pointing at an element that is gone writes nothing
    // instead of reaching into the next one along.
    t.params[0].elementId = 999;
    CHECK(HE::uiApplyWidgetParams(t, { { "Label", HE::UIPropValue::ofString("x") } }) == 0);
    CHECK(t.find(1)->getProp("Text").s == "Authored");
}

// A parameter that has not been set is not an empty value: it is what the
// component's author left in the property. That is the ONLY place a default
// lives, so there is no second one to disagree with it.
TEST_CASE("Parameters: an unset one keeps what the component was authored with")
{
    HE::UIWidgetTree t = labelledRow("As authored");
    CHECK(HE::uiApplyWidgetParams(t, {}) == 0);
    CHECK(t.find(1)->getProp("Text").s == "As authored");
}

// The value on disk carries its own type; the property has one too, and the two
// can disagree the day a component's author turns a caption into a number. The
// property's type wins, because it is the one the element actually reads.
TEST_CASE("Parameters: the property's type wins over the stored one")
{
    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->name = "T";
    { HE::UIWidgetParam p; p.name = "Size"; p.elementId = txt; p.property = "FontSize";
      t.params.push_back(p); }

    // A string where a float is wanted: read as the number it spells.
    CHECK(HE::uiApplyWidgetParams(t, { { "Size", HE::UIPropValue::ofString("31") } }) == 1);
    CHECK(t.find(txt)->getProp("FontSize").f == doctest::Approx(31.0f));

    // …and one that spells nothing at all is that type's zero, not the bytes of
    // the string reinterpreted as a float.
    CHECK(HE::uiApplyWidgetParams(t, { { "Size", HE::UIPropValue::ofString("nonsense") } }) == 1);
    CHECK(t.find(txt)->getProp("FontSize").f == doctest::Approx(0.0f));
}

// Telling a component what colour to be LOCKS that colour against the theme.
// Without this the two fight: the parameter writes at graft time and the theme
// pass overwrites it one line later, so a page that sets an accent colour would
// show the theme's — silently, and only in the runtime, because the designer
// runs no theme pass at all.
//
// Locked and not merely un-bound, which is the part a style changed: un-binding
// only takes the ROLE away, and a style answers for properties nobody bound. An
// un-bound parameter would be painted over by the style of the element's type
// at the very next uiApplyTheme.
TEST_CASE("Parameters: setting a themed colour releases it from the theme")
{
    HE::UIWidgetTree t;
    const int p = t.add(HE::UIWidgetType::Panel);
    t.find(p)->setThemeRole("Color", "Surface");
    { HE::UIWidgetParam d; d.name = "Tint"; d.elementId = p; d.property = "Color";
      t.params.push_back(d); }
    REQUIRE(t.find(p)->themeRoleFor("Color") == "Surface");

    const glm::vec4 red{ 1.0f, 0.0f, 0.0f, 1.0f };
    CHECK(HE::uiApplyWidgetParams(t, { { "Tint", HE::UIPropValue::ofColor(red) } }) == 1);
    CHECK(t.find(p)->themeRoleFor("Color") == HE::kUIThemeLiteral);

    HE::UITheme theme;
    HE::uiApplyTheme(t, theme, HE::UIThemeMode::Dark);
    CHECK(t.find(p)->getProp("Color").col.r == doctest::Approx(1.0f));
    CHECK(t.find(p)->getProp("Color").col.g == doctest::Approx(0.0f));

    // And the case the lock exists for: a theme that dresses every Panel still
    // leaves this one alone, because somebody told it what colour to be.
    HE::UIThemeStyleValue green;
    green.color[0] = green.color[1] = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
    theme.styleMut("Panel").set("Color", green);
    REQUIRE(t.find(p)->themeStyled);          // it would otherwise prove nothing
    HE::uiApplyTheme(t, theme, HE::UIThemeMode::Dark);
    CHECK(t.find(p)->getProp("Color").col.r == doctest::Approx(1.0f));
    CHECK(t.find(p)->getProp("Color").col.g == doctest::Approx(0.0f));
}

// The case the whole feature exists for: one component asset, two copies, two
// different labels. Before parameters this page showed the same word twice.
TEST_CASE("Parameters: two copies of one component say different things")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://row.hasset", labelledRow("Default"));

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // Deliberately different LENGTHS: the picture is what gets asked, and a
    // glyph count is what a picture can answer.
    const char* said[2] = { "A", "BBB" };
    for (int i = 0; i < 2; ++i)
    {
        const int ref = page.add(HE::UIWidgetType::WidgetRef);
        auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(ref));
        REQUIRE(r);
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->posX = 0.0f; r->posY = static_cast<float>(i) * 60.0f;
        r->sizeX = 200.0f; r->sizeY = 40.0f;
        r->widgetPath = "mem://row.hasset";
        const HE::UIPropValue v = HE::UIPropValue::ofString(said[i]);
        r->setParamValue("Label", &v);
    }
    registerWidget(cm, page);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);

    // One glyph in the first row's band and three in the second's. Told nothing,
    // both would say "Default" and both bands would hold seven — which is why
    // the two values differ in LENGTH and not just in spelling.
    CHECK(glyphsBetween(out,  0.0f, 50.0f) == 1);
    CHECK(glyphsBetween(out, 55.0f, 105.0f) == 3);
}

// A ref that sets nothing gets the component as authored — the same widget,
// used as a picture, which is what every WidgetRef written before parameters
// existed is.
TEST_CASE("Parameters: a ref that sets nothing still shows the component's own text")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidgetAs(cm, "mem://row.hasset", labelledRow("Authored"));

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(ref));
      HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
      r->sizeX = 200.0f; r->sizeY = 40.0f;
      r->widgetPath = "mem://row.hasset"; }
    registerWidget(cm, page);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    CHECK(glyphsBetween(out, 0.0f, 400.0f) == 8);   // "Authored"
}

TEST_CASE("Parameters: they round-trip, and a page without them saves nothing extra")
{
    HE::UIWidgetTree comp = labelledRow("Default");
    const std::string cjson = HE::uiWidgetTreeToJson(comp);
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(cjson, back));
    REQUIRE(back.params.size() == 1);
    CHECK(back.params[0].name == "Label");
    CHECK(back.params[0].elementId == 1);
    CHECK(back.params[0].property == "Text");
    CHECK(back.params[0].help == "What the row says.");

    // The values on the host side, one of each shape that can carry one.
    HE::UIWidgetTree page;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    { auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(ref));
      r->widgetPath = "mem://row.hasset";
      const HE::UIPropValue s = HE::UIPropValue::ofString("Hello");
      const HE::UIPropValue f = HE::UIPropValue::ofFloat(2.5f);
      const HE::UIPropValue b = HE::UIPropValue::ofBool(true);
      const HE::UIPropValue c = HE::UIPropValue::ofColor({ 0.25f, 0.5f, 0.75f, 1.0f });
      r->setParamValue("Label", &s);
      r->setParamValue("Size",  &f);
      r->setParamValue("On",    &b);
      r->setParamValue("Tint",  &c); }
    const std::string pjson = HE::uiWidgetTreeToJson(page);
    HE::UIWidgetTree pback;
    REQUIRE(HE::uiWidgetTreeFromJson(pjson, pback));
    const auto* rr = dynamic_cast<const HE::UIWidgetRef*>(pback.find(ref));
    REQUIRE(rr);
    REQUIRE(rr->paramValues.size() == 4);
    // The ORDER an author set them in is the order they come back — a JSON
    // object keyed by name would be free to sort them, and the host's panel
    // would reshuffle itself on every save.
    CHECK(rr->paramValues[0].first == "Label");
    CHECK(rr->paramValues[3].first == "Tint");
    CHECK(rr->paramValue("Label")->s == "Hello");
    CHECK(rr->paramValue("Size")->f == doctest::Approx(2.5f));
    CHECK(rr->paramValue("On")->b);
    CHECK(rr->paramValue("Tint")->col.b == doctest::Approx(0.75f));
    CHECK(rr->paramValue("Missing") == nullptr);

    // The type travels as a NAME, so inserting a type into UIPropType instead of
    // appending one cannot silently turn a colour into a string.
    CHECK(pjson.find("\"color\"") != std::string::npos);

    // …and a widget that declares nothing and sets nothing writes neither key,
    // so every widget authored before components existed saves byte-identical.
    HE::UIWidgetTree plain;
    plain.add(HE::UIWidgetType::WidgetRef);
    const std::string plainJson = HE::uiWidgetTreeToJson(plain);
    CHECK(plainJson.find("params") == std::string::npos);
}

// ═══ Keeping the preview's state across a reload (E4, Stufe 3) ═══════════════
// The live preview is rebuilt from the assets on every save. Correct for
// "restart", wrong for "I fixed a label" — which is most saves, and which used
// to empty a half-filled form.

namespace
{
    // A page with the four things a person can put something INTO, plus a
    // scroll box to scroll.
    HE::UIWidgetTree statefulPage()
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int ti = t.add(HE::UIWidgetType::TextInput);
        t.find(ti)->name = "Field";
        const int cb = t.add(HE::UIWidgetType::CheckBox);
        t.find(cb)->name = "Tick";
        const int sl = t.add(HE::UIWidgetType::Slider);
        t.find(sl)->name = "Dial";
        const int sb = t.add(HE::UIWidgetType::ScrollBox);
        t.find(sb)->name = "Scroller";
        t.find(sb)->sizeX = t.find(sb)->sizeY = 100.0f;
        return t;
    }
}

TEST_CASE("Preview state: what somebody typed survives the widget being rebuilt")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidget(cm, statefulPage());

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Put the widget into a state, the way a person would.
    {
        const HE::UIWidgetTree* t = wm.tree(id);
        REQUIRE(t);
        // Written through the manager's own copy: this is the live tree.
        auto* live = const_cast<HE::UIWidgetTree*>(t);
        auto* ti = dynamic_cast<HE::UITextInput*>(live->find(1));
        REQUIRE(ti);
        ti->text = "half a form"; ti->caret = 4;
        live->find(2)->setPropAny("Checked", HE::UIPropValue::ofBool(true));
        live->find(3)->setPropAny("Value", HE::UIPropValue::ofFloat(0.7f));
        *live->find(4)->scrollOffsetPtr() = 42.0f;
    }

    const WidgetManager::StateSnapshot snap = wm.captureState();
    CHECK(snap.elements.size() >= 4);

    // The rebuild: everything down, everything up again from the asset.
    wm.clear();
    const int again = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(again != 0);
    // Freshly built, so it holds what the ASSET says — nothing.
    CHECK(wm.tree(again)->find(1)->getPropAny("Text").s.empty());

    CHECK(wm.restoreState(snap) > 0);

    const HE::UIWidgetTree* t = wm.tree(again);
    REQUIRE(t);
    const auto* ti = dynamic_cast<const HE::UITextInput*>(t->find(1));
    REQUIRE(ti);
    CHECK(ti->text == "half a form");
    CHECK(ti->caret == 4);
    CHECK(t->find(2)->getPropAny("Checked").b);
    CHECK(t->find(3)->getPropAny("Value").f == doctest::Approx(0.7f));
    CHECK(*const_cast<HE::UIElement*>(t->find(4))->scrollOffsetPtr() == doctest::Approx(42.0f));
}

// The half that has to be a DROP rather than a guess. A widget whose elements
// were restructured has ids that now mean something else, and writing yesterday's
// text into whatever sits at that number is worse than an empty field.
TEST_CASE("Preview state: a restructured widget keeps nothing rather than the wrong thing")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    registerWidget(cm, statefulPage());

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    {
        auto* live = const_cast<HE::UIWidgetTree*>(wm.tree(id));
        dynamic_cast<HE::UITextInput*>(live->find(1))->text = "typed";
        live->find(2)->setPropAny("Checked", HE::UIPropValue::ofBool(true));
    }
    const WidgetManager::StateSnapshot snap = wm.captureState();
    wm.clear();

    // The author edited the widget: element 1 is a Button now, and the CheckBox
    // is gone entirely.
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        t.add(HE::UIWidgetType::Button);      // id 1, was a TextInput
        registerWidget(cm, t, nullptr, "mem://w2.hasset");
    }
    const int again = createShown(wm, cm, "mem://w2.hasset");
    REQUIRE(again != 0);

    // A different asset path: nothing is even offered a home. This is the
    // ordinary case for "I pointed the preview at another widget".
    CHECK(wm.restoreState(snap) == 0);
    // …and the Button is untouched — no text was pasted into it, and it has no
    // Text property to paste into in the first place.
    CHECK(wm.tree(again)->find(1)->type() == HE::UIWidgetType::Button);
}

// Same asset, same ids, but the TYPE at an id changed — the case that gets past
// a naive "does this id exist" check and writes a string into a number.
TEST_CASE("Preview state: a property that changed type is left alone")
{
    TempWidgetDir dir;
    // Two content managers, one path. That is how "the asset on disk changed
    // under it" is reproduced without registering two assets at one path, which
    // is a state the editor never produces and the manager never has to answer.
    ContentManager before(dir.path.string()), after(dir.path.string());

    // Round 1: id 1 is a TextInput holding something.
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        t.add(HE::UIWidgetType::TextInput);
        registerWidget(before, t);
    }
    WidgetManager wm;
    const int id = createShown(wm, before, "mem://w.hasset");
    REQUIRE(id != 0);
    dynamic_cast<HE::UITextInput*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(1))->text = "typed";
    const WidgetManager::StateSnapshot snap = wm.captureState();
    REQUIRE_FALSE(snap.elements.empty());
    wm.clear();

    // Round 2: SAME path and SAME id, but a ComboBox — whose state property is
    // "Selected Index", an Int. The snapshot's "Text" has no counterpart.
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        t.add(HE::UIWidgetType::ComboBox);
        registerWidget(after, t);
    }
    const int again = createShown(wm, after, "mem://w.hasset");
    REQUIRE(again != 0);
    // The element matches by id, the property does not match by type, so
    // nothing lands. Not a crash and not a silently wrong value.
    CHECK(wm.restoreState(snap) == 0);
    CHECK(wm.tree(again)->find(1)->getPropAny("Selected Index").i == 0);
}

// The other half, and the one whose rule is different: a variable is matched by
// NAME, because a graph has no stable id for one. So a renamed variable is
// indistinguishable from a deleted one, and its value is gone — which has to be
// a real drop and not an accidental re-creation.
TEST_CASE("Preview state: a widget's variables come back, unless the graph dropped them")
{
    TempWidgetDir dir;
    ContentManager before(dir.path.string()), after(dir.path.string());

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    page.add(HE::UIWidgetType::Panel);

    // Round 1: two variables. The one that gets renamed is a FLOAT, deliberately
    // — a String here would prove nothing. Asking the rebuilt instance for a name
    // it no longer declares answers with a default-constructed Value, whose type
    // is Float, so ONLY a float variable exposes the difference between "the type
    // matches" and "the variable exists".
    {
        HorizonCode::Graph g;
        HorizonCode::Variable score; score.name = "score"; score.type = PinType::Int;
        HorizonCode::Variable draft; draft.name = "draft"; draft.type = PinType::Float;
        g.variables.push_back(score);
        g.variables.push_back(draft);
        registerWidget(before, page, &g);
    }
    // The manager's own runtime is its business; a test that wants to read the
    // variable store injects one it holds itself, which is exactly what
    // HorizonWorld does in the real thing.
    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, before, "mem://w.hasset");
    REQUIRE(id != 0);
    rt.setVariable(static_cast<HorizonCode::InstanceId>(id),
                   "score", HorizonCode::Value::ofInt(42));
    rt.setVariable(static_cast<HorizonCode::InstanceId>(id),
                   "draft", HorizonCode::Value::ofFloat(0.5f));

    const WidgetManager::StateSnapshot snap = wm.captureState();
    REQUIRE(snap.vars.size() == 1);
    wm.clear();

    // Round 2: the author kept `score` and renamed `draft` to `ratio`.
    {
        HorizonCode::Graph g;
        HorizonCode::Variable score; score.name = "score"; score.type = PinType::Int;
        HorizonCode::Variable ratio; ratio.name = "ratio"; ratio.type = PinType::Float;
        g.variables.push_back(score);
        g.variables.push_back(ratio);
        registerWidget(after, page, &g);
    }
    const int again = createShown(wm, after, "mem://w.hasset");
    REQUIRE(again != 0);
    CHECK(wm.restoreState(snap) > 0);

    const auto inst = static_cast<HorizonCode::InstanceId>(again);
    CHECK(rt.getVariable(inst, "score").i == 42);
    // The renamed one did NOT follow: `ratio` is a new variable and starts at its
    // declared default, not at what `draft` was holding.
    CHECK(rt.getVariable(inst, "ratio").f == doctest::Approx(0.0f));
    // And the part that actually matters — `draft` was not quietly re-created in
    // the store under its old name. This is what a type check alone does not
    // catch, because an undeclared name reads back as a Float and a Float value
    // matches it.
    const auto declared = rt.variablesSnapshot(inst);
    CHECK(declared.find("draft") == declared.end());
}

// ═══ B5: tabs and splitters ══════════════════════════════════════════════════
// Two containers, and the same question underneath both: which child is this,
// among its parent's? A Tab Box answers "the one that shows", a Splitter "which
// side of the divider".

namespace
{
    // A Tab Box `n` pages deep, on a canvas that does not scale.
    struct TabCase
    {
        HE::UIWidgetTree t;
        int box = 0;
        std::vector<int> pages;
    };
    TabCase makeTabs(int n, float w = 400.0f, float h = 300.0f)
    {
        TabCase c;
        c.t.canvasWidth = w; c.t.canvasHeight = h;
        c.t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        c.box = c.t.add(HE::UIWidgetType::TabBox);
        HE::UIElement& b = *c.t.find(c.box);
        HE::uiSetAnchorPreset(b, 0); b.pivotX = b.pivotY = 0.0f;
        b.posX = b.posY = 0.0f; b.sizeX = w; b.sizeY = h;
        for (int i = 0; i < n; ++i)
        {
            const int p = c.t.add(HE::UIWidgetType::Panel);
            c.t.find(p)->parentId = c.box;
            c.t.find(p)->name = "Page " + std::to_string(i + 1);
            c.pages.push_back(p);
        }
        HE::uiApplyAutoSize(c.t, nullptr);
        return c;
    }
}

TEST_CASE("TabBox: one page shows, and the others are invisible to everything")
{
    TabCase c = makeTabs(3);
    auto* tb = dynamic_cast<HE::UITabBox*>(c.t.find(c.box));
    REQUIRE(tb);

    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[0])));
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[1])));
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[2])));

    tb->activeTab = 2;
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[0])));
    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[2])));

    // It reaches DOWN: something on a hidden page is hidden too, which is the
    // half that matters for the pointer.
    const int deep = c.t.add(HE::UIWidgetType::Button);
    c.t.find(deep)->parentId = c.pages[0];
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(deep)));
    tb->activeTab = 0;
    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(deep)));

    // An out-of-range active tab shows the FIRST page, not none: a container
    // that blanks itself on a stray Set Property hides its own mistake.
    tb->activeTab = 99;
    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.pages[0])));
}

TEST_CASE("TabBox: every page gets the area under the strip, shown or not")
{
    TabCase c = makeTabs(2);
    auto* tb = dynamic_cast<HE::UITabBox*>(c.t.find(c.box));
    tb->tabHeight = 30.0f;

    // Both pages, because a page that is not showing still has to have been
    // laid out — switching to it must not have to build it from nothing.
    for (int p : c.pages)
    {
        const HE::UIWidgetRect r = HE::uiElementRect(c.t, *c.t.find(p));
        CHECK(r.y == doctest::Approx(30.0f));
        CHECK(r.h == doctest::Approx(270.0f));
        CHECK(r.w == doctest::Approx(400.0f));
    }
}

TEST_CASE("TabBox: a tab is as wide as its label, and a click finds it")
{
    TabCase c = makeTabs(3);
    auto* tb = dynamic_cast<HE::UITabBox*>(c.t.find(c.box));
    // The outer two say the SAME thing, so "equally wide" is a claim about the
    // layout and not about how wide an A happens to be next to a C.
    tb->tabLabels = { "A", "Wide label here", "A" };

    const HE::UIWidgetRect px{ 0.0f, 0.0f, 400.0f, 300.0f };
    std::vector<float> x, w;
    HE::UITabBox::tabLayout(px, 16.0f, 14.0f, tb->tabLabels, 0, x, w);
    REQUIRE(w.size() == 3);
    // The middle one says more, so it is wider — all-equal tabs look tidy until
    // one page is called "Settings" and another "A".
    CHECK(w[1] > w[0]);
    CHECK(w[0] == doctest::Approx(w[2]));
    // They sit end to end.
    CHECK(x[1] == doctest::Approx(x[0] + w[0]));

    // …and the hit test agrees with the drawing, because it is the same
    // arithmetic and not a second copy of it.
    CHECK(HE::UITabBox::tabAtPoint(px, 16.0f, 14.0f, 30.0f, tb->tabLabels, 0,
                                   x[1] + 1.0f, 10.0f) == 1);
    CHECK(HE::UITabBox::tabAtPoint(px, 16.0f, 14.0f, 30.0f, tb->tabLabels, 0,
                                   x[2] + 1.0f, 10.0f) == 2);
    // Below the strip is the page, not a tab.
    CHECK(HE::UITabBox::tabAtPoint(px, 16.0f, 14.0f, 30.0f, tb->tabLabels, 0,
                                   x[0] + 1.0f, 50.0f) == -1);
    // Past the last tab is nothing.
    CHECK(HE::UITabBox::tabAtPoint(px, 16.0f, 14.0f, 30.0f, tb->tabLabels, 0,
                                   x[2] + w[2] + 5.0f, 10.0f) == -1);
}

TEST_CASE("Splitter: two panes, the divider between them, and the minimums bite")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sp = t.add(HE::UIWidgetType::Splitter);
    { HE::UIElement& e = *t.find(sp);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 200.0f; }
    auto* s = dynamic_cast<HE::UISplitter*>(t.find(sp));
    s->dividerSize = 8.0f; s->ratio = 0.5f;
    s->minFirst = s->minSecond = 40.0f;

    const int a = t.add(HE::UIWidgetType::Panel); t.find(a)->parentId = sp;
    const int b = t.add(HE::UIWidgetType::Panel); t.find(b)->parentId = sp;

    {
        const HE::UIWidgetRect ra = HE::uiElementRect(t, *t.find(a));
        const HE::UIWidgetRect rb = HE::uiElementRect(t, *t.find(b));
        CHECK(ra.x == doctest::Approx(0.0f));
        CHECK(ra.w == doctest::Approx(196.0f));      // (400 - 8) / 2
        CHECK(rb.x == doctest::Approx(204.0f));      // past the divider
        CHECK(rb.w == doctest::Approx(196.0f));
        // The two panes and the divider add up to the whole thing, with no
        // overlap and no gap — the one arithmetic mistake nobody sees until a
        // pane's background bleeds under the divider.
        CHECK(ra.w + 8.0f + rb.w == doctest::Approx(400.0f));
    }

    // An authored ratio outside the minimums is clamped IN THE LAYOUT, not only
    // while dragging: otherwise the designer and the runtime disagree the
    // moment the file loads.
    s->ratio = 0.0f;
    {
        const HE::UIWidgetRect ra = HE::uiElementRect(t, *t.find(a));
        CHECK(ra.w == doctest::Approx(40.0f));
    }
    s->ratio = 1.0f;
    {
        const HE::UIWidgetRect rb = HE::uiElementRect(t, *t.find(b));
        CHECK(rb.w == doctest::Approx(40.0f));
    }

    // Vertical splits the other way and the divider runs across.
    s->ratio = 0.5f; s->vertical = true;
    {
        const HE::UIWidgetRect ra = HE::uiElementRect(t, *t.find(a));
        const HE::UIWidgetRect rb = HE::uiElementRect(t, *t.find(b));
        CHECK(ra.w == doctest::Approx(400.0f));
        CHECK(ra.h == doctest::Approx(96.0f));       // (200 - 8) / 2
        CHECK(rb.y == doctest::Approx(104.0f));
    }

    // A third child is not placed and not seen. Refused at the drop would mean
    // stopping a gesture; this way it is simply obvious.
    const int cc = t.add(HE::UIWidgetType::Panel); t.find(cc)->parentId = sp;
    CHECK_FALSE(HE::uiElementEffectiveVisible(t, *t.find(cc)));
    const HE::UIWidgetRect rc = HE::uiElementRect(t, *t.find(cc));
    CHECK(rc.w == doctest::Approx(0.0f));
}

TEST_CASE("Splitter: the minimums bite on the length left after the SCALED divider")
{
    HE::UISplitter s;
    s.dividerSize = 8.0f; s.ratio = 1.0f; s.minFirst = 0.0f; s.minSecond = 100.0f;
    // Unscaled: 400 - 8 = 392 usable, the first pane runs to 292.
    CHECK(s.clampedRatio(400.0f, 1.0f) * (400.0f - 8.0f) == doctest::Approx(292.0f));
    // At scale 2 the divider is 16 wide, 384 usable, so the second pane keeps
    // its 100 only if the first pane stops at 284. Measured against the
    // unscaled divider it came out at 98.
    const float first = s.clampedRatio(400.0f, 2.0f) * (400.0f - 16.0f);
    CHECK(first == doctest::Approx(284.0f));
    CHECK((400.0f - 16.0f) - first == doctest::Approx(100.0f));
    // The minimum on the other side, the same way.
    s.ratio = 0.0f; s.minFirst = 100.0f; s.minSecond = 0.0f;
    CHECK(s.clampedRatio(400.0f, 2.0f) * (400.0f - 16.0f) == doctest::Approx(100.0f));
}

TEST_CASE("Splitter: inside a scaled widget the second pane keeps its minimum")
{
    // A page that embeds a 400-unit-wide widget in 800 host units: one unit of
    // the embedded splitter is worth two host units, its divider included.
    HE::UIWidgetTree page;
    page.canvasWidth = 800.0f; page.canvasHeight = 200.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int refId = page.add(HE::UIWidgetType::WidgetRef);
    auto* ref = dynamic_cast<HE::UIWidgetRef*>(page.find(refId));
    REQUIRE(ref != nullptr);
    HE::uiSetAnchorPreset(*ref, 0); ref->pivotX = ref->pivotY = 0.0f;
    ref->posX = ref->posY = 0.0f; ref->sizeX = 800.0f; ref->sizeY = 200.0f;
    ref->contentW = 400.0f; ref->contentH = 200.0f;
    ref->contentMode = HE::UICanvasScaleMode::Stretch;

    const int sp = page.add(HE::UIWidgetType::Splitter);
    page.find(sp)->parentId = refId;
    { HE::UIElement& e = *page.find(sp);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 100.0f; }
    { auto* s = dynamic_cast<HE::UISplitter*>(page.find(sp));
      s->dividerSize = 8.0f; s->ratio = 1.0f; s->minFirst = 0.0f; s->minSecond = 100.0f; }
    const int a = page.add(HE::UIWidgetType::Panel); page.find(a)->parentId = sp;
    const int b = page.add(HE::UIWidgetType::Panel); page.find(b)->parentId = sp;

    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(page, 800.0f, 200.0f, 1.0f);
    const HE::UIWidgetRect whole = HE::uiElementRect(page, *page.find(sp), &canvas);
    const HE::UIWidgetRect rb    = HE::uiElementRect(page, *page.find(b), &canvas);
    REQUIRE(whole.w == doctest::Approx(400.0f));
    CHECK(rb.w == doctest::Approx(100.0f));
    // The divider is the 16 host units between the panes.
    const HE::UIWidgetRect ra = HE::uiElementRect(page, *page.find(a), &canvas);
    CHECK(ra.w + 16.0f + rb.w == doctest::Approx(400.0f));
}

TEST_CASE("Splitter: one inside another is the three-pane layout, and it nests")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int outer = t.add(HE::UIWidgetType::Splitter);
    { HE::UIElement& e = *t.find(outer);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 400.0f; e.sizeY = 200.0f; }
    auto* so = dynamic_cast<HE::UISplitter*>(t.find(outer));
    so->dividerSize = 0.0f; so->ratio = 0.5f; so->minFirst = so->minSecond = 0.0f;

    const int left = t.add(HE::UIWidgetType::Panel); t.find(left)->parentId = outer;
    const int inner = t.add(HE::UIWidgetType::Splitter); t.find(inner)->parentId = outer;
    auto* si = dynamic_cast<HE::UISplitter*>(t.find(inner));
    si->dividerSize = 0.0f; si->ratio = 0.5f; si->minFirst = si->minSecond = 0.0f;
    const int mid   = t.add(HE::UIWidgetType::Panel); t.find(mid)->parentId = inner;
    const int right = t.add(HE::UIWidgetType::Panel); t.find(right)->parentId = inner;

    // The inner splitter's panes are halves of the OUTER's right half, not of
    // the canvas — the mistake a rect-space slip makes, and the reason nesting
    // has its own case.
    CHECK(HE::uiElementRect(t, *t.find(left)).w  == doctest::Approx(200.0f));
    CHECK(HE::uiElementRect(t, *t.find(mid)).x   == doctest::Approx(200.0f));
    CHECK(HE::uiElementRect(t, *t.find(mid)).w   == doctest::Approx(100.0f));
    CHECK(HE::uiElementRect(t, *t.find(right)).x == doctest::Approx(300.0f));
    CHECK(HE::uiElementRect(t, *t.find(right)).w == doctest::Approx(100.0f));
}

// The half that geometry cannot answer: what the POINTER does. A hidden page is
// only really hidden if a button on it stops answering clicks at its own
// coordinates — the exact failure this codebase has had before, where the
// picture and the hit test went through different resolutions.
TEST_CASE("TabBox: a button on a hidden page takes no click")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 300.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::TabBox);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 400.0f; e.sizeY = 300.0f; }
    // Two pages, each with a button filling it. Same coordinates, so the only
    // thing that can tell them apart is which page is showing.
    int buttons[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        const int page = t.add(HE::UIWidgetType::Panel);
        t.find(page)->parentId = box;
        t.find(page)->name = i == 0 ? "First" : "Second";
        buttons[i] = t.add(HE::UIWidgetType::Button);
        HE::UIElement& b = *t.find(buttons[i]);
        b.parentId = page;
        HE::uiSetAnchorPreset(b, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(b, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(b, 0.0f, 0.0f);
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto* live = dynamic_cast<HE::UITabBox*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(box));
    REQUIRE(live);
    live->tabHeight = 30.0f;

    // A click in the middle of the page area lands on SOMETHING (the visible
    // page's button) — the point is which one, so first prove one is hit.
    CHECK(wm.processPointer(400.0f, 300.0f, 200.0f, 150.0f, true, true));
    wm.processPointer(400.0f, 300.0f, 200.0f, 150.0f, false, true);

    // Now the real claim. Whichever page is active, only ITS button may be
    // pressed — and `pressedElem` is what the manager writes when a press lands.
    auto pressedAt = [&](float x, float y)
    {
        wm.processPointer(400.0f, 300.0f, x, y, true, true);
        const HE::UIWidgetTree* tr = wm.tree(id);
        int found = 0;
        for (const auto& ep : tr->elements)
            if (ep && ep->type() == HE::UIWidgetType::Button &&
                HE::uiElementEffectiveVisible(*tr, *ep)) found = ep->id;
        wm.processPointer(400.0f, 300.0f, x, y, false, true);
        return found;
    };
    live->activeTab = 0;
    CHECK(pressedAt(200.0f, 150.0f) == buttons[0]);
    live->activeTab = 1;
    CHECK(pressedAt(200.0f, 150.0f) == buttons[1]);

    // …and the strip switches pages by being clicked, which is the whole point
    // of a tab.
    live->activeTab = 0;
    wm.processPointer(400.0f, 300.0f, 8.0f, 10.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 8.0f, 10.0f, false, true);
    CHECK(live->activeTab == 0);              // clicking the active tab changes nothing
    // The labels the STRIP draws are filled by the layout pass, so ask after a
    // frame — the hit test does not need this (it reads the tree), but working
    // out where tab two starts does.
    std::vector<UIRenderObject> frame;
    wm.extract(400.0f, 300.0f, frame);
    std::vector<float> tx, tw;
    HE::UITabBox::tabLayout({ 0.0f, 0.0f, 400.0f, 300.0f }, live->fontSize,
                            live->tabPadding, live->tabLabels, live->fontAtlasKey, tx, tw);
    REQUIRE(tx.size() == 2);
    wm.processPointer(400.0f, 300.0f, tx[1] + 4.0f, 10.0f, true, true);
    wm.processPointer(400.0f, 300.0f, tx[1] + 4.0f, 10.0f, false, true);
    CHECK(live->activeTab == 1);
}

TEST_CASE("Splitter: dragging the divider moves it, and only the divider does")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int sp = t.add(HE::UIWidgetType::Splitter);
    { HE::UIElement& e = *t.find(sp);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 400.0f; e.sizeY = 200.0f; }
    { auto* s = dynamic_cast<HE::UISplitter*>(t.find(sp));
      s->dividerSize = 10.0f; s->ratio = 0.5f; s->minFirst = s->minSecond = 40.0f; }
    for (int i = 0; i < 2; ++i)
    { const int p = t.add(HE::UIWidgetType::Panel); t.find(p)->parentId = sp; }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto* live = dynamic_cast<HE::UISplitter*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(sp));
    REQUIRE(live);

    // The divider sits at (400 - 10) / 2 = 195. Press on it and drag right.
    wm.processPointer(400.0f, 200.0f, 198.0f, 100.0f, true, true);
    wm.processPointer(400.0f, 200.0f, 300.0f, 100.0f, true, true);
    CHECK(live->ratio > 0.6f);
    wm.processPointer(400.0f, 200.0f, 300.0f, 100.0f, false, true);

    // Dragging PAST a minimum stops at it, in the layout — the ratio itself may
    // run to the edge, but the panes never do.
    wm.processPointer(400.0f, 200.0f,
                      live->clampedRatio(400.0f, 1.0f) * 390.0f + 4.0f, 100.0f, true, true);
    wm.processPointer(400.0f, 200.0f, 399.0f, 100.0f, true, true);
    wm.processPointer(400.0f, 200.0f, 399.0f, 100.0f, false, true);
    CHECK(live->clampedRatio(400.0f, 1.0f) * 390.0f == doctest::Approx(350.0f));   // 390 - 40

    // A press that is NOT on the divider must not start a drag: the panes have
    // to stay clickable, and grabbing the whole container would end that.
    live->ratio = 0.5f;
    const float before = live->ratio;
    wm.processPointer(400.0f, 200.0f, 50.0f, 100.0f, true, true);
    wm.processPointer(400.0f, 200.0f, 300.0f, 100.0f, true, true);
    CHECK(live->ratio == doctest::Approx(before));
    wm.processPointer(400.0f, 200.0f, 300.0f, 100.0f, false, true);
}

// The divider is the only part of a splitter you can grab, so it is the only
// part that may say so. A resize cursor over the panes would promise a drag
// that the press there does not start.
TEST_CASE("Splitter: the divider asks for the resize cursor, and keeps it while dragged")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    auto build = [&](bool vertical) {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int sp = t.add(HE::UIWidgetType::Splitter);
        { HE::UIElement& e = *t.find(sp);
          HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
          e.sizeX = 400.0f; e.sizeY = 200.0f; }
        { auto* s = dynamic_cast<HE::UISplitter*>(t.find(sp));
          s->vertical = vertical; s->dividerSize = 10.0f; s->ratio = 0.5f;
          s->minFirst = s->minSecond = 40.0f; }
        for (int i = 0; i < 2; ++i)
        { const int p = t.add(HE::UIWidgetType::Panel); t.find(p)->parentId = sp; }
        return t;
    };

    {
        // Panes side by side: the divider is the band x = 195…205.
        HE::UIWidgetTree t = build(false);
        registerWidget(cm, t, nullptr, "mem://split-h.hasset");
        WidgetManager wm;
        const int id = createShown(wm, cm, "mem://split-h.hasset");
        REQUIRE(id != 0);

        wm.processPointer(400.0f, 200.0f, 198.0f, 100.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::ResizeWE);
        // Over a pane it is a plain pointer again.
        wm.processPointer(400.0f, 200.0f, 50.0f, 100.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::Default);

        // Grab it and pull the pointer clean off the widget: the arrows stay,
        // because the grab does. This is the case a hover-only rule gets wrong,
        // and every fast drag hits it.
        wm.processPointer(400.0f, 200.0f, 198.0f, 100.0f, true, true);
        CHECK(wm.hoverCursor() == HE::UICursor::ResizeWE);
        wm.processPointer(400.0f, 200.0f, 300.0f, 900.0f, true, true);
        CHECK(wm.hoverCursor() == HE::UICursor::ResizeWE);
        wm.processPointer(400.0f, 200.0f, 300.0f, 900.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::Default);

        // An authored cursor is a decision and outranks the automatic one —
        // the same rule the text field's I-beam follows.
        auto* live = dynamic_cast<HE::UISplitter*>(
            const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(t.elements[0]->id));
        REQUIRE(live);
        live->ratio = 0.5f;
        live->hoverCursor = HE::UICursor::Hand;
        wm.processPointer(400.0f, 200.0f, 198.0f, 100.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::Hand);
    }
    {
        // Panes stacked: the divider moves up and down, so the arrows do too.
        HE::UIWidgetTree t = build(true);
        registerWidget(cm, t, nullptr, "mem://split-v.hasset");
        WidgetManager wm;
        const int id = createShown(wm, cm, "mem://split-v.hasset");
        REQUIRE(id != 0);
        wm.processPointer(400.0f, 200.0f, 200.0f, 98.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::ResizeNS);
        wm.processPointer(400.0f, 200.0f, 200.0f, 20.0f, false, true);
        CHECK(wm.hoverCursor() == HE::UICursor::Default);
    }
}

TEST_CASE("TabBox and Splitter: they round-trip")
{
    HE::UIWidgetTree t;
    const int tb = t.add(HE::UIWidgetType::TabBox);
    { auto* b = dynamic_cast<HE::UITabBox*>(t.find(tb));
      b->activeTab = 2; b->tabHeight = 44.0f; b->tabPadding = 9.0f;
      b->activeColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f); }
    const int sp = t.add(HE::UIWidgetType::Splitter);
    { auto* s = dynamic_cast<HE::UISplitter*>(t.find(sp));
      s->vertical = true; s->ratio = 0.25f; s->minFirst = 77.0f; }

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    const auto* rb = dynamic_cast<const HE::UITabBox*>(r.find(tb));
    REQUIRE(rb);
    CHECK(rb->activeTab == 2);
    CHECK(rb->tabHeight == doctest::Approx(44.0f));
    CHECK(rb->tabPadding == doctest::Approx(9.0f));
    CHECK(rb->activeColor.r == doctest::Approx(1.0f));
    const auto* rs = dynamic_cast<const HE::UISplitter*>(r.find(sp));
    REQUIRE(rs);
    CHECK(rs->vertical);
    CHECK(rs->ratio == doctest::Approx(0.25f));
    CHECK(rs->minFirst == doctest::Approx(77.0f));
}

// ═══ Accordion (plan §13.2) ══════════════════════════════════════════════════

namespace
{
    struct AccCase
    {
        HE::UIWidgetTree t;
        int box = 0;
        std::vector<int> sections;
    };

    // `n` sections, each `bodyH` tall, in an accordion filling the canvas.
    AccCase makeAccordion(int n, float bodyH = 60.0f,
                          float w = 400.0f, float h = 300.0f)
    {
        AccCase c;
        c.t.canvasWidth = w; c.t.canvasHeight = h;
        c.t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        c.box = c.t.add(HE::UIWidgetType::Accordion);
        HE::UIElement& b = *c.t.find(c.box);
        HE::uiSetAnchorPreset(b, 0); b.pivotX = b.pivotY = 0.0f;
        b.posX = b.posY = 0.0f; b.sizeX = w; b.sizeY = h;
        for (int i = 0; i < n; ++i)
        {
            const int p = c.t.add(HE::UIWidgetType::Panel);
            HE::UIElement& s = *c.t.find(p);
            s.parentId = c.box;
            s.name = "Section " + std::to_string(i + 1);
            s.sizeY = bodyH;
            c.sections.push_back(p);
        }
        HE::uiApplyAutoSize(c.t, nullptr);
        HE::uiUpdateScrollExtents(c.t);
        return c;
    }
}

TEST_CASE("Accordion: opening a section pushes the ones below it down")
{
    AccCase c = makeAccordion(3, 60.0f);
    auto* ac = dynamic_cast<HE::UIAccordion*>(c.t.find(c.box));
    REQUIRE(ac);
    ac->headerHeight = 30.0f;
    ac->spacing = 0.0f;
    HE::uiUpdateScrollExtents(c.t);

    // Only the first is open (the default mask), so section two's heading is at
    // 30 + 60 and section three's straight after it.
    auto bodyTop = [&](int i)
    { return HE::uiElementRect(c.t, *c.t.find(c.sections[i])).y; };
    CHECK(bodyTop(0) == doctest::Approx(30.0f));
    CHECK(bodyTop(1) == doctest::Approx(30.0f + 60.0f + 30.0f));
    CHECK(bodyTop(2) == doctest::Approx(150.0f));
    // A folded body is ZERO high, which is the whole difference from a Tab Box.
    CHECK(HE::uiElementRect(c.t, *c.t.find(c.sections[0])).h == doctest::Approx(60.0f));
    CHECK(HE::uiElementRect(c.t, *c.t.find(c.sections[1])).h == doctest::Approx(0.0f));

    // Open the second one as well: the third moves down by exactly its height.
    const float wasThird = bodyTop(2);
    ac->expanded = 0b011;
    HE::uiUpdateScrollExtents(c.t);
    // Its own body has not moved (the heading above it did not change height);
    // everything AFTER it has, by exactly the height that opened up.
    CHECK(bodyTop(1) == doctest::Approx(120.0f));
    CHECK(bodyTop(2) == doctest::Approx(wasThird + 60.0f));
    CHECK(HE::uiElementRect(c.t, *c.t.find(c.sections[1])).h == doctest::Approx(60.0f));

    // …and the content extent is the sum of what is showing, which is what the
    // scrollbar and the wheel clamp against.
    CHECK(ac->contentExtent == doctest::Approx(3 * 30.0f + 2 * 60.0f));
}

TEST_CASE("Accordion: Allow Multiple off leaves exactly one bit, however it was set")
{
    AccCase c = makeAccordion(4);
    auto* ac = dynamic_cast<HE::UIAccordion*>(c.t.find(c.box));
    REQUIRE(ac);

    // A CLICK closes the others…
    CHECK(HE::UIAccordion::toggledMask(0b0001u, 2, 4, false) == 0b0100u);
    // …and so does a stray Set Property, which is the half a toggle-only rule
    // would miss: the mask is normalized wherever it is READ.
    ac->allowMultiple = false;
    ac->expanded = 0b1010;
    CHECK(ac->effectiveMask(4) == 0b0010u);
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.sections[3])));
    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.sections[1])));

    // On, several at once is the point.
    ac->allowMultiple = true;
    CHECK(ac->effectiveMask(4) == 0b1010u);
    CHECK(HE::UIAccordion::toggledMask(0b0001u, 2, 4, true) == 0b0101u);
    // Closing the last open one is allowed either way: a heading you cannot
    // un-press is worse than an empty stack.
    CHECK(HE::UIAccordion::toggledMask(0b0100u, 2, 4, false) == 0u);
}

TEST_CASE("Accordion: a 33rd section is always folded, and the warning latches")
{
    AccCase c = makeAccordion(33, 10.0f);
    auto* ac = dynamic_cast<HE::UIAccordion*>(c.t.find(c.box));
    REQUIRE(ac);
    ac->expanded = -1;                       // every bit there is

    // Thirty-two open, and the thirty-third folded — there is no bit for it.
    CHECK(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.sections[31])));
    CHECK_FALSE(HE::uiElementEffectiveVisible(c.t, *c.t.find(c.sections[32])));
    // A shift of 32 is undefined behaviour, so the full mask is spelled out.
    // This is the assertion that catches it going back to (1u << n) - 1.
    CHECK(ac->effectiveMask(33) == 0xFFFFFFFFu);

    // Said once and not once a frame: the flag latches, so a second pass is
    // silent. (The log line itself is not capturable here; the guard is.)
    ac->warnedOverflow = false;
    HE::uiUpdateScrollExtents(c.t);
    CHECK(ac->warnedOverflow);
    HE::uiUpdateScrollExtents(c.t);
    CHECK(ac->warnedOverflow);
}

// The half geometry cannot answer: what the POINTER does — and at a scale that
// is not 1, which is where the picture and the hit test have gone through
// different resolutions in this codebase before.
TEST_CASE("Accordion: headings fold where they are drawn, and a folded body takes no click")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    // Authored at 200×150, shown at 400×300: every canvas unit is two pixels.
    t.canvasWidth = 200.0f; t.canvasHeight = 150.0f;
    t.scaleMode = HE::UICanvasScaleMode::Stretch;
    const int box = t.add(HE::UIWidgetType::Accordion);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 200.0f; e.sizeY = 150.0f; }
    int buttons[2] = {};
    for (int i = 0; i < 2; ++i)
    {
        const int sec = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& s = *t.find(sec);
        s.parentId = box;
        s.name = i == 0 ? "First" : "Second";
        s.sizeY = 40.0f;
        buttons[i] = t.add(HE::UIWidgetType::Button);
        HE::UIElement& b = *t.find(buttons[i]);
        b.parentId = sec;
        HE::uiSetAnchorPreset(b, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(b, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(b, 0.0f, 0.0f);
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto* live = dynamic_cast<HE::UIAccordion*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(box));
    REQUIRE(live);
    live->headerHeight = 20.0f;
    live->spacing = 0.0f;
    live->allowMultiple = true;
    live->expanded = 0b01;

    // Which button a press landed on — the same probe the Tab Box test uses.
    auto pressedAt = [&](float x, float y)
    {
        wm.processPointer(400.0f, 300.0f, x, y, true, true);
        const HE::UIWidgetTree* tr = wm.tree(id);
        int found = 0;
        for (const auto& ep : tr->elements)
            if (ep && ep->type() == HE::UIWidgetType::Button &&
                HE::uiElementEffectiveVisible(*tr, *ep)) found = ep->id;
        wm.processPointer(400.0f, 300.0f, x, y, false, true);
        return found;
    };
    // The first section's body runs 20..60 in canvas units = 40..120 in pixels.
    CHECK(pressedAt(200.0f, 80.0f) == buttons[0]);
    // The second is folded, so the button in it answers nothing anywhere.
    live->expanded = 0b01;
    wm.processPointer(400.0f, 300.0f, 200.0f, 160.0f, true, true);
    CHECK_FALSE(HE::uiElementEffectiveVisible(*wm.tree(id), *wm.tree(id)->find(buttons[1])));
    wm.processPointer(400.0f, 300.0f, 200.0f, 160.0f, false, true);

    // ── And the headings, at scale 2 ─────────────────────────────────────────
    // The second heading sits at canvas y 60..80 (20 heading + 40 body), which
    // is 120..160 in pixels. A press at 130 must fold it open; a press ten
    // pixels above that is still the first body and must not.
    wm.processPointer(400.0f, 300.0f, 100.0f, 130.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 100.0f, 130.0f, false, true);
    CHECK(live->expanded == 0b11);
    CHECK(HE::uiElementEffectiveVisible(*wm.tree(id), *wm.tree(id)->find(buttons[1])));

    // The first heading (canvas 0..20 = pixels 0..40) folds the first shut.
    wm.processPointer(400.0f, 300.0f, 100.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 100.0f, 20.0f, false, true);
    CHECK(live->expanded == 0b10);
    CHECK_FALSE(HE::uiElementEffectiveVisible(*wm.tree(id), *wm.tree(id)->find(buttons[0])));

    // A press in a BODY is not a heading: it belongs to what the author put
    // there, and folding on it would make a section you cannot use.
    const int before = live->expanded;
    wm.processPointer(400.0f, 300.0f, 100.0f, 80.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 100.0f, 80.0f, false, true);
    CHECK(live->expanded == before);
}

TEST_CASE("Accordion: the mask survives a preview state round-trip")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 300.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int box = t.add(HE::UIWidgetType::Accordion);
    { HE::UIElement& e = *t.find(box);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 400.0f; e.sizeY = 300.0f; }
    for (int i = 0; i < 3; ++i)
    {
        const int sec = t.add(HE::UIWidgetType::Panel);
        t.find(sec)->parentId = box;
        t.find(sec)->name = "S" + std::to_string(i);
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(box)
        ->setPropAny("Expanded", HE::UIPropValue::ofInt(0b101));

    const WidgetManager::StateSnapshot snap = wm.captureState();
    wm.clear();
    const int again = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(again != 0);
    // Freshly built, so it holds what the ASSET says — the authored default.
    CHECK(wm.tree(again)->find(box)->getPropAny("Expanded").i == 1);
    CHECK(wm.restoreState(snap) > 0);
    CHECK(wm.tree(again)->find(box)->getPropAny("Expanded").i == 0b101);
}

TEST_CASE("Accordion: it round-trips")
{
    HE::UIWidgetTree t;
    const int ac = t.add(HE::UIWidgetType::Accordion);
    { auto* a = dynamic_cast<HE::UIAccordion*>(t.find(ac));
      a->expanded = 0b1011; a->allowMultiple = false; a->headerHeight = 33.0f;
      a->spacing = 7.0f; a->textIndent = 21.0f; a->barWidth = 9.0f;
      a->openHeaderColor = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f); }

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    const auto* ra = dynamic_cast<const HE::UIAccordion*>(r.find(ac));
    REQUIRE(ra);
    CHECK(ra->expanded == 0b1011);
    CHECK_FALSE(ra->allowMultiple);
    CHECK(ra->headerHeight == doctest::Approx(33.0f));
    CHECK(ra->spacing == doctest::Approx(7.0f));
    CHECK(ra->textIndent == doctest::Approx(21.0f));
    CHECK(ra->barWidth == doctest::Approx(9.0f));
    CHECK(ra->openHeaderColor.g == doctest::Approx(1.0f));
}

// ═══ The shipped component library ═══════════════════════════════════════════
// EditorDeps/EngineContent/Widgets is generated by widget_gen and COMMITTED, so
// nothing rebuilds it on the way to this test — which is exactly why it needs
// one. Every project inherits these twelve, and a component whose parameter
// points at a property that is not there writes nothing at all, silently.

#ifdef HE_EDITOR_DEPS_DIR
TEST_CASE("Engine components: every shipped one loads, draws, and means what it declares")
{
    const std::filesystem::path dir =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Widgets";
    REQUIRE(std::filesystem::is_directory(dir));

    std::vector<std::string> names;
    // Recursive: the game blocks live in Widgets/Game.
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
        if (entry.path().extension() == ".hasset")
            names.push_back(std::filesystem::relative(entry.path(), dir).generic_string());
    std::sort(names.begin(), names.end());
    // The plan's first twelve, B9's Divider and Badge, and the six game blocks
    // (Health Bar, Dialogue Box, Pause Menu, Settings Page, Inventory Slot and
    // Grid), and the nine example looks of one screen (Widgets/Examples).
    // Another is welcome and has to be looked at: this number is the prompt to
    // check it against the list, not a cap.
    CHECK(names.size() == 29);

    ContentManager cm(dir.string());
    for (const std::string& file : names)
    {
        CAPTURE(file);
        const HE::UUID id = cm.loadAsset(file);
        REQUIRE(id != HE::UUID{});
        const UIWidgetAsset* asset = cm.getWidget(id);
        REQUIRE(asset);

        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(asset->treeJson, t));
        CHECK_FALSE(t.elements.empty());
        // A component with no knobs is a picture. The generator warns; this is
        // the half that fails the build.
        CHECK_FALSE(t.params.empty());

        for (const HE::UIWidgetParam& p : t.params)
        {
            CAPTURE(p.name);
            HE::UIElement* target = t.find(p.elementId);
            REQUIRE(target);
            // Every knob is explained. The person setting it is looking at the
            // component from the outside and cannot see what it does.
            CHECK_FALSE(p.help.empty());

            // The declaration must actually WRITE. Reading the property back is
            // the only way to tell a wired parameter from one that names a
            // property this element does not have — the second writes nothing
            // and says nothing, which is the failure mode this whole test is
            // about.
            const HE::UIPropValue before = target->getPropAny(p.property);
            HE::UIPropValue after = before;
            switch (before.type)
            {
                case HE::UIPropType::Bool:   after.b = !before.b; break;
                case HE::UIPropType::Float:  after.f = before.f + 7.0f; break;
                case HE::UIPropType::Int:    after.i = before.i + 7; break;
                case HE::UIPropType::String: after.s = before.s + "!"; break;
                case HE::UIPropType::Color:  after.col.r = 1.0f - before.col.r; break;
                case HE::UIPropType::Vec2:   after.v2.x = before.v2.x + 7.0f; break;
                case HE::UIPropType::StringList: after.list.push_back("extra"); break;
            }
            CHECK(HE::uiApplyWidgetParams(t, { { p.name, after } }) == 1);
            const HE::UIPropValue now = t.find(p.elementId)->getPropAny(p.property);
            switch (before.type)
            {
                case HE::UIPropType::Bool:   CHECK(now.b == after.b); break;
                case HE::UIPropType::Float:  CHECK(now.f == doctest::Approx(after.f)); break;
                case HE::UIPropType::Int:    CHECK(now.i == after.i); break;
                case HE::UIPropType::String: CHECK(now.s == after.s); break;
                case HE::UIPropType::Color:  CHECK(now.col.r == doctest::Approx(after.col.r)); break;
                case HE::UIPropType::Vec2:   CHECK(now.v2.x == doctest::Approx(after.v2.x)); break;
                case HE::UIPropType::StringList: CHECK(now.list.size() == after.list.size()); break;
            }
        }
    }
}

// Colours and text sizes in the library come from the THEME, and the literal
// beside each one is only what the designer shows. A component that decided its
// own colours looks right until somebody switches to dark, and then it is a pale
// rectangle on a black page — which is the one failure a library must not have,
// because every project inherits it.
TEST_CASE("Engine components: their colours belong to the theme, not to them")
{
    const std::filesystem::path dir =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Widgets";
    REQUIRE(std::filesystem::is_directory(dir));
    ContentManager cm(dir.string());

    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
    {
        if (entry.path().extension() != ".hasset") continue;
        const std::string file = std::filesystem::relative(entry.path(), dir).generic_string();
        // The game blocks wear one fixed look on purpose (parchment, wood): a
        // game's interface belongs to its world, and themes are an application
        // feature. They are still held to the contrast check below.
        if (file.rfind("Game/", 0) == 0) continue;
        // The example looks are the opposite of a theme on purpose: each fixes
        // every colour by hand, which is the thing they are there to show.
        if (file.rfind("Examples/", 0) == 0) continue;
        CAPTURE(file);
        const UIWidgetAsset* asset = cm.getWidget(cm.loadAsset(file));
        REQUIRE(asset);
        HE::UIWidgetTree t;
        REQUIRE(HE::uiWidgetTreeFromJson(asset->treeJson, t));

        // Switching the mode has to MOVE something. It cannot say which colour
        // is wrong, but a component that answers "nothing changed" is one that
        // bound no role at all.
        HE::UIWidgetTree light = t, dark = t;
        HE::uiApplyTheme(light, HE::uiDefaultTheme(), HE::UIThemeMode::Light);
        HE::uiApplyTheme(dark,  HE::uiDefaultTheme(), HE::UIThemeMode::Dark);
        CHECK(HE::uiApplyTheme(t, HE::uiDefaultTheme(), HE::UIThemeMode::Dark) > 0);

        bool moved = false;
        for (std::size_t i = 0; i < light.elements.size() && !moved; ++i)
            for (const HE::UIPropDesc& d : light.elements[i]->properties())
                if (d.type == HE::UIPropType::Color &&
                    light.elements[i]->getProp(d.name).col !=
                    dark.elements[i]->getProp(d.name).col)
                { moved = true; break; }
        CHECK(moved);
    }
}
// A contact sheet of the whole library, rendered through the software
// rasterizer and written where a person can look at it. The assertions below can
// say that every component draws SOMETHING; whether it looks like a form row is
// a question about an image, and this is how that question gets asked.
// The report this came from was about the SHIPPED component, so the shipped
// component is what this checks: the flag has to survive the generator, the
// asset, the load and the graft. A rule that only works on a tree built in a
// test is a rule nobody will ever see working.
TEST_CASE("Engine components: the search field wears its ring on the frame")
{
    const std::filesystem::path root =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent";
    REQUIRE(std::filesystem::is_directory(root));
    ContentManager cm(root.string());

    WidgetManager wm;
    const int id = createShown(wm, cm, "Widgets/SearchField.hasset");
    REQUIRE(id != 0);

    // The text field inside, by the name the component gives it.
    int field = 0;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "Field") field = ep->id;
    REQUIRE(field != 0);
    REQUIRE(wm.setFocus(id, field));

    std::vector<UIRenderObject> out;
    wm.extract(320.0f, 34.0f, out);

    int rings = 0;
    for (const UIRenderObject& ro : out)
    {
        if (ro.borderWidth <= 0.0f || ro.color.a > 0.001f) continue;
        ++rings;
        // The frame is the whole component (320 x 34) and its corner is half its
        // height — a pill. The ring is exactly that, drawn on its edge: NOT the
        // inset field's small rectangle.
        CHECK(ro.size.x == doctest::Approx(320.0f));
        CHECK(ro.size.y == doctest::Approx(34.0f));
        CHECK(ro.cornerRadius.x == doctest::Approx(17.0f));
    }
    CHECK(rings == 1);
}

// …and EMBEDDED in a page, which is how anybody actually uses it. The component
// is grafted into the host tree with its ids shifted and its rect placed by the
// slot, so this is where a rule that reads the tree can go wrong — and where a
// ring drawn two pixels outside the slot can be cut off by it.
TEST_CASE("Engine components: an embedded search field still shows its ring")
{
    const std::filesystem::path root =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent";
    REQUIRE(std::filesystem::is_directory(root));
    ContentManager cm(root.string());

    HE::UIWidgetTree page;
    page.canvasWidth = 600.0f; page.canvasHeight = 200.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int slot = page.add(HE::UIWidgetType::WidgetRef);
    {
        auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(slot));
        r->widgetPath = "Widgets/SearchField.hasset";
        r->name = "Search";
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->posX = 40.0f; r->posY = 30.0f; r->sizeX = 320.0f; r->sizeY = 34.0f;
    }
    registerWidgetAs(cm, "mem://page.hasset", page);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    int field = 0;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->name == "Field") field = ep->id;
    REQUIRE(field != 0);
    REQUIRE(wm.setFocus(id, field));

    std::vector<UIRenderObject> out;
    wm.extract(600.0f, 200.0f, out);

    int rings = 0;
    for (const UIRenderObject& ro : out)
    {
        if (ro.borderWidth <= 0.0f || ro.color.a > 0.001f) continue;
        ++rings;
        // Where the slot put it, and the size of the slot: the ring belongs to
        // the component's frame, which fills the slot.
        CHECK(ro.position.x == doctest::Approx(40.0f));
        CHECK(ro.position.y == doctest::Approx(30.0f));
        CHECK(ro.size.x == doctest::Approx(320.0f));
        CHECK(ro.size.y == doctest::Approx(34.0f));
        // …and nothing has clipped it away. A clip rect that excludes the ring
        // is the same as no ring at all, and it is invisible in the numbers
        // above — every one of them would still be right.
        const bool clippedOut = ro.clipRect.z > 0.0f &&
            (ro.position.x + ro.size.x <= ro.clipRect.x ||
             ro.position.x >= ro.clipRect.x + ro.clipRect.z ||
             ro.position.y + ro.size.y <= ro.clipRect.y ||
             ro.position.y >= ro.clipRect.y + ro.clipRect.w);
        CHECK_FALSE(clippedOut);
    }
    CHECK(rings == 1);

    // …and it reaches the SCREEN. Everything above is the model; this is the
    // picture, drawn the way an application draws it. A ring that is emitted
    // correctly and rasterises to nothing is exactly what "no highlight at all"
    // looks like, and none of the numbers above would have noticed.
    HE::sw::Image img;
    img.resize(600, 200);
    img.clear(20, 20, 24, 255);
    HE::sw::draw(img, out);
    int amber = 0;
    for (int y = 20; y < 80; ++y)
        for (int x = 20; x < 400; ++x)
        {
            std::uint8_t r, g, b, a;
            img.pixel(x, y, r, g, b, a);
            if (r > 150 && g > 100 && b < 110) ++amber;
        }
    INFO("amber pixels of the focus ring: " << amber);
    CHECK(amber > 200);   // a 324x38 outline is well over a thousand

    if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
        if (FILE* f = std::fopen((std::string(dir) + "/search_focus.ppm").c_str(), "wb"))
        {
            std::fprintf(f, "P6\n%d %d\n255\n", img.width, img.height);
            for (std::size_t i = 0; i + 3 < img.rgba.size(); i += 4)
                std::fwrite(&img.rgba[i], 1, 3, f);
            std::fclose(f);
        }
}

TEST_CASE("Engine components: the contact sheet")
{
    const std::filesystem::path dir =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Widgets";
    REQUIRE(std::filesystem::is_directory(dir));

    std::vector<std::string> names;
    for (const auto& e : std::filesystem::recursive_directory_iterator(dir))
        if (e.path().extension() == ".hasset")
            names.push_back(std::filesystem::relative(e.path(), dir).generic_string());
    std::sort(names.begin(), names.end());
    // The example looks are whole screens, not components for a slot: they get
    // a sheet of their own below.
    std::erase_if(names, [](const std::string& n) { return n.rfind("Examples/", 0) == 0; });

    // The manager reads assets relative to a content root; pointing it at the
    // EngineContent root is what makes "Widgets/Card.hasset" the same file the
    // editor addresses as "Engine/Widgets/Card.hasset".
    ContentManager cm((std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());

    // One column, and each slot is as tall as the component was AUTHORED. A
    // uniform slot would stretch a 62-pixel form row to two hundred and show a
    // label floating in a void — a picture of the sheet's own arithmetic rather
    // than of the component.
    constexpr int kW = 520, kPad = 14;
    struct Slot { std::string path; int y = 0, h = 0; };
    std::vector<Slot> slots;
    int cursor = kPad;
    for (const std::string& file : names)
    {
        const std::string rel = "Widgets/" + file;
        const UIWidgetAsset* a = cm.getWidget(cm.loadAsset(rel));
        REQUIRE(a);
        HE::UIWidgetTree probe;
        // Read out NOW: the next loadAsset moves the dense asset vector and this
        // pointer with it.
        REQUIRE(HE::uiWidgetTreeFromJson(a->treeJson, probe));
        const int h = static_cast<int>(probe.canvasHeight);
        slots.push_back({ rel, cursor, h });
        cursor += h + kPad;
    }
    const int total = cursor;

    HE::UIWidgetTree sheet;
    sheet.canvasWidth = static_cast<float>(kW);
    sheet.canvasHeight = static_cast<float>(total);
    sheet.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    for (const Slot& s : slots)
    {
        const int ref = sheet.add(HE::UIWidgetType::WidgetRef);
        auto* r = dynamic_cast<HE::UIWidgetRef*>(sheet.find(ref));
        REQUIRE(r);
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->posX = kPad;
        r->posY = static_cast<float>(s.y);
        r->sizeX = kW - 2.0f * kPad;
        r->sizeY = static_cast<float>(s.h);
        r->widgetPath = s.path;
    }

    registerWidget(cm, sheet);
    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(static_cast<float>(kW), static_cast<float>(total), out);

    // Every slot draws something. A component that grafted but laid itself out
    // off its own canvas would leave an empty band, and a band is checkable
    // where "it looks wrong" is not.
    for (const Slot& s : slots)
    {
        CAPTURE(s.path);
        int drawn = 0;
        for (const auto& ro : out)
            if (ro.position.y >= static_cast<float>(s.y) &&
                ro.position.y <  static_cast<float>(s.y + s.h)) ++drawn;
        CHECK(drawn > 0);
    }

    // The manager's OWN mode, not a guess at it: createWidget resolves the roles
    // against whatever mode is in force, so a sheet painted in the other one is
    // dark text on a light page and reads as a broken library. (It read exactly
    // that way the first time, and the components were fine.)
    const glm::vec4 bg = wm.theme().colorFor(HE::UIThemeRole::Background, wm.themeMode());
    HE::sw::Image img;
    img.resize(kW, total);
    img.clear(static_cast<uint8_t>(bg.r * 255.0f), static_cast<uint8_t>(bg.g * 255.0f),
              static_cast<uint8_t>(bg.b * 255.0f), 255);
    HE::sw::draw(img, out);
    const std::filesystem::path shot =
        std::filesystem::temp_directory_path() / "he_components.ppm";
    if (FILE* f = std::fopen(shot.string().c_str(), "wb"))
    {
        std::fprintf(f, "P6\n%d %d\n255\n", img.width, img.height);
        for (std::size_t i = 0; i + 3 < img.rgba.size(); i += 4)
            std::fwrite(&img.rgba[i], 1, 3, f);
        std::fclose(f);
        MESSAGE("component sheet written to " << shot.string());
    }
}

// The example looks: one screen, nine rows of widget_gen's table. What is worth
// pinning is the claim they exist to make — the SAME tree every time, and a
// look that is nothing but property values — plus that each is readable and its
// buttons answer the pointer. No picture from here: through HE::sw::draw the
// buttons came out white and every text in one face (presumably the state
// effects' material and the Engine/ font paths; not looked into), so the picture
// is taken on a real backend (HE_DUMP_UITEST=look, docs/images/widget-342-example-looks-metal.png).
TEST_CASE("Engine components: the example looks are one tree in nine dresses")
{
    const std::filesystem::path root = std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent";
    REQUIRE(std::filesystem::is_directory(root / "Widgets" / "Examples"));
    std::vector<std::string> names;
    for (const auto& e : std::filesystem::directory_iterator(root / "Widgets" / "Examples"))
        if (e.path().extension() == ".hasset") names.push_back(e.path().filename().string());
    std::sort(names.begin(), names.end());
    REQUIRE(names.size() == 9);

    std::vector<std::string> shape;   // type and name of every element but the window strip's
    for (std::size_t n = 0; n < names.size(); ++n)
    {
        CAPTURE(names[n]);
        ContentManager cm(root.string());
        WidgetManager wm;
        const int id = createShown(wm, cm, ("Widgets/Examples/" + names[n]).c_str());
        REQUIRE(id != 0);
        const HE::UIWidgetTree& t = *wm.tree(id);

        std::vector<std::string> mine;
        int start = 0;
        for (const auto& ep : t.elements)
        {
            if (!ep) continue;
            // No look brings an image or a material: that is the whole point.
            CHECK(ep->type() != HE::UIWidgetType::Image);
            CHECK(ep->material.empty());
            if (ep->name == "Start") start = ep->id;
            if (ep->name == "Title Bar" || ep->name == "Close" || ep->name == "X") continue;
            mine.push_back(std::to_string(static_cast<int>(ep->type())) + ":" + ep->name);
        }
        if (shape.empty()) shape = mine;
        CHECK(mine == shape);
        for (const HE::UIContrastFinding& f : HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }))
        {
            const HE::UIElement* e = t.find(f.elementId);
            FAIL_CHECK("unreadable: " << (e ? e->name : "?") << " at " << f.ratio << ", needs " << f.required);
        }

        // The middle of the first button (the card is centred on 960 x 600).
        // Every look says what a hovered button does, and hovering changes what
        // is drawn. (Not WHAT it changes to: a sheen moves with the clock.)
        REQUIRE(start != 0);
        const HE::UIStateEffect& hover =
            t.find(start)->stateEffects[static_cast<int>(HE::UIEffectState::Hovered)];
        CHECK((hover.tint.a > 0.0f || hover.glow.a > 0.0f || hover.sheen > 0.0f || hover.scale != 1.0f));
        std::vector<UIRenderObject> rest, out;
        wm.extract(960.0f, 600.0f, rest);
        wm.processPointer(960.0f, 600.0f, 315.0f, 445.0f, false, true);
        CHECK(wm.hoveredElement(id) == start);
        wm.extract(960.0f, 600.0f, out);
        CHECK(out.size() > 15);
        CHECK_FALSE(out == rest);
    }
}

// The whole path, end to end, in the one shape that has bitten this codebase
// twice: a PACKAGED build. A page embeds a component by the "Engine/…" path,
// and a shipped game has no EditorDeps at all — the component has to be inside
// the .hpak and the path has to resolve out of its index, or the page draws its
// slot and nothing in it. That is exactly how GameInstance.hcode and the
// path-index bug presented, and neither showed up in the editor.
TEST_CASE("Engine components: a page that embeds one survives being packaged")
{
    const std::filesystem::path src =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent";
    REQUIRE(std::filesystem::is_directory(src / "Widgets"));

    const auto tmp        = std::filesystem::temp_directory_path();
    const auto contentDir = tmp / "he_test_comp_content";
    const auto outputDir  = tmp / "he_test_comp_out";
    std::filesystem::remove_all(contentDir);
    std::filesystem::remove_all(outputDir);
    std::filesystem::create_directories(contentDir);

    // A page with one WidgetRef at a shipped component, told what to say.
    const char* kComponent = "Engine/Widgets/Card.hasset";
    {
        HE::UIWidgetTree page;
        page.canvasWidth = 400.0f; page.canvasHeight = 300.0f;
        page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int ref = page.add(HE::UIWidgetType::WidgetRef);
        auto* r = dynamic_cast<HE::UIWidgetRef*>(page.find(ref));
        REQUIRE(r);
        HE::uiSetAnchorPreset(*r, 0); r->pivotX = r->pivotY = 0.0f;
        r->sizeX = 320.0f; r->sizeY = 180.0f;
        r->widgetPath = kComponent;
        const HE::UIPropValue v = HE::UIPropValue::ofString("Packaged");
        r->setParamValue("Title", &v);

        ContentManager author(contentDir.string());
        UIWidgetAsset a;
        a.type     = HE::AssetType::Widget;
        a.name     = "Page";
        a.path     = "Page.hasset";
        a.id       = HE::UUID{ 0x00000000000009A1ULL, 0x0000000000000001ULL };
        a.treeJson = HE::uiWidgetTreeToJson(page);
        REQUIRE(author.saveAsset(a));
    }

    ExportSettings settings;
    settings.compress         = false;
    settings.engineContentDir = src;
    const auto result = ProjectExporter::exportProject(
        contentDir, "CompGame", "", outputDir, settings);
    REQUIRE(result.success);

    // From here on, only the pak exists — the way a shipped game sees the world.
    // Scoped: ContentManager keeps the .hpak open for as long as it lives, and
    // Windows — unlike the two systems this was written and run on first —
    // refuses to remove a directory holding a file someone still has open.
    // The mounted manager has to be gone before the cleanup below, not merely
    // unused.
    {
        ContentManager cm;
        REQUIRE(cm.mountPak((outputDir / "CompGame.hpak").string()));
        REQUIRE(cm.loadAsset(kComponent) != HE::UUID{});

        WidgetManager wm;
        const int id = createShown(wm, cm, "Page.hasset");
        REQUIRE(id != 0);
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 300.0f, out);

        // Eight glyphs for "Packaged". Nine would be the component's own "Card"
        // plus its body line, and zero would be the slot with nothing grafted
        // into it — which is what both of the earlier bugs looked like.
        CHECK(glyphsBetween(out, 0.0f, 300.0f) >= 8);
        int packaged = 0;
        for (const auto& ro : out) if (ro.type == 2 && ro.position.y < 60.0f) ++packaged;
        CHECK(packaged == 8);
    }

    std::filesystem::remove_all(contentDir);
    std::filesystem::remove_all(outputDir);
}
#endif // HE_EDITOR_DEPS_DIR

// A declaration missing either half names nothing. Kept out at LOAD time rather
// than skipped at apply time, so the host's panel never grows a row that writes
// into the void.
TEST_CASE("Parameters: a half-written declaration does not survive loading")
{
    HE::UIWidgetTree t = labelledRow();
    t.params.push_back({ "",     1, "Text", "" });   // no name
    t.params.push_back({ "Nope", 1, "",     "" });   // no property
    t.params.push_back({ "Zero", 0, "Text", "" });   // no element
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.params.size() == 1);
    CHECK(back.params[0].name == "Label");
}

// …for whoever USES the component. The author's own document is read with
// KeepUnfinished, because "Add Parameter" makes exactly such a row (no property
// yet, no element when nothing was selected) and the designer's undo snapshot,
// its load and the MCP tools all go through this reader. Read strictly, an undo
// onto a snapshot holding the fresh row lost it (Thema 141).
TEST_CASE("Parameters: the author's own document keeps a half-written declaration")
{
    HE::UIWidgetTree t = labelledRow();
    t.params.push_back({ "",          1, "Text", "" });
    t.params.push_back({ "Nope",      1, "",     "half" });
    t.params.push_back({ "Parameter", 0, "",     "" });   // what Add Parameter makes
    const std::string json = HE::uiWidgetTreeToJson(t);

    HE::UIWidgetTree kept;
    REQUIRE(HE::uiWidgetTreeFromJson(json, kept, HE::UIWidgetParamRead::KeepUnfinished));
    REQUIRE(kept.params.size() == 4);
    CHECK(kept.params[0].name == "Label");
    CHECK(kept.params[1].name.empty());
    CHECK(kept.params[1].property == "Text");
    CHECK(kept.params[2].name == "Nope");
    CHECK(kept.params[2].elementId == 1);
    CHECK(kept.params[2].property.empty());
    CHECK(kept.params[2].help == "half");
    CHECK(kept.params[3].name == "Parameter");
    CHECK(kept.params[3].elementId == 0);
    // Writing it again is byte-identical: nothing about the half rows changes
    // on the way through, so an undo snapshot compares equal to its source.
    CHECK(HE::uiWidgetTreeToJson(kept) == json);

    // The default is still the consumer's, and still drops all three.
    HE::UIWidgetTree used;
    REQUIRE(HE::uiWidgetTreeFromJson(json, used));
    REQUIRE(used.params.size() == 1);
    CHECK(used.params[0].name == "Label");
}

// ── The timeline's arithmetic ────────────────────────────────────────────────
// The strip itself needs a window, but the part of it that can be wrong in a way
// nobody notices — a ruler whose labels crowd, a zoom that slides the view out
// from under the pointer — is arithmetic, and arithmetic can be pinned.
TEST_CASE("Timeline ruler: labels stay on the 1-2-5 ladder and keep their distance")
{
    // The rung below the one that was picked: 1 → 0.5, 2 → 1, 5 → 2. What the
    // function must NOT have returned, because it would crowd the labels.
    auto rungBelow = [](float mant, float decade)
    {
        if (mant < 1.5f) return 0.5f * decade;
        if (mant < 3.0f) return 1.0f * decade;
        return 2.0f * decade;
    };

    // Every rung, at every magnitude, across five orders of pixels-per-second.
    for (float pps = 4.0f; pps < 400000.0f; pps *= 1.17f)
    {
        const float step   = HE::Ed::uiTimelineTickStep(pps, 64.0f);
        const float decade = std::pow(10.0f, std::floor(std::log10(step) + 1e-4f));
        const float mant   = step / decade;

        // The mantissa is 1, 2 or 5 — never 3, never 7. A tick marked 0.3 is
        // one nobody can read a quarter-second off.
        CHECK((std::fabs(mant - 1.0f) < 0.02f ||
               std::fabs(mant - 2.0f) < 0.02f ||
               std::fabs(mant - 5.0f) < 0.05f));
        // Far enough apart to read…
        CHECK(step * pps >= 64.0f * 0.999f);
        // …and no further: the rung below would have crowded them.
        CHECK(rungBelow(mant, decade) * pps < 64.0f * 1.001f);
    }
    // A lane one pixel wide while a panel is being dragged must not divide by
    // zero or hand back an infinity that walks into the ruler's loop.
    const float degenerate = HE::Ed::uiTimelineTickStep(0.0f, 64.0f);
    CHECK(std::isfinite(degenerate));
    CHECK(degenerate > 0.0f);
}

TEST_CASE("Timeline view: seconds and pixels agree in both directions")
{
    HE::Ed::UITimelineView v{ /*laneX*/ 300.0f, /*laneW*/ 600.0f, /*duration*/ 2.0f };

    // At fit, the clip spans the lane exactly.
    CHECK(v.xOf(0.0f) == doctest::Approx(300.0f));
    CHECK(v.xOf(2.0f) == doctest::Approx(900.0f));

    // Zoomed and scrolled, a time still round-trips through pixels.
    v.zoom = 4.0f;
    v.scroll = 0.75f;
    for (float t = 0.75f; t <= 1.25f; t += 0.05f)
        CHECK(v.tOf(v.xOf(t)) == doctest::Approx(t).epsilon(0.001));

    // And what comes back is always a time IN the clip: everything asking is
    // asking "what moment did the pointer land on".
    CHECK(v.tOf(-10000.0f) == doctest::Approx(0.0f));
    CHECK(v.tOf(10000.0f) == doctest::Approx(2.0f));
}

TEST_CASE("Timeline view: zooming leaves the anchored moment under the pointer")
{
    HE::Ed::UITimelineView v{ 300.0f, 600.0f, 10.0f };
    const float anchor = 700.0f;              // some pixel inside the lane
    const float before = v.tOf(anchor);

    v.zoomAt(6.0f, anchor);
    CHECK(v.tOf(anchor) == doctest::Approx(before).epsilon(0.002));
    v.zoomAt(20.0f, anchor);
    CHECK(v.tOf(anchor) == doctest::Approx(before).epsilon(0.002));

    // Zooming out stops at fit rather than sliding off into empty time, and
    // fit has nothing to scroll.
    v.zoomAt(0.2f, anchor);
    CHECK(v.zoom == doctest::Approx(1.0f));
    CHECK(v.scroll == doctest::Approx(0.0f));
}

TEST_CASE("Timeline view: the right edge never runs past the clip")
{
    HE::Ed::UITimelineView v{ 0.0f, 600.0f, 4.0f };
    v.zoom = 2.0f;
    v.scroll = 99.0f;
    v.clampScroll();
    // Half the clip visible → the furthest left edge is halfway in.
    CHECK(v.scroll == doctest::Approx(2.0f));
    CHECK(v.scroll + v.visibleSpan() == doctest::Approx(4.0f));

    // Shortening the clip under a scrolled view pulls it back rather than
    // leaving the lane pointing past the end (Length is a live drag).
    v.duration = 1.0f;
    v.clampScroll();
    CHECK(v.scroll == doctest::Approx(0.5f));
}

TEST_CASE("Timeline snap: a pointer near a moment people aim at lands on it (Thema 107)")
{
    // The fade from Thema 107: a one-second clip, a key at 0, a lane 795 px
    // wide. Dropping the second key "at the end" leaves the hand a few pixels
    // short of it — at 1 s over 795 px, 6 px is 7.5 ms.
    HE::Ed::UITimelineView v{ 0.0f, 795.0f, 1.0f };
    const float tol = 6.0f / v.pixelsPerSecond();
    const std::vector<float> targets{ 0.0f, 1.0f };

    CHECK(HE::Ed::uiTimelineSnap(v.tOf(791.0f), targets, tol) == 1.0f);   // 4 px short
    CHECK(HE::Ed::uiTimelineSnap(v.tOf(3.0f),   targets, tol) == 0.0f);
    // Nowhere near anything: the pointer's own moment, untouched. This is the
    // 0.0503 s the user's key ended up at — 40 px in, a real choice, not a slip.
    const float mid = v.tOf(40.0f);
    CHECK(HE::Ed::uiTimelineSnap(mid, targets, tol) == doctest::Approx(40.0f / 795.0f));

    // The nearer of two wins, whichever order they are listed in.
    CHECK(HE::Ed::uiTimelineSnap(0.50f, { 0.46f, 0.52f }, 0.05f) == 0.52f);
    CHECK(HE::Ed::uiTimelineSnap(0.50f, { 0.52f, 0.46f }, 0.05f) == 0.52f);
    // Exactly one tolerance away still counts; nothing listed changes nothing.
    CHECK(HE::Ed::uiTimelineSnap(0.50f, { 0.75f }, 0.25f) == 0.75f);
    CHECK(HE::Ed::uiTimelineSnap(0.50f, {}, 0.25f) == 0.50f);

    // The pull is the same few PIXELS at every zoom: zoomed 20x, the same
    // 6 px are a twentieth of the time, so a key 10 ms from the end — plainly
    // separate on screen — is no longer dragged onto it.
    v.zoom = 20.0f;
    v.scroll = v.maxScroll();
    const float tolZoomed = 6.0f / v.pixelsPerSecond();
    CHECK(HE::Ed::uiTimelineSnap(0.99f, targets, tolZoomed) == 0.99f);
    CHECK(HE::Ed::uiTimelineSnap(0.9997f, targets, tolZoomed) == 1.0f);
}

TEST_CASE("Timeline view: playback brings the playhead back into view")
{
    HE::Ed::UITimelineView v{ 0.0f, 600.0f, 10.0f };
    v.zoom = 5.0f;                 // two seconds visible
    v.scroll = 0.0f;

    v.reveal(1.0f);                // already visible → nothing moves
    CHECK(v.scroll == doctest::Approx(0.0f));

    v.reveal(5.0f);                // gone past the edge → centred on it
    CHECK(v.scroll == doctest::Approx(4.0f));
    CHECK(v.tOf(v.xOf(5.0f)) == doctest::Approx(5.0f).epsilon(0.001));

    // …and centring never scrolls past the end.
    v.reveal(10.0f);
    CHECK(v.scroll == doctest::Approx(8.0f));
}

// ═══ B7: files dragged in from the desktop ═══════════════════════════════════

namespace
{
// A drop zone with a caption lying across it, an inert panel beside it, and a
// graph that writes what it was given into the caption while counting the
// events. The caption is the point: the pointer meets IT, and the zone is what
// accepts — if the drop did not travel up, nothing would ever hear it.
struct DropFixture
{
    HE::UIWidgetTree  tree;
    HorizonCode::Graph graph;
    int zone = 0, caption = 0, inert = 0;

    DropFixture()
    {
        tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
        tree.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

        zone = tree.add(HE::UIWidgetType::Panel);
        {
            HE::UIElement& e = *tree.find(zone);
            e.name = "Zone"; e.acceptsDrop = true;
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 300.0f;
        }
        caption = tree.add(HE::UIWidgetType::Text);
        {
            HE::UIElement& e = *tree.find(caption);
            e.parentId = zone; e.name = "Caption";
            e.setProp("Text", HE::UIPropValue::ofString(""));
            e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
            // Inset, not filling: the ring has to be provably on the ZONE, and
            // a caption whose rect is the zone's rect could not tell the two
            // apart — the assertion would pass either way, which is the same as
            // not making it.
            HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
            HE::uiSetAnchorInsetsX(e, 20.0f, 20.0f);
            HE::uiSetAnchorInsetsY(e, 20.0f, 20.0f);
        }
        inert = tree.add(HE::UIWidgetType::Panel);
        {
            HE::UIElement& e = *tree.find(inert);
            e.name = "Inert";
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 200.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 300.0f;
        }

        HorizonCode::Variable count;
        count.name = "count"; count.type = PinType::Int;
        graph.variables.push_back(count);

        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnFileDropped";
        ev.elem = zone; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = graph.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = caption;
        set.s = "Text"; set.propType = PinType::String;
        const int setId = graph.addNode(set);
        REQUIRE(graph.connect(evId, 0, setId, 0));   // exec
        REQUIRE(graph.connect(evId, 1, setId, 2));   // the path → the caption

        // …and one up on the counter, so "one event per file" is a number and
        // not an impression.
        HorizonCode::Node get; get.type = NodeType::GetVariable; get.s = "count";
        get.propType = PinType::Int;
        const int getId = graph.addNode(get);
        HorizonCode::Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
        const int oneId = graph.addNode(one);
        HorizonCode::Node add; add.type = NodeType::Add;
        const int addId = graph.addNode(add);
        HorizonCode::Node inc; inc.type = NodeType::SetVariable; inc.s = "count";
        inc.propType = PinType::Int;
        const int incId = graph.addNode(inc);
        REQUIRE(graph.connect(getId, 0, addId, 0));
        REQUIRE(graph.connect(oneId, 0, addId, 1));
        REQUIRE(graph.connect(setId, 1, incId, 0));  // exec, after the caption
        REQUIRE(graph.connect(addId, 2, incId, 2));
    }
};

// The drop ring: an outlined rectangle with no fill, in the drop colour rather
// than the focus one. Counting THAT is what tells the two rings apart.
int countDropRings(const std::vector<UIRenderObject>& out)
{
    int n = 0;
    for (const UIRenderObject& o : out)
        if (o.borderWidth > 0.0f && o.color.a <= 0.001f && o.borderColor.b > 0.9f)
            ++n;
    return n;
}
}

TEST_CASE("Drop: the file lands on the element that ACCEPTS it, not on the one it was let go over")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DropFixture f;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);

    // Let go over the CAPTION, which accepts nothing. The zone under it does,
    // and that is where the event has to arrive.
    CHECK(wm.processDrop(400.0f, 300.0f, 100.0f, 150.0f, { "/tmp/a.txt" }));
    auto captionText = [&] { return wm.tree(id)->find(f.caption)->getProp("Text").s; };
    CHECK(captionText() == "/tmp/a.txt");
    CHECK(rt.getVariable(inst, "count").i == 1);

    // Beside it, over a panel that never said it takes drops: nothing hears it,
    // and the caption keeps what it had. An element that has not opted in is
    // transparent to a drop, which is the whole meaning of the flag.
    CHECK_FALSE(wm.processDrop(400.0f, 300.0f, 300.0f, 150.0f, { "/tmp/b.txt" }));
    CHECK(captionText() == "/tmp/a.txt");
    CHECK(rt.getVariable(inst, "count").i == 1);

    // Three files at once are three events. A drop of many is one gesture and
    // many answers — the last one is what the caption ends up showing.
    CHECK(wm.processDrop(400.0f, 300.0f, 100.0f, 150.0f,
                         { "/tmp/1.txt", "/tmp/2.txt", "/tmp/3.txt" }));
    CHECK(rt.getVariable(inst, "count").i == 4);
    CHECK(captionText() == "/tmp/3.txt");

    // An empty drop is not a drop. The OS sends the end of a drag that carried
    // nothing too, and firing on it would be an application opening a file it
    // was never given.
    CHECK_FALSE(wm.processDrop(400.0f, 300.0f, 100.0f, 150.0f, {}));
    CHECK(rt.getVariable(inst, "count").i == 4);
}

// ── The application's menu bar (plan A6) ─────────────────────────────────────
namespace
{
    // A bar with two menus, the first of which has a separator in it — enough
    // shape for every question below and no more.
    std::vector<HE::AppMenu> sampleMenuBar()
    {
        HE::AppMenu file;
        file.id = "file"; file.label = "File";
        file.items.push_back({ "new",  "New",   false });
        file.items.push_back({ "open", "Open…", false });
        file.items.push_back({ "",     "",      true  });
        file.items.push_back({ "quit", "Quit",  false });
        HE::AppMenu edit;
        edit.id = "edit"; edit.label = "Edit";
        edit.items.push_back({ "undo", "Undo", false });
        return { file, edit };
    }
}

TEST_CASE("The menu bar grows with the reader's text size, drawing and hit test together")
{
    // The bar is chrome and does not scale with any canvas — but a reader who
    // enlarged the text and got a menu that stayed tiny has been sold half a
    // feature. The risk is the same one as everywhere else in B10, and it is why
    // the seven constants became one bundle: a bar drawn taller than the band it
    // answers clicks in is worse than a small bar.
    WidgetManager wm;
    wm.setMenuBar(sampleMenuBar());
    const float h100 = wm.menuBarHeight();
    float x100 = 0.0f, w100 = 0.0f;
    REQUIRE(wm.menuTitleBox(1, x100, w100));   // "Edit", the second one

    wm.setFontScale(2.0f);
    const float h200 = wm.menuBarHeight();
    CHECK(h200 > h100);
    float x200 = 0.0f, w200 = 0.0f;
    REQUIRE(wm.menuTitleBox(1, x200, w200));
    CHECK(w200 > w100);   // a wider word wants a wider title
    CHECK(x200 > x100);   // …and pushes the one beside it along

    // What is DRAWN is that same height, which is the whole point of the bundle.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 300.0f, out);
    bool drawnBar = false;
    for (const UIRenderObject& o : out)
        if (o.size.x == doctest::Approx(400.0f) && o.size.y == doctest::Approx(h200))
            drawnBar = true;
    CHECK(drawnBar);

    // And the pointer agrees. The row that matters is the band the bar GREW
    // into: at 100 % it was under the bar and hit nothing, and it has to open a
    // menu now, or the strip is drawn somewhere it cannot be clicked.
    const float grownY = (h100 + h200) * 0.5f;
    const float midX   = x200 + w200 * 0.5f;
    REQUIRE(wm.processPointer(400.0f, 300.0f, midX, grownY, true, true));
    CHECK(wm.openMenu() == 1);

    // The same point on a bar that was never enlarged opens nothing, which is
    // what makes the line above a statement about the SIZE and not about a
    // manager that opens a menu wherever it is poked.
    WidgetManager small;
    small.setMenuBar(sampleMenuBar());
    small.processPointer(400.0f, 300.0f, midX, grownY, true, true);
    CHECK(small.openMenu() == -1);
}

TEST_CASE("The menu bar opens on a title, chooses on release, and closes on Escape")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A page underneath, so "the bar eats its own band" is a claim about
    // something rather than about an empty screen.
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = tree.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *tree.find(panel);
        e.name = "Under";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 300.0f;
    }
    registerWidget(cm, tree, nullptr);
    HorizonCode::Runtime rt;
    // The menu belongs to the APPLICATION, so its entries arrive at the
    // application's own script — the same door a drop nobody accepted uses.
    HorizonCode::Graph app;
    {
        HorizonCode::Variable chosen;
        chosen.name = "chosen"; chosen.type = PinType::String;
        app.variables.push_back(chosen);
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnMenuItem";
        ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = app.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "chosen";
        set.propType = PinType::String;
        const int setId = app.addNode(set);
        REQUIRE(app.connect(evId, 0, setId, 0));
        REQUIRE(app.connect(evId, 1, setId, 2));
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(app);
    REQUIRE(gi != 0);

    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    (void)panel;

    wm.setMenuBar(sampleMenuBar());
    CHECK(wm.menuBarHeight() > 0.0f);
    CHECK(wm.openMenu() == -1);

    const float barMid = wm.menuBarHeight() * 0.5f;
    // Press on "File" opens it, and the press is not a click on the page below:
    // a bar the page can be clicked through would not be a bar.
    CHECK(wm.processPointer(400.0f, 300.0f, 20.0f, barMid, true, true));
    CHECK(wm.openMenu() == 0);
    CHECK(wm.hasLayer());
    // Releasing on the title keeps it open — that release belongs to the press
    // that opened the menu, and closing there makes a menu impossible to use.
    wm.processPointer(400.0f, 300.0f, 20.0f, barMid, false, true);
    CHECK(wm.openMenu() == 0);

    // Down the list to "Open…", and let go: the id arrives, not the label.
    const float itemY = wm.menuBarHeight() + 12.0f + 24.0f;   // second row
    wm.processPointer(400.0f, 300.0f, 30.0f, itemY, true, true);
    wm.processPointer(400.0f, 300.0f, 30.0f, itemY, false, true);
    CHECK(wm.openMenu() == -1);          // choosing closes it
    CHECK_FALSE(wm.hasLayer());
    CHECK(rt.getVariable(gi, "chosen").s == "open");   // the id, not the label

    // Escape closes an open menu, through the same door that closes a dialog.
    wm.processPointer(400.0f, 300.0f, 20.0f, barMid, true, true);
    CHECK(wm.openMenu() == 0);
    CHECK(wm.closeTopLayer());
    CHECK(wm.openMenu() == -1);
    CHECK_FALSE(wm.hasLayer());
}

TEST_CASE("Walking onto the next title switches menus without letting go")
{
    // The one thing a menu BAR does that a dropdown cannot. Without it a menu
    // bar is a row of separate dropdowns, and everyone can feel the difference
    // even if nobody names it.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    wm.setMenuBar(sampleMenuBar());

    const float barMid = wm.menuBarHeight() * 0.5f;
    wm.processPointer(400.0f, 300.0f, 20.0f, barMid, true, true);
    REQUIRE(wm.openMenu() == 0);
    // The button is still down, and the pointer moves onto "Edit". (Its box
    // starts where "File"'s ends, which is why the x is asked for rather than
    // guessed — a title is as wide as its word.)
    float ex = 0.0f, ew = 0.0f;
    REQUIRE(wm.menuTitleBox(1, ex, ew));
    wm.processPointer(400.0f, 300.0f, ex + ew * 0.5f, barMid, true, true);
    CHECK(wm.openMenu() == 1);
    // …and there is still exactly ONE layer: switching is not closing and
    // opening, or the page underneath would flicker back into reach between them.
    CHECK(wm.hasLayer());
    wm.closeTopLayer();
    CHECK_FALSE(wm.hasLayer());
}

TEST_CASE("A separator is a line, not a row that can be chosen")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    wm.setMenuBar(sampleMenuBar());

    // Drawn: the strip, its two titles and — once open — the card and its rows.
    std::vector<UIRenderObject> before;
    wm.extract(400.0f, 300.0f, before);
    const std::size_t closed = before.size();

    wm.processPointer(400.0f, 300.0f, 20.0f, wm.menuBarHeight() * 0.5f, true, true);
    REQUIRE(wm.openMenu() == 0);
    std::vector<UIRenderObject> after;
    wm.extract(400.0f, 300.0f, after);
    CHECK(after.size() > closed);      // the open menu is drawn over the page

    // Releasing on the separator's line chooses nothing and leaves the menu
    // open: it has no id, so there is nothing it could mean.
    const float sepY = wm.menuBarHeight() + 24.0f * 2.0f + 3.0f;
    wm.processPointer(400.0f, 300.0f, 30.0f, sepY, true, true);
    wm.processPointer(400.0f, 300.0f, 30.0f, sepY, false, true);
    CHECK(wm.openMenu() == 0);
}

// ── enabled / checked (plan A6, nachgereicht) ────────────────────────────────
TEST_CASE("A greyed-out entry cannot be chosen, by click or by chord")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    HorizonCode::Graph app;
    {
        HorizonCode::Variable chosen;
        chosen.name = "chosen"; chosen.type = PinType::String;
        app.variables.push_back(chosen);
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnMenuItem";
        ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = app.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "chosen";
        set.propType = PinType::String;
        const int setId = app.addNode(set);
        REQUIRE(app.connect(evId, 0, setId, 0));
        REQUIRE(app.connect(evId, 1, setId, 2));
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(app);
    REQUIRE(gi != 0);

    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<HE::AppMenu> bar = sampleMenuBar();
    bar[0].items[1].shortcut = "Ctrl+O";     // "Open…", which is about to go grey
    wm.setMenuBar(bar);
    REQUIRE(wm.setMenuItemEnabled("open", false));
    CHECK_FALSE(wm.menuItemEnabled("open"));
    CHECK(wm.menuItemEnabled("new"));
    // An id nothing carries is not an entry that exists and is off.
    CHECK_FALSE(wm.setMenuItemEnabled("nosuch", false));

    // Releasing on it chooses nothing and leaves the menu open — exactly what a
    // separator does, because neither can be chosen.
    const float barMid = wm.menuBarHeight() * 0.5f;
    wm.processPointer(400.0f, 300.0f, 20.0f, barMid, true, true);
    REQUIRE(wm.openMenu() == 0);
    const float rowY = wm.menuBarHeight() + 24.0f * 1.5f;   // the middle of "Open…"
    wm.processPointer(400.0f, 300.0f, 30.0f, rowY, true, true);
    wm.processPointer(400.0f, 300.0f, 30.0f, rowY, false, true);
    CHECK(wm.openMenu() == 0);
    CHECK(rt.getVariable(gi, "chosen").s.empty());

    // …and the chord is swallowed rather than passed on. TRUE with nothing
    // fired: the key belonged to a menu that has just said it cannot act, and
    // letting it through would fire whatever the game binds to Ctrl+O at
    // exactly that moment.
    CHECK(wm.fireMenuShortcut("O", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s.empty());
    // Whose chord it is does not change with the state of the entry — that
    // question is about the bar, not about what the row can do today.
    CHECK(wm.menuShortcutTarget("O", true, false, false) == "open");

    // Switched back on, both doors work again.
    REQUIRE(wm.setMenuItemEnabled("open", true));
    CHECK(wm.fireMenuShortcut("O", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "open");
}

TEST_CASE("A tick is drawn, and setting one leaves an open menu open")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    wm.setMenuBar(sampleMenuBar());

    wm.processPointer(400.0f, 300.0f, 20.0f, wm.menuBarHeight() * 0.5f, true, true);
    REQUIRE(wm.openMenu() == 0);
    std::vector<UIRenderObject> plain;
    wm.extract(400.0f, 300.0f, plain);

    CHECK_FALSE(wm.menuItemChecked("new"));
    REQUIRE(wm.setMenuItemChecked("new", true));
    CHECK(wm.menuItemChecked("new"));
    // The menu the person is reading stays open. This is the whole reason these
    // two do not go through setMenuBar: greying out Paste as the clipboard
    // empties must not shut the menu it is being read in.
    CHECK(wm.openMenu() == 0);

    std::vector<UIRenderObject> ticked;
    wm.extract(400.0f, 300.0f, ticked);
    // Exactly one more quad: the mark. Not a glyph — the shipped font has no
    // check — so it is the same filled square UICheckBox draws.
    CHECK(ticked.size() == plain.size() + 1);

    REQUIRE(wm.setMenuItemChecked("new", false));
    std::vector<UIRenderObject> unticked;
    wm.extract(400.0f, 300.0f, unticked);
    CHECK(unticked.size() == plain.size());
}

// ── Shortcuts (plan B10) ─────────────────────────────────────────────────────
TEST_CASE("A chord is a set of modifiers and one key, however it is spelled")
{
    HE::UIShortcut s;

    // The plain reading, and the canonical spelling back out of it.
    REQUIRE(HE::uiParseShortcut("Ctrl+Shift+S", s));
    CHECK(s.key == "S");
    CHECK(s.ctrl);
    CHECK(s.shift);
    CHECK_FALSE(s.alt);
    CHECK(HE::uiFormatShortcut(s) == "Ctrl+Shift+S");

    // The modifiers are a SET: a file somebody typed in the other order is the
    // same chord, and rejecting it would be rejecting a correct file. Case and
    // spaces go the same way.
    HE::UIShortcut other;
    REQUIRE(HE::uiParseShortcut("shift + ctrl + s", other));
    CHECK(other == s);

    // Cmd IS Ctrl here — one flag, so an application writes the chord once and
    // gets Ctrl on Windows and Command on a Mac out of the same text.
    HE::UIShortcut mac;
    REQUIRE(HE::uiParseShortcut("Cmd+Shift+S", mac));
    CHECK(mac == s);
    for (const char* alias : { "Command+S", "Meta+S", "Super+S", "Win+S", "Control+S" })
    {
        HE::UIShortcut a;
        REQUIRE_MESSAGE(HE::uiParseShortcut(alias, a), alias);
        CHECK_MESSAGE(a.ctrl, alias);
        CHECK_MESSAGE(a.key == "S", alias);
    }
    // …and Option is Alt, from the same platform's vocabulary.
    HE::UIShortcut opt;
    REQUIRE(HE::uiParseShortcut("Option+Left", opt));
    CHECK(opt.alt);
    CHECK(opt.key == "Left");

    // The named keys, in the spelling SDL_GetKeyName gives back — that string
    // is what the host compares against, so a table with its own spellings
    // would match nothing at all.
    const struct { const char* written; const char* canonical; } kNames[] = {
        { "Enter", "Return" },   { "Esc", "Escape" },      { "Del", "Delete" },
        { "PgUp", "PageUp" },    { "page down", "PageDown" },
        { "F5", "F5" },          { "f12", "F12" },         { "Space", "Space" },
        { "Backspace", "Backspace" }, { "Tab", "Tab" },    { "7", "7" },
    };
    for (const auto& n : kNames)
    {
        HE::UIShortcut k;
        REQUIRE_MESSAGE(HE::uiParseShortcut(n.written, k), n.written);
        CHECK_MESSAGE(k.key == n.canonical, n.written);
    }

    // What is NOT a chord. Every one of these used to be a way of writing a
    // shortcut that parses into something plausible and then never fires.
    for (const char* bad : { "", "   ", "Ctrl", "Ctrl+", "+S", "Ctrl+S+A",
                             "Ctrl+F13", "Ctrl+Fx", "Ctrl+Nonsense", "Ctrl+;" })
    {
        HE::UIShortcut b;
        b.key = "sentinel";
        CHECK_MESSAGE(!HE::uiParseShortcut(bad, b), bad);
        CHECK_MESSAGE(b.key == "sentinel", bad);   // a refusal leaves `out` alone
    }

    // Matching compares every modifier, the absent ones included: an
    // application that binds both Ctrl+S and Ctrl+Shift+S must get two
    // different entries out of them.
    CHECK(HE::uiShortcutMatchesText("Ctrl+S", "S", true, false, false));
    CHECK_FALSE(HE::uiShortcutMatchesText("Ctrl+S", "S", true, true, false));
    CHECK_FALSE(HE::uiShortcutMatchesText("Ctrl+S", "S", false, false, false));
    CHECK(HE::uiShortcutMatchesText("Ctrl+S", "s", true, false, false));  // name case
    // A chord that does not parse fires on nothing rather than on everything.
    CHECK_FALSE(HE::uiShortcutMatchesText("Ctrl+Nonsense", "S", true, false, false));
    // The name a host hands over is squeezed too, so the one spelling this
    // engine cannot check at compile time cannot bite either.
    CHECK(HE::uiShortcutMatchesText("Ctrl+PgUp", "PageUp", true, false, false));
    CHECK(HE::uiShortcutMatchesText("Ctrl+PgUp", "Page Up", true, false, false));
    // The keypad's Enter is Enter: a different scancode, a different name out of
    // SDL, and nobody means a different command by pressing it.
    CHECK(HE::uiShortcutMatchesText("Ctrl+Enter", "Keypad Enter", true, false, false));
}

TEST_CASE("A shortcut chooses the entry through the same door the click uses")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    // The same OnMenuItem graph a clicked entry arrives at — that is the claim:
    // a shortcut is the entry answered a faster way, not a second event.
    HorizonCode::Runtime rt;
    HorizonCode::Graph app;
    {
        HorizonCode::Variable chosen;
        chosen.name = "chosen"; chosen.type = PinType::String;
        app.variables.push_back(chosen);
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnMenuItem";
        ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = app.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "chosen";
        set.propType = PinType::String;
        const int setId = app.addNode(set);
        REQUIRE(app.connect(evId, 0, setId, 0));
        REQUIRE(app.connect(evId, 1, setId, 2));
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(app);
    REQUIRE(gi != 0);

    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);

    std::vector<HE::AppMenu> bar = sampleMenuBar();
    bar[0].items[0].shortcut = "Ctrl+N";        // New
    bar[0].items[1].shortcut = "Ctrl+Shift+O";  // Open…
    bar[0].items[3].shortcut = "Ctrl+Q";        // Quit
    bar[1].items[0].shortcut = "F5";            // Undo, a bare key on purpose
    wm.setMenuBar(bar);

    // The id arrives, not the label — the same thing the click test pins.
    CHECK(wm.fireMenuShortcut("N", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "new");

    // A chord in a LATER menu is reached too: the bar is searched, not just the
    // menu that happens to be open.
    CHECK(wm.fireMenuShortcut("F5", false, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "undo");

    // Ctrl+O and Ctrl+Shift+O are two different chords, and only one of them is
    // bound. Firing the near miss would make the two impossible to tell apart.
    rt.setVariable(gi, "chosen", HorizonCode::Value::ofString(""));
    CHECK_FALSE(wm.fireMenuShortcut("O", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s.empty());
    CHECK(wm.fireMenuShortcut("O", true, true, false));
    CHECK(rt.getVariable(gi, "chosen").s == "open");

    // Nothing is bound to this one, and nothing must be invented for it.
    CHECK_FALSE(wm.fireMenuShortcut("Z", true, false, false));

    // An entry whose chord cannot be read has no chord: it must not fire on the
    // key it looks like it names, or a typo becomes a shortcut nobody wrote.
    bar[1].items[0].shortcut = "Ctrl+Nonsense";
    wm.setMenuBar(bar);
    rt.setVariable(gi, "chosen", HorizonCode::Value::ofString(""));
    CHECK_FALSE(wm.fireMenuShortcut("Nonsense", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s.empty());

    // A shortcut is the menu answered without opening it, so an open one is
    // answered too and does not stay hanging over the page.
    wm.processPointer(400.0f, 300.0f, 20.0f, wm.menuBarHeight() * 0.5f, true, true);
    REQUIRE(wm.openMenu() == 0);
    CHECK(wm.fireMenuShortcut("Q", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "quit");
    CHECK(wm.openMenu() == -1);
    CHECK_FALSE(wm.hasLayer());
}

TEST_CASE("With the system bar up a Command chord is owned here and fired there")
{
    // The macOS double-fire, and the only half of it that can be tested without
    // Cocoa. AppKit chooses the entry off its own key equivalent, and SDL
    // reports the very same press anyway — so the manager must answer "yes,
    // that key belongs to a menu" and fire NOTHING. Answering false instead
    // would let the key through to the game behind a menu that just acted on
    // it; firing would choose the entry twice on one keystroke.
    //
    // …and only for the chords AppKit was actually GIVEN, which is the ones
    // with Command in them. A key equivalent grabs its key across the whole
    // application, so a bare F5 handed to AppKit would fire while somebody
    // fills in a form. Those stay here even under a native bar.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.add(HE::UIWidgetType::Panel);
    registerWidget(cm, tree, nullptr);

    HorizonCode::Runtime rt;
    HorizonCode::Graph app;
    {
        HorizonCode::Variable chosen;
        chosen.name = "chosen"; chosen.type = PinType::String;
        app.variables.push_back(chosen);
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnMenuItem";
        ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = app.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "chosen";
        set.propType = PinType::String;
        const int setId = app.addNode(set);
        REQUIRE(app.connect(evId, 0, setId, 0));
        REQUIRE(app.connect(evId, 1, setId, 2));
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(app);
    REQUIRE(gi != 0);

    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<HE::AppMenu> bar = sampleMenuBar();
    bar[0].items[0].shortcut = "Ctrl+N";
    bar[1].items[0].shortcut = "F5";     // no Command: AppKit is not given this
    wm.setMenuBar(bar);
    wm.setMenuBarNative(true);

    CHECK(wm.fireMenuShortcut("N", true, false, false));       // owned
    CHECK(rt.getVariable(gi, "chosen").s.empty());             // …and not fired

    // The Command-less one still fires here, and that is not a detail: it is
    // the only place it CAN fire, because it was never handed to AppKit.
    CHECK(wm.fireMenuShortcut("F5", false, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "undo");
    rt.setVariable(gi, "chosen", HorizonCode::Value::ofString(""));

    // Who owns a chord is the same question on every platform, and it answers
    // the same: the bar is the same bar whoever draws it.
    CHECK(wm.menuShortcutTarget("N", true, false, false) == "new");
    CHECK(wm.menuShortcutTarget("N", false, false, false).empty());

    // Back to the drawn strip, and it fires again — which is what makes the
    // line above a statement about the native bar and not about a manager that
    // has stopped firing altogether.
    wm.setMenuBarNative(false);
    CHECK(wm.fireMenuShortcut("N", true, false, false));
    CHECK(rt.getVariable(gi, "chosen").s == "new");
}

TEST_CASE("A row is as wide as its label AND its chord, drawing and hit test together")
{
    // The chord is drawn against the right edge of the row, so it is part of
    // how wide the row is. Painting it over the end of a card measured without
    // it would put the picture and the click at different sizes — the mistake
    // the bar's own metrics bundle exists to prevent.
    WidgetManager plain;
    std::vector<HE::AppMenu> bare = sampleMenuBar();
    // A long label, so the card is wider than its 120 px minimum and the growth
    // below is the chord's doing rather than the floor's.
    bare[0].items[1].label = "Open a document from somewhere";
    plain.setMenuBar(bare);
    plain.processPointer(400.0f, 300.0f, 20.0f, plain.menuBarHeight() * 0.5f, true, true);
    REQUIRE(plain.openMenu() == 0);
    float px = 0.0f, py = 0.0f, pw = 0.0f, ph = 0.0f;
    REQUIRE(plain.menuPopupBox(px, py, pw, ph));

    WidgetManager withChord;
    std::vector<HE::AppMenu> bound = bare;
    bound[0].items[1].shortcut = "Ctrl+Shift+O";
    withChord.setMenuBar(bound);
    withChord.processPointer(400.0f, 300.0f, 20.0f, withChord.menuBarHeight() * 0.5f, true, true);
    REQUIRE(withChord.openMenu() == 0);
    float qx = 0.0f, qy = 0.0f, qw = 0.0f, qh = 0.0f;
    REQUIRE(withChord.menuPopupBox(qx, qy, qw, qh));
    CHECK(qw > pw);          // the chord asked for the room
    CHECK(qh == doctest::Approx(ph));   // …and only sideways: a row is a row

    // And it is really drawn: the same card with the chord emits more glyphs.
    std::vector<UIRenderObject> a, b;
    plain.extract(400.0f, 300.0f, a);
    withChord.extract(400.0f, 300.0f, b);
    CHECK(b.size() > a.size());

    // An unreadable chord is drawn as nothing at all, because the row would not
    // answer to it either — a shortcut printed beside an entry that ignores it
    // is worse than no shortcut.
    WidgetManager broken;
    std::vector<HE::AppMenu> bad = bare;
    bad[0].items[1].shortcut = "Ctrl+Nonsense";
    broken.setMenuBar(bad);
    broken.processPointer(400.0f, 300.0f, 20.0f, broken.menuBarHeight() * 0.5f, true, true);
    REQUIRE(broken.openMenu() == 0);
    float rx = 0.0f, ry = 0.0f, rw = 0.0f, rh = 0.0f;
    REQUIRE(broken.menuPopupBox(rx, ry, rw, rh));
    CHECK(rw == doctest::Approx(pw));
}

TEST_CASE("With a native bar the strip is gone, band and all")
{
    // macOS puts these menus in the SYSTEM bar (HE_Game/AppMacMenu), which is
    // outside the window. The Cocoa half cannot be tested here, but the half
    // that decides whether the window ALSO has a bar can, and that is the half
    // that would show as two menu bars carrying the same entries.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A page that reaches all the way up, and says so when it is clicked: the
    // band the strip used to own is the only place this button is asked about.
    HE::UIWidgetTree tree;
    tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
    tree.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = tree.add(HE::UIWidgetType::Text);
    tree.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    const int btn = tree.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *tree.find(btn);
        e.name = "Under";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 300.0f;
    }
    HorizonCode::Graph g;
    {
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
        const int evId = g.addNode(ev);
        HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
        const int litId = g.addNode(lit);
        HorizonCode::Node set; set.type = NodeType::SetProperty;
        set.elem = label; set.s = "Text"; set.propType = PinType::String;
        const int setId = g.addNode(set);
        REQUIRE(g.connect(evId, 0, setId, 0));
        REQUIRE(g.connect(litId, 0, setId, 2));
    }
    registerWidget(cm, tree, &g);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    wm.setMenuBar(sampleMenuBar());

    const float drawnHeight = wm.menuBarHeight();
    REQUIRE(drawnHeight > 0.0f);
    std::vector<UIRenderObject> drawn;
    wm.extract(400.0f, 300.0f, drawn);

    wm.setMenuBarNative(true);
    CHECK(wm.menuBarNative());
    // No band to keep clear: the bar is not in this window, and a page told to
    // leave room for it would leave room for nothing.
    CHECK(wm.menuBarHeight() == 0.0f);
    // …and nothing of it is drawn any more. Fewer objects than with the strip,
    // which is the only way to say "the strip is gone" without naming its parts.
    std::vector<UIRenderObject> nowNative;
    wm.extract(400.0f, 300.0f, nowNative);
    CHECK(nowNative.size() < drawn.size());

    // A click where the strip used to be reaches the page — and opens nothing:
    // a grab for a menu nobody can see would make the whole window inert.
    wm.processPointer(400.0f, 300.0f, 20.0f, drawnHeight * 0.5f, true, true);
    CHECK(wm.openMenu() == -1);
    CHECK_FALSE(wm.hasLayer());
    wm.processPointer(400.0f, 300.0f, 20.0f, drawnHeight * 0.5f, false, true);
    std::vector<UIRenderObject> clicked;
    wm.extract(400.0f, 300.0f, clicked);
    CHECK(countGlyphs(clicked) == 2);   // "OK" — the button under the old band

    // The menus themselves are untouched — they are the data both bars read, and
    // switching who draws them must not lose them.
    CHECK(wm.menuBar().size() == 2u);
}

TEST_CASE("A tray entry arrives as its ID, at the application")
{
    // The tray itself needs a desktop, so what is checked here is the part that
    // does not: the event exists, it carries a String, and firing it reaches a
    // graph. The id and not the label, because a translated menu must keep
    // working — that is the whole reason an entry has two of them.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree tree;
    tree.canvasWidth = 200.0f; tree.canvasHeight = 100.0f;
    const int caption = tree.add(HE::UIWidgetType::Text);
    tree.find(caption)->name = "Caption";
    tree.find(caption)->setProp("Text", HE::UIPropValue::ofString(""));

    HorizonCode::Graph graph;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnTrayItem";
    ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
    const int evId = graph.addNode(ev);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = caption;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = graph.addNode(set);
    REQUIRE(graph.connect(evId, 0, setId, 0));   // exec
    REQUIRE(graph.connect(evId, 1, setId, 2));   // the id → the caption

    registerWidget(cm, tree, &graph);
    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    rt.fireOnTrayItem(static_cast<HorizonCode::InstanceId>(id), 0, "quit");
    REQUIRE(wm.tree(id) != nullptr);
    CHECK(wm.tree(id)->find(caption)->getProp("Text").s == "quit");

    // The event is one the graph editor can offer, which is the difference
    // between a runtime path and a feature: it has to be in the table the
    // authoring side reads.
    const HorizonCode::EngineEventDesc* desc = HorizonCode::findEngineEvent("OnTrayItem");
    REQUIRE(desc != nullptr);
    CHECK(desc->arg == PinType::String);
}

TEST_CASE("Drop: what no element accepts, the window took")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DropFixture f;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    // The application's own script: it hears a drop that landed on no drop zone,
    // with elem 0, because no element took it. An app that opens whatever it is
    // handed wants exactly one place to say so.
    HorizonCode::Graph app;
    {
        HorizonCode::Variable taken;
        taken.name = "taken"; taken.type = PinType::String;
        app.variables.push_back(taken);
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnFileDropped";
        ev.elem = 0; ev.hasArg = true; ev.propType = PinType::String;
        const int evId = app.addNode(ev);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "taken";
        set.propType = PinType::String;
        const int setId = app.addNode(set);
        REQUIRE(app.connect(evId, 0, setId, 0));
        REQUIRE(app.connect(evId, 1, setId, 2));
    }
    const HorizonCode::InstanceId gi = rt.setGameInstance(app);
    REQUIRE(gi != 0);

    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // Over the inert half: no element accepts, so the window did.
    CHECK_FALSE(wm.processDrop(400.0f, 300.0f, 300.0f, 150.0f, { "/tmp/loose.txt" }));
    CHECK(rt.getVariable(gi, "taken").s == "/tmp/loose.txt");

    // …and a drop a zone DID take stops there. Both hearing it would mean every
    // application opening the file twice, once per listener.
    CHECK(wm.processDrop(400.0f, 300.0f, 100.0f, 150.0f, { "/tmp/mine.txt" }));
    CHECK(rt.getVariable(gi, "taken").s == "/tmp/loose.txt");
}

TEST_CASE("Drop: the highlight marks the element that would take it")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DropFixture f;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 300.0f, out);
    REQUIRE(countDropRings(out) == 0);       // nothing is being dragged yet

    // Over the caption: the mark goes on the ZONE, the same element the drop
    // would reach. A highlight that promises one thing while the drop lands on
    // another is worse than no highlight.
    CHECK(wm.dropHover(400.0f, 300.0f, 100.0f, 150.0f, true));
    out.clear(); wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 1);
    const HE::UIWidgetRect zr =
        HE::uiElementRect(*wm.tree(id), *wm.tree(id)->find(f.zone));
    bool onTheZone = false;
    for (const UIRenderObject& o : out)
        if (o.borderWidth > 0.0f && o.color.a <= 0.001f && o.borderColor.b > 0.9f)
            onTheZone = std::abs(o.position.x - zr.x) < 0.5f &&
                        std::abs(o.size.x - zr.w) < 0.5f;
    CHECK(onTheZone);

    // Dragged over the half that accepts nothing: the mark goes away rather
    // than staying on the last thing it touched.
    CHECK_FALSE(wm.dropHover(400.0f, 300.0f, 300.0f, 150.0f, true));
    out.clear(); wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 0);

    // …and the drag leaving the window ends it too.
    CHECK(wm.dropHover(400.0f, 300.0f, 100.0f, 150.0f, true));
    CHECK_FALSE(wm.dropHover(400.0f, 300.0f, 100.0f, 150.0f, false));
    out.clear(); wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 0);

    // The drop itself clears the mark: the gesture is over, whatever it hit.
    CHECK(wm.dropHover(400.0f, 300.0f, 100.0f, 150.0f, true));
    CHECK(wm.processDrop(400.0f, 300.0f, 100.0f, 150.0f, { "/tmp/a.txt" }));
    out.clear(); wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 0);
}

// ═══ B7: dragging inside the application ═════════════════════════════════════

namespace
{
// A card that can be picked up on the left, a bin that takes things on the
// right, and a graph that writes down everything that happened to either. The
// card carries a caption, because the press has to be able to land on a child
// and still lift the card.
struct DragFixture
{
    HE::UIWidgetTree   tree;
    HorizonCode::Graph graph;
    int card = 0, caption = 0, bin = 0;

    explicit DragFixture(const char* payload = "")
    {
        tree.canvasWidth = 400.0f; tree.canvasHeight = 300.0f;
        tree.scaleMode = HE::UICanvasScaleMode::ConstantPixel;

        card = tree.add(HE::UIWidgetType::Panel);
        {
            HE::UIElement& e = *tree.find(card);
            e.name = "Card"; e.draggable = true; e.dragPayload = payload;
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 180.0f; e.sizeY = 300.0f;
        }
        caption = tree.add(HE::UIWidgetType::Text);
        {
            HE::UIElement& e = *tree.find(caption);
            e.parentId = card; e.name = "Caption";
            e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
            HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
            HE::uiSetAnchorInsetsX(e, 20.0f, 20.0f);
            HE::uiSetAnchorInsetsY(e, 20.0f, 20.0f);
        }
        bin = tree.add(HE::UIWidgetType::Panel);
        {
            HE::UIElement& e = *tree.find(bin);
            e.name = "Bin"; e.acceptsDrop = true;
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = 220.0f; e.posY = 0.0f; e.sizeX = 180.0f; e.sizeY = 300.0f;
        }

        auto counter = [&](const char* name, const char* event, int elem)
        {
            HorizonCode::Variable v; v.name = name; v.type = PinType::Int;
            graph.variables.push_back(v);
            HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = event; ev.elem = elem;
            const int evId = graph.addNode(ev);
            HorizonCode::Node get; get.type = NodeType::GetVariable; get.s = name;
            get.propType = PinType::Int;
            const int getId = graph.addNode(get);
            HorizonCode::Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
            const int oneId = graph.addNode(one);
            HorizonCode::Node add; add.type = NodeType::Add;
            const int addId = graph.addNode(add);
            HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = name;
            set.propType = PinType::Int;
            const int setId = graph.addNode(set);
            REQUIRE(graph.connect(getId, 0, addId, 0));
            REQUIRE(graph.connect(oneId, 0, addId, 1));
            REQUIRE(graph.connect(evId, 0, setId, 0));
            REQUIRE(graph.connect(addId, 2, setId, 2));
            return evId;
        };
        counter("clicks",  "OnClicked",      card);
        counter("started", "OnDragStarted",  card);

        // What the bin was handed…
        {
            HorizonCode::Variable v; v.name = "took"; v.type = PinType::String;
            graph.variables.push_back(v);
            HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnDrop"; ev.elem = bin;
            ev.hasArg = true; ev.propType = PinType::String;
            const int evId = graph.addNode(ev);
            HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "took";
            set.propType = PinType::String;
            const int setId = graph.addNode(set);
            REQUIRE(graph.connect(evId, 0, setId, 0));
            REQUIRE(graph.connect(evId, 1, setId, 2));
        }
        // …and how it went for the card. Both a count and the verdict: "it
        // ended" and "it was taken" are two different questions, and a cancel
        // has to answer the first one too.
        {
            HorizonCode::Variable v; v.name = "accepted"; v.type = PinType::Bool;
            graph.variables.push_back(v);
            HorizonCode::Variable n; n.name = "ends"; n.type = PinType::Int;
            graph.variables.push_back(n);
            HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnDragEnded";
            ev.elem = card; ev.hasArg = true; ev.propType = PinType::Bool;
            const int evId = graph.addNode(ev);
            HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = "accepted";
            set.propType = PinType::Bool;
            const int setId = graph.addNode(set);
            REQUIRE(graph.connect(evId, 0, setId, 0));
            REQUIRE(graph.connect(evId, 1, setId, 2));
            HorizonCode::Node get; get.type = NodeType::GetVariable; get.s = "ends";
            get.propType = PinType::Int;
            const int getId = graph.addNode(get);
            HorizonCode::Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
            const int oneId = graph.addNode(one);
            HorizonCode::Node add; add.type = NodeType::Add;
            const int addId = graph.addNode(add);
            HorizonCode::Node inc; inc.type = NodeType::SetVariable; inc.s = "ends";
            inc.propType = PinType::Int;
            const int incId = graph.addNode(inc);
            REQUIRE(graph.connect(getId, 0, addId, 0));
            REQUIRE(graph.connect(oneId, 0, addId, 1));
            REQUIRE(graph.connect(setId, 1, incId, 0));
            REQUIRE(graph.connect(addId, 2, incId, 2));
        }
        // The movement, from both sides. The card writes down WHERE it last
        // was and how often it was told; the bin writes down what arrived over
        // it and how often something came and went.
        auto valueAndCount = [&](const char* event, int elem, const char* valueName,
                                 PinType valueType, const char* countName)
        {
            HorizonCode::Variable v; v.name = valueName; v.type = valueType;
            graph.variables.push_back(v);
            HorizonCode::Variable n; n.name = countName; n.type = PinType::Int;
            graph.variables.push_back(n);
            HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = event;
            ev.elem = elem; ev.hasArg = true; ev.propType = valueType;
            const int evId = graph.addNode(ev);
            HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = valueName;
            set.propType = valueType;
            const int setId = graph.addNode(set);
            REQUIRE(graph.connect(evId, 0, setId, 0));
            REQUIRE(graph.connect(evId, 1, setId, 2));
            HorizonCode::Node get; get.type = NodeType::GetVariable; get.s = countName;
            get.propType = PinType::Int;
            const int getId = graph.addNode(get);
            HorizonCode::Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
            const int oneId = graph.addNode(one);
            HorizonCode::Node add; add.type = NodeType::Add;
            const int addId = graph.addNode(add);
            HorizonCode::Node inc; inc.type = NodeType::SetVariable; inc.s = countName;
            inc.propType = PinType::Int;
            const int incId = graph.addNode(inc);
            REQUIRE(graph.connect(getId, 0, addId, 0));
            REQUIRE(graph.connect(oneId, 0, addId, 1));
            REQUIRE(graph.connect(setId, 1, incId, 0));
            REQUIRE(graph.connect(addId, 2, incId, 2));
        };
        valueAndCount("OnDragMoved", card, "at",   PinType::Vec2,   "moves");
        valueAndCount("OnDragEnter", bin,  "over", PinType::String, "enters");
        counter("leaves", "OnDragLeave", bin);
    }
};
}

TEST_CASE("Drag: a press is still a click, and a press that travels is a drag")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);
    auto var = [&](const char* n) { return rt.getVariable(inst, n).i; };

    // Press and let go where you pressed: a click, and nothing was carried.
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true,  true);
    CHECK_FALSE(wm.isDragging());
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, false, true);
    CHECK(var("clicks") == 1);
    CHECK(var("started") == 0);

    // A press that wobbles by less than the threshold is still a click. This is
    // the assertion the threshold exists for: a hand is never perfectly still.
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 92.0f, 151.0f, true, true);
    CHECK_FALSE(wm.isDragging());
    wm.processPointer(400.0f, 300.0f, 92.0f, 151.0f, false, true);
    CHECK(var("clicks") == 2);
    CHECK(var("started") == 0);

    // Travel far enough and it lifts — from a press on the CAPTION, because a
    // card is picked up by any part of it.
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 140.0f, 150.0f, true, true);
    CHECK(wm.isDragging());
    CHECK(wm.dragSourceElement() == f.card);
    CHECK(var("started") == 1);

    // Let go over nothing: it ended, nothing took it, and it was NOT a click.
    wm.processPointer(400.0f, 300.0f, 200.0f, 150.0f, false, true);
    CHECK_FALSE(wm.isDragging());
    CHECK(var("ends") == 1);
    CHECK(rt.getVariable(inst, "accepted").b == false);
    CHECK(rt.getVariable(inst, "took").s.empty());
    CHECK(var("clicks") == 2);          // the drag ate it
}

TEST_CASE("Drag: what lands on a zone arrives there, and says what it is")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;                       // no payload → the name answers
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);

    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());

    // Over the bin, the mark is on the bin: the same ring the file drop uses,
    // answering the same question.
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 1);
    // …and the card is half there, because it is under the hand and not in its
    // place any more.
    const HE::UIWidgetRect cr =
        HE::uiElementRect(*wm.tree(id), *wm.tree(id)->find(f.card));
    bool cardFaded = false;
    for (const UIRenderObject& o : out)
        if (std::abs(o.position.x - cr.x) < 0.5f && std::abs(o.size.x - cr.w) < 0.5f &&
            o.color.a > 0.001f && o.color.a < 0.9f)
            cardFaded = true;
    CHECK(cardFaded);

    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK(rt.getVariable(inst, "took").s == "Card");     // the name, unset payload
    CHECK(rt.getVariable(inst, "accepted").b == true);
    CHECK(rt.getVariable(inst, "ends").i == 1);
    // The mark goes with the gesture.
    out.clear(); wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 0);
}

TEST_CASE("Drag: the payload is what the source says it is")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f("row:7");
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK(rt.getVariable(static_cast<HorizonCode::InstanceId>(id), "took").s == "row:7");
}

// The movement between the lift and the release, which is what an inventory
// is made of: the source hears where the hand is, the slot hears that
// something arrived over it and left again — all BEFORE the release.
TEST_CASE("Drag: the source hears every move, the target hears enter and leave")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);
    auto var = [&](const char* n) { return rt.getVariable(inst, n).i; };
    auto at  = [&]() { return rt.getVariable(inst, "at").v2; };

    // A press, and a wobble under the threshold: nothing has moved, because
    // nothing is being carried yet. "Moved" is about the carry, not the mouse.
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 92.0f, 151.0f, true, true);
    CHECK(var("moves") == 0);

    // The lift itself is the first report: the hand is already past the
    // threshold, and a ghost that only caught up on the next movement would
    // start at the press point rather than under the hand.
    wm.processPointer(400.0f, 300.0f, 140.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());
    CHECK(var("started") == 1);
    CHECK(var("moves") == 1);
    CHECK(at().x == doctest::Approx(140.0f));
    CHECK(at().y == doctest::Approx(150.0f));
    CHECK(var("enters") == 0);          // over the card itself: no zone there

    // The same position reported again is not a move. The pointer is reported
    // every frame; a hand that is still must not run the graph sixty times a
    // second.
    wm.processPointer(400.0f, 300.0f, 140.0f, 150.0f, true, true);
    CHECK(var("moves") == 1);

    // Into the bin: a move, and the bin hears what arrived — the source's
    // payload, which with none set is its name.
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    CHECK(var("moves") == 2);
    CHECK(at().x == doctest::Approx(300.0f));
    CHECK(var("enters") == 1);
    CHECK(rt.getVariable(inst, "over").s == "Card");
    CHECK(var("leaves") == 0);
    // Moving around INSIDE the bin is more moves, but not more enters.
    wm.processPointer(400.0f, 300.0f, 310.0f, 160.0f, true, true);
    CHECK(var("moves") == 3);
    CHECK(var("enters") == 1);
    // Out over nothing: it left.
    wm.processPointer(400.0f, 300.0f, 200.0f, 150.0f, true, true);
    CHECK(var("moves") == 4);
    CHECK(var("leaves") == 1);
    // …and back in: a second arrival (and a fifth move).
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    CHECK(var("enters") == 2);
    CHECK(var("moves") == 5);

    // Let go over the bin, where the hand already was: the drop is the bin's
    // answer, not a leave — a slot does not need "it left" and "it landed" for
    // the same release — and a release is not a move.
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK_FALSE(wm.isDragging());
    CHECK(rt.getVariable(inst, "took").s == "Card");
    CHECK(var("leaves") == 1);
    CHECK(var("moves") == 5);
    // Silent after the release: the pointer still moves, the carry is over.
    wm.processPointer(400.0f, 300.0f, 320.0f, 170.0f, false, true);
    CHECK(var("moves") == 5);

    // A cancel over the bin IS a leave: the slot lit up on Enter, and Escape
    // is its only chance to hear that the thing is gone.
    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());
    CHECK(var("enters") == 3);
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.isDragging());
    CHECK(var("leaves") == 2);
    CHECK(var("ends") == 2);
    CHECK(rt.getVariable(inst, "accepted").b == false);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK(var("moves") == 6);           // the lift of the second carry, nothing since
}

// The point is in CANVAS units, not render-target pixels: the space Position
// lives in, so a ghost at the root follows the hand with a Set Position and no
// arithmetic — and that has to hold when the canvas is scaled.
TEST_CASE("Drag: the moved point is in the source widget's canvas units")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;
    // Stretch: the 400×300 canvas fills whatever viewport it gets, so a
    // 800×600 viewport is a scale of exactly 2 on both axes.
    f.tree.scaleMode = HE::UICanvasScaleMode::Stretch;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);

    wm.processPointer(800.0f, 600.0f, 180.0f, 300.0f, true, true);
    wm.processPointer(800.0f, 600.0f, 280.0f, 320.0f, true, true);
    REQUIRE(wm.isDragging());
    const glm::vec2 p = rt.getVariable(inst, "at").v2;
    CHECK(p.x == doctest::Approx(140.0f));
    CHECK(p.y == doctest::Approx(160.0f));
    wm.processPointer(800.0f, 600.0f, 280.0f, 320.0f, false, true);
}

// The zone lives in ANOTHER widget, and the widget carrying the source dies
// mid-carry. The source's script is on its way out and hears nothing; the zone
// is alive, lit up on Enter, and this is its only chance to hear Leave.
TEST_CASE("Drag: a source destroyed mid-carry still tells the zone it left")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;
    registerWidget(cm, f.tree, &f.graph);

    // A second widget: one zone over the right half, above the first widget,
    // with the same enter/leave bookkeeping the fixture's bin has.
    HE::UIWidgetTree zt;
    HorizonCode::Graph zg;
    zt.canvasWidth = 400.0f; zt.canvasHeight = 300.0f;
    zt.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int zone = zt.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *zt.find(zone);
        e.name = "Zone"; e.acceptsDrop = true;
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 220.0f; e.posY = 0.0f; e.sizeX = 180.0f; e.sizeY = 300.0f;
    }
    for (const char* ev : { "OnDragEnter", "OnDragLeave" })
    {
        const char* name = ev[6] == 'E' ? "enters" : "leaves";
        HorizonCode::Variable v; v.name = name; v.type = PinType::Int;
        zg.variables.push_back(v);
        HorizonCode::Node evn; evn.type = NodeType::Event; evn.s = ev; evn.elem = zone;
        const int evId = zg.addNode(evn);
        HorizonCode::Node get; get.type = NodeType::GetVariable; get.s = name;
        get.propType = PinType::Int;
        const int getId = zg.addNode(get);
        HorizonCode::Node one; one.type = NodeType::ConstInt; one.f[0] = 1.0f;
        const int oneId = zg.addNode(one);
        HorizonCode::Node add; add.type = NodeType::Add;
        const int addId = zg.addNode(add);
        HorizonCode::Node set; set.type = NodeType::SetVariable; set.s = name;
        set.propType = PinType::Int;
        const int setId = zg.addNode(set);
        REQUIRE(zg.connect(getId, 0, addId, 0));
        REQUIRE(zg.connect(oneId, 0, addId, 1));
        REQUIRE(zg.connect(evId, 0, setId, 0));
        REQUIRE(zg.connect(addId, 2, setId, 2));
    }
    registerWidget(cm, zt, &zg, "mem://z.hasset");

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int src = createShown(wm, cm, "mem://w.hasset");
    const int zw  = createShown(wm, cm, "mem://z.hasset");
    REQUIRE(src != 0);
    REQUIRE(zw != 0);
    wm.setZOrder(zw, 10);
    const auto zinst = static_cast<HorizonCode::InstanceId>(zw);

    wm.processPointer(400.0f, 300.0f, 90.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());
    CHECK(rt.getVariable(zinst, "enters").i == 1);
    CHECK(rt.getVariable(zinst, "leaves").i == 0);

    wm.destroyWidget(src);
    CHECK_FALSE(wm.isDragging());
    CHECK(rt.getVariable(zinst, "leaves").i == 1);
    // …and the release that follows is nothing: no drop, no second leave.
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK(rt.getVariable(zinst, "leaves").i == 1);
}

TEST_CASE("Drag: it cannot be dropped on itself, and Escape puts it back")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    DragFixture f;
    // The card takes drops as well as making them — a reorderable list row is
    // exactly this, and the row under the hand is the one the pointer is on.
    f.tree.find(f.card)->acceptsDrop = true;
    registerWidget(cm, f.tree, &f.graph);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const auto inst = static_cast<HorizonCode::InstanceId>(id);

    // Lift it and stay over itself: no mark, because there is nowhere to land.
    wm.processPointer(400.0f, 300.0f, 40.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 100.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 300.0f, out);
    CHECK(countDropRings(out) == 0);

    // Letting go there is a cancel, not a drop onto itself.
    wm.processPointer(400.0f, 300.0f, 100.0f, 150.0f, false, true);
    CHECK(rt.getVariable(inst, "took").s.empty());
    CHECK(rt.getVariable(inst, "accepted").b == false);
    CHECK(rt.getVariable(inst, "ends").i == 1);

    // Escape while carrying puts it back, and it is the topmost thing there is:
    // above any dialog, because it was begun last.
    wm.processPointer(400.0f, 300.0f, 40.0f, 150.0f, true, true);
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, true, true);
    REQUIRE(wm.isDragging());
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.isDragging());
    CHECK(rt.getVariable(inst, "ends").i == 2);
    CHECK(rt.getVariable(inst, "accepted").b == false);

    // …and the release that follows the cancel is not a click either. The press
    // became a drag; that it was given up does not turn it back into one.
    wm.processPointer(400.0f, 300.0f, 300.0f, 150.0f, false, true);
    CHECK(rt.getVariable(inst, "clicks").i == 0);
}

// The case B2 and B7 meet in, and the one that pays for making rows draggable.
TEST_CASE("Drag: a draggable row is still a row you can pick")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    {
        // The same list page as everywhere else, except that its rows can be
        // picked up — which is what makes a list reorderable, and which must not
        // cost the list the ability to be selected in.
        HE::UIWidgetTree row;
        row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
        row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int label = row.add(HE::UIWidgetType::Text);
        HE::UIElement& lab = *row.find(label);
        lab.name = "Label";
        lab.draggable = true;
        // Filling the row, and NOT auto-sized: an auto-sizing label with no text
        // shrinks to nothing, and a press then sails past it into the list —
        // which would make this test pass by never touching the thing it is
        // about.
        lab.setProp("AutoSize", HE::UIPropValue::ofBool(false));
        HE::uiSetAnchorPreset(lab, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(lab, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(lab, 0.0f, 0.0f);
        registerWidget(cm, row, nullptr, "mem://row.hasset");

        HE::UIWidgetTree page;
        page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
        page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int list = page.add(HE::UIWidgetType::ListView);
        auto* lv = dynamic_cast<HE::UIListView*>(page.find(list));
        lv->name = "List";
        lv->acceptsDrop = true;        // …and rows land back in the list
        HE::uiSetAnchorPreset(*lv, 0); lv->pivotX = lv->pivotY = 0.0f;
        lv->posX = 0.0f; lv->posY = 0.0f; lv->sizeX = 400.0f; lv->sizeY = 400.0f;
        lv->rowWidget = "mem://row.hasset";
        lv->rowHeight = 40.0f; lv->spacing = 0.0f; lv->padding = 0.0f;
        registerWidget(cm, page, nullptr, "mem://page.hasset");
    }

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setListCount(id, "List", 100));
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    REQUIRE(wm.listSelected(id, "List") == -1);

    // Rows are 40 tall from the top: y=100 is inside row 2. A press that does
    // not travel is still a press on the ROW, and the list still hears it.
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, true, true);
    CHECK(wm.listSelected(id, "List") == 2);
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, false, true);
    CHECK(wm.listSelected(id, "List") == 2);

    // …and a press that DOES travel carries the row instead, without changing
    // the selection on the way: picking something up is not choosing it.
    wm.processPointer(400.0f, 400.0f, 200.0f, 220.0f, true, true);
    CHECK(wm.listSelected(id, "List") == 5);
    wm.processPointer(400.0f, 400.0f, 200.0f, 260.0f, true, true);
    CHECK(wm.isDragging());
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, true, true);
    CHECK(wm.listSelected(id, "List") == 5);
    wm.processPointer(400.0f, 400.0f, 200.0f, 100.0f, false, true);
    CHECK_FALSE(wm.isDragging());
}

TEST_CASE("Transition: a hover travels to its colour instead of jumping there")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 60.0f;
        // Black at rest, white hovered: every channel travels the whole way, so
        // "somewhere in between" is one number to read and not a judgement.
        e.setProp("Normal Color",  HE::UIPropValue::ofColor({ 0.0f, 0.0f, 0.0f, 1.0f }));
        e.setProp("Hovered Color", HE::UIPropValue::ofColor({ 1.0f, 1.0f, 1.0f, 1.0f }));
        e.transition = 0.2f;
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // The button's own quad: the only 200×60 solid in the frame.
    auto face = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.size.x == 200.0f && o.size.y == 60.0f) return o.color.r;
        return -1.0f;
    };

    CHECK(face() == 0.0f);                       // untouched

    // Hovered, but not yet arrived. The pointer alone changes nothing: the
    // journey is made of ticks, and the frame it starts in is still the resting
    // colour.
    wm.processPointer(400.0f, 400.0f, 100.0f, 30.0f, false, true);
    CHECK(face() == 0.0f);

    wm.consumeVisualDirty();
    wm.tick(0.1f);
    // Halfway in time, and eased, so the number is not 0.5 — what matters is
    // that it is neither end. A blend that reached white in one tick would pass
    // "is it hovered" and still be the jump this is meant to remove.
    const float mid = face();
    CHECK(mid > 0.0f);
    CHECK(mid < 1.0f);
    // …and the frame it moved in is a frame the application knows to draw.
    CHECK(wm.consumeVisualDirty());
    // Nothing else is moving, and the blend still is: an event-driven app must
    // stay awake for it.
    CHECK(wm.isAnimating());

    wm.tick(0.2f);
    CHECK(face() == 1.0f);                       // arrived
    // Arrived and standing still is not animating any more — the entry stays
    // (it is what the way back out starts from) but nothing asks for frames.
    wm.consumeVisualDirty();
    wm.tick(0.2f);
    CHECK_FALSE(wm.consumeVisualDirty());

    // Away again, and the way back is a journey too.
    wm.processPointer(400.0f, 400.0f, 350.0f, 350.0f, false, true);
    wm.tick(0.1f);
    const float back = face();
    CHECK(back > 0.0f);
    CHECK(back < 1.0f);
    wm.tick(0.2f);
    CHECK(face() == 0.0f);
    // Back at rest the entry is swept, or isAnimating() would be true forever
    // after the first hover and the application would never sleep again.
    CHECK_FALSE(wm.isAnimating());

    // Transition 0 is the old behaviour, exactly: the hover lands on the
    // hovered colour in the frame it happens, with no tick in between.
    REQUIRE(wm.animate(id, btn, "Transition", HE::UIPropValue::ofFloat(0.0f), 0.0f));
    wm.processPointer(400.0f, 400.0f, 100.0f, 30.0f, false, true);
    CHECK(face() == 1.0f);
    CHECK_FALSE(wm.isAnimating());
}

TEST_CASE("State effects: a hovered panel grows and leans to its tint over the Transition time, and takes its child along")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int panel = t.add(HE::UIWidgetType::Panel);
    {
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 100.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 60.0f;
        e.setProp("Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 0.0f, 1.0f }));
        // A panel is not a control: without this the pointer passes it by and
        // the effect below never has a hover to answer to.
        e.setPropAny("Takes Pointer", HE::UIPropValue::ofBool(true));
        e.setPropAny("Hovered Scale", HE::UIPropValue::ofFloat(1.05f));
        e.setPropAny("Hovered Tint",  HE::UIPropValue::ofColor({ 1.0f, 1.0f, 1.0f, 0.5f }));
        e.transition = 0.2f;
    }
    // A child the pointer passes through, at the panel's top-left corner.
    int child = 0;
    {
        auto c = HE::makeUIElement(HE::UIWidgetType::Panel);
        c->parentId = panel; c->hitTestable = false;
        HE::uiSetAnchorPreset(*c, 0); c->pivotX = c->pivotY = 0.0f;
        c->posX = 0.0f; c->posY = 0.0f; c->sizeX = 20.0f; c->sizeY = 20.0f;
        child = t.add(std::move(c));
    }
    REQUIRE(child != 0);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    // The panel is the widest solid in the frame, its child the narrowest.
    auto quads = [&](UIRenderObject& big, UIRenderObject& small)
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        REQUIRE(out.size() >= 2);
        big = small = out[0];
        for (const UIRenderObject& o : out)
        {
            if (o.type != 0) continue;
            if (o.size.x > big.size.x)   big = o;
            if (o.size.x < small.size.x) small = o;
        }
    };
    UIRenderObject big, small;

    quads(big, small);
    CHECK(big.size.x == 200.0f);
    CHECK(big.color.r == 0.0f);
    CHECK(small.size.x == 20.0f);

    // Halfway in time: neither end, in size and in colour.
    wm.processPointer(400.0f, 400.0f, 250.0f, 140.0f, false, true);
    wm.tick(0.1f);
    quads(big, small);
    CHECK(big.size.x > 200.0f);
    CHECK(big.size.x < 210.0f);
    CHECK(big.color.r > 0.0f);
    CHECK(big.color.r < 0.5f);

    // Arrived: 5 % larger about its centre, halfway to white.
    wm.tick(0.2f);
    quads(big, small);
    CHECK(big.size.x == doctest::Approx(210.0f));
    CHECK(big.size.y == doctest::Approx(63.0f));
    CHECK(big.position.x == doctest::Approx(95.0f));
    CHECK(big.position.y == doctest::Approx(98.5f));
    CHECK(big.color.r == doctest::Approx(0.5f));
    // The child grew by the same factor about the PANEL's centre, so it still
    // sits in the panel's corner — and it kept its own colour.
    CHECK(small.size.x == doctest::Approx(21.0f));
    CHECK(small.position.x == doctest::Approx(95.0f));
    CHECK(small.position.y == doctest::Approx(98.5f));

    // Away again: a journey back, and then exactly what it was.
    wm.processPointer(400.0f, 400.0f, 10.0f, 10.0f, false, true);
    wm.tick(0.1f);
    quads(big, small);
    CHECK(big.size.x > 200.0f);
    CHECK(big.size.x < 210.0f);
    wm.tick(0.2f);
    quads(big, small);
    CHECK(big.size.x == 200.0f);
    CHECK(big.position.x == 100.0f);
    CHECK(big.color.r == 0.0f);
    CHECK(small.size.x == 20.0f);
}

TEST_CASE("State effects: focus and disabled blend over the Transition time too, a hover effect alone takes no pointer")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // Four rows, told apart by where their centre is: a scale keeps it.
    auto row = [&](HE::UIWidgetType type, float y)
    {
        const int id = t.add(type);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 200.0f; e.sizeY = 40.0f;
        e.transition = 0.2f;
        return id;
    };
    const int btn = row(HE::UIWidgetType::Button, 0.0f);
    t.find(btn)->stateEffects[(int)HE::UIEffectState::Focused].scale = 1.1f;
    const int later = row(HE::UIWidgetType::Panel, 100.0f);      // disabled while running
    t.find(later)->stateEffects[(int)HE::UIEffectState::Disabled].scale = 0.9f;
    const int born = row(HE::UIWidgetType::Panel, 200.0f);       // disabled from the start
    t.find(born)->stateEffects[(int)HE::UIEffectState::Disabled].scale = 0.5f;
    t.find(born)->enabled = false;
    const int plain = row(HE::UIWidgetType::Panel, 300.0f);      // a hover effect, no Takes Pointer
    t.find(plain)->stateEffects[(int)HE::UIEffectState::Hovered].scale = 1.5f;
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);

    auto width = [&](float centreY)
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        for (const UIRenderObject& o : out)
            if (o.type == 0 && std::abs(o.position.y + o.size.y * 0.5f - centreY) < 0.01f) return o.size.x;
        return -1.0f;
    };

    // Disabled from the start is simply there, before and after the first tick.
    CHECK(width(220.0f) == doctest::Approx(100.0f));
    wm.tick(0.1f);
    CHECK(width(220.0f) == doctest::Approx(100.0f));

    // Focus: a journey there…
    REQUIRE(wm.setFocus(id, btn));
    CHECK(width(20.0f) == 200.0f);               // the frame before the tick is still at rest
    wm.tick(0.1f);
    CHECK(width(20.0f) > 200.0f);
    CHECK(width(20.0f) < 220.0f);
    wm.tick(0.2f);
    CHECK(width(20.0f) == doctest::Approx(220.0f));
    // …and standing focused keeps nothing awake.
    CHECK_FALSE(wm.isAnimating());

    // Disabled while running: a journey too.
    REQUIRE(wm.setElementProp(id, later, "Enabled", HE::UIPropValue::ofBool(false)));
    wm.tick(0.1f);
    CHECK(width(120.0f) < 200.0f);
    CHECK(width(120.0f) > 180.0f);
    wm.tick(0.2f);
    CHECK(width(120.0f) == doctest::Approx(180.0f));
    CHECK_FALSE(wm.isAnimating());

    // A hover effect does not make a panel take the pointer.
    wm.processPointer(400.0f, 400.0f, 100.0f, 320.0f, false, true);
    wm.tick(0.3f);
    CHECK(width(320.0f) == 200.0f);
}

// Glow and sheen are LIGHT on a quad of their own, over the element: the
// element's surface keeps its border and corners (a generated material IN the
// surface's place cost it both, and its texture, gradient and alpha — seen on
// Metal, GL and Software, HE_DUMP_UITEST=effects). Desaturate needs no shader.
TEST_CASE("Separator: a line through the middle of its rect, spanning a layout box across its axis")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto box = [&](HE::UIWidgetType type, float y)
    {
        const int id = t.add(type);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 300.0f; e.sizeY = 100.0f;
        return id;
    };
    const int col = box(HE::UIWidgetType::VerticalBox, 0.0f);
    const int row = box(HE::UIWidgetType::HorizontalBox, 200.0f);
    const int h = t.add(HE::UIWidgetType::Separator);
    const int v = t.add(HE::UIWidgetType::Separator);
    t.find(h)->parentId = col;
    t.find(v)->parentId = row;
    const glm::vec4 red(1.0f, 0.0f, 0.0f, 1.0f);
    for (int id : { h, v })
    {
        t.find(id)->setProp("Color", HE::UIPropValue::ofColor(red));
        t.find(id)->setProp("Thickness", HE::UIPropValue::ofFloat(2.0f));
    }
    // Turning it turns the rect: 200 × 8 becomes 8 × 200, and back.
    t.find(v)->setProp("Vertical", HE::UIPropValue::ofBool(true));
    CHECK(t.find(v)->sizeX == doctest::Approx(8.0f));
    CHECK(t.find(v)->sizeY == doctest::Approx(200.0f));
    t.find(v)->setProp("Vertical", HE::UIPropValue::ofBool(true));     // set again: nothing turns
    CHECK(t.find(v)->sizeX == doctest::Approx(8.0f));
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    std::vector<UIRenderObject> lines;
    for (const UIRenderObject& o : out) if (o.type == 0 && o.color == red) lines.push_back(o);
    REQUIRE(lines.size() == 2);
    // In the column: as wide as the box, 2 thick, centred in its 8 px slot.
    CHECK(lines[0].size.x == doctest::Approx(300.0f));
    CHECK(lines[0].size.y == doctest::Approx(2.0f));
    CHECK(lines[0].position.y == doctest::Approx(3.0f));
    // In the row: as tall as the box, centred in its 8 px slot.
    CHECK(lines[1].size.x == doctest::Approx(2.0f));
    CHECK(lines[1].size.y == doctest::Approx(100.0f));
    CHECK(lines[1].position.x == doctest::Approx(3.0f));
    CHECK(lines[1].position.y == doctest::Approx(200.0f));

    // The type survives the file under its name, with Vertical.
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    const auto* sep = dynamic_cast<const HE::UISeparator*>(back.find(v));
    REQUIRE(sep != nullptr);
    CHECK(sep->vertical);
    CHECK(sep->thickness == doctest::Approx(2.0f));
}

TEST_CASE("ProgressBar: a radial fill is one quad with the pie material, amount/start/alpha in its state")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto bar = [&](float y, float value, bool radial)
    {
        const int id = t.add(HE::UIWidgetType::ProgressBar);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 80.0f; e.sizeY = 80.0f;
        e.cornerRadius = glm::vec4(40.0f);
        e.setProp("Value", HE::UIPropValue::ofFloat(value));
        e.setProp("Fill Color", HE::UIPropValue::ofColor({ 0.0f, 1.0f, 0.0f, 0.5f }));
        if (radial)
        {
            e.setProp("Radial", HE::UIPropValue::ofBool(true));
            e.setProp("Start Angle", HE::UIPropValue::ofFloat(90.0f));
        }
        return id;
    };
    // Unset, neither is in the file.
    { nlohmann::json j; t.find(bar(300.0f, 0.3f, false))->writeJson(j);
      CHECK_FALSE(j.contains("radial")); CHECK_FALSE(j.contains("startAngle")); }
    const int part = bar(0.0f, 0.3f, true);
    bar(100.0f, 0.0f, true);
    bar(200.0f, 1.0f, true);
    t.find(part)->renderOpacity = 0.5f;
    registerWidget(cm, t);

    WidgetManager wm;
    REQUIRE(createShown(wm, cm, "mem://w.hasset") != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    auto quadsAt = [&](float y)
    {
        std::vector<UIRenderObject> q;
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.position.y == y) q.push_back(o);
        return q;
    };
    const HE::UUID pie = cm.idForPath(HE::uiRadialFillMaterialPath());
    REQUIRE(pie != HE::UUID{});

    // Track, then the fill over the WHOLE rect with the track's outline.
    const auto p = quadsAt(0.0f);
    REQUIRE(p.size() == 2);
    CHECK(p[0].materialAssetId == HE::UUID{});
    CHECK(p[1].materialAssetId == pie);
    CHECK(p[1].size.x == doctest::Approx(80.0f));
    CHECK(p[1].cornerRadius.x == doctest::Approx(40.0f));
    CHECK(p[1].uiState.x == doctest::Approx(0.3f));
    CHECK(p[1].uiState.y == doctest::Approx(0.25f));           // 90° = a quarter turn
    CHECK(p[1].uiState.z == doctest::Approx(0.25f));           // fill alpha × the element's opacity
    // Empty draws no fill; full is a plain quad (no seam where the lines meet).
    CHECK(quadsAt(100.0f).size() == 1);
    const auto f = quadsAt(200.0f);
    REQUIRE(f.size() == 2);
    CHECK(f[1].materialAssetId == HE::UUID{});
    CHECK(f[1].color.g == doctest::Approx(1.0f));
    // Linear is what it was: a fill 30% wide.
    const auto l = quadsAt(300.0f);
    REQUIRE(l.size() == 2);
    CHECK(l[1].size.x == doctest::Approx(24.0f));
}

TEST_CASE("State effects: glow gets a material on an overlay quad, the surface stays; desaturate greys the quad")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto row = [&](HE::UIWidgetType type, float y)
    {
        const int id = t.add(type);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 200.0f; e.sizeY = 40.0f;
        return id;
    };
    const int a = row(HE::UIWidgetType::Panel, 0.0f);
    const int b = row(HE::UIWidgetType::Panel, 100.0f);
    const int c = row(HE::UIWidgetType::Panel, 200.0f);          // desaturate only
    const int plain = row(HE::UIWidgetType::Panel, 300.0f);      // none
    for (int id : { a, b })
        t.find(id)->setPropAny("Hovered Glow", HE::UIPropValue::ofColor({ 0.4f, 0.7f, 1.0f, 0.8f }));
    {
        HE::UIElement& e = *t.find(a);
        e.cornerRadius = glm::vec4(8.0f);
        e.borderWidth = 2.0f; e.borderColor = { 1.0f, 0.0f, 0.0f, 1.0f };
    }
    {
        HE::UIElement& e = *t.find(c);
        e.setProp("Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
        e.enabled = false;
        e.setPropAny("Disabled Desaturate", HE::UIPropValue::ofFloat(1.0f));
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    wm.tick(1.0f);                               // the disabled blend arrives

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    auto quadsAt = [&](float y)
    {
        std::vector<UIRenderObject> q;
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.position.y == y) q.push_back(o);
        return q;
    };
    const auto qa = quadsAt(0.0f), qb = quadsAt(100.0f), qc = quadsAt(200.0f);
    REQUIRE(qa.size() == 2);
    // The surface: no material, its border and corners as authored.
    CHECK(qa[0].materialAssetId == HE::UUID{});
    CHECK(qa[0].borderWidth == 2.0f);
    CHECK(qa[0].cornerRadius == glm::vec4(8.0f));
    // The light: the material, the same rect, the outline to be cut to.
    const HE::UUID ma = qa[1].materialAssetId;
    CHECK(ma != HE::UUID{});
    CHECK(qa[1].position == qa[0].position);
    CHECK(qa[1].size == qa[0].size);
    CHECK(qa[1].cornerRadius == glm::vec4(8.0f));
    CHECK(qa[1].borderWidth == 0.0f);
    REQUIRE(qb.size() == 2);
    CHECK(qb[1].materialAssetId == ma);          // same values, one material
    // Desaturate: one quad, no material, grey at the red's brightness (and the
    // disabled dim on top).
    REQUIRE(qc.size() == 1);
    CHECK(qc[0].materialAssetId == HE::UUID{});
    CHECK(qc[0].color.r == doctest::Approx(0.299f * HE::kUIDisabledDim));
    CHECK(qc[0].color.g == doctest::Approx(qc[0].color.r));
    CHECK(qc[0].color.b == doctest::Approx(qc[0].color.r));
    CHECK(quadsAt(300.0f).size() == 1);          // no effect, no overlay
    (void)plain;

    // A real UI material with a shader, and nothing on disk.
    const MaterialAsset* m = cm.getMaterial(ma);
    REQUIRE(m);
    CHECK(m->domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));
    CHECK_FALSE(m->customShaderFragGlsl.empty());
    CHECK_FALSE(m->graphParamNames.empty());     // the glow's colour and strength are parameters
    CHECK(std::filesystem::is_empty(dir.path));

    // A Text has no material slot: no glow offered. Desaturate is on its colour.
    HE::UIWidgetTree other;
    const HE::UIElement& text = *other.find(other.add(HE::UIWidgetType::Text));
    bool glow = false, grey = false;
    for (const HE::UIPropDesc& d : text.allProperties())
    { glow = glow || d.name == "Hovered Glow"; grey = grey || d.name == "Disabled Desaturate"; }
    CHECK_FALSE(glow);
    CHECK(grey);
}

TEST_CASE("State effects: saved losslessly, and not at all when there are none")
{
    HE::UIWidgetTree t;
    const int plain = t.add(HE::UIWidgetType::Panel);
    CHECK(HE::uiWidgetTreeToJson(t).find("stateEffects") == std::string::npos);

    HE::UIElement& e = *t.find(plain);
    e.stateEffects[(int)HE::UIEffectState::Hovered].scale = 1.05f;
    e.stateEffects[(int)HE::UIEffectState::Pressed].offsetY = 2.0f;
    e.stateEffects[(int)HE::UIEffectState::Disabled].tint = { 0.5f, 0.5f, 0.5f, 0.75f };
    e.stateEffects[(int)HE::UIEffectState::Focused].glow = { 0.25f, 0.5f, 1.0f, 0.5f };
    e.stateEffects[(int)HE::UIEffectState::Focused].sheen = 0.25f;
    e.stateEffects[(int)HE::UIEffectState::Disabled].desaturate = 0.5f;
    const std::string saved = HE::uiWidgetTreeToJson(t);

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(saved, r));
    CHECK(HE::uiWidgetTreeToJson(r) == saved);
    const HE::UIElement& back = *r.find(plain);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Hovered].scale == 1.05f);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Pressed].offsetY == 2.0f);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Disabled].tint.a == 0.75f);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Focused].glow.a == 0.5f);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Focused].sheen == 0.25f);
    CHECK(back.stateEffects[(int)HE::UIEffectState::Disabled].desaturate == 0.5f);
    // …and a copy carries them.
    CHECK(back.clone()->stateEffects[(int)HE::UIEffectState::Hovered].scale == 1.05f);
}

// ═══ B10: contrast ═══════════════════════════════════════════════════════════
// The numbers here are WCAG 2.1's, and they are checked against the values the
// standard itself publishes rather than against what the code happens to
// produce — a luminance formula that is self-consistent and wrong is exactly
// the bug a round-trip test cannot see.
TEST_CASE("Contrast: the ratio is the standard's, not a resemblance of it")
{
    const glm::vec4 black{ 0.0f, 0.0f, 0.0f, 1.0f };
    const glm::vec4 white{ 1.0f, 1.0f, 1.0f, 1.0f };

    CHECK(HE::uiRelativeLuminance(black) == doctest::Approx(0.0f));
    CHECK(HE::uiRelativeLuminance(white) == doctest::Approx(1.0f));
    // The extremes of the scale, and its floor: a colour against itself is 1.
    CHECK(HE::uiContrastRatio(black, white) == doctest::Approx(21.0f));
    CHECK(HE::uiContrastRatio(white, black) == doctest::Approx(21.0f));   // symmetric
    CHECK(HE::uiContrastRatio(white, white) == doctest::Approx(1.0f));

    // Mid grey (#808080): luminance 0.2159, so 3.95 against white and 5.32
    // against black. Worth pinning because it is the value people expect to be
    // 0.5 and is not — the transfer function is the whole difference between
    // this check and a wrong one that averages the channels.
    const glm::vec4 grey{ 128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 1.0f };
    CHECK(HE::uiRelativeLuminance(grey) == doctest::Approx(0.2159f).epsilon(0.01));
    CHECK(HE::uiContrastRatio(grey, white) == doctest::Approx(3.95f).epsilon(0.01));
    CHECK(HE::uiContrastRatio(grey, black) == doctest::Approx(5.32f).epsilon(0.01));

    // Green weighs more than blue by a factor of ten in the eye, and that is
    // the whole reason luminance is not the average of the channels.
    CHECK(HE::uiRelativeLuminance({ 0.0f, 1.0f, 0.0f, 1.0f })
          > HE::uiRelativeLuminance({ 0.0f, 0.0f, 1.0f, 1.0f }) * 9.0f);
}

TEST_CASE("Contrast: a label is measured against what it actually stands on")
{
    HE::UIWidgetTree t;
    const int panel = t.add(HE::UIWidgetType::Panel);
    static_cast<HE::UIPanel*>(t.find(panel))->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->parentId = panel;
    HE::UIText* lab = static_cast<HE::UIText*>(t.find(label));
    lab->fontSize = 16.0f;

    // White on white: the worst there is, and it is the label that is named,
    // not the panel.
    lab->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    auto bad = HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f });
    REQUIRE(bad.size() == 1);
    CHECK(bad[0].elementId == label);
    CHECK(bad[0].textProp == "Color");
    CHECK(bad[0].againstId == panel);
    CHECK(bad[0].againstProp == "Color");
    CHECK(bad[0].ratio == doctest::Approx(1.0f));
    CHECK(bad[0].required == doctest::Approx(4.5f));

    // Black on the same white panel is fine — and note the BACKDROP is black,
    // so a check that ignored the panel would have called this one legible too.
    // The panel is what decides, which is the claim.
    lab->color = { 0.0f, 0.0f, 0.0f, 1.0f };
    CHECK(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).empty());

    // A container between them changes nothing: a vertical box paints no pixel,
    // so the question passes through it to the panel.
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    t.find(box)->parentId = panel;
    t.find(label)->parentId = box;
    lab->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    REQUIRE(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).size() == 1);

    // Large text is held to 3.0 instead of 4.5 — WCAG's own exception, and the
    // reason the finding carries the font size that decided it.
    lab->color = { 0.537f, 0.537f, 0.537f, 1.0f };   // 4.0 against white
    lab->fontSize = 16.0f;
    REQUIRE(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).size() == 1);
    lab->fontSize = 24.0f;
    CHECK(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).empty());
}

TEST_CASE("Contrast: transparency is composited, not ignored")
{
    HE::UIWidgetTree t;
    const int panel = t.add(HE::UIWidgetType::Panel);
    static_cast<HE::UIPanel*>(t.find(panel))->color = { 0.0f, 0.0f, 0.0f, 1.0f };
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->parentId = panel;
    HE::UIText* lab = static_cast<HE::UIText*>(t.find(label));
    lab->fontSize = 16.0f;

    // The usual way a label is made "muted": white, turned down. At full alpha
    // it is 21:1 on black; at 0.2 the eye sees a very dark grey and the ratio
    // collapses. A check that read the authored colour would pass both.
    lab->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    CHECK(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).empty());
    lab->color.a = 0.2f;
    auto bad = HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f });
    REQUIRE(bad.size() == 1);
    CHECK(bad[0].ratio < 4.5f);
    CHECK(bad[0].textColor.a == doctest::Approx(1.0f));   // reported as composited

    // …and a see-through panel does not hide what is behind it either: the same
    // white-on-white as before, arrived at through a panel that is half there
    // over a white page.
    static_cast<HE::UIPanel*>(t.find(panel))->color = { 1.0f, 1.0f, 1.0f, 0.5f };
    lab->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    bad = HE::uiCheckContrast(t, { 1.0f, 1.0f, 1.0f, 1.0f });
    REQUIRE(bad.size() == 1);
    CHECK(bad[0].backColor.r == doctest::Approx(1.0f));
    CHECK(bad[0].ratio == doctest::Approx(1.0f));
}

TEST_CASE("Contrast: a field's text stands on the field, a button's on the button")
{
    HE::UIWidgetTree t;
    // A dark page. The field is light and its text is dark: legible on the
    // field, and it would look unreadable to anything that measured it against
    // the page instead.
    const int field = t.add(HE::UIWidgetType::TextInput);
    HE::UITextInput* fi = static_cast<HE::UITextInput*>(t.find(field));
    fi->backColor = { 1.0f, 1.0f, 1.0f, 1.0f };
    fi->textColor = { 0.0f, 0.0f, 0.0f, 1.0f };
    CHECK(HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f }).empty());
    fi->textColor = { 1.0f, 1.0f, 1.0f, 1.0f };
    auto bad = HE::uiCheckContrast(t, { 0.0f, 0.0f, 0.0f, 1.0f });
    REQUIRE(bad.size() == 1);
    CHECK(bad[0].againstId == field);
    CHECK(bad[0].againstProp == "Back Color");

    // A button's caption is a Text CHILD (there is no built-in label), so the
    // surface it stands on is the button's normal colour — found by the walk
    // upwards, not by a rule about buttons.
    HE::UIWidgetTree b;
    const int btn = b.add(HE::UIWidgetType::Button);
    static_cast<HE::UIButton*>(b.find(btn))->color = { 0.95f, 0.95f, 0.95f, 1.0f };
    const int cap = b.add(HE::UIWidgetType::Text);
    b.find(cap)->parentId = btn;
    static_cast<HE::UIText*>(b.find(cap))->color = { 1.0f, 1.0f, 1.0f, 1.0f };
    static_cast<HE::UIText*>(b.find(cap))->fontSize = 16.0f;
    auto bb = HE::uiCheckContrast(b, { 0.0f, 0.0f, 0.0f, 1.0f });
    REQUIRE(bb.size() == 1);
    CHECK(bb[0].elementId == cap);
    CHECK(bb[0].againstId == btn);
    CHECK(bb[0].againstProp == "Normal Color");
}

// The check exists to be RUN over what ships, not only over trees a test built.
// This is the run: every component in the engine library, dressed by the
// default theme, in both modes.
TEST_CASE("Contrast: text over a picture is not judged against what lies behind the picture")
{
    HE::UIWidgetTree t;
    const int card = t.add(HE::UIWidgetType::Panel);
    t.find(card)->setProp("Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 0.0f, 0.0f }));
    const int picture = t.add(HE::UIWidgetType::Image);
    t.find(picture)->parentId = card;
    const int text = t.add(HE::UIWidgetType::Text);
    t.find(text)->parentId = card;
    t.find(text)->setProp("Color", HE::UIPropValue::ofColor({ 0.1f, 0.1f, 0.1f, 1.0f }));

    // Dark ink on a dark page, and no picture: a finding.
    const glm::vec4 page(0.05f, 0.05f, 0.05f, 1.0f);
    CHECK(HE::uiCheckContrast(t, page).size() == 1);
    // The same ink on parchment: the check cannot see parchment and says nothing.
    t.find(picture)->texture = "UI/Parchment.hasset";
    CHECK(HE::uiCheckContrast(t, page).empty());
}

#ifdef HE_EDITOR_DEPS_DIR
TEST_CASE("Contrast: every shipped component is legible in both modes")
{
    const std::filesystem::path dir =
        std::filesystem::path(HE_EDITOR_DEPS_DIR) / "EngineContent" / "Widgets";
    REQUIRE(std::filesystem::is_directory(dir));
    ContentManager cm(dir.string());

    for (const HE::UIThemeMode mode : { HE::UIThemeMode::Light, HE::UIThemeMode::Dark })
    {
        CAPTURE(HE::uiThemeModeName(mode));
        // The page a component sits on is the theme's Background — the same
        // colour an application paints behind everything, which is what makes
        // this the real question and not a hypothetical one.
        const glm::vec4 page =
            HE::uiDefaultTheme().colorFor(HE::UIThemeRole::Background, mode);

        for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
        {
            if (entry.path().extension() != ".hasset") continue;
            const std::string file = std::filesystem::relative(entry.path(), dir).generic_string();
            CAPTURE(file);
            const HE::UUID id = cm.loadAsset(file);
            REQUIRE(id != HE::UUID{});
            const UIWidgetAsset* asset = cm.getWidget(id);
            REQUIRE(asset);

            HE::UIWidgetTree t;
            REQUIRE(HE::uiWidgetTreeFromJson(asset->treeJson, t));
            HE::uiApplyTheme(t, HE::uiDefaultTheme(), mode);

            for (const HE::UIContrastFinding& f : HE::uiCheckContrast(t, page))
            {
                const HE::UIElement* e = t.find(f.elementId);
                // No exemptions. There used to be one — text on an Accent
                // surface, four findings across the OK caption and the badge's
                // number — and it was not a rule about contrast but a gap in the
                // vocabulary: `Text` is the reading colour of the PAGE, and
                // there was no role meaning "the colour to write ON the accent".
                // UIThemeRole::AccentText is that role, the two components are
                // bound to it, and the check is strict again.
                CAPTURE(e ? e->name : std::string("?"));
                CAPTURE(f.textProp);
                CAPTURE(f.ratio);
                CAPTURE(f.required);
                CHECK_MESSAGE(false, "text is not legible on what it stands on");
            }
        }
    }
}
#endif

// ═══ B10: the text catalog ═══════════════════════════════════════════════════
// Resolved by ASSIGNMENT, exactly the way a theme is, so everything downstream
// keeps reading plain fields and switching language is one pass.
TEST_CASE("Text catalog: a bound property takes the language's text")
{
    HE::UITextCatalog c;
    c.fallback = "en";
    c.set("en", "greet", "Hello");
    c.set("en", "bye",   "Goodbye");
    c.set("de", "greet", "Hallo");   // half-translated on purpose

    HE::UIWidgetTree t;
    const int a = t.add(HE::UIWidgetType::Text);
    const int b = t.add(HE::UIWidgetType::Text);
    t.find(a)->setTextKey("Text", "greet");
    t.find(b)->setTextKey("Text", "bye");
    t.find(b)->setTextKey("Tooltip", "greet");   // any String property, not just Text
    static_cast<HE::UIText*>(t.find(a))->text = "AUTHORED";
    static_cast<HE::UIText*>(t.find(b))->text = "AUTHORED";

    CHECK(HE::uiApplyTextCatalog(t, c, "en") == 3);
    CHECK(t.find(a)->getPropAny("Text").s == "Hello");
    CHECK(t.find(b)->getPropAny("Text").s == "Goodbye");
    CHECK(t.find(b)->tooltip == "Hello");
    // Nothing to write the second time round — the count is what tells a caller
    // whether anything has to be redrawn, so it must not lie.
    CHECK(HE::uiApplyTextCatalog(t, c, "en") == 0);

    // German has "greet" and not "bye": the first switches, the second falls
    // back to English rather than going blank or showing the key.
    CHECK(HE::uiApplyTextCatalog(t, c, "de") == 2);
    CHECK(t.find(a)->getPropAny("Text").s == "Hallo");
    CHECK(t.find(b)->getPropAny("Text").s == "Goodbye");

    // A key the catalog does not know AT ALL leaves the property alone: "not
    // translated yet" and "translated to nothing" are different answers.
    t.find(a)->setTextKey("Text", "missing");
    CHECK(HE::uiApplyTextCatalog(t, c, "de") == 0);
    CHECK(t.find(a)->getPropAny("Text").s == "Hallo");
    // …and an empty translation IS a translation.
    c.set("de", "missing", "");
    CHECK(HE::uiApplyTextCatalog(t, c, "de") == 1);
    CHECK(t.find(a)->getPropAny("Text").s.empty());

    // A key on a property that is not a string writes nothing rather than
    // coercing — a black label nobody can explain is worse than an untranslated
    // one.
    const int col = t.add(HE::UIWidgetType::Panel);
    t.find(col)->setTextKey("Color", "greet");
    CHECK(HE::uiApplyTextCatalog(t, c, "de") == 0);
}

TEST_CASE("Text catalog: the binding survives the file, and costs nothing unbound")
{
    HE::UIWidgetTree t;
    const int e = t.add(HE::UIWidgetType::Text);
    CHECK(HE::uiWidgetTreeToJson(t).find("textKeys") == std::string::npos);

    t.find(e)->setTextKey("Text", "greet");
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.find(e)->textKeyFor("Text") == "greet");
    CHECK(back.find(e)->clone()->textKeyFor("Text") == "greet");
    // Unbinding is writing an empty key, the same way a theme role is unbound.
    back.find(e)->setTextKey("Text", "");
    CHECK(back.find(e)->textKeys.empty());

    // The catalog's own file keeps the author's order — it is read by people who
    // translate it, and a map would reshuffle every language on every save.
    HE::UITextCatalog c;
    c.set("en", "zebra", "Zebra");
    c.set("en", "apple", "Apple");
    HE::UITextCatalog round;
    REQUIRE(HE::uiTextCatalogFromJson(HE::uiTextCatalogToJson(c), round));
    REQUIRE(round.languages.size() == 1);
    REQUIRE(round.languages[0].second.size() == 2);
    CHECK(round.languages[0].second[0].first == "zebra");
    CHECK(*round.find("en", "apple") == "Apple");
    CHECK(round.find("en", "nothing") == nullptr);
}

TEST_CASE("Text catalog: switching language re-resolves every live widget")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setTextKey("Text", "greet");
    static_cast<HE::UIText*>(t.find(label))->text = "AUTHORED";
    registerWidget(cm, t);

    HE::UITextCatalog c;
    c.set("en", "greet", "Hello");
    c.set("de", "greet", "Hallo");

    WidgetManager wm;
    wm.setTextCatalog(c);
    // No language asked for yet, so the catalog's fallback answers: an
    // application that never sets one still shows text and not keys.
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    CHECK(wm.tree(id)->find(label)->getPropAny("Text").s == "Hello");

    wm.consumeVisualDirty();
    wm.setLanguage("de");
    CHECK(wm.tree(id)->find(label)->getPropAny("Text").s == "Hallo");
    CHECK(wm.consumeVisualDirty());        // something changed, so redraw
    // …and asking for the same language again is not a reason to wake up.
    wm.setLanguage("de");
    CHECK_FALSE(wm.consumeVisualDirty());
}

// D4, first of four: a gap is not a rounding.
//
// The theme has carried two number scales since it was written, `radius` and
// `spacing`, both editable in the theme editor. Only one of them was ever read:
// every Float binding that was not a font size resolved against `radius`, so
// the spacing steps were a field an author could set and never see. Since the
// two arrays hold the same defaults (4/8/16), nothing looked wrong until a
// theme moved one of them.
TEST_CASE("Theme: padding and spacing read the spacing steps, rounding reads the radius steps")
{
    HE::UITheme theme;
    // Pulled apart on purpose: with the defaults the bug is invisible.
    theme.spacing[static_cast<int>(HE::UIThemeSize::Medium)] = 99.0f;
    theme.radius[static_cast<int>(HE::UIThemeSize::Medium)]  = 7.0f;
    theme.textSize[static_cast<int>(HE::UIThemeTextLevel::Body)] = 21.0f;

    HE::UIWidgetTree t;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    HE::UIElement* b = t.find(box);
    b->setThemeRole("Padding", "Medium");
    b->setThemeRole("Spacing", "Medium");
    b->setThemeRole("Corner Radius", "Medium");
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setThemeRole("FontSize", "Body");

    HE::uiApplyTheme(t, theme, HE::UIThemeMode::Light);
    CHECK(b->getProp("Padding").f == doctest::Approx(99.0f));
    CHECK(b->getProp("Spacing").f == doctest::Approx(99.0f));
    CHECK(b->getPropAny("Corner Radius").f == doctest::Approx(7.0f));
    CHECK(t.find(txt)->getProp("FontSize").f == doctest::Approx(21.0f));

    // The rule itself, so the designer's role button and the resolver cannot
    // drift apart again: three scales, and the PROPERTY picks which one.
    CHECK(HE::uiThemeScaleFor("Padding")       == HE::UIThemeScale::Spacing);
    CHECK(HE::uiThemeScaleFor("Spacing")       == HE::UIThemeScale::Spacing);
    CHECK(HE::uiThemeScaleFor("FontSize")      == HE::UIThemeScale::Text);
    CHECK(HE::uiThemeScaleFor("Corner Radius") == HE::UIThemeScale::Radius);
    CHECK(HE::uiThemeScaleFor("Border Width")  == HE::UIThemeScale::Radius);
    // A number no vocabulary can name still answers Radius rather than nothing,
    // which is what a hand-written binding on it used to resolve to.
    CHECK(HE::uiThemeScaleFor("Min")           == HE::UIThemeScale::Radius);
    CHECK_FALSE(HE::uiThemeScaleBindable("Min"));
    CHECK(HE::uiThemeScaleBindable("Padding"));
    CHECK(HE::uiThemeScaleBindable("Spacing"));
    CHECK(HE::uiThemeScaleBindable("FontSize"));
}

// D4, second of four: a floor and a ceiling that hold whoever does the placing.
//
// minSize used to live on the four container types and was read in exactly one
// situation, "Size To Content" being on. It is a base property now, together
// with a maxSize that did not exist, and it is applied to the finished RECT —
// which is the only place it can work for a box's child (whose size field the
// box ignores) or for a stretched anchor (whose size field is a negative inset).
TEST_CASE("Layout: Min and Max Size hold the rect, whoever computed it")
{
    HE::UIWidgetCanvas canvas{};
    canvas.width = 800.0f; canvas.height = 600.0f;
    canvas.scaleX = canvas.scaleY = 1.0f;

    SUBCASE("a stretched anchor is held, and the pivot stays put")
    {
        HE::UIWidgetTree t;
        const int p = t.add(HE::UIWidgetType::Panel);
        HE::UIElement* e = t.find(p);
        HE::uiSetAnchorPreset(*e, HE::kUIAnchorFill);
        e->posX = e->posY = 0.0f; e->sizeX = e->sizeY = 0.0f;
        e->pivotX = e->pivotY = 0.5f;
        // Unbound it fills the whole canvas: the size FIELD says 0, which on a
        // stretched axis means "exactly the anchored span".
        CHECK(HE::uiElementRect(t, *e, &canvas).w == doctest::Approx(800.0f));

        e->maxSizeX = 300.0f;
        const HE::UIWidgetRect r = HE::uiElementRect(t, *e, &canvas);
        CHECK(r.w == doctest::Approx(300.0f));
        CHECK(r.h == doctest::Approx(600.0f));      // the other axis is untouched
        // Centred pivot, so the ceiling takes the same amount off each side.
        CHECK(r.x == doctest::Approx(250.0f));
        // And the unbounded answer is still there to be asked for.
        CHECK(HE::uiElementRectUnbounded(t, *e, &canvas).w == doctest::Approx(800.0f));

        // Left-pinned instead: the left edge is what stays.
        e->pivotX = 0.0f;
        CHECK(HE::uiElementRect(t, *e, &canvas).x == doctest::Approx(0.0f));

        // A ceiling below the floor loses.
        e->minSizeX = 500.0f;
        CHECK(HE::uiElementRect(t, *e, &canvas).w == doctest::Approx(500.0f));
    }

    SUBCASE("a box's child is held too, though the box computed its slot")
    {
        HE::UIWidgetTree t;
        const int v = t.add(HE::UIWidgetType::VerticalBox);
        { auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(v));
          b->padding = 0.0f; b->spacing = 0.0f; }
        t.find(v)->sizeX = 400.0f; t.find(v)->sizeY = 300.0f;
        t.find(v)->pivotX = t.find(v)->pivotY = 0.0f;
        const int c = t.add(HE::UIWidgetType::Panel);
        t.find(c)->parentId = v;
        t.find(c)->sizeY = 50.0f;
        t.find(c)->pivotX = 0.0f;
        // Across the axis the box hands over its full inner width…
        CHECK(HE::uiElementRect(t, *t.find(c), &canvas).w == doctest::Approx(400.0f));
        // …and the ceiling holds it anyway, which is the whole point: the size
        // field the author would otherwise reach for is not read here at all.
        t.find(c)->maxSizeX = 120.0f;
        CHECK(HE::uiElementRect(t, *t.find(c), &canvas).w == doctest::Approx(120.0f));
    }

    SUBCASE("a measured box stops at its ceiling, in the size field as well")
    {
        HE::UIWidgetTree t;
        const int v = t.add(HE::UIWidgetType::VerticalBox);
        { auto* b = dynamic_cast<HE::UIBoxBase*>(t.find(v));
          b->padding = 0.0f; b->spacing = 0.0f; b->sizeToContent = true; }
        for (int i = 0; i < 4; ++i)
        {
            const int c = t.add(HE::UIWidgetType::Panel);
            t.find(c)->parentId = v; t.find(c)->sizeY = 30.0f; t.find(c)->sizeX = 40.0f;
        }
        HE::uiApplyAutoSize(t, &canvas);
        CHECK(t.find(v)->sizeY == doctest::Approx(120.0f));

        // The FIELD has to be held, not only the rect: a parent box adds these
        // numbers up when it stacks its children.
        t.find(v)->maxSizeY = 70.0f;
        HE::uiApplyAutoSize(t, &canvas);
        CHECK(t.find(v)->sizeY == doctest::Approx(70.0f));

        t.find(v)->minSizeY = 200.0f;   // the floor still wins over the ceiling
        HE::uiApplyAutoSize(t, &canvas);
        CHECK(t.find(v)->sizeY == doctest::Approx(200.0f));
    }

    SUBCASE("both pairs round-trip, and an unbounded element writes neither key")
    {
        HE::UIWidgetTree t;
        const int p = t.add(HE::UIWidgetType::Button);
        const std::string plain = HE::uiWidgetTreeToJson(t);
        CHECK(plain.find("minSize") == std::string::npos);
        CHECK(plain.find("maxSize") == std::string::npos);

        t.find(p)->setPropAny("Min Size", HE::UIPropValue::ofVec2({ 10.0f, 20.0f }));
        t.find(p)->setPropAny("Max Size", HE::UIPropValue::ofVec2({ 30.0f, 40.0f }));
        // A negative bound is not a third meaning; it lands on "no bound".
        t.find(p)->setPropAny("Max Size", HE::UIPropValue::ofVec2({ 30.0f, -5.0f }));

        HE::UIWidgetTree r;
        REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
        CHECK(r.find(p)->minSizeX == doctest::Approx(10.0f));
        CHECK(r.find(p)->minSizeY == doctest::Approx(20.0f));
        CHECK(r.find(p)->maxSizeX == doctest::Approx(30.0f));
        CHECK(r.find(p)->maxSizeY == doctest::Approx(0.0f));

        // And a clone carries them, which is what a component copy is.
        const auto cl = r.find(p)->clone();
        CHECK(cl->minSizeX == doctest::Approx(10.0f));
        CHECK(cl->maxSizeX == doctest::Approx(30.0f));
    }
}

TEST_CASE("Snapping: the lines an element may line itself up with")
{
    HE::UIWidgetCanvas canvas{};
    canvas.width = 800.0f; canvas.height = 600.0f;
    canvas.scaleX = canvas.scaleY = 1.0f;

    // Two panels side by side under the canvas itself, laid out top-left so the
    // numbers below are the rects and not a pivot puzzle.
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int a = t.add(HE::UIWidgetType::Panel);
    const int b = t.add(HE::UIWidgetType::Panel);
    for (int id : { a, b })
    {
        HE::UIElement* e = t.find(id);
        e->pivotX = e->pivotY = 0.0f;
        HE::uiSetAnchorPreset(*e, 0);          // top-left
        e->sizeX = 100.0f; e->sizeY = 50.0f;
    }
    t.find(a)->posX = 100.0f; t.find(a)->posY = 100.0f;
    t.find(b)->posX = 400.0f; t.find(b)->posY = 300.0f;

    SUBCASE("a sibling's edges and middle, the frame's, and never its own")
    {
        const std::vector<HE::UISnapLine> c = HE::uiSnapCandidates(t, *t.find(a), &canvas);
        const auto has = [&c](float pos, bool vertical, bool center)
        {
            for (const HE::UISnapLine& L : c)
                if (L.vertical == vertical && L.center == center &&
                    std::abs(L.pos - pos) < 0.001f) return true;
            return false;
        };
        // The sibling: left, middle, right — and the same three lying down.
        CHECK(has(400.0f, true,  false));
        CHECK(has(450.0f, true,  true));
        CHECK(has(500.0f, true,  false));
        CHECK(has(300.0f, false, false));
        CHECK(has(325.0f, false, true));
        CHECK(has(350.0f, false, false));
        // The frame around it: no parent, so the canvas.
        CHECK(has(0.0f,   true,  false));
        CHECK(has(400.0f, true,  true));       // the canvas middle, as a middle
        CHECK(has(800.0f, true,  false));
        CHECK(has(300.0f, false, true));
        // Its own edges are not offered: an element cannot align to itself.
        CHECK_FALSE(has(100.0f, true,  false));
        CHECK_FALSE(has(200.0f, true,  false));
        // A hidden sibling offers nothing — the designer does not draw it either.
        t.find(b)->visible = false;
        const std::vector<HE::UISnapLine> c2 = HE::uiSnapCandidates(t, *t.find(a), &canvas);
        CHECK(c2.size() == c.size() - 6);
    }

    SUBCASE("the nearest catch inside the threshold wins, and only inside it")
    {
        const std::vector<HE::UISnapLine> c = HE::uiSnapCandidates(t, *t.find(a), &canvas);
        // Four short of the line at 400 — where the canvas's middle and the
        // sibling's left edge both lie — and the rect's left edge catches it.
        HE::UIWidgetRect r{ 396.0f, 100.0f, 100.0f, 50.0f };
        HE::UISnapResult s = HE::uiSnapDelta(r, c, 6.0f);
        CHECK(s.lineX >= 0);
        CHECK(s.dx == doctest::Approx(4.0f));
        CHECK(c[s.lineX].pos == doctest::Approx(400.0f));
        // …its top is on nothing, so that axis stays where it is.
        CHECK(s.lineY == -1);
        CHECK(s.dy == doctest::Approx(0.0f));

        // Eight short is out of reach: nothing at all, not a smaller nudge.
        r.x = 392.0f;
        s = HE::uiSnapDelta(r, c, 6.0f);
        CHECK(s.lineX == -1);
        CHECK(s.dx == doctest::Approx(0.0f));

        // A threshold of zero is snapping switched off, not "snap exactly".
        r.x = 400.0f;
        CHECK(HE::uiSnapDelta(r, c, 0.0f).lineX == -1);
    }

    SUBCASE("a resize offers only the edge under the cursor")
    {
        const std::vector<HE::UISnapLine> c = HE::uiSnapCandidates(t, *t.find(a), &canvas);
        // One rect with a catch waiting on EACH side, four units away: its left
        // edge under the canvas middle at 400, its right edge under the
        // sibling's middle at 450. Which one is taken says whether the mask is
        // being read, because the distance cannot decide it.
        const HE::UIWidgetRect r{ 396.0f, 100.0f, 50.0f, 50.0f };
        HE::UISnapResult s = HE::uiSnapDelta(r, c, 6.0f, HE::kUISnapMin, 0);
        REQUIRE(s.lineX >= 0);
        CHECK(s.dx == doctest::Approx(4.0f));
        CHECK(c[s.lineX].pos == doctest::Approx(400.0f));
        // The other edge takes the other line, and moves by the same four.
        s = HE::uiSnapDelta(r, c, 6.0f, HE::kUISnapMax, 0);
        REQUIRE(s.lineX >= 0);
        CHECK(s.dx == doctest::Approx(4.0f));
        CHECK(c[s.lineX].pos == doctest::Approx(450.0f));
        // A mask of nothing on an axis is that axis standing still.
        CHECK(HE::uiSnapDelta(r, c, 6.0f, 0, 0).lineX == -1);
    }

    SUBCASE("a child of a box offers its box, not the canvas")
    {
        HE::UIWidgetTree bt;
        bt.canvasWidth = 800.0f; bt.canvasHeight = 600.0f;
        const int panel = bt.add(HE::UIWidgetType::Panel);
        { HE::UIElement* p = bt.find(panel);
          p->pivotX = p->pivotY = 0.0f; HE::uiSetAnchorPreset(*p, 0);
          p->posX = 200.0f; p->posY = 50.0f; p->sizeX = 200.0f; p->sizeY = 100.0f; }
        const int kid = bt.add(HE::UIWidgetType::Button);
        { HE::UIElement* k = bt.find(kid);
          k->parentId = panel; k->pivotX = k->pivotY = 0.0f;
          HE::uiSetAnchorPreset(*k, 0); k->sizeX = 40.0f; k->sizeY = 20.0f; }
        const std::vector<HE::UISnapLine> c = HE::uiSnapCandidates(bt, *bt.find(kid), &canvas);
        // A lone child: six lines, and they are the panel's, not the canvas's.
        REQUIRE(c.size() == 6);
        CHECK(c[0].pos == doctest::Approx(200.0f));   // the panel's left
        CHECK(c[1].pos == doctest::Approx(300.0f));   // its middle
        CHECK(c[2].pos == doctest::Approx(400.0f));   // its right
        CHECK(c[1].center);
        CHECK(c[0].fromId == 0);                      // the frame, not a neighbour
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// D4: several elements at once — roots, the rubber band, copy/paste, lining up
// ─────────────────────────────────────────────────────────────────────────────

namespace
{
    // A top-left anchored, top-left pivoted element at a known rect, so the
    // numbers in the cases below ARE the rects.
    int placeTL(HE::UIWidgetTree& t, HE::UIWidgetType type, int parent,
                float x, float y, float w, float h)
    {
        const int id = t.add(type);
        HE::UIElement* e = t.find(id);
        e->parentId = parent;
        e->pivotX = e->pivotY = 0.0f;
        HE::uiSetAnchorPreset(*e, 0);
        e->posX = x; e->posY = y; e->sizeX = w; e->sizeY = h;
        return id;
    }
    bool holds(const std::vector<int>& v, int id)
    { return std::find(v.begin(), v.end(), id) != v.end(); }
}

TEST_CASE("Selection roots: a child of something selected is not a second thing")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int panel = placeTL(t, HE::UIWidgetType::Panel,  0,     100, 100, 300, 200);
    const int inner = placeTL(t, HE::UIWidgetType::Button, panel,  10,  10,  80,  30);
    const int deep  = placeTL(t, HE::UIWidgetType::Text,   inner,  0,   0,  40,  10);
    const int other = placeTL(t, HE::UIWidgetType::Panel,  0,     500, 100, 100, 100);

    // The panel covers everything under it, whichever order they were named.
    const std::vector<int> r = HE::uiSelectionRoots(t, { deep, other, inner, panel });
    REQUIRE(r.size() == 2);
    // …and the answer comes back in TREE order, not click order.
    CHECK(r[0] == panel);
    CHECK(r[1] == other);

    // A grandchild with only its GRANDPARENT selected is covered just the same.
    const std::vector<int> r2 = HE::uiSelectionRoots(t, { deep, panel });
    REQUIRE(r2.size() == 1);
    CHECK(r2[0] == panel);

    // Two siblings inside the panel, the panel itself not selected: both stay.
    const std::vector<int> r3 = HE::uiSelectionRoots(t, { inner, other });
    CHECK(r3.size() == 2);

    // An id the tree never held is dropped, not returned as a root.
    CHECK(HE::uiSelectionRoots(t, { 999 }).empty());
}

TEST_CASE("Rubber band: wholly inside, visible, and roots only")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int a     = placeTL(t, HE::UIWidgetType::Panel,  0, 100, 100, 100, 50);
    const int aKid  = placeTL(t, HE::UIWidgetType::Button, a,  10,  10,  20, 20);
    const int b     = placeTL(t, HE::UIWidgetType::Panel,  0, 300, 100, 100, 50);
    const int half  = placeTL(t, HE::UIWidgetType::Panel,  0, 450, 100, 100, 50); // crosses 500
    const int ghost = placeTL(t, HE::UIWidgetType::Panel,  0, 200, 200,  50, 50);
    t.find(ghost)->visible = false;

    const std::vector<int> hit = HE::uiElementsInside(t, { 50.0f, 50.0f, 450.0f, 300.0f });
    CHECK(holds(hit, a));
    CHECK(holds(hit, b));
    // The panel's child lies inside the box too, but it follows its panel.
    CHECK_FALSE(holds(hit, aKid));
    // Half in is not in: the box has to contain the whole rect.
    CHECK_FALSE(holds(hit, half));
    // What is not drawn cannot be lassoed.
    CHECK_FALSE(holds(hit, ghost));
    CHECK(hit.size() == 2);

    // A box around the child alone, inside the panel, picks the child.
    const std::vector<int> kidOnly = HE::uiElementsInside(t, { 105.0f, 105.0f, 40.0f, 40.0f });
    REQUIRE(kidOnly.size() == 1);
    CHECK(kidOnly[0] == aKid);
}

TEST_CASE("Clipboard: a subtree comes back whole, with fresh ids and its order")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int panel = placeTL(t, HE::UIWidgetType::Panel,  0,     100, 100, 300, 200);
    const int btn   = placeTL(t, HE::UIWidgetType::Button, panel,  10,  10,  80,  30);
    const int lbl   = placeTL(t, HE::UIWidgetType::Text,   panel,  10,  50,  80,  30);
    const int lone  = placeTL(t, HE::UIWidgetType::Image,  0,     500, 100,  50,  50);
    t.find(panel)->name = "Card";
    t.find(btn)->name   = "Ok";
    t.find(lbl)->name   = "Title";
    // The label is moved in FRONT of the button, so the document's paint order
    // is Title, Ok — and a paste has to keep it that way round.
    REQUIRE(t.moveElement(lbl, panel, btn));

    // Selecting the panel and one of its children copies the panel ONCE.
    const std::string doc = HE::uiElementsToClipboard(t, { btn, panel, lone });
    REQUIRE_FALSE(doc.empty());

    SUBCASE("onto the canvas, shifted")
    {
        const std::size_t before = t.elements.size();
        const std::vector<int> fresh = HE::uiElementsFromClipboard(t, doc, 0, 20.0f, 20.0f);
        REQUIRE(fresh.size() == 2);                        // the two roots
        CHECK(t.elements.size() == before + 4);            // panel + 2 kids + image
        const HE::UIElement* p2 = t.find(fresh[0]);
        REQUIRE(p2);
        CHECK(p2->id != panel);
        CHECK(p2->name == "Card");
        CHECK(p2->parentId == 0);
        CHECK(p2->posX == doctest::Approx(120.0f));        // the root moved…
        const std::vector<int> kids = t.childrenOf(p2->id);
        REQUIRE(kids.size() == 2);
        CHECK(t.find(kids[0])->name == "Title");            // …in the copied order…
        CHECK(t.find(kids[1])->name == "Ok");
        CHECK(t.find(kids[1])->posX == doctest::Approx(10.0f)); // …the children did not
        // The originals are untouched, and the copy's ids are all new.
        CHECK(t.childrenOf(panel).size() == 2);
        for (int k : kids) { CHECK(k != btn); CHECK(k != lbl); }
        const HE::UIElement* i2 = t.find(fresh[1]);
        REQUIRE(i2);
        CHECK(i2->type() == HE::UIWidgetType::Image);
        CHECK(i2->posX == doctest::Approx(520.0f));
    }

    SUBCASE("into a container, which is where a paste with a selection lands")
    {
        const int target = placeTL(t, HE::UIWidgetType::Panel, 0, 0, 400, 200, 200);
        const std::vector<int> fresh = HE::uiElementsFromClipboard(t, doc, target);
        REQUIRE(fresh.size() == 2);
        CHECK(t.find(fresh[0])->parentId == target);
        CHECK(t.find(fresh[1])->parentId == target);
        // Grandchildren hang off the COPIED panel, not off the target.
        CHECK(t.childrenOf(fresh[0]).size() == 2);
        CHECK(t.childrenOf(target).size() == 2);
    }

    SUBCASE("into something that takes no children: nothing, and the tree untouched")
    {
        // Only a List View refuses (its rows come from its template); an Image
        // holds whatever is pasted into it like any other element.
        const int list = t.add(HE::UIWidgetType::ListView);
        const std::size_t before = t.elements.size();
        CHECK(HE::uiElementsFromClipboard(t, doc, list).empty());
        CHECK(t.elements.size() == before);
        // …and a document that is not one.
        CHECK(HE::uiElementsFromClipboard(t, "not json", 0).empty());
        CHECK(HE::uiElementsFromClipboard(t, "{}", 0).empty());
        CHECK(t.elements.size() == before);
    }

    SUBCASE("nothing selected is an empty document")
    {
        CHECK(HE::uiElementsToClipboard(t, {}).empty());
        CHECK(HE::uiElementsToClipboard(t, { 999 }).empty());
    }
}

TEST_CASE("Lining up: the edges, the middles, and the spacing between")
{
    HE::UIWidgetCanvas canvas{};
    canvas.width = 800.0f; canvas.height = 600.0f;
    canvas.scaleX = canvas.scaleY = 1.0f;

    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    // Three boxes of different widths at ragged positions.
    const int a = placeTL(t, HE::UIWidgetType::Panel, 0, 100, 100, 100, 50);
    const int b = placeTL(t, HE::UIWidgetType::Panel, 0, 250, 130,  50, 80);
    const int c = placeTL(t, HE::UIWidgetType::Panel, 0, 500, 110, 200, 40);
    const auto rect = [&](int id) { return HE::uiElementRect(t, *t.find(id), &canvas); };

    SUBCASE("Left flushes every left edge to the leftmost")
    {
        CHECK(HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::Left, &canvas) == 2);
        CHECK(rect(a).x == doctest::Approx(100.0f));   // was already there: not counted
        CHECK(rect(b).x == doctest::Approx(100.0f));
        CHECK(rect(c).x == doctest::Approx(100.0f));
        // Only the axis asked for moves.
        CHECK(rect(b).y == doctest::Approx(130.0f));
    }
    SUBCASE("Right flushes to the rightmost right edge")
    {
        HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::Right, &canvas);
        CHECK(rect(a).x + rect(a).w == doctest::Approx(700.0f));
        CHECK(rect(b).x + rect(b).w == doctest::Approx(700.0f));
    }
    SUBCASE("the middles meet on the selection's middle")
    {
        // Bounds: 100..700 across, 100..210 down.
        HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::HCenter, &canvas);
        for (int id : { a, b, c })
            CHECK(rect(id).x + rect(id).w * 0.5f == doctest::Approx(400.0f));
        HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::VCenter, &canvas);
        for (int id : { a, b, c })
            CHECK(rect(id).y + rect(id).h * 0.5f == doctest::Approx(155.0f));
    }
    SUBCASE("Top and Bottom")
    {
        HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::Top, &canvas);
        for (int id : { a, b, c }) CHECK(rect(id).y == doctest::Approx(100.0f));
        HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::Bottom, &canvas);
        for (int id : { a, b, c }) CHECK(rect(id).y + rect(id).h == doctest::Approx(180.0f));
    }
    SUBCASE("Distribute keeps the outer two and spaces the gaps evenly")
    {
        // Span 100..700 = 600, widths 100+50+200 = 350, so two gaps of 125:
        // a at 100..200, b at 325..375, c stays at 500..700.
        CHECK(HE::uiAlignElements(t, { a, b, c }, HE::UIAlignOp::DistributeH, &canvas) == 1);
        CHECK(rect(a).x == doctest::Approx(100.0f));
        CHECK(rect(b).x == doctest::Approx(325.0f));
        CHECK(rect(c).x == doctest::Approx(500.0f));
        // Two is not enough to have a "between".
        CHECK(HE::uiAlignElements(t, { a, b }, HE::UIAlignOp::DistributeH, &canvas) == 0);
    }
    SUBCASE("one element lines up with its frame")
    {
        // Alone on the canvas: the canvas is the frame, so Center is the screen's middle.
        HE::uiAlignElements(t, { a }, HE::UIAlignOp::HCenter, &canvas);
        CHECK(rect(a).x + rect(a).w * 0.5f == doctest::Approx(400.0f));
        HE::uiAlignElements(t, { a }, HE::UIAlignOp::Bottom, &canvas);
        CHECK(rect(a).y + rect(a).h == doctest::Approx(600.0f));
        // Inside a panel: the panel is the frame.
        const int kid = placeTL(t, HE::UIWidgetType::Button, c, 5, 5, 20, 10);
        HE::uiAlignElements(t, { kid }, HE::UIAlignOp::Right, &canvas);
        CHECK(rect(kid).x + rect(kid).w == doctest::Approx(700.0f));
    }
    SUBCASE("a child of a layout box is not moved: its box places it")
    {
        const int box = t.add(HE::UIWidgetType::VerticalBox);
        { HE::UIElement* e = t.find(box); e->pivotX = e->pivotY = 0.0f;
          HE::uiSetAnchorPreset(*e, 0); e->posX = 0.0f; e->posY = 300.0f;
          e->sizeX = 200.0f; e->sizeY = 200.0f; }
        const int row = placeTL(t, HE::UIWidgetType::Button, box, 0, 0, 50, 20);
        const float before = t.find(row)->posX;
        CHECK(HE::uiAlignElements(t, { row, a }, HE::UIAlignOp::Right, &canvas) == 1);
        CHECK(t.find(row)->posX == doctest::Approx(before));
    }
    SUBCASE("through a pivot and a centred anchor, it is still the RECT that lines up")
    {
        HE::UIElement* e = t.find(b);
        e->pivotX = 0.5f; e->pivotY = 0.5f;
        HE::uiSetAnchorPreset(*e, 5);          // the parent's middle
        e->posX = 0.0f; e->posY = 0.0f;         // so b sits centred on the canvas
        REQUIRE(rect(b).x == doctest::Approx(375.0f));
        HE::uiAlignElements(t, { a, b }, HE::UIAlignOp::Left, &canvas);
        CHECK(rect(b).x == doctest::Approx(100.0f));
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// F3: the frame a borderless window does not have (docs/he-apps-plan.md)
// ─────────────────────────────────────────────────────────────────────────────

TEST_CASE("Window frame: the edge bands, and the corners that reach further")
{
    using HE::UIWindowHit;
    const float W = 800.0f, H = 600.0f, B = 6.0f;   // corner defaults to 2*B = 12

    // The middle is content, and that is the answer that has to be cheap and
    // right: it is what every pixel of an application is.
    CHECK(HE::uiWindowEdgeAt(W, H, 400.0f, 300.0f, B) == UIWindowHit::Normal);

    // Each edge, taken well away from the corners.
    CHECK(HE::uiWindowEdgeAt(W, H,   2.0f, 300.0f, B) == UIWindowHit::ResizeLeft);
    CHECK(HE::uiWindowEdgeAt(W, H, 798.0f, 300.0f, B) == UIWindowHit::ResizeRight);
    CHECK(HE::uiWindowEdgeAt(W, H, 400.0f,   1.0f, B) == UIWindowHit::ResizeTop);
    CHECK(HE::uiWindowEdgeAt(W, H, 400.0f, 599.0f, B) == UIWindowHit::ResizeBottom);

    // …and one pixel further in is already content.
    CHECK(HE::uiWindowEdgeAt(W, H,   7.0f, 300.0f, B) == UIWindowHit::Normal);
    CHECK(HE::uiWindowEdgeAt(W, H, 400.0f,   7.0f, B) == UIWindowHit::Normal);

    // The corners are the reason for the second radius: a point 10 in from the
    // left is not on the left edge at all, but 2 down from the top it is the
    // top-LEFT corner, because the corner reaches along both edges.
    CHECK(HE::uiWindowEdgeAt(W, H,  10.0f,   2.0f, B) == UIWindowHit::ResizeTopLeft);
    CHECK(HE::uiWindowEdgeAt(W, H,   2.0f,  10.0f, B) == UIWindowHit::ResizeTopLeft);
    CHECK(HE::uiWindowEdgeAt(W, H, 790.0f,   2.0f, B) == UIWindowHit::ResizeTopRight);
    CHECK(HE::uiWindowEdgeAt(W, H,   2.0f, 590.0f, B) == UIWindowHit::ResizeBottomLeft);
    CHECK(HE::uiWindowEdgeAt(W, H, 798.0f, 598.0f, B) == UIWindowHit::ResizeBottomRight);

    // Border 0 is what a window that may not be resized asks for, and it must
    // not leave a single grabbable pixel behind.
    CHECK(HE::uiWindowEdgeAt(W, H, 0.0f, 0.0f, 0.0f) == UIWindowHit::Normal);
    CHECK(HE::uiWindowEdgeAt(W, H, 799.0f, 599.0f, 0.0f) == UIWindowHit::Normal);

    // Outside is not an edge. A manual resize asks with a pointer that has left
    // the window every time it makes the window smaller.
    CHECK(HE::uiWindowEdgeAt(W, H, -40.0f, 300.0f, B) == UIWindowHit::Normal);
    CHECK(HE::uiWindowEdgeAt(W, H, 400.0f, 900.0f, B) == UIWindowHit::Normal);

    // A window narrower than two borders: each side keeps its own half, and no
    // point answers both.
    CHECK(HE::uiWindowEdgeAt(8.0f, 400.0f, 1.0f, 200.0f, B) == UIWindowHit::ResizeLeft);
    CHECK(HE::uiWindowEdgeAt(8.0f, 400.0f, 7.0f, 200.0f, B) == UIWindowHit::ResizeRight);

    // The cursors: the diagonals exist so a corner does not promise one axis.
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeLeft)        == HE::UICursor::ResizeWE);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeTop)         == HE::UICursor::ResizeNS);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeTopLeft)     == HE::UICursor::ResizeNWSE);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeBottomRight) == HE::UICursor::ResizeNWSE);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeTopRight)    == HE::UICursor::ResizeNESW);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::ResizeBottomLeft)  == HE::UICursor::ResizeNESW);
    CHECK(HE::uiWindowHitCursor(UIWindowHit::Drag)              == HE::UICursor::Default);
    CHECK(!HE::uiWindowHitIsResize(UIWindowHit::Drag));
    CHECK(!HE::uiWindowHitIsResize(UIWindowHit::Normal));
    CHECK(HE::uiWindowHitIsResize(UIWindowHit::ResizeBottomLeft));
}

TEST_CASE("Window frame: the minimum bites into the edge that is standing still")
{
    using HE::UIWindowHit;
    const HE::UIWindowRect start{ 100, 100, 800, 600 };

    {   // Right edge: only the width moves.
        HE::UIWindowResizer r;
        CHECK(!r.active());
        r.begin(UIWindowHit::ResizeRight, start, 900, 400);
        REQUIRE(r.active());
        const HE::UIWindowRect grown = r.update(1000, 400, 320, 200);
        CHECK(grown.x == 100); CHECK(grown.y == 100);
        CHECK(grown.w == 900); CHECK(grown.h == 600);
        // Pulled far past the minimum, the width stops and the origin does not
        // move: the left edge was never the one being dragged.
        const HE::UIWindowRect tiny = r.update(0, 400, 320, 200);
        CHECK(tiny.x == 100); CHECK(tiny.w == 320);
        r.end();
        CHECK(!r.active());
    }
    {   // Left edge: the window moves AND changes width, and the right edge —
        // the one nobody is touching — has to end up exactly where it started.
        HE::UIWindowResizer r;
        r.begin(UIWindowHit::ResizeLeft, start, 100, 400);
        const HE::UIWindowRect pulled = r.update(40, 400, 320, 200);
        CHECK(pulled.x == 40);
        CHECK(pulled.w == 860);
        CHECK(pulled.x + pulled.w == start.x + start.w);
        // …and the minimum pins the LEFT edge instead of walking the window.
        const HE::UIWindowRect clamped = r.update(2000, 400, 320, 200);
        CHECK(clamped.w == 320);
        CHECK(clamped.x == start.x + start.w - 320);
        CHECK(clamped.x + clamped.w == start.x + start.w);
    }
    {   // A corner is both at once, each axis with its own minimum.
        HE::UIWindowResizer r;
        r.begin(UIWindowHit::ResizeTopLeft, start, 100, 100);
        const HE::UIWindowRect c = r.update(200, 200, 320, 200);
        CHECK(c.x == 200); CHECK(c.y == 200);
        CHECK(c.w == 700); CHECK(c.h == 500);
        const HE::UIWindowRect cl = r.update(5000, 5000, 320, 200);
        CHECK(cl.w == 320); CHECK(cl.h == 200);
        CHECK(cl.x + cl.w == start.x + start.w);
        CHECK(cl.y + cl.h == start.y + start.h);
    }
    {   // Drag and Normal start nothing: moving a window is the window
        // manager's job even here, and update() then answers with the window
        // unchanged rather than with nonsense.
        HE::UIWindowResizer r;
        r.begin(UIWindowHit::Drag, start, 100, 100);
        CHECK(!r.active());
        r.begin(UIWindowHit::Normal, start, 100, 100);
        CHECK(!r.active());
    }
}

TEST_CASE("Window frame: what the title bar answers, and what keeps its click")
{
    using HE::UIWindowHit;
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A window: a 40-tall title bar across the top, with a button in its right
    // corner, and a plain panel filling the rest.
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int bar = t.add(HE::UIWidgetType::HorizontalBox);
    { HE::UIElement& e = *t.find(bar);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 800.0f; e.sizeY = 40.0f;
      e.windowDrag = true; }
    const int close = t.add(HE::UIWidgetType::Button);
    { HE::UIElement& e = *t.find(close);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 760.0f; e.posY = 4.0f; e.sizeX = 32.0f; e.sizeY = 32.0f; }
    const int body = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(body);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 0.0f; e.posY = 40.0f; e.sizeX = 800.0f; e.sizeY = 560.0f; }
    registerWidget(cm, t, nullptr, "mem://frame.hasset");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://frame.hasset");
    REQUIRE(id != 0);

    // The bar carries the window — even though a horizontal box is not
    // hit-testable, which is exactly why this is asked geometrically.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 20.0f, 6.0f) == UIWindowHit::Drag);
    // The button on it keeps its click. A close button that moved the window
    // instead of closing it is the whole failure this rule exists for.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 776.0f, 20.0f, 6.0f) == UIWindowHit::Normal);
    // Below the bar there is nothing to carry the window by.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 300.0f, 6.0f) == UIWindowHit::Normal);

    // The edges outrank the picture: the top two pixels of the bar are the top
    // edge, not the caption, because there is nowhere else to put that band.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 2.0f, 6.0f) == UIWindowHit::ResizeTop);
    // …and with resizing off, those same pixels are the caption again.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 2.0f, 0.0f) == UIWindowHit::Drag);
    // An edge wins even over the button, which is what makes the corner of a
    // window grabbable at all.
    CHECK(wm.windowHitAt(800.0f, 600.0f, 776.0f, 2.0f, 6.0f) == UIWindowHit::ResizeTop);

    // A press already in flight on a widget can never turn into a window move:
    // press the button, then let the pointer wander onto the caption.
    wm.processPointer(800.0f, 600.0f, 776.0f, 20.0f, true, true);
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 20.0f, 6.0f) == UIWindowHit::Drag);
    wm.processPointer(800.0f, 600.0f, 776.0f, 20.0f, false, true);

    // A hidden bar carries nothing. Same rule the hit test follows, and the
    // reason it is not enough to look the element up by id.
    const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(bar)->visible = false;
    CHECK(wm.windowHitAt(800.0f, 600.0f, 300.0f, 20.0f, 6.0f) == UIWindowHit::Normal);
}

TEST_CASE("Window drag: a base property that costs nothing when it is off")
{
    HE::UIWidgetTree t;
    const int p = t.add(HE::UIWidgetType::Panel);
    // Off by default, and not written: every widget authored before F3 stays
    // byte-identical on disk.
    CHECK(!t.find(p)->windowDrag);
    CHECK(HE::uiWidgetTreeToJson(t).find("windowDrag") == std::string::npos);

    t.find(p)->setPropAny("Window Drag", HE::UIPropValue::ofBool(true));
    CHECK(t.find(p)->windowDrag);
    CHECK(t.find(p)->getPropAny("Window Drag").b);
    CHECK(HE::uiWidgetTreeToJson(t).find("windowDrag") != std::string::npos);

    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(r.find(p)->windowDrag);
    // …and a clone carries it, which is what a component copy is.
    CHECK(r.find(p)->clone()->windowDrag);

    // It is offered on every type, through the shared base list.
    const auto& base = HE::uiBaseProperties();
    CHECK(std::any_of(base.begin(), base.end(),
                      [](const HE::UIPropDesc& d) { return d.name == "Window Drag"; }));
}

// ── DatePicker / ColorPicker (docs/he-apps-plan.md B9) ───────────────────────

TEST_CASE("The Gregorian calendar, and the century rule nobody remembers")
{
    CHECK(HE::uiIsLeapYear(2024));
    CHECK(HE::uiIsLeapYear(2000));
    CHECK_FALSE(HE::uiIsLeapYear(1900));   // the rule the divisible-by-four half gets wrong
    CHECK_FALSE(HE::uiIsLeapYear(2100));
    CHECK_FALSE(HE::uiIsLeapYear(2026));

    CHECK(HE::uiDaysInMonth(2026, 2) == 28);
    CHECK(HE::uiDaysInMonth(2024, 2) == 29);
    CHECK(HE::uiDaysInMonth(1900, 2) == 28);
    CHECK(HE::uiDaysInMonth(2026, 1) == 31);
    CHECK(HE::uiDaysInMonth(2026, 4) == 30);
    CHECK(HE::uiDaysInMonth(2026, 12) == 31);

    // Dates anybody can check: 0 = Sunday.
    CHECK(HE::uiDayOfWeek(2026, 9, 6) == 0);    // Sunday
    CHECK(HE::uiDayOfWeek(2026, 9, 7) == 1);    // Monday
    CHECK(HE::uiDayOfWeek(2000, 1, 1) == 6);    // Saturday
    CHECK(HE::uiDayOfWeek(1970, 1, 1) == 4);    // Thursday, the epoch
    CHECK(HE::uiDayOfWeek(2024, 2, 29) == 4);   // a leap day, Thursday
    // Every day of a fortnight walks forward by one and wraps.
    for (int d = 1; d <= 14; ++d)
        CHECK(HE::uiDayOfWeek(2026, 9, d) == (HE::uiDayOfWeek(2026, 9, 1) + d - 1) % 7);
}

TEST_CASE("DatePicker: the grid is a continuous calendar, and it clamps at READ")
{
    HE::UIDatePicker dp;
    dp.year = 2026; dp.month = 9; dp.day = 6; dp.mondayFirst = true;

    // 1 September 2026 is a Tuesday, so with Monday first it sits in column 1
    // and August's 31st fills the one before it.
    CHECK(dp.firstCell() == 1);
    int y = 0, m = 0, d = 0;
    dp.dateAtCell(0, y, m, d);
    CHECK(y == 2026); CHECK(m == 8); CHECK(d == 31);
    CHECK_FALSE(dp.cellInMonth(0));
    dp.dateAtCell(1, y, m, d);
    CHECK(m == 9); CHECK(d == 1);
    CHECK(dp.cellInMonth(1));
    // September has 30 days, so cell 1 + 30 = 31 is the 1st of October.
    dp.dateAtCell(31, y, m, d);
    CHECK(y == 2026); CHECK(m == 10); CHECK(d == 1);
    CHECK_FALSE(dp.cellInMonth(31));
    // Every cell of the grid is one day after the one before it.
    for (int i = 1; i < HE::UIDatePicker::kCells; ++i)
    {
        int ay = 0, am = 0, ad = 0, by = 0, bm = 0, bd = 0;
        dp.dateAtCell(i - 1, ay, am, ad);
        dp.dateAtCell(i, by, bm, bd);
        const int next = ad + 1 > HE::uiDaysInMonth(ay, am) ? 1 : ad + 1;
        CHECK(bd == next);
    }
    // Sunday first shifts the whole grid by one column.
    dp.mondayFirst = false;
    CHECK(dp.firstCell() == 2);

    // The picked day is the cell it is drawn in, and the caption says so.
    dp.mondayFirst = true;
    CHECK(dp.selectedCell() == 1 + 6 - 1);
    CHECK(dp.isoDate() == "2026-09-06");
    CHECK(dp.caption() == "September 2026");

    // A property may be written out of range — the editor and HorizonCode have
    // to round-trip what they wrote — and every READ clamps instead.
    dp.setProp("Month", HE::UIPropValue::ofInt(99));
    CHECK(dp.getProp("Month").i == 99);      // stored verbatim
    CHECK(dp.clampedMonth() == 12);
    dp.month = 2; dp.year = 2026; dp.day = 31;
    CHECK(dp.getProp("Day").i == 31);
    CHECK(dp.clampedDay() == 28);            // February does not have a 31st
    CHECK(dp.isoDate() == "2026-02-28");
}

TEST_CASE("DatePicker: paging keeps the day where a short month lets it")
{
    HE::UIDatePicker dp;
    dp.year = 2026; dp.month = 1; dp.day = 31;
    dp.addMonths(1);
    CHECK(dp.month == 2);
    CHECK(dp.day == 28);                     // the 31st of February is the 28th
    dp.addMonths(1);
    CHECK(dp.month == 3);
    CHECK(dp.day == 28);                     // …and it does NOT grow back
    dp.year = 2026; dp.month = 12; dp.day = 15;
    dp.addMonths(1);
    CHECK(dp.year == 2027); CHECK(dp.month == 1);
    dp.addMonths(-1);
    CHECK(dp.year == 2026); CHECK(dp.month == 12);
}

TEST_CASE("DatePicker: the grid is drawn and grabbed by ONE sum")
{
    const HE::UIWidgetRect r{ 100.0f, 50.0f, 280.0f, 240.0f };
    const auto L = HE::UIDatePicker::layoutIn(r);
    // Eight rows' worth: 1.25 caption + 0.75 weekdays + six day rows.
    CHECK(L.header.h == doctest::Approx(240.0f / 8.0f * 1.25f));
    CHECK(L.weekdays.y == doctest::Approx(L.header.y + L.header.h));
    CHECK(L.grid.y == doctest::Approx(L.weekdays.y + L.weekdays.h));
    CHECK(L.grid.y + L.grid.h == doctest::Approx(r.y + r.h));
    CHECK(L.cellW == doctest::Approx(280.0f / 7.0f));
    CHECK(L.cellH * 6.0f == doctest::Approx(L.grid.h));

    // Every cell answers where it is drawn, and only there.
    for (int i = 0; i < HE::UIDatePicker::kCells; ++i)
    {
        const float cx = L.grid.x + L.cellW * (i % 7 + 0.5f);
        const float cy = L.grid.y + L.cellH * (i / 7 + 0.5f);
        CHECK(HE::UIDatePicker::cellAt(r, cx, cy) == i);
    }
    CHECK(HE::UIDatePicker::cellAt(r, r.x + 4.0f, L.header.y + 2.0f) == -1);   // the caption
    CHECK(HE::UIDatePicker::cellAt(r, r.x - 5.0f, L.grid.y + 5.0f) == -1);     // outside

    // The arrows are the two ends of the caption and nothing in between.
    CHECK(HE::UIDatePicker::arrowAt(r, L.prevArrow.x + 2.0f, L.prevArrow.y + 2.0f) == -1);
    CHECK(HE::UIDatePicker::arrowAt(r, L.nextArrow.x + 2.0f, L.nextArrow.y + 2.0f) == 1);
    CHECK(HE::UIDatePicker::arrowAt(r, r.x + r.w * 0.5f, L.header.y + 2.0f) == 0);
    CHECK(HE::UIDatePicker::arrowAt(r, r.x + r.w * 0.5f, L.grid.y + 2.0f) == 0);
}

TEST_CASE("DatePicker: clicking a day picks it, an arrow pages, and the edge days do both")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 280.0f; t.canvasHeight = 240.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int dpId = t.add(HE::UIWidgetType::DatePicker);
    { HE::UIElement& e = *t.find(dpId);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 280.0f; e.sizeY = 240.0f; }
    { auto* d = dynamic_cast<HE::UIDatePicker*>(t.find(dpId));
      d->year = 2026; d->month = 9; d->day = 6; d->mondayFirst = true; }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto* live = dynamic_cast<HE::UIDatePicker*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(dpId));
    REQUIRE(live);

    const HE::UIWidgetRect r{ 0.0f, 0.0f, 280.0f, 240.0f };
    const auto L = HE::UIDatePicker::layoutIn(r);
    auto centreOf = [&](int cell, float& x, float& y)
    {
        x = L.grid.x + L.cellW * (cell % 7 + 0.5f);
        y = L.grid.y + L.cellH * (cell / 7 + 0.5f);
    };
    auto click = [&](float x, float y)
    {
        wm.processPointer(280.0f, 240.0f, x, y, true, true);
        wm.processPointer(280.0f, 240.0f, x, y, false, true);
    };

    // Cell 1 is the 1st of September; cell 15 is the 15th.
    float x = 0.0f, y = 0.0f;
    centreOf(15, x, y);
    click(x, y);
    CHECK(live->isoDate() == "2026-09-15");

    // Cell 0 is August's 31st, and clicking it PAGES to August as well as
    // picking it — which is the shortest way to the month before there is.
    centreOf(0, x, y);
    click(x, y);
    CHECK(live->isoDate() == "2026-08-31");
    CHECK(live->month == 8);

    // The right arrow pages forward WITHOUT changing the picked date, and the
    // release must not then land on whatever day is under the arrow.
    live->year = 2026; live->month = 9; live->day = 6;
    click(L.nextArrow.x + 2.0f, L.nextArrow.y + 2.0f);
    CHECK(live->month == 10);
    CHECK(live->day == 6);
    click(L.prevArrow.x + 2.0f, L.prevArrow.y + 2.0f);
    CHECK(live->month == 9);
    CHECK(live->day == 6);
}

TEST_CASE("HSV and RGB are each other's inverse, and grey keeps its hue")
{
    // Round trip through every corner of the cube plus a scatter of the inside.
    const glm::vec3 kProbes[] = {
        { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        { 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 1.0f }, { 1.0f, 0.0f, 1.0f },
        { 1.0f, 1.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, { 0.5f, 0.5f, 0.5f },
        { 0.30f, 0.60f, 0.90f }, { 0.87f, 0.42f, 0.11f }, { 0.02f, 0.55f, 0.31f } };
    for (const glm::vec3& c : kProbes)
    {
        float h = 0.0f, s = 0.0f, v = 0.0f;
        HE::uiRgbToHsv(c, h, s, v);
        const glm::vec3 back = HE::uiHsvToRgb(h, s, v);
        INFO("rgb ", c.r, " ", c.g, " ", c.b);
        CHECK(back.r == doctest::Approx(c.r).epsilon(0.0005));
        CHECK(back.g == doctest::Approx(c.g).epsilon(0.0005));
        CHECK(back.b == doctest::Approx(c.b).epsilon(0.0005));
    }
    // The six pure hues, where the strip's segment boundaries are.
    for (int i = 0; i <= 6; ++i)
    {
        const glm::vec3 rgb = HE::uiHsvToRgb(i * 60.0f, 1.0f, 1.0f);
        CHECK(std::max(rgb.r, std::max(rgb.g, rgb.b)) == doctest::Approx(1.0f));
        CHECK(std::min(rgb.r, std::min(rgb.g, rgb.b)) == doctest::Approx(0.0f));
    }
    // 360 is 0.
    const glm::vec3 a = HE::uiHsvToRgb(0.0f, 1.0f, 1.0f);
    const glm::vec3 b = HE::uiHsvToRgb(360.0f, 1.0f, 1.0f);
    CHECK(a.r == doctest::Approx(b.r));
    CHECK(a.g == doctest::Approx(b.g));

    // The grey trap: dragging the value to black must not lose the hue, or
    // coming back up would land on red.
    HE::UIColorPicker cp;
    cp.setHsv(210.0f, 0.8f, 0.9f);
    CHECK(cp.hueOf() == doctest::Approx(210.0f).epsilon(0.01));
    cp.setHsv(cp.hueOf(), 0.0f, 0.0f);           // black
    CHECK(cp.saturationOf() == doctest::Approx(0.0f));
    CHECK(cp.hueOf() == doctest::Approx(210.0f).epsilon(0.01));
    cp.setHsv(cp.hueOf(), 1.0f, 1.0f);
    CHECK(cp.hueOf() == doctest::Approx(210.0f).epsilon(0.01));
}

TEST_CASE("ColorPicker: the Color property round-trips verbatim and keeps the hue in step")
{
    HE::UIColorPicker cp;
    // What is written is what is read back, bit for bit — no trip through HSV.
    const glm::vec4 want{ 0.123f, 0.456f, 0.789f, 0.5f };
    cp.setProp("Color", HE::UIPropValue::ofColor(want));
    CHECK(cp.getProp("Color").col == want);
    // …and the hue followed it.
    float h = 0.0f, s = 0.0f, v = 0.0f;
    HE::uiRgbToHsv(glm::vec3(want), h, s, v);
    CHECK(cp.hueOf() == doctest::Approx(h));
    // Writing a GREY leaves the remembered hue alone, which is the whole point
    // of the field existing.
    const float was = cp.hueOf();
    cp.setProp("Color", HE::UIPropValue::ofColor(glm::vec4(0.4f, 0.4f, 0.4f, 1.0f)));
    CHECK(cp.getProp("Color").col == glm::vec4(0.4f, 0.4f, 0.4f, 1.0f));
    CHECK(cp.hueOf() == doctest::Approx(was));
    // Alpha is the colour's own and setHsv does not touch it.
    cp.color.a = 0.25f;
    cp.setHsv(90.0f, 1.0f, 1.0f);
    CHECK(cp.color.a == doctest::Approx(0.25f));
}

TEST_CASE("ColorPicker: the field, the strip and the alpha bar are one sum")
{
    const HE::UIWidgetRect r{ 20.0f, 10.0f, 240.0f, 180.0f };
    {
        const auto p = HE::UIColorPicker::partsIn(r, 18.0f, 8.0f, false);
        CHECK_FALSE(p.hasAlpha);
        CHECK(p.sv.w == doctest::Approx(240.0f - 26.0f));
        CHECK(p.hue.x == doctest::Approx(p.sv.x + p.sv.w + 8.0f));
        CHECK(p.hue.x + p.hue.w == doctest::Approx(r.x + r.w));
        CHECK(p.sv.h == doctest::Approx(r.h));
    }
    {
        const auto p = HE::UIColorPicker::partsIn(r, 18.0f, 8.0f, true);
        CHECK(p.hasAlpha);
        CHECK(p.alpha.x + p.alpha.w == doctest::Approx(r.x + r.w));
        CHECK(p.alpha.x == doctest::Approx(p.hue.x + p.hue.w + 8.0f));
        CHECK(p.sv.w == doctest::Approx(240.0f - 2.0f * 26.0f));
    }
    // Squeezed narrower than its own strips, the field is a pixel rather than a
    // negative width — a picker nobody can use, not one that draws backwards.
    const auto tiny = HE::UIColorPicker::partsIn({ 0.0f, 0.0f, 10.0f, 40.0f },
                                                 18.0f, 8.0f, true);
    CHECK(tiny.sv.w >= 1.0f);
}

TEST_CASE("ColorPicker: a drag on the field is saturation and value, on the strip the hue")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    t.canvasWidth = 240.0f; t.canvasHeight = 180.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int cpId = t.add(HE::UIWidgetType::ColorPicker);
    { HE::UIElement& e = *t.find(cpId);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 240.0f; e.sizeY = 180.0f; }
    { auto* c = dynamic_cast<HE::UIColorPicker*>(t.find(cpId));
      c->showAlpha = true; c->setHsv(0.0f, 1.0f, 1.0f); }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto* live = dynamic_cast<HE::UIColorPicker*>(
        const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(cpId));
    REQUIRE(live);

    const auto p = HE::UIColorPicker::partsIn({ 0.0f, 0.0f, 240.0f, 180.0f },
                                              live->barWidth, live->gap, true);

    // Halfway down the hue strip is 180°, cyan.
    wm.processPointer(240.0f, 180.0f, p.hue.x + p.hue.w * 0.5f,
                      p.hue.y + p.hue.h * 0.5f, true, true);
    CHECK(live->hueOf() == doctest::Approx(180.0f).epsilon(0.02));
    // Dragging OFF the strip and across the field keeps changing the hue: the
    // part was chosen at the press and a grab is only ended by letting go.
    wm.processPointer(240.0f, 180.0f, p.sv.x + 4.0f, p.hue.y + p.hue.h * 0.25f, true, true);
    CHECK(live->hueOf() == doctest::Approx(90.0f).epsilon(0.02));
    wm.processPointer(240.0f, 180.0f, p.sv.x + 4.0f, p.hue.y + p.hue.h * 0.25f, false, true);

    // The field's top-right corner is S = 1, V = 1 — the pure hue.
    wm.processPointer(240.0f, 180.0f, p.sv.x + p.sv.w - 1.0f, p.sv.y + 1.0f, true, true);
    CHECK(live->saturationOf() == doctest::Approx(1.0f).epsilon(0.02));
    CHECK(live->valueOf() == doctest::Approx(1.0f).epsilon(0.02));
    // …its bottom edge is black, and the hue survives that.
    wm.processPointer(240.0f, 180.0f, p.sv.x + p.sv.w - 1.0f,
                      p.sv.y + p.sv.h - 0.5f, true, true);
    CHECK(live->valueOf() == doctest::Approx(0.0f).epsilon(0.02));
    CHECK(live->hueOf() == doctest::Approx(90.0f).epsilon(0.02));
    // …and its left edge is grey, whatever the hue says.
    wm.processPointer(240.0f, 180.0f, p.sv.x, p.sv.y + 1.0f, true, true);
    CHECK(live->saturationOf() == doctest::Approx(0.0f).epsilon(0.02));
    wm.processPointer(240.0f, 180.0f, p.sv.x, p.sv.y + 1.0f, false, true);

    // The alpha strip runs opaque at the top to nothing at the bottom.
    wm.processPointer(240.0f, 180.0f, p.alpha.x + p.alpha.w * 0.5f,
                      p.alpha.y + p.alpha.h * 0.5f, true, true);
    CHECK(live->color.a == doctest::Approx(0.5f).epsilon(0.02));
    wm.processPointer(240.0f, 180.0f, p.alpha.x + p.alpha.w * 0.5f,
                      p.alpha.y + 1.0f, true, true);
    CHECK(live->color.a == doctest::Approx(1.0f).epsilon(0.02));
    wm.processPointer(240.0f, 180.0f, p.alpha.x + p.alpha.w * 0.5f,
                      p.alpha.y + 1.0f, false, true);
}

TEST_CASE("Both pickers draw a full-rect surface first, so the border finds it")
{
    // The rule WidgetManager::extract enforces: the style is stamped onto the
    // FIRST quad and only when it covers the whole rect. A picker whose first
    // quad were a part would silently lose its rounding and its border.
    const HE::UIWidgetRect px{ 10.0f, 20.0f, 240.0f, 200.0f };
    HE::UIElementRenderState st;
    for (HE::UIWidgetType ty : { HE::UIWidgetType::DatePicker, HE::UIWidgetType::ColorPicker })
    {
        auto e = HE::makeUIElement(ty);
        REQUIRE(e);
        INFO(e->typeName());
        CHECK(e->hasSurfaceStyle());
        std::vector<UIRenderObject> out;
        e->render(px, st, HE::UUID{}, 1.0f, out);
        REQUIRE(!out.empty());
        CHECK(out[0].type == 0);
        CHECK(out[0].position.x == doctest::Approx(px.x));
        CHECK(out[0].position.y == doctest::Approx(px.y));
        CHECK(out[0].size.x == doctest::Approx(px.w));
        CHECK(out[0].size.y == doctest::Approx(px.h));
    }
}

// ═══ "An Inhalt anpassen" for the leaf types (docs/he-apps-plan.md D4) ═══════
// Until here, fitting to content was a container's trick (Size To Content) and a
// label's (AutoSize). A checkbox whose caption was translated and a combo whose
// options came out of a project file were sized by hand, which is a number that
// is right until somebody changes the words. These pin the two measurements and
// the rule that decides who owns an axis.

TEST_CASE("CheckBox: AutoSize fits the row to control, gap and label")
{
    HE::UIWidgetTree t;
    const int a = t.add(HE::UIWidgetType::CheckBox);
    const int b = t.add(HE::UIWidgetType::CheckBox);
    auto* shortOne = dynamic_cast<HE::UICheckBox*>(t.find(a));
    auto* longOne  = dynamic_cast<HE::UICheckBox*>(t.find(b));
    REQUIRE(shortOne); REQUIRE(longOne);
    shortOne->label = "On";
    longOne->label  = "Show the grid while dragging";

    // Off is what every checkbox authored before this means: the size it was
    // given, whatever is written on it.
    HE::uiApplyAutoSize(t);
    CHECK(shortOne->sizeX == doctest::Approx(200.0f));
    CHECK(longOne->sizeX  == doctest::Approx(200.0f));

    shortOne->autoSize = true;
    longOne->autoSize  = true;
    HE::uiApplyAutoSize(t);
    // The longer caption gets the wider row, and both are wider than the tick
    // box alone — measured against each other, so no font decides the case.
    CHECK(longOne->sizeX > shortOne->sizeX);
    const HE::UICheckBox::BoxMetrics m =
        HE::UICheckBox::metricsFor(shortOne->fontSize, 0.0f, false);
    CHECK(shortOne->sizeX > m.ctrl + m.gap);
    // The row is at least as tall as the box drawn in it.
    CHECK(shortOne->sizeY >= doctest::Approx(m.box));
}

TEST_CASE("CheckBox, switch and radio button: the AutoSize row is control + gap + label + slack")
{
    REQUIRE(HE::sharedUIFont().ok);
    // The formula is written out here and not read from the code under test:
    // checkbox and radio share one implementation, and this is what pins it.
    auto expected = [](const HE::UICheckBox::BoxMetrics& m, const std::string& label,
                       float fontPx)
    {
        glm::vec2 lm(0.0f);
        if (!label.empty()) lm = HE::measureUIText(label, fontPx, 0.0f, HE::UITextLayout{});
        return glm::vec2(m.ctrl + (label.empty() ? 0.0f : m.gap + lm.x + fontPx * 0.25f),
                         std::max(m.box, lm.y + fontPx * 0.35f));
    };
    for (const char* label : { "", "Show the grid", "On" })
        for (float scale : { 1.0f, 1.5f })
        {
            CAPTURE(label); CAPTURE(scale);
            const float fs = 18.0f * scale;
            HE::UICheckBox box;
            box.label = label; box.fontSize = 18.0f; box.autoSize = true;
            box.applyAutoSize(0.0f, scale);
            const glm::vec2 wantBox = expected(HE::UICheckBox::metricsFor(fs, 0.0f, false), label, fs);
            CHECK(box.sizeX == doctest::Approx(wantBox.x));
            CHECK(box.sizeY == doctest::Approx(wantBox.y));

            HE::UICheckBox sw;
            sw.label = label; sw.fontSize = 18.0f; sw.autoSize = true; sw.switchStyle = true;
            sw.applyAutoSize(0.0f, scale);
            const glm::vec2 wantSw = expected(HE::UICheckBox::metricsFor(fs, 0.0f, true), label, fs);
            CHECK(sw.sizeX == doctest::Approx(wantSw.x));
            CHECK(sw.sizeY == doctest::Approx(wantSw.y));

            HE::UIRadioButton radio;
            radio.label = label; radio.fontSize = 18.0f; radio.autoSize = true;
            radio.applyAutoSize(0.0f, scale);
            CHECK(radio.sizeX == doctest::Approx(wantBox.x));
            CHECK(radio.sizeY == doctest::Approx(wantBox.y));
        }

    // An axis a stretching anchor owns is left alone.
    HE::UIRadioButton stretched;
    stretched.label = "Wide"; stretched.autoSize = true;
    HE::uiSetAnchorPreset(stretched, 11);          // bottom row, stretched width
    const float keepX = stretched.sizeX;
    stretched.applyAutoSize(0.0f, 1.0f);
    CHECK(stretched.sizeX == doctest::Approx(keepX));
}

TEST_CASE("CheckBox: a switch measures wider than a tick box for the same label")
{
    HE::UIWidgetTree t;
    const int a = t.add(HE::UIWidgetType::CheckBox);
    const int b = t.add(HE::UIWidgetType::CheckBox);
    auto* box = dynamic_cast<HE::UICheckBox*>(t.find(a));
    auto* sw  = dynamic_cast<HE::UICheckBox*>(t.find(b));
    REQUIRE(box); REQUIRE(sw);
    box->label = sw->label = "Wireframe";
    box->autoSize = sw->autoSize = true;
    sw->switchStyle = true;
    HE::uiApplyAutoSize(t);
    // The control is 1.8 boxes wide instead of one, and nothing else changed.
    const HE::UICheckBox::BoxMetrics m =
        HE::UICheckBox::metricsFor(box->fontSize, 0.0f, false);
    CHECK(sw->sizeX == doctest::Approx(box->sizeX + m.box * 0.8f));
}

TEST_CASE("CheckBox: a bigger reader font makes the row bigger, not the label smaller")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::CheckBox);
    auto* cb = dynamic_cast<HE::UICheckBox*>(t.find(id));
    REQUIRE(cb);
    cb->label = "Play sound on completion";
    cb->autoSize = true;
    HE::uiApplyAutoSize(t, nullptr, 1.0f);
    const float w100 = cb->sizeX, h100 = cb->sizeY;
    HE::uiApplyAutoSize(t, nullptr, 1.5f);
    // "Fit your content" is a question about the DRAWN size, which is why the
    // reader's text size reaches this far down at all (B10).
    CHECK(cb->sizeX > w100);
    CHECK(cb->sizeY > h100);
}

TEST_CASE("ComboBox: AutoSize measures every option, not the selected one")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::ComboBox);
    auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(id));
    REQUIRE(cb);
    cb->options = { "Low", "Medium", "Ultra, with every extra turned on" };
    cb->selectedIndex = 0;
    cb->autoSize = true;
    HE::uiApplyAutoSize(t);
    const float w = cb->sizeX;
    // A box that resized itself on every pick would move whatever sits next to
    // it — and the widest entry has to fit anyway, or the open list is wider
    // than the thing it drops out of.
    cb->selectedIndex = 2;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX == doctest::Approx(w));
    cb->selectedIndex = 1;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX == doctest::Approx(w));
    // …and it is wider than the same combo with only the short entries in it.
    cb->options = { "Low", "Medium" };
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX < w);
    // The arrow keeps its square: the width always leaves at least the height
    // free on the right, plus the rounded inset on the left.
    CHECK(cb->sizeX > cb->sizeY + HE::UIComboBox::contentInset(cb->cornerRadius.x, cb->sizeY));
}

TEST_CASE("ComboBox: no options is still a box somebody can click")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::ComboBox);
    auto* cb = dynamic_cast<HE::UIComboBox*>(t.find(id));
    REQUIRE(cb);
    cb->options.clear();
    cb->autoSize = true;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeY > 1.0f);
    CHECK(cb->sizeX > cb->sizeY);   // the arrow's square, and room beside it
}

TEST_CASE("A measured leaf is held between Min and Max Size, an authored one is not")
{
    HE::UIWidgetTree t;
    const int id = t.add(HE::UIWidgetType::CheckBox);
    auto* cb = dynamic_cast<HE::UICheckBox*>(t.find(id));
    REQUIRE(cb);
    cb->label = "A caption long enough to need more than sixty units of room";
    cb->autoSize = true;
    cb->maxSizeX = 60.0f;
    HE::uiApplyAutoSize(t);
    // The SIZE FIELD, not just the rect: a parent box adds these up when it
    // stacks its children, so a leaf that measured itself past its ceiling
    // would push its siblings by a width it does not have.
    CHECK(cb->sizeX == doctest::Approx(60.0f));

    cb->maxSizeX = 0.0f;
    cb->minSizeX = 900.0f;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX == doctest::Approx(900.0f));

    // A max under the min loses — "never smaller than that" is the promise a
    // layout can actually keep (same rule as the containers').
    cb->maxSizeX = 100.0f;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX == doctest::Approx(900.0f));

    // With AutoSize off nothing is measured, so nothing is clamped either: the
    // authored number survives a bound that would have bitten.
    cb->autoSize = false;
    cb->minSizeX = 0.0f;
    cb->maxSizeX = 10.0f;
    cb->sizeX = 200.0f;
    HE::uiApplyAutoSize(t);
    CHECK(cb->sizeX == doctest::Approx(200.0f));
}

TEST_CASE("autoSizedAxes: one answer for the clamp and for the designer")
{
    HE::UIWidgetTree t;
    const int textId = t.add(HE::UIWidgetType::Text);
    auto* tx = dynamic_cast<HE::UIText*>(t.find(textId));
    REQUIRE(tx);
    tx->autoSize = true;
    CHECK(tx->autoSizedAxes() == (HE::UIElement::kAxisX | HE::UIElement::kAxisY));
    // A wrapping label authors its width: that IS the column the words break
    // against, so only the height follows the text.
    tx->wordWrap = true;
    CHECK(tx->autoSizedAxes() == HE::UIElement::kAxisY);
    // No axis a stretching anchor owns is ever measured.
    tx->wordWrap = false;
    HE::uiSetAnchorPreset(*tx, 15);            // stretched both ways
    CHECK(tx->autoSizedAxes() == 0);
    tx->autoSize = false;
    HE::uiSetAnchorPreset(*tx, 0);
    CHECK(tx->autoSizedAxes() == 0);

    // The containers answer for the pass that actually writes them.
    const int wrapId = t.add(HE::UIWidgetType::WrapBox);
    auto* wb = dynamic_cast<HE::UIWrapBox*>(t.find(wrapId));
    REQUIRE(wb);
    CHECK(wb->autoSizedAxes() == 0);
    wb->sizeToContent = true;
    CHECK(wb->autoSizedAxes() == HE::UIElement::kAxisY);

    const int boxId = t.add(HE::UIWidgetType::VerticalBox);
    auto* vb = dynamic_cast<HE::UIBoxBase*>(t.find(boxId));
    REQUIRE(vb);
    vb->sizeToContent = true;
    CHECK(vb->autoSizedAxes() == (HE::UIElement::kAxisX | HE::UIElement::kAxisY));

    // And a type that has no content to measure says so.
    const int slider = t.add(HE::UIWidgetType::Slider);
    CHECK(t.find(slider)->autoSizedAxes() == 0);
}

TEST_CASE("Leaf AutoSize round-trips, and an older widget saves byte-identical")
{
    HE::UIWidgetTree t;
    const int c = t.add(HE::UIWidgetType::CheckBox);
    const int b = t.add(HE::UIWidgetType::ComboBox);
    auto* cb = dynamic_cast<HE::UICheckBox*>(t.find(c));
    auto* combo = dynamic_cast<HE::UIComboBox*>(t.find(b));
    REQUIRE(cb); REQUIRE(combo);

    // Off by default and never written, so a widget authored before this saves
    // exactly what it saved yesterday.
    CHECK_FALSE(cb->autoSize);
    CHECK_FALSE(combo->autoSize);
    CHECK(HE::uiWidgetTreeToJson(t).find("autoSize") == std::string::npos);

    cb->autoSize = true;
    combo->autoSize = true;
    HE::UIWidgetTree r;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), r));
    CHECK(dynamic_cast<const HE::UICheckBox*>(r.find(c))->autoSize);
    CHECK(dynamic_cast<const HE::UIComboBox*>(r.find(b))->autoSize);

    // …and through the property table, which is what a graph and the designer
    // both write it with.
    cb->setProp("AutoSize", HE::UIPropValue::ofBool(false));
    CHECK_FALSE(cb->autoSize);
    CHECK_FALSE(cb->getProp("AutoSize").b);
    combo->setProp("AutoSize", HE::UIPropValue::ofBool(false));
    CHECK_FALSE(combo->getProp("AutoSize").b);
}

// ── A5, mehrere Fenster (docs/he-apps-plan.md §13.3) ─────────────────────────

TEST_CASE("A5: a widget draws only in the window it hangs in")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.add(HE::UIWidgetType::Button);
    registerWidget(cm, t);

    WidgetManager wm;
    const int main = createShown(wm, cm, "mem://w.hasset");
    const int tool = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(main != 0);
    REQUIRE(tool != 0);
    // Everything starts in window 0, which is what a single-window application
    // is: the same numbers it always had, without anyone asking for a window.
    CHECK(wm.widgetWindow(main) == 0u);
    CHECK(wm.widgetWindow(tool) == 0u);

    std::vector<UIRenderObject> both;
    wm.extract(1920.0f, 1080.0f, both);
    const std::size_t twoWidgets = both.size();
    REQUIRE(twoWidgets > 0);

    wm.setWidgetWindow(tool, 7);
    CHECK(wm.widgetWindow(tool) == 7u);

    std::vector<UIRenderObject> w0;
    wm.extract(0u, 1920.0f, 1080.0f, w0);
    std::vector<UIRenderObject> w7;
    wm.extract(7u, 400.0f, 300.0f, w7);
    CHECK(!w0.empty());
    CHECK(!w7.empty());
    // Each window drew a part, and the two parts together are the whole — the
    // second window did not get a copy of the first one's page.
    CHECK(w0.size() + w7.size() == twoWidgets);
    // A window nobody put anything in draws nothing at all.
    std::vector<UIRenderObject> w9;
    wm.extract(9u, 400.0f, 300.0f, w9);
    CHECK(w9.empty());

    // Closing a window takes its widgets with it and leaves the other alone.
    CHECK(wm.destroyWidgetsOfWindow(7u) == 1);
    CHECK_FALSE(wm.isAlive(tool));
    CHECK(wm.isAlive(main));
}

TEST_CASE("A5: moving a widget to another window drops what the old one held")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int btn = t.add(HE::UIWidgetType::Button);
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.setFocus(id, btn));
    CHECK(wm.focusedWidget() == id);
    // A dialog holds the input while it is up…
    wm.showModal(id);
    CHECK(wm.hasLayer());

    // …and taking it to another window means it no longer holds THIS one. A
    // grab left behind is a window nobody can click again with nothing on
    // screen to blame for it.
    wm.setWidgetWindow(id, 3);
    CHECK_FALSE(wm.hasLayer());
    CHECK(wm.focusedWidget() == 0);
    CHECK(wm.widgetWindow(id) == 3u);
}

TEST_CASE("A5: a modal in another window does not dim this one")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.add(HE::UIWidgetType::Button);
    registerWidget(cm, t);

    WidgetManager wm;
    const int page   = createShown(wm, cm, "mem://w.hasset");
    const int dialog = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(page != 0);
    REQUIRE(dialog != 0);
    wm.setWidgetWindow(dialog, 5);
    wm.showModal(dialog);

    // The scrim is the manager's own full-viewport quad, emitted in front of
    // whatever the modal covers. Window 0 has no modal of its own, so its quad
    // count must be the same as before the dialog ever opened.
    std::vector<UIRenderObject> w0;
    wm.extract(0u, 1920.0f, 1080.0f, w0);
    std::vector<UIRenderObject> w5;
    wm.extract(5u, 800.0f, 600.0f, w5);
    // One extra quad in window 5 (the scrim), none in window 0.
    CHECK(w5.size() == w0.size() + 1);
}

TEST_CASE("A5: the pointer only reaches the window it is in")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree t;
    const int txt = t.add(HE::UIWidgetType::Text);
    t.find(txt)->setProp("Text", HE::UIPropValue::ofString(""));
    const int btn = t.add(HE::UIWidgetType::Button);
    t.find(btn)->setProp("Text", HE::UIPropValue::ofString(""));
    HE::uiSetAnchorPreset(*t.find(btn), 0);
    t.find(btn)->pivotX = 0; t.find(btn)->pivotY = 0;
    t.find(btn)->posX = 0; t.find(btn)->posY = 0;
    t.find(btn)->sizeX = 200; t.find(btn)->sizeY = 50;

    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OK";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = txt; set.s = "Text";
    set.propType = PinType::String;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(evId, 0, setId, 0));
    REQUIRE(g.connect(litId, 0, setId, 2));
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    wm.setWidgetWindow(id, 4);

    // The very same coordinates, reported for the MAIN window: nothing there.
    CHECK_FALSE(wm.processPointer(0u, 1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK_FALSE(wm.processPointer(0u, 1920.0f, 1080.0f, 100.0f, 25.0f, false, true));
    std::vector<UIRenderObject> out;
    wm.extract(4u, 1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 0);

    // …and reported for window 4, the button is under them.
    CHECK(wm.processPointer(4u, 1920.0f, 1080.0f, 100.0f, 25.0f, true,  true));
    CHECK(wm.processPointer(4u, 1920.0f, 1080.0f, 100.0f, 25.0f, false, true));
    CHECK(wm.pointerWindow() == 4u);
    out.clear();
    wm.extract(4u, 1920.0f, 1080.0f, out);
    CHECK(countGlyphs(out) == 2); // "OK"
}

TEST_CASE("A5: a dialog seals its own window and no other")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    const int btn = t.add(HE::UIWidgetType::Button);
    HE::uiSetAnchorPreset(*t.find(btn), 0);
    t.find(btn)->pivotX = 0; t.find(btn)->pivotY = 0;
    t.find(btn)->posX = 0; t.find(btn)->posY = 0;
    t.find(btn)->sizeX = 200; t.find(btn)->sizeY = 50;
    registerWidget(cm, t);

    WidgetManager wm;
    const int page   = createShown(wm, cm, "mem://w.hasset");
    const int dialog = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(page != 0);
    REQUIRE(dialog != 0);
    wm.setWidgetWindow(dialog, 6);
    wm.showModal(dialog);
    CHECK(wm.hasModal());
    CHECK(wm.hasModalIn(6u));
    CHECK_FALSE(wm.hasModalIn(0u));

    // Window 0 has no layer of its own, so its page is still live — the modal
    // next door is window-modal, not application-modal.
    CHECK(wm.processPointer(0u, 1920.0f, 1080.0f, 100.0f, 25.0f, true, true));
    // …and the scrim next door does not swallow window 0's clicks either. The
    // dim is per window (extract emits it only in the modal's own), so claiming
    // the pointer is on it would make the game behind window 0 unclickable.
    CHECK(wm.pointerOverUI());
    CHECK_FALSE(wm.processPointer(0u, 1920.0f, 1080.0f, 1900.0f, 1000.0f, false, true));
    CHECK_FALSE(wm.pointerOverUI());

    // Escape belongs to the window it was pressed in. The keyboard is in
    // window 6 (showModal focused the dialog), so it closes THAT layer.
    CHECK(wm.closeTopLayer());
    CHECK_FALSE(wm.hasModal());
}

TEST_CASE("A5: each window carries its own display scale")
{
    WidgetManager wm;
    CHECK(wm.displayScale() == doctest::Approx(1.0f));
    wm.setDisplayScale(2.0f);
    wm.setDisplayScale(8u, 1.5f);
    CHECK(wm.displayScale() == doctest::Approx(2.0f));
    CHECK(wm.displayScale(0u) == doctest::Approx(2.0f));
    CHECK(wm.displayScale(8u) == doctest::Approx(1.5f));
    // A window nobody ever told anything reads 1 — one monitor costs nothing.
    CHECK(wm.displayScale(9u) == doctest::Approx(1.0f));
    // 0 and below are not a smaller screen, they are no screen at all.
    wm.setDisplayScale(8u, 0.0f);
    CHECK(wm.displayScale(8u) == doctest::Approx(1.0f));
}

// ── moveElement: a place in the hierarchy, not just a parent ─────────────────
// docs/ui-designer-hierarchy-reorder-plan.md §3.5. Sibling order in a widget
// tree IS the vector order filtered by parentId, so a Spacer dropped between
// two children of a Vertical Box and a page dropped in front of another Tab
// Box page are one operation. Everything here is HE_Core: no ImGui, no editor.

namespace
{
    // A child of `parent`, named so a failing CHECK says which one it was.
    int namedChild(HE::UIWidgetTree& t, int parent, const char* name,
                   HE::UIWidgetType type = HE::UIWidgetType::Panel)
    {
        const int c = t.add(type);
        HE::UIElement& e = *t.find(c);
        e.parentId = parent;
        e.name = name;
        return c;
    }

    // childrenOf as one string, which is what the expectations below read like
    // — and what keeps a braced list of names out of a doctest macro.
    std::string childOrder(const HE::UIWidgetTree& t, int parent)
    {
        std::string out;
        for (int c : t.childrenOf(parent))
        {
            if (!out.empty()) out += '|';
            out += t.find(c)->name;
        }
        return out;
    }
}

TEST_CASE("moveElement: reorders within one parent, forwards and backwards")
{
    HE::UIWidgetTree t;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    const int a = namedChild(t, box, "A");
    const int b = namedChild(t, box, "B");
    const int c = namedChild(t, box, "C");
    CHECK(childOrder(t, box) == "A|B|C");

    // Backwards: C in front of A.
    CHECK(t.moveElement(c, box, a));
    CHECK(childOrder(t, box) == "C|A|B");

    // Forwards: C in front of B. The interesting one — the moved element sits
    // BEFORE its target in the vector, so an index-based version would land it
    // one place short.
    CHECK(t.moveElement(c, box, b));
    CHECK(childOrder(t, box) == "A|C|B");

    // 0 is the end.
    CHECK(t.moveElement(a, box, 0));
    CHECK(childOrder(t, box) == "C|B|A");
}

TEST_CASE("moveElement: into another parent, in front of a chosen sibling")
{
    HE::UIWidgetTree t;
    const int left  = t.add(HE::UIWidgetType::VerticalBox);
    const int right = t.add(HE::UIWidgetType::VerticalBox);
    t.find(left)->name = "Left"; t.find(right)->name = "Right";
    const int a = namedChild(t, left, "A");
    namedChild(t, left, "B");
    const int x = namedChild(t, right, "X");
    namedChild(t, right, "Y");

    CHECK(t.moveElement(a, right, x));
    CHECK(childOrder(t, left)  == "B");
    CHECK(childOrder(t, right) == "A|X|Y");
    CHECK(t.find(a)->parentId == right);
}

TEST_CASE("moveElement: a sibling that is not one means the end, not a refusal")
{
    HE::UIWidgetTree t;
    const int box   = t.add(HE::UIWidgetType::VerticalBox);
    const int other = t.add(HE::UIWidgetType::VerticalBox);
    const int a = namedChild(t, box, "A");
    namedChild(t, box, "B");
    const int stranger = namedChild(t, other, "Stranger");

    // Pointing at a child of somebody else — the marker was aimed at a place
    // that is not in this list — appends rather than failing.
    CHECK(t.moveElement(a, box, stranger));
    CHECK(childOrder(t, box) == "B|A");
    // …and so does an id that is nothing at all.
    CHECK(t.moveElement(a, box, 99999));
    CHECK(childOrder(t, box) == "B|A");
}

TEST_CASE("moveElement: into an empty container, and back out to the root")
{
    HE::UIWidgetTree t;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    t.find(box)->name = "Box";
    const int loose = t.add(HE::UIWidgetType::Button);
    t.find(loose)->name = "Loose";
    CHECK(childOrder(t, 0) == "Box|Loose");

    CHECK(t.moveElement(loose, box, 0));
    CHECK(childOrder(t, box) == "Loose");
    CHECK(childOrder(t, 0)   == "Box");

    // Back to the canvas, in front of the box it came out of.
    CHECK(t.moveElement(loose, 0, box));
    CHECK(childOrder(t, 0) == "Loose|Box");
    CHECK(t.find(loose)->parentId == 0);
}

TEST_CASE("moveElement: refuses a cycle and leaves the tree alone")
{
    HE::UIWidgetTree t;
    const int outer = t.add(HE::UIWidgetType::VerticalBox);
    t.find(outer)->name = "Outer";
    const int inner = namedChild(t, outer, "Inner", HE::UIWidgetType::VerticalBox);
    const int leaf  = namedChild(t, inner, "Leaf");

    CHECK_FALSE(t.moveElement(outer, inner, 0));   // into its own child
    CHECK_FALSE(t.moveElement(outer, leaf, 0));    // …or its own grandchild
    CHECK_FALSE(t.moveElement(outer, outer, 0));   // …or itself
    CHECK_FALSE(t.canMoveElement(outer, inner));
    CHECK_FALSE(t.moveElement(4242, 0, 0));        // an id that is nothing
    CHECK(t.find(outer)->parentId == 0);
    CHECK(childOrder(t, outer) == "Inner");
    CHECK(childOrder(t, inner) == "Leaf");
}

TEST_CASE("moveElement: a parent that takes no children is no target")
{
    HE::UIWidgetTree t;
    const int list = t.add(HE::UIWidgetType::ListView);
    const int text = t.add(HE::UIWidgetType::Text);
    t.find(text)->name = "Text";
    // A List View builds its rows from its own template; an element dropped in
    // would be one the next frame throws away.
    CHECK_FALSE(t.canMoveElement(text, list));
    CHECK_FALSE(t.moveElement(text, list, 0));
    CHECK(t.find(text)->parentId == 0);
}

TEST_CASE("moveElement: the whole subtree comes along")
{
    HE::UIWidgetTree t;
    const int from = t.add(HE::UIWidgetType::VerticalBox);
    const int to   = t.add(HE::UIWidgetType::HorizontalBox);
    const int row  = namedChild(t, from, "Row", HE::UIWidgetType::HorizontalBox);
    namedChild(t, row, "Label", HE::UIWidgetType::Text);
    namedChild(t, row, "Field", HE::UIWidgetType::TextInput);
    namedChild(t, to, "Sibling");

    CHECK(t.moveElement(row, to, t.childrenOf(to).front()));
    CHECK(childOrder(t, to)  == "Row|Sibling");
    CHECK(childOrder(t, row) == "Label|Field");
    CHECK(childOrder(t, from).empty());
}

TEST_CASE("moveElement: a Tab Box still shows the page it was showing")
{
    HE::UIWidgetTree t;
    const int tabs = t.add(HE::UIWidgetType::TabBox);
    const int p1 = namedChild(t, tabs, "One");
    const int p2 = namedChild(t, tabs, "Two");
    const int p3 = namedChild(t, tabs, "Three");
    auto& tb = static_cast<HE::UITabBox&>(*t.find(tabs));
    tb.activeTab = 2;                                  // "Three" is up

    // Dragging the LAST page to the front renumbers everything behind it.
    CHECK(t.moveElement(p3, tabs, p1));
    CHECK(childOrder(t, tabs) == "Three|One|Two");
    CHECK(tb.activeTab == 0);
    CHECK_FALSE(t.find(tabs)->hidesChild(t, *t.find(p3)));
    CHECK(t.find(tabs)->hidesChild(t, *t.find(p1)));

    // The page that is up leaving the box clamps rather than jumping to 0.
    tb.activeTab = 2;                                  // "Two", the last one
    CHECK(t.moveElement(p2, 0, 0));
    CHECK(tb.activeTab == 1);                          // two pages left: 0 and 1
}

TEST_CASE("moveElement: an Accordion keeps the same sections open")
{
    HE::UIWidgetTree t;
    const int acc = t.add(HE::UIWidgetType::Accordion);
    const int s1 = namedChild(t, acc, "One");
    const int s2 = namedChild(t, acc, "Two");
    const int s3 = namedChild(t, acc, "Three");
    auto& ac = static_cast<HE::UIAccordion&>(*t.find(acc));
    ac.allowMultiple = true;
    ac.expanded = 0b101;                               // "One" and "Three" open

    CHECK(t.moveElement(s3, acc, s1));                 // Three, One, Two
    CHECK(childOrder(t, acc) == "Three|One|Two");
    CHECK(ac.expanded == 0b011);                       // …still Three and One
    CHECK_FALSE(t.find(acc)->hidesChild(t, *t.find(s1)));
    CHECK_FALSE(t.find(acc)->hidesChild(t, *t.find(s3)));
    CHECK(t.find(acc)->hidesChild(t, *t.find(s2)));

    // A section dragged in from outside arrives closed: a body that unfolds
    // itself on a drop is a stack that jumps.
    const int outside = t.add(HE::UIWidgetType::Panel);
    t.find(outside)->name = "Newcomer";
    CHECK(t.moveElement(outside, acc, s3));
    CHECK(t.find(acc)->hidesChild(t, *t.find(outside)));
    CHECK_FALSE(t.find(acc)->hidesChild(t, *t.find(s3)));
    CHECK_FALSE(t.find(acc)->hidesChild(t, *t.find(s1)));
}

TEST_CASE("moveElement: swapping a Splitter's children swaps its panes")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 1000.0f; t.canvasHeight = 1000.0f;
    const int sp = t.add(HE::UIWidgetType::Splitter);
    HE::UIElement& s = *t.find(sp);
    HE::uiSetAnchorPreset(s, 0);
    s.pivotX = s.pivotY = 0.0f;
    s.posX = 0.0f; s.posY = 0.0f; s.sizeX = 400.0f; s.sizeY = 300.0f;
    const int first  = namedChild(t, sp, "First");
    const int second = namedChild(t, sp, "Second");

    CHECK(HE::uiElementRect(t, *t.find(first)).x <
          HE::uiElementRect(t, *t.find(second)).x);
    CHECK(t.moveElement(second, sp, first));
    // Pane order IS child order here, so the swap is the whole point — nothing
    // to preserve, unlike the Tab Box above.
    CHECK(HE::uiElementRect(t, *t.find(second)).x <
          HE::uiElementRect(t, *t.find(first)).x);
}

TEST_CASE("moveElement: the new order survives the JSON round trip")
{
    // Which is what makes undo work: the designer's history is whole-tree
    // snapshots, so an order that does not come back out of the file is an
    // order that Ctrl+Z destroys.
    HE::UIWidgetTree t;
    const int box = t.add(HE::UIWidgetType::VerticalBox);
    t.find(box)->name = "Box";
    namedChild(t, box, "A");
    namedChild(t, box, "B");
    const int c = namedChild(t, box, "C");
    REQUIRE(t.moveElement(c, box, t.childrenOf(box).front()));

    HE::UIWidgetTree round;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), round));
    const int rbox = round.childrenOf(0).front();
    CHECK(childOrder(round, rbox) == "C|A|B");
}

TEST_CASE("moveElement: the order really moves the pixels")
{
    HE::UIWidgetTree t;
    const int box = boxWithChildren(t, HE::UIWidgetType::VerticalBox, 3, 50.0f,
                                    /*padding=*/10.0f, /*spacing=*/5.0f);
    const std::vector<int> kids = t.childrenOf(box);
    REQUIRE(kids.size() == 3);
    const int last = kids[2];
    CHECK(HE::uiElementRect(t, *t.find(last)).y == doctest::Approx(120.0f));

    // Dropped in front of the first, it takes the first slot and pushes the
    // other two down — the whole reason a place in the hierarchy is worth a
    // gesture.
    REQUIRE(t.moveElement(last, box, kids[0]));
    CHECK(HE::uiElementRect(t, *t.find(last)).y    == doctest::Approx(10.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[0])).y == doctest::Approx(65.0f));
    CHECK(HE::uiElementRect(t, *t.find(kids[1])).y == doctest::Approx(120.0f));
}

// ═══ The three types the gap audit still listed as missing ══════════════════
// RadioButton, TreeView and NamedSlot. (Tooltip, Rich Text and Multiline were
// on that list too and are properties — base "Tooltip", UIText "Rich Text",
// UITextInput "Multiline" — not types; they have their own tests above.)

TEST_CASE("RadioButton: pressing one turns the rest of its group off, and never itself")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    // Three siblings with no group name, and a fourth in a named group that
    // must not be touched by them.
    int ids[4] = { 0, 0, 0, 0 };
    for (int i = 0; i < 4; ++i)
    {
        ids[i] = t.add(HE::UIWidgetType::RadioButton);
        HE::UIElement& e = *t.find(ids[i]);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 40.0f * i; e.sizeX = 200.0f; e.sizeY = 28.0f;
        e.setProp("Label", HE::UIPropValue::ofString(""));
    }
    t.find(ids[0])->setProp("Checked", HE::UIPropValue::ofBool(true));
    t.find(ids[3])->setProp("Group", HE::UIPropValue::ofString("other"));
    t.find(ids[3])->setProp("Checked", HE::UIPropValue::ofBool(true));

    // A graph that counts OnCheckChanged(false) on the first button, so the
    // "others hear it" half of the contract is observed and not assumed.
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(label)->hitTestable = false;
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnCheckChanged"; ev.elem = ids[0];
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "OFF";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto checkedOf = [&](int e) { return wm.tree(id)->find(e)->getProp("Checked").b; };

    // Press the second: first goes off (and says so), second on, the named
    // group untouched.
    clickAt(wm, 10.0f, 54.0f);
    CHECK_FALSE(checkedOf(ids[0]));
    CHECK(checkedOf(ids[1]));
    CHECK_FALSE(checkedOf(ids[2]));
    CHECK(checkedOf(ids[3]));
    CHECK(wm.tree(id)->find(label)->getProp("Text").s == "OFF");

    // Press the second again: it stays on. A group with no answer is not a
    // state radio buttons have.
    clickAt(wm, 10.0f, 54.0f);
    CHECK(checkedOf(ids[1]));
    CHECK_FALSE(checkedOf(ids[0]));
}

TEST_CASE("RadioButton: a script writing Checked keeps the group exclusive, silently")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    int ids[2] = { 0, 0 };
    for (int i = 0; i < 2; ++i)
    {
        ids[i] = t.add(HE::UIWidgetType::RadioButton);
        t.find(ids[i])->setProp("Label", HE::UIPropValue::ofString(""));
    }
    t.find(ids[0])->setProp("Checked", HE::UIPropValue::ofBool(true));
    // "Pick": Set Property Checked = true on the second button. And a label
    // that OnCheckChanged on the first would write into — it must stay empty,
    // because a property write fires no event, on this element or its group.
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    HorizonCode::Graph g;
    HorizonCode::Node fn; fn.type = NodeType::FunctionEntry; fn.s = "Pick"; fn.access = 0;
    const int fnId = g.addNode(fn);
    HorizonCode::Node on; on.type = NodeType::ConstBool; on.f[0] = 1.0f;
    const int onId = g.addNode(on);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = ids[1];
    set.s = "Checked"; set.propType = PinType::Bool;
    const int setId = g.addNode(set);
    REQUIRE(g.connect(fnId, 0, setId, 0));
    REQUIRE(g.connect(onId, 0, setId, 2));
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnCheckChanged"; ev.elem = ids[0];
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "HEARD";
    const int litId = g.addNode(lit);
    HorizonCode::Node say; say.type = NodeType::SetProperty; say.elem = label;
    say.s = "Text"; say.propType = PinType::String;
    const int sayId = g.addNode(say);
    g.connect(evId, 0, sayId, 0);
    g.connect(litId, 0, sayId, 2);
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    REQUIRE(wm.callFunction(id, "Pick"));
    CHECK(wm.tree(id)->find(ids[1])->getProp("Checked").b);
    CHECK_FALSE(wm.tree(id)->find(ids[0])->getProp("Checked").b);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s.empty());
}

TEST_CASE("RadioButton: sharesGroupWith — names reach across parents, no name means siblings")
{
    HE::UIRadioButton a, b, c;
    a.parentId = 1; b.parentId = 1; c.parentId = 2;
    CHECK(a.sharesGroupWith(b));
    CHECK_FALSE(a.sharesGroupWith(c));
    c.group = "size"; a.group = "size";
    CHECK(a.sharesGroupWith(c));
    // A named one and an unnamed sibling are not one group: the name was given
    // to reach across parents, not to be ignored inside one.
    CHECK_FALSE(a.sharesGroupWith(b));
    CHECK_FALSE(a.sharesGroupWith(a));
}

TEST_CASE("RadioButton: JSON round-trip, and Group is only written once set")
{
    HE::UIWidgetTree t;
    const int r = t.add(HE::UIWidgetType::RadioButton);
    const std::string plain = HE::uiWidgetTreeToJson(t);
    CHECK(plain.find("\"group\"") == std::string::npos);
    t.find(r)->setProp("Group", HE::UIPropValue::ofString("size"));
    t.find(r)->setProp("Checked", HE::UIPropValue::ofBool(true));
    t.find(r)->setProp("Label", HE::UIPropValue::ofString("Large"));
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    const HE::UIElement* e = back.find(r);
    REQUIRE(e);
    CHECK(e->type() == HE::UIWidgetType::RadioButton);
    CHECK(e->getProp("Group").s == "size");
    CHECK(e->getProp("Checked").b);
    CHECK(e->getProp("Label").s == "Large");
}

TEST_CASE("TreeView: Items parse by indentation, folds hide descendants, indices stay put")
{
    HE::UITreeView tv;
    tv.items = "Assets\n\tTextures\n\t\twood.png\n\tMeshes\n\nSettings\n    Deep\n";
    const auto& ns = tv.nodes();
    REQUIRE(ns.size() == 6);   // the blank line is nothing
    CHECK(ns[0].label == "Assets");   CHECK(ns[0].depth == 0); CHECK(ns[0].hasChildren);
    CHECK(ns[1].label == "Textures"); CHECK(ns[1].depth == 1); CHECK(ns[1].parent == 0);
    CHECK(ns[2].label == "wood.png"); CHECK(ns[2].depth == 2); CHECK(ns[2].parent == 1);
    CHECK(ns[3].label == "Meshes");   CHECK(ns[3].depth == 1); CHECK(ns[3].parent == 0);
    CHECK_FALSE(ns[3].hasChildren);
    CHECK(ns[4].label == "Settings"); CHECK(ns[4].depth == 0);
    // Four spaces after a root is "two levels", which has no parent at depth
    // 1 — clamped to one deeper than the line above, like YAML would.
    CHECK(ns[5].label == "Deep");     CHECK(ns[5].depth == 1); CHECK(ns[5].parent == 4);

    CHECK(tv.visibleRows() == std::vector<int>{ 0, 1, 2, 3, 4, 5 });
    CHECK(tv.setCollapsed(1, true));
    CHECK(tv.collapsed == "1");
    CHECK(tv.visibleRows() == std::vector<int>{ 0, 1, 3, 4, 5 });
    // Folding a leaf is a no-op, and folding twice is one fold.
    CHECK_FALSE(tv.setCollapsed(3, true));
    CHECK_FALSE(tv.setCollapsed(1, true));
    CHECK(tv.setCollapsed(0, true));
    CHECK(tv.collapsed == "0,1");
    CHECK(tv.visibleRows() == std::vector<int>{ 0, 4, 5 });
    // Unfolding the root shows Textures again but keeps it folded.
    CHECK(tv.setCollapsed(0, false));
    CHECK(tv.visibleRows() == std::vector<int>{ 0, 1, 3, 4, 5 });
    CHECK(tv.isCollapsed(1));

    // Rows are found from the top, in the visible order; the arrow column is
    // the indent at the row's own depth.
    tv.padding = 4.0f; tv.rowHeight = 20.0f; tv.indent = 18.0f;
    CHECK(tv.rowAt(2.0f) == -1);
    CHECK(tv.rowAt(5.0f) == 0);
    CHECK(tv.rowAt(45.0f) == 2);          // the third visible row: Meshes
    CHECK(tv.rowAt(4.0f + 5 * 20.0f + 1.0f) == -1);
    CHECK(tv.onArrow(4.0f + 18.0f + 3.0f, 1));
    CHECK_FALSE(tv.onArrow(4.0f + 3.0f, 1));

    // Rewriting the text re-parses; the same text does not.
    const std::vector<HE::UITreeView::Node>* before = &tv.nodes();
    tv.items = tv.items;
    CHECK(&tv.nodes() == before);
    tv.items = "One";
    CHECK(tv.nodeCount() == 1);
}

TEST_CASE("TreeView: a press picks a node, a press on the arrow folds, the keys walk")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int tree = t.add(HE::UIWidgetType::TreeView);
    {
        HE::UIElement& e = *t.find(tree);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 300.0f; e.sizeY = 300.0f;
        e.setProp("Items", HE::UIPropValue::ofString("A\n\tA1\n\tA2\nB"));
        e.setProp("Padding", HE::UIPropValue::ofFloat(0.0f));
        e.setProp("Row Height", HE::UIPropValue::ofFloat(20.0f));
        e.setProp("Indent", HE::UIPropValue::ofFloat(20.0f));
    }
    // OnNodeToggled writes into a label, so the fold event is observed.
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(label)->hitTestable = false;
    t.find(label)->posX = 350.0f; t.find(label)->posY = 350.0f;
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnNodeToggled"; ev.elem = tree;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "TOGGLED";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto live = [&]() { return dynamic_cast<const HE::UITreeView*>(wm.tree(id)->find(tree)); };
    REQUIRE(live());

    // Row 1 (A1) is at y 20..40; the label part is right of the arrow column.
    clickAt(wm, 100.0f, 30.0f);
    CHECK(live()->selected == 1);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s.empty());

    // The arrow of A (depth 0) sits in x 0..20 of row 0.
    clickAt(wm, 10.0f, 10.0f);
    CHECK(live()->isCollapsed(0));
    CHECK(wm.tree(id)->find(label)->getProp("Text").s == "TOGGLED");
    // Its picked child vanished with it, so the selection climbed onto A.
    CHECK(live()->selected == 0);
    CHECK(live()->visibleRows() == std::vector<int>{ 0, 3 });

    // Keys: Right unfolds, Right again steps into the first child, Down steps,
    // Left on a leaf climbs to the parent, Left on the open branch folds it.
    using Nav = WidgetManager::NavDir;
    CHECK(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK_FALSE(live()->isCollapsed(0));
    CHECK(wm.navigate(Nav::Right, 400.0f, 400.0f));
    CHECK(live()->selected == 1);
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(live()->selected == 2);
    CHECK(wm.navigate(Nav::Left, 400.0f, 400.0f));
    CHECK(live()->selected == 0);
    CHECK(wm.navigate(Nav::Left, 400.0f, 400.0f));
    CHECK(live()->isCollapsed(0));
    CHECK(wm.navigate(Nav::Down, 400.0f, 400.0f));
    CHECK(live()->selected == 3);
    // Down on the last row falls off the end — the tree is not a trap.
    CHECK_FALSE(wm.navigate(Nav::Down, 400.0f, 400.0f));

    // Enter opens the picked node: OnRowActivated with the node index.
    CHECK(wm.activateFocused());

    // What a person picked and folded survives a preview reload.
    const WidgetManager::StateSnapshot snap = wm.captureState();
    bool sawSelected = false, sawCollapsed = false;
    for (const auto& row : snap.elements)
        for (const auto& [name, v] : row.props)
        {
            if (name == "Selected")  { sawSelected  = v.i == 3;   }
            if (name == "Collapsed") { sawCollapsed = v.s == "0"; }
        }
    CHECK(sawSelected);
    CHECK(sawCollapsed);
}

TEST_CASE("TreeView: JSON round-trip carries the items and the look, never the state")
{
    HE::UIWidgetTree t;
    const int tv = t.add(HE::UIWidgetType::TreeView);
    t.find(tv)->setProp("Items", HE::UIPropValue::ofString("A\n\tB"));
    t.find(tv)->setProp("Indent", HE::UIPropValue::ofFloat(30.0f));
    t.find(tv)->setProp("Selected", HE::UIPropValue::ofInt(1));
    t.find(tv)->setProp("Collapsed", HE::UIPropValue::ofString("0"));
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    const HE::UIElement* e = back.find(tv);
    REQUIRE(e);
    CHECK(e->type() == HE::UIWidgetType::TreeView);
    CHECK(e->getProp("Items").s == "A\n\tB");
    CHECK(e->getProp("Indent").f == doctest::Approx(30.0f));
    CHECK(e->getProp("Selected").i == -1);
    CHECK(e->getProp("Collapsed").s.empty());
    // The tree draws its rows itself: a row of quads and glyphs per node.
    std::vector<UIRenderObject> out;
    HE::UIElementRenderState st;
    e->render({ 0.0f, 0.0f, 260.0f, 320.0f }, st, HE::UUID{}, 1.0f, out);
    CHECK(countGlyphs(out) == 2);   // "A" and "B"
    CHECK(countQuads(out) > 1);     // the surface plus the arrow
}

TEST_CASE("NamedSlot: what the page puts under the WidgetRef lands in the component's slot")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // The component: a 200x100 frame with a slot in its lower half, holding a
    // default label.
    HE::UIWidgetTree card;
    card.canvasWidth = 200.0f; card.canvasHeight = 100.0f;
    const int slot = card.add(HE::UIWidgetType::NamedSlot);
    {
        HE::UIElement& e = *card.find(slot);
        e.name = "Content";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 50.0f; e.sizeX = 200.0f; e.sizeY = 50.0f;
    }
    const int fallback = card.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *card.find(fallback);
        e.parentId = slot;
        e.setProp("Text", HE::UIPropValue::ofString("empty"));
    }
    registerWidgetAs(cm, "mem://card.hasset", card);

    // The page: the card at (50,100), and a Button authored UNDER the ref that
    // fills its parent.
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 400.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    {
        HE::UIElement& e = *page.find(ref);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 50.0f; e.posY = 100.0f; e.sizeX = 200.0f; e.sizeY = 100.0f;
        e.setProp("Widget", HE::UIPropValue::ofString("mem://card.hasset"));
    }
    const int given = page.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *page.find(given);
        e.parentId = ref;
        e.name = "Content";
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(e, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(e, 0.0f, 0.0f);
    }
    // The PAGE's graph listens on the button it gave away: a click on it, in
    // the card's slot, must still be the page's OnClicked and not the card's.
    const int label = page.add(HE::UIWidgetType::Text);
    page.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    page.find(label)->hitTestable = false;
    page.find(label)->posX = 350.0f; page.find(label)->posY = 350.0f;
    HorizonCode::Graph g;
    HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = given;
    const int evId = g.addNode(ev);
    HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "PAGE";
    const int litId = g.addNode(lit);
    HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
    set.s = "Text"; set.propType = PinType::String;
    const int setId = g.addNode(set);
    g.connect(evId, 0, setId, 0);
    g.connect(litId, 0, setId, 2);
    registerWidget(cm, page, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    const HE::UIWidgetTree* live = wm.tree(id);
    REQUIRE(live);

    // The button is now a child of the slot, which is inside the graft…
    const HE::UIElement* btn = live->find(given);
    REQUIRE(btn);
    const HE::UIElement* liveSlot = live->find(btn->parentId);
    REQUIRE(liveSlot);
    CHECK(liveSlot->type() == HE::UIWidgetType::NamedSlot);
    CHECK(liveSlot->name == "Content");
    // …and fills the slot's rect: the lower half of the card, on the page.
    const HE::UIWidgetCanvas canvas = HE::uiResolveCanvas(*live, 400.0f, 400.0f);
    const HE::UIWidgetRect r = HE::uiElementRect(*live, *btn, &canvas);
    CHECK(r.x == doctest::Approx(50.0f));
    CHECK(r.y == doctest::Approx(150.0f));
    CHECK(r.w == doctest::Approx(200.0f));
    CHECK(r.h == doctest::Approx(50.0f));
    // The default content stepped aside.
    bool fallbackShown = false;
    for (const auto& ep : live->elements)
        if (ep && ep->type() == HE::UIWidgetType::Text && ep->getProp("Text").s == "empty")
            fallbackShown = HE::uiElementEffectiveVisible(*live, *ep);
    CHECK_FALSE(fallbackShown);
    // It still belongs to the PAGE's script, not the card's: a click on it
    // is the page's OnClicked. The press lands in the slot's half.
    CHECK_FALSE(wm.processPointer(400.0f, 400.0f, 100.0f, 120.0f, true, true));
    wm.processPointer(400.0f, 400.0f, 100.0f, 120.0f, false, true);
    CHECK(live->find(label)->getProp("Text").s.empty());
    clickAt(wm, 100.0f, 170.0f);
    CHECK(live->find(label)->getProp("Text").s == "PAGE");
}

TEST_CASE("NamedSlot: a component with no slot keeps the default content and the page's children")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree card;
    card.canvasWidth = 200.0f; card.canvasHeight = 100.0f;
    const int slot = card.add(HE::UIWidgetType::NamedSlot);
    const int fallback = card.add(HE::UIWidgetType::Text);
    card.find(fallback)->parentId = slot;
    card.find(fallback)->setProp("Text", HE::UIPropValue::ofString("empty"));
    registerWidgetAs(cm, "mem://card.hasset", card);

    HE::UIWidgetTree page;
    const int ref = page.add(HE::UIWidgetType::WidgetRef);
    page.find(ref)->setProp("Widget", HE::UIPropValue::ofString("mem://card.hasset"));
    registerWidget(cm, page);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    // Nothing was put in, so the default content shows.
    bool fallbackShown = false;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->type() == HE::UIWidgetType::Text && ep->getProp("Text").s == "empty")
            fallbackShown = HE::uiElementEffectiveVisible(*wm.tree(id), *ep);
    CHECK(fallbackShown);
}

TEST_CASE("WrapBox: a repeated id takes the first entry's place and the asking child's alignment")
{
    // A hand-edited file can repeat an id. The slot comes from the first placed
    // entry with that id, but the vertical alignment is the ASKING child's.
    WrapCase c = makeWrap(320.0f, 400.0f, 4, 100.0f, 40.0f);
    c.t.find(c.kids[1])->sizeY = 90.0f;             // line 0 is 90 tall
    HE::UIElement& first = *c.t.find(c.kids[0]);
    HE::UIElement& dup   = *c.t.find(c.kids[3]);    // line 1, a different place
    dup.id = first.id;
    first.slotVAlign = HE::UISlotVAlign::Fill;
    dup.slotVAlign   = HE::UISlotVAlign::Bottom;

    const HE::UIWidgetRect r = HE::uiElementRect(c.t, dup);
    CHECK(r.x == doctest::Approx(0.0f));            // the first entry's column
    CHECK(r.y == doctest::Approx(50.0f));           // 90-tall line, 40 high, bottom
    CHECK(r.h == doctest::Approx(40.0f));
}

TEST_CASE("AutoSize: tab and section label caches follow the children frame by frame")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int tabs = t.add(HE::UIWidgetType::TabBox);
    const int acc  = t.add(HE::UIWidgetType::Accordion);
    std::vector<int> pages, sections;
    for (int i = 0; i < 3; ++i)
    {
        pages.push_back(t.add(HE::UIWidgetType::Panel));
        t.find(pages.back())->parentId = tabs;
        sections.push_back(t.add(HE::UIWidgetType::Panel));
        t.find(sections.back())->parentId = acc;
    }
    t.find(pages[0])->name = "A page whose name is far longer than any small-string buffer";
    t.find(pages[1])->name = "";
    t.find(pages[2])->name = "Third";
    t.find(sections[0])->name = "";
    t.find(sections[1])->name = "A section whose name is far longer than any small-string buffer";
    t.find(sections[2])->name = "Third";
    const auto* tb = dynamic_cast<const HE::UITabBox*>(t.find(tabs));
    const auto* ac = dynamic_cast<const HE::UIAccordion*>(t.find(acc));
    REQUIRE(tb);
    REQUIRE(ac);

    // Twice: a frame that changes nothing leaves the same answer.
    for (int frame = 0; frame < 2; ++frame)
    {
        HE::uiApplyAutoSize(t, nullptr);
        HE::uiUpdateScrollExtents(t);
        REQUIRE(tb->tabLabels.size() == 3);
        CHECK(tb->tabLabels[0] == t.find(pages[0])->name);
        CHECK(tb->tabLabels[1] == "Page");
        CHECK(tb->tabLabels[2] == "Third");
        REQUIRE(ac->sectionLabels.size() == 3);
        CHECK(ac->sectionLabels[0] == "Section");
        CHECK(ac->sectionLabels[1] == t.find(sections[1])->name);
        CHECK(ac->sectionLabels[2] == "Third");
        CHECK(ac->sectionBodies.size() == 3);
    }

    // A rename and a shorter child list both show on the next frame.
    t.find(pages[2])->name = "";
    t.find(sections[1])->name = "Short";
    t.removeSubtree(pages[0]);
    t.removeSubtree(sections[0]);
    HE::uiApplyAutoSize(t, nullptr);
    HE::uiUpdateScrollExtents(t);
    REQUIRE(tb->tabLabels.size() == 2);
    CHECK(tb->tabLabels[0] == "Page");
    CHECK(tb->tabLabels[1] == "Page");
    REQUIRE(ac->sectionLabels.size() == 2);
    CHECK(ac->sectionLabels[0] == "Short");
    CHECK(ac->sectionLabels[1] == "Third");
    CHECK(ac->sectionBodies.size() == 2);

    // A longer list grows them again.
    const int extra = t.add(HE::UIWidgetType::Panel);
    t.find(extra)->parentId = tabs;
    t.find(extra)->name = "Extra";
    HE::uiApplyAutoSize(t, nullptr);
    REQUIRE(tb->tabLabels.size() == 3);
    CHECK(tb->tabLabels[2] == "Extra");
}

TEST_CASE("Tree: a parent chain that is a cycle ends the rect and visibility walks")
{
    // A hand-edited file can name an element as its own parent, or two as each
    // other's. Nothing may recurse until the stack is gone.
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int self = t.add(HE::UIWidgetType::Panel);
    const int a    = t.add(HE::UIWidgetType::Panel);
    const int b    = t.add(HE::UIWidgetType::Panel);
    const int boxA = t.add(HE::UIWidgetType::VerticalBox);
    const int boxB = t.add(HE::UIWidgetType::VerticalBox);
    t.find(self)->parentId = self;
    t.find(a)->parentId    = b;
    t.find(b)->parentId    = a;
    t.find(boxA)->parentId = boxB;
    t.find(boxB)->parentId = boxA;

    for (const int id : { self, a, b, boxA, boxB })
    {
        const HE::UIElement& e = *t.find(id);
        const HE::UIWidgetRect r = HE::uiElementRect(t, e);
        CHECK(std::isfinite(r.x));
        CHECK(std::isfinite(r.w));
        CHECK(HE::uiElementEffectiveVisible(t, e));       // visible, ends the walk
    }

    // A chain that is not a cycle is unaffected.
    const int child = t.add(HE::UIWidgetType::Panel);
    const int root  = t.add(HE::UIWidgetType::Panel);
    t.find(child)->parentId = root;
    t.find(root)->sizeX = 300.0f; t.find(root)->sizeY = 200.0f;
    t.find(child)->visible = true;
    t.find(root)->visible = false;
    CHECK_FALSE(HE::uiElementEffectiveVisible(t, *t.find(child)));
}

TEST_CASE("Serialise: a corner radius is written only when it differs from the type's own")
{
    // Button starts at 6, Panel at 0: the same number means a key on one and
    // nothing on the other. Twice, so the second pass is the cached default.
    for (int pass = 0; pass < 2; ++pass)
    {
        auto button = HE::makeUIElement(HE::UIWidgetType::Button);
        auto panel  = HE::makeUIElement(HE::UIWidgetType::Panel);
        auto json = [](const HE::UIElement& e) { return nlohmann::json::parse(HE::uiElementToJson(e)); };

        CHECK_FALSE(json(*button).contains("cornerRadius"));
        CHECK_FALSE(json(*button).contains("cornerRadii"));
        CHECK_FALSE(json(*panel).contains("cornerRadius"));

        button->cornerRadius = glm::vec4(0.0f);
        REQUIRE(json(*button).contains("cornerRadius"));
        CHECK(json(*button)["cornerRadius"].get<float>() == 0.0f);

        panel->cornerRadius = glm::vec4(6.0f);
        REQUIRE(json(*panel).contains("cornerRadius"));
        CHECK(json(*panel)["cornerRadius"].get<float>() == 6.0f);

        panel->cornerRadius = glm::vec4(1.0f, 2.0f, 3.0f, 4.0f);
        CHECK_FALSE(json(*panel).contains("cornerRadius"));
        REQUIRE(json(*panel).contains("cornerRadii"));
        CHECK(json(*panel)["cornerRadii"].size() == 4);
    }
}

TEST_CASE("uiWidgetTreeFromJson: a mistyped field or a non-object element refuses without throwing")
{
    HE::UIWidgetTree keep;
    keep.canvasWidth = 123.0f;
    const int kept = keep.add(HE::UIWidgetType::Panel);

    // A string where a number belongs: refused whole, `out` untouched.
    {
        HE::UIWidgetTree out = HE::UIWidgetTree();
        out.canvasWidth = 123.0f;
        out.add(HE::UIWidgetType::Panel);
        bool ok = true;
        CHECK_NOTHROW(ok = HE::uiWidgetTreeFromJson(R"({"canvasWidth":"wide","elements":[]})", out));
        CHECK_FALSE(ok);
        CHECK(out.canvasWidth == doctest::Approx(123.0f));
        CHECK(out.elements.size() == 1);
        CHECK(out.elements[0]->id == kept);
    }
    // An element entry that is not an object is skipped; the others load.
    {
        HE::UIWidgetTree out;
        bool ok = false;
        CHECK_NOTHROW(ok = HE::uiWidgetTreeFromJson(
            R"({"elements":[7,"x",null,[1],{"id":4,"type":"Panel"}]})", out));
        CHECK(ok);
        REQUIRE(out.elements.size() == 1);
        CHECK(out.elements[0]->id == 4);
    }
    // A mistyped field inside an element refuses the document too.
    {
        HE::UIWidgetTree out;
        bool ok = true;
        CHECK_NOTHROW(ok = HE::uiWidgetTreeFromJson(
            R"({"elements":[{"id":"four","type":"Panel"}]})", out));
        CHECK_FALSE(ok);
        CHECK(out.elements.empty());
    }
}

TEST_CASE("uiElementFromJson: input that is not an element document gives null without throwing")
{
    for (const char* text : { "[1,2]", "7", "\"x\"", "null", "{", "",
                              R"({"id":"x"})", R"({"type":"Panel","size":["a","b"]})",
                              R"({"type":"Panel","pos":["a","b"]})" })
    {
        std::unique_ptr<HE::UIElement> e;
        CHECK_NOTHROW(e = HE::uiElementFromJson(text));
        CHECK_FALSE(e);
    }
    CHECK(HE::uiElementFromJson(R"({"id":9,"type":"Panel"})"));
}

TEST_CASE("Text catalog: loading keeps first-write order and lets a repeated key overwrite in place")
{
    HE::UITextCatalog c;
    REQUIRE(HE::uiTextCatalogFromJson(R"({"fallback":"de","languages":[
        {"language":"en","entries":[{"key":"a","text":"A1"},{"key":"b","text":"B1"},{"key":"a","text":"A2"}]},
        {"language":"fr","entries":[]},
        {"language":"","entries":[{"key":"z","text":"Z"}]},
        {"language":"de","entries":[{"key":"x","text":"X"}]},
        {"language":"en","entries":[{"key":"c","text":"C"},{"key":"b","text":"B2"},{"key":"","text":"skip"},7]}
    ]})", c));
    CHECK(c.fallback == "de");
    CHECK(c.languageNames() == std::vector<std::string>{ "en", "de" });
    REQUIRE(c.languages.size() == 2);
    const auto& en = c.languages[0].second;
    REQUIRE(en.size() == 3);
    CHECK(en[0] == std::pair<std::string, std::string>{ "a", "A2" });
    CHECK(en[1] == std::pair<std::string, std::string>{ "b", "B2" });
    CHECK(en[2] == std::pair<std::string, std::string>{ "c", "C" });
    REQUIRE(c.languages[1].second.size() == 1);
    CHECK(*c.find("de", "x") == "X");
}

TEST_CASE("Stacking: the widget with the higher zOrder takes the click above 2148")
{
    // zOrder * 1000000 no longer fits a 32-bit long past 2147: the key a
    // Windows build compared wrapped negative and the lower widget won.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int lowLabel = 0, highLabel = 0;
    buildClickPage(cm, "mem://low.hasset", lowLabel);
    buildClickPage(cm, "mem://high.hasset", highLabel);

    WidgetManager wm;
    const int low  = createShown(wm, cm, "mem://low.hasset");
    const int high = createShown(wm, cm, "mem://high.hasset");
    REQUIRE(low != 0);
    REQUIRE(high != 0);
    wm.setZOrder(low, 3000);
    wm.setZOrder(high, 3001);

    clickAt(wm, 200.0f, 200.0f);
    CHECK(wm.tree(high)->find(highLabel)->getProp("Text").s == "HIT");
    CHECK(wm.tree(low)->find(lowLabel)->getProp("Text").s.empty());
}

TEST_CASE("Hiding a dialog closes its own layers and not another window's popup")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int dlgLabel = 0, popLabel = 0;
    buildClickPage(cm, "mem://dialog.hasset", dlgLabel, 0.0f, 0.0f, 80.0f, 80.0f);
    buildClickPage(cm, "mem://popup.hasset", popLabel, 0.0f, 0.0f, 80.0f, 80.0f);

    WidgetManager wm;
    const int dlg = wm.createWidget(cm, "mem://dialog.hasset");
    const int pop = wm.createWidget(cm, "mem://popup.hasset");
    REQUIRE(dlg != 0);
    REQUIRE(pop != 0);
    wm.setWidgetWindow(pop, 1);

    wm.showModal(dlg);
    wm.openPopupAt(pop, 10.0f, 10.0f);
    REQUIRE(wm.isVisible(pop));

    wm.hideWidget(dlg);
    CHECK_FALSE(wm.isVisible(dlg));
    // The popup lives in another window; the dialog never owned it.
    CHECK(wm.isVisible(pop));
    CHECK_FALSE(wm.hasModal());
}

TEST_CASE("Hiding a dialog closes a popup opened above it in the same window")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int dlgLabel = 0, popLabel = 0;
    buildClickPage(cm, "mem://dialog.hasset", dlgLabel, 0.0f, 0.0f, 80.0f, 80.0f);
    buildClickPage(cm, "mem://popup.hasset", popLabel, 0.0f, 0.0f, 80.0f, 80.0f);

    WidgetManager wm;
    const int dlg = wm.createWidget(cm, "mem://dialog.hasset");
    const int pop = wm.createWidget(cm, "mem://popup.hasset");
    REQUIRE(dlg != 0);
    REQUIRE(pop != 0);

    wm.showModal(dlg);
    wm.openPopupAt(pop, 10.0f, 10.0f);
    REQUIRE(wm.isVisible(pop));

    wm.hideWidget(dlg);
    CHECK_FALSE(wm.isVisible(dlg));
    CHECK_FALSE(wm.isVisible(pop));
    CHECK_FALSE(wm.hasModal());
}

TEST_CASE("Hiding a dialog releases every grab it holds, however many are stacked")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    int dlgLabel = 0;
    buildClickPage(cm, "mem://dialog.hasset", dlgLabel, 0.0f, 0.0f, 80.0f, 80.0f);

    WidgetManager wm;
    const int dlg = wm.createWidget(cm, "mem://dialog.hasset");
    REQUIRE(dlg != 0);
    for (int i = 0; i < 70; ++i) wm.showModal(dlg);
    REQUIRE(wm.hasModal());

    wm.hideWidget(dlg);
    CHECK_FALSE(wm.hasModal());
}

TEST_CASE("Text field: an OnTextChanged that destroys the widget leaves nothing to write through")
{
    // Typing over a selection leaves the undo run open AFTER the change was
    // announced; the announcement runs graph code, and this one destroys the
    // widget the field lives in. Under a guard-malloc or ASan run the old order
    // wrote through the freed field.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int fieldId = t.add(HE::UIWidgetType::TextInput);
    {
        auto* e = dynamic_cast<HE::UITextInput*>(t.find(fieldId));
        e->text = "hello";
        HE::uiSetAnchorPreset(*e, 0); e->pivotX = e->pivotY = 0.0f;
        e->posX = 0.0f; e->posY = 0.0f; e->sizeX = 400.0f; e->sizeY = 40.0f;
    }
    HorizonCode::Graph g;
    {
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnTextChanged"; ev.elem = fieldId;
        const int evId = g.addNode(ev);
        HorizonCode::Node self; self.type = NodeType::GetSelf;
        const int selfId = g.addNode(self);
        HorizonCode::Node kill; kill.type = NodeType::DestroyWidget;
        const int killId = g.addNode(kill);
        REQUIRE(g.connect(evId, 0, killId, 0));
        REQUIRE(g.connect(selfId, 0, killId, 2));
    }
    registerWidget(cm, t, &g);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    {
        HorizonCode::Runtime::Services svc;
        svc.destroyWidget = [&wm](int w) { wm.destroyWidget(w); };
        rt.setServices(std::move(svc));
    }
    const int widget = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(widget != 0);
    REQUIRE(wm.processPointer(400.0f, 200.0f, 395.0f, 20.0f, true, true));
    wm.processPointer(400.0f, 200.0f, 395.0f, 20.0f, false, true);
    REQUIRE(wm.hasFocusedTextField());
    REQUIRE(wm.editFocusedText(WidgetManager::TextEdit::SelectAll, false));

    wm.inputText("X");
    CHECK_FALSE(wm.isAlive(widget));
}

// ── Handlers that run while the manager is walking its widgets ───────────────
// An event handler is graph code and may create or destroy widgets, which moves
// m_instances. Each case below has a handler that creates a widget (so the
// vector reallocates under a held reference) on the first of TWO events fired by
// one pass, so the second event reads whatever the walk still holds. A plain
// run passes either way; the failing form is a crash under guard malloc
// (DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib) or ASan.
namespace
{
    struct HandlerRig
    {
        TempWidgetDir dir;
        ContentManager cm{ dir.path.string() };
        HorizonCode::Runtime rt;
        WidgetManager wm;
        int panel = 0, widget = 0;
        int created = 0;

        // `event` names the handler that creates a filler widget; `arg` is the
        // event's payload type. Called with the tree already holding its
        // elements and clips.
        void build(HE::UIWidgetTree& t, const char* event, PinType arg, int onElem = 0)
        {
            HE::UIWidgetTree filler;
            filler.canvasWidth = 100.0f; filler.canvasHeight = 100.0f;
            registerWidget(cm, filler, nullptr, "mem://filler.hasset");

            HorizonCode::Graph g;
            HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = event; ev.elem = onElem;
            ev.hasArg = true; ev.propType = arg;
            const int evId = g.addNode(ev);
            HorizonCode::Node cw; cw.type = NodeType::CreateWidget; cw.s = "mem://filler.hasset";
            const int cwId = g.addNode(cw);
            REQUIRE(g.connect(evId, 0, cwId, 0));
            registerWidget(cm, t, &g);

            wm.setRuntime(&rt);
            HorizonCode::Runtime::Services svc;
            svc.createWidget = [this](const std::string& p, const HorizonCode::SpawnValues&)
            {
                ++created;
                return wm.createWidget(cm, p);
            };
            rt.setServices(std::move(svc));
            widget = createShown(wm, cm, "mem://w.hasset");
            REQUIRE(widget != 0);
        }
    };

    HE::UIWidgetTree handlerRigTree(int& panel)
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        panel = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *t.find(panel);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
        return t;
    }
}

TEST_CASE("Tick: two clips ending in one frame both announce, though the first handler creates a widget")
{
    HandlerRig rig;
    HE::UIWidgetTree t = handlerRigTree(rig.panel);
    t.animations.push_back(fadeClip(rig.panel, "A"));
    t.animations.push_back(fadeClip(rig.panel, "B"));
    rig.build(t, "OnClipFinished", PinType::String);

    REQUIRE(rig.wm.playAnimation(rig.widget, "A"));
    REQUIRE(rig.wm.playAnimation(rig.widget, "B"));
    rig.wm.tick(2.0f);
    CHECK(rig.created == 2);
    CHECK(rig.wm.count() == 3);
}

TEST_CASE("Tick: two tweens ending in one frame both announce, though the first handler creates a widget")
{
    (void)HE::impl::registry();   // the event names its UI.WidgetProperty
    HandlerRig rig;
    HE::UIWidgetTree t = handlerRigTree(rig.panel);
    rig.build(t, "OnAnimationFinished", PinType::String, rig.panel);

    REQUIRE(rig.wm.animate(rig.widget, rig.panel, "Render Opacity", HE::UIPropValue::ofFloat(1.0f), 1.0f));
    REQUIRE(rig.wm.animate(rig.widget, rig.panel, "Corner Radius", HE::UIPropValue::ofFloat(8.0f), 1.0f));
    rig.wm.tick(2.0f);
    CHECK(rig.created == 2);
    CHECK(rig.wm.count() == 3);
}

TEST_CASE("Tick: a Tick handler that creates a widget does not derail the walk")
{
    HandlerRig rig;
    HE::UIWidgetTree t = handlerRigTree(rig.panel);
    rig.build(t, "Tick", PinType::Float);

    rig.wm.tick(0.016f);
    CHECK(rig.created == 1);
    CHECK(rig.wm.count() == 2);
}

TEST_CASE("Add Child themes the row it grafts and leaves the rest of the page alone")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    const int rowPanel = row.add(HE::UIWidgetType::Panel);
    row.find(rowPanel)->setThemeRole("Color", "Surface");
    registerWidget(cm, row, nullptr, "mem://row.hasset");

    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 600.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int chrome = page.add(HE::UIWidgetType::Panel);
    page.find(chrome)->setThemeRole("Color", "Surface");
    const int box = page.add(HE::UIWidgetType::VerticalBox);
    page.find(box)->name = "List";
    registerWidget(cm, page, nullptr, "mem://page.hasset");

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://page.hasset");
    REQUIRE(id != 0);
    const glm::vec4 surface = wm.tree(id)->find(chrome)->getProp("Color").col;

    // A script (or an animation) repaints a themed element of the page. Adding
    // a row is no reason to put the theme's colour back on it.
    const glm::vec4 red{ 1.0f, 0.0f, 0.0f, 1.0f };
    REQUIRE(red != surface);
    const_cast<HE::UIWidgetTree*>(wm.tree(id))->find(chrome)->setProp("Color", HE::UIPropValue::ofColor(red));

    const HorizonCode::InstanceId child = wm.addChild(cm, id, "List", "mem://row.hasset");
    REQUIRE(child != 0);
    CHECK(wm.tree(id)->find(chrome)->getProp("Color").col == red);

    // …while the row that came in wears the theme like one that was always there.
    int themedRows = 0;
    for (const auto& ep : wm.tree(id)->elements)
        if (ep && ep->id != chrome && ep->type() == HE::UIWidgetType::Panel &&
            ep->getProp("Color").col == surface)
            ++themedRows;
    CHECK(themedRows == 1);
}

TEST_CASE("Click: an OnClicked that creates a widget leaves the clicked one released")
{
    // OnClicked is graph code, and "open a dialog" is the commonest thing it
    // does. Creating a widget reallocates m_instances while the pointer walk
    // still holds the clicked widget; the release that follows the handler used
    // to write through that reference. Crashes under guard malloc
    // (DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib) or ASan before the fix.
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree filler;
    filler.canvasWidth = 100.0f; filler.canvasHeight = 100.0f;
    registerWidget(cm, filler, nullptr, "mem://filler.hasset");

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int btn = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(btn);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 400.0f; e.sizeY = 400.0f;
    }
    HorizonCode::Graph g;
    {
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnClicked"; ev.elem = btn;
        const int evId = g.addNode(ev);
        HorizonCode::Node cw; cw.type = NodeType::CreateWidget; cw.s = "mem://filler.hasset";
        const int cwId = g.addNode(cw);
        REQUIRE(g.connect(evId, 0, cwId, 0));
    }
    registerWidget(cm, t, &g);

    HorizonCode::Runtime rt;
    WidgetManager wm;
    wm.setRuntime(&rt);
    int created = 0;
    {
        HorizonCode::Runtime::Services svc;
        svc.createWidget = [&](const std::string& p, const HorizonCode::SpawnValues&)
        {
            ++created;
            return wm.createWidget(cm, p);
        };
        rt.setServices(std::move(svc));
    }
    const int page = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(page != 0);

    wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, true, true);
    REQUIRE(wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, false, true));
    CHECK(created == 1);
    CHECK(wm.count() == 2);

    // …and the manager is still sound afterwards: a second click lands too.
    wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, true, true);
    wm.processPointer(400.0f, 400.0f, 200.0f, 200.0f, false, true);
    CHECK(created == 2);
}

// The slot and the drawing cannot disagree: a type that offers a material puts
// it on exactly one quad, and a type that offers none draws none with it — a
// slot nothing reads is a control that does nothing.
TEST_CASE("Material slot: every type that offers one draws it on one quad, every other on none")
{
    const HE::UUID mat{ 3, 5 };
    int withSlot = 0;
    for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
    {
        CAPTURE(std::string(HE::uiWidgetTypeName(t)));
        auto e = HE::makeUIElement(t);
        REQUIRE(e);
        if (auto* toast = dynamic_cast<HE::UIToast*>(e.get())) toast->show("hi");   // draws nothing while silent
        int n = 0;
        std::size_t quads[2] = { 0, 0 };
        for (int pass = 0; pass < 2; ++pass)
        {
            std::vector<UIRenderObject> out;
            e->render({ 0.0f, 0.0f, 200.0f, 120.0f }, HE::UIElementRenderState{}, pass ? mat : HE::UUID{}, 1.0f, out);
            quads[pass] = out.size();
            for (const UIRenderObject& o : out) if (o.materialAssetId == mat) ++n;
        }
        CHECK(n == (e->hasMaterialSlot() ? 1 : 0));
        CHECK(quads[0] == quads[1]);   // a material adds no quad
        withSlot += e->hasMaterialSlot() ? 1 : 0;
    }
    // Panel, Image, Button, CheckBox, Slider, ProgressBar, TextInput, ComboBox,
    // RadioButton, ListView, TreeView, Accordion, DatePicker, ColorPicker,
    // Separator, Toast, InputGlyph.
    CHECK(withSlot == 17);
}

// More than one slot: a part the type names takes its own material on its own
// quad, beside the main slot's, and the path survives a save by the part's name.
TEST_CASE("Material slot: a type's parts take their own material")
{
    const HE::UUID mainMat{ 3, 5 }, partMat{ 7, 9 };
    int parts = 0;
    for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
    {
        auto e = HE::makeUIElement(t);
        REQUIRE(e);
        if (auto* c = dynamic_cast<HE::UICheckBox*>(e.get()))    c->checked = true;   // the mark is drawn when ticked
        if (auto* r = dynamic_cast<HE::UIRadioButton*>(e.get())) r->checked = true;
        for (const char* part : e->materialParts())
        {
            CAPTURE(std::string(HE::uiWidgetTypeName(t)) + " / " + part);
            CHECK(e->hasMaterialSlot());   // the designer offers the parts inside the Material section
            e->partMaterials = { { part, "", partMat } };
            std::vector<UIRenderObject> out;
            e->render({ 0.0f, 0.0f, 200.0f, 24.0f }, HE::UIElementRenderState{}, mainMat, 1.0f, out);
            int onPart = 0, onMain = 0;
            for (const UIRenderObject& o : out)
            {
                onPart += o.materialAssetId == partMat ? 1 : 0;
                onMain += o.materialAssetId == mainMat ? 1 : 0;
            }
            CHECK(onPart >= 1);
            CHECK(onMain == 1);
            ++parts;
        }
    }
    CHECK(parts == 5);   // Slider Track + Handle, ProgressBar Track, CheckBox Mark, RadioButton Mark

    HE::UIWidgetTree t;
    const int plain = t.add(HE::UIWidgetType::Slider);
    const std::string before = HE::uiWidgetTreeToJson(t);
    CHECK(before.find("partMaterials") == std::string::npos);   // nothing set, nothing written
    t.find(plain)->partMaterials = { { "Handle", "Materials/Knob.hasset", {} }, { "Gone", "Materials/Old.hasset", {} } };
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.find(plain));
    // "Gone" is a part no type names: carried, not dropped.
    CHECK(HE::uiWidgetTreeToJson(back) == HE::uiWidgetTreeToJson(t));
    CHECK(back.find(plain)->partMaterials.size() == 2);
}

// …and the whole way: the authored PATH of a part becomes the id on that
// part's quad of a running widget, and the quad carries the element's state
// for the material to read. A slider without parts emits what it always did.
TEST_CASE("Material slot: a part's path reaches its quad in a running widget, with the element's state")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    MaterialAsset knob;
    knob.type = HE::AssetType::Material;
    knob.name = "Knob";
    knob.path = "mem://mats/knob.hasset";
    knob.customShaderFragGlsl = "// shader";
    const HE::UUID knobId = cm.registerMaterial(std::move(knob));

    auto quadsOf = [&](bool withPart, bool disabled)
    {
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
        t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
        const int s = t.add(HE::UIWidgetType::Slider);
        HE::UIElement& e = *t.find(s);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 20.0f; e.posY = 20.0f; e.sizeX = 200.0f; e.sizeY = 24.0f;
        e.enabled = !disabled;
        if (withPart) e.partMaterials = { { "Handle", "mem://mats/knob.hasset", {} } };
        const std::string path = std::string("mem://w") + (withPart ? "p" : "") + (disabled ? "d" : "") + ".hasset";
        registerWidget(cm, t, nullptr, path.c_str());
        WidgetManager wm;
        REQUIRE(createShown(wm, cm, path.c_str()) != 0);
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 400.0f, out);
        return out;
    };
    const auto plain = quadsOf(false, false);
    const auto with  = quadsOf(true, false);
    REQUIRE(with.size() == plain.size());
    int onHandle = 0;
    for (std::size_t i = 0; i < with.size(); ++i)
    {
        if (with[i].materialAssetId == knobId) ++onHandle;
        CHECK(plain[i].materialAssetId == HE::UUID{});
        CHECK(with[i].position.x == doctest::Approx(plain[i].position.x));
    }
    CHECK(onHandle == 1);
    // Disabled is the fourth of the state's amounts.
    for (const UIRenderObject& o : quadsOf(true, true))
        if (o.materialAssetId == knobId) CHECK(o.uiState.w == doctest::Approx(1.0f));
}

// Thema 342: the material slot beyond Panel/Image/Button. Each of these draws
// several quads, so the material goes on exactly ONE of them — the part that
// carries the picture — and an element without a material draws what it drew.
TEST_CASE("Material slot: ProgressBar, Slider and CheckBox put it on one quad")
{
    const HE::UUID mat{ 3, 5 };
    const auto withMaterial = [&](HE::UIElement& e, const HE::UUID& m) {
        std::vector<UIRenderObject> out;
        e.render({ 0.0f, 0.0f, 200.0f, 24.0f }, HE::UIElementRenderState{}, m, 1.0f, out);
        int n = 0;
        for (const UIRenderObject& o : out) if (o.materialAssetId == mat) ++n;
        return std::pair<int, std::size_t>{ n, out.size() };
    };
    for (HE::UIWidgetType t : { HE::UIWidgetType::ProgressBar, HE::UIWidgetType::Slider,
                                HE::UIWidgetType::CheckBox })
    {
        CAPTURE(std::string(HE::uiWidgetTypeName(t)));
        auto e = HE::makeUIElement(t);
        REQUIRE(e);
        CHECK(e->hasMaterialSlot());
        const auto [with, quadsWith] = withMaterial(*e, mat);
        const auto [without, quadsWithout] = withMaterial(*e, HE::UUID{});
        CHECK(with == 1);
        CHECK(without == 0);
        CHECK(quadsWith == quadsWithout);   // a material adds no quad
    }
    // The fill is the one that gets it: on a bar, the second quad (the first is the track).
    HE::UIProgressBar bar;
    std::vector<UIRenderObject> out;
    bar.render({ 0.0f, 0.0f, 200.0f, 24.0f }, HE::UIElementRenderState{}, mat, 1.0f, out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].materialAssetId == HE::UUID{});
    CHECK(out[1].materialAssetId == mat);
    // The switch form of a checkbox puts it on the track, not the knob.
    HE::UICheckBox sw;
    sw.switchStyle = true;
    out.clear();
    sw.render({ 0.0f, 0.0f, 200.0f, 24.0f }, HE::UIElementRenderState{}, mat, 1.0f, out);
    REQUIRE(out.size() >= 2);
    CHECK(out[0].materialAssetId == mat);
    CHECK(out[1].materialAssetId == HE::UUID{});
}

// A widget at an entity (WorldWidgetComponent) is an object of the scene: it is
// never on the screen and takes no input; its picture goes into a texture that
// is redrawn only when the widget changes, and a quad showing it stands with
// its bottom centre on the entity's position + offset; too far, switched off or
// hidden by its script there is no quad; and it goes when its entity does.
TEST_CASE("World widgets: the plate is a quad in the scene showing the widget, and goes with its entity")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 120.0f; t.canvasHeight = 30.0f;
    const int fill = t.add(HE::UIWidgetType::Panel);
    HE::uiSetAnchorPreset(*t.find(fill), HE::kUIAnchorFill);
    t.find(fill)->setProp("Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
    const int button = t.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *t.find(button);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 10.0f; e.posY = 5.0f; e.sizeX = 40.0f; e.sizeY = 20.0f;
    }
    t.startFocus = button;
    registerWidget(cm, t);
    const std::string asset = "mem://w.hasset";
    // A copied tree keeps its start focus (the instance is a copy of the asset's).
    CHECK(HE::UIWidgetTree(t).startFocus == button);

    HorizonWorld world;
    auto& reg = world.registry();
    WidgetManager& wm = world.widgets();
    const Entity npc = world.createEntity("Npc");
    TransformComponent at;
    at.position = { 0.0f, 1.0f, -5.0f };
    reg.emplace_or_replace<TransformComponent>(npc, at);
    WorldWidgetComponent ww;
    ww.widgetAsset = asset;
    ww.offset = glm::vec3(0.0f, 2.0f, 0.0f);
    ww.pixelsPerMetre = 60.0f;   // 120 x 30 pixels: a plate of 2 m x 0.5 m
    ww.maxDistance = 0.0f;
    ww.faceCamera = false;       // stands as the entity does: the extract below needs no camera
    reg.emplace<WorldWidgetComponent>(npc, ww);

    HE::syncWorldWidgets(world, cm);
    const int id = reg.get<WorldWidgetComponent>(npc).widgetId;
    REQUIRE(id != 0);
    CHECK(wm.isVisible(id));
    HE::syncWorldWidgets(world, cm);
    CHECK(reg.get<WorldWidgetComponent>(npc).widgetId == id);   // not remade every frame

    // Not on the screen, and not where the pad starts, start focus or not.
    std::vector<UIRenderObject> screen;
    wm.extract(800.0f, 400.0f, screen);
    CHECK(screen.empty());
    CHECK(wm.focusedElement() == 0);
    CHECK_FALSE(wm.navigate(WidgetManager::NavDir::Down, 800.0f, 400.0f));
    CHECK(wm.focusedElement() == 0);

    // No picture yet, so no quad.
    RenderExtractor ex;
    RenderWorld     rw;
    const auto plateObject = [&]() -> const RenderObject*
    {
        ex.extract(world, rw, 1.0f);
        const HE::UUID mat = reg.get<WorldWidgetComponent>(npc).plateMaterial;
        for (const RenderObject& o : rw.objects)
            if (o.entityId == static_cast<uint32_t>(npc) && o.materialAssetId == mat) return &o;
        return nullptr;
    };
    CHECK(plateObject() == nullptr);

    HE::updateWorldWidgetPlates(world, cm, nullptr);
    const WorldWidgetComponent& live = reg.get<WorldWidgetComponent>(npc);
    const HE::UUID matId = live.plateMaterial;
    REQUIRE(!(matId == HE::UUID{}));
    CHECK(live.plateSize.x == doctest::Approx(2.0f));
    CHECK(live.plateSize.y == doctest::Approx(0.5f));
    const MaterialAsset* mat = cm.getMaterial(matId);
    REQUIRE(mat != nullptr);
    CHECK(mat->blendMode == static_cast<uint8_t>(HE::MatBlendMode::Translucent));
    CHECK(mat->doubleSided);
    CHECK_FALSE(mat->customShaderFragGlsl.empty());
    REQUIRE(mat->graphTextureIds.size() == 1);   // by UUID: the only binding a backend uploads again
    const HE::UUID texId = mat->graphTextureIds[0];
    // The corner pixel of the texture's FIRST row, which is the widget's bottom left.
    const auto corner = [&]() -> glm::ivec4
    {
        const TextureAsset* tex = cm.getTexture(texId);
        REQUIRE(tex != nullptr);
        return { tex->data[0], tex->data[1], tex->data[2], tex->data[3] };
    };
    {
        const TextureAsset* tex = cm.getTexture(texId);
        REQUIRE(tex != nullptr);
        CHECK(tex->width  == 240);   // twice the canvas
        CHECK(tex->height == 60);
        CHECK(tex->mipLevels > 1);
        CHECK(tex->srgb);
    }
    CHECK(corner() == glm::ivec4(255, 0, 0, 255));

    // The quad: the default quad mesh, bottom centre on position + offset.
    {
        const RenderObject* o = plateObject();
        REQUIRE(o != nullptr);
        CHECK(o->meshAssetId == HE::kDefaultQuadMeshId);
        CHECK_FALSE(o->castsShadow);
        CHECK(glm::length(glm::vec3(o->transform[0])) == doctest::Approx(2.0f));
        CHECK(glm::length(glm::vec3(o->transform[1])) == doctest::Approx(0.5f));
        CHECK(o->transform[3].x == doctest::Approx(0.0f));
        CHECK(o->transform[3].y == doctest::Approx(1.0f + 2.0f + 0.25f));
        CHECK(o->transform[3].z == doctest::Approx(-5.0f));
    }

    // Lit: the same texture on a lit, cut-out material (the G-buffer's kind, so
    // lights, shadows and reflections work on it), and the plate casts a shadow.
    {
        reg.get<WorldWidgetComponent>(npc).lit = true;
        HE::updateWorldWidgetPlates(world, cm, nullptr);
        const HE::UUID litId = reg.get<WorldWidgetComponent>(npc).plateMaterial;
        CHECK_FALSE(litId == matId);
        const MaterialAsset* litMat = cm.getMaterial(litId);
        REQUIRE(litMat != nullptr);
        CHECK(litMat->blendMode == static_cast<uint8_t>(HE::MatBlendMode::Masked));
        CHECK_FALSE(litMat->customShaderGBufGlsl.empty());
        REQUIRE(litMat->graphTextureIds.size() == 1);
        CHECK(litMat->graphTextureIds[0] == texId);
        const RenderObject* o = plateObject();
        REQUIRE(o != nullptr);
        CHECK(o->castsShadow);
        // What a traced ray gets for the whole board: the picture's mean colour,
        // told again when the picture changes.
        CHECK(litMat->approxBaseColor[0] > litMat->approxBaseColor[2] + 0.3f);
        REQUIRE(wm.setElementProp(id, fill, "Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 1.0f, 1.0f })));
        HE::updateWorldWidgetPlates(world, cm, nullptr);
        CHECK(reg.get<WorldWidgetComponent>(npc).plateMaterial == litId);
        const MaterialAsset* blue = cm.getMaterial(litId);
        REQUIRE(blue != nullptr);
        CHECK(blue->approxBaseColor[2] > blue->approxBaseColor[0] + 0.3f);
        CHECK(blue->graphTextureIds == std::vector<HE::UUID>{ texId });
        REQUIRE(wm.setElementProp(id, fill, "Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f })));
        HE::updateWorldWidgetPlates(world, cm, nullptr);
        reg.get<WorldWidgetComponent>(npc).lit = false;
        HE::updateWorldWidgetPlates(world, cm, nullptr);
        CHECK(reg.get<WorldWidgetComponent>(npc).plateMaterial == matId);
        CHECK_FALSE(plateObject()->castsShadow);
    }

    // Nothing changed: the same texture, not drawn again (the pixel a test wrote stays).
    const_cast<TextureAsset*>(cm.getTexture(texId))->data[1] = 77;
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK(reg.get<WorldWidgetComponent>(npc).plateMaterial == matId);
    CHECK(corner().g == 77);

    // The widget changes while it hangs there, and the texture follows.
    REQUIRE(wm.setElementProp(id, fill, "Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 1.0f, 1.0f })));
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK(reg.get<WorldWidgetComponent>(npc).plateMaterial == matId);
    CHECK(corner() == glm::ivec4(0, 0, 255, 255));

    // Hidden by its own script (World Widget Of -> Hide Widget): no quad; shown again, it is back.
    wm.hideWidget(id);
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK(plateObject() == nullptr);
    wm.showWidget(id);
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK(plateObject() != nullptr);

    // Too far or switched off: no quad, and back again. The camera of an empty scene is at the origin.
    WorldWidgetComponent& edit = reg.get<WorldWidgetComponent>(npc);
    edit.maxDistance = 2.0f;
    CHECK(plateObject() == nullptr);
    edit.maxDistance = 50.0f;
    CHECK(plateObject() != nullptr);
    edit.visible = false;
    CHECK(plateObject() == nullptr);

    // It survives the scene file, without the live instance or its plate.
    SceneSerializer ser;
    const Entity copy = world.createEntity("Copy");
    REQUIRE(ser.applyEntityComponents(world, copy, ser.serializeEntityComponents(world, npc)));
    {
        const WorldWidgetComponent& read = reg.get<WorldWidgetComponent>(copy);
        CHECK(read.widgetAsset == asset);
        CHECK(read.visible == false);
        CHECK(read.maxDistance == 50.0f);
        CHECK(read.pixelsPerMetre == 60.0f);
        CHECK_FALSE(read.faceCamera);
        CHECK(read.widgetId == 0);
        CHECK(read.plateMaterial == HE::UUID{});
    }
    world.destroyEntity(copy);

    // The entity goes and takes the widget with it; a screen widget stays.
    const int hud = wm.createWidget(cm, asset);
    world.destroyEntity(npc);
    HE::syncWorldWidgets(world, cm);
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK_FALSE(wm.isAlive(id));
    CHECK(wm.isAlive(hud));

    // The next plate takes over the texture the last one left: a game that
    // spawns and despawns name plates does not pile up textures.
    const Entity next = world.createEntity("Next");
    reg.emplace_or_replace<TransformComponent>(next, TransformComponent{});
    WorldWidgetComponent again;
    again.widgetAsset = asset;
    reg.emplace<WorldWidgetComponent>(next, again);
    HE::syncWorldWidgets(world, cm);
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    CHECK(reg.get<WorldWidgetComponent>(next).plateMaterial == matId);
    CHECK(corner() == glm::ivec4(255, 0, 0, 255));   // …showing ITS widget, the asset's red
}

TEST_CASE("World widgets: the mouse works the widget on a plate, through the camera")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    // 200 x 100 pixels: a checkbox on the left half, a slider on the right.
    HE::UIWidgetTree t;
    t.canvasWidth = 200.0f; t.canvasHeight = 100.0f;
    const auto place = [&](int id, float x)
    {
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = 0.0f; e.sizeX = 100.0f; e.sizeY = 100.0f;
    };
    const int cb = t.add(HE::UIWidgetType::CheckBox);
    t.find(cb)->setProp("Label", HE::UIPropValue::ofString(""));
    place(cb, 0.0f);
    const int sl = t.add(HE::UIWidgetType::Slider);
    t.find(sl)->setProp("Value", HE::UIPropValue::ofFloat(0.0f));
    place(sl, 100.0f);
    registerWidget(cm, t);

    HorizonWorld world;
    auto& reg = world.registry();
    WidgetManager& wm = world.widgets();
    const Entity sign = world.createEntity("Sign");
    TransformComponent at;
    at.position = { 0.0f, 0.0f, -5.0f };
    reg.emplace_or_replace<TransformComponent>(sign, at);
    WorldWidgetComponent ww;
    ww.widgetAsset    = "mem://w.hasset";
    ww.offset         = glm::vec3(0.0f, -0.5f, 0.0f);   // the plate's centre on the entity
    ww.pixelsPerMetre = 100.0f;                          // 2 m x 1 m
    ww.maxDistance    = 0.0f;
    ww.faceCamera     = false;
    reg.emplace<WorldWidgetComponent>(sign, ww);
    HE::syncWorldWidgets(world, cm);
    HE::updateWorldWidgetPlates(world, cm, nullptr);
    const int id = reg.get<WorldWidgetComponent>(sign).widgetId;
    REQUIRE(id != 0);
    REQUIRE(wm.tree(id) != nullptr);
    // Asked afresh each time: making another widget moves the instances.
    const auto checked = [&] { return wm.tree(id)->find(cb)->getProp("Checked").b; };
    const auto value   = [&] { return wm.tree(id)->find(sl)->getProp("Value").f; };

    // At the origin looking down -Z, 90 degrees over a 400 x 400 window: five
    // metres away one metre is 40 pixels, so the plate is x 160…240, y 180…220.
    const glm::mat4 view = glm::mat4(1.0f);
    const glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 100.0f);
    const auto point = [&](const PhysicsWorld* phys, float x, float y, bool down)
    {
        return HE::processPointerWithWorldWidgets(world, phys, view, proj, 400.0f, 400.0f, x, y, down, true);
    };
    const auto click = [&](const PhysicsWorld* phys, float x, float y)
    {
        point(phys, x, y, true);
        point(phys, x, y, false);
    };

    // Beside the plate nothing is hit; on it, the checkbox is, and it lights up
    // on the plate (its picture changes) until the mouse leaves again.
    const auto picture = [&]
    {
        std::vector<UIRenderObject> quads;
        wm.extract(WidgetManager::worldWindowOf(id), 200.0f, 100.0f, quads);
        return quads;
    };
    CHECK_FALSE(point(nullptr, 100.0f, 100.0f, false));
    const std::vector<UIRenderObject> idle = picture();
    CHECK(point(nullptr, 180.0f, 200.0f, false));
    CHECK(picture() != idle);
    CHECK_FALSE(point(nullptr, 100.0f, 100.0f, false));
    CHECK(picture() == idle);
    // A captured mouse (no pointer at all) lets go of it as well.
    CHECK(point(nullptr, 180.0f, 200.0f, false));
    CHECK_FALSE(HE::processPointerWithWorldWidgets(world, nullptr, view, proj, 400.0f, 400.0f,
                                                   180.0f, 200.0f, false, /*valid=*/false));
    CHECK(picture() == idle);
    CHECK(point(nullptr, 180.0f, 200.0f, false));
    click(nullptr, 180.0f, 200.0f);
    CHECK(checked());
    click(nullptr, 100.0f, 100.0f);   // a click into the air changes nothing
    CHECK(checked());

    // The slider: pressed an eighth along, dragged far off the plate (it keeps
    // following and stops at its end), and back to its middle.
    point(nullptr, 205.0f, 200.0f, true);
    CHECK(value() == doctest::Approx(0.125f));
    point(nullptr, 300.0f, 200.0f, true);
    CHECK(value() == doctest::Approx(1.0f));
    point(nullptr, 220.0f, 200.0f, true);
    CHECK(value() == doctest::Approx(0.5f));
    point(nullptr, 220.0f, 200.0f, false);

    // The entity moves and the pointer follows the plate, not where it was.
    {
        TransformComponent& tr = reg.get<TransformComponent>(sign);
        tr.position = { 1.0f, 0.0f, -5.0f };
        click(nullptr, 180.0f + 40.0f, 200.0f);   // the checkbox moved a metre = 40 pixels
        CHECK_FALSE(checked());
        tr.position = { 0.0f, 0.0f, -5.0f };
    }

    // A widget on the screen is drawn over the world and takes the mouse first.
    {
        HE::UIWidgetTree hudTree;
        const int hudBox = hudTree.add(HE::UIWidgetType::CheckBox);
        hudTree.find(hudBox)->setProp("Label", HE::UIPropValue::ofString(""));
        HE::uiSetAnchorPreset(*hudTree.find(hudBox), HE::kUIAnchorFill);
        registerWidget(cm, hudTree, nullptr, "mem://hud.hasset");
        const int hud = createShown(wm, cm, "mem://hud.hasset");
        REQUIRE(hud != 0);
        click(nullptr, 180.0f, 200.0f);
        CHECK(wm.tree(hud)->find(hudBox)->getProp("Checked").b);
        CHECK_FALSE(checked());

        // The same point as a CROSSHAIR (a game holding the mouse captive):
        // it aims at the plate and the widget on the screen has no pointer.
        const auto aim = [&](float x, float y, bool down)
        {
            return HE::processPointerWithWorldWidgets(world, nullptr, view, proj, 400.0f, 400.0f, x, y, down,
                                                      true, false, /*worldOnly=*/true);
        };
        std::vector<UIRenderObject> hudIdle;
        point(nullptr, -10.0f, -10.0f, false);
        wm.extract(0u, 400.0f, 400.0f, hudIdle);
        CHECK(aim(180.0f, 200.0f, false));
        std::vector<UIRenderObject> hudAimed;
        wm.extract(0u, 400.0f, 400.0f, hudAimed);
        CHECK(hudAimed == hudIdle);                       // no hover on the screen
        aim(180.0f, 200.0f, true);
        aim(180.0f, 200.0f, false);
        CHECK(checked());
        CHECK(wm.tree(hud)->find(hudBox)->getProp("Checked").b);   // as the cursor left it
        CHECK_FALSE(aim(100.0f, 100.0f, false));          // into the air: on nothing
        // A dialog up: the crosshair presses nothing behind it.
        wm.showModal(hud);
        aim(180.0f, 200.0f, true);
        aim(180.0f, 200.0f, false);
        CHECK(checked());
        CHECK(wm.tree(hud)->find(hudBox)->getProp("Checked").b);
        wm.destroyWidget(hud);
        // …but a layer on the SIGN is the sign's own (an open dropdown there
        // has to be pickable): the crosshair still works it.
        wm.showModal(id);
        aim(180.0f, 200.0f, true);                        // back to unticked for what follows
        aim(180.0f, 200.0f, false);
        CHECK_FALSE(checked());
        wm.closeTopLayer();
        wm.showWidget(id);

        // A plate that only SHOWS something (a name plate, a health bar) is
        // not "the UI has the pointer": the game keeps its fire button while
        // the crosshair is on it.
        HE::UIWidgetTree barTree;
        barTree.canvasWidth = 200.0f; barTree.canvasHeight = 100.0f;
        HE::uiSetAnchorPreset(*barTree.find(barTree.add(HE::UIWidgetType::Panel)), HE::kUIAnchorFill);
        HE::uiSetAnchorPreset(*barTree.find(barTree.add(HE::UIWidgetType::ProgressBar)), HE::kUIAnchorFill);
        registerWidget(cm, barTree, nullptr, "mem://bar.hasset");
        const Entity foe = world.createEntity("Foe");
        TransformComponent ft; ft.position = { 0.0f, 2.5f, -5.0f };   // its plate: x 160…240, y 80…120
        reg.emplace_or_replace<TransformComponent>(foe, ft);
        WorldWidgetComponent bar = ww;
        bar.widgetAsset = "mem://bar.hasset";
        reg.emplace<WorldWidgetComponent>(foe, bar);
        HE::syncWorldWidgets(world, cm);
        HE::updateWorldWidgetPlates(world, cm, nullptr);
        REQUIRE(reg.get<WorldWidgetComponent>(foe).widgetId != 0);
        CHECK_FALSE(aim(200.0f, 100.0f, false));
        CHECK_FALSE(aim(200.0f, 100.0f, true));
        aim(200.0f, 100.0f, false);
        world.destroyEntity(foe);
        HE::syncWorldWidgets(world, cm);
    }

    // A wall in front of the left half shields the checkbox and not the slider.
    {
        const Entity wall = world.createEntity("Wall");
        TransformComponent wt; wt.position = { -0.8f, 0.0f, -3.0f };
        world.addComponent(wall, wt);
        RigidBodyComponent rb; rb.type = RigidBodyType::Static;
        world.addComponent(wall, rb);
        ColliderComponent col;
        col.shape = ColliderShape::Box;
        col.halfExtents = { 0.7f, 2.0f, 0.1f };   // x -1.5 … -0.1, three metres away
        world.addComponent(wall, col);
        // …and a trigger across the whole plate ("Press E" zone) blocks nothing.
        const Entity zone = world.createEntity("Zone");
        TransformComponent zt; zt.position = { 0.0f, 0.0f, -4.0f };
        world.addComponent(zone, zt);
        world.addComponent(zone, rb);
        ColliderComponent trig = col;
        trig.halfExtents = { 3.0f, 3.0f, 0.2f };
        trig.isTrigger   = true;
        world.addComponent(zone, trig);
        PhysicsWorld phys;
        phys.initialize(world);
        // Three metres away a metre is 66.7 pixels: -0.5 m on the plate is seen
        // through x = 180, which at the wall's distance is -0.3 m, inside it.
        CHECK_FALSE(point(&phys, 180.0f, 200.0f, false));
        click(&phys, 180.0f, 200.0f);
        CHECK_FALSE(checked());
        point(&phys, 220.0f, 200.0f, true);
        CHECK(value() == doctest::Approx(0.5f));
        point(&phys, 230.0f, 200.0f, true);
        CHECK(value() == doctest::Approx(0.75f));
        point(&phys, 230.0f, 200.0f, false);
    }

    // What the game and the editor call: the same, with the camera the picture
    // is drawn with. A scene camera at the origin looks down -Z at the plate's
    // checkbox half, which is moved onto the view axis so no lens matters.
    {
        const Entity camera = world.createEntity("Camera");
        reg.emplace_or_replace<TransformComponent>(camera, TransformComponent{});
        CameraComponent cam; cam.isMain = true;
        reg.emplace_or_replace<CameraComponent>(camera, cam);
        reg.get<TransformComponent>(sign).position = { 0.5f, 0.0f, -5.0f };
        const bool before = checked();
        CHECK(HE::processWorldWidgetPointer(world, nullptr, nullptr, 800.0f, 400.0f, 400.0f, 200.0f, false, true));
        HE::processWorldWidgetPointer(world, nullptr, nullptr, 800.0f, 400.0f, 400.0f, 200.0f, true, true);
        HE::processWorldWidgetPointer(world, nullptr, nullptr, 800.0f, 400.0f, 400.0f, 200.0f, false, true);
        CHECK(checked() != before);
        // The corner of the window looks past it.
        CHECK_FALSE(HE::processWorldWidgetPointer(world, nullptr, nullptr, 800.0f, 400.0f, 5.0f, 5.0f, false, true));
        reg.get<TransformComponent>(sign).position = { 0.0f, 0.0f, -5.0f };
        world.destroyEntity(camera);
    }

    // A click on a box moves no focus, on a plate as on the screen. Focus that
    // does get there (a clicked text field, a script) stays while the plate is shown…
    click(nullptr, 180.0f, 200.0f);
    CHECK(wm.focusedWidget() == 0);
    REQUIRE(wm.setFocus(id, cb));
    point(nullptr, 100.0f, 100.0f, false);
    CHECK(wm.focusedWidget() == id);
    // …and a plate that is switched off gives it up, and takes nothing.
    reg.get<WorldWidgetComponent>(sign).visible = false;
    point(nullptr, 100.0f, 100.0f, false);
    CHECK(wm.focusedWidget() == 0);
    CHECK_FALSE(point(nullptr, 180.0f, 200.0f, false));
}

TEST_CASE("Toast: messages fade in, stack and go on their own; a click passes through; none of it is saved")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto add = [&](HE::UIWidgetType type, const char* name)
    {
        const int id = t.add(type);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
        e.name = name;
        return id;
    };
    const int check = add(HE::UIWidgetType::CheckBox, "check");
    const int toast = add(HE::UIWidgetType::Toast, "toast");      // on top of the checkbox
    t.find(toast)->setProp("Back Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
    t.find(toast)->setProp("Duration", HE::UIPropValue::ofFloat(1.0f));
    t.find(toast)->setProp("Fade", HE::UIPropValue::ofFloat(0.5f));
    t.find(toast)->setProp("Spacing", HE::UIPropValue::ofFloat(10.0f));
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto rows = [&]
    {
        std::vector<UIRenderObject> out, r;
        wm.extract(400.0f, 400.0f, out);
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.color.r == 1.0f && o.color.g == 0.0f && o.color.b == 0.0f) r.push_back(o);
        std::sort(r.begin(), r.end(), [](const UIRenderObject& a, const UIRenderObject& b)
                  { return a.position.y < b.position.y; });
        return r;
    };

    // Nothing there, and nothing keeping the application awake.
    CHECK(rows().empty());
    CHECK_FALSE(wm.isAnimating());
    CHECK_FALSE(wm.showToast(id, "nope", "x"));
    CHECK_FALSE(wm.showToast(id, "check", "x"));      // not a Toast
    CHECK(rows().empty());

    // Showing one asks for frames by itself: no input follows in this test.
    wm.consumeVisualDirty();
    REQUIRE(wm.showToast(id, "toast", "Saved"));
    CHECK(wm.consumeVisualDirty());
    CHECK(wm.isAnimating());
    wm.tick(0.25f);                                   // half way in
    {
        const auto r = rows();
        REQUIRE(r.size() == 1);
        CHECK(r[0].color.a == doctest::Approx(0.5f));
        CHECK(r[0].position.y == doctest::Approx(0.0f));
        CHECK(r[0].size.x == doctest::Approx(200.0f));
    }
    wm.tick(0.5f);
    CHECK(rows()[0].color.a == doctest::Approx(1.0f));

    // A second one takes the place; the first moves a row (its height + Spacing) on.
    REQUIRE(wm.showToast(id, "toast", "Second"));
    wm.tick(0.5f);
    {
        const auto r = rows();
        REQUIRE(r.size() == 2);
        CHECK(r[0].position.y == doctest::Approx(0.0f));
        CHECK(r[1].position.y == doctest::Approx(50.0f));
    }

    // What is under a message stays usable.
    clickAt(wm, 10.0f, 20.0f);
    CHECK(wm.tree(id)->find(check)->getProp("Checked").b);

    // The messages are not part of the element: it saves what it was authored as.
    nlohmann::json authored, live;
    t.find(toast)->writeJson(authored);
    wm.tree(id)->find(toast)->writeJson(live);
    CHECK(authored == live);

    // Left alone they go, and then nothing asks for frames any more.
    int ticks = 0;
    while (wm.isAnimating() && ticks < 100) { wm.tick(0.1f); ++ticks; }
    CHECK(ticks < 100);
    CHECK(rows().empty());

    // A message shown on a widget that is then hidden runs out all the same:
    // it is not waiting there when the widget comes back.
    REQUIRE(wm.showToast(id, "toast", "Unseen"));
    wm.hideWidget(id);
    wm.tick(5.0f);
    wm.showWidget(id);
    CHECK(rows().empty());
    CHECK_FALSE(wm.isAnimating());

    // Stack Up stacks the other way, and Max Count drops the oldest at once.
    const HE::UIElement& liveToast = *wm.tree(id)->find(toast);
    REQUIRE(wm.setElementProp(id, toast, "Stack Up", HE::UIPropValue::ofBool(true)));
    REQUIRE(wm.setElementProp(id, toast, "Max Count", HE::UIPropValue::ofInt(2)));
    for (const char* s : { "a", "b", "c" }) REQUIRE(wm.showToast(id, "toast", s));
    wm.tick(0.5f);
    {
        const auto r = rows();
        REQUIRE(r.size() == 2);
        CHECK(r[0].position.y == doctest::Approx(-50.0f));
        CHECK(r[1].position.y == doctest::Approx(0.0f));
    }
    const auto& shown = static_cast<const HE::UIToast&>(liveToast).shown;
    REQUIRE(shown.size() == 2);
    CHECK(shown[0].text == "b");
    CHECK(shown[1].text == "c");

    // The round trip keeps every authored property.
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.find(toast)->getProp("Duration").f == doctest::Approx(1.0f));
    CHECK(back.find(toast)->getProp("Fade").f == doctest::Approx(0.5f));
}

TEST_CASE("Carousel: its children are pages, turned by the arrows, the dots, a swipe and the pad")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());
    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 300.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int car = t.add(HE::UIWidgetType::Carousel);
    { HE::UIElement& e = *t.find(car);
      HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.sizeX = 400.0f; e.sizeY = 300.0f; }
    const glm::vec4 red(1.0f, 0.0f, 0.0f, 1.0f);
    t.find(car)->setProp("Active Dot Color", HE::UIPropValue::ofColor(red));
    // Three pages, a checkbox filling each: same coordinates, so only the page
    // showing can tell them apart, and a click on the page leaves a mark.
    int pages[3] = {}, checks[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        pages[i] = t.add(HE::UIWidgetType::Panel);
        t.find(pages[i])->parentId = car;
        checks[i] = t.add(HE::UIWidgetType::CheckBox);
        HE::UIElement& c = *t.find(checks[i]);
        c.parentId = pages[i];
        c.setProp("AutoSize", HE::UIPropValue::ofBool(false));
        HE::uiSetAnchorPreset(c, HE::kUIAnchorFill);
        HE::uiSetAnchorInsetsX(c, 0.0f, 0.0f);
        HE::uiSetAnchorInsetsY(c, 0.0f, 0.0f);
    }
    // Unset switches save nothing, and the page comes back.
    {
        nlohmann::json j; t.find(car)->writeJson(j);
        CHECK_FALSE(j.contains("wrap"));
        CHECK_FALSE(j.contains("arrows"));
        CHECK_FALSE(j.contains("dots"));
    }
    // The carousel's graph hears a turn: On Value Changed writes into a label.
    const int label = t.add(HE::UIWidgetType::Text);
    t.find(label)->setProp("Text", HE::UIPropValue::ofString(""));
    t.find(label)->hitTestable = false;
    HorizonCode::Graph g;
    {
        HorizonCode::Node ev; ev.type = NodeType::Event; ev.s = "OnValueChanged"; ev.elem = car;
        const int evId = g.addNode(ev);
        HorizonCode::Node lit; lit.type = NodeType::ConstString; lit.s = "TURNED";
        const int litId = g.addNode(lit);
        HorizonCode::Node set; set.type = NodeType::SetProperty; set.elem = label;
        set.s = "Text"; set.propType = PinType::String;
        const int setId = g.addNode(set);
        g.connect(evId, 0, setId, 0);
        g.connect(litId, 0, setId, 2);
    }
    registerWidget(cm, t, &g);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    auto page    = [&]{ return wm.tree(id)->find(car)->getProp("Page").i; };
    auto checked = [&](int i){ return wm.tree(id)->find(checks[i])->getProp("Checked").b; };
    auto shown   = [&](int i){ return HE::uiElementEffectiveVisible(*wm.tree(id), *wm.tree(id)->find(checks[i])); };
    auto move    = [&](float x, float y, bool down){ wm.processPointer(400.0f, 300.0f, x, y, down, true); };
    auto click   = [&](float x, float y){ move(x, y, true); move(x, y, false); };
    auto activeDotX = [&]
    {
        std::vector<UIRenderObject> out;
        wm.extract(400.0f, 300.0f, out);
        for (const UIRenderObject& o : out) if (o.type == 0 && o.color == red) return o.position.x;
        return -1.0f;
    };

    // The page is what the arrows (36 a side) and the dot row (20) leave.
    {
        const HE::UIWidgetRect r = HE::uiElementRect(*wm.tree(id), *wm.tree(id)->find(pages[0]));
        CHECK(r.x == doctest::Approx(36.0f));
        CHECK(r.y == doctest::Approx(0.0f));
        CHECK(r.w == doctest::Approx(328.0f));
        CHECK(r.h == doctest::Approx(280.0f));
    }
    CHECK(page() == 0);
    CHECK(shown(0)); CHECK_FALSE(shown(1)); CHECK_FALSE(shown(2));
    CHECK(activeDotX() == doctest::Approx(180.0f));      // three dots of 8, 8 apart, centred

    // The arrows. At the first page the left one does nothing without Wrap.
    click(18.0f, 100.0f);
    CHECK(page() == 0);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s.empty());   // nothing turned, nothing said
    click(382.0f, 100.0f);
    CHECK(page() == 1);
    CHECK(wm.tree(id)->find(label)->getProp("Text").s == "TURNED");
    CHECK(shown(1)); CHECK_FALSE(shown(0));
    CHECK(activeDotX() == doctest::Approx(196.0f));
    // A plain click on the page is the page's: it reaches what is on it.
    click(200.0f, 100.0f);
    CHECK(checked(1)); CHECK_FALSE(checked(0));
    CHECK(page() == 1);

    // A dot goes straight to its page.
    click(216.0f, 290.0f);
    CHECK(page() == 2);
    click(382.0f, 100.0f);                               // the last page: no further
    CHECK(page() == 2);
    REQUIRE(wm.setElementProp(id, car, "Wrap", HE::UIPropValue::ofBool(true)));
    click(382.0f, 100.0f);
    CHECK(page() == 0);
    click(18.0f, 100.0f);
    CHECK(page() == 2);
    REQUIRE(wm.setElementProp(id, car, "Wrap", HE::UIPropValue::ofBool(false)));
    click(184.0f, 290.0f);
    CHECK(page() == 0);

    // A swipe: pressed on the page, let go well to the left. The next page
    // comes, and what was under the finger is not clicked.
    move(300.0f, 100.0f, true); move(200.0f, 100.0f, true); move(100.0f, 100.0f, false);
    CHECK(page() == 1);
    CHECK_FALSE(checked(0));
    CHECK(checked(1));                                   // still from the click above, not toggled
    move(100.0f, 100.0f, true); move(300.0f, 100.0f, false);   // and back
    CHECK(page() == 0);
    // A press that barely moved is a click, not a swipe.
    move(200.0f, 100.0f, true); move(210.0f, 100.0f, false);
    CHECK(page() == 0);
    CHECK(checked(0));

    // Keys and gamepad: Right from the last thing on the page turns it, and
    // the focus goes with it. At the last page it has nowhere to go.
    using Nav = WidgetManager::NavDir;
    REQUIRE(wm.setFocus(id, checks[0]));
    CHECK(wm.navigate(Nav::Right, 400.0f, 300.0f));
    CHECK(page() == 1);
    CHECK(wm.focusedElement() == checks[1]);
    CHECK(wm.navigate(Nav::Right, 400.0f, 300.0f));
    CHECK(page() == 2);
    CHECK(wm.focusedElement() == checks[2]);
    CHECK_FALSE(wm.navigate(Nav::Right, 400.0f, 300.0f));
    CHECK(page() == 2);
    CHECK(wm.navigate(Nav::Left, 400.0f, 300.0f));
    CHECK(page() == 1);

    // A page turned by the mouse does not leave the focus on the page that went.
    CHECK(wm.focusedElement() == checks[1]);
    click(184.0f, 290.0f);
    CHECK(page() == 0);
    CHECK(wm.focusedElement() != checks[1]);

    // The round trip.
    t.find(car)->setProp("Page", HE::UIPropValue::ofInt(2));
    t.find(car)->setProp("Wrap", HE::UIPropValue::ofBool(true));
    t.find(car)->setProp("Show Arrows", HE::UIPropValue::ofBool(false));
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    CHECK(back.find(car)->type() == HE::UIWidgetType::Carousel);
    CHECK(back.find(car)->getProp("Page").i == 2);
    CHECK(back.find(car)->getProp("Wrap").b);
    CHECK_FALSE(back.find(car)->getProp("Show Arrows").b);
    CHECK(back.find(car)->getProp("Show Dots").b);
    // Without arrows the page is as wide as the carousel.
    CHECK(HE::uiElementRect(back, *back.find(pages[0])).w == doctest::Approx(400.0f));

    // A canvas stretched twice as wide as it is high. The arrows are drawn
    // from the vertical scale (36 pixels, not 72), so the page has to begin
    // exactly where the arrow column ends, and a press on the drawn arrow turns.
    t.scaleMode = HE::UICanvasScaleMode::Stretch;
    t.find(car)->setProp("Page", HE::UIPropValue::ofInt(0));
    t.find(car)->setProp("Wrap", HE::UIPropValue::ofBool(false));
    t.find(car)->setProp("Show Arrows", HE::UIPropValue::ofBool(true));
    const glm::vec4 green(0.0f, 1.0f, 0.0f, 1.0f);
    t.find(pages[0])->setProp("Color", HE::UIPropValue::ofColor(green));
    registerWidget(cm, t, nullptr, "mem://stretched.hasset");
    WidgetManager wide;
    const int sid = createShown(wide, cm, "mem://stretched.hasset");
    REQUIRE(sid != 0);
    {
        std::vector<UIRenderObject> out;
        wide.extract(800.0f, 300.0f, out);
        const UIRenderObject* pageQuad = nullptr;
        for (const UIRenderObject& o : out) if (o.type == 0 && o.color == green) { pageQuad = &o; break; }
        REQUIRE(pageQuad);
        CHECK(pageQuad->position.x == doctest::Approx(36.0f));
        CHECK(pageQuad->size.x == doctest::Approx(728.0f));
    }
    auto widePage = [&]{ return wide.tree(sid)->find(car)->getProp("Page").i; };
    wide.processPointer(800.0f, 300.0f, 50.0f, 100.0f, true, true);    // on the page, not an arrow
    wide.processPointer(800.0f, 300.0f, 50.0f, 100.0f, false, true);
    CHECK(widePage() == 0);
    wide.processPointer(800.0f, 300.0f, 780.0f, 100.0f, true, true);   // the drawn right arrow
    wide.processPointer(800.0f, 300.0f, 780.0f, 100.0f, false, true);
    CHECK(widePage() == 1);
}

TEST_CASE("Material parameters on an element: applied when the widget is created, the material itself untouched")
{
    TempWidgetDir dir;
    ContentManager cm(dir.path.string());

    // A material with two parameters. No graph: the shader text only has to be
    // the same on the instance, which is what "one pipeline" means.
    const char* matPath = "mem://mats/ui-glow.hasset";
    MaterialAsset master;
    master.type = HE::AssetType::Material;
    master.name = "UI Glow";
    master.path = matPath;
    master.customShaderFragGlsl = "// shader";
    master.graphParamNames = { "Glow", "Speed" };
    master.shaderParamData = { 0.1f, 0.2f, 0.3f, 0.4f,   5.0f, 0.0f, 0.0f, 0.0f };
    const HE::UUID masterId = cm.registerMaterial(std::move(master));

    HE::UIWidgetTree t;
    t.canvasWidth = 400.0f; t.canvasHeight = 400.0f;
    t.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    auto panel = [&](float y)
    {
        const int id = t.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 0.0f; e.posY = y; e.sizeX = 100.0f; e.sizeY = 50.0f;
        e.material = matPath;
        return id;
    };
    const int plain = panel(0.0f), a = panel(100.0f), b = panel(200.0f), c = panel(300.0f);
    t.find(a)->materialParams = { { "Glow", { 1.0f, 2.0f, 3.0f, 4.0f } } };
    t.find(b)->materialParams = { { "Glow", { 1.0f, 2.0f, 3.0f, 4.0f } } };
    // A different value, and a name the material does not have: carried, ignored.
    t.find(c)->materialParams = { { "Glow", { 9.0f, 0.0f, 0.0f, 0.0f } }, { "Nope", { 7.0f, 0.0f, 0.0f, 0.0f } } };

    // Saved with the widget; nothing is written for an element that has none.
    HE::UIWidgetTree back;
    REQUIRE(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(t), back));
    REQUIRE(back.find(a)->materialParams.size() == 1);
    CHECK(back.find(a)->materialParams[0].name == "Glow");
    CHECK(back.find(a)->materialParams[0].value[2] == doctest::Approx(3.0f));
    CHECK(back.find(c)->materialParams.size() == 2);
    CHECK(back.find(plain)->materialParams.empty());
    {
        HE::UIWidgetTree bare;
        bare.add(HE::UIWidgetType::Panel);
        CHECK(HE::uiWidgetTreeToJson(bare).find("materialParams") == std::string::npos);
    }
    registerWidget(cm, t);

    WidgetManager wm;
    const int id = createShown(wm, cm, "mem://w.hasset");
    REQUIRE(id != 0);
    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 400.0f, out);
    auto materialAt = [&](float y)
    {
        for (const UIRenderObject& o : out)
            if (o.type == 0 && o.position.y == doctest::Approx(y) && o.materialAssetId != HE::UUID{})
                return o.materialAssetId;
        return HE::UUID{};
    };
    const HE::UUID mPlain = materialAt(0.0f), mA = materialAt(100.0f),
                   mB = materialAt(200.0f), mC = materialAt(300.0f);
    // No values of its own: the material itself. With values: an instance, one
    // per distinct set, shared by the elements that say the same.
    CHECK(mPlain == masterId);
    REQUIRE(mA != HE::UUID{});
    CHECK(mA != masterId);
    CHECK(mA == mB);
    CHECK(mC != masterId);
    CHECK(mC != mA);

    float v[4] = {};
    REQUIRE(cm.getMaterialParam(mA, "Glow", v));
    CHECK(v[0] == doctest::Approx(1.0f)); CHECK(v[3] == doctest::Approx(4.0f));
    REQUIRE(cm.getMaterialParam(mA, "Speed", v));           // not set on the element: the material's
    CHECK(v[0] == doctest::Approx(5.0f));
    REQUIRE(cm.getMaterialParam(mC, "Glow", v));
    CHECK(v[0] == doctest::Approx(9.0f));
    REQUIRE(cm.getMaterialParam(masterId, "Glow", v));      // the asset is as it was
    CHECK(v[0] == doctest::Approx(0.1f));
    CHECK(cm.getMaterial(mA)->customShaderFragGlsl == cm.getMaterial(masterId)->customShaderFragGlsl);

    // A script sets parameters on the material while the game runs: what the
    // element did not set follows with the next tick (nobody syncs by hand),
    // what it set stays.
    const float speed[4] = { 8.0f, 0.0f, 0.0f, 0.0f }, glow[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
    REQUIRE(cm.setMaterialParam(masterId, "Speed", speed, 4));
    REQUIRE(cm.setMaterialParam(masterId, "Glow", glow, 4));
    wm.tick(0.016f);
    REQUIRE(cm.getMaterialParam(mA, "Speed", v));
    CHECK(v[0] == doctest::Approx(8.0f));
    REQUIRE(cm.getMaterialParam(mA, "Glow", v));
    CHECK(v[0] == doctest::Approx(1.0f));

    // An element being EDITED (the designer's ownKey): one instance of its own,
    // rewritten as the value is dragged, so a hundred steps leave no hundred
    // materials behind; released by its key, and made again when asked for.
    {
        HE::UIPanel e;
        e.material = matPath;
        const std::string key = "UI/Doc.hasset#7";
        const size_t before = cm.enumerateIds().size();
        HE::UUID own{};
        for (int step = 1; step <= 100; ++step)
        {
            e.materialParams = { { "Glow", { static_cast<float>(step), 0.0f, 0.0f, 0.0f } } };
            const HE::UUID id = WidgetManager::resolveElementAssets(cm, e, &key);
            REQUIRE(id != HE::UUID{});
            if (step == 1) own = id;
            CHECK(id == own);
        }
        CHECK(cm.enumerateIds().size() == before + 1);
        CHECK(own != mA);
        REQUIRE(cm.getMaterialParam(own, "Glow", v));
        CHECK(v[0] == doctest::Approx(100.0f));
        // Another parameter instead: the first one is the material's again.
        e.materialParams = { { "Speed", { 2.0f, 0.0f, 0.0f, 0.0f } } };
        CHECK(WidgetManager::resolveElementAssets(cm, e, &key) == own);
        REQUIRE(cm.getMaterialParam(own, "Glow", v));
        CHECK(v[0] == doctest::Approx(0.5f));
        REQUIRE(cm.getMaterialParam(own, "Speed", v));
        CHECK(v[0] == doctest::Approx(2.0f));
        // The shared instance of the running widget is untouched by all this.
        REQUIRE(cm.getMaterialParam(mA, "Glow", v));
        CHECK(v[0] == doctest::Approx(1.0f));

        WidgetManager::releaseOwnMaterials(cm, "UI/Doc.hasset#");
        CHECK(cm.enumerateIds().size() == before);
        CHECK(cm.getMaterial(own) == nullptr);
        const HE::UUID again = WidgetManager::resolveElementAssets(cm, e, &key);
        REQUIRE(cm.getMaterial(again) != nullptr);
        REQUIRE(cm.getMaterialParam(again, "Speed", v));
        CHECK(v[0] == doctest::Approx(2.0f));
        WidgetManager::releaseOwnMaterials(cm, "UI/Doc.hasset#");

        // The same for the state-effect material: one per element, however
        // many values it went through.
        HE::UIPanel fx;
        const size_t beforeFx = cm.enumerateIds().size();
        HE::UUID ownFx{};
        for (int step = 1; step <= 5; ++step)
        {
            fx.stateEffects[1].glow.a = 0.1f * static_cast<float>(step);
            const HE::UUID id = WidgetManager::resolveElementAssets(cm, fx, &key);
            if (step == 1) { REQUIRE(id != HE::UUID{}); ownFx = id; }
            CHECK(id == ownFx);
        }
        CHECK(cm.enumerateIds().size() == beforeFx + 1);
        WidgetManager::releaseOwnMaterials(cm, "UI/Doc.hasset#");
        CHECK(cm.enumerateIds().size() == beforeFx);
    }
}

TEST_CASE("Wrap in a container: nothing moves on screen, the container takes the first one's place")
{
    HE::UIWidgetTree t;
    t.canvasWidth = 800.0f; t.canvasHeight = 600.0f;
    const int host = t.add(HE::UIWidgetType::Panel);
    { HE::UIElement& e = *t.find(host); HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
      e.posX = 100.0f; e.posY = 50.0f; e.sizeX = 500.0f; e.sizeY = 400.0f; }
    // Three children with three different anchors, so "kept where it was" is
    // not an accident of all of them being top-left boxes.
    auto child = [&](int preset, float x, float y, float w, float h)
    {
        const int id = t.add(HE::UIWidgetType::Image);
        REQUIRE(t.moveElement(id, host, 0));
        HE::UIElement& e = *t.find(id);
        HE::uiSetAnchorPreset(e, preset);
        e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
        return id;
    };
    const int a = child(0, 20.0f, 20.0f, 100.0f, 40.0f);
    const int b = child(5, 0.0f, 0.0f, 80.0f, 80.0f);     // middle centre, default pivot
    const int c = child(10, -30.0f, -30.0f, 60.0f, 30.0f); // bottom right
    const int outside = t.add(HE::UIWidgetType::Text);     // another parent: the canvas

    const HE::UIWidgetRect ra = HE::uiElementRect(t, *t.find(a)), rb = HE::uiElementRect(t, *t.find(b)),
                           rc = HE::uiElementRect(t, *t.find(c));
    auto same = [](const HE::UIWidgetRect& x, const HE::UIWidgetRect& y)
    {
        return x.x == doctest::Approx(y.x) && x.y == doctest::Approx(y.y)
            && x.w == doctest::Approx(y.w) && x.h == doctest::Approx(y.h);
    };

    // Refused, and the tree as it was: two parents, and a type that takes no children.
    const std::size_t before = t.elements.size();
    CHECK(HE::uiWrapElements(t, { a, outside }, HE::UIWidgetType::Panel) == 0);
    CHECK(HE::uiWrapElements(t, { a, b }, HE::UIWidgetType::Text) == 0);
    CHECK(t.elements.size() == before);

    // b and c into a Panel: it stands where b stood among the host's children.
    const int wrap = HE::uiWrapElements(t, { c, b }, HE::UIWidgetType::Panel);
    REQUIRE(wrap != 0);
    CHECK(t.find(wrap)->type() == HE::UIWidgetType::Panel);
    CHECK(t.childrenOf(host) == std::vector<int>{ a, wrap });
    CHECK(t.childrenOf(wrap) == std::vector<int>{ b, c });
    CHECK(same(HE::uiElementRect(t, *t.find(a)), ra));
    CHECK(same(HE::uiElementRect(t, *t.find(b)), rb));
    CHECK(same(HE::uiElementRect(t, *t.find(c)), rc));
    // …and it is exactly as large as the two together.
    const HE::UIWidgetRect rw = HE::uiElementRect(t, *t.find(wrap));
    CHECK(rw.x == doctest::Approx(std::min(rb.x, rc.x)));
    CHECK(rw.y == doctest::Approx(std::min(rb.y, rc.y)));
    CHECK(rw.x + rw.w == doctest::Approx(std::max(rb.x + rb.w, rc.x + rc.w)));
    CHECK(rw.y + rw.h == doctest::Approx(std::max(rb.y + rb.h, rc.y + rc.h)));

    // A selection that names a child of a selected element wraps the root only.
    const int outer = HE::uiWrapElements(t, { wrap, b }, HE::UIWidgetType::VerticalBox);
    REQUIRE(outer != 0);
    CHECK(t.childrenOf(outer) == std::vector<int>{ wrap });
    CHECK(t.childrenOf(wrap) == std::vector<int>{ b, c });

    // Inside a layout box the new container takes the row's place in the order.
    HE::UIWidgetTree v;
    const int box = v.add(HE::UIWidgetType::VerticalBox);
    int rows[3];
    for (int& r : rows) { r = v.add(HE::UIWidgetType::Button); REQUIRE(v.moveElement(r, box, 0)); }
    const int row = HE::uiWrapElements(v, { rows[1] }, HE::UIWidgetType::HorizontalBox);
    REQUIRE(row != 0);
    CHECK(v.childrenOf(box) == std::vector<int>{ rows[0], row, rows[2] });
    CHECK(v.childrenOf(row) == std::vector<int>{ rows[1] });
}

TEST_CASE("Change an element's type: id, place, children and shared properties stay")
{
    HE::UIWidgetTree t;
    const int first = t.add(HE::UIWidgetType::Image);
    const int id    = t.add(HE::UIWidgetType::Text);
    const int last  = t.add(HE::UIWidgetType::Image);
    {
        HE::UIElement& e = *t.find(id);
        e.name = "Title";
        HE::uiSetAnchorPreset(e, 5);
        e.posX = 12.0f; e.posY = 34.0f; e.sizeX = 200.0f; e.sizeY = 40.0f;
        e.material = "mats/glow.hasset";
        e.materialParams = { { "Glow", { 1.0f, 2.0f, 3.0f, 4.0f } } };
        e.setPropAny("Text", HE::UIPropValue::ofString("Hello"));
        REQUIRE(e.getPropAny("Text").s == "Hello");
    }

    CHECK_FALSE(HE::uiCanChangeElementType(t, id, HE::UIWidgetType::Text));       // already one
    CHECK_FALSE(HE::uiCanChangeElementType(t, id, HE::UIWidgetType::WidgetRef));
    CHECK_FALSE(HE::uiCanChangeElementType(t, 9999, HE::UIWidgetType::Panel));
    REQUIRE(HE::uiChangeElementType(t, id, HE::UIWidgetType::TextInput));

    const HE::UIElement& e = *t.find(id);
    CHECK(e.type() == HE::UIWidgetType::TextInput);
    CHECK(e.name == "Title");                                  // a typed name stays
    CHECK(e.posX == doctest::Approx(12.0f));
    CHECK(e.sizeX == doctest::Approx(200.0f));
    CHECK(HE::uiAnchorPresetOf(e) == 5);
    CHECK(e.material == "mats/glow.hasset");
    REQUIRE(e.materialParams.size() == 1);
    // Same place among its siblings.
    CHECK(t.childrenOf(0) == std::vector<int>{ first, id, last });
    // A property both types have keeps its value.
    CHECK(e.getPropAny("Text").s == "Hello");

    // The type's own default name follows the type.
    REQUIRE(HE::uiChangeElementType(t, first, HE::UIWidgetType::Panel));
    CHECK(t.find(first)->name == t.find(first)->typeName());

    // Children: only to something that may hold them — every type but a List View.
    const int kid = t.add(HE::UIWidgetType::Image);
    REQUIRE(t.moveElement(kid, first, 0));
    CHECK_FALSE(HE::uiCanChangeElementType(t, first, HE::UIWidgetType::ListView));
    CHECK_FALSE(HE::uiChangeElementType(t, first, HE::UIWidgetType::ListView));
    REQUIRE(HE::uiChangeElementType(t, first, HE::UIWidgetType::VerticalBox));
    CHECK(t.childrenOf(first) == std::vector<int>{ kid });

    // Every type into every other: none may throw or lose the element, and the
    // result must survive the file form.
    for (int from = 0; from < static_cast<int>(HE::UIWidgetType::COUNT); ++from)
        for (int to = 0; to < static_cast<int>(HE::UIWidgetType::COUNT); ++to)
        {
            HE::UIWidgetTree one;
            const int e1 = one.add(static_cast<HE::UIWidgetType>(from));
            if (!HE::uiCanChangeElementType(one, e1, static_cast<HE::UIWidgetType>(to))) continue;
            CAPTURE(from); CAPTURE(to);
            REQUIRE(HE::uiChangeElementType(one, e1, static_cast<HE::UIWidgetType>(to)));
            REQUIRE(one.find(e1) != nullptr);
            CHECK(one.find(e1)->type() == static_cast<HE::UIWidgetType>(to));
            HE::UIWidgetTree back;
            CHECK(HE::uiWidgetTreeFromJson(HE::uiWidgetTreeToJson(one), back));
        }
}
