// widget_gen — generates the engine's built-in component library as loose
// .hasset UI Widget assets, written via ContentManager::saveAsset so the byte
// layout is identical to editor-authored widgets.
//
// Usage:  widget_gen <output-dir>
//   <output-dir> is the folder the .hasset files are written into (e.g.
//   EditorDeps/EngineContent/Widgets). It is used verbatim as the ContentManager
//   content root, and each component is saved under "<Name>.hasset".
//
// Same bargain mesh_gen makes: output is deterministic (every component gets a
// stable, well-known UUID), the results are COMMITTED, and this is not part of
// the normal build graph. Re-running produces byte-identical files, so a page
// that embeds "Engine/Widgets/Card.hasset" keeps working across regenerations.
//
// ── Why a generator and not twelve hand-saved assets ─────────────────────────
// A .hasset is a binary container. Twelve of them in the repository would be
// twelve blobs nobody can review, diff, or fix without opening the editor — and
// the library is exactly the thing that has to be reviewable, because every
// project inherits it. Here, a component is a function.
//
// ── Two rules every component here follows ───────────────────────────────────
// 1. COLOURS AND SIZES COME FROM THE THEME. Every colour binds a role and every
//    text size a level (see role()/textLevel()); the literal beside it is the
//    default theme's value, written so the DESIGNER — which runs no theme pass —
//    shows the component the way it will look. The literal is the preview, the
//    role is the truth.
// 2. A COMPONENT IS A WHOLE THING, NOT A FRAME WITH A HOLE. A WidgetRef grafts a
//    finished tree; a host cannot place its own children inside it. So there is
//    no "form row you put your control in" — there is a text row, a toggle row
//    and a choice row, each complete. That limit is worth naming rather than
//    designing around: the alternative is a slot mechanism, and this library is
//    what tells us whether one is actually needed.

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <HorizonCode/HorizonCode.h>
#include <Types/UUID.h>
#include <UIWidget/UIElements.h>
#include <UIWidget/UITheme.h>
#include <UIWidget/UIWidgetTree.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "GameArt.h"

namespace
{
using namespace HE;

// Well-known UUID base for the built-in components. `hi` stays far below the
// version-4 bit pattern UUID::generate() enforces and clear of both the
// DefaultAssets sentinels (1..7) and mesh_gen's 0x100 block.
constexpr uint64_t kWidgetBaseHi = 0x0000000000000200ULL;

// ── The builder ──────────────────────────────────────────────────────────────
// Thin on purpose: it is the tree model with shorter names, not a second layout
// system. Anything it cannot say is said by touching the element directly.
struct Comp
{
    UIWidgetTree t;

    Comp(float w, float h)
    {
        t.canvasWidth = w; t.canvasHeight = h;
        // One unit is one pixel, and the WidgetRef's slot is the screen: the
        // component's anchors then place it against the real slot instead of
        // its contents being scaled to fit. A component that is SCALED into its
        // slot has text that changes size with the layout, which is exactly
        // what nobody wants from a form row.
        t.scaleMode = UICanvasScaleMode::ConstantPixel;
    }

    int add(UIWidgetType type, int parent, const char* name)
    {
        const int id = t.add(type);
        UIElement& e = *t.find(id);
        e.parentId = parent;
        e.name     = name;
        return id;
    }
    UIElement& at(int id) { return *t.find(id); }

    // Fill the parent with the given insets. The commonest thing a component
    // element does, and four numbers rather than an anchor preset plus two
    // inset calls every time.
    void fill(int id, float l = 0.0f, float top = 0.0f, float r = 0.0f, float b = 0.0f)
    {
        UIElement& e = at(id);
        uiSetAnchorPreset(e, kUIAnchorFill);
        uiSetAnchorInsetsX(e, l, r);
        uiSetAnchorInsetsY(e, top, b);
    }
    // A fixed-height strip across the parent's whole width, `y` from the top.
    void strip(int id, float y, float h, float l = 0.0f, float r = 0.0f)
    {
        UIElement& e = at(id);
        uiSetAnchorPreset(e, 3);          // whole top side
        uiSetAnchorInsetsX(e, l, r);
        e.pivotY = 0.0f; e.posY = y; e.sizeY = h;
    }

    void prop(int id, const char* name, const UIPropValue& v) { at(id).setPropAny(name, v); }
    void str(int id, const char* name, const std::string& v)
    { prop(id, name, UIPropValue::ofString(v)); }
    void num(int id, const char* name, float v)  { prop(id, name, UIPropValue::ofFloat(v)); }
    void flag(int id, const char* name, bool v)  { prop(id, name, UIPropValue::ofBool(v)); }
    void whole(int id, const char* name, int v)  { prop(id, name, UIPropValue::ofInt(v)); }

    // Bind a colour property to a theme role. The literal is filled in at the
    // end by bake(), from the default theme.
    void role(int id, const char* prop, UIThemeRole r)
    { at(id).setThemeRole(prop, uiThemeRoleName(r)); }
    // …and a text size to a typography level. Same map, and the PROPERTY is what
    // decides which vocabulary the name belongs to (see uiApplyTheme).
    void textLevel(int id, UIThemeTextLevel lvl)
    { at(id).setThemeRole("FontSize", uiThemeTextLevelName(lvl)); }
    void radius(int id, UIThemeSize step)
    { at(id).setThemeRole("Corner Radius", uiThemeSizeName(step)); }

    void param(const char* name, int elem, const char* property, const char* help)
    {
        UIWidgetParam p;
        p.name = name; p.elementId = elem; p.property = property; p.help = help;
        t.params.push_back(std::move(p));
    }

    // A caption on a Button. A Button is a surface; what sits on it is a child,
    // and that child must never take the click meant for the button under it.
    int caption(int button, const char* name, const std::string& text)
    {
        const int id = add(UIWidgetType::Text, button, name);
        fill(id);
        str(id, "Text", text);
        whole(id, "Align H", 1); whole(id, "Align V", 1);   // centred both ways
        role(id, "Color", UIThemeRole::Text);
        textLevel(id, UIThemeTextLevel::Body);
        at(id).hitTestable = false;
        return id;
    }

    // Write every bound role's value into the ordinary property. The runtime
    // does this on creation against the app's own theme; doing it here is what
    // makes the DESIGNER — which runs no theme pass at all — show the component
    // as it will look instead of as a pile of white rectangles.
    void bake() { uiApplyTheme(t, uiDefaultTheme(), UIThemeMode::Light); }
};

// ── The components ───────────────────────────────────────────────────────────

// The three form rows. A settings page is these stacked in a vertical box, and
// they are three rather than one because a component cannot be handed a control
// to put in its middle (see the header).
//
// The shape they share: a label column of fixed width, the control beside it,
// and a help line under both that is hidden until somebody writes help. Fixed
// and not `auto`, because each row is its own widget and an `auto` column would
// measure only its own label — twenty rows would come out twenty widths.
Comp formRowShell(int& labelId, int& helpId, int& lineId)
{
    Comp c(480.0f, 62.0f);
    const int rootId = c.add(UIWidgetType::VerticalBox, 0, "Row");
    c.fill(rootId);
    c.num(rootId, "Padding", 0.0f);
    c.num(rootId, "Spacing", 2.0f);

    lineId = c.add(UIWidgetType::HorizontalBox, rootId, "Line");
    c.at(lineId).sizeY = 32.0f;
    c.num(lineId, "Padding", 0.0f);
    c.num(lineId, "Spacing", 12.0f);

    labelId = c.add(UIWidgetType::Text, lineId, "Label");
    c.at(labelId).sizeX = 150.0f;
    c.str(labelId, "Text", "Label");
    c.whole(labelId, "Align V", 1);
    c.role(labelId, "Color", UIThemeRole::Text);
    c.textLevel(labelId, UIThemeTextLevel::Body);

    helpId = c.add(UIWidgetType::Text, rootId, "Help");
    c.at(helpId).sizeY = 16.0f;
    c.str(helpId, "Text", "");
    // Hidden until told otherwise: a component that always shows an empty line
    // makes every row in a settings page taller for nothing.
    c.at(helpId).visible = false;
    c.role(helpId, "Color", UIThemeRole::MutedText);
    c.textLevel(helpId, UIThemeTextLevel::Small);
    return c;
}

void addHelpParams(Comp& c, int labelId, int helpId)
{
    c.param("Label", labelId, "Text", "What the row is called.");
    c.param("Help", helpId, "Text",
            "One line under the row. Turn Show Help on as well, or it is written "
            "into a line nobody sees.");
    c.param("Show Help", helpId, "Visible",
            "Whether the help line takes up space at all. Off by default, so a "
            "row without help is as tall as its control.");
}

Comp formRowText()
{
    int label = 0, help = 0, line = 0;
    Comp c = formRowShell(label, help, line);
    const int field = c.add(UIWidgetType::TextInput, line, "Field");
    c.at(field).slotFill = 1.0f;
    c.str(field, "Placeholder", "");
    c.role(field, "Back Color", UIThemeRole::Surface);
    c.role(field, "Text Color", UIThemeRole::Text);
    c.role(field, "Selection Color", UIThemeRole::Accent);
    c.textLevel(field, UIThemeTextLevel::Body);
    c.radius(field, UIThemeSize::Small);
    c.at(field).borderWidth = 1.0f;
    c.role(field, "Border Color", UIThemeRole::Border);

    addHelpParams(c, label, help);
    c.param("Value", field, "Text", "What the field starts out holding.");
    c.param("Placeholder", field, "Placeholder",
            "Greyed-out text shown while the field is empty. A hint, not a value.");
    c.param("Password", field, "Password", "Draw the text as dots.");
    c.bake();
    return c;
}

Comp formRowToggle()
{
    int label = 0, help = 0, line = 0;
    Comp c = formRowShell(label, help, line);
    const int box = c.add(UIWidgetType::CheckBox, line, "Toggle");
    c.at(box).slotFill = 1.0f;
    // The checkbox's own label stays empty: the row already has one on the left,
    // and two would be two places to change the same word.
    c.str(box, "Label", "");
    c.role(box, "Box Color", UIThemeRole::Surface);
    c.role(box, "Check Color", UIThemeRole::Accent);
    c.role(box, "Text Color", UIThemeRole::Text);
    c.textLevel(box, UIThemeTextLevel::Body);

    addHelpParams(c, label, help);
    c.param("Checked", box, "Checked", "Whether the switch starts on.");
    c.bake();
    return c;
}

Comp formRowChoice()
{
    int label = 0, help = 0, line = 0;
    Comp c = formRowShell(label, help, line);
    const int combo = c.add(UIWidgetType::ComboBox, line, "Choice");
    c.at(combo).slotFill = 1.0f;
    UIPropValue opts;
    opts.type = UIPropType::StringList;
    opts.list = { "One", "Two", "Three" };
    c.prop(combo, "Options", opts);
    c.role(combo, "Back Color", UIThemeRole::Surface);
    c.role(combo, "Text Color", UIThemeRole::Text);
    c.role(combo, "Highlight Color", UIThemeRole::Accent);
    c.textLevel(combo, UIThemeTextLevel::Body);
    c.radius(combo, UIThemeSize::Small);

    addHelpParams(c, label, help);
    c.param("Options", combo, "Options", "The list to choose from, one entry per line.");
    c.param("Selected", combo, "Selected Index",
            "Which entry is picked to start with, counting from zero.");
    c.bake();
    return c;
}

// A heading with a rule under it. What turns a long form into a settings page.
// ── Divider ──────────────────────────────────────────────────────────────────
// A hairline with air around it. It is a component and not "a Panel one unit
// tall" because that Panel was being built again on every page, each with its
// own idea of how much air a rule needs — and the day the theme's border colour
// changes, one of them is always missed.
//
// The AIR is the parameter, not the line. A divider that is too thick is a
// mistake nobody makes; a divider crammed against the thing above it is the
// mistake everybody makes.
Comp divider()
{
    Comp c(480.0f, 17.0f);
    const int root = c.add(UIWidgetType::VerticalBox, 0, "Divider");
    c.fill(root);
    c.num(root, "Padding", 8.0f);
    c.num(root, "Spacing", 0.0f);

    const int line = c.add(UIWidgetType::Panel, root, "Line");
    c.at(line).sizeY = 1.0f;
    c.role(line, "Color", UIThemeRole::Border);

    c.param("Inset", root, "Padding",
            "How much air there is above and below the line. The line itself is "
            "one unit tall; make it taller in the designer if you want a rule "
            "rather than a hairline.");
    c.param("Color", line, "Color", "The line's colour. The theme's border by default.");
    c.bake();
    return c;
}

// ── Badge ────────────────────────────────────────────────────────────────────
// The little count on a tab, an inbox, a status. Text on a pill, and the whole
// of its job is that it is the same pill everywhere.
Comp badge()
{
    Comp c(28.0f, 20.0f);
    const int root = c.add(UIWidgetType::Panel, 0, "Badge");
    c.fill(root);
    c.role(root, "Color", UIThemeRole::Accent);
    // Half the height, so it is a pill at the authored size and stays one for
    // anything shorter. Not a theme step, for the same reason the search
    // field's is not: this radius is a SHAPE, and a theme that made its corners
    // 4 would turn the pill into a box.
    c.at(root).cornerRadius = glm::vec4(10.0f);

    const int label = c.add(UIWidgetType::Text, root, "Label");
    c.fill(label, 7.0f, 0.0f, 7.0f, 0.0f);
    c.str(label, "Text", "3");
    c.whole(label, "Align H", 1); c.whole(label, "Align V", 1);
    c.textLevel(label, UIThemeTextLevel::Small);
    // The number stands on the pill, so it takes the colour meant for writing
    // ON an accent rather than the white it was left at — which the contrast
    // check read as 2.5:1 against the dark theme's pale blue.
    c.role(label, "Color", UIThemeRole::AccentText);
    c.at(label).hitTestable = false;

    c.param("Text", label, "Text", "What it says. A number, usually.");
    c.param("Color", root, "Color", "The pill. The accent by default; Error for a warning count.");
    c.param("Text Color", label, "Color", "The text on the pill.");
    c.param("Shown", root, "Visible",
            "Whether it is there at all. A badge showing 0 is a badge that "
            "should not be drawn — switch this off rather than write a zero.");
    c.bake();
    return c;
}

Comp sectionHeader()
{
    Comp c(480.0f, 40.0f);
    const int root = c.add(UIWidgetType::VerticalBox, 0, "Section");
    c.fill(root);
    c.num(root, "Padding", 0.0f);
    c.num(root, "Spacing", 6.0f);

    const int title = c.add(UIWidgetType::Text, root, "Title");
    c.at(title).sizeY = 24.0f;
    c.str(title, "Text", "Section");
    c.role(title, "Color", UIThemeRole::Text);
    c.textLevel(title, UIThemeTextLevel::Heading);

    const int rule = c.add(UIWidgetType::Panel, root, "Rule");
    c.at(rule).sizeY = 1.0f;
    c.role(rule, "Color", UIThemeRole::Border);

    c.param("Title", title, "Text", "The section's name.");
    c.param("Show Rule", rule, "Visible",
            "The hairline under the heading. Off for the first section of a page, "
            "where the window's own edge already does the separating.");
    c.bake();
    return c;
}

// A raised surface with a heading and a paragraph. The dashboard tile.
Comp card()
{
    Comp c(320.0f, 180.0f);
    const int surface = c.add(UIWidgetType::Panel, 0, "Surface");
    c.fill(surface);
    c.role(surface, "Color", UIThemeRole::Surface);
    c.radius(surface, UIThemeSize::Medium);
    c.at(surface).borderWidth = 1.0f;
    c.role(surface, "Border Color", UIThemeRole::Border);
    c.at(surface).shadow = true;
    c.at(surface).shadowBlur = 10.0f;
    c.at(surface).shadowOffsetY = 3.0f;

    const int body = c.add(UIWidgetType::VerticalBox, surface, "Body");
    c.fill(body);
    c.num(body, "Padding", 16.0f);
    c.num(body, "Spacing", 8.0f);

    const int title = c.add(UIWidgetType::Text, body, "Title");
    c.at(title).sizeY = 26.0f;
    c.str(title, "Text", "Card");
    c.role(title, "Color", UIThemeRole::Text);
    c.textLevel(title, UIThemeTextLevel::Heading);

    const int text = c.add(UIWidgetType::Text, body, "Body");
    c.at(text).slotFill = 1.0f;
    c.str(text, "Text", "What this card is about.");
    c.flag(text, "WordWrap", true);
    c.role(text, "Color", UIThemeRole::MutedText);
    c.textLevel(text, UIThemeTextLevel::Body);

    c.param("Title", title, "Text", "The card's heading.");
    c.param("Body", text, "Text", "The paragraph under it. Wraps on its own.");
    c.bake();
    return c;
}

// Title, subtitle, and a value on the right. Built to be a ListView's Row
// Widget: it paints no background of its own, because hover and selection are
// the list's business and a row that painted over them would hide them.
Comp listRow()
{
    Comp c(400.0f, 56.0f);
    const int row = c.add(UIWidgetType::HorizontalBox, 0, "Row");
    c.fill(row);
    c.num(row, "Padding", 10.0f);
    c.num(row, "Spacing", 12.0f);

    const int texts = c.add(UIWidgetType::VerticalBox, row, "Texts");
    c.at(texts).slotFill = 1.0f;
    c.num(texts, "Padding", 0.0f);
    c.num(texts, "Spacing", 2.0f);

    const int title = c.add(UIWidgetType::Text, texts, "Title");
    c.at(title).sizeY = 20.0f;
    c.str(title, "Text", "Title");
    c.role(title, "Color", UIThemeRole::Text);
    c.textLevel(title, UIThemeTextLevel::Body);

    const int sub = c.add(UIWidgetType::Text, texts, "Subtitle");
    c.at(sub).sizeY = 16.0f;
    c.str(sub, "Text", "");
    c.at(sub).visible = false;
    c.role(sub, "Color", UIThemeRole::MutedText);
    c.textLevel(sub, UIThemeTextLevel::Small);

    const int value = c.add(UIWidgetType::Text, row, "Value");
    c.at(value).sizeX = 90.0f;
    c.str(value, "Text", "");
    c.whole(value, "Align H", 2); c.whole(value, "Align V", 1);   // right, middle
    c.role(value, "Color", UIThemeRole::MutedText);
    c.textLevel(value, UIThemeTextLevel::Body);

    c.param("Title", title, "Text", "The row's main line.");
    c.param("Subtitle", sub, "Text", "A second, quieter line under it.");
    c.param("Show Subtitle", sub, "Visible",
            "Whether the second line takes up space. Off by default, so a plain "
            "list stays one line per row.");
    c.param("Value", value, "Text", "What is shown on the right — a size, a date, a count.");
    c.bake();
    return c;
}

// The bar a borderless window draws instead of the system's. Its buttons emit
// nothing on their own: what "close" means is the application's decision, so the
// page that places this wires its own graph to them.
Comp titleBar()
{
    Comp c(900.0f, 36.0f);
    const int bar = c.add(UIWidgetType::Panel, 0, "Bar");
    c.fill(bar);
    c.role(bar, "Color", UIThemeRole::Surface);

    const int title = c.add(UIWidgetType::Text, bar, "Title");
    c.fill(title, 12.0f, 0.0f, 150.0f, 0.0f);
    c.str(title, "Text", "Application");
    c.whole(title, "Align V", 1);
    c.role(title, "Color", UIThemeRole::Text);
    c.textLevel(title, UIThemeTextLevel::Body);

    const int buttons = c.add(UIWidgetType::HorizontalBox, bar, "Buttons");
    { UIElement& e = c.at(buttons);
      uiSetAnchorPreset(e, 14);            // right edge, stretched down
      uiSetAnchorInsetsY(e, 0.0f, 0.0f);
      e.pivotX = 1.0f; e.posX = 0.0f; e.sizeX = 132.0f; }
    c.num(buttons, "Padding", 0.0f);
    c.num(buttons, "Spacing", 0.0f);

    // Plain ASCII captions on purpose. A glyph the shipped font does not have
    // draws as nothing, and a close button that is blank is worse than one that
    // says X.
    struct Btn { const char* name; const char* text; };
    const Btn kBtns[] = { { "Minimise", "-" }, { "Maximise", "[]" }, { "Close", "X" } };
    int ids[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        ids[i] = c.add(UIWidgetType::Button, buttons, kBtns[i].name);
        c.at(ids[i]).sizeX = 44.0f;
        c.at(ids[i]).cornerRadius = glm::vec4(0.0f);
        c.role(ids[i], "Normal Color", UIThemeRole::Surface);
        c.role(ids[i], "Hovered Color", UIThemeRole::Border);
        c.role(ids[i], "Pressed Color", UIThemeRole::Accent);
        c.caption(ids[i], "Caption", kBtns[i].text);
    }
    // The close button is the one that should read as dangerous when pressed.
    c.role(ids[2], "Hovered Color", UIThemeRole::Error);
    c.role(ids[2], "Pressed Color", UIThemeRole::Error);

    c.param("Title", title, "Text", "What the window is called.");
    c.param("Show Minimise", ids[0], "Visible", "Whether the minimise button is there.");
    c.param("Show Maximise", ids[1], "Visible",
            "Whether the maximise button is there. Off for a window that has one "
            "size and means it.");
    c.bake();
    return c;
}

// Three labelled buttons in a strip. Three and not four because a toolbar that
// needs a fourth needs a real one, and this is the shape most windows want.
Comp toolbar()
{
    Comp c(900.0f, 44.0f);
    const int bar = c.add(UIWidgetType::Panel, 0, "Bar");
    c.fill(bar);
    c.role(bar, "Color", UIThemeRole::Surface);

    const int rule = c.add(UIWidgetType::Panel, bar, "Rule");
    { UIElement& e = c.at(rule);
      uiSetAnchorPreset(e, 11);            // whole bottom side
      uiSetAnchorInsetsX(e, 0.0f, 0.0f);
      e.pivotY = 1.0f; e.posY = 0.0f; e.sizeY = 1.0f; }
    c.role(rule, "Color", UIThemeRole::Border);

    const int row = c.add(UIWidgetType::HorizontalBox, bar, "Actions");
    c.fill(row, 8.0f, 6.0f, 8.0f, 7.0f);
    c.num(row, "Padding", 0.0f);
    c.num(row, "Spacing", 6.0f);

    const char* kNames[3] = { "Action 1", "Action 2", "Action 3" };
    int ids[3] = {}, caps[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        ids[i] = c.add(UIWidgetType::Button, row, kNames[i]);
        c.at(ids[i]).sizeX = 104.0f;
        c.radius(ids[i], UIThemeSize::Small);
        c.role(ids[i], "Normal Color", UIThemeRole::Background);
        c.role(ids[i], "Hovered Color", UIThemeRole::Border);
        c.role(ids[i], "Pressed Color", UIThemeRole::Accent);
        caps[i] = c.caption(ids[i], "Caption", kNames[i]);
    }
    for (int i = 0; i < 3; ++i)
    {
        const std::string n = std::string("Action ") + static_cast<char>('1' + i);
        c.param((n + " Label").c_str(), caps[i], "Text", "What this button says.");
        c.param((n + " Shown").c_str(), ids[i], "Visible",
                "Whether this button is there. A toolbar with two actions "
                "switches the third off rather than leaving a gap.");
    }
    c.bake();
    return c;
}

// The strip along the bottom: a message on the left, a detail on the right.
Comp statusBar()
{
    Comp c(900.0f, 26.0f);
    const int bar = c.add(UIWidgetType::Panel, 0, "Bar");
    c.fill(bar);
    c.role(bar, "Color", UIThemeRole::Surface);

    const int rule = c.add(UIWidgetType::Panel, bar, "Rule");
    c.strip(rule, 0.0f, 1.0f);
    c.role(rule, "Color", UIThemeRole::Border);

    const int msg = c.add(UIWidgetType::Text, bar, "Message");
    c.fill(msg, 10.0f, 0.0f, 220.0f, 0.0f);
    c.str(msg, "Text", "Ready");
    c.whole(msg, "Align V", 1);
    c.role(msg, "Color", UIThemeRole::MutedText);
    c.textLevel(msg, UIThemeTextLevel::Small);

    const int detail = c.add(UIWidgetType::Text, bar, "Detail");
    { UIElement& e = c.at(detail);
      uiSetAnchorPreset(e, 14);
      uiSetAnchorInsetsY(e, 0.0f, 0.0f);
      e.pivotX = 1.0f; e.posX = -10.0f; e.sizeX = 200.0f; }
    c.str(detail, "Text", "");
    c.whole(detail, "Align H", 2); c.whole(detail, "Align V", 1);
    c.role(detail, "Color", UIThemeRole::MutedText);
    c.textLevel(detail, UIThemeTextLevel::Small);

    c.param("Message", msg, "Text", "What the application is doing, in a few words.");
    c.param("Detail", detail, "Text",
            "The right-hand corner: a count, a position, a connection state.");
    c.bake();
    return c;
}

// A pill-shaped field with room for an icon. The icon is a slot rather than a
// shipped picture: the engine has no icon set, and an empty Image that a project
// points at its own file is honest where a hard-coded glyph would not be.
Comp searchField()
{
    Comp c(320.0f, 34.0f);
    const int frame = c.add(UIWidgetType::Panel, 0, "Frame");
    c.fill(frame);
    c.role(frame, "Color", UIThemeRole::Surface);
    // Half the height, so it is a pill at the authored size and stays one for
    // anything shorter. Not bound to a theme step: this radius is a SHAPE, and a
    // theme that made its corners 4 would turn the pill into a box.
    c.at(frame).cornerRadius = glm::vec4(17.0f);
    c.at(frame).borderWidth = 1.0f;
    c.role(frame, "Border Color", UIThemeRole::Border);
    // The focus ring goes round the PILL, not round the text field inset inside
    // it. The field is what takes the keyboard; the frame is what a person sees
    // as the control, and a ring around the field alone is a small rectangle
    // floating inside a pill (UIElement::focusFrame).
    c.at(frame).focusFrame = true;

    const int icon = c.add(UIWidgetType::Image, frame, "Icon");
    { UIElement& e = c.at(icon);
      uiSetAnchorPreset(e, 4);             // middle-left point
      e.pivotX = 0.0f; e.pivotY = 0.5f;
      e.posX = 11.0f; e.posY = 0.0f; e.sizeX = e.sizeY = 16.0f;
      e.visible = false; e.hitTestable = false; }
    c.role(icon, "Tint", UIThemeRole::MutedText);

    const int field = c.add(UIWidgetType::TextInput, frame, "Field");
    c.fill(field, 14.0f, 2.0f, 12.0f, 2.0f);
    c.str(field, "Placeholder", "Search");
    // The cross that empties it. On here and nowhere else: this is the one
    // component where "back to everything" is a thing somebody asks for
    // constantly, and eight presses of Backspace is not the way to offer it. It
    // appears only while there is something to clear, which is why it is a
    // property of the FIELD and not an element beside it — a sibling button
    // could not see the text.
    c.flag(field, "Clear Button", true);
    // Transparent: the frame around it is what is being seen, and a second
    // filled rectangle inside a pill shows its own square corners.
    c.prop(field, "Back Color", UIPropValue::ofColor(glm::vec4(0.0f)));
    c.role(field, "Text Color", UIThemeRole::Text);
    c.role(field, "Selection Color", UIThemeRole::Accent);
    c.textLevel(field, UIThemeTextLevel::Body);

    c.param("Placeholder", field, "Placeholder", "The hint shown while it is empty.");
    c.param("Text", field, "Text", "What it starts out holding.");
    c.param("Icon", icon, "Texture",
            "A picture to put on the left. Switch Show Icon on as well, and move "
            "the field's left inset if yours is a different size.");
    c.param("Show Icon", icon, "Visible", "Whether the icon takes up its place.");
    c.param("Clear Button", field, "Clear Button",
            "The cross at the right that empties the field. It is only there "
            "while there is something to clear, and clearing it is one undo "
            "step, so Ctrl+Z brings the words back.");
    c.bake();
    return c;
}

// What a list shows when it has nothing to show. The single most-forgotten
// screen in an application, which is exactly why it ships.
Comp emptyState()
{
    Comp c(400.0f, 180.0f);
    const int root = c.add(UIWidgetType::VerticalBox, 0, "Empty");
    c.fill(root);
    c.num(root, "Padding", 24.0f);
    c.num(root, "Spacing", 8.0f);

    const int head = c.add(UIWidgetType::Text, root, "Heading");
    c.at(head).sizeY = 30.0f;
    c.str(head, "Text", "Nothing here yet");
    c.whole(head, "Align H", 1);
    c.role(head, "Color", UIThemeRole::Text);
    c.textLevel(head, UIThemeTextLevel::Heading);

    const int msg = c.add(UIWidgetType::Text, root, "Message");
    c.at(msg).slotFill = 1.0f;
    c.str(msg, "Text", "What you add will show up here.");
    c.flag(msg, "WordWrap", true);
    c.whole(msg, "Align H", 1);
    c.role(msg, "Color", UIThemeRole::MutedText);
    c.textLevel(msg, UIThemeTextLevel::Body);

    c.param("Heading", head, "Text", "The one line that says what is missing.");
    c.param("Message", msg, "Text",
            "What to do about it. An empty state that only says \"no items\" tells "
            "somebody they are stuck.");
    c.bake();
    return c;
}

// ── The dialog, and the one component with logic of its own ──────────────────
// Shown with Create Widget → Show Modal, so the page that opens it already holds
// a reference to it. That is what makes its buttons useful without any new
// mechanism: the dialog EMITS "Confirmed" or "Cancelled", and the page binds to
// those events on the reference it already has.
//
// It hides itself as well as emitting. A dialog that stayed on screen after OK
// would leave every page that uses it responsible for closing something it did
// not open.
HorizonCode::Graph dialogGraph(int okButton, int cancelButton)
{
    HorizonCode::Graph g;

    // Pins live in ONE flat index space (exec-in, exec-out, data-in, data-out),
    // computed from the signature rather than written as literals — the numbers
    // depend on how many pins each type happens to have, and a literal would be
    // silently wrong the day one of them gains an input.
    auto execOut = [](const HorizonCode::Node& n, int k)
    {
        const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
        return static_cast<int>(s.execIns.size()) + k;
    };

    // Laid out in two rows. Node positions are not decoration: everything
    // defaults to (0, 0), and a graph written without them opens as one pile in
    // which only the last node drawn is visible.
    auto chain = [&](int button, const char* event, float y)
    {
        HorizonCode::Node ev;
        ev.id = g.nextId++; ev.type = HorizonCode::NodeType::Event;
        ev.s = "OnClicked"; ev.elem = button;
        ev.x = 0.0f; ev.y = y;
        g.nodes.push_back(ev);

        HorizonCode::Node emit;
        emit.id = g.nextId++; emit.type = HorizonCode::NodeType::EmitEvent;
        emit.s = event;
        emit.x = 260.0f; emit.y = y;
        g.nodes.push_back(emit);

        HorizonCode::Node hide;
        hide.id = g.nextId++; hide.type = HorizonCode::NodeType::HideSelf;
        hide.x = 520.0f; hide.y = y;
        g.nodes.push_back(hide);

        // connect() validates, so a refused link is a bug in this function and
        // says so here instead of shipping a dialog whose buttons do nothing.
        const bool wired =
            g.connect(ev.id,   execOut(ev, 0),   emit.id, 0) &&
            g.connect(emit.id, execOut(emit, 0), hide.id, 0);
        if (!wired)
            std::fprintf(stderr, "  DialogFrame: could not wire the %s chain\n", event);
        return wired;
    };

    chain(okButton,     "Confirmed", 0.0f);
    chain(cancelButton, "Cancelled", 200.0f);
    return g;
}

Comp dialogFrame(HorizonCode::Graph& graphOut)
{
    Comp c(460.0f, 210.0f);
    const int cardId = c.add(UIWidgetType::Panel, 0, "Card");
    c.fill(cardId);
    c.role(cardId, "Color", UIThemeRole::Surface);
    c.radius(cardId, UIThemeSize::Large);
    c.at(cardId).borderWidth = 1.0f;
    c.role(cardId, "Border Color", UIThemeRole::Border);
    c.at(cardId).shadow = true;
    c.at(cardId).shadowBlur = 18.0f;
    c.at(cardId).shadowOffsetY = 6.0f;

    const int title = c.add(UIWidgetType::Text, cardId, "Title");
    c.strip(title, 18.0f, 28.0f, 20.0f, 20.0f);
    c.str(title, "Text", "Are you sure?");
    c.role(title, "Color", UIThemeRole::Text);
    c.textLevel(title, UIThemeTextLevel::Heading);

    const int msg = c.add(UIWidgetType::Text, cardId, "Message");
    c.fill(msg, 20.0f, 56.0f, 20.0f, 72.0f);
    c.str(msg, "Text", "This cannot be undone.");
    c.flag(msg, "WordWrap", true);
    c.role(msg, "Color", UIThemeRole::MutedText);
    c.textLevel(msg, UIThemeTextLevel::Body);

    const int buttons = c.add(UIWidgetType::HorizontalBox, cardId, "Buttons");
    { UIElement& e = c.at(buttons);
      uiSetAnchorPreset(e, 11);            // whole bottom side
      uiSetAnchorInsetsX(e, 20.0f, 20.0f);
      e.pivotY = 1.0f; e.posY = -18.0f; e.sizeY = 36.0f; }
    c.num(buttons, "Padding", 0.0f);
    c.num(buttons, "Spacing", 10.0f);

    // A spacer that eats the leftover pushes both buttons to the right, which is
    // where a dialog's buttons live. Its own element rather than an anchored
    // box, so adding a third button costs nothing.
    const int gap = c.add(UIWidgetType::Spacer, buttons, "Gap");
    c.at(gap).slotFill = 1.0f;

    const int cancel = c.add(UIWidgetType::Button, buttons, "Cancel");
    c.at(cancel).sizeX = 110.0f;
    c.radius(cancel, UIThemeSize::Small);
    c.role(cancel, "Normal Color", UIThemeRole::Background);
    c.role(cancel, "Hovered Color", UIThemeRole::Border);
    c.role(cancel, "Pressed Color", UIThemeRole::Border);
    const int cancelCap = c.caption(cancel, "Caption", "Cancel");

    const int ok = c.add(UIWidgetType::Button, buttons, "OK");
    c.at(ok).sizeX = 110.0f;
    c.radius(ok, UIThemeSize::Small);
    c.role(ok, "Normal Color", UIThemeRole::Accent);
    c.role(ok, "Hovered Color", UIThemeRole::Accent);
    c.role(ok, "Pressed Color", UIThemeRole::Accent);
    const int okCap = c.caption(ok, "Caption", "OK");
    // A caption binds to Text, which is the reading colour of the PAGE. This
    // one is not on the page, it is on the accent — 3.7:1 in light and 2.5:1 in
    // dark, which is the finding the contrast check made and could not fix,
    // because the role to write on an accent did not exist yet. It does now.
    c.role(okCap, "Color", UIThemeRole::AccentText);

    c.param("Title", title, "Text", "The question, in one line.");
    c.param("Message", msg, "Text", "The consequence, under it. Wraps on its own.");
    c.param("Confirm Label", okCap, "Text",
            "What the accepting button says. \"Delete\" beats \"OK\" — a button that "
            "names its action can be read without the title.");
    c.param("Cancel Label", cancelCap, "Text", "What the refusing button says.");
    c.param("Show Cancel", cancel, "Visible",
            "Off turns this into a message with one button, which is what an "
            "error dialog is.");

    graphOut = dialogGraph(ok, cancel);
    c.bake();
    return c;
}

// OnClicked(button) → Emit `event` (→ Hide Self). The dialog's chain, for any
// button; a refused link is a bug here and says so.
void emitOnClick(HorizonCode::Graph& g, int button, const char* event, float y, bool hideAfter)
{
    auto execOut = [](const HorizonCode::Node& n, int k)
    { return static_cast<int>(HorizonCode::signatureOf(n).execIns.size()) + k; };

    HorizonCode::Node ev;
    ev.id = g.nextId++; ev.type = HorizonCode::NodeType::Event;
    ev.s = "OnClicked"; ev.elem = button;
    ev.x = 0.0f; ev.y = y;
    g.nodes.push_back(ev);

    HorizonCode::Node emit;
    emit.id = g.nextId++; emit.type = HorizonCode::NodeType::EmitEvent;
    emit.s = event;
    emit.x = 260.0f; emit.y = y;
    g.nodes.push_back(emit);

    bool wired = g.connect(ev.id, execOut(ev, 0), emit.id, 0);
    if (hideAfter)
    {
        HorizonCode::Node hide;
        hide.id = g.nextId++; hide.type = HorizonCode::NodeType::HideSelf;
        hide.x = 520.0f; hide.y = y;
        g.nodes.push_back(hide);
        wired = wired && g.connect(emit.id, execOut(emit, 0), hide.id, 0);
    }
    if (!wired) std::fprintf(stderr, "  could not wire the %s chain\n", event);
}

// ── Game building blocks ─────────────────────────────────────────────────────
// The pieces nearly every game needs on its first day: a health bar, a
// dialogue box, a pause menu, a settings page, an inventory.
//
// Rule 1 above does NOT hold here, on purpose. A game's interface is part of
// its world, and a theme role is the opposite of that: it resolves against the
// default theme and gives every game the look of a desktop application. So
// these wear one fixed look — parchment, wood, bronze, an old book's type
// (GameArt.h) — as an example of what a game does with them: swap the five
// textures and the two fonts and the blocks are another game's.
//
// Rule 2 holds, and so does the dialog's: logic only EMITS. A pause menu that
// paused the game itself would have to know what pausing means in this game.
const glm::vec4 kInk      { 0.17f, 0.10f, 0.05f, 1.0f };   // writing on parchment
const glm::vec4 kInkSoft  { 0.38f, 0.26f, 0.13f, 1.0f };
const glm::vec4 kRubric   { 0.50f, 0.10f, 0.06f, 1.0f };   // the red a scribe writes names in
const glm::vec4 kGold     { 0.96f, 0.87f, 0.63f, 1.0f };   // writing on wood
const glm::vec4 kWood     { 0.15f, 0.095f, 0.055f, 1.0f };
const glm::vec4 kBronze   { 0.60f, 0.42f, 0.16f, 1.0f };
const glm::vec4 kBlood    { 0.66f, 0.11f, 0.08f, 1.0f };
const glm::vec4 kNone     { 0.0f, 0.0f, 0.0f, 0.0f };
const glm::vec4 kGameFocus{ 1.0f, 0.84f, 0.40f, 0.40f };
const glm::vec4 kGameDim  { 0.05f, 0.03f, 0.01f, 0.62f };

void color(Comp& c, int id, const char* prop, const glm::vec4& v)
{ c.prop(id, prop, UIPropValue::ofColor(v)); }

int gameText(Comp& c, int parent, const char* name, const std::string& text, float size,
             const glm::vec4& col, bool caps = false)
{
    const int id = c.add(UIWidgetType::Text, parent, name);
    c.str(id, "Text", text);
    c.num(id, "FontSize", size);
    c.str(id, "Font", caps ? GameArt::kFontCaps : GameArt::kFont);
    color(c, id, "Color", col);
    return id;
}

// A 9-slice picture filling its parent: the parchment under a card, the
// plaque under a button's caption. Never takes the pointer.
int sliced(Comp& c, int parent, const char* name, const char* texture, float slice, bool fillCentre = true)
{
    const int id = c.add(UIWidgetType::Image, parent, name);
    c.fill(id);
    c.str(id, "Texture", texture);
    for (const char* side : { "Slice Left", "Slice Top", "Slice Right", "Slice Bottom" })
        c.num(id, side, slice);
    c.flag(id, "Slice Fill Centre", fillCentre);
    c.at(id).hitTestable = false;
    return id;
}

// A sheet of parchment to put things on. A Panel that draws nothing, with the
// picture as its first child, because a picture takes no children.
int sheet(Comp& c, int parent, const char* name)
{
    const int id = c.add(UIWidgetType::Panel, parent, name);
    color(c, id, "Color", kNone);
    sliced(c, id, "Parchment", GameArt::kParchment, GameArt::kParchmentSlice);
    return id;
}

int rule(Comp& c, int parent, float y, float inset)
{
    const int id = c.add(UIWidgetType::Image, parent, "Rule");
    c.strip(id, y, 12.0f, inset, inset);
    c.str(id, "Texture", GameArt::kDivider);
    c.at(id).hitTestable = false;
    return id;
}

// A menu button: a wooden plaque. The state effects are the button's and its
// children wear them, so the plaque brightens under the pointer and sinks when
// pressed. Focused is what a gamepad player sees: without it the pad moves a
// cursor nobody can find.
int gameButton(Comp& c, int parent, const char* name, const std::string& text, int& caption)
{
    const int id = c.add(UIWidgetType::Button, parent, name);
    c.at(id).sizeY = 48.0f;
    for (const char* p : { "Normal Color", "Hovered Color", "Pressed Color" }) color(c, id, p, kNone);
    auto& fx = c.at(id).stateEffects;
    fx[static_cast<int>(UIEffectState::Hovered)].tint    = { 1.0f, 0.90f, 0.60f, 0.22f };
    fx[static_cast<int>(UIEffectState::Pressed)].offsetY = 2.0f;
    fx[static_cast<int>(UIEffectState::Pressed)].tint    = { 0.0f, 0.0f, 0.0f, 0.20f };
    fx[static_cast<int>(UIEffectState::Focused)].tint    = kGameFocus;
    fx[static_cast<int>(UIEffectState::Focused)].scale   = 1.03f;
    sliced(c, id, "Plaque", GameArt::kPlaque, GameArt::kPlaqueSlice);
    caption = gameText(c, id, "Caption", text, 22.0f, kGold);
    c.fill(caption);
    c.whole(caption, "Align H", 1); c.whole(caption, "Align V", 1);
    c.at(caption).hitTestable = false;
    return id;
}

// A bar in a bronze frame and an optional number on it. Small on purpose: it
// is a HUD piece and equally the plate of a World Widget component over an
// enemy's head.
Comp healthBar()
{
    Comp c(220.0f, 26.0f);
    const int bar = c.add(UIWidgetType::ProgressBar, 0, "Bar");
    c.fill(bar, 4.0f, 4.0f, 4.0f, 4.0f);
    c.num(bar, "Value", 0.75f);
    color(c, bar, "Back Color", { 0.10f, 0.04f, 0.03f, 0.90f });
    color(c, bar, "Fill Color", kBlood);
    c.at(bar).cornerRadius = glm::vec4(2.0f);
    sliced(c, 0, "Frame", GameArt::kFrame, GameArt::kFrameSlice, false);

    const int label = gameText(c, 0, "Label", "75 / 100", 15.0f, kGold);
    c.fill(label);
    c.whole(label, "Align H", 1); c.whole(label, "Align V", 1);
    c.at(label).hitTestable = false;
    c.at(label).visible = false;

    c.t.description = "A health bar in a bronze frame: a fill from 0 to 1 and an optional number on it. "
                      "Works on a HUD and as the widget of a World Widget component.";
    c.param("Value", bar, "Value",
            "How full, from 0 to 1. Health divided by maximum health.");
    c.param("Fill Color", bar, "Fill Color", "The bar. Red for health, blue for mana, yellow for stamina.");
    c.param("Back Color", bar, "Back Color", "What shows where the bar is empty.");
    c.param("Label", label, "Text", "The number on the bar, e.g. \"75 / 100\".");
    c.param("Show Label", label, "Visible", "Whether the number is drawn. Off by default.");
    return c;
}

// Who speaks, what they say, and how to go on. Clicking anywhere on it — or
// the pad's accept button, it holds the start focus — emits "Advanced"; which
// line comes next is the game's dialogue system's business.
Comp dialogueBox(HorizonCode::Graph& graphOut)
{
    Comp c(720.0f, 190.0f);
    const int card = sheet(c, 0, "Card");
    c.fill(card);

    const int speaker = gameText(c, card, "Speaker", "Speaker", 24.0f, kRubric, true);
    c.strip(speaker, 20.0f, 30.0f, 34.0f, 34.0f);
    rule(c, card, 52.0f, 30.0f);

    const int line = gameText(c, card, "Line", "What they say goes here.", 20.0f, kInk);
    c.fill(line, 34.0f, 70.0f, 34.0f, 50.0f);
    c.flag(line, "WordWrap", true);

    const int hint = c.add(UIWidgetType::HorizontalBox, card, "Hint");
    { UIElement& e = c.at(hint);
      uiSetAnchorPreset(e, 11);            // whole bottom side
      uiSetAnchorInsetsX(e, 34.0f, 34.0f);
      e.pivotY = 1.0f; e.posY = -20.0f; e.sizeY = 24.0f; }
    c.num(hint, "Padding", 0.0f);
    c.num(hint, "Spacing", 8.0f);
    const int gap = c.add(UIWidgetType::Spacer, hint, "Gap");
    c.at(gap).slotFill = 1.0f;
    const int key = c.add(UIWidgetType::InputGlyph, hint, "Key");
    c.num(key, "FontSize", 14.0f);
    color(c, key, "Color", kWood);
    color(c, key, "Text Color", kGold);
    // Hidden until it is told which action: a keycap reading "?" is a bug report.
    c.at(key).visible = false;
    const int cont = gameText(c, hint, "Continue", "Continue", 17.0f, kInkSoft);
    c.at(cont).sizeX = 90.0f;
    c.whole(cont, "Align V", 1);

    // Last, so it lies over everything: the whole box is the button.
    const int advance = c.add(UIWidgetType::Button, card, "Advance");
    c.fill(advance);
    for (const char* p : { "Normal Color", "Hovered Color", "Pressed Color" }) color(c, advance, p, kNone);
    c.t.startFocus = advance;

    c.t.description = "A dialogue box on parchment: the speaker's name, the line, and a hint how to continue. "
                      "Emits \"Advanced\" on a click or the accept button; it shows no next line itself.";
    c.param("Speaker", speaker, "Text", "Who is talking.");
    c.param("Text", line, "Text", "The line. Wraps on its own.");
    c.param("Continue Label", cont, "Text", "The word beside the key, e.g. \"Continue\".");
    c.param("Continue Action", key, "Input Action",
            "The Input Action that advances. The keycap shows its key or pad button "
            "for the device in the player's hand.");
    c.param("Show Key", key, "Visible", "Whether the keycap is drawn. Switch it on with Continue Action.");
    c.param("Show Hint", hint, "Visible", "Off for a line the player cannot skip.");

    emitOnClick(graphOut, advance, "Advanced", 0.0f, false);
    return c;
}

// The darkened screen and the sheet in its middle that the two full-screen
// blocks share. Inside a Safe Area: a notch or a TV's overscan must not eat a button.
int gameScreenCard(Comp& c, float w, float h, const std::string& titleText, int& title)
{
    const int dim = c.add(UIWidgetType::Panel, 0, "Dim");
    c.fill(dim);
    color(c, dim, "Color", kGameDim);
    const int safe = c.add(UIWidgetType::SafeArea, dim, "Safe");
    c.fill(safe);
    const int card = sheet(c, safe, "Card");
    { UIElement& e = c.at(card);
      uiSetAnchorPreset(e, 5);             // the middle
      e.pivotX = e.pivotY = 0.5f; e.posX = e.posY = 0.0f; e.sizeX = w; e.sizeY = h; }
    title = gameText(c, card, "Title", titleText, 34.0f, kInk, true);
    c.strip(title, 26.0f, 42.0f, 34.0f, 34.0f);
    c.whole(title, "Align H", 1);
    rule(c, card, 72.0f, 60.0f);
    return card;
}

// Resume, Settings, Quit. Shown with Create Widget → Show Modal, which is what
// keeps the pad inside it; Resume holds the start focus.
Comp pauseMenu(HorizonCode::Graph& graphOut)
{
    Comp c(1280.0f, 720.0f);
    int title = 0;
    const int card = gameScreenCard(c, 400.0f, 330.0f, "Paused", title);

    const int box = c.add(UIWidgetType::VerticalBox, card, "Buttons");
    c.fill(box, 50.0f, 104.0f, 50.0f, 44.0f);
    c.num(box, "Padding", 0.0f);
    c.num(box, "Spacing", 14.0f);
    int resumeCap = 0, settingsCap = 0, quitCap = 0;
    const int resume   = gameButton(c, box, "Resume", "Resume", resumeCap);
    const int settings = gameButton(c, box, "Settings", "Settings", settingsCap);
    const int quit     = gameButton(c, box, "Quit", "Quit", quitCap);
    c.t.startFocus = resume;

    c.t.description = "A pause menu: Resume, Settings, Quit on a sheet of parchment over the darkened game. "
                      "Show it modal. It emits \"Resumed\" (and hides), \"SettingsRequested\" and "
                      "\"QuitRequested\"; pausing and quitting are the game's to do.";
    c.param("Title", title, "Text", "The heading. \"Paused\".");
    c.param("Resume Label", resumeCap, "Text", "What the first button says.");
    c.param("Settings Label", settingsCap, "Text", "What the second button says.");
    c.param("Quit Label", quitCap, "Text", "What the last button says. \"Main Menu\" in a game with one.");
    c.param("Show Settings", settings, "Visible", "Off for a game without a settings page.");

    emitOnClick(graphOut, resume,   "Resumed",           0.0f,   true);
    emitOnClick(graphOut, settings, "SettingsRequested", 200.0f, false);
    emitOnClick(graphOut, quit,     "QuitRequested",     400.0f, false);
    return c;
}

// Two volumes, two switches, a quality choice, Apply and Back. The page holds
// the controls and says when to read them; applying a setting is Settings.*'s
// job, in the graph of whoever shows this.
Comp settingsPage(HorizonCode::Graph& graphOut)
{
    Comp c(1280.0f, 720.0f);
    int title = 0;
    const int card = gameScreenCard(c, 600.0f, 480.0f, "Settings", title);

    const int rows = c.add(UIWidgetType::VerticalBox, card, "Rows");
    c.fill(rows, 54.0f, 104.0f, 54.0f, 110.0f);
    c.num(rows, "Padding", 0.0f);
    c.num(rows, "Spacing", 8.0f);
    auto row = [&](const char* rowName, const char* labelText, UIWidgetType type, const char* controlName)
    {
        const int line = c.add(UIWidgetType::HorizontalBox, rows, rowName);
        c.at(line).sizeY = 40.0f;
        c.num(line, "Padding", 0.0f);
        c.num(line, "Spacing", 12.0f);
        const int label = gameText(c, line, "Label", labelText, 21.0f, kInk);
        c.at(label).sizeX = 190.0f;
        c.whole(label, "Align V", 1);
        const int control = c.add(type, line, controlName);
        c.at(control).slotFill = 1.0f;
        c.at(control).stateEffects[static_cast<int>(UIEffectState::Focused)].tint = kGameFocus;
        return control;
    };
    auto slider = [&](const char* rowName, const char* labelText, const char* name)
    {
        const int s = row(rowName, labelText, UIWidgetType::Slider, name);
        c.num(s, "Value", 0.8f);
        color(c, s, "Track Color", { 0.30f, 0.20f, 0.10f, 0.45f });
        color(c, s, "Fill Color", kBronze);
        color(c, s, "Handle Color", kRubric);
        return s;
    };
    // A box with a tick, not a switch: a switch is a phone's idea.
    auto toggle = [&](const char* rowName, const char* labelText, const char* name, bool on)
    {
        const int t = row(rowName, labelText, UIWidgetType::CheckBox, name);
        c.str(t, "Label", "");
        c.flag(t, "Checked", on);
        color(c, t, "Box Color", kWood);
        color(c, t, "Check Color", kGold);
        color(c, t, "Text Color", kInk);
        return t;
    };
    const int master     = slider("Master Row", "Master Volume", "MasterVolume");
    const int music      = slider("Music Row", "Music Volume", "MusicVolume");
    const int fullscreen = toggle("Fullscreen Row", "Fullscreen", "Fullscreen", true);
    const int vsync      = toggle("VSync Row", "VSync", "VSync", true);
    const int quality    = row("Quality Row", "Quality", UIWidgetType::ComboBox, "Quality");
    UIPropValue opts;
    opts.type = UIPropType::StringList;
    opts.list = { "Low", "Medium", "High", "Ultra" };
    c.prop(quality, "Options", opts);
    c.whole(quality, "Selected Index", 2);
    color(c, quality, "Back Color", kWood);
    color(c, quality, "Text Color", kGold);
    color(c, quality, "Highlight Color", kBronze);
    c.str(quality, "Font", GameArt::kFont);
    c.num(quality, "FontSize", 19.0f);
    c.at(quality).cornerRadius = glm::vec4(4.0f);
    c.t.startFocus = master;

    const int buttons = c.add(UIWidgetType::HorizontalBox, card, "Buttons");
    { UIElement& e = c.at(buttons);
      uiSetAnchorPreset(e, 11);            // whole bottom side
      uiSetAnchorInsetsX(e, 54.0f, 54.0f);
      e.pivotY = 1.0f; e.posY = -44.0f; e.sizeY = 48.0f; }
    c.num(buttons, "Padding", 0.0f);
    c.num(buttons, "Spacing", 12.0f);
    const int gap = c.add(UIWidgetType::Spacer, buttons, "Gap");
    c.at(gap).slotFill = 1.0f;
    int backCap = 0, applyCap = 0;
    const int back  = gameButton(c, buttons, "Back", "Back", backCap);
    c.at(back).sizeX = 140.0f;
    const int apply = gameButton(c, buttons, "Apply", "Apply", applyCap);
    c.at(apply).sizeX = 140.0f;

    c.t.description = "A settings page on parchment: master and music volume, fullscreen, VSync, quality. "
                      "Emits \"Applied\" and \"Closed\" (and hides on Back). Read the controls by name "
                      "(MasterVolume, MusicVolume, Fullscreen, VSync, Quality) and hand the values to Settings.";
    c.param("Title", title, "Text", "The heading.");
    c.param("Master Volume", master, "Value", "Where the first slider starts, 0 to 1.");
    c.param("Music Volume", music, "Value", "Where the second slider starts, 0 to 1.");
    c.param("Fullscreen", fullscreen, "Checked", "Whether the box starts ticked.");
    c.param("VSync", vsync, "Checked", "Whether the box starts ticked.");
    c.param("Quality Options", quality, "Options", "The quality levels, one per line.");
    c.param("Quality", quality, "Selected Index", "Which level is picked to start with, counting from zero.");
    c.param("Apply Label", applyCap, "Text", "What the accepting button says.");
    c.param("Back Label", backCap, "Text", "What the leaving button says.");

    emitOnClick(graphOut, apply, "Applied", 0.0f,   false);
    emitOnClick(graphOut, back,  "Closed",  200.0f, true);
    return c;
}

// One place in a pack: an icon, a count, a frame when it is the chosen one.
Comp inventorySlot()
{
    Comp c(64.0f, 64.0f);
    const int slot = c.add(UIWidgetType::Panel, 0, "Slot");
    c.fill(slot);
    color(c, slot, "Color", kNone);
    sliced(c, slot, "Recess", GameArt::kSlot, GameArt::kSlotSlice);

    const int icon = c.add(UIWidgetType::Image, slot, "Icon");
    c.fill(icon, 8.0f, 8.0f, 8.0f, 8.0f);
    c.at(icon).hitTestable = false;
    // An image without a picture is a white square: hidden until it has one.
    c.at(icon).visible = false;

    const int count = gameText(c, slot, "Count", "", 15.0f, kGold);
    c.fill(count, 4.0f, 4.0f, 8.0f, 5.0f);
    c.whole(count, "Align H", 2); c.whole(count, "Align V", 2);   // bottom right
    c.at(count).hitTestable = false;

    const int chosen = c.add(UIWidgetType::Panel, slot, "Selected");
    c.fill(chosen);
    color(c, chosen, "Color", kNone);
    c.at(chosen).cornerRadius = glm::vec4(6.0f);
    c.at(chosen).borderWidth = 2.0f;
    color(c, chosen, "Border Color", kGold);
    c.at(chosen).hitTestable = false;
    c.at(chosen).visible = false;

    c.t.description = "One inventory slot: an item's icon, how many, and a frame when selected. "
                      "The Inventory Grid is twenty of these.";
    c.param("Icon", icon, "Texture", "The item's picture.");
    c.param("Show Icon", icon, "Visible", "On for a slot that holds something.");
    c.param("Count", count, "Text", "How many, in the corner. Empty for a single item.");
    c.param("Selected", chosen, "Visible", "The frame around the chosen slot.");
    return c;
}

// Five by four slots under a title. Each slot is the Inventory Slot component,
// named "Slot 1" … "Slot 20": fill one in the designer through its parameters,
// or at runtime with Get Child Widget and the slot's own elements.
Comp inventoryGrid()
{
    constexpr int   kCols = 5, kRows = 4;
    constexpr float kSlot = 64.0f, kGap = 8.0f, kPad = 30.0f, kTitle = 78.0f;
    const float w = kPad * 2.0f + kCols * kSlot + (kCols - 1) * kGap;
    const float h = kTitle + kPad + kRows * kSlot + (kRows - 1) * kGap;
    Comp c(w, h);
    const int card = sheet(c, 0, "Card");
    c.fill(card);

    const int title = gameText(c, card, "Title", "Inventory", 26.0f, kInk, true);
    c.strip(title, 22.0f, 32.0f, kPad, kPad);
    c.whole(title, "Align H", 1);
    rule(c, card, 56.0f, 40.0f);

    const int grid = c.add(UIWidgetType::WrapBox, card, "Slots");
    c.fill(grid, kPad, kTitle, kPad, kPad);
    c.num(grid, "Padding", 0.0f);
    c.num(grid, "Spacing", kGap);
    c.num(grid, "Line Spacing", kGap);
    for (int i = 1; i <= kCols * kRows; ++i)
    {
        const std::string name = "Slot " + std::to_string(i);
        const int ref = c.add(UIWidgetType::WidgetRef, grid, name.c_str());
        c.str(ref, "Widget", "Engine/Widgets/Game/InventorySlot.hasset");
        c.at(ref).sizeX = kSlot; c.at(ref).sizeY = kSlot;
    }

    c.t.description = "An inventory: twenty Inventory Slot components, five across, on parchment under a title. "
                      "The slots are named \"Slot 1\" to \"Slot 20\".";
    c.param("Title", title, "Text", "The heading. \"Inventory\", \"Chest\", \"Shop\".");
    c.param("Show Title", title, "Visible", "Off for a bare grid.");
    return c;
}

// ── Example looks ────────────────────────────────────────────────────────────
// ONE screen — a card with a title, two bars, a slider, a check box, a text
// field and three buttons — in nine looks that share nothing but the tree.
// That is the argument: no look below has a texture or a material of its own,
// each is one row of this table (fonts from Engine/Fonts, colours, corners,
// borders, gradients, shadows, state effects), which is exactly what the
// Details panel offers. Open one, change the row's values by hand, and it is a
// tenth. Not a library to embed: screens to look at and copy from.
glm::vec4 hex(uint32_t rgb, float a = 1.0f)
{
    return { static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
             static_cast<float>(rgb & 0xFF) / 255.0f, a };
}

struct Look
{
    const char* name;                          // Examples/<name>.hasset
    const char* about;
    const char* titleFont; const char* bodyFont;
    float titleSize, bodySize;
    glm::vec4 page, pageTo;                    // the backdrop, top to bottom
    glm::vec4 card, cardTo, cardBorder;
    float cardBorderW, cardRadius;
    glm::vec4 shadow; float shadowBlur; glm::vec2 shadowOff;
    glm::vec4 bar, barTo;                      // a window's title strip; a = 0: none, the title sits on the card
    glm::vec4 title, text;
    glm::vec4 btn, btnTo, btnBorder, btnText;
    float btnBorderW, btnRadius;
    glm::vec4 btnShadow; glm::vec2 btnShadowOff;   // a = 0: none
    glm::vec4 accent, accentTo, accentText;    // the button that matters
    glm::vec4 field, fieldBorder;
    glm::vec4 track, health, energy, handle;
    glm::vec4 hoverTint, hoverGlow;            // a = 0: none
    float hoverSheen, hoverScale, pressY;
};

const Look kLooks[] = {
    { "MedievalStone", "Medieval again, without parchment: cut stone, iron and gilt letters.",
      "Engine/Fonts/Cinzel.hasset", "Engine/Fonts/Lora.hasset", 34.0f, 17.0f,
      hex(0x14161A), hex(0x2B2E35),
      hex(0x3C4048), hex(0x25272C), hex(0x8D929C), 3.0f, 4.0f,
      hex(0x000000, 0.7f), 24.0f, { 0.0f, 10.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0xE8C66A), hex(0xD8D4C8),
      hex(0x4B4F58), hex(0x2E3138), hex(0x9AA0AB), hex(0xE8C66A), 2.0f, 3.0f,
      hex(0x000000, 0.5f), { 0.0f, 3.0f },
      hex(0x7A1F1A), hex(0x4D100D), hex(0xF3DCA0),
      hex(0x1B1C20), hex(0x6B7079),
      hex(0x17181B), hex(0xB3261E), hex(0x2F6FB3), hex(0xC9CED8),
      hex(0xE8C66A, 0.16f), hex(0xE8C66A, 0.8f), 0.0f, 1.0f, 2.0f },
    { "SciFi", "A ship's console: thin cyan lines on dark glass, light along the edges.",
      "Engine/Fonts/Orbitron.hasset", "Engine/Fonts/ShareTechMono.hasset", 28.0f, 16.0f,
      hex(0x03070D), hex(0x0A1A2A),
      hex(0x08182A, 0.90f), hex(0x040C16, 0.94f), hex(0x29D3FF), 1.5f, 2.0f,
      hex(0x29D3FF, 0.35f), 30.0f, { 0.0f, 0.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0x7FE9FF), hex(0xA9D6E6),
      hex(0x29D3FF, 0.12f), hex(0x29D3FF, 0.03f), hex(0x29D3FF), hex(0x7FE9FF), 1.0f, 0.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0x29D3FF), hex(0x1280C8), hex(0x021018),
      hex(0x06131F), hex(0x1B6F8A),
      hex(0x0B2233), hex(0xFF3B6B), hex(0x29D3FF), hex(0xE6FBFF),
      hex(0, 0.0f), hex(0x7FE9FF, 1.0f), 0.5f, 1.0f, 1.0f },
    { "Modern", "A current app: white, soft shadow, wide corners, one blue.",
      "Engine/Fonts/Inter.hasset", "Engine/Fonts/Inter.hasset", 30.0f, 16.0f,
      hex(0xF3F5F8), hex(0xE3E8EF),
      hex(0xFFFFFF), hex(0xFFFFFF), hex(0xE3E7EE), 1.0f, 18.0f,
      hex(0x141E3C, 0.18f), 40.0f, { 0.0f, 16.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0x111827), hex(0x4B5563),
      hex(0xF1F3F7), hex(0xF1F3F7), hex(0xD9DEE7), hex(0x1F2937), 1.0f, 10.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0x2563EB), hex(0x1D4ED8), hex(0xFFFFFF),
      hex(0xF8FAFC), hex(0xD1D7E0),
      hex(0xE5E9F0), hex(0xEF4444), hex(0x2563EB), hex(0x1D4ED8),
      hex(0x000000, 0.06f), hex(0, 0.0f), 0.0f, 1.02f, 1.0f },
    { "RetroDesktop", "A desktop window of the early 2000s: blue title strip, beige body, bevelled buttons.",
      "Engine/Fonts/Inter.hasset", "Engine/Fonts/Inter.hasset", 16.0f, 15.0f,
      hex(0x3A6EA5), hex(0x6FA0DC),
      hex(0xECE9D8), hex(0xECE9D8), hex(0x0054E3), 3.0f, 8.0f,
      hex(0x000000, 0.45f), 12.0f, { 4.0f, 6.0f },
      hex(0x0A5FE0), hex(0x3A93FF),
      hex(0xFFFFFF), hex(0x000000),
      hex(0xFDFDFB), hex(0xDCD8C4), hex(0x003C74), hex(0x000000), 1.0f, 3.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0xFDFDFB), hex(0xC4D5F6), hex(0x000000),
      hex(0xFFFFFF), hex(0x7F9DB9),
      hex(0xCFCBB8), hex(0x37C837), hex(0x2F7BD9), hex(0x0054E3),
      hex(0xFFB000, 0.25f), hex(0, 0.0f), 0.0f, 1.0f, 1.0f },
    { "Cartoon", "A comic panel: thick black outlines, flat loud colours, buttons that bounce.",
      "Engine/Fonts/Bangers.hasset", "Engine/Fonts/Bangers.hasset", 44.0f, 21.0f,
      hex(0xFFD23F), hex(0xFF9F1C),
      hex(0xFFFDF2), hex(0xFFFDF2), hex(0x1B1B1B), 5.0f, 26.0f,
      hex(0x1B1B1B), 0.0f, { 9.0f, 9.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0xFF3D7F), hex(0x1B1B1B),
      hex(0x4DD0FF), hex(0x4DD0FF), hex(0x1B1B1B), hex(0x1B1B1B), 4.0f, 18.0f,
      hex(0x1B1B1B), { 4.0f, 4.0f },
      hex(0xFF3D7F), hex(0xFF6A3D), hex(0x1B1B1B),
      hex(0xFFFFFF), hex(0x1B1B1B),
      hex(0x1B1B1B), hex(0xFF3D3D), hex(0x35D461), hex(0xFFD23F),
      hex(0xFFFFFF, 0.15f), hex(0, 0.0f), 0.0f, 1.08f, 4.0f },
    { "Pixel", "An 8-bit menu: square corners, hard edges, a bitmap face.",
      "Engine/Fonts/PressStart2P.hasset", "Engine/Fonts/PressStart2P.hasset", 22.0f, 10.0f,
      hex(0x0F0F1B), hex(0x0F0F1B),
      hex(0x1F2A44), hex(0x1F2A44), hex(0xF4F4F4), 4.0f, 0.0f,
      hex(0x000000), 0.0f, { 6.0f, 6.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0xFFD866), hex(0xF4F4F4),
      hex(0x3B5DC9), hex(0x3B5DC9), hex(0xF4F4F4), hex(0xFFFFFF), 3.0f, 0.0f,
      hex(0x000000), { 3.0f, 3.0f },
      hex(0x38B764), hex(0x38B764), hex(0x0F0F1B),
      hex(0x0F0F1B), hex(0x94B0C2),
      hex(0x0F0F1B), hex(0xB13E53), hex(0x41A6F6), hex(0xF4F4F4),
      hex(0xFFFFFF, 0.2f), hex(0, 0.0f), 0.0f, 1.0f, 3.0f },
    { "Horror", "Something in the cellar: near black, dried red, a light that comes from the edges.",
      "Engine/Fonts/Creepster.hasset", "Engine/Fonts/SpecialElite.hasset", 40.0f, 16.0f,
      hex(0x050505), hex(0x1A0505),
      hex(0x140D0D), hex(0x070505), hex(0x5C0F0F), 2.0f, 3.0f,
      hex(0x8A0A12, 0.5f), 40.0f, { 0.0f, 0.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0xC1121F), hex(0xB9A9A0),
      hex(0x1C1212), hex(0x120B0B), hex(0x5C0F0F), hex(0xD9C8BD), 1.0f, 2.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0x7A0C12), hex(0x3D0508), hex(0xF2E3D9),
      hex(0x0A0707), hex(0x3A1A1A),
      hex(0x0A0707), hex(0x9B0F18), hex(0x5A6B3A), hex(0xB9A9A0),
      hex(0, 0.0f), hex(0xE01020, 1.0f), 0.0f, 1.0f, 1.0f },
    { "Neon", "A night arcade: violet dark, magenta tubes, pill buttons that light up.",
      "Engine/Fonts/Orbitron.hasset", "Engine/Fonts/Rajdhani.hasset", 30.0f, 19.0f,
      hex(0x1A0B2E), hex(0x3D0B52),
      hex(0x160A2D, 0.92f), hex(0x1E0B3A, 0.92f), hex(0xFF2BD6), 2.0f, 14.0f,
      hex(0xFF2BD6, 0.55f), 36.0f, { 0.0f, 0.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0xFFE14D), hex(0xE7D5FF),
      hex(0xFF2BD6, 0.14f), hex(0x7A3CFF, 0.14f), hex(0xFF2BD6), hex(0xFF8BEA), 2.0f, 22.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0xFF2BD6), hex(0xFF8A3D), hex(0x1A0B2E),
      hex(0x120826), hex(0x7A3CFF),
      hex(0x120826), hex(0xFF2BD6), hex(0x2BF0FF), hex(0xFFE14D),
      hex(0, 0.0f), hex(0x2BF0FF, 1.0f), 0.6f, 1.03f, 1.0f },
    { "Typewriter", "A file on a desk: paper, ink, a typewriter's face, nothing rounded.",
      "Engine/Fonts/SpecialElite.hasset", "Engine/Fonts/SpecialElite.hasset", 30.0f, 16.0f,
      hex(0x2B2925), hex(0x1C1A17),
      hex(0xEFE6D2), hex(0xE2D6BB), hex(0x2B2925), 1.0f, 1.0f,
      hex(0x000000, 0.5f), 18.0f, { 3.0f, 8.0f },
      hex(0, 0.0f), hex(0, 0.0f),
      hex(0x1C1A17), hex(0x3A352C),
      hex(0xEFE6D2), hex(0xEFE6D2), hex(0x2B2925), hex(0x1C1A17), 2.0f, 0.0f,
      hex(0, 0.0f), { 0.0f, 0.0f },
      hex(0x1C1A17), hex(0x1C1A17), hex(0xEFE6D2),
      hex(0xF7F0DF), hex(0x6B6252),
      hex(0xCFC3A6), hex(0x8C2F1E), hex(0x2F4B5C), hex(0x1C1A17),
      hex(0x000000, 0.10f), hex(0, 0.0f), 0.0f, 1.0f, 1.0f },
};

Comp exampleScreen(const Look& L)
{
    constexpr float kCardW = 560.0f, kCardH = 400.0f;
    Comp c(960.0f, 600.0f);
    c.t.scaleMode = UICanvasScaleMode::FitInside;   // a whole screen, not a component in a slot

    // Top-left anchored inside the parent: the card's own grid.
    const auto place = [&](int id, float x, float y, float w, float h)
    {
        UIElement& e = c.at(id);
        uiSetAnchorPreset(e, 0);
        e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
    };
    // A fill that runs from `from` at the top to `to` at the bottom.
    const auto surface = [&](int id, const char* colorProp, const glm::vec4& from, const glm::vec4& to,
                             float angle = 0.0f)
    {
        color(c, id, colorProp, from);
        if (from == to) return;
        c.flag(id, "Gradient", true);
        color(c, id, "Gradient Color", to);
        c.num(id, "Gradient Angle", angle);
    };
    const auto outline = [&](int id, const glm::vec4& col, float width, float radius)
    {
        c.at(id).cornerRadius = glm::vec4(radius);
        c.at(id).borderWidth  = width;
        color(c, id, "Border Color", col);
    };
    const auto shadow = [&](int id, const glm::vec4& col, float blur, const glm::vec2& off)
    {
        if (col.a <= 0.0f) return;
        c.flag(id, "Shadow", true);
        color(c, id, "Shadow Color", col);
        c.num(id, "Shadow Blur", blur);
        c.prop(id, "Shadow Offset", UIPropValue::ofVec2(off));
    };
    const auto text = [&](int parent, const char* name, const std::string& s, const char* font,
                          float size, const glm::vec4& col)
    {
        const int id = c.add(UIWidgetType::Text, parent, name);
        c.str(id, "Text", s);
        c.str(id, "Font", font);
        c.num(id, "FontSize", size);
        color(c, id, "Color", col);
        c.whole(id, "Align V", 1);
        c.at(id).hitTestable = false;
        return id;
    };

    const int page = c.add(UIWidgetType::Panel, 0, "Page");
    c.fill(page);
    surface(page, "Color", L.page, L.pageTo);

    const int card = c.add(UIWidgetType::Panel, page, "Card");
    { UIElement& e = c.at(card);
      uiSetAnchorPreset(e, 5);             // the middle
      e.pivotX = e.pivotY = 0.5f; e.posX = e.posY = 0.0f; e.sizeX = kCardW; e.sizeY = kCardH; }
    surface(card, "Color", L.card, L.cardTo);
    outline(card, L.cardBorder, L.cardBorderW, L.cardRadius);
    shadow(card, L.shadow, L.shadowBlur, L.shadowOff);

    // The title: on a window's strip where the look has one, else on the card.
    int title = 0;
    if (L.bar.a > 0.0f)
    {
        const int bar = c.add(UIWidgetType::Panel, card, "Title Bar");
        c.strip(bar, L.cardBorderW, 32.0f, L.cardBorderW, L.cardBorderW);
        surface(bar, "Color", L.bar, L.barTo, 90.0f);   // left to right, as such strips ran
        c.at(bar).cornerRadius = glm::vec4(std::max(0.0f, L.cardRadius - L.cardBorderW));
        title = text(bar, "Title", "Character", L.titleFont, L.titleSize, L.title);
        c.fill(title, 12.0f, 0.0f, 44.0f, 0.0f);
        const int close = c.add(UIWidgetType::Button, bar, "Close");
        { UIElement& e = c.at(close);
          uiSetAnchorPreset(e, 2);         // top right
          e.pivotX = 1.0f; e.pivotY = 0.0f; e.posX = -5.0f; e.posY = 5.0f; e.sizeX = 22.0f; e.sizeY = 22.0f; }
        color(c, close, "Normal Color", hex(0xC9341A));
        color(c, close, "Hovered Color", hex(0xD9452A));
        color(c, close, "Pressed Color", hex(0xA32A14));
        outline(close, hex(0xFFFFFF), 1.0f, 3.0f);
        const int x = text(close, "X", "x", L.bodyFont, 14.0f, hex(0xFFFFFF));
        c.fill(x);
        c.whole(x, "Align H", 1);
    }
    else
    {
        title = text(card, "Title", "Character", L.titleFont, L.titleSize, L.title);
        c.strip(title, 22.0f, 52.0f, 40.0f, 40.0f);   // stretched, so Align H has a width to centre in
        c.whole(title, "Align H", 1);
    }
    const int sub = text(card, "Subtitle", "The same screen in another look.", L.bodyFont, L.bodySize, L.text);
    c.strip(sub, 74.0f, 24.0f, 40.0f, 40.0f);
    c.whole(sub, "Align H", L.bar.a > 0.0f ? 0 : 1);

    const auto label = [&](const char* name, const char* s, float y)
    { place(text(card, name, s, L.bodyFont, L.bodySize, L.text), 40.0f, y, 110.0f, 26.0f); };
    const auto bar = [&](const char* name, float y, float value, const glm::vec4& fill)
    {
        const int id = c.add(UIWidgetType::ProgressBar, card, name);
        place(id, 160.0f, y + 3.0f, 360.0f, 20.0f);
        c.num(id, "Value", value);
        color(c, id, "Back Color", L.track);
        color(c, id, "Fill Color", fill);
        outline(id, L.fieldBorder, std::min(L.btnBorderW, 2.0f), std::min(L.btnRadius, 10.0f));
        return id;
    };
    label("Health Label", "Health", 116.0f);
    const int health = bar("Health", 116.0f, 0.72f, L.health);
    label("Energy Label", "Energy", 152.0f);
    const int energy = bar("Energy", 152.0f, 0.45f, L.energy);

    label("Volume Label", "Volume", 192.0f);
    const int volume = c.add(UIWidgetType::Slider, card, "Volume");
    place(volume, 160.0f, 192.0f, 360.0f, 26.0f);
    c.num(volume, "Value", 0.6f);
    color(c, volume, "Track Color", L.track);
    color(c, volume, "Fill Color", L.accent);
    color(c, volume, "Handle Color", L.handle);

    const int hard = c.add(UIWidgetType::CheckBox, card, "Hard Mode");
    place(hard, 40.0f, 244.0f, 200.0f, 28.0f);
    c.str(hard, "Label", "Hard mode");
    c.flag(hard, "Checked", true);
    c.str(hard, "Font", L.bodyFont);
    c.num(hard, "FontSize", L.bodySize);
    color(c, hard, "Box Color", L.field);
    color(c, hard, "Check Color", L.energy);   // not the accent: one look's accent is its field's white
    color(c, hard, "Text Color", L.text);

    const int name = c.add(UIWidgetType::TextInput, card, "Name");
    place(name, 260.0f, 240.0f, 260.0f, 36.0f);
    c.str(name, "Text", "Alex");
    c.str(name, "Placeholder", "Name");
    c.str(name, "Font", L.bodyFont);
    c.num(name, "FontSize", L.bodySize);
    color(c, name, "Back Color", L.field);
    color(c, name, "Text Color", L.text);
    outline(name, L.fieldBorder, std::max(1.0f, std::min(L.btnBorderW, 3.0f)), std::min(L.btnRadius, 10.0f));

    // Three buttons; the first is the one that matters. What they do under the
    // pointer, when pressed and with the pad's focus is the look's as well.
    const auto button = [&](const char* nm, const char* s, float x, bool primary, int& caption)
    {
        const int id = c.add(UIWidgetType::Button, card, nm);
        place(id, x, 322.0f, 150.0f, 46.0f);
        const glm::vec4& from = primary ? L.accent : L.btn;
        surface(id, "Normal Color", from, primary ? L.accentTo : L.btnTo);
        color(c, id, "Hovered Color", from);
        color(c, id, "Pressed Color", from);
        outline(id, L.btnBorder, L.btnBorderW, L.btnRadius);
        shadow(id, L.btnShadow, 0.0f, L.btnShadowOff);
        auto& fx = c.at(id).stateEffects;
        UIStateEffect& hover = fx[static_cast<int>(UIEffectState::Hovered)];
        hover.tint = L.hoverTint.a > 0.0f ? L.hoverTint : hover.tint;
        hover.glow = L.hoverGlow.a > 0.0f ? L.hoverGlow : hover.glow;
        hover.sheen = L.hoverSheen;
        hover.scale = L.hoverScale;
        UIStateEffect& pressed = fx[static_cast<int>(UIEffectState::Pressed)];
        pressed.offsetY = L.pressY;
        pressed.tint = { 0.0f, 0.0f, 0.0f, 0.18f };
        UIStateEffect& focused = fx[static_cast<int>(UIEffectState::Focused)];
        focused.glow = { L.title.r, L.title.g, L.title.b, 0.9f };
        fx[static_cast<int>(UIEffectState::Disabled)].desaturate = 1.0f;
        caption = text(id, "Caption", s, L.bodyFont, L.bodySize + 2.0f, primary ? L.accentText : L.btnText);
        c.fill(caption);
        c.whole(caption, "Align H", 1);
        return id;
    };
    int startCap = 0, optionsCap = 0, quitCap = 0;
    const int start = button("Start", "Start", 40.0f, true, startCap);
    button("Options", "Options", 205.0f, false, optionsCap);
    button("Quit", "Quit", 370.0f, false, quitCap);
    c.t.startFocus = start;

    c.t.description = std::string(L.about) + " One of nine example looks of the same screen "
                      "(Engine/Widgets/Examples): no textures, no materials, only what the Details panel sets.";
    c.param("Title", title, "Text", "The heading.");
    c.param("Subtitle", sub, "Text", "The line under the heading.");
    c.param("Health", health, "Value", "The first bar, from 0 to 1.");
    c.param("Energy", energy, "Value", "The second bar, from 0 to 1.");
    c.param("Start Label", startCap, "Text", "What the first button says.");
    c.param("Options Label", optionsCap, "Text", "What the second button says.");
    c.param("Quit Label", quitCap, "Text", "What the last button says.");
    return c;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: widget_gen <output-dir>\n");
        return 2;
    }
    const std::string outDir = argv[1];
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    ContentManager cm(outDir);

    // What the game blocks are dressed in. <out-dir> is EngineContent/Widgets,
    // so the art lands in EngineContent/UI and the fonts come from EditorDeps/Fonts.
    const std::filesystem::path engineContent = std::filesystem::absolute(outDir).lexically_normal().parent_path();
    const bool artOk = GameArt::write(engineContent, engineContent.parent_path() / "Fonts");

    HorizonCode::Graph dialogLogic, dialogueLogic, pauseLogic, settingsLogic;
    struct Entry { const char* name; Comp comp; const HorizonCode::Graph* graph; };
    std::vector<Entry> entries;
    entries.push_back({ "FormRowText",   formRowText(),   nullptr });
    entries.push_back({ "FormRowToggle", formRowToggle(), nullptr });
    entries.push_back({ "FormRowChoice", formRowChoice(), nullptr });
    entries.push_back({ "SectionHeader", sectionHeader(), nullptr });
    entries.push_back({ "Card",          card(),          nullptr });
    entries.push_back({ "ListRow",       listRow(),       nullptr });
    entries.push_back({ "TitleBar",      titleBar(),      nullptr });
    entries.push_back({ "Toolbar",       toolbar(),       nullptr });
    entries.push_back({ "StatusBar",     statusBar(),     nullptr });
    entries.push_back({ "SearchField",   searchField(),   nullptr });
    entries.push_back({ "EmptyState",    emptyState(),    nullptr });
    entries.push_back({ "DialogFrame",   dialogFrame(dialogLogic), &dialogLogic });
    // Appended, never inserted: the index IS the UUID (kWidgetBaseHi + index),
    // so moving a line up here renames two assets at once and every project
    // that referenced them points at the wrong one.
    entries.push_back({ "Divider",       divider(),       nullptr });
    entries.push_back({ "Badge",         badge(),         nullptr });
    // The game building blocks (Thema 342). Their folder is what the designer's
    // palette tells them apart by: Game/ is offered in game projects, the rest
    // in application projects.
    std::filesystem::create_directories(std::filesystem::path(outDir) / "Game", ec);
    entries.push_back({ "Game/HealthBar",     healthBar(),     nullptr });
    entries.push_back({ "Game/DialogueBox",   dialogueBox(dialogueLogic), &dialogueLogic });
    entries.push_back({ "Game/PauseMenu",     pauseMenu(pauseLogic),      &pauseLogic });
    entries.push_back({ "Game/SettingsPage",  settingsPage(settingsLogic), &settingsLogic });
    entries.push_back({ "Game/InventorySlot", inventorySlot(), nullptr });
    entries.push_back({ "Game/InventoryGrid", inventoryGrid(), nullptr });
    // One screen in nine looks (see kLooks). Whole screens to open and copy
    // from; the palette offers none of them.
    std::filesystem::create_directories(std::filesystem::path(outDir) / "Examples", ec);
    std::vector<std::string> exampleNames;
    exampleNames.reserve(std::size(kLooks));   // the entries keep pointers into it
    for (const Look& look : kLooks)
    {
        exampleNames.push_back(std::string("Examples/") + look.name);
        entries.push_back({ exampleNames.back().c_str(), exampleScreen(look), nullptr });
    }

    int ok = 0, index = 0;
    for (const Entry& e : entries)
    {
        UIWidgetAsset a;
        a.type      = HE::AssetType::Widget;
        a.name      = std::filesystem::path(e.name).filename().string();
        a.path      = std::string(e.name) + ".hasset";
        a.id        = HE::UUID{ kWidgetBaseHi + static_cast<uint64_t>(index),
                                0x0000000000000001ULL };
        a.treeJson  = uiWidgetTreeToJson(e.comp.t);
        a.graphJson = e.graph ? HorizonCode::toJson(*e.graph) : std::string();

        // A component with no parameters is a picture. Said here rather than
        // trusted, because the whole point of the library is that these can be
        // told what to say, and a forgotten param() call is invisible otherwise.
        if (e.comp.t.params.empty())
            std::fprintf(stderr, "  %-14s WARNING: declares no parameters\n", e.name);

        if (cm.saveAsset(a))
        {
            std::printf("  %-14s %2zu elements  %2zu parameters%s\n",
                        e.name, e.comp.t.elements.size(), e.comp.t.params.size(),
                        e.graph ? "  + logic" : "");
            ++ok;
        }
        else
            std::fprintf(stderr, "  FAILED to write %s.hasset\n", e.name);
        ++index;
    }

    std::printf("widget_gen: wrote %d/%zu components to %s\n",
                ok, entries.size(), outDir.c_str());
    return ok == static_cast<int>(entries.size()) && artOk ? 0 : 1;
}
