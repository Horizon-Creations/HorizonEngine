#include "ProjectManager.h"
#include "CppScaffoldTemplates.h"
#include <ContentManager/DefaultAssets.h> // well-known UUIDs seeded into the tutorial scene
#include <ContentManager/HAsset.h>        // the third-person template writes .hasset containers
#include <Types/Enums.h>                  // HE::LightType
#include <Types/UUID.h>                   // stable project identity
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>   // std::size
#include <limits>
#include <tuple>
#include <nlohmann/json.hpp>
#include <Diagnostics/Log.h>
#include <ContentManager/HAsset.h>        // application starter content (root widget)
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/UIElements.h>
#include <HorizonCode/HorizonCode.h>      // …and the GameInstance graph that shows it

namespace fs = std::filesystem;
using json   = nlohmann::json;

// ─── Application starter content ──────────────────────────────────────────────
// An application project with empty folders has nothing to show: no world, no
// scene, and therefore a black panel where its UI should be. So the template
// lays down the two things that make it an app — a ROOT WIDGET, and a
// GameInstance whose OnInit creates it. That is also exactly the structure the
// packaged build runs, so the preview practises the product rather than a
// stand-in for it. See docs/he-apps-plan.md E1/E2.
namespace
{
// Content-relative path of the widget the template writes, and the name the
// GameInstance node refers to it by. One constant, because a mismatch between
// the file and the reference is a silently empty window.
constexpr const char* kRootWidgetRel = "UI/RootWidget.hasset";

// A root widget: a panel filling the canvas, with the project's name on it. Not
// empty — an empty canvas looks exactly like a broken one, and the first thing
// anybody does is change this text, which teaches where the text lives.
std::string rootWidgetTreeJson(const std::string& projectName)
{
	HE::UIWidgetTree tree;
	tree.canvasWidth  = 1280.0f;
	tree.canvasHeight = 720.0f;

	const int panelId = tree.add(HE::UIWidgetType::Panel);
	if (auto* panel = tree.find(panelId))
	{
		panel->name = "Root";
		HE::uiSetAnchorPreset(*panel, 15);   // stretched to all four edges
		panel->posX = panel->posY = 0.0f;
		panel->sizeX = panel->sizeY = 0.0f;  // on a stretched axis these are insets
		if (auto* p = dynamic_cast<HE::UIPanel*>(panel))
			p->color = glm::vec4(0.12f, 0.12f, 0.14f, 1.0f);
	}

	const int labelId = tree.add(HE::UIWidgetType::Text);
	if (auto* label = tree.find(labelId))
	{
		label->name     = "Title";
		label->parentId = panelId;
		HE::uiSetAnchorPreset(*label, 5);    // centred
		label->posX = label->posY = 0.0f;
		label->sizeX = 600.0f; label->sizeY = 60.0f;
		if (auto* t = dynamic_cast<HE::UIText*>(label))
		{
			t->text     = projectName;
			t->fontSize = 32.0f;
		}
	}
	return HE::uiWidgetTreeToJson(tree);
}

// ── The five shaped templates (docs/he-apps-plan.md D3) ──────────────────────
// Each one is a root widget and nothing else: same manifest, same folders, same
// GameInstance as the plain Application. The layout IS the template.
//
// What they deliberately do NOT carry is graph logic. A nav button that swaps
// the page needs an event wired in the widget's own class, and a template that
// ships wiring teaches its wiring rather than the frame — so what moves here
// moves because the ELEMENT moves it (the splitter divider, the tab strip, the
// scroll box, the fields), and the first thing the user writes is the first
// thing they would have written anyway. Each template says so, on itself, in
// the one place they will read: the text on the page.
namespace tpl
{
// The shared palette. Literal colors rather than theme roles: a new project has
// no theme asset yet, and a template that looks unfinished until one exists is
// worse than one that looks the same everywhere.
const glm::vec4 kBack  { 0.11f, 0.11f, 0.13f, 1.0f };  // window ground
const glm::vec4 kSurf  { 0.16f, 0.16f, 0.19f, 1.0f };  // cards, bars, panes
const glm::vec4 kAccent{ 0.24f, 0.52f, 0.86f, 1.0f };
const glm::vec4 kText  { 0.93f, 0.93f, 0.96f, 1.0f };
const glm::vec4 kMuted { 0.62f, 0.63f, 0.70f, 1.0f };

// Every helper returns the new element's id, and takes the parent's — a tree
// built by nesting calls reads like the tree it makes.
int panel(HE::UIWidgetTree& t, int parent, const char* name, const glm::vec4& c,
          float corner = 0.0f)
{
	const int id = t.add(HE::UIWidgetType::Panel);
	auto* e = t.find(id);
	e->name = name; e->parentId = parent;
	e->cornerRadius = glm::vec4(corner);
	if (auto* p = dynamic_cast<HE::UIPanel*>(e)) p->color = c;
	return id;
}

int text(HE::UIWidgetTree& t, int parent, const char* name, const std::string& s,
         float size, const glm::vec4& c = kText, bool wrap = false)
{
	const int id = t.add(HE::UIWidgetType::Text);
	auto* e = t.find(id);
	e->name = name; e->parentId = parent;
	e->sizeY = size * 1.6f;
	e->hitTestable = false;   // a label never takes a click away from what it labels
	if (auto* x = dynamic_cast<HE::UIText*>(e))
	{
		x->text = s; x->fontSize = size; x->color = c;
		x->wordWrap = wrap; x->autoSize = !wrap;
	}
	return id;
}

// A button IS a rectangle with a label child — there is no label field on it —
// so the two are made together or every template writes the same two calls.
int button(HE::UIWidgetTree& t, int parent, const std::string& label,
           float w = 140.0f, float h = 38.0f, const glm::vec4& c = kSurf)
{
	const int id = t.add(HE::UIWidgetType::Button);
	auto* e = t.find(id);
	e->name = label; e->parentId = parent;
	e->sizeX = w; e->sizeY = h; e->cornerRadius = glm::vec4(6.0f);
	if (auto* b = dynamic_cast<HE::UIButton*>(e))
	{
		b->color        = c;
		b->hoveredColor = c + glm::vec4(0.06f, 0.06f, 0.06f, 0.0f);
		b->pressedColor = c - glm::vec4(0.04f, 0.04f, 0.04f, 0.0f);
	}
	const int lbl = text(t, id, "Label", label, 16.0f);
	auto* l = t.find(lbl);
	HE::uiSetAnchorPreset(*l, 5);            // centred in the button
	l->posX = l->posY = 0.0f;
	if (auto* x = dynamic_cast<HE::UIText*>(l)) { x->alignH = 1; x->alignV = 1; }
	return id;
}

int box(HE::UIWidgetTree& t, int parent, HE::UIWidgetType type, const char* name,
        float padding, float spacing)
{
	const int id = t.add(type);
	auto* e = t.find(id);
	e->name = name; e->parentId = parent;
	if (auto* b = dynamic_cast<HE::UIBoxBase*>(e)) { b->padding = padding; b->spacing = spacing; }
	return id;
}

// A gap that eats what is left over. Slot Fill above zero is what pins the row
// after it to the far end, and it is the one piece of box layout nobody guesses.
int spacer(HE::UIWidgetTree& t, int parent, float fill, float size = 8.0f)
{
	const int id = t.add(HE::UIWidgetType::Spacer);
	auto* e = t.find(id);
	e->name = fill > 0.0f ? "Fill" : "Gap"; e->parentId = parent;
	e->sizeX = e->sizeY = size;
	e->slotFill = fill;
	return id;
}

// The full-bleed ground every template starts from, plus a vertical box inside
// it that the template fills. Returns the box.
int shell(HE::UIWidgetTree& t, float padding = 0.0f, float spacing = 0.0f)
{
	t.canvasWidth  = 1280.0f;
	t.canvasHeight = 720.0f;
	// 0, not -1: "direct child of the canvas" is spelled zero (UIElement.h:368),
	// and every loop that enumerates roots looks for exactly that — the
	// Outliner's drawElem(tree, 0), the Designer's childrenOf(0), the layout
	// pass. A -1 here still DRAWS right, because parentRectOf falls back to the
	// canvas rect when the parent cannot be found, so the app looked correct
	// while every hierarchy list stayed empty.
	const int root = panel(t, 0, "Root", kBack);
	auto* r = t.find(root);
	HE::uiSetAnchorPreset(*r, 15);            // stretched to all four edges
	r->posX = r->posY = r->sizeX = r->sizeY = 0.0f;

	const int col = box(t, root, HE::UIWidgetType::VerticalBox, "Content", padding, spacing);
	auto* c = t.find(col);
	HE::uiSetAnchorPreset(*c, 15);
	c->posX = c->posY = c->sizeX = c->sizeY = 0.0f;
	return col;
}

// The line each template leaves for its reader. Same sentence shape everywhere:
// what already works, and the one wire they write first.
int hint(HE::UIWidgetTree& t, int parent, const std::string& s)
{
	const int id = text(t, parent, "Hint", s, 14.0f, kMuted, true);
	t.find(id)->sizeY = 44.0f;
	return id;
}

// ── Sidebar ──────────────────────────────────────────────────────────────────
void sidebar(HE::UIWidgetTree& t, const std::string& projectName)
{
	const int col = shell(t);

	const int split = t.add(HE::UIWidgetType::Splitter);
	{
		auto* s = t.find(split);
		s->name = "Split"; s->parentId = col; s->slotFill = 1.0f;
		if (auto* sp = dynamic_cast<HE::UISplitter*>(s))
		{
			sp->vertical = false; sp->ratio = 0.22f;
			sp->minFirst = 140.0f; sp->minSecond = 240.0f;
		}
	}

	const int nav = box(t, split, HE::UIWidgetType::VerticalBox, "Sidebar", 12.0f, 6.0f);
	text(t, nav, "AppName", projectName, 20.0f);
	spacer(t, nav, 0.0f, 10.0f);
	for (const char* item : { "Home", "Library", "Activity" })
		button(t, nav, item, 0.0f, 38.0f);
	spacer(t, nav, 1.0f);
	button(t, nav, "Settings", 0.0f, 38.0f);

	const int page = box(t, split, HE::UIWidgetType::VerticalBox, "Page", 24.0f, 12.0f);
	text(t, page, "Title", "Home", 28.0f);
	text(t, page, "Body",
	     "The divider between the two panes is draggable, and the sidebar keeps its "
	     "minimum width.", 16.0f, kMuted, true);
	hint(t, page,
	     "Next: give this page a name, then wire a sidebar button's On Clicked to set "
	     "Title's Text — that one wire is the whole navigation.");
	spacer(t, page, 1.0f);
}

// ── Wizard ───────────────────────────────────────────────────────────────────
void wizard(HE::UIWidgetTree& t, const std::string& projectName)
{
	const int col = shell(t, 32.0f, 14.0f);

	text(t, col, "Title", projectName + " Setup", 28.0f);
	text(t, col, "Step", "Step 1 of 3", 15.0f, kMuted);

	const int bar = t.add(HE::UIWidgetType::ProgressBar);
	{
		auto* b = t.find(bar);
		b->name = "Progress"; b->parentId = col; b->sizeY = 8.0f;
		if (auto* p = dynamic_cast<HE::UIProgressBar*>(b))
		{
			p->value = 1.0f / 3.0f;
			p->fillColor = kAccent;
			p->backColor = kSurf;
		}
	}

	const int card = panel(t, col, "Card", kSurf, 10.0f);
	t.find(card)->slotFill = 1.0f;
	const int inner = box(t, card, HE::UIWidgetType::VerticalBox, "StepContent", 20.0f, 10.0f);
	{
		auto* i = t.find(inner);
		HE::uiSetAnchorPreset(*i, 15);
		i->posX = i->posY = i->sizeX = i->sizeY = 0.0f;
	}
	text(t, inner, "Question", "What should we call it?", 20.0f);
	const int field = t.add(HE::UIWidgetType::TextInput);
	{
		auto* f = t.find(field);
		f->name = "Answer"; f->parentId = inner; f->sizeY = 36.0f;
		f->cornerRadius = glm::vec4(6.0f);
		if (auto* x = dynamic_cast<HE::UITextInput*>(f)) x->placeholder = "Name";
	}
	hint(t, inner,
	     "Next: wire Next's On Clicked to raise Progress's Value and swap this text — a "
	     "step is a value, not a screen.");
	spacer(t, inner, 1.0f);

	const int row = box(t, col, HE::UIWidgetType::HorizontalBox, "Buttons", 0.0f, 10.0f);
	t.find(row)->sizeY = 44.0f;
	button(t, row, "Back");
	spacer(t, row, 1.0f);
	button(t, row, "Next", 140.0f, 38.0f, kAccent);
}

// ── Dashboard ────────────────────────────────────────────────────────────────
void dashboard(HE::UIWidgetTree& t, const std::string& projectName)
{
	const int col = shell(t, 24.0f, 16.0f);

	const int head = box(t, col, HE::UIWidgetType::HorizontalBox, "Header", 0.0f, 10.0f);
	t.find(head)->sizeY = 44.0f;
	text(t, head, "Title", projectName, 26.0f);
	spacer(t, head, 1.0f);
	button(t, head, "Refresh", 120.0f, 36.0f);

	// Two columns of equal share, two rows: the shape a dashboard is, said once.
	const int grid = t.add(HE::UIWidgetType::Grid);
	{
		auto* g = t.find(grid);
		g->name = "Cards"; g->parentId = col; g->slotFill = 1.0f;
		if (auto* x = dynamic_cast<HE::UIGrid*>(g))
		{
			x->columns = { "*", "*" };
			x->rows    = { "*", "*" };
			x->spacing = x->rowSpacing = 16.0f;
			x->reparse();
		}
	}

	struct Card { const char* title; const char* value; float fill; };
	const Card cards[] = {
		{ "Sessions",  "1,284", 0.72f },
		{ "Errors",    "3",     0.08f },
		{ "Storage",   "46 GB", 0.46f },
		{ "Uptime",    "99.4 %",0.99f },
	};
	for (const Card& c : cards)
	{
		const int p = panel(t, grid, c.title, kSurf, 10.0f);
		const int in = box(t, p, HE::UIWidgetType::VerticalBox, "Body", 16.0f, 6.0f);
		{
			auto* i = t.find(in);
			HE::uiSetAnchorPreset(*i, 15);
			i->posX = i->posY = i->sizeX = i->sizeY = 0.0f;
		}
		text(t, in, "Label", c.title, 15.0f, kMuted);
		text(t, in, "Value", c.value, 34.0f);
		spacer(t, in, 1.0f);
		const int b = t.add(HE::UIWidgetType::ProgressBar);
		auto* e = t.find(b);
		e->name = "Bar"; e->parentId = in; e->sizeY = 6.0f;
		if (auto* pb = dynamic_cast<HE::UIProgressBar*>(e))
		{
			pb->value = c.fill; pb->fillColor = kAccent; pb->backColor = kBack;
		}
	}

	hint(t, col,
	     "Next: wire Refresh's On Clicked to set a card's Value — every tile here is a "
	     "Text and a Progress Bar, both writable from a graph.");
}

// ── Form / Editor ────────────────────────────────────────────────────────────
void form(HE::UIWidgetTree& t, const std::string& projectName)
{
	const int col = shell(t, 24.0f, 14.0f);

	text(t, col, "Title", projectName, 26.0f);
	text(t, col, "Subtitle", "Edit the fields and save.", 15.0f, kMuted);

	// The form scrolls, because a form is the one layout that always outgrows
	// its window, and finding that out later means rebuilding it.
	const int scroll = box(t, col, HE::UIWidgetType::ScrollBox, "Scroll", 0.0f, 10.0f);
	t.find(scroll)->slotFill = 1.0f;

	const int grid = t.add(HE::UIWidgetType::Grid);
	{
		auto* g = t.find(grid);
		g->name = "Fields"; g->parentId = scroll;
		if (auto* x = dynamic_cast<HE::UIGrid*>(g))
		{
			// A label column that fits its labels, beside a field column that
			// takes the rest — the reason Grid exists.
			x->columns = { "auto", "*" };
			x->rows    = { "auto", "auto", "auto", "auto" };
			x->spacing = 12.0f; x->rowSpacing = 10.0f;
			x->reparse();
		}
	}

	auto label = [&](const char* s)
	{
		const int id = text(t, grid, s, s, 16.0f, kMuted);
		t.find(id)->sizeY = 34.0f;
	};

	label("Name");
	{
		const int f = t.add(HE::UIWidgetType::TextInput);
		auto* e = t.find(f);
		e->name = "Name"; e->parentId = grid; e->sizeY = 34.0f;
		e->cornerRadius = glm::vec4(6.0f);
		if (auto* x = dynamic_cast<HE::UITextInput*>(e)) x->placeholder = "Untitled";
	}
	label("Kind");
	{
		const int f = t.add(HE::UIWidgetType::ComboBox);
		auto* e = t.find(f);
		e->name = "Kind"; e->parentId = grid; e->sizeY = 34.0f;
		e->cornerRadius = glm::vec4(6.0f);
		if (auto* x = dynamic_cast<HE::UIComboBox*>(e))
			x->options = { "Draft", "Published", "Archived" };
	}
	label("Amount");
	{
		const int f = t.add(HE::UIWidgetType::Slider);
		auto* e = t.find(f);
		e->name = "Amount"; e->parentId = grid; e->sizeY = 28.0f;
		if (auto* x = dynamic_cast<HE::UISlider*>(e)) { x->value = 0.35f; x->fillColor = kAccent; }
	}
	label("Options");
	{
		const int f = t.add(HE::UIWidgetType::CheckBox);
		auto* e = t.find(f);
		e->name = "Notify"; e->parentId = grid; e->sizeY = 28.0f;
		if (auto* x = dynamic_cast<HE::UICheckBox*>(e)) x->label = "Notify me about changes";
	}

	hint(t, col,
	     "Next: wire Save's On Clicked to read Name's Text — the fields already type, "
	     "toggle and drag on their own.");

	const int row = box(t, col, HE::UIWidgetType::HorizontalBox, "Actions", 0.0f, 10.0f);
	t.find(row)->sizeY = 44.0f;
	spacer(t, row, 1.0f);
	button(t, row, "Cancel");
	button(t, row, "Save", 140.0f, 38.0f, kAccent);
}

// ── Tool with a toolbar ──────────────────────────────────────────────────────
void tool(HE::UIWidgetTree& t, const std::string& projectName)
{
	const int col = shell(t);

	const int barPanel = panel(t, col, "Toolbar", kSurf);
	t.find(barPanel)->sizeY = 48.0f;
	const int bar = box(t, barPanel, HE::UIWidgetType::HorizontalBox, "Buttons", 8.0f, 8.0f);
	{
		auto* b = t.find(bar);
		HE::uiSetAnchorPreset(*b, 15);
		b->posX = b->posY = b->sizeX = b->sizeY = 0.0f;
	}
	for (const char* item : { "New", "Open", "Save" })
		button(t, bar, item, 84.0f, 32.0f);
	spacer(t, bar, 1.0f);
	{
		const int f = t.add(HE::UIWidgetType::TextInput);
		auto* e = t.find(f);
		e->name = "Search"; e->parentId = bar; e->sizeX = 220.0f; e->sizeY = 32.0f;
		e->cornerRadius = glm::vec4(16.0f);
		if (auto* x = dynamic_cast<HE::UITextInput*>(e)) x->placeholder = "Search";
	}

	const int split = t.add(HE::UIWidgetType::Splitter);
	{
		auto* s = t.find(split);
		s->name = "Split"; s->parentId = col; s->slotFill = 1.0f;
		if (auto* sp = dynamic_cast<HE::UISplitter*>(s))
		{
			sp->vertical = false; sp->ratio = 0.28f;
			sp->minFirst = 160.0f; sp->minSecond = 240.0f;
		}
	}

	const int list = box(t, split, HE::UIWidgetType::ScrollBox, "Items", 8.0f, 4.0f);
	for (int i = 1; i <= 12; ++i)
	{
		const int rowPanel = panel(t, list, "Item", kSurf, 6.0f);
		t.find(rowPanel)->sizeY = 32.0f;
		const int lbl = text(t, rowPanel, "Label", "Item " + std::to_string(i), 15.0f);
		auto* l = t.find(lbl);
		HE::uiSetAnchorPreset(*l, 3);   // centred on the left edge
		l->posX = 10.0f; l->posY = 0.0f;
		if (auto* x = dynamic_cast<HE::UIText*>(l)) x->alignV = 1;
	}

	const int work = box(t, split, HE::UIWidgetType::VerticalBox, "Work", 24.0f, 10.0f);
	text(t, work, "Title", projectName, 26.0f);
	text(t, work, "Body",
	     "The list scrolls, the divider drags, the search field types. This pane is where "
	     "the tool's own view goes.", 16.0f, kMuted, true);
	hint(t, work,
	     "Next: turn Items into a List View if the list gets long — it realizes only the "
	     "rows that fit, however many items there are.");
	spacer(t, work, 1.0f);

	const int statusPanel = panel(t, col, "StatusBar", kSurf);
	t.find(statusPanel)->sizeY = 26.0f;
	const int status = box(t, statusPanel, HE::UIWidgetType::HorizontalBox, "Status", 8.0f, 8.0f);
	{
		auto* s = t.find(status);
		HE::uiSetAnchorPreset(*s, 15);
		s->posX = s->posY = s->sizeX = s->sizeY = 0.0f;
	}
	text(t, status, "State", "Ready", 13.0f, kMuted);
	spacer(t, status, 1.0f);
	text(t, status, "Count", "12 items", 13.0f, kMuted);
}
} // namespace tpl

// The root widget a preset lays down. Application keeps the panel-with-a-name it
// always had; the five shaped ones each build their own frame. One switch, so a
// new template is one case and one entry in the picker.
std::string presetWidgetTreeJson(ProjectPreset preset, const std::string& projectName)
{
	HE::UIWidgetTree tree;
	switch (preset)
	{
	case ProjectPreset::AppSidebar:   tpl::sidebar(tree, projectName);   break;
	case ProjectPreset::AppWizard:    tpl::wizard(tree, projectName);    break;
	case ProjectPreset::AppDashboard: tpl::dashboard(tree, projectName); break;
	case ProjectPreset::AppForm:      tpl::form(tree, projectName);      break;
	case ProjectPreset::AppTool:      tpl::tool(tree, projectName);      break;
	default:
		return rootWidgetTreeJson(projectName);
	}
	return HE::uiWidgetTreeToJson(tree);
}

// Write the root widget as a real .hasset: META (so the content browser and every
// picker can see what it is) plus the tree chunk. Same shape the editor's own
// "New UI Widget" writes, because a template asset that differs from a
// hand-made one is a second format nobody maintains.
bool writeRootWidgetAsset(const fs::path& root, const std::string& projectName,
                          ProjectPreset preset)
{
	HAsset::Writer w;
	const HE::UUID assetId = HE::UUID::generate();
	std::vector<uint8_t> meta;
	HAsset::Writer::appendPOD(meta, static_cast<uint16_t>(HE::AssetType::Widget));
	HAsset::Writer::appendPOD(meta, assetId.hi);
	HAsset::Writer::appendPOD(meta, assetId.lo);
	HAsset::Writer::appendString(meta, std::string("RootWidget"));
	HAsset::Writer::appendString(meta, std::string(kRootWidgetRel));
	w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());

	const std::string treeJson = presetWidgetTreeJson(preset, projectName);
	w.addChunk(HAsset::CHUNK_UIWT, treeJson.data(), treeJson.size());

	return w.write((root / "Content" / kRootWidgetRel).string(),
	               static_cast<uint16_t>(HE::AssetType::Widget));
}

// The GameInstance: OnInit → Create Widget(RootWidget) → Show Widget. Built as a
// Graph and serialised with the engine's own toJson rather than hand-written
// JSON — the node/link format is internal and would drift out from under a
// literal.
//
// Three nodes, not two: Create Widget makes an INSTANCE of the widget class and
// leaves it hidden; Show Widget is what puts it on screen.
bool writeAppGameInstance(const fs::path& root)
{
	HorizonCode::Graph g;

	// Laid out left to right along one row. Positions are not decoration: nodes
	// all default to (0, 0), and a graph written without them opens as a single
	// pile in which only the last node drawn is visible.
	constexpr float kY      = 0.0f;
	constexpr float kColGap = 260.0f;

	HorizonCode::Node ev;
	ev.id   = g.nextId++;
	ev.type = HorizonCode::NodeType::Event;
	ev.s    = "OnInit";
	ev.x    = 0.0f;  ev.y = kY;
	g.nodes.push_back(ev);

	HorizonCode::Node create;
	create.id   = g.nextId++;
	create.type = HorizonCode::NodeType::CreateWidget;
	create.s    = kRootWidgetRel;
	create.x    = kColGap;  create.y = kY;
	g.nodes.push_back(create);

	HorizonCode::Node show;
	show.id   = g.nextId++;
	show.type = HorizonCode::NodeType::ShowWidget;
	show.x    = kColGap * 2.0f;  show.y = kY;
	g.nodes.push_back(show);

	// A node's pins live in ONE flat index space, in the order exec-in, exec-out,
	// data-in, data-out. Computed from the signature rather than written as
	// literals: the numbers depend on how many pins each node type happens to
	// have, and a literal would be silently wrong the day one of them gains an
	// input.
	auto execOutPin = [](const HorizonCode::Node& n, int k)
	{
		const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
		return static_cast<int>(s.execIns.size()) + k;
	};
	auto execInPin  = [](const HorizonCode::Node&, int k) { return k; };
	auto dataOutPin = [](const HorizonCode::Node& n, int k)
	{
		const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
		return static_cast<int>(s.execIns.size() + s.execOuts.size() + s.dataIns.size()) + k;
	};
	auto dataInPin  = [](const HorizonCode::Node& n, int k)
	{
		const HorizonCode::NodeSig s = HorizonCode::signatureOf(n);
		return static_cast<int>(s.execIns.size() + s.execOuts.size()) + k;
	};

	// Exec: event → create → show. Data: the widget id Create Widget hands out
	// goes into Show Widget's input. connect() validates, so a refused link is a
	// bug in this function and says so instead of shipping a graph that does
	// nothing.
	const bool wired =
		g.connect(ev.id,     execOutPin(ev, 0),     create.id, execInPin(create, 0)) &&
		g.connect(create.id, execOutPin(create, 0), show.id,   execInPin(show, 0))   &&
		g.connect(create.id, dataOutPin(create, 0), show.id,   dataInPin(show, 0));
	if (!wired)
		HE_LOG_WARN(Config, "%s", "Application template: could not wire the GameInstance graph "
		                          "— the preview will start empty");

	std::ofstream out(root / "GameInstance.hcode", std::ios::trunc);
	if (!out.is_open()) return false;
	out << HorizonCode::toJson(g);
	return out.good();
}
} // namespace

// ─── Export profiles ──────────────────────────────────────────────────────────

std::vector<ExportProfile> defaultExportProfiles()
{
	ExportProfile dev;
	dev.name             = "Development";
	dev.compress         = false;  // fast iteration: store, no crypto
	dev.encrypt          = false;
	dev.enableModSupport = true;
	dev.devTools         = true;

	ExportProfile ship;
	ship.name             = "Shipping";
	ship.compress         = true;  // zstd + AES for distribution
	ship.encrypt          = true;
	ship.enableModSupport = false;

	return { dev, ship };
}

// Type-checked json getters. .heproj manifests are user-editable text; nlohmann's
// value()/get<> throw type_error on a wrong-typed value, which would escape
// loadProject and (because the editor auto-loads the last project on startup)
// crash-loop the editor until the file is hand-fixed. Wrong types → default.
static std::string jsonString(const json& j, const char* key, const std::string& def = {})
{
	auto it = j.find(key);
	return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}
// A fresh project identity, hex, lower case. Written into the manifest as "id".
static std::string newProjectId()
{
	const HE::UUID u = HE::UUID::generate();
	char buf[33];
	std::snprintf(buf, sizeof(buf), "%016llx%016llx",
	              static_cast<unsigned long long>(u.hi),
	              static_cast<unsigned long long>(u.lo));
	return buf;
}

static bool jsonBool(const json& j, const char* key, bool def)
{
	auto it = j.find(key);
	return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
}

static json profileToJson(const ExportProfile& p)
{
	json j;
	j["name"]             = p.name;
	j["compress"]         = p.compress;
	j["encrypt"]          = p.encrypt;
	j["enableModSupport"] = p.enableModSupport;
	j["devTools"]         = p.devTools;
	j["startupScene"]     = p.startupScene;
	j["outputDir"]        = p.outputDir;
	j["excludePatterns"]  = p.excludePatterns;
	j["incremental"]      = p.incremental;
	j["targetPlatform"]   = p.targetPlatform;
	j["appBundle"]        = p.appBundle;
	j["shaderBackends"]   = p.shaderBackends;
	j["autoShaderBackends"] = p.autoShaderBackends;
	j["compileHorizonCode"] = p.compileHorizonCode;
	j["hcStopOnFailure"]    = p.hcStopOnFailure;
	j["textureFormat"]      = p.textureFormat;
	j["textureQuality"]     = p.textureQuality;
	j["compressTextureArrays"] = p.compressTextureArrays;
	j["bakeMeshTextures"]      = p.bakeMeshTextures;
	j["bakeFarLandscape"]      = p.bakeFarLandscape;
	j["farLandscapeBudgetMB"]  = p.farLandscapeBudgetMB;
	j["bakeCellHlod"]          = p.bakeCellHlod;
	j["onlyReferenced"]        = p.onlyReferenced;
	j["alwaysIncludePatterns"] = p.alwaysIncludePatterns;
	return j;
}

static ExportProfile profileFromJson(const json& j)
{
	ExportProfile p;
	p.name             = jsonString(j, "name");
	p.compress         = jsonBool(j, "compress", true);
	p.encrypt          = jsonBool(j, "encrypt", false);
	p.enableModSupport = jsonBool(j, "enableModSupport", false);
	p.devTools         = jsonBool(j, "devTools", p.name == "Development");
	p.startupScene     = jsonString(j, "startupScene");
	// Not read: the output directory is derived (<root>/Export/<name>) on every
	// machine; a stored absolute path would be foreign on another OS.
	p.incremental      = jsonBool(j, "incremental", true);
	// Not read either: exports build for this machine (the field stays for the
	// one-run copy project_build makes).
	p.targetPlatform   = "Host";
	p.appBundle        = jsonBool(j, "appBundle", false);
	p.shaderBackends   = j.contains("shaderBackends") && j["shaderBackends"].is_number_unsigned()
	                     ? j["shaderBackends"].get<uint32_t>() : ((1u << 4) | (1u << 0));
	// Absent in a profile saved before the field: the old default set was never a deliberate
	// choice (nobody ships Metal AND OpenGL by intent), anything else was.
	p.autoShaderBackends = jsonBool(j, "autoShaderBackends", p.shaderBackends == ((1u << 4) | (1u << 0)));
	p.compileHorizonCode = jsonBool(j, "compileHorizonCode", false);
	p.hcStopOnFailure    = jsonBool(j, "hcStopOnFailure", false);
	// "compileGameFromSdk" (topic 211) is read by nobody any more: every export
	// compiles its game from the engine SDK (topic 222 step 3). A project saved
	// with it still loads; the key is dropped on the next save.
	p.textureFormat      = jsonString(j, "textureFormat", "Auto");
	if (p.textureFormat != "None") p.textureFormat = "Auto";   // one spelling, not a guess
	p.textureQuality     = j.contains("textureQuality") && j["textureQuality"].is_number_integer()
	                     ? std::clamp(j["textureQuality"].get<int>(), 0, 2) : 0;
	p.compressTextureArrays = jsonBool(j, "compressTextureArrays", true);
	p.bakeMeshTextures      = jsonBool(j, "bakeMeshTextures", true);
	p.bakeFarLandscape      = jsonBool(j, "bakeFarLandscape", true);
	p.bakeCellHlod          = jsonBool(j, "bakeCellHlod", true);
	p.farLandscapeBudgetMB  = (j.contains("farLandscapeBudgetMB") && j["farLandscapeBudgetMB"].is_number_integer())
	                              ? std::clamp(j["farLandscapeBudgetMB"].get<int>(), 16, 16384) : 512;
	p.onlyReferenced        = jsonBool(j, "onlyReferenced", true);
	if (auto it = j.find("alwaysIncludePatterns"); it != j.end() && it->is_array())
		for (const auto& e : *it)
			if (e.is_string()) p.alwaysIncludePatterns.push_back(e.get<std::string>());
	if (auto it = j.find("excludePatterns"); it != j.end() && it->is_array())
		for (const auto& e : *it)
			if (e.is_string()) p.excludePatterns.push_back(e.get<std::string>());
	return p;
}

// Read profiles from a .heproj json; seeds the defaults when absent/empty so
// callers can rely on exportProfiles never being empty.
static void readProfiles(const json& j, ProjectData& data)
{
	data.exportProfiles.clear();
	if (auto it = j.find("exportProfiles"); it != j.end() && it->is_array())
		for (const auto& e : *it)
		{
			if (!e.is_object()) continue; // malformed entry: skip, don't throw
			ExportProfile p = profileFromJson(e);
			if (!p.name.empty()) data.exportProfiles.push_back(std::move(p));
		}
	if (data.exportProfiles.empty())
		data.exportProfiles = defaultExportProfiles();

	data.activeExportProfile = jsonString(j, "activeExportProfile");
	const bool known = std::any_of(data.exportProfiles.begin(), data.exportProfiles.end(),
		[&](const ExportProfile& p) { return p.name == data.activeExportProfile; });
	if (!known) data.activeExportProfile = data.exportProfiles.front().name;
}

namespace HE::tools
{

const char* toString(ProjectScriptLanguage lang)
{
	switch (lang)
	{
	case ProjectScriptLanguage::Lua:    return "Lua";
	case ProjectScriptLanguage::Python: return "Python";
	case ProjectScriptLanguage::Cpp:    return "Cpp";
	case ProjectScriptLanguage::HorizonCode:
	default:                            return "HorizonCode";
	}
}

ProjectScriptLanguage projectScriptLanguageFromString(const std::string& s)
{
	if (s == "Lua")    return ProjectScriptLanguage::Lua;
	if (s == "Python") return ProjectScriptLanguage::Python;
	if (s == "Cpp")    return ProjectScriptLanguage::Cpp;
	return ProjectScriptLanguage::HorizonCode; // unknown/missing → default
}

} // namespace HE::tools

// ─── Native C++ gameplay scaffolding ─────────────────────────────────────────

std::string HE::tools::cppIdentifier(const std::string& name)
{
	std::string id;
	id.reserve(name.size());
	for (char c : name)
	{
		unsigned char u = static_cast<unsigned char>(c);
		id.push_back((std::isalnum(u) || c == '_') ? c : '_');
	}
	if (id.empty()) return "Unnamed";
	if (std::isdigit(static_cast<unsigned char>(id.front()))) id.insert(id.begin(), '_');
	return id;
}

namespace
{
// Write text to a file, creating parent folders. Overwrites.
bool writeTextFile(const fs::path& path, const std::string& content)
{
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	std::ofstream out(path, std::ios::trunc | std::ios::binary);
	if (!out.is_open()) return false;
	out << content;
	return out.good();
}

// Write only if the file does not already exist (idempotent scaffolding). Missing
// → written; present → left as-is. Returns false only on a write failure.
bool writeTextFileIfAbsent(const fs::path& path, const std::string& content)
{
	if (fs::exists(path)) return true;
	return writeTextFile(path, content);
}
} // namespace

bool scaffoldTutorialProject(const std::string& projectRoot,
                             const std::string& projectName)
{
	const std::string readme =
		"# " + projectName + "\n"
		"\n"
		"A sandbox created by the Horizon Engine editor for the interactive tutorial.\n"
		"Nothing in here is special — it is an ordinary project, and every change you\n"
		"make while following the tour is a change to a real project you can keep.\n"
		"\n"
		"## What is already in it\n"
		"\n"
		"`Content/StartupScene.hescene` opens with:\n"
		"\n"
		"- **Sky** and **Weather** entities (atmosphere, clouds, wind — all scene data)\n"
		"- **Ground**, a wide flattened cube to stand things on\n"
		"- **Cube**, a single box above the ground to select, move and re-material\n"
		"- **Point Light**, a local light next to it\n"
		"\n"
		"## Reopening the tour\n"
		"\n"
		"Help - Interactive Tutorial. Your place in it is remembered between sessions,\n"
		"and the Tutorial template in the Project Hub recreates this sandbox at any\n"
		"time if you want to start over without touching the project you built here.\n";

	std::error_code ec;
	fs::create_directories(fs::path(projectRoot), ec);
	return writeTextFileIfAbsent(fs::path(projectRoot) / "TUTORIAL.md", readme);
}

// ─── Third-person starter ────────────────────────────────────────────────────
namespace
{
// One .hasset container: the META chunk every asset needs to be discoverable,
// then whatever payload chunks the type carries. Written by hand rather than
// through ContentManager because HorizonTools is a build-time library and does
// not link the scene/content runtime — and because a project has to be complete
// on disk before anything opens it.
bool writeChunkedAsset(const fs::path& file, const std::string& contentRelative,
                       const std::string& name, HE::AssetType type,
                       const std::vector<std::pair<uint32_t, std::string>>& chunks)
{
	std::error_code ec;
	if (fs::exists(file, ec)) return true;   // never clobber
	fs::create_directories(file.parent_path(), ec);

	HAsset::Writer w;
	std::vector<uint8_t> meta;
	HAsset::Writer::appendPOD(meta, static_cast<uint16_t>(type));
	const HE::UUID id = HE::UUID::generate();
	HAsset::Writer::appendPOD(meta, id.hi);
	HAsset::Writer::appendPOD(meta, id.lo);
	HAsset::Writer::appendString(meta, name);
	// Relative to <project>/Content, NOT to the project root — that is the path
	// scheme the content manager and Create Object both speak. (The .heproj
	// manifest's startupScene uses the other one, which is a trap worth naming.)
	HAsset::Writer::appendString(meta, contentRelative);
	w.addChunk(HAsset::CHUNK_META, meta.data(), meta.size());
	for (const auto& [chunkId, payload] : chunks)
		w.addChunk(chunkId, payload.data(), payload.size());
	return w.write(file.string(), static_cast<uint16_t>(type));
}

// The controller's graph: Begin Play → Create Object(PlayerCharacter) → Possess.
//
// Written as JSON text rather than built through the graph API for the same
// reason the scene above is: HorizonTools does not link HorizonCode. Three
// things about this format are easy to get wrong and silent when wrong, so they
// are named here rather than discovered again:
//
//  * Node "type" is the DISPLAY NAME, and it is an on-disk key. A misspelling
//    drops the node AND every link touching it, without an error.
//  * Link pin indices are ABSOLUTE in the unified pin space
//    [execIns][execOuts][dataIns][dataOuts]. An exec Engine Call therefore has
//    execIn 0, execOut 1, and its first argument at 2.
//  * An exec Engine Call MUST carry "hasArg": true. Without it the node loads
//    as a pure data node, every pin shifts by two, and the exec chain stops
//    there in silence.
//
// Create Object rather than the row displayed as "Spawn Class": Possess takes
// object references, Spawn Class answers an entity id, and there is no
// conversion between the two. The Location pin is wired from a Make Vector 3
// (rather than given an inline default) because Create Object decides placement
// by whether the pin is WIRED — an unwired pin means "leave it where the class
// authored it", so a default alone would be ignored.
constexpr const char* kControllerGraph = R"JSON({
  "nextId": 6,
  "nodes": [
    { "id": 1, "type": "Event",         "pos": [ -280.0, 0.0 ], "s": "BeginPlay" },
    { "id": 3, "type": "Make Vector 3", "pos": [ -280.0, 160.0 ],
      "pinDefaults": [ { "i": 0, "t": 1, "v": 0.0 },
                       { "i": 1, "t": 1, "v": 1.2 },
                       { "i": 2, "t": 1, "v": 0.0 } ] },
    { "id": 2, "type": "Create Object", "pos": [ 20.0, 0.0 ],
      "s": "Gameplay/PlayerCharacter.hasset" },
    { "id": 5, "type": "Get Self",      "pos": [ 280.0, 150.0 ] },
    { "id": 4, "type": "Engine Call",   "pos": [ 460.0, 0.0 ],
      "s": "Gameplay.Player.possess", "hasArg": true,
      "params": [ { "name": "player",    "type": 7 },
                  { "name": "character", "type": 7 } ] }
  ],
  "links": [
    [ 1, 0, 2, 0 ],
    [ 3, 3, 2, 2 ],
    [ 2, 1, 4, 0 ],
    [ 5, 0, 4, 2 ],
    [ 2, 4, 4, 3 ]
  ],
  "variables": []
})JSON";

// The character's graph: the Move axis drives Move, the Jump button drives Jump.
//
// The Entity pins of Move and Jump are deliberately UNWIRED. A leading parameter
// named "entity" means "the entity of the class making the call" when it is left
// empty, which is exactly what a character doing something to itself means. That
// is also the shape a reader should copy, so the template must not model the
// old, noisier way.
//
// Break Vector 2 → Make Vector 3 is mandatory, not decoration: the axis arrives
// as a Vec2 and Move wants a Vec3, and the graph deliberately refuses to convert
// between them. X maps to X and Y maps to Z, because the pair is a direction on
// the GROUND plane; the height component stays unwired at zero.
constexpr const char* kCharacterGraph = R"JSON({
  "nextId": 7,
  "nodes": [
    { "id": 1, "type": "Input Action",   "pos": [ -360.0, 0.0 ],
      "s": "Move", "propType": 5, "hasArg": true },
    { "id": 2, "type": "Break Vector 2", "pos": [ -140.0, 110.0 ] },
    { "id": 3, "type": "Make Vector 3",  "pos": [ 60.0, 110.0 ] },
    { "id": 4, "type": "Engine Call",    "pos": [ 280.0, 0.0 ],
      "s": "Gameplay.Locomotion.move", "hasArg": true,
      "params": [ { "name": "entity",    "type": 3 },
                  { "name": "direction", "type": 11 } ] },
    { "id": 5, "type": "Input Action",   "pos": [ -360.0, 300.0 ], "s": "Jump" },
    { "id": 6, "type": "Engine Call",    "pos": [ 280.0, 300.0 ],
      "s": "Gameplay.Locomotion.jump", "hasArg": true,
      "params":  [ { "name": "entity", "type": 3 },
                   { "name": "speed",  "type": 1 } ],
      "results": [ { "name": "jumped", "type": 2 } ] }
  ],
  "links": [
    [ 1, 0, 4, 0 ],
    [ 1, 1, 2, 0 ],
    [ 2, 1, 3, 0 ],
    [ 2, 2, 3, 2 ],
    [ 3, 3, 4, 3 ],
    [ 5, 0, 6, 0 ]
  ],
  "variables": []
})JSON";

// ── The settings menu (Thema 85, Schritt 5) ──────────────────────────────────
// A widget that does nothing but call the player-settings rows: deadzone, stick
// look speed and invert, VSync, fullscreen, volume, and the Jump binding on both
// devices. The menu hangs on the API, not the other way round — everything it
// does, a project's own menu can do with the same nodes.
//
// Built through the graph API rather than written as JSON: forty-odd nodes of
// hand-counted absolute pin indices is exactly the kind of literal the note
// above kControllerGraph warns about. The Engine Call nodes still carry their
// params by hand (the registry lives a layer up, in HE_Scene), which is why
// test_third_person_template checks every one of them against the registry.
constexpr const char* kSettingsMenuRel = "UI/SettingsMenu.hasset";

using HcPin = HorizonCode::PinType;

// Pins by kind and position, computed from the node's signature — the unified
// index space shifts with every node type's pin count (see writeAppGameInstance).
struct GraphBuilder
{
	HorizonCode::Graph g;
	bool ok = true;
	// The sub-graph new nodes land in: 0 = the event graph, else the owning
	// FunctionEntry's id — which is also what the entry itself carries, the way
	// the editor's own "add function" writes it (UIEditorPanel).
	int scope = 0;

	int add(HorizonCode::Node n, float x, float y)
	{
		n.x = x; n.y = y; n.subgraph = scope;
		return g.addNode(std::move(n));
	}
	HorizonCode::NodeSig sig(int id) const { return HorizonCode::signatureOf(*g.findNode(id)); }
	int execOut(int id, int k) const { return (int)sig(id).execIns.size() + k; }
	int dataIn(int id, int k) const
	{ const auto s = sig(id); return (int)(s.execIns.size() + s.execOuts.size()) + k; }
	int dataOut(int id, int k) const
	{ const auto s = sig(id); return (int)(s.execIns.size() + s.execOuts.size() + s.dataIns.size()) + k; }

	void exec(int from, int to, int k = 0) { ok &= g.connect(from, execOut(from, k), to, 0); }
	void data(int from, int kOut, int to, int kIn)
	{ ok &= g.connect(from, dataOut(from, kOut), to, dataIn(to, kIn)); }

	int event(const char* name, int elem, float x, float y, HcPin arg = HcPin::Exec)
	{
		HorizonCode::Node n;
		n.type = HorizonCode::NodeType::Event; n.s = name; n.elem = elem;
		if (arg != HcPin::Exec) { n.hasArg = true; n.propType = arg; }
		return add(std::move(n), x, y);
	}
	int call(const char* id, bool isExec, std::vector<HorizonCode::FuncParam> params,
	         std::vector<HorizonCode::FuncParam> results, float x, float y)
	{
		HorizonCode::Node n;
		n.type = HorizonCode::NodeType::EngineCall; n.s = id; n.hasArg = isExec;
		n.params = std::move(params); n.results = std::move(results);
		return add(std::move(n), x, y);
	}
	int setProp(int elem, const char* prop, HcPin type, float x, float y)
	{
		HorizonCode::Node n;
		n.type = HorizonCode::NodeType::SetProperty; n.elem = elem; n.s = prop; n.propType = type;
		return add(std::move(n), x, y);
	}
	int callFn(const char* fn, float x, float y)
	{
		HorizonCode::Node n;
		n.type = HorizonCode::NodeType::FunctionCall; n.s = fn;
		return add(std::move(n), x, y);
	}
	// Opens the function's sub-graph: every node added until endFn() lives in it.
	int fnEntry(const char* fn, float x, float y)
	{
		HorizonCode::Node n;
		n.type = HorizonCode::NodeType::FunctionEntry; n.s = fn; n.access = 0;
		const int id = add(std::move(n), x, y);
		g.findNode(id)->subgraph = id;
		scope = id;
		return id;
	}
	void endFn() { scope = 0; }
	void def(int node, int dataInIndex, HorizonCode::Value v)
	{ g.findNode(node)->pinDefaults[dataInIndex] = std::move(v); }
};

// Engine.Input's pins (Input.md): the enums by their registry key, the player an
// object reference left unwired (= local player 1).
const char* const kInputDeviceEnum = "engine:Input.InputDevice";
const char* const kInputModeEnum   = "engine:Input.InputMode";
constexpr int kKeyboardDevice = 0, kGamepadDevice = 1;   // InputDevice
constexpr int kGameOnly = 0, kUIOnly = 2;                 // InputMode
const HorizonCode::FuncParam kDeviceParam{ "device", HcPin::Enum, false, kInputDeviceEnum };
const HorizonCode::FuncParam kModeParam{ "mode", HcPin::Enum, false, kInputModeEnum };
const HorizonCode::FuncParam kPlayerParam{ "player", HcPin::Ref, false, "handle:Player" };
// An enum argument as a constant node wired in, below the call it feeds (a pin
// default of an enum is stored by entry name and would need the pin's key).
void enumInto(GraphBuilder& b, int to, int kIn, int entry, const char* key)
{
	const HorizonCode::Node* t = b.g.findNode(to);
	HorizonCode::Node n;
	n.type = HorizonCode::NodeType::ConstEnum; n.typeName = key; n.f[0] = (float)entry;
	b.data(b.add(std::move(n), t->x, t->y + 120.0f), 0, to, kIn);
}

// The elements the graph talks to, by id.
struct SettingsMenuIds
{
	int deadzone = 0, sensitivity = 0, invert = 0, vsync = 0, fullscreen = 0, volume = 0;
	int upscaler = 0, upscalerMode = 0, frameGeneration = 0, lowLatency = 0;
	int bindKeyboard = 0, bindKeyboardLabel = 0, bindGamepad = 0, bindGamepadLabel = 0;
	int reset = 0, back = 0;
};

// The graphics combos: what the player reads, and the settings row's name for the
// same entry (settings.kUpscalers / kUpscalerModes / kLowLatencyModes — HE_Scene's,
// which this layer does not link; test_third_person_template holds them equal).
// A combo's options cannot be fed from a graph (no StringList pin), so the lists
// are fixed: an entry this machine cannot run is refused by its setter, and the
// menu's Refresh puts the combo back on what is in force.
struct ComboEntry { const char* label; const char* name; };
constexpr ComboEntry kUpscalerEntries[] = {
	{ "Off", "Off" }, { "AMD FSR", "FSR" }, { "NVIDIA DLSS", "DLSS" }, { "Intel XeSS", "XeSS" }, { "MetalFX", "MetalFX" } };
constexpr ComboEntry kUpscalerModeEntries[] = {
	{ "Native AA", "NativeAA" }, { "Quality", "Quality" }, { "Balanced", "Balanced" },
	{ "Performance", "Performance" }, { "Ultra Performance", "UltraPerformance" } };
constexpr ComboEntry kLowLatencyEntries[] = { { "Off", "Off" }, { "On", "On" }, { "On + Boost", "OnBoost" } };

std::string settingsMenuTreeJson(SettingsMenuIds& ids)
{
	using namespace tpl;
	HE::UIWidgetTree t;
	t.canvasWidth  = 1280.0f;
	t.canvasHeight = 720.0f;

	// A dimmed full-screen ground (the game stays visible behind it) and a card.
	const int root = panel(t, 0, "Root", glm::vec4(0.0f, 0.0f, 0.0f, 0.55f));
	{
		auto* r = t.find(root);
		HE::uiSetAnchorPreset(*r, 15);
		r->posX = r->posY = r->sizeX = r->sizeY = 0.0f;
	}
	const int card = panel(t, root, "Card", kSurf, 12.0f);
	{
		auto* c = t.find(card);
		HE::uiSetAnchorPreset(*c, 5);   // centred
		c->posX = c->posY = 0.0f;
		c->sizeX = 920.0f; c->sizeY = 600.0f;   // two option columns: the general ones and the graphics ones
	}
	const int col = box(t, card, HE::UIWidgetType::VerticalBox, "Content", 24.0f, 10.0f);
	{
		auto* c = t.find(col);
		HE::uiSetAnchorPreset(*c, 15);
		c->posX = c->posY = c->sizeX = c->sizeY = 0.0f;
	}
	text(t, col, "Title", "Settings", 26.0f);

	// As tall as its rows (rowHeight each, 8 between): a grid keeps its own
	// height in the vertical box, and UIGrid's default 300 pushed Reset and Back
	// off the bottom of the card (and of the 720 canvas).
	auto grid = [&](const char* name, int rows, float rowHeight, std::vector<std::string> columns = { "auto", "*" })
	{
		const int id = t.add(HE::UIWidgetType::Grid);
		auto* g = t.find(id);
		g->name = name; g->parentId = col;
		g->sizeY = rows * rowHeight + (rows - 1) * 8.0f;
		if (auto* x = dynamic_cast<HE::UIGrid*>(g))
		{
			x->columns = std::move(columns);
			x->rows.assign((size_t)rows, "auto");
			x->spacing = 16.0f; x->rowSpacing = 8.0f;
			x->reparse();
		}
		return id;
	};
	auto label = [&](int g, const char* s)
	{
		const int id = text(t, g, s, s, 16.0f, kMuted);
		t.find(id)->sizeY = 32.0f;
	};
	auto slider = [&](int g, const char* name, float lo, float hi, float value)
	{
		const int id = t.add(HE::UIWidgetType::Slider);
		auto* e = t.find(id);
		e->name = name; e->parentId = g; e->sizeY = 28.0f;
		if (auto* x = dynamic_cast<HE::UISlider*>(e))
		{ x->minValue = lo; x->maxValue = hi; x->value = value; x->fillColor = kAccent; }
		return id;
	};
	auto check = [&](int g, const char* name)
	{
		const int id = t.add(HE::UIWidgetType::CheckBox);
		auto* e = t.find(id);
		e->name = name; e->parentId = g; e->sizeY = 28.0f;
		if (auto* x = dynamic_cast<HE::UICheckBox*>(e)) x->label = "";
		return id;
	};
	auto combo = [&](int g, const char* name, const auto& entries)
	{
		const int id = t.add(HE::UIWidgetType::ComboBox);
		auto* e = t.find(id);
		e->name = name; e->parentId = g; e->sizeY = 28.0f;
		if (auto* x = dynamic_cast<HE::UIComboBox*>(e))
		{
			x->options.clear();
			for (const ComboEntry& c : entries) x->options.push_back(c.label);
			x->selectedIndex = 0; x->fontSize = 16.0f;
		}
		return id;
	};
	// A button's text is a child element (tpl::button), and the rebind rows
	// rewrite it — so the graph needs the label's id, not the button's.
	auto labelOf = [&](int button)
	{
		for (const auto& e : t.elements)
			if (e && e->parentId == button) return e->id;
		return 0;
	};

	// Ranges: a deadzone past 0.5 swallows half the stick, and a look speed
	// outside a quarter to three times the design is not a preference any
	// more. The API accepts wider (0..0.9, 0.05..10); the menu offers the sane
	// part. Volume 0..1 — boost stays the mixer's business.
	//
	// The controls are named apart from their labels ("VSyncCheck" beside the
	// label "VSync"): a label is named after its text, and two elements called
	// "VSync" is one too many in the designer's outliner.
	// Two pairs per row (the grid fills reading order): the general option on the
	// left, a graphics one on the right (Volume last) — the card stays inside a
	// 720 canvas.
	const int gv = grid("Options", 5, 32.0f, { "auto", "*", "auto", "*" });
	label(gv, "Stick deadzone");   ids.deadzone        = slider(gv, "DeadzoneSlider", 0.0f, 0.5f, 0.15f);
	label(gv, "Upscaler");         ids.upscaler        = combo(gv, "UpscalerCombo", kUpscalerEntries);
	label(gv, "Look sensitivity"); ids.sensitivity     = slider(gv, "SensitivitySlider", 0.25f, 3.0f, 1.0f);
	label(gv, "Upscaler quality"); ids.upscalerMode    = combo(gv, "UpscalerModeCombo", kUpscalerModeEntries);
	label(gv, "Invert look");      ids.invert          = check(gv, "InvertCheck");
	label(gv, "Frame generation"); ids.frameGeneration = check(gv, "FrameGenerationCheck");
	label(gv, "VSync");            ids.vsync           = check(gv, "VSyncCheck");
	label(gv, "Low latency");      ids.lowLatency      = combo(gv, "LowLatencyCombo", kLowLatencyEntries);
	label(gv, "Fullscreen");       ids.fullscreen      = check(gv, "FullscreenCheck");
	label(gv, "Volume");           ids.volume          = slider(gv, "VolumeSlider", 0.0f, 1.0f, 1.0f);

	spacer(t, col, 0.0f, 6.0f);
	text(t, col, "ControlsTitle", "Controls", 20.0f);
	const int gc = grid("Controls", 2, 34.0f);
	label(gc, "Jump (keyboard)");
	// Named for what they rebind, not for the text they start with: the text
	// is whatever the binding is, and changes.
	ids.bindKeyboard      = button(t, gc, "Space", 0.0f, 34.0f);
	t.find(ids.bindKeyboard)->name = "JumpKeyboardButton";
	ids.bindKeyboardLabel = labelOf(ids.bindKeyboard);
	label(gc, "Jump (gamepad)");
	ids.bindGamepad       = button(t, gc, "A (South)", 0.0f, 34.0f);
	t.find(ids.bindGamepad)->name = "JumpGamepadButton";
	ids.bindGamepadLabel  = labelOf(ids.bindGamepad);
	hint(t, col, "Click a binding, then press the new key or button. Escape or Start "
	             "cancels. Move and Look are axes and are not rebindable yet.");

	spacer(t, col, 1.0f);
	const int row = box(t, col, HE::UIWidgetType::HorizontalBox, "Actions", 0.0f, 10.0f);
	t.find(row)->sizeY = 44.0f;
	spacer(t, row, 1.0f);
	ids.reset = button(t, row, "Reset");
	ids.back  = button(t, row, "Back", 140.0f, 38.0f, kAccent);
	return HE::uiWidgetTreeToJson(t);
}


std::string settingsMenuGraphJson(const SettingsMenuIds& ids, bool& ok)
{
	using HorizonCode::Value;
	GraphBuilder b;
	const HorizonCode::FuncParam fDeadzone{ "deadzone", HcPin::Float };
	// Settings (Thema 360): the window mode is an enum, the bus an audio-bus pin
	// (HE::impl::kAudioBusTypeName).
	const std::string kWindowModeEnum = "engine:Settings.Display.WindowMode";
	const HorizonCode::FuncParam kBusParam{ "bus", HcPin::String, false, "audiobus" };

	// Graphics (Thema 360): the public API, one module per upscaling technology.
	// The combos' orders ARE the enums': the upscaler combo is Rendering.Upscaler
	// (Off, FSR, DLSS, XeSS, MetalFX), the quality combo each technology's mode
	// minus Off (NativeAA … UltraPerformance = 1 … 5), the low-latency combo
	// Off, On, On + Boost. A technology that is not running answers Off (0), so the
	// SUM of a feature's mode over the technologies is the running one's.
	static constexpr const char* kTechs[] = { "FSR", "DLSS", "XeSS", "MetalFX" };   // Upscaler 1..4
	const std::string kUpscalerEnum = "engine:Rendering.Upscaler";
	auto modeEnum = [](const std::string& tech, const char* feature)
	{ return "engine:Rendering." + tech + "." + tech + feature + "Mode"; };
	auto activeUpscaler = [&](float x, float y)
	{
		return b.call("Rendering.activeUpscaler", false, {},
		              { { "upscaler", HcPin::Enum, false, kUpscalerEnum } }, x, y);
	};
	// The sum of `feature`'s mode over `techs`, as a Float (an Add chain).
	auto modeSum = [&](const char* feature, const std::vector<std::string>& techs, float x, float y)
	{
		int acc = -1;
		for (size_t i = 0; i < techs.size(); ++i)
		{
			const std::string row = "Rendering." + techs[i] + "." + feature + ".mode";
			const int m = b.call(row.c_str(), false, {},
			                     { { "mode", HcPin::Enum, false, modeEnum(techs[i], feature) } }, x, y + 70.0f * i);
			if (acc < 0) { acc = m; continue; }
			HorizonCode::Node add; add.type = HorizonCode::NodeType::Add;
			const int sum = b.add(std::move(add), x + 220.0f, y + 70.0f * i);
			b.data(acc, 0, sum, 0);
			b.data(m, 0, sum, 1);
			acc = sum;
		}
		return acc;
	};
	// Whether any of `techs` has `feature` available (an Or chain).
	auto anyAvailable = [&](const char* feature, const std::vector<std::string>& techs, float x, float y)
	{
		int acc = -1;
		for (size_t i = 0; i < techs.size(); ++i)
		{
			const std::string row = "Rendering." + techs[i] + "." + feature + ".isAvailable";
			const int a = b.call(row.c_str(), false, {}, { { "available", HcPin::Bool } }, x, y + 70.0f * i);
			if (acc < 0) { acc = a; continue; }
			HorizonCode::Node orN; orN.type = HorizonCode::NodeType::Or;
			const int o = b.add(std::move(orN), x + 220.0f, y + 70.0f * i);
			b.data(acc, 0, o, 0);
			b.data(a, 0, o, 1);
			acc = o;
		}
		return acc;
	};
	const std::vector<std::string> allTechs(std::begin(kTechs), std::end(kTechs));
	const std::vector<std::string> lowLatencyTechs = { "DLSS", "FSR", "XeSS" };

	// ── Refresh: every control shows what the settings say NOW ───────────────
	// Setting a property fires no event, so this cannot write the values back
	// and mark them as the player's choice.
	const int refresh = b.fnEntry("Refresh", 0.0f, 0.0f);
	{
		struct Row { const char* id; const char* result; HcPin type; int elem; const char* prop; };
		const Row rows[] = {
			{ "Settings.Controls.stickDeadzone",        "deadzone", HcPin::Float, ids.deadzone,    "Value"   },
			{ "Settings.Controls.stickLookSensitivity", "scale",    HcPin::Float, ids.sensitivity, "Value"   },
			{ "Settings.Controls.isStickLookInvertY",   "invert",   HcPin::Bool,  ids.invert,      "Checked" },
			{ "Settings.Display.isVSyncEnabled",        "enabled",  HcPin::Bool,  ids.vsync,       "Checked" },
		};
		int prev = refresh;
		float x = 260.0f;
		for (const Row& r : rows)
		{
			const int get = b.call(r.id, false, {}, { { r.result, r.type } }, x, 160.0f);
			const int set = b.setProp(r.elem, r.prop, r.type, x, 0.0f);
			b.data(get, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 240.0f;
		}
		// The fullscreen box: checked while the window mode is Fullscreen (the last
		// entry of Settings.Display.WindowMode: Windowed, Borderless, Fullscreen).
		{
			const int mode = b.call("Settings.Display.windowMode", false, {},
			                        { { "mode", HcPin::Enum, false, kWindowModeEnum } }, x, 160.0f);
			HorizonCode::Node gt; gt.type = HorizonCode::NodeType::Greater;
			const int full = b.add(std::move(gt), x, 260.0f);
			b.data(mode, 0, full, 0);
			b.def(full, 1, Value::ofFloat(1.0f));
			const int set = b.setProp(ids.fullscreen, "Checked", HcPin::Bool, x, 0.0f);
			b.data(full, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 240.0f;
		}
		const int vol = b.call("Settings.Audio.volume", false, { kBusParam },
		                       { { "volume", HcPin::Float } }, x, 160.0f);
		b.def(vol, 0, Value::ofString("Master"));
		const int setVol = b.setProp(ids.volume, "Value", HcPin::Float, x, 0.0f);
		b.data(vol, 0, setVol, 0);
		b.exec(prev, setVol);
		prev = setVol;
		x += 240.0f;

		// Graphics: each combo on the entry in force, what this machine cannot run
		// greyed out.
		{
			const int up = activeUpscaler(x, 160.0f);
			const int set = b.setProp(ids.upscaler, "Selected Index", HcPin::Int, x, 0.0f);
			b.data(up, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 240.0f;
		}
		for (const auto& [feature, techs, elem] :
		     { std::tuple<const char*, const std::vector<std::string>*, int>{ "Upscaling",  &allTechs,        ids.upscalerMode },
		       std::tuple<const char*, const std::vector<std::string>*, int>{ "LowLatency", &lowLatencyTechs, ids.lowLatency } })
		{
			const int sum = modeSum(feature, *techs, x, 220.0f);
			int value = sum;
			if (std::string(feature) == "Upscaling")   // the quality combo has no Off entry
			{
				HorizonCode::Node sub; sub.type = HorizonCode::NodeType::Subtract;
				value = b.add(std::move(sub), x + 440.0f, 160.0f);
				b.data(sum, 0, value, 0);
				b.def(value, 1, Value::ofFloat(1.0f));
			}
			const int set = b.setProp(elem, "Selected Index", HcPin::Int, x, 0.0f);
			b.data(value, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 700.0f;
		}
		{
			// Frame generation checked while the running technology generates any.
			const int sum = modeSum("FrameGen", allTechs, x, 240.0f);
			HorizonCode::Node gt; gt.type = HorizonCode::NodeType::Greater;
			const int on = b.add(std::move(gt), x + 440.0f, 160.0f);
			b.data(sum, 0, on, 0);
			b.def(on, 1, Value::ofFloat(0.0f));
			const int set = b.setProp(ids.frameGeneration, "Checked", HcPin::Bool, x, 0.0f);
			b.data(on, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 700.0f;
		}
		for (const auto& [feature, techs, elem] :
		     { std::tuple<const char*, const std::vector<std::string>*, int>{ "FrameGen",   &allTechs,        ids.frameGeneration },
		       std::tuple<const char*, const std::vector<std::string>*, int>{ "LowLatency", &lowLatencyTechs, ids.lowLatency } })
		{
			const int avail = anyAvailable(feature, *techs, x, 160.0f);
			const int set = b.setProp(elem, "Enabled", HcPin::Bool, x, 0.0f);
			b.data(avail, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 700.0f;
		}
	}
	b.endFn();

	// ── RefreshBindings: the two rebind buttons say what Jump is bound to ────
	const int refreshBind = b.fnEntry("RefreshBindings", 0.0f, 400.0f);
	{
		int prev = refreshBind;
		float x = 260.0f;
		for (const auto& [device, labelElem] : { std::pair<int, int>{ kKeyboardDevice, ids.bindKeyboardLabel },
		                                        std::pair<int, int>{ kGamepadDevice,  ids.bindGamepadLabel } })
		{
			const int name = b.call("Input.Actions.bindingName", false,
			                        { { "action", HcPin::String }, kDeviceParam, kPlayerParam },
			                        { { "name", HcPin::String } }, x, 560.0f);
			b.def(name, 0, Value::ofString("Jump"));
			enumInto(b, name, 1, device, kInputDeviceEnum);
			const int set = b.setProp(labelElem, "Text", HcPin::String, x, 400.0f);
			b.data(name, 0, set, 0);
			b.exec(prev, set);
			prev = set;
			x += 240.0f;
		}
	}
	b.endFn();

	float y = 800.0f;
	// Construct: fill the controls once. The controller calls Refresh again on
	// every open, because a script may have changed a setting meanwhile.
	{
		const int ev = b.event("Construct", 0, 0.0f, y);
		const int r1 = b.callFn("Refresh", 260.0f, y);
		const int r2 = b.callFn("RefreshBindings", 500.0f, y);
		b.exec(ev, r1); b.exec(r1, r2);
		y += 160.0f;
	}
	// Tick: the binding labels follow the capture — "Press a key…" while it
	// listens, the new binding once the key is let go.
	{
		const int ev = b.event("Tick", 0, 0.0f, y);
		const int busy = b.call("Input.Actions.isRebinding", false, { kPlayerParam },
		                        { { "rebinding", HcPin::Bool } }, 0.0f, y + 100.0f);
		HorizonCode::Node br; br.type = HorizonCode::NodeType::Branch;
		const int branch = b.add(std::move(br), 260.0f, y);
		const int r = b.callFn("RefreshBindings", 500.0f, y);
		b.exec(ev, branch);
		b.data(busy, 0, branch, 0);
		b.exec(branch, r, /*False*/ 1);
		y += 200.0f;
	}
	// A control changed → the matching row, with the event's value.
	auto wire = [&](int elem, const char* event, HcPin type, const char* row,
	                std::vector<HorizonCode::FuncParam> params, int argPin,
	                const char* bus = nullptr)
	{
		const int ev = b.event(event, elem, 0.0f, y, type);
		const int c  = b.call(row, true, std::move(params), {}, 300.0f, y);
		if (bus) b.def(c, 0, Value::ofString(bus));
		b.exec(ev, c);
		b.data(ev, 0, c, argPin);
		y += 160.0f;
	};
	wire(ids.deadzone,    "OnValueChanged", HcPin::Float, "Settings.Controls.setStickDeadzone", { fDeadzone }, 0);
	wire(ids.sensitivity, "OnValueChanged", HcPin::Float, "Settings.Controls.setStickLookSensitivity",
	     { { "scale", HcPin::Float } }, 0);
	wire(ids.invert,      "OnCheckChanged", HcPin::Bool,  "Settings.Controls.setStickLookInvertY",
	     { { "invert", HcPin::Bool } }, 0);
	wire(ids.vsync,       "OnCheckChanged", HcPin::Bool,  "Settings.Display.setVSync", { { "enabled", HcPin::Bool } }, 0);
	wire(ids.volume,      "OnValueChanged", HcPin::Float, "Settings.Audio.setVolume",
	     { kBusParam, { "volume", HcPin::Float } }, 1, "Master");
	// The fullscreen box: checked = Fullscreen (2), cleared = Windowed (0). The
	// Bool becomes a number in the Multiply, and a number names an enum entry.
	{
		const int ev = b.event("OnCheckChanged", ids.fullscreen, 0.0f, y, HcPin::Bool);
		HorizonCode::Node mul; mul.type = HorizonCode::NodeType::Multiply;
		const int mode = b.add(std::move(mul), 300.0f, y + 100.0f);
		b.data(ev, 0, mode, 0);
		b.def(mode, 1, Value::ofFloat(2.0f));
		const int c = b.call("Settings.Display.setWindowMode", true,
		                     { { "mode", HcPin::Enum, false, kWindowModeEnum } }, {}, 560.0f, y);
		b.data(mode, 0, c, 0);
		b.exec(ev, c);
		y += 200.0f;
	}

	// Graphics: the picked entry → the public API's setter, then Refresh. A setter
	// refuses what this machine cannot run, and Refresh puts the combo back on the
	// setting in force (a technology also changes what its features offer).
	{
		// The upscaler: the index IS the Rendering.Upscaler value.
		const int ev = b.event("OnSelectionChanged", ids.upscaler, 0.0f, y, HcPin::Int);
		const int c = b.call("Rendering.setActiveUpscaler", true,
		                     { { "upscaler", HcPin::Enum, false, kUpscalerEnum } }, {}, 300.0f, y);
		b.data(ev, 0, c, 0);
		const int r = b.callFn("Refresh", 560.0f, y);
		b.exec(ev, c); b.exec(c, r);
		y += 200.0f;
	}
	// A feature of the RUNNING technology: Switch on the active upscaler, and the
	// matching technology's setMode with `value` (the event's argument, plus
	// `offset`), then Refresh.
	auto perTechnology = [&](int elem, const char* event, HcPin arg, const char* feature, float offset)
	{
		const int ev = b.event(event, elem, 0.0f, y, arg);
		HorizonCode::Node sw; sw.type = HorizonCode::NodeType::SwitchOnEnum; sw.typeName = kUpscalerEnum;
		for (const char* e : { "Off", "FSR", "DLSS", "XeSS", "MetalFX" })
		{ HorizonCode::FuncParam p; p.name = e; p.type = HcPin::Exec; sw.params.push_back(p); }
		const int swId = b.add(std::move(sw), 260.0f, y);
		const int up = activeUpscaler(260.0f, y + 160.0f);
		b.data(up, 0, swId, 0);
		b.exec(ev, swId);
		// Through an Add even with no offset: a Bool (the frame-generation box)
		// becomes a number there, and a number can name an enum entry.
		HorizonCode::Node add; add.type = HorizonCode::NodeType::Add;
		const int value = b.add(std::move(add), 300.0f, y + 260.0f);
		b.data(ev, 0, value, 0);
		b.def(value, 1, Value::ofFloat(offset));
		float by = y;
		for (size_t k = 0; k < std::size(kTechs); ++k, by += 140.0f)
		{
			const std::string tech = kTechs[k];
			const std::string row = "Rendering." + tech + "." + feature + ".setMode";
			const int c = b.call(row.c_str(), true, { { "mode", HcPin::Enum, false, modeEnum(tech, feature) } },
			                     {}, 560.0f, by);
			b.data(value, 0, c, 0);
			const int r = b.callFn("Refresh", 820.0f, by);
			b.exec(swId, c, /*the entry after Off*/ static_cast<int>(k) + 1);
			b.exec(c, r);
		}
		y += 140.0f * std::size(kTechs) + 120.0f;
	};
	perTechnology(ids.upscalerMode,    "OnSelectionChanged", HcPin::Int,  "Upscaling", 1.0f);   // no Off entry
	perTechnology(ids.frameGeneration, "OnCheckChanged",     HcPin::Bool, "FrameGen",  0.0f);   // true = X2
	// Low latency is the GPU's, not the upscaler's: NVIDIA Reflex where it runs,
	// else Intel XeLL where it runs, else AMD Anti-Lag 2.
	{
		const int ev = b.event("OnSelectionChanged", ids.lowLatency, 0.0f, y, HcPin::Int);
		auto branchOn = [&](const char* isAvailable, float x, float by)
		{
			HorizonCode::Node br; br.type = HorizonCode::NodeType::Branch;
			const int branch = b.add(std::move(br), x, by);
			const int avail = b.call(isAvailable, false, {}, { { "available", HcPin::Bool } }, x, by + 140.0f);
			b.data(avail, 0, branch, 0);
			return branch;
		};
		const int reflex = branchOn("Rendering.DLSS.LowLatency.isAvailable", 260.0f, y);
		const int xell   = branchOn("Rendering.XeSS.LowLatency.isAvailable", 520.0f, y + 280.0f);
		b.exec(ev, reflex);
		b.exec(reflex, xell, /*False*/ 1);
		float by = y;
		// DLSS on Reflex's True; XeSS on XeLL's True, FSR on its False.
		const std::tuple<const char*, int, int> calls[] = { { "DLSS", reflex, 0 }, { "XeSS", xell, 0 }, { "FSR", xell, 1 } };
		for (const auto& [tech, branch, pin] : calls)
		{
			const std::string row = std::string("Rendering.") + tech + ".LowLatency.setMode";
			const int c = b.call(row.c_str(), true, { { "mode", HcPin::Enum, false, modeEnum(tech, "LowLatency") } },
			                     {}, 780.0f, by);
			b.data(ev, 0, c, 0);
			const int r = b.callFn("Refresh", 1040.0f, by);
			b.exec(branch, c, pin);
			b.exec(c, r);
			by += 140.0f;
		}
		y += 560.0f;
	}

	// A rebind button: start listening on its device, and say so on the button.
	auto rebind = [&](int button, int labelElem, int device, const char* prompt)
	{
		const int ev = b.event("OnClicked", button, 0.0f, y);
		const int c  = b.call("Input.Actions.beginRebind", true,
		                      { { "action", HcPin::String }, kDeviceParam, kPlayerParam },
		                      { { "ok", HcPin::Bool } }, 300.0f, y);
		b.def(c, 0, Value::ofString("Jump"));
		enumInto(b, c, 1, device, kInputDeviceEnum);
		const int set = b.setProp(labelElem, "Text", HcPin::String, 600.0f, y);
		b.def(set, 0, Value::ofString(prompt));
		b.exec(ev, c); b.exec(c, set);
		y += 160.0f;
	};
	rebind(ids.bindKeyboard, ids.bindKeyboardLabel, kKeyboardDevice, "Press a key...");
	rebind(ids.bindGamepad,  ids.bindGamepadLabel,  kGamepadDevice,  "Press a button...");

	// Reset: the project's settings and bindings again (applied, not yet saved).
	{
		const int ev = b.event("OnClicked", ids.reset, 0.0f, y);
		const int c1 = b.call("Settings.reset", true, {}, {}, 300.0f, y);
		const int c2 = b.call("Input.Actions.resetBindings", true, { kPlayerParam }, {}, 560.0f, y);
		const int r1 = b.callFn("Refresh", 820.0f, y);
		const int r2 = b.callFn("RefreshBindings", 1060.0f, y);
		b.exec(ev, c1); b.exec(c1, c2); b.exec(c2, r1); b.exec(r1, r2);
		y += 160.0f;
	}
	// Back: keep it (settings AND bindings), give the game its input and the
	// mouse back, and get out of the way. Hidden, not destroyed — the
	// controller shows the same instance again next time.
	{
		const int ev = b.event("OnClicked", ids.back, 0.0f, y);
		const int s1 = b.call("Settings.save", true, {}, { { "ok", HcPin::Bool } }, 300.0f, y);
		const int s2 = b.call("Input.Actions.saveBindings", true, { kPlayerParam }, { { "ok", HcPin::Bool } }, 560.0f, y);
		const int m  = b.call("Input.Routing.setMode", true, { kModeParam }, {}, 820.0f, y);
		enumInto(b, m, 0, kGameOnly, kInputModeEnum);
		const int cur = b.call("UI.Cursor.setVisible", true, { { "visible", HcPin::Bool } }, {}, 1080.0f, y);
		b.def(cur, 0, Value::ofBool(false));
		HorizonCode::Node self; self.type = HorizonCode::NodeType::GetSelf;
		const int selfId = b.add(std::move(self), 1080.0f, y + 120.0f);
		HorizonCode::Node hide; hide.type = HorizonCode::NodeType::HideWidget;
		const int hideId = b.add(std::move(hide), 1340.0f, y);
		b.exec(ev, s1); b.exec(s1, s2); b.exec(s2, m); b.exec(m, cur); b.exec(cur, hideId);
		b.data(selfId, 0, hideId, 0);
	}

	ok = b.ok;
	return HorizonCode::toJson(b.g);
}

// The template's controller graph, plus the menu: made hidden after possessing
// (Begin Play), shown by the Menu action with the game's input off and the
// mouse free. Built on top of kControllerGraph so the part the other tests
// already guard stays byte-for-byte the graph it was.
std::string controllerGraphWithMenu(bool& ok)
{
	using HorizonCode::Value;
	GraphBuilder b;
	ok = HorizonCode::fromJson(kControllerGraph, b.g);
	if (!ok) return kControllerGraph;

	constexpr int kPossess = 4;   // the Engine Call Gameplay.Player.possess in the literal

	HorizonCode::Variable var;
	var.name = "SettingsMenu"; var.type = HcPin::Ref;
	b.g.variables.push_back(var);

	HorizonCode::Node create;
	create.type = HorizonCode::NodeType::CreateWidget; create.s = kSettingsMenuRel;
	const int createId = b.add(std::move(create), 740.0f, 0.0f);
	HorizonCode::Node store;
	store.type = HorizonCode::NodeType::SetVariable; store.s = "SettingsMenu"; store.propType = HcPin::Ref;
	const int storeId = b.add(std::move(store), 1000.0f, 0.0f);
	b.exec(kPossess, createId);
	b.exec(createId, storeId);
	b.data(createId, 0, storeId, 0);

	HorizonCode::Node menu;
	menu.type = HorizonCode::NodeType::InputAction; menu.s = "Menu";
	const int menuId = b.add(std::move(menu), -280.0f, 360.0f);
	HorizonCode::Node get;
	get.type = HorizonCode::NodeType::GetVariable; get.s = "SettingsMenu"; get.propType = HcPin::Ref;
	const int getId = b.add(std::move(get), -20.0f, 480.0f);
	HorizonCode::Node show;
	show.type = HorizonCode::NodeType::ShowWidget;
	const int showId = b.add(std::move(show), 20.0f, 360.0f);
	const int refresh = b.call("UI.Widget.callFunction", true,
	                           { { "widget", HcPin::Ref }, { "name", HcPin::String } },
	                           { { "ok", HcPin::Bool } }, 260.0f, 360.0f);
	b.def(refresh, 1, Value::ofString("Refresh"));
	const int ui  = b.call("Input.Routing.setMode", true, { kModeParam }, {}, 520.0f, 360.0f);
	enumInto(b, ui, 0, kUIOnly, kInputModeEnum);
	const int cur = b.call("UI.Cursor.setVisible", true, { { "visible", HcPin::Bool } }, {}, 780.0f, 360.0f);
	b.def(cur, 0, Value::ofBool(true));
	b.exec(menuId, showId, /*Pressed*/ 0);
	b.data(getId, 0, showId, 0);
	b.exec(showId, refresh);
	b.data(getId, 0, refresh, 0);
	b.exec(refresh, ui);
	b.exec(ui, cur);

	ok = b.ok;
	return HorizonCode::toJson(b.g);
}
} // namespace

bool writeNativeClass(const std::string& projectRoot, const std::string& className,
                      const std::string& baseClass, std::string* outCreatedHeaderPath,
                      const std::string& target)
{
	const fs::path source  = fs::path(projectRoot) / "Source";
	const fs::path content = fs::path(projectRoot) / "Content";
	const std::string base = HE::tools::cppIdentifier(className);
	std::string name = base;
	int counter = 1;
	while (fs::exists(source / (name + ".h")) || fs::exists(source / (name + ".cpp")) ||
	       fs::exists(content / (name + ".hasset")))
		name = base + std::to_string(counter++);
	const fs::path header = source / (name + ".h");
	const fs::path body   = source / (name + ".cpp");
	std::error_code ec;
	fs::create_directories(source, ec);
	if (!writeTextFile(header, CppScaffold::nativeClassHeader(name, baseClass))) return false;
	if (!writeTextFile(body,   CppScaffold::nativeClassSource(name, baseClass))) return false;
	// The class asset: what a Script component, the player setup and the build's
	// registration name the class by. An empty graph — the class is the C++ one.
	std::vector<std::pair<uint32_t, std::string>> chunks = {
		{ HAsset::CHUNK_HCGR, HorizonCode::toJson(HorizonCode::Graph{}) },
		{ HAsset::CHUNK_HCNC, name + "\n" + name + ".h" + (target.empty() ? std::string() : "\n" + target) },
	};
	if (!baseClass.empty() && baseClass != "Object")
		chunks.push_back({ HAsset::CHUNK_HCBC, baseClass });
	if (!writeChunkedAsset(content / (name + ".hasset"), name + ".hasset", name,
	                       HE::AssetType::HorizonCodeClass, chunks))
		return false;
	if (outCreatedHeaderPath) *outCreatedHeaderPath = header.string();
	return true;
}

bool writeNativeLevelScript(const std::string& projectRoot, const std::string& sceneRelativePath)
{
	const std::string stem = fs::path(sceneRelativePath).stem().string();
	const std::string name = HE::tools::cppIdentifier(stem) + "LevelScript";
	// Idempotent: a level that has its script keeps it.
	if (fs::exists(fs::path(projectRoot) / "Source" / (name + ".h"))) return true;
	return writeNativeClass(projectRoot, name, "LevelScript", nullptr,
	                        fs::path(sceneRelativePath).generic_string());
}


bool scaffoldThirdPersonProject(const std::string& projectRoot)
{
	const fs::path content = fs::path(projectRoot) / "Content";
	bool ok = true;

	// The two classes. No component chunk on purpose: a class without one
	// inherits its engine base's list at spawn time, so this character gets its
	// character controller, collider, movement component and camera child from
	// whatever those are TODAY rather than from what they were when this
	// template was written.
	// The controller also opens the settings menu (Menu action → show it), so
	// its graph is the literal plus those nodes. A wiring failure there is a bug
	// in this file, and it fails the scaffold rather than shipping a controller
	// whose menu silently never opens.
	bool menuWired = false;
	const std::string controllerGraph = controllerGraphWithMenu(menuWired);
	if (!menuWired)
		HE_LOG_WARN(Config, "%s", "Third-person template: could not wire the settings menu "
		                          "into the controller graph");
	ok &= menuWired;
	ok &= writeChunkedAsset(content / "Gameplay" / "Player.hasset",
	                        "Gameplay/Player.hasset", "Player",
	                        HE::AssetType::HorizonCodeClass,
	                        { { HAsset::CHUNK_HCGR, controllerGraph },
	                          { HAsset::CHUNK_HCBC, "Player" } });
	ok &= writeChunkedAsset(content / "Gameplay" / "PlayerCharacter.hasset",
	                        "Gameplay/PlayerCharacter.hasset", "PlayerCharacter",
	                        HE::AssetType::HorizonCodeClass,
	                        { { HAsset::CHUNK_HCGR, kCharacterGraph },
	                          { HAsset::CHUNK_HCBC, "PlayerCharacter" } });

	// The actions. Their FILE STEM is the logical name a graph binds to, so
	// renaming one of these files quietly stops the action firing.
	ok &= writeChunkedAsset(content / "Input" / "Move.hasset", "Input/Move.hasset", "Move",
	                        HE::AssetType::InputAction,
	                        { { HAsset::CHUNK_IACT, R"({"valueType":"Axis2D","runWhilePaused":false})" } });
	ok &= writeChunkedAsset(content / "Input" / "Look.hasset", "Input/Look.hasset", "Look",
	                        HE::AssetType::InputAction,
	                        { { HAsset::CHUNK_IACT, R"({"valueType":"Axis2D","runWhilePaused":false})" } });
	ok &= writeChunkedAsset(content / "Input" / "Jump.hasset", "Input/Jump.hasset", "Jump",
	                        HE::AssetType::InputAction,
	                        { { HAsset::CHUNK_IACT, R"({"valueType":"Button","runWhilePaused":false})" } });
	// Opens the settings menu. Not Escape: the applications consume Escape
	// before Input sees it (mouse release, closing menus), so an action bound
	// to it would never fire.
	ok &= writeChunkedAsset(content / "Input" / "Menu.hasset", "Input/Menu.hasset", "Menu",
	                        HE::AssetType::InputAction,
	                        { { HAsset::CHUNK_IACT, R"({"valueType":"Button","runWhilePaused":false})" } });

	// The settings menu itself: a widget that only calls the settings rows.
	{
		SettingsMenuIds ids;
		const std::string tree = settingsMenuTreeJson(ids);
		bool graphWired = false;
		const std::string graph = settingsMenuGraphJson(ids, graphWired);
		if (!graphWired)
			HE_LOG_WARN(Config, "%s", "Third-person template: could not wire the settings "
			                          "menu's graph");
		ok &= graphWired;
		ok &= writeChunkedAsset(content / kSettingsMenuRel, kSettingsMenuRel, "SettingsMenu",
		                        HE::AssetType::Widget,
		                        { { HAsset::CHUNK_UIWT, tree }, { HAsset::CHUNK_UIWG, graph } });
	}

	// …and what they are bound to. Keyboard and gamepad both, because "it does
	// not work with a controller" is otherwise the second thing anyone reports.
	// A mapping entry names its action by content-relative PATH, unlike the
	// graph node above, which names it by stem — the one inconsistency in this
	// file that cannot be papered over here.
	//
	// Look is bound but unused by the shipped graphs: the camera rig already
	// turns with the mouse on its own, and an axis wired to nothing is a smaller
	// surprise than an action that exists in the mapping list and nowhere else.
	// The Move axis IS a direction on the ground plane in the engine's own axes:
	// its X is world X and its Y is world Z, which the character graph wires
	// straight through. So FORWARD IS NEGATIVE — -Z is forward everywhere else in
	// this engine (the camera rig's own forward vector, orientToMovement's atan2),
	// and an axis that disagreed would make W walk backwards. It did, until this
	// comment existed.
	//
	// That also makes the gamepad binding the plain one: SDL's left stick already
	// reports negative when pushed up, which is forward, so it needs no flip.
	//
	// Source names are the loader's (InputAssets.cpp axisSourceFromName), and
	// it is not forgiving: an unknown one falls back to Key, and a Key row with
	// no keys is dropped silently. "GamepadAxis"/"MouseDeltaX" shipped here for
	// three weeks and bound nothing; test_third_person_template now loads this
	// through the real loader.
	constexpr const char* kMappings = R"JSON({"entries":[
 {"action":"Input/Move.hasset",
  "axesX":[{"source":"Key","positive":"D","negative":"A","scale":1.0},
           {"source":"GamepadLeftX","scale":1.0}],
  "axesY":[{"source":"Key","positive":"W","negative":"S","scale":-1.0},
           {"source":"GamepadLeftY","scale":1.0}]},
 {"action":"Input/Look.hasset",
  "axesX":[{"source":"MouseX","scale":1.0},
           {"source":"GamepadRightX","scale":1.0}],
  "axesY":[{"source":"MouseY","scale":1.0},
           {"source":"GamepadRightY","scale":1.0}]},
 {"action":"Input/Jump.hasset","keys":["Space"],"gamepadButtons":["a"]},
 {"action":"Input/Menu.hasset","keys":["O"],"gamepadButtons":["start"]}
]})JSON";
	ok &= writeChunkedAsset(content / "Input" / "DefaultMappings.hasset",
	                        "Input/DefaultMappings.hasset", "DefaultMappings",
	                        HE::AssetType::InputMappingContext,
	                        { { HAsset::CHUNK_IMAP, kMappings } });
	return ok;
}

bool scaffoldCppProject(const std::string& projectRoot,
                        const std::string& projectName,
                        const std::string& startupSceneName)
{
	// A C++ project is native classes (Thema 360): the game instance and the
	// startup level's script, each a class deriving from the engine's and a class
	// asset naming it. The engine generates their registration before each build,
	// so nothing in Source/ is boilerplate.
	const fs::path source = fs::path(projectRoot) / "Source";
	std::error_code ec;
	fs::create_directories(source, ec);
	const std::string id = HE::tools::cppIdentifier(projectName);

	bool ok = true;
	ok &= writeTextFileIfAbsent(source / "CMakeLists.txt", CppScaffold::cmakeLists(id));
	ok &= writeTextFileIfAbsent(source / "README.md",      CppScaffold::readme(projectName));
	if (!fs::exists(source / (id + "GameInstance.h")))
		ok &= writeNativeClass(projectRoot, id + "GameInstance", "GameInstance");
	ok &= writeNativeLevelScript(projectRoot, startupSceneName + ".hescene");
	return ok;
}

// ─── Startup scene ────────────────────────────────────────────────────────────
// The Content/StartupScene.hescene every new project gets. Root entity "World"
// (no parent); Game/Simulation/Tutorial additionally get the dedicated
// "Sky" (EnvironmentComponent) and "Weather" (WeatherComponent) entities, and
// Tutorial gets a furnished sandbox on top of that — the guided tour's first
// chapters are about selecting, moving and re-materialling something, which needs
// there to *be* something.
//
// An empty component object lets the scene loader fill every field from the
// struct defaults, so this stays decoupled from the components' exact field lists;
// the tutorial entities only spell out the fields whose defaults are wrong for
// them. Empty/Tool projects start with a bare world (add a Sky via the editor's
// Environment window).
static json startupSceneJson(ProjectPreset preset)
{
	const bool seedEnvironment = (preset == ProjectPreset::Game ||
	                              preset == ProjectPreset::Simulation ||
	                              preset == ProjectPreset::Tutorial ||
	                              preset == ProjectPreset::ThirdPerson);
	const bool furnish  = (preset == ProjectPreset::Tutorial);
	// The third-person starter's scene: somewhere to stand and something to see
	// it by. Deliberately NOT the tutorial's furniture — the tour's cube and its
	// point light are props for the tour's steps, and a template you build a game
	// on should start with the floor and nothing to delete.
	const bool playable = (preset == ProjectPreset::ThirdPerson);

	auto vec3 = [](float x, float y, float z) { return json::array({ x, y, z }); };
	// Matches SceneSerializer's uuidToJson: [hi, lo].
	auto uuid = [](const HE::UUID& id) { return json::array({ id.hi, id.lo }); };
	auto transform = [&](json position, json scale)
	{
		return json{ { "position", std::move(position) },
		             { "rotation", vec3(0.0f, 0.0f, 0.0f) },
		             { "scale",    std::move(scale) } };
	};

	json entities = json::array();
	json rootChildren = json::array();

	// Entities are addressed by stable UUID, matching what SceneSerializer writes —
	// see EntityIdComponent.h for why a handle would make the file merge-hostile.
	// Minting them here (rather than emitting the old uint32 handles and letting
	// the loader's legacy path pick them up) means a new project's scene is in the
	// current format from the first commit instead of the first save.
	const HE::UUID rootId = HE::UUID::generate();

	json rootEntity;
	rootEntity["uuid"]   = uuid(rootId);
	rootEntity["name"]   = "World";
	rootEntity["parent"] = nullptr;   // null parent is how the loader finds the root
	// Filled in below once the children are known — pushed last so the array is
	// complete, but kept at index 0 of `entities` for readability of the file.
	entities.push_back(rootEntity);

	auto addChild = [&](const char* name, json components)
	{
		const HE::UUID id = HE::UUID::generate();
		rootChildren.push_back(uuid(id));
		json e;
		e["uuid"]       = uuid(id);
		e["name"]       = name;
		e["parent"]     = uuid(rootId);
		e["children"]   = json::array();
		e["components"] = std::move(components);
		entities.push_back(std::move(e));
	};

	if (seedEnvironment)
	{
		// The tutorial's Sky is the one seeded environment that is not left at the
		// struct defaults. Those are a dome sky with the day-night cycle OFF, which
		// means timeOfDay does nothing at all (the renderer then takes the sun from
		// the scene's own directional light — see EnvironmentSettings.h) and the
		// frame is flat and shadowless. Turning the cycle on is what makes the
		// tour's "drag the time-of-day slider" step actually move the sun.
		// Keys are EnvironmentComponent member names (HE_ENV_FIELDS_* /
		// SceneSerializer); anything left out falls back to the struct default.
		// fogMode 1 = the volumetric fog (Thema 225): a new project starts on it, while the
		// struct default (what a scene saved before the field loads as) stays 0. It draws
		// nothing until the fog density or the bank is raised.
		addChild("Sky", json{ { "environment", (furnish || playable)
			? json{ { "dayNightCycle", true  },   // without this timeOfDay is inert
			        { "timeOfDay",     0.32f },   // mid-morning: raking light, long shadows
			        { "cloudMode",     1     },   // volumetric clouds rather than the dome
			        { "cloudCoverage", 0.4f  },
			        { "fogMode",       1     } }
			: json{ { "fogMode", 1 } } } });
		addChild("Weather", json{ { "weather", json::object() } });
	}

	if (playable)
	{
		// Ground you can actually stand on, which is the difference between this
		// and the tutorial's floor. A flattened cube rather than a quad — the
		// built-in quad is a 1x1 billboard facing +Z, and there is no ground
		// primitive.
		//
		// A Static rigid body and DELIBERATELY NO ColliderComponent. That is not
		// an omission, it is the only shape that matches: a Box collider uses its
		// AUTHORED half extents and ignores the entity's scale entirely (see the
		// KNOWN LIMITATION note in PhysicsWorld::buildColliderShape — Mesh and
		// Hull scale, the three primitives do not). An authored box
		// under a 60x0.5x60 floor was therefore a 1 m cube in the middle of it,
		// and the player walked off it and fell through the world. Left without
		// one, the fallback builds the box from the composed world scale, and
		// since the built-in cube spans exactly ±0.5 that box IS the visible
		// geometry, to the millimetre.
		addChild("Ground", json{
			{ "transform", transform(vec3(0.0f, -0.25f, 0.0f), vec3(60.0f, 0.5f, 60.0f)) },
			{ "mesh",      json{ { "asset", uuid(HE::kDefaultCubeMeshId) } } },
			{ "material",  json{ { "asset", uuid(HE::kDefaultTerrainMaterialId) } } },
			{ "rigidbody", json{ { "type", static_cast<uint8_t>(HE::RigidBodyType::Static) } } },
		});
		// Two boxes to walk around and jump onto — the smallest thing that makes
		// movement legible. Without something at a fixed place, a player on an
		// empty plane cannot tell whether they are moving at all. Same reason as
		// the ground for having no explicit collider.
		addChild("Block", json{
			{ "transform", transform(vec3(4.0f, 0.5f, -3.0f), vec3(2.0f, 1.0f, 2.0f)) },
			{ "mesh",      json{ { "asset", uuid(HE::kDefaultCubeMeshId) } } },
			{ "material",  json{ { "asset", uuid(HE::kDefaultMaterialId) } } },
			{ "rigidbody", json{ { "type", static_cast<uint8_t>(HE::RigidBodyType::Static) } } },
		});
		addChild("Step", json{
			{ "transform", transform(vec3(-3.5f, 0.25f, -4.5f), vec3(3.0f, 0.5f, 3.0f)) },
			{ "mesh",      json{ { "asset", uuid(HE::kDefaultCubeMeshId) } } },
			{ "material",  json{ { "asset", uuid(HE::kDefaultMaterialId) } } },
			{ "rigidbody", json{ { "type", static_cast<uint8_t>(HE::RigidBodyType::Static) } } },
		});
		// No camera entity here, and that is deliberate: the character class
		// brings its own camera as a child, aimed by a rig that follows whoever
		// is possessed. A second main camera in the scene would win or lose the
		// coin toss depending on iteration order.
	}

	if (furnish)
	{
		// A wide, flattened cube rather than the Plane primitive: it has thickness,
		// so a box collider added during the physics chapter behaves sensibly and
		// the tutorial's falling cube lands on something instead of through it.
		// The neutral-grey terrain material, not the white default one — on the
		// default material the cube would be white geometry on a white floor.
		addChild("Ground", json{
			{ "transform", transform(vec3(0.0f, -0.25f, 0.0f), vec3(24.0f, 0.5f, 24.0f)) },
			{ "mesh",      json{ { "asset", uuid(HE::kDefaultCubeMeshId) } } },
			{ "material",  json{ { "asset", uuid(HE::kDefaultTerrainMaterialId) } } },
		});
		addChild("Cube", json{
			{ "transform", transform(vec3(0.0f, 1.0f, 0.0f), vec3(1.0f, 1.0f, 1.0f)) },
			{ "mesh",      json{ { "asset", uuid(HE::kDefaultCubeMeshId) } } },
			{ "material",  json{ { "asset", uuid(HE::kDefaultMaterialId) } } },
		});
		addChild("Point Light", json{
			{ "transform", transform(vec3(2.5f, 3.0f, 2.5f), vec3(1.0f, 1.0f, 1.0f)) },
			{ "light",     json{ { "type",      static_cast<uint8_t>(HE::LightType::Point) },
			                     { "color",     vec3(1.0f, 0.85f, 0.7f) },
			                     { "intensity", 4.0f },
			                     { "range",     12.0f } } },
		});
	}

	entities[0]["children"] = std::move(rootChildren);

	json scene;
	scene["version"]  = "1.1";
	scene["entities"] = std::move(entities);
	return scene;
}

bool ProjectManager::createNewProject(const std::string& projectDir,
									  const std::string& projectName,
									  ProjectPreset preset,
									  ProjectScriptLanguage scriptLanguage,
									  bool appProject,
									  bool advancedShaderEffects)
{
	fs::path root(projectDir);
	if (!fs::exists(root))
	{
		if (!fs::create_directories(root))
			return false;
	}

	// The third-person starter IS two HorizonCode classes, and PlayerHost only
	// ever scans HorizonCode class assets for a controller. Handing this template
	// to a Lua or Python project would produce a project that says "playable" and
	// has no player — the exact silent hole this template exists to close. So the
	// language follows the template rather than the picker, and says so.
	if (preset == ProjectPreset::ThirdPerson &&
	    scriptLanguage != ProjectScriptLanguage::HorizonCode)
	{
		HE_LOG_INFO(Config, "%s",
			"Third Person template: scripting language set to HorizonCode - the "
			"controller and character it ships are visual-script classes, and a "
			"player cannot be discovered in another language yet");
		scriptLanguage = ProjectScriptLanguage::HorizonCode;
	}

	// ── Common sub-folders ────────────────────────────────────────────────────
	fs::create_directories(root / "Content");
	fs::create_directories(root / "Config");
	fs::create_directories(root / "Shaders");

	// ── Preset-specific sub-folders ───────────────────────────────────────────
	switch (preset)
	{
	// The tutorial sandbox is a Game project with a furnished scene — the tour
	// walks through scripts, audio, models, materials, prefabs and UI, so every
	// folder it mentions has to already be there to put things in.
	// Named explicitly rather than left to `default:` below — that default
	// suppresses -Wswitch, so a new preset would compile clean and quietly get
	// the Empty folder layout.
	case ProjectPreset::ThirdPerson:
		// Where the template's own assets go. Gameplay and Input are the two
		// folders a player is actually made of, and having them already there is
		// half of what makes the layout readable.
		fs::create_directories(root / "Content" / "Gameplay");
		fs::create_directories(root / "Content" / "Input");
		[[fallthrough]];
	case ProjectPreset::Tutorial:
	case ProjectPreset::Game:
		fs::create_directories(root / "Content" / "Scripts");
		fs::create_directories(root / "Content" / "Audio");
		fs::create_directories(root / "Content" / "Scenes");
		fs::create_directories(root / "Content" / "Models");
		fs::create_directories(root / "Content" / "Textures");
		fs::create_directories(root / "Content" / "Materials");
		fs::create_directories(root / "Content" / "Prefabs");
		fs::create_directories(root / "Content" / "UI");
		break;
	case ProjectPreset::Simulation:
		fs::create_directories(root / "Content" / "Data");
		fs::create_directories(root / "Content" / "Materials");
		break;
	case ProjectPreset::Tool:
		fs::create_directories(root / "Content" / "Source");
		fs::create_directories(root / "Content" / "UI");
		break;
	// An application is UI and the things UI draws with. No Models, no Scenes,
	// no Materials — the last of those only when Advanced Shader Effects are on,
	// and even then a folder can be made when the first one is.
	case ProjectPreset::Application:
	case ProjectPreset::AppSidebar:
	case ProjectPreset::AppWizard:
	case ProjectPreset::AppDashboard:
	case ProjectPreset::AppForm:
	case ProjectPreset::AppTool:
		fs::create_directories(root / "Content" / "UI");
		fs::create_directories(root / "Content" / "Textures");
		fs::create_directories(root / "Content" / "Fonts");
		break;
	case ProjectPreset::Empty:
	default:
		break;
	}

	// Text-scripting languages get a Scripts folder regardless of preset — the
	// natural home for the project's first .hasset script assets.
	if (scriptLanguage == ProjectScriptLanguage::Lua ||
	    scriptLanguage == ProjectScriptLanguage::Python)
		fs::create_directories(root / "Content" / "Scripts");

	// ── Write .heproj manifest ─────────────────────────────────────────────────
	// Choosing the Application preset IS the decision that this is an app, so the
	// caller's flag and the preset are merged here rather than left able to
	// disagree.
	const bool isApp = appProject || isAppPreset(preset);

	// Default startup scene: Content/StartupScene.hescene — except for an
	// application, which has no world to load one into. Its startupScene stays
	// empty, and the runtime's app mode never looks for one.
	fs::path scenePath;
	if (!isApp)
	{
		scenePath = root / "Content" / "StartupScene.hescene";
		std::ofstream sceneOut(scenePath);
		if (sceneOut.is_open())
			sceneOut << startupSceneJson(preset).dump(4);
	}

	json j;
	j["name"]           = projectName;
	j["id"]             = newProjectId();
	j["version"]        = "1.0";
	j["preset"]         = static_cast<int>(preset);
	j["startupScene"]   = isApp ? std::string() : std::string("Content/StartupScene.hescene");
	j["scriptLanguage"] = HE::tools::toString(scriptLanguage);
	j["appProject"]            = isApp;
	j["advancedShaderEffects"] = advancedShaderEffects;
	// A new project reaches nothing outside itself. Written out rather than left
	// absent so the file states its own answer from the first day: a permission
	// that only exists once somebody turns it on is one nobody discovers.
	j["allowFiles"]     = false;
	j["allowProcesses"] = false;
	j["allowNetwork"]   = false;
	// The base set, for the same reason: the file says what it gets from day one.
	j["fontScripts"]    = 0;
	// …and regular body text for an APPLICATION: ordinary body text is regular,
	// and <b> then has something to be bolder than. A game keeps the bold the
	// engine has always drawn, because that is what its author is comparing
	// against — a new game project whose text looked different from every
	// existing one would be a change nobody asked for (merge analysis 6.1 #7).
	j["fontWeightBold"] = isApp ? false : true;
	// An application with an icon from the first day. A game gets one too — it
	// is the same "this is what you are in the Dock" problem.
	j["appIconName"]    = isApp ? "widgets" : "sports_esports";
	j["appIconColor"]   = "#1e70c8";
	j["appVersion"]     = "1.0";

	// Seed the default packaging profiles so Build > Export works out of the box.
	const auto profiles = defaultExportProfiles();
	json jp = json::array();
	for (const auto& p : profiles) jp.push_back(profileToJson(p));
	j["exportProfiles"]      = std::move(jp);
	j["activeExportProfile"] = profiles.front().name;

	fs::path heprojPath = root / (projectName + ".heproj");
	std::ofstream out(heprojPath);
	if (!out.is_open())
		return false;
	out << j.dump(4);
	out.close();

	// A C++ project authors gameplay as a native GameLogic library, not engine
	// assets: lay down a compilable Source/ tree (runtime + GameInstance + a level
	// script for the startup scene + CMakeLists). Non-fatal on failure — the
	// project is still usable; the user can regenerate the scaffold.
	if (scriptLanguage == ProjectScriptLanguage::Cpp)
		scaffoldCppProject(root.string(), projectName, scenePath.stem().string());

	// Same deal for the tutorial sandbox's TUTORIAL.md: nice to have, never a
	// reason to fail a project that is otherwise complete on disk.
	if (preset == ProjectPreset::Tutorial)
		scaffoldTutorialProject(root.string(), projectName);

	// The third-person starter's six assets. NOT non-fatal like the two above: a
	// project created from this template and missing its controller opens on a
	// scene with no player in it, which is indistinguishable from the template
	// never having worked. Better to fail the creation and say so.
	if (preset == ProjectPreset::ThirdPerson && !scaffoldThirdPersonProject(root.string()))
	{
		HE_LOG_ERROR(Config, "%s",
			"Third Person template: could not write its gameplay and input assets - "
			"the project would open without a player");
		return false;
	}

	// An application's starter content, on the SOFT terms the two above the
	// third-person block use, and deliberately not on its hard one: a project
	// that opens with an empty preview is worse than one that opens with a label
	// on a panel, but neither is a reason to refuse a project whose folders and
	// manifest are already on disk. The difference is that a missing controller
	// leaves a scene that looks finished and is not, while a missing root widget
	// leaves a blank window nobody could mistake for working.
	if (isApp)
	{
		if (!writeRootWidgetAsset(root, projectName, preset))
			HE_LOG_WARN(Config, "%s", "Application template: could not write the root widget "
			                          "asset — the preview will start empty");
		if (!writeAppGameInstance(root))
			HE_LOG_WARN(Config, "%s", "Application template: could not write GameInstance.hcode "
			                          "— nothing will create the root widget");
	}

	m_currentProject.name                = projectName;
	m_currentProject.path                = heprojPath.string();
	m_currentProject.startupScene        = scenePath.string();   // empty for an application
	m_currentProject.exportProfiles      = profiles;
	m_currentProject.activeExportProfile = profiles.front().name;
	m_currentProject.scriptLanguage      = scriptLanguage;
	m_currentProject.appProject            = isApp;
	m_currentProject.advancedShaderEffects = advancedShaderEffects;
	// The two the manifest above chose by kind. Mirrored here as well, or the
	// project the editor is holding disagrees with the file it just wrote until
	// somebody closes and reopens it — and the editor applies the text weight
	// from THIS copy, so a new application would draw bold for its first session.
	m_currentProject.fontWeightBold        = !isApp;
	m_currentProject.appIconName           = isApp ? "widgets" : "sports_esports";
	m_currentProject.appIconFile.clear();   // a new project draws no picture of another's
	// A new project has no settings file, so it starts on the defaults — said
	// explicitly, because the fields above are set one by one and a manager
	// that made a project after editing another one's settings would otherwise
	// carry them across.
	m_currentProject.settings              = HE::ProjectSettings{};
	HE_LOG_INFO(Config, "Created project '%s' at '%s': language %s, preset %d, "
	                    "%zu export profile(s), startup scene '%s', kind %s, "
	                    "advanced shader effects %s",
	            m_currentProject.name.c_str(), m_currentProject.path.c_str(),
	            HE::tools::toString(m_currentProject.scriptLanguage),
	            static_cast<int>(preset), m_currentProject.exportProfiles.size(),
	            m_currentProject.startupScene.c_str(),
	            isApp ? "application" : "game",
	            advancedShaderEffects ? "on" : "off");

	if (m_onProjectLoaded)
		m_onProjectLoaded(m_currentProject.startupScene);
	return true;
}

bool ProjectManager::loadProject(const std::string& projectPath)
{
	// Opening a project is the first thing a user does; "nothing happened" with no
	// reason is the worst possible answer, so each rejection says which it was.
	if (!fs::exists(projectPath))
	{
		HE_LOG_ERROR(Config, "Cannot open project: '%s' does not exist", projectPath.c_str());
		return false;
	}

	std::ifstream in(projectPath);
	if (!in.is_open())
	{
		HE_LOG_ERROR(Config, "Cannot open project '%s' for reading (permissions?)",
		             projectPath.c_str());
		return false;
	}

	json j = json::parse(in, nullptr, false);
	if (j.is_discarded())
	{
		HE_LOG_ERROR(Config, "Project file '%s' is not valid JSON — it is corrupt or was "
		                     "written by a different tool", projectPath.c_str());
		return false;
	}

	m_currentProject.name = jsonString(j, "name", fs::path(projectPath).stem().string());
	m_currentProject.path = projectPath;

	// Projects created before the manifest had an "id" get one now, and it is
	// written back immediately: an identity that is re-minted on every load
	// identifies nothing, and collaboration would reject two editors that DO
	// have the same project open. Failing to write it back is not fatal — the
	// project still opens, it just cannot be matched against a peer's.
	m_currentProject.id = jsonString(j, "id");
	bool mintedId = false;
	if (m_currentProject.id.empty())
	{
		m_currentProject.id = newProjectId();
		mintedId = true;
	}

	// Resolve startup scene relative to the project root
	fs::path projectRoot = fs::path(projectPath).parent_path();
	std::string relScene = jsonString(j, "startupScene");
	if (!relScene.empty())
	{
		fs::path absScene = projectRoot / relScene;
		m_currentProject.startupScene = fs::exists(absScene) ? absScene.string() : "";
		if (m_currentProject.startupScene.empty())
			HE_LOG_WARN(Config, "Project '%s' names startup scene '%s', which does not "
			                    "exist — the editor will open with an empty scene",
			            m_currentProject.name.c_str(), relScene.c_str());
	}
	else
	{
		m_currentProject.startupScene = "";
	}

	readProfiles(j, m_currentProject);
	m_currentProject.scriptLanguage =
		HE::tools::projectScriptLanguageFromString(jsonString(j, "scriptLanguage"));
	m_currentProject.defaultSaveTemplate = jsonString(j, "defaultSaveTemplate");
	m_currentProject.theme     = jsonString(j, "theme");
	m_currentProject.themeMode = jsonString(j, "themeMode");
	// Absent keys mean a project written before applications existed: a game,
	// with materials. Both defaults therefore have to be the game's answer.
	m_currentProject.appProject            = jsonBool(j, "appProject", false);
	m_currentProject.advancedShaderEffects = jsonBool(j, "advancedShaderEffects", true);
	// Absent means shut, here and only here among the flags above: a project
	// written before permissions existed never asked for any of this, and
	// reading absence as "yes" would open every one of them retroactively.
	m_currentProject.allowFiles     = jsonBool(j, "allowFiles", false);
	m_currentProject.allowProcesses = jsonBool(j, "allowProcesses", false);
	m_currentProject.allowNetwork   = jsonBool(j, "allowNetwork", false);
	// Absent means the base set, which is what every project written before this
	// existed was getting anyway.
	m_currentProject.fontScripts    = j.contains("fontScripts") && j["fontScripts"].is_number_unsigned()
	                                      ? j["fontScripts"].get<std::uint32_t>() : 0u;
	// Absent means bold, which is what every project written before this was
	// getting. New projects say false explicitly (see the template below).
	m_currentProject.fontWeightBold = jsonBool(j, "fontWeightBold", true);
	// Absent means the default matrix: everything collides, which is exactly how
	// a project written before channels existed simulated. The block is written
	// only once something was changed (see saveProject), so absence is the
	// COMMON case and has to be the harmless one.
	m_currentProject.collisionLayers = HE::CollisionLayerConfig{};
	if (j.contains("collisionLayers") && j["collisionLayers"].is_object())
		m_currentProject.collisionLayers.fromJson(j["collisionLayers"]);
	// Same for the mixer: absent means no buses, which is what every project
	// written before the mixer existed had.
	m_currentProject.audioBuses = HE::AudioBusConfig{};
	if (j.contains("audioBuses") && j["audioBuses"].is_object())
		m_currentProject.audioBuses.fromJson(j["audioBuses"]);
	// The settings file beside the manifest. A missing file is the common case
	// and reads as the defaults; a DAMAGED one is reported and the defaults
	// stand for this session — but loadProjectSettings leaves `out` alone then,
	// so it is reset here first rather than inheriting the previous project's.
	m_currentProject.settings = HE::ProjectSettings{};
	if (!HE::loadProjectSettings(projectRoot, m_currentProject.settings))
		HE_LOG_WARN(Config, "Project '%s': Config/ProjectSettings.json could not be read — "
		                    "running on the default settings, the file is left as it is",
		            m_currentProject.name.c_str());
	// The application's identity. Absent icon name means NO icon, not a default
	// one: a project written before this field existed shipped without an icon,
	// and filling the gap here would put a generated "widgets" plate on the next
	// export of every existing game — a picture nobody chose, replacing nothing
	// (merge analysis 6.1 #8). The exporter already skips an empty name, so an
	// absent key stays absent all the way to the build.
	m_currentProject.appIconName  = jsonString(j, "appIconName");
	m_currentProject.appIconColor = jsonString(j, "appIconColor", "#1e70c8");
	m_currentProject.appIconFile  = jsonString(j, "appIconFile");
	m_currentProject.bundleId     = jsonString(j, "bundleId");
	m_currentProject.appVersion   = jsonString(j, "appVersion", "1.0");
	m_currentProject.documentTypes.clear();
	if (j.contains("documentTypes") && j["documentTypes"].is_array())
		for (const auto& e : j["documentTypes"])
		{
			if (!e.is_object()) continue;
			HE::AppDocumentType t;
			t.extension   = jsonString(e, "extension");
			t.displayName = jsonString(e, "name");
			t.iconName    = jsonString(e, "icon");
			// A type with no extension is not a type; dropped on load rather than
			// carried around as a row that can never be written out.
			if (!t.extension.empty()) m_currentProject.documentTypes.push_back(std::move(t));
		}

	// The id is in here because collaboration compares it and nothing else shows
	// it. A joiner refused for "a different project" otherwise has no way to see
	// what the two sides actually hold — and comparing the .heproj files by hand
	// does not settle it, since an id minted in memory because the file was not
	// writable differs from the one on disk.
	HE_LOG_INFO(Config, "Project '%s' loaded from '%s': id %s%s, language %s, "
	                    "%zu export profile(s), startup scene '%s'",
	            m_currentProject.name.c_str(), projectPath.c_str(),
	            m_currentProject.id.empty() ? "(none)" : m_currentProject.id.c_str(),
	            mintedId ? " (freshly minted, NOT the value in the file)" : "",
	            HE::tools::toString(m_currentProject.scriptLanguage),
	            m_currentProject.exportProfiles.size(),
	            m_currentProject.startupScene.empty() ? "(none)"
	                                                  : m_currentProject.startupScene.c_str());

	if (mintedId && !saveProject(projectPath))
		HE_LOG_WARN(Config, "Project '%s' had no id and it could not be written back — "
		                    "collaboration cannot verify that peers share this project",
		            m_currentProject.name.c_str());

	if (m_onProjectLoaded)
		m_onProjectLoaded(m_currentProject.startupScene);
	return true;
}

bool ProjectManager::saveProject(const std::string& projectPath)
{
	// Read-modify-write: preserve every key the manifest already has (preset,
	// startupScene, future fields) and only overwrite what ProjectData owns.
	json j;
	if (fs::exists(projectPath))
	{
		// An existing manifest we cannot read or parse must NOT be clobbered
		// with a fresh skeleton — it may be hand-recoverable.
		std::ifstream in(projectPath);
		if (!in.is_open())
		{
			HE_LOG_ERROR(Config, "Project save aborted: '%s' exists but cannot be read",
			             projectPath.c_str());
			return false;
		}
		json existing = json::parse(in, nullptr, false);
		if (existing.is_discarded() || !existing.is_object())
		{
			HE_LOG_ERROR(Config, "Project save aborted: '%s' is corrupt and would be "
			                     "overwritten — fix or remove it first, it may still be "
			                     "recoverable by hand", projectPath.c_str());
			return false;
		}
		j = std::move(existing);
	}

	j["name"]    = m_currentProject.name;
	if (!m_currentProject.id.empty()) j["id"] = m_currentProject.id;
	if (!j.contains("version")) j["version"] = "1.0";

	json jp = json::array();
	for (const auto& p : m_currentProject.exportProfiles)
		jp.push_back(profileToJson(p));
	j["exportProfiles"]      = std::move(jp);
	j["activeExportProfile"] = m_currentProject.activeExportProfile;
	j["scriptLanguage"]      = HE::tools::toString(m_currentProject.scriptLanguage);
	j["defaultSaveTemplate"] = m_currentProject.defaultSaveTemplate;
	// Only once chosen, like every other optional key here: a project that never
	// touched a theme keeps a .heproj that looks exactly as it did.
	if (!m_currentProject.theme.empty())     j["theme"]     = m_currentProject.theme;
	if (!m_currentProject.themeMode.empty()) j["themeMode"] = m_currentProject.themeMode;
	// Application flags. Written unconditionally so the file always states what
	// it is, rather than a missing key having to mean "game" forever.
	j["appProject"]            = m_currentProject.appProject;
	j["advancedShaderEffects"] = m_currentProject.advancedShaderEffects;
	j["allowFiles"]            = m_currentProject.allowFiles;
	j["allowProcesses"]        = m_currentProject.allowProcesses;
	j["allowNetwork"]          = m_currentProject.allowNetwork;
	j["fontScripts"]           = m_currentProject.fontScripts;
	j["fontWeightBold"]        = m_currentProject.fontWeightBold;
	// Only once the matrix was actually touched, like theme/bundleId above: a
	// default config would write a key that says "everything collides", which is
	// what its absence already says, into every .heproj in existence. Erased first, because
	// `j` is what the file held: a matrix put back to its default would return on the next
	// load, and so would the last bus somebody removed.
	j.erase("collisionLayers");
	j.erase("audioBuses");
	if (!m_currentProject.collisionLayers.isDefault())
	{
		json layers = json::object();
		m_currentProject.collisionLayers.toJson(layers);
		j["collisionLayers"] = std::move(layers);
	}
	if (!m_currentProject.audioBuses.isDefault())
	{
		json buses = json::object();
		m_currentProject.audioBuses.toJson(buses);
		j["audioBuses"] = std::move(buses);
	}
	j["appIconName"]           = m_currentProject.appIconName;
	j["appIconColor"]          = m_currentProject.appIconColor;
	j["appIconFile"]           = m_currentProject.appIconFile;
	j["appVersion"]            = m_currentProject.appVersion;
	// Only when it was chosen: an empty key would freeze today's derived value
	// into the file and make a later rename of the project stop moving it.
	if (!m_currentProject.bundleId.empty()) j["bundleId"] = m_currentProject.bundleId;
	// Written only when there are any, so a project that owns no file type keeps
	// a manifest that says nothing about file types.
	if (!m_currentProject.documentTypes.empty())
	{
		json types = json::array();
		for (const HE::AppDocumentType& t : m_currentProject.documentTypes)
			types.push_back({ { "extension", t.extension },
			                  { "name",      t.displayName },
			                  { "icon",      t.iconName } });
		j["documentTypes"] = std::move(types);
	}

	// Write temp + rename: an in-place ofstream truncates the only copy before
	// the new content is durable, so disk-full/kill mid-write would leave an
	// empty manifest. rename() swaps atomically on POSIX.
	const std::string tmpPath = projectPath + ".tmp";
	{
		std::ofstream out(tmpPath, std::ios::trunc);
		if (!out.is_open())
		{
			HE_LOG_ERROR(Config, "Project save failed: cannot create '%s'", tmpPath.c_str());
			return false;
		}
		// "replace" error handler: default dump() throws type_error.316 on invalid
		// UTF-8 (e.g. a project name), which would abort the app instead of saving.
		out << j.dump(4, ' ', false, json::error_handler_t::replace);
		out.flush();
		if (!out.good())
		{
			out.close();
			std::error_code ec;
			fs::remove(tmpPath, ec);
			HE_LOG_ERROR(Config, "Project save failed while writing '%s' (disk full?) — "
			                     "the previous file is intact", tmpPath.c_str());
			return false;
		}
	}
	std::error_code ec;
	fs::rename(tmpPath, projectPath, ec);
	if (ec)
	{
		std::error_code ec2;
		fs::remove(tmpPath, ec2);
		HE_LOG_ERROR(Config, "Project save failed: could not replace '%s' (%s) — "
		                     "the previous file is intact",
		             projectPath.c_str(), ec.message().c_str());
		return false;
	}
	HE_LOG_INFO(Config, "Project saved to '%s'", projectPath.c_str());
	return true;
}

void ProjectManager::closeProject()
{
	if (!m_currentProject.name.empty())
		HE_LOG_INFO(Config, "Project '%s' closed", m_currentProject.name.c_str());
	m_currentProject = {};

}

std::string ProjectManager::projectRoot() const
{
	if (m_currentProject.path.empty()) return {};
	return fs::path(m_currentProject.path).parent_path().string();
}

bool ProjectManager::saveProjectSettings()
{
	const std::string root = projectRoot();
	if (root.empty())
	{
		HE_LOG_ERROR(Config, "%s", "Project settings: no project is open, nothing to save");
		return false;
	}
	if (!HE::saveProjectSettings(root, m_currentProject.settings))
		return false;
	HE_LOG_INFO(Config, "Project settings saved to '%s'",
	            HE::projectSettingsPath(root).string().c_str());
	return true;
}
