#include "doctest.h"

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Hpak/ProjectExporter.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <HorizonCode/HorizonCode.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/HorizonWorld.h>
#include <UIWidget/WidgetManager.h>
#include <MaterialGraph/MaterialGraph.h>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetTree.h>

#include <filesystem>
#include <string>
#include <vector>

// The process id, for the per-run temp directory names below — and, on POSIX,
// kill(pid, 0) to tell a leftover of a finished run from one still in use.
#include <cerrno>
#ifdef _WIN32
#  include <process.h>
#  define HE_TEST_GETPID _getpid
#else
#  include <signal.h>
#  include <unistd.h>
#  define HE_TEST_GETPID getpid
#endif

// ═══ Welle 1, die Abnahme: eine Todo-App ═════════════════════════════════════
// docs/he-apps-plan.md names a todo app as what Wave 1 has to be able to build.
// It is the acceptance because it is ordinary: a text field, a button, a list
// that grows and shrinks, and a row that can delete itself. Nothing exotic, and
// every part of it goes through the paths a real application would use — a
// widget asset per screen, a widget asset per ROW, HorizonCode graphs, and the
// runtime API those graphs call.
//
// What this file proves: the VOCABULARY is sufficient. It builds the app the way
// an author would, drives it with real pointer input, and asks what is on
// screen. What it does not prove is the packaged build's idle cost — that needs
// an exported binary and a clock, and it is measured outside the test suite.

using namespace HorizonCode;
namespace NT_ = HorizonCode;
using P = HorizonCode::PinType;
using NT = HorizonCode::NodeType;

namespace
{
    // ── One process, one temp directory ─────────────────────────────────────
    // $TMPDIR is per USER, not per test run, so a fixed name under it is a name
    // two he_tests processes on this machine SHARE: another worktree's ctest, a
    // developer's -tc= run beside CI's, the same suite started twice.
    //
    // That is not a tidiness argument, it is the bug it caused. Everything below
    // remove_all()s its directory before filling it, and the boot probe leaves a
    // real application running in one for minutes while the backend compiles its
    // pipelines. A second run arriving inside that window unlinks the first
    // run's boot.log out from under it. The first process keeps writing to an
    // inode with no name — its stdout is a FILE, so it is fully buffered and
    // nothing has reached the disk yet — and at exit it flushes the whole log
    // into nowhere. The probe then reads the fresh, empty boot.log the second
    // run created and reports "did not reach a clean exit" about an application
    // that shut down perfectly: exit code 1, an empty log, a screenshot present,
    // and no crash anywhere to find.
    //
    // The pid is the suffix rather than a random token so a directory left
    // behind can still be traced back to the run that left it.
    std::string ownTempName(const std::string& name)
    {
        return name + "_p" + std::to_string(static_cast<long long>(HE_TEST_GETPID()));
    }
    std::filesystem::path ownTempDir(const std::string& name)
    {
        return std::filesystem::temp_directory_path() / ownTempName(name);
    }

    // …and the price of the suffix, paid: the exports below are deliberately
    // LEFT BEHIND so they can be launched by hand, and a name that used to be
    // reused is now a new ~200 MB directory per run. So each run clears out the
    // ones whose process is gone — and only those. Sweeping a directory that
    // still has an owner would be the very collision this suffix exists to stop,
    // so a pid that is still alive (or that we cannot ask about) is left alone.
    void sweepDeadTempDirs(const std::string& prefix)
    {
#ifndef _WIN32
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(
                 std::filesystem::temp_directory_path(), ec))
        {
            const std::string name = e.path().filename().string();
            if (name.rfind(prefix, 0) != 0) continue;
            const size_t p = name.rfind("_p");
            if (p == std::string::npos || p + 2 >= name.size()) continue;
            const std::string digits = name.substr(p + 2);
            if (digits.find_first_not_of("0123456789") != std::string::npos) continue;
            const pid_t owner = static_cast<pid_t>(std::strtol(digits.c_str(), nullptr, 10));
            if (owner <= 0) continue;
            if (::kill(owner, 0) == 0 || errno != ESRCH) continue;   // still there
            std::filesystem::remove_all(e.path(), ec);
        }
#else
        (void)prefix;
#endif
    }

    struct TempDir
    {
        std::filesystem::path path;
        explicit TempDir(const char* name)
        {
            path = ownTempDir(name);
            std::filesystem::remove_all(path);
            std::filesystem::create_directories(path);
        }
        ~TempDir() { std::filesystem::remove_all(path); }
    };

    HE::UUID putWidget(ContentManager& cm, const HE::UIWidgetTree& tree,
                       const HorizonCode::Graph& graph, const char* path)
    {
        UIWidgetAsset a;
        a.treeJson  = HE::uiWidgetTreeToJson(tree);
        a.graphJson = HorizonCode::toJson(graph);
        a.path      = path;
        return cm.registerWidget(std::move(a));
    }

    int countGlyphs(const std::vector<UIRenderObject>& out)
    {
        int n = 0;
        for (const auto& ro : out) if (ro.type == 2) ++n;
        return n;
    }

    // Place an element at an exact spot, so a test can click it by coordinate.
    void placeAt(HE::UIElement& e, float x, float y, float w, float h)
    {
        HE::uiSetAnchorPreset(e, 0);
        e.pivotX = e.pivotY = 0.0f;
        e.posX = x; e.posY = y; e.sizeX = w; e.sizeY = h;
    }

    void click(WidgetManager& wm, float w, float h, float x, float y)
    {
        wm.processPointer(w, h, x, y, true,  true);
        wm.processPointer(w, h, x, y, false, true);
    }
}

TEST_CASE("Todo app: rows appear, carry their text, and delete themselves")
{
    TempDir dir("he_todo_app");
    ContentManager cm(dir.path.string());
    HorizonWorld world;

    // The runtime the widgets' graphs run on, wired to the engine API the way
    // the game runtime wires it at startup. Without callApi an EngineCall node
    // is silently a no-op, which would make this test pass by doing nothing.
    HorizonCode::Runtime runtime;
    {
        HorizonCode::Runtime::Services svc;
        svc.callApi = [&](HorizonCode::InstanceId, const std::string& id,
                          const std::vector<HorizonCode::Value>& args)
            -> std::vector<HorizonCode::Value>
        {
            const HE::impl::ApiFn* fn = HE::impl::find(id);
            if (!fn) return {};
            HE::impl::Ctx c{ &world, nullptr, &cm };
            return fn->invoke(c, args);
        };
        runtime.setServices(std::move(svc));
    }
    world.widgets().setRuntime(&runtime);

    // ── The row asset ────────────────────────────────────────────────────────
    // One label and one delete button, authored once. Its logic knows two
    // things: how to be told its text, and how to take itself out of the list
    // it was put into.
    HE::UIWidgetTree row;
    row.canvasWidth = 400.0f; row.canvasHeight = 40.0f;
    row.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int label = row.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *row.find(label);
        e.name = "Label";
        placeAt(e, 0.0f, 0.0f, 320.0f, 40.0f);
        e.setProp("Text", HE::UIPropValue::ofString(""));
        e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
    }
    const int del = row.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *row.find(del);
        e.name = "Delete";
        placeAt(e, 330.0f, 4.0f, 60.0f, 32.0f);
    }

    HorizonCode::Graph rowGraph;
    {
        // Public function SetText(Text) → the label shows it.
        Node fn; fn.type = NT::FunctionEntry; fn.s = "SetText"; fn.access = 0;
        fn.params = { { "Text", P::String } };
        const int fnId = rowGraph.addNode(fn);
        Node set; set.type = NT::SetProperty; set.elem = label; set.s = "Text";
        set.propType = P::String;
        const int setId = rowGraph.addNode(set);
        REQUIRE(rowGraph.connect(fnId, 0, setId, 0));   // exec
        REQUIRE(rowGraph.connect(fnId, 1, setId, 2));   // the parameter → the value

        // The delete button takes the row out of the list it lives in. Which
        // list that is arrives in a public variable when the row is added — a
        // row has no other way to know its host, and being told beats guessing.
        Node ev; ev.type = NT::Event; ev.s = "OnClicked"; ev.elem = del;
        const int evId = rowGraph.addNode(ev);
        Node owner; owner.type = NT::GetVariable; owner.s = "Owner"; owner.propType = P::Ref;
        const int ownerId = rowGraph.addNode(owner);
        Node self; self.type = NT::GetSelf;
        const int selfId = rowGraph.addNode(self);
        Node call; call.type = NT::EngineCall; call.s = "UI.Widget.removeChild"; call.hasArg = true;
        call.params  = { { "widget", P::Ref }, { "child", P::Ref } };
        call.results = { { "ok", P::Bool } };
        const int callId = rowGraph.addNode(call);
        REQUIRE(rowGraph.connect(evId, 0, callId, 0));
        REQUIRE(rowGraph.connect(ownerId, 0, callId, 2));
        REQUIRE(rowGraph.connect(selfId, 0, callId, 3));
        rowGraph.variables.push_back({ "Owner", P::Ref, {}, /*isPublic=*/true });
    }
    putWidget(cm, row, rowGraph, "mem://TodoRow.hasset");

    // ── The page ─────────────────────────────────────────────────────────────
    HE::UIWidgetTree page;
    page.canvasWidth = 400.0f; page.canvasHeight = 600.0f;
    page.scaleMode = HE::UICanvasScaleMode::ConstantPixel;
    const int field = page.add(HE::UIWidgetType::TextInput);
    {
        HE::UIElement& e = *page.find(field);
        e.name = "Entry";
        placeAt(e, 0.0f, 0.0f, 300.0f, 40.0f);
    }
    const int addBtn = page.add(HE::UIWidgetType::Button);
    {
        HE::UIElement& e = *page.find(addBtn);
        e.name = "Add";
        placeAt(e, 310.0f, 0.0f, 90.0f, 40.0f);
    }
    const int list = page.add(HE::UIWidgetType::VerticalBox);
    {
        HE::UIElement& e = *page.find(list);
        e.name = "List";
        placeAt(e, 0.0f, 50.0f, 400.0f, 550.0f);
    }

    HorizonCode::Graph pageGraph;
    {
        // Add clicked → graft a row into the list, tell it who owns it, and hand
        // it the text that is in the field.
        Node ev; ev.type = NT::Event; ev.s = "OnClicked"; ev.elem = addBtn;
        const int evId = pageGraph.addNode(ev);
        Node self; self.type = NT::GetSelf;
        const int selfId = pageGraph.addNode(self);
        Node parent; parent.type = NT::ConstString; parent.s = "List";
        const int parentId = pageGraph.addNode(parent);
        Node asset; asset.type = NT::ConstString; asset.s = "mem://TodoRow.hasset";
        const int assetId = pageGraph.addNode(asset);
        // The list element (Get Widget Element), then Add Widget Child on it.
        Node elem; elem.type = NT::EngineCall; elem.s = "UI.Widget.element";
        elem.params  = { { "widget", P::Ref }, { "name", P::String } };
        elem.results = { { "element", P::Int } };
        const int elemId = pageGraph.addNode(elem);
        REQUIRE(pageGraph.connect(selfId, 0, elemId, 0));
        REQUIRE(pageGraph.connect(parentId, 0, elemId, 1));
        Node add; add.type = NT::EngineCall; add.s = "UI.WidgetElement.addChild"; add.hasArg = true;
        add.params  = { { "element", P::Int }, { "widgetTemplate", P::String } };
        add.results = { { "child", P::Ref } };
        const int addId = pageGraph.addNode(add);
        REQUIRE(pageGraph.connect(evId, 0, addId, 0));
        REQUIRE(pageGraph.connect(elemId, 2, addId, 2));
        REQUIRE(pageGraph.connect(assetId, 0, addId, 3));

        // Owner ← this page, so the row's delete button has something to call.
        Node setOwner; setOwner.type = NT::SetExternal; setOwner.s = "Owner";
        setOwner.propType = P::Ref;
        const int setOwnerId = pageGraph.addNode(setOwner);
        REQUIRE(pageGraph.connect(addId, 1, setOwnerId, 0));      // exec
        REQUIRE(pageGraph.connect(addId, 4, setOwnerId, 2));      // child → Target
        REQUIRE(pageGraph.connect(selfId, 0, setOwnerId, 3));     // this page → Value

        // …and the text, straight out of the field.
        Node text; text.type = NT::GetProperty; text.elem = field; text.s = "Text";
        text.propType = P::String;
        const int textId = pageGraph.addNode(text);
        Node callRow; callRow.type = NT::CallExternal; callRow.s = "SetText";
        callRow.params = { { "Text", P::String } };
        const int callRowId = pageGraph.addNode(callRow);
        REQUIRE(pageGraph.connect(setOwnerId, 1, callRowId, 0));
        REQUIRE(pageGraph.connect(addId, 4, callRowId, 2));       // child → Target
        REQUIRE(pageGraph.connect(textId, 0, callRowId, 3));      // field text → param

        // …and empty the field, the way every add-something form does. Not
        // decoration: without it the next add reads what is still standing
        // there, which is exactly what this test caught on its first run.
        Node empty; empty.type = NT::ConstString; empty.s = "";
        const int emptyId = pageGraph.addNode(empty);
        Node clear; clear.type = NT::SetProperty; clear.elem = field; clear.s = "Text";
        clear.propType = P::String;
        const int clearId = pageGraph.addNode(clear);
        REQUIRE(pageGraph.connect(callRowId, 1, clearId, 0));
        REQUIRE(pageGraph.connect(emptyId, 0, clearId, 2));
    }
    putWidget(cm, page, pageGraph, "mem://TodoPage.hasset");

    // ── Run it ───────────────────────────────────────────────────────────────
    WidgetManager& wm = world.widgets();
    const int app = wm.createWidget(cm, "mem://TodoPage.hasset");
    REQUIRE(app != 0);
    wm.showWidget(app);

    std::vector<UIRenderObject> out;
    wm.extract(400.0f, 600.0f, out);
    const int emptyGlyphs = countGlyphs(out);

    // Type a todo and press Add. Twice.
    wm.processPointer(400.0f, 600.0f, 100.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 600.0f, 100.0f, 20.0f, false, true);
    wm.inputText("Milch");
    click(wm, 400.0f, 600.0f, 350.0f, 20.0f);

    wm.processPointer(400.0f, 600.0f, 100.0f, 20.0f, true, true);
    wm.processPointer(400.0f, 600.0f, 100.0f, 20.0f, false, true);
    wm.inputText("Brot");
    click(wm, 400.0f, 600.0f, 350.0f, 20.0f);

    out.clear();
    wm.extract(400.0f, 600.0f, out);
    CHECK(countGlyphs(out) > emptyGlyphs);   // there is more on screen than before

    // The rows are where a vertical box puts them: first at the top of the list,
    // second below it.
    const HE::UIWidgetTree* live = wm.tree(app);
    REQUIRE(live);
    int rowLabels = 0;
    float firstY = -1.0f, secondY = -1.0f;
    for (const auto& ep : live->elements)
    {
        if (!ep || ep->name != "Label") continue;
        ++rowLabels;
        const HE::UIWidgetRect r = HE::uiElementRect(*live, *ep, nullptr);
        (firstY < 0.0f ? firstY : secondY) = r.y;
    }
    CHECK(rowLabels == 2);
    CHECK(firstY >= 50.0f);          // inside the list box
    CHECK(secondY > firstY);         // stacked, not on top of each other

    // Each carries ITS OWN text — the whole point of a row being an instance.
    std::vector<std::string> texts;
    for (const auto& ep : live->elements)
        if (ep && ep->name == "Label")
            texts.push_back(ep->getProp("Text").s);
    REQUIRE(texts.size() == 2);
    CHECK(texts[0] == "Milch");
    CHECK(texts[1] == "Brot");

    // Click the first row's delete button. It removes ITSELF, which is a graph
    // in the ROW calling the runtime with a reference to its own instance.
    click(wm, 400.0f, 600.0f, 360.0f, firstY + 16.0f);

    live = wm.tree(app);
    REQUIRE(live);
    std::vector<std::string> left;
    for (const auto& ep : live->elements)
        if (ep && ep->name == "Label") left.push_back(ep->getProp("Text").s);
    REQUIRE(left.size() == 1);
    CHECK(left[0] == "Brot");        // the right one went
}

// ── The packaged half ────────────────────────────────────────────────────────
// The acceptance is not "it works in the editor", it is "it ships". This builds
// the same two widgets as REAL asset files, exports them the way the export
// dialog does, and asks the shipped configuration what the game will boot with.
//
// It leaves the export behind on purpose: the idle-CPU half of the acceptance
// needs a running binary and a clock, which is not a unit test's job. The path
// is printed so it can be launched by hand or by a script.
// Export the same little application in one of its two flavours. Both go through
// the SAME code, because "the second one rots" is exactly what the plan's risk
// list warns about and two copies of this would be how it happens.
//
// Returns the export directory, or an empty path when there is no deployed
// runtime to package (a configure without the deploy step).
// `fullBleed` false insets the background so the window's own clear colour is
// visible at the edges. That is not decoration: with a page that covers every
// pixel, "is something being drawn BEHIND the interface" is unanswerable from a
// screenshot — which is exactly how a sky went unnoticed twice, once by the user
// and once by me capturing a frame that could not show it.
static std::filesystem::path exportTodoApp(bool advancedShaderEffects,
                                           bool fullBleed = true)
{
    const std::filesystem::path runtimeDir = HE_TEST_GAME_RUNTIME_DIR;
    if (!std::filesystem::is_directory(runtimeDir)) return {};

    const std::string tag = std::string(advancedShaderEffects ? "advanced" : "software")
                          + (fullBleed ? "" : "_probe");
    // Per process (see ownTempDir): this export is remove_all()d and then left
    // behind with a running binary in it, which makes it exactly the directory
    // two concurrent he_tests must not share.
    sweepDeadTempDirs("he_todo_project_");
    sweepDeadTempDirs("he_todo_export_");
    const auto proj = ownTempDir("he_todo_project_" + tag);
    const auto out  = ownTempDir("he_todo_export_" + tag);
    std::filesystem::remove_all(proj);
    std::filesystem::remove_all(out);
    std::filesystem::create_directories(proj / "UI");

    ContentManager cm(proj.string());

    // A page that fills its window: a background, a card on it, a centred title.
    // It was one unplaced label at first, which is a legitimate thing for a test
    // to build and a MISLEADING thing to launch — it lands in the top-left
    // corner because that is where an element with no anchor and no position
    // belongs, and it reads on screen as "the UI is broken". A page that is laid
    // out says what it means, and it doubles as somewhere the theme is visible.
    HE::UIWidgetTree page;
    page.canvasWidth = 640.0f; page.canvasHeight = 480.0f;
    {
        const int bg = page.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *page.find(bg);
        e.name = "Background";
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);   // the whole window…
        e.posX = e.posY = 0.0f;
        // …unless the caller wants a border of untouched pixels to look at.
        e.sizeX = e.sizeY = fullBleed ? 0.0f : -120.0f;
        e.setThemeRole("Color", "Background");
    }
    {
        const int card = page.add(HE::UIWidgetType::Panel);
        HE::UIElement& e = *page.find(card);
        e.name = "Card";
        HE::uiSetAnchorPreset(e, 5);                   // middle-centre
        e.posX = 0.0f; e.posY = 0.0f; e.sizeX = 420.0f; e.sizeY = 220.0f;
        e.cornerRadius = glm::vec4(16.0f);
        e.setThemeRole("Color", "Surface");
        e.shadow = true; e.shadowBlur = 18.0f; e.shadowOffsetY = 6.0f;
    }
    // ── The one thing Advanced Shader Effects exists FOR ─────────────────────
    // A widget with a UI MATERIAL — "Schicht 1" from docs/he-apps-plan.md D5, the
    // half the software renderer cannot do by contract. Only in that flavour, so
    // the other one is not asked to ship an asset it may not even author.
    //
    // The material paints flat green; the element's own tint is red. That is the
    // discriminator: a material that failed to compile, resolve or bind falls
    // back to "Schicht 0 plus tint" and the swatch comes out RED. Green means
    // the graph really ran.
    if (advancedShaderEffects)
    {
        HE::MaterialGraph g;
        const int out   = g.addNode(HE::MatNodeType::Output);
        g.findNode(out)->p[0] = 0.0f;   // unlit
        g.findNode(out)->p[3] = static_cast<float>(HE::MatDomain::UserInterface);
        const int green = g.addNode(HE::MatNodeType::ConstColor);
        g.findNode(green)->p[0] = 0.0f;
        g.findNode(green)->p[1] = 1.0f;
        g.findNode(green)->p[2] = 0.0f;
        REQUIRE(g.connect(green, 0, out, 0));   // → BaseColor

        const HE::MatShaderGen gen = HE::generateFragment(g);
        REQUIRE_FALSE(gen.glsl.empty());
        REQUIRE(gen.domain == static_cast<uint8_t>(HE::MatDomain::UserInterface));

        MaterialAsset mat;
        mat.type                  = HE::AssetType::Material;
        mat.name                  = "Swatch";
        mat.path                  = "UI/Swatch.hasset";
        mat.nodeGraphJson         = HE::materialGraphToJson(g);
        mat.customShaderFragGlsl  = gen.glsl;
        mat.customShaderGBufGlsl  = gen.glslGBuffer;
        mat.blendMode             = gen.blendMode;
        mat.domain                = gen.domain;
        REQUIRE(cm.saveAsset(mat));

        const int swatch = page.add(HE::UIWidgetType::Image);
        HE::UIElement& e = *page.find(swatch);
        e.name = "Swatch";
        HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
        e.posX = 40.0f; e.posY = 40.0f; e.sizeX = 120.0f; e.sizeY = 60.0f;
        e.material = "UI/Swatch.hasset";
        e.setProp("Tint", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
    }

    const int hello = page.add(HE::UIWidgetType::Text);
    {
        HE::UIElement& e = *page.find(hello);
        e.name = "Hello";
        HE::uiSetAnchorPreset(e, HE::kUIAnchorFill);
        e.posX = e.posY = 0.0f; e.sizeX = e.sizeY = 0.0f;
        e.setProp("Text", HE::UIPropValue::ofString("Todo"));
        e.setProp("AutoSize", HE::UIPropValue::ofBool(false));
        e.setProp("Align H", HE::UIPropValue::ofInt(1));   // centred both ways
        e.setProp("Align V", HE::UIPropValue::ofInt(1));
        e.setThemeRole("Color", "Text");
    }

    UIWidgetAsset asset;
    asset.type      = HE::AssetType::Widget;
    asset.name      = "TodoPage";
    asset.path      = "UI/TodoPage.hasset";
    asset.treeJson  = HE::uiWidgetTreeToJson(page);
    REQUIRE(cm.saveAsset(asset));

    // The GameInstance: OnInit → Create Widget → Show Widget, which is what an
    // application's startup IS (there is no scene to load).
    HorizonCode::Graph gi;
    {
        Node ev; ev.type = NT::Event; ev.s = "OnInit";
        const int evId = gi.addNode(ev);
        Node create; create.type = NT::CreateWidget; create.s = "UI/TodoPage.hasset";
        const int createId = gi.addNode(create);
        Node show; show.type = NT::ShowWidget;
        const int showId = gi.addNode(show);
        REQUIRE(gi.connect(evId, 0, createId, 0));
        REQUIRE(gi.connect(createId, 1, showId, 0));
        REQUIRE(gi.connect(createId, 2, showId, 2));
    }

    // What the export dialog would have put in. Advanced OFF ships the software
    // renderer by name; Advanced ON says nothing about the backend and takes the
    // platform's own — which is the whole difference between the two flavours,
    // and the reason both have to be launched.
    //
    // Driving the exporter directly means this covers the EXPORTER, not the
    // dialog's own handoff; that stays the dialog's business.
    nlohmann::json entries = nlohmann::json::array({
        nlohmann::json{ { "Key", "GameWindowWidth" }, { "Value", "640" } },
        nlohmann::json{ { "Key", "GameWindowHeight" }, { "Value", "480" } },
    });
    if (!advancedShaderEffects)
        entries.push_back(nlohmann::json{ { "Key", "GameBackend" }, { "Value", "Software" } });
    nlohmann::json cfg;
    cfg["CustomConfig"] = std::move(entries);

    ExportSettings settings;
    // The two flags that make the shipped build an APPLICATION rather than a
    // game: no scene, no physics, no camera, no world tick, and no materials.
    // They travel in project.hcfg, not in config.json — leaving them out was the
    // first thing this test caught: the exported app started Jolt and added a
    // free-fly camera to a world it does not have.
    settings.appProject           = true;
    settings.advancedShaderEffects = advancedShaderEffects;
    settings.gameRuntimeDir = runtimeDir;
    settings.bundlePython   = false;      // a HorizonCode app carries no interpreter
    settings.compress       = true;
    settings.gameConfigJson = cfg.dump(4);

    const auto res = ProjectExporter::exportProject(
        proj, "TodoApp", /*startupSceneName=*/"", out, settings,
        /*startupSceneBinary=*/{}, /*extraScenes=*/{},
        /*gameInstanceJson=*/HorizonCode::toJson(gi));
    REQUIRE_MESSAGE(res.success, res.errorMessage);
    REQUIRE(res.assetsPacked >= 1);
    REQUIRE(res.binaryFilesCopied > 0);
    return out;
}

TEST_CASE("Todo app: it exports as a software build with no scene")
{
    const auto out = exportTodoApp(/*advancedShaderEffects=*/false);
    if (out.empty()) { MESSAGE("no deployed game runtime — skipped"); return; }

    // The shipped configuration says Software, so the packaged app needs no GPU
    // — the line that makes the checkbox at project creation mean something.
    bool foundConfig = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(out))
    {
        if (!entry.is_regular_file() || entry.path().filename() != "config.json") continue;
        foundConfig = true;
        std::ifstream in(entry.path());
        nlohmann::json j; in >> j;
        bool sawBackend = false;
        for (const auto& kv : j.at("CustomConfig"))
            if (kv.at("Key") == "GameBackend")
            { sawBackend = true; CHECK(kv.at("Value") == "Software"); }
        CHECK(sawBackend);
    }
    CHECK(foundConfig);

    // …and no Python travelled with it.
    for (const auto& entry : std::filesystem::recursive_directory_iterator(out))
    {
        const std::string n = entry.path().filename().string();
        CAPTURE(n);
        CHECK(n.find("python") == std::string::npos);
        CHECK(n.find("Python") == std::string::npos);
    }

    // The shipped libraries carry no local symbol table. Asked by SIZE rather
    // than by running `nm`: a stripped copy is strictly smaller than the
    // developer's own binary it came from, and a test that shells out to a
    // toolchain it may not have is a test that skips itself into uselessness.
    //
    // The comparison is over the SUM, because some files (a signature-only
    // resource, a .zip) have nothing to strip and stay byte-identical — so a
    // per-file "smaller" would be wrong, while a total that did not shrink means
    // nothing was stripped at all.
#if defined(__APPLE__) || defined(__linux__)
    {
        const std::filesystem::path runtimeDir = HE_TEST_GAME_RUNTIME_DIR;
        std::uintmax_t shipped = 0, original = 0;
        int compared = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(out))
        {
            if (!entry.is_regular_file()) continue;
            const std::string n = entry.path().filename().string();
            if (n.find(".dylib") == std::string::npos &&
                n.find(".so")    == std::string::npos &&
                n != "HorizonGame") continue;
            // By relative path: the engine libraries sit in HorizonEngine/ on
            // both sides since Thema 211 step 10.
            const auto src = runtimeDir / entry.path().lexically_relative(out);
            std::error_code sec;
            if (!std::filesystem::is_regular_file(src, sec)) continue;
            shipped  += std::filesystem::file_size(entry.path());
            original += std::filesystem::file_size(src);
            ++compared;
        }
        REQUIRE(compared > 0);
        CAPTURE(compared);
        CAPTURE(shipped);
        CAPTURE(original);
        CHECK(shipped < original);
    }
#endif
    MESSAGE("software build left at " << out.string());
}

TEST_CASE("Todo app: the other flavour ships the platform's own renderer")
{
    const auto out = exportTodoApp(/*advancedShaderEffects=*/true);
    if (out.empty()) { MESSAGE("no deployed game runtime — skipped"); return; }

    // With Advanced Shader Effects ON the config names NO backend, which is how
    // "take the platform's own" is said — Metal on macOS, OpenGL elsewhere. An
    // absent key is a different answer from a named one, and this is the pair of
    // lines that keeps the two flavours apart.
    bool foundConfig = false;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(out))
    {
        if (!entry.is_regular_file() || entry.path().filename() != "config.json") continue;
        foundConfig = true;
        std::ifstream in(entry.path());
        nlohmann::json j; in >> j;
        for (const auto& kv : j.at("CustomConfig"))
            CHECK(kv.at("Key") != "GameBackend");
    }
    CHECK(foundConfig);
    MESSAGE("advanced build left at " << out.string());
}

// ── The start test the risk list has been asking for ─────────────────────────
// docs/he-apps-plan.md's risk list: "ab Tag eins ein Test, der eine
// App-Konfiguration headless hochfährt, und ab Welle 2 muss er BEIDE
// App-Ausprägungen fahren, sonst verrottet eine davon."
//
// It did not exist, and the gap was not theoretical: a theme change put a null
// dereference in OnInit, every unit test stayed green, the build was clean, and
// both exported applications crashed before their first frame. Nothing in this
// suite touches STARTING — the window, the renderer, the pak, the GameInstance's
// OnInit — because all of it happens before there is anything to assert on.
//
// So the assertion is the exit code. HE_EXIT_AFTER_FRAMES makes the application
// draw a few frames and leave; a crash on the way is a signal instead, and the
// wait below is what turns "it hung" into a failure rather than a stuck suite.
namespace
{
    // Run `exe` in its own directory with a frame budget. Returns the exit code,
    // -1 when it could not be started, -2 when it outlived the deadline.
    //
    // Windows-native: popen() here would still hand a Windows shell a bash
    // command line ("cd X && ... & echo $!"), and the poll loop below kills
    // by pid through `kill -0`/`kill -9`, neither of which exists there. A
    // real port is CreateProcess + WaitForSingleObject with a timeout, not a
    // guess typed on a machine that cannot run it to find out if it is right.
    // Until then this returns -1, which the caller already reads as "could
    // not launch — skipped" — the same shape the no-display-server skip on
    // Linux uses, not a new kind of gap.
#ifdef _WIN32
    int bootOnce(const std::filesystem::path&, int, int, const std::string& = {})
    {
        MESSAGE("bootOnce is POSIX-only (popen + kill by pid) — "
                "needs a CreateProcess port; skipped on Windows");
        return -1;
    }
#else
    // `env` is more of the same in front of the binary ("NAME=value ").
    int bootOnce(const std::filesystem::path& exe, int frames, int timeoutSeconds,
                 const std::string& env = {})
    {
        const std::string dir = exe.parent_path().string();
        // Redirected to a log beside the binary, so a failure leaves something to
        // read rather than a bare number.
        const std::string log = (exe.parent_path() / "boot.log").string();
        // …and a captured frame beside it, so the test can ask what was DRAWN
        // and not only whether the process survived. That distinction is not
        // academic: an app-mode branch nested inside its own negation left every
        // post-processing setting and the sky untouched, the application started
        // perfectly, and it rendered an atmosphere behind its interface.
        const std::string shot = (exe.parent_path() / "boot.ppm").string();
        // HE_HIDDEN_WINDOW=1: the same start, window and renderer and all, only
        // never shown — this was the one test in the suite that put a window on
        // the screen and took the focus, twice per run. The frame budget alone
        // would already imply it (hiddenWindowRequested), but written out it
        // survives a change to that rule and says what the test wants.
        const std::string cmd =
            "cd " + dir + " && " + env + "HE_HIDDEN_WINDOW=1 HE_EXIT_AFTER_FRAMES=" + std::to_string(frames) +
            " HE_CAPTURE_FRAME=" + std::to_string(frames > 4 ? frames - 4 : 1) +
            " HE_CAPTURE_PATH=" + shot +
            " ./" + exe.filename().string() + " > " + log + " 2>&1 & echo $!";
        std::string pid;
        if (FILE* p = popen(cmd.c_str(), "r"))
        {
            char buf[64] = {};
            if (std::fgets(buf, sizeof buf, p)) pid = buf;
            pclose(p);
        }
        while (!pid.empty() && (pid.back() == '\n' || pid.back() == ' ')) pid.pop_back();
        if (pid.empty()) return -1;

        // Poll rather than wait(): the shell above is not our child, so waitpid
        // has nothing to wait on. kill(pid, 0) answers "is it still there".
        for (int i = 0; i < timeoutSeconds * 10; ++i)
        {
            if (std::system(("kill -0 " + pid + " 2>/dev/null").c_str()) != 0)
            {
                // Gone. Its own last line says whether it left on purpose.
                //
                // It has to be THIS file, not the engine's own HorizonEngine.log
                // sitting beside it, and the reason is load-bearing enough to
                // write down. "leaving cleanly" is logged when the frame budget
                // is reached — before shutdown, not after it — and the engine
                // log is flushed line by line, so it carries that sentence to
                // disk immediately. A crash during teardown would leave it there
                // and this probe would call the run clean. The redirect above
                // makes stdout a FILE instead, which is fully buffered: nothing
                // reaches boot.log until the process exits normally and flushes.
                // That accident is the only thing here that can tell "it left"
                // from "it died on the way out", so do not trade it for the log
                // that is easier to read.
                std::ifstream in(log);
                const std::string text((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
                return text.find("leaving cleanly") != std::string::npos ? 0 : 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        std::system(("kill -9 " + pid + " 2>/dev/null").c_str());
        return -2;
    }
#endif

    // The last few lines of that log, for the failure message.
    //
    // Pointing at the file was enough on a developer's machine and worth
    // nothing on CI, where the failure reads "it did not reach a clean exit"
    // and the file the message names lives on a runner that no longer exists.
    // The application says why it left; this carries that sentence into the
    // output that is actually kept.
    // A captured stdout can be empty for reasons that have nothing to do with
    // what the application did (see bootOnce), and "(empty log)" is the least
    // useful sentence a failure can end on. So fall through to the engine's own
    // log next to it, which is written whatever happens to the redirect.
    std::string logTail(const std::filesystem::path& log, size_t lines = 20)
    {
        const auto tail = [lines](const std::filesystem::path& p) {
            std::ifstream in(p);
            if (!in) return std::string();
            std::vector<std::string> all;
            for (std::string line; std::getline(in, line); ) all.push_back(line);
            std::string out;
            for (size_t i = all.size() > lines ? all.size() - lines : 0; i < all.size(); ++i)
                out += "  | " + all[i] + "\n";
            return out;
        };
        std::string out = tail(log);
        if (out.empty()) out = tail(log.parent_path() / "HorizonEngine.log");
        return out.empty() ? "(no log)" : "\n" + out;
    }
}

namespace
{
    // One pixel out of a captured PPM. Enough for the questions worth asking of
    // a frame in a test: what is in the corner, what is in the middle.
    struct Rgb { int r = -1, g = -1, b = -1; };
    Rgb pixelAt(const std::filesystem::path& ppm, int x, int y)
    {
        std::ifstream in(ppm, std::ios::binary);
        if (!in) return {};
        std::string magic; int w = 0, h = 0, maxv = 0;
        in >> magic >> w >> h >> maxv;
        if (magic != "P6" || w <= 0 || h <= 0) return {};
        in.get();                              // the single whitespace before the data
        if (x < 0 || y < 0 || x >= w || y >= h) return {};
        in.seekg(static_cast<std::streamoff>(y) * w * 3 + static_cast<std::streamoff>(x) * 3,
                 std::ios::cur);
        unsigned char px[3] = {};
        in.read(reinterpret_cast<char*>(px), 3);
        return { px[0], px[1], px[2] };
    }
}

TEST_CASE("Both app flavours actually start")
{
    // ── A start probe needs somewhere to start ───────────────────────────────
    // The application opens a window, and Window.cpp throws when SDL cannot
    // give it one. On a Linux CI runner there is no X and no Wayland, so both
    // flavours died about 200 ms in and the suite reported "crashed or quit
    // early during startup" — true, and about the machine rather than the code.
    //
    // Only Linux asks this question. macOS and Windows always have a window
    // server for the session the tests run in; a Unix box without DISPLAY and
    // without WAYLAND_DISPLAY has nothing at all.
    //
    // What this costs is real and should not be quietly forgotten: the one test
    // that starts the shipped application does not run on Linux. `xvfb-run`
    // around the ctest step would give it back (with llvmpipe for the OpenGL
    // flavour), and that is the way to do it — not a probe that asserts on the
    // absence of a display server.
#if defined(__linux__)
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
    {
        MESSAGE("no display server (no DISPLAY, no WAYLAND_DISPLAY) — the "
                "application cannot open a window here; skipped");
        return;
    }
#endif

    for (const bool advanced : { false, true })
    {
        CAPTURE(advanced);
        const auto out = exportTodoApp(advanced, /*fullBleed=*/false);
        if (out.empty()) { MESSAGE("no deployed game runtime — skipped"); return; }
        // A runtime with HorizonEngine/ ships the executable under the project's
        // name (Thema 211 step 10); an older flat one as HorizonGame.
        const std::filesystem::path runtimeDir = HE_TEST_GAME_RUNTIME_DIR;
        const auto exe = out / (runtimeHasEngineDir(runtimeDir)
                                    ? exportedExecutableName("TodoApp", false)
                                    : std::string("HorizonGame"));
        if (!std::filesystem::exists(exe))
        {
            MESSAGE("no runnable binary for this platform — skipped");
            return;
        }

        // Thirty frames is past everything that happens once: the window, the
        // renderer, the pak mount, the theme, OnInit and the first widget.
        //
        // The deadline is not one number, because the thing it is waiting for is
        // not one duration. Almost all of it is the backend compiling its
        // pipelines on first run, and a Debug build does that several times
        // slower — measured at ~176 s for the Metal flavour on an M5, against a
        // handful of seconds in Release. A 40 s budget therefore failed a build
        // that was working perfectly and said "never finished 30 frames", which
        // is the worst kind of red: true, and about the wrong thing.
#ifdef NDEBUG
        constexpr int kDeadline = 60;
#else
        constexpr int kDeadline = 420;
#endif
        const int code = bootOnce(exe, /*frames=*/30, kDeadline);
        if (code == -1) { MESSAGE("could not launch — skipped"); return; }
        INFO((out / "boot.log").string() << logTail(out / "boot.log"));
        CHECK_MESSAGE(code != -2, "the application never finished 30 frames");
        CHECK_MESSAGE(code == 0, "the application did not reach a clean exit — it "
                                 "crashed or quit early during startup");

        // ── …and it stayed off the screen ────────────────────────────────────
        // Nothing here can ask the window server whether a window appeared (a
        // locked session or a CI runner has nobody to ask), so the application
        // answers for itself: SDL's own flags on the primary window as the loop
        // starts. Only read after a clean exit — boot.log is complete then.
        if (code == 0)
        {
            std::ifstream in(out / "boot.log");
            const std::string text((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
            CHECK_MESSAGE(text.find("Primary window hidden as the main loop starts")
                              != std::string::npos,
                          "the application ran with a visible window — hidden mode "
                          "(HE_HIDDEN_WINDOW=1) did not reach it");
        }

        // ── …and it drew the application, not a landscape ────────────────────
        // This page leaves a border of pixels the interface does not cover, so a
        // corner shows what is BEHIND it. An application draws quads; there
        // should be nothing back there but the clear. A sky reads as a blue-grey
        // around (113, 125, 151) — bright, and blue rather than grey.
        const auto shot = out / "boot.ppm";
        if (!std::filesystem::exists(shot))
        {
            MESSAGE("no frame captured — the pixel check is skipped");
            continue;
        }
        const Rgb corner = pixelAt(shot, 20, 20);
        INFO("corner pixel " << corner.r << "," << corner.g << "," << corner.b
             << "  (" << shot.string() << ")");
        REQUIRE(corner.r >= 0);

        // ── Schicht 1, end to end, for the flavour that has it ───────────────
        // The Advanced page carries an Image with a UI material that paints flat
        // green over a RED tint. Green proves the graph was translated, built and
        // bound; red is what "Schicht 0 plus tint" looks like, which is the
        // documented fallback and here means the material never ran. Until now
        // nothing checked that the one feature this flavour exists for works at
        // all — a shipped build could have drawn every material as its tint and
        // the whole suite would have stayed green.
        //
        // The canvas is 640x480 stretched onto 1280x720, so the swatch authored
        // at (40,40)-(160,100) lands at (80,60)-(320,150).
        if (advanced)
        {
            const Rgb swatch = pixelAt(shot, 200, 105);
            INFO("swatch pixel " << swatch.r << "," << swatch.g << "," << swatch.b);
            REQUIRE(swatch.r >= 0);
            CHECK_MESSAGE(swatch.g > 200, "the UI material did not paint — the quad "
                                          "fell back to Schicht 0 plus its tint");
            CHECK_MESSAGE(swatch.r < 60, "the swatch is showing its RED tint, which is "
                                         "exactly the material fallback");
        }
        CHECK_MESSAGE(corner.r < 80, "there is something bright behind the interface "
                                     "— an application should have nothing there. A sky?");
        CHECK(std::abs(corner.r - corner.b) < 24);   // grey-ish, not blue
        CHECK(std::abs(corner.g - corner.b) < 24);
    }
}

// ── A game, packed, with a widget standing in its world ─────────────────────
// Everything about a world widget so far was shown in the editor or against a
// world a test built in its own process. This is the other end: the exporter
// has to carry the widget a WorldWidgetComponent names (the scene holds it as a
// path, nothing else points at it), the shipped game has to build the plate's
// material at run time, and a click has to go through the game's own input
// path to the checkbox on the plate.
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/Components/ColliderComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/WorldWidgetComponent.h>

namespace
{
    struct Ppm { int w = 0, h = 0; std::vector<unsigned char> px; };
    Ppm loadPpm(const std::filesystem::path& file)
    {
        Ppm p;
        std::ifstream in(file, std::ios::binary);
        std::string magic; int maxv = 0;
        if (!(in >> magic >> p.w >> p.h >> maxv) || magic != "P6" || p.w <= 0 || p.h <= 0) return {};
        in.get();
        p.px.resize(static_cast<size_t>(p.w) * p.h * 3);
        in.read(reinterpret_cast<char*>(p.px.data()), static_cast<std::streamsize>(p.px.size()));
        return in ? p : Ppm{};
    }
    // At a fraction of the picture, so a Retina drawable needs no second set of numbers.
    Rgb at(const Ppm& p, float fx, float fy)
    {
        const size_t i = (static_cast<size_t>(fy * p.h) * p.w + static_cast<size_t>(fx * p.w)) * 3;
        return { p.px[i], p.px[i + 1], p.px[i + 2] };
    }
    int apart(const Rgb& a, const Rgb& b)
    {
        return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b);
    }
}

TEST_CASE("A packed game draws a world widget and its mouse reaches it")
{
#if defined(__unix__) && !defined(__APPLE__)
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
    {
        MESSAGE("no display server (neither DISPLAY nor WAYLAND_DISPLAY) — skipped");
        return;
    }
#endif
    const std::filesystem::path runtimeDir = HE_TEST_GAME_RUNTIME_DIR;
    if (!std::filesystem::is_directory(runtimeDir)) { MESSAGE("no deployed game runtime — skipped"); return; }

    sweepDeadTempDirs("he_sign_project");
    sweepDeadTempDirs("he_sign_export");
    const auto proj = ownTempDir("he_sign_project");
    const auto out  = ownTempDir("he_sign_export");
    std::filesystem::remove_all(proj);
    std::filesystem::remove_all(out);
    std::filesystem::create_directories(proj / "UI");

    // 400 x 200 pixels: a checkbox on the left half, a plain red panel on the right.
    {
        ContentManager cm(proj.string());
        HE::UIWidgetTree t;
        t.canvasWidth = 400.0f; t.canvasHeight = 200.0f;
        const auto place = [&](int id, float x)
        {
            HE::UIElement& e = *t.find(id);
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = x; e.posY = 0.0f; e.sizeX = 200.0f; e.sizeY = 200.0f;
        };
        const int cb = t.add(HE::UIWidgetType::CheckBox);
        t.find(cb)->setProp("Label", HE::UIPropValue::ofString(""));
        place(cb, 0.0f);
        const int red = t.add(HE::UIWidgetType::Panel);
        t.find(red)->setProp("Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 0.0f, 1.0f }));
        place(red, 200.0f);
        UIWidgetAsset asset;
        asset.type     = HE::AssetType::Widget;
        asset.name     = "Sign";
        asset.path     = "UI/Sign.hasset";
        asset.treeJson = HE::uiWidgetTreeToJson(t);
        REQUIRE(cm.saveAsset(asset));

        // A second, small sign that is all blue: the one that falls (below).
        HE::UIWidgetTree b;
        b.canvasWidth = b.canvasHeight = 100.0f;
        const int blue = b.add(HE::UIWidgetType::Panel);
        b.find(blue)->setProp("Color", HE::UIPropValue::ofColor({ 0.0f, 0.0f, 1.0f, 1.0f }));
        HE::uiSetAnchorPreset(*b.find(blue), HE::kUIAnchorFill);
        b.find(blue)->posX = b.find(blue)->posY = b.find(blue)->sizeX = b.find(blue)->sizeY = 0.0f;
        // Its own asset object: a saved one carries its id, and a second file
        // under the same id is one entry in the pak.
        UIWidgetAsset falling;
        falling.type = HE::AssetType::Widget;
        falling.name = "Falling"; falling.path = "UI/Falling.hasset";
        falling.treeJson = HE::uiWidgetTreeToJson(b);
        REQUIRE(cm.saveAsset(falling));

        // The pause menu, on the screen: a magenta card to see it by and one
        // button whose own graph closes the menu — On Clicked → Hide Widget(self).
        HE::UIWidgetTree m;
        m.canvasWidth = 1280.0f; m.canvasHeight = 720.0f;
        const auto put = [&](int id, float x)
        {
            HE::UIElement& e = *m.find(id);
            HE::uiSetAnchorPreset(e, 0); e.pivotX = e.pivotY = 0.0f;
            e.posX = x; e.posY = 560.0f; e.sizeX = 200.0f; e.sizeY = 100.0f;
        };
        const int card = m.add(HE::UIWidgetType::Panel);
        m.find(card)->setProp("Color", HE::UIPropValue::ofColor({ 1.0f, 0.0f, 1.0f, 1.0f }));
        put(card, 40.0f);
        const int resume = m.add(HE::UIWidgetType::Button);
        put(resume, 280.0f);
        HorizonCode::Graph g;
        Node ev; ev.type = NT::Event; ev.s = "OnClicked"; ev.elem = resume;
        const int evId = g.addNode(ev);
        Node hide; hide.type = NT::HideWidget;
        const int hideId = g.addNode(hide);
        Node self; self.type = NT::GetSelf;
        const int selfId = g.addNode(self);
        REQUIRE(g.connect(evId, 0, hideId, 0));
        REQUIRE(g.connect(selfId, 0, hideId, 2));
        UIWidgetAsset pause;
        pause.type = HE::AssetType::Widget;
        pause.name = "Pause"; pause.path = "UI/Pause.hasset";
        pause.treeJson  = HE::uiWidgetTreeToJson(m);
        pause.graphJson = HorizonCode::toJson(g);
        REQUIRE(cm.saveAsset(pause));
    }

    // The game opens the pause menu as it starts, MODAL: On Init → Create
    // Widget → Show Modal Widget. Until it is closed nothing under it is reachable.
    HorizonCode::Graph gi;
    {
        Node ev; ev.type = NT::Event; ev.s = "OnInit";
        const int evId = gi.addNode(ev);
        Node create; create.type = NT::CreateWidget; create.s = "UI/Pause.hasset";
        const int createId = gi.addNode(create);
        const HE::impl::ApiFn* fn = HE::impl::find("UI.Widget.showModal");
        REQUIRE(fn != nullptr);
        Node call; call.type = NT::EngineCall; call.s = fn->id;
        call.hasArg = fn->isExec;
        for (const auto& p : fn->params)  call.params.push_back({ p.name, p.type, p.isArray });
        for (const auto& r : fn->results) call.results.push_back({ r.name, r.type, r.isArray });
        const int callId = gi.addNode(call);
        REQUIRE(gi.connect(evId, 0, createId, 0));
        REQUIRE(gi.connect(createId, 1, callId, 0));
        REQUIRE(gi.connect(createId, 2, callId, 2));
    }

    // The game's own camera (no authored one) stands at (0, 2, 8) and looks down
    // -Z with 60 degrees: the plate, 4 m x 2 m and five metres in front of it,
    // covers the middle of the 16:9 frame — x 0.35…0.74, y 0.33…0.67. Half a
    // metre to the right of the axis, so the middle of the picture (the
    // crosshair) is on the checkbox's half and not on the seam.
    std::vector<uint8_t> scene;
    {
        HorizonWorld world;
        const Entity sign = world.createEntity("Sign");
        TransformComponent tc;
        tc.position = { 0.5f, 0.0f, 3.0f };
        world.registry().emplace_or_replace<TransformComponent>(sign, tc);
        WorldWidgetComponent ww;
        ww.widgetAsset    = "UI/Sign.hasset";
        ww.offset         = { 0.0f, 1.0f, 0.0f };
        ww.pixelsPerMetre = 100.0f;
        ww.faceCamera     = false;
        world.registry().emplace<WorldWidgetComponent>(sign, ww);

        // The entity that MOVES: a body dropped from four metres onto a floor,
        // carrying the blue sign. Where it was authored the sign is above the
        // frame; where the body comes to rest (y 0.5) the sign's middle is at
        // eye height, at x 0.84 of the frame. Blue there means the plate went
        // with the body, in the game's own physics step.
        const Entity floor = world.createEntity("Floor");
        tc.position = { 3.5f, 0.0f, 3.0f };
        world.registry().emplace_or_replace<TransformComponent>(floor, tc);
        ColliderComponent slab; slab.halfExtents = { 1.0f, 0.25f, 1.0f };
        world.registry().emplace<ColliderComponent>(floor, slab);
        world.registry().emplace<RigidBodyComponent>(floor);
        const Entity faller = world.createEntity("Falling sign");
        tc.position = { 3.5f, 4.0f, 3.0f };
        world.registry().emplace_or_replace<TransformComponent>(faller, tc);
        ColliderComponent box; box.halfExtents = glm::vec3(0.25f);
        world.registry().emplace<ColliderComponent>(faller, box);
        RigidBodyComponent body; body.type = RigidBodyType::Dynamic; body.restitution = 0.0f;
        world.registry().emplace<RigidBodyComponent>(faller, body);
        ww.widgetAsset = "UI/Falling.hasset";
        world.registry().emplace<WorldWidgetComponent>(faller, ww);
        REQUIRE(SceneSerializer().saveToMemory(world, scene));
    }

    ExportSettings settings;
    settings.gameRuntimeDir = runtimeDir;
    settings.bundlePython   = false;
    settings.compress       = true;
    settings.onlyReferenced = true;      // the case that could lose the widget
    const auto res = ProjectExporter::exportProject(proj, "SignGame", "", out, settings, scene, {},
                                                    HorizonCode::toJson(gi));
    REQUIRE_MESSAGE(res.success, res.errorMessage);

    const auto exe = out / (runtimeHasEngineDir(runtimeDir) ? exportedExecutableName("SignGame", false)
                                                             : std::string("HorizonGame"));
    if (!std::filesystem::exists(exe)) { MESSAGE("no runnable binary for this platform — skipped"); return; }

#ifdef NDEBUG
    constexpr int kDeadline = 120;
#else
    constexpr int kDeadline = 600;
#endif
    // Three runs. All have the witness mouse, which clicks on frame 200 and ends
    // parked in the corner. Two of them first close the pause menu with the pad
    // (D-pad down on frame 100, south on frame 120: SDL buttons 12 and 0) and
    // differ only in where the click lands; the third leaves the menu up.
    const std::string kPad = "HE_GAME_PAD=12,100,103:0,120,123 ";
    const auto run = [&](const char* where, const std::string& pad, const char* keep) -> Ppm
    {
        const int code = bootOnce(exe, /*frames=*/300, kDeadline,
                                  pad + "HE_GAME_POINTER=" + where + " ");
        if (code == -1) return {};
        INFO((out / "boot.log").string() << logTail(out / "boot.log"));
        CHECK_MESSAGE(code == 0, "the game did not reach a clean exit");
        const Ppm p = loadPpm(out / "boot.ppm");
        std::error_code ec;
        std::filesystem::copy_file(out / "boot.ppm", out / keep,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        return p;
    };
    const Ppm beside = run("0.10,0.50,200,205", kPad, "beside.ppm");
    if (beside.px.empty()) { MESSAGE("could not launch, or no frame captured — skipped"); return; }
    const Ppm onIt = run("0.45,0.50,200,205", kPad, "clicked.ppm");
    REQUIRE(onIt.px.size() == beside.px.size());
    const Ppm paused = run("0.45,0.50,200,205", "", "paused.ppm");
    REQUIRE(paused.px.size() == beside.px.size());
    // A fourth: the mouse stays captive, as a first-person game has it, and
    // only clicks. What it presses is what the middle of the picture looks at.
    const Ppm aimed = run("0,0,200,205,1", kPad, "aimed.ppm");
    REQUIRE(aimed.px.size() == beside.px.size());
    INFO("frames: " << (out / "beside.ppm").string() << "  clicked.ppm  paused.ppm  aimed.ppm");

    // The pause menu: gone where the pad pressed its button, still up where
    // nobody did. Its card is magenta, bottom left.
    const auto magenta = [](const Rgb& c) { return c.r > 150 && c.b > 150 && c.g < 100; };
    CHECK_MESSAGE(magenta(at(paused, 0.109f, 0.847f)), "the game did not open its pause menu");
    CHECK_MESSAGE(!magenta(at(beside, 0.109f, 0.847f)), "the pad did not close the pause menu");
    CHECK(!magenta(at(onIt, 0.109f, 0.847f)));
    // The ticked checkbox is the only green thing on the sign's left half.
    const auto green = [](const Ppm& p)
    {
        int n = 0;
        for (int y = static_cast<int>(0.36f * p.h); y < static_cast<int>(0.64f * p.h); ++y)
            for (int x = static_cast<int>(0.35f * p.w); x < static_cast<int>(0.54f * p.w); ++x)
            {
                const size_t i = (static_cast<size_t>(y) * p.w + x) * 3;
                if (p.px[i + 1] > p.px[i] + 60 && p.px[i + 1] > p.px[i + 2] + 40) ++n;
            }
        return n;
    };
    INFO("green pixels: clicked " << green(onIt) << ", beside " << green(beside) << ", paused " << green(paused));
    CHECK_MESSAGE(green(onIt) >= 60, "the click on the sign did not tick its checkbox");
    CHECK(green(beside) == 0);
    CHECK_MESSAGE(green(paused) == 0, "a click went through the modal pause menu to the sign behind it");
    CHECK_MESSAGE(green(aimed) >= 60, "with the mouse captive, the click did not reach the sign in the crosshair");
    // The falling sign is where its body landed.
    const Rgb fallen = at(beside, 0.84f, 0.5f);
    INFO("fallen sign " << fallen.r << "," << fallen.g << "," << fallen.b);
    CHECK_MESSAGE((fallen.b > fallen.r + 80 && fallen.b > fallen.g + 80),
                  "the sign on the falling body is not where the body came to rest");

    // The plate is there at all: red where the panel is, not red beside it.
    const Rgb panel = at(beside, 0.65f, 0.5f), sky = at(beside, 0.10f, 0.5f);
    INFO("panel " << panel.r << "," << panel.g << "," << panel.b << "  beside " << sky.r << "," << sky.g << "," << sky.b);
    CHECK_MESSAGE(panel.r > panel.g + 80, "the packed game shows no plate where the sign stands");
    CHECK(panel.r > panel.b + 80);
    CHECK_FALSE(sky.r > sky.g + 80);

    // The click on the sign ticked the checkbox; the one beside it did not. The
    // panel half of the same plate is the same picture in both.
    // Every pixel of that half: the box itself is small (a checkbox does not
    // grow with its element), about 24 pixels across at 1280 x 720.
    int changed = 0;
    for (int y = static_cast<int>(0.36f * onIt.h); y < static_cast<int>(0.64f * onIt.h); ++y)
        for (int x = static_cast<int>(0.35f * onIt.w); x < static_cast<int>(0.54f * onIt.w); ++x)
        {
            const size_t i = (static_cast<size_t>(y) * onIt.w + x) * 3;
            if (std::abs(beside.px[i] - onIt.px[i]) + std::abs(beside.px[i + 1] - onIt.px[i + 1]) +
                std::abs(beside.px[i + 2] - onIt.px[i + 2]) > 60) ++changed;
        }
    INFO(changed << " pixels on the checkbox half differ");
    CHECK_MESSAGE(changed >= 60, "the click on the sign changed nothing on it");
    CHECK(apart(at(onIt, 0.65f, 0.5f), panel) < 24);
}
