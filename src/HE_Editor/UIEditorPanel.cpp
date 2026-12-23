#include "UIEditorPanel.h"
#include "ProjectManager.h"   // writeNativeClass (a widget's C++ class)
#include <imgui_internal.h>
#include <Types/TypeRegistry.h>
#include "EditorToolbar.h"   // shared toolbar strip
#include "EditorTheme.h"     // the accent a hidden / locked row's mark is drawn in
#include "EditorInput.h"           // trackpadActive — swipe pans, pinch (Ctrl/Cmd+scroll) zooms
#include "EditorSettingsPanel.h"   // widgetRunPreConstruct — Preferences ▸ Panels ▸ Widgets

#include <cstdio>
#include <cstdint>
#include "EditorApplication.h"                 // AppContext
#include "EditorAssetTypeCache.h"               // shared, invalidatable path → AssetType sniff
#include "AssetThumbnailCache.h"                // full-resolution images on the designer canvas
#include "EditorHelp.h"                         // "UI Widget/<label>" scopes for the tooltips
#include "EditorPanelState.h"                   // shared per-tab state map
#include "EditorWidgets.h"                      // shared Content-Browser asset drop target
#include "GraphEditor.h"                        // shared node-graph canvas
#include "HcGraphHost.h"                        // shared HorizonCode canvas host (pins, menus, clipboard)
#include "HcExecTrace.h"                        // run-time node hits + "go to node" reveals
#include "EditorRewards.h"                      // reward moment: Compiles clean
#include "HcEditorUtil.h"                       // Create Object class picker
#include "HcRenameDialog.h"                     // "that rename reaches other files"
#include "HcPullUi.h"                           // Pull on Construct in the variable details
#include "HcExtract.h"                          // Extract on Destruct: the table's rules
#include "HcExtractUi.h"                        // …and its sidebar section
#include "HcRename.h"                           // targetClassOf (Bind Event's OnDestroyed helper)
#include "UITimelineMath.h"                     // seconds ⇄ pixels for the animation strip
#include <HorizonScene/EngineApi.h>             // HE::impl registry (Engine Call nodes)
#include <HorizonScene/HcCodegen.h>             // in-editor compile check (Compile button)
#include <MaterialGraph/MaterialGraph.h>        // MatDomain (widget materials are UI-domain)
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/UITheme.h>
#include <UIWidget/UIElement.h>
#include <UIWidget/UIElements.h>
#include <UIWidget/UIWidgetBinding.h>
#include <UIWidget/WidgetManager.h>               // design-time Pre Construct run (sandbox)
#include <Renderer/IRenderer.h>                    // RenderUIPreview: the canvas drawn by the renderer
#include <Renderer/RendererFactory.h>              // the software canvas of an app that ships on it
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HorizonCodeRuntime.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/Enums.h>
#include <Diagnostics/Logger.h>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <nlohmann/json.hpp>                    // pasteClipboard reads the roots' parent

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <optional>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
using HE::UIElement;
using HE::UIWidgetTree;
using HE::UIWidgetType;
using HE::UISlotHAlign;
using HE::UISlotVAlign;
using HE::UIPropDesc;
using HE::UIPropType;
using HE::UIPropValue;
using HE::UIEventDesc;
namespace HC = HorizonCode;
namespace HGH = HcGraphHost;
using NT = HC::NodeType;
using PT = HC::PinType;

// ── Per-widget editor state (session-persistent, keyed by asset path) ─────────
// ── Try (toolbar ▸ Try): the widget, live, on the canvas ─────────────────────
// A real instance of the document on a widget manager of its own, fed the
// pointer and the keyboard and drawn where the designer's picture was — so a
// hover, a press, a slider, a tab, a text field can be tried without Play.
// Its graph runs too, on the design-time sandbox (HE::impl::designTimeCallApi):
// UI calls act on this manager, everything that would touch the world, files
// or the network is turned down and listed. Nothing it does reaches the
// document. The manager is declared after the runtime it runs on, so it goes
// first.
struct TryRun
{
	std::vector<std::string> refused;   // engine calls the sandbox turned down
	HorizonCode::Runtime     rt;
	WidgetManager            wm;
	int                      widget = 0;
	std::string              docSeen;   // the committed document it was built from
};

struct State
{
	UIWidgetTree tree;
	HC::Graph    graph;               // HorizonCode logic (Graph mode)
	// One asset, two documents: the designer's element tree and the logic graph.
	// They share ONE lock (deleting an element breaks the nodes that reference
	// it) but sync separately, so a delta lands in the right one.
	CollabDocSync::DocMirror collabTreeMirror, collabGraphMirror;
	HE::UUID     assetId{};
	bool         loaded = false;
	bool         dirty  = false;     // unsaved-to-disk edits (tree OR graph)
	int          viewMode = 0;       // 0 = Designer, 1 = Graph
	int          selected = 0;       // Designer: selected element id (0 = none)
	// The REST of a multi-selection (docs/he-apps-plan.md D4). `selected` stays
	// the primary — the one Details shows and the handles sit on — and this
	// holds every other member. Empty for the ordinary single selection, which
	// is what keeps the seventy places that write `selected = x` correct
	// without touching them: a single pick is a selection of one, and
	// normalizeSelection() at the top of the designer frame clears this the
	// moment the primary is no longer in it.
	std::vector<int> selectedMore;

	// Designer canvas view: fit-to-window base scale × user zoom, plus pan px.
	float  zoom = 1.0f;
	ImVec2 pan  = ImVec2(0.0f, 0.0f);

	// Preview screen size (Details → Canvas). 0 = draw the authored canvas; a
	// real size lays the tree out exactly as the runtime would on that screen,
	// which is the only way to SEE what a scale mode does. View state, never
	// saved with the asset.
	int    previewIndex = 0;
	float  previewW = 0.0f, previewH = 0.0f;

	// ── The timeline (docs/he-apps-plan.md B8) ───────────────────────────────
	// Which of the widget's clips is open, as an INDEX into tree.animations
	// (-1 = none). View state: which animation somebody is looking at is not
	// part of the widget.
	int    clipIndex = -1;
	float  playhead  = 0.0f;    // seconds into the open clip
	bool   clipPlaying = false; // previewing it in the designer, not at runtime
	int    trackSel = -1;       // the track new keys go on (-1 = none)
	int    keySel   = -1;       // the key on it whose value the strip edits
	bool   keyDragged = false;  // a key moved this drag → one undo on release
	// Where on its diamond the key was grabbed, in pixels from its centre, so
	// a drag moves it BY the pointer's travel instead of teleporting its
	// centre under the pointer the moment the drag threshold is crossed.
	float  keyGrabDx = 0.0f;
	// The lane's view onto the clip: zoom is a multiple of FIT (1 = the whole
	// clip spans the lane) and scroll is the second at its left edge. View
	// state, like the canvas zoom beside it — where somebody was looking is not
	// part of the animation.
	float  clipZoom   = 1.0f;
	float  clipScroll = 0.0f;
	// Scratch buffers, not the document: an InputText writes on every keystroke,
	// so typing straight into a clip's name would leave a clip called "F" behind
	// on the way to "FadeIn".
	std::string newClipName;
	// …and the same for renaming one, which has the stronger reason: every
	// keystroke would be a rename of its own, and each would drag the graph's
	// Play nodes along to a name nobody meant to type.
	std::string clipRenameEdit;

	// Which theme the canvas RESOLVES bound colours against (toolbar ▸ theme).
	// View state as well, and deliberately not the running preview's setting: a
	// widget is meant to survive the project's own themes, and checking that has
	// to be possible without switching the whole editor preview over to one.
	//   0 = whatever the preview runs, 1 = the built-in default,
	//   2 = the editor's amber, 3 = the theme asset at themeAssetPath.
	int         themeSource = 0;
	std::string themeAssetPath;
	HE::UITheme themeOverride;         // resolved when it changes, not per frame
	bool        themeOverrideOk = false;
	// The JSON the override was parsed from. Kept so the panel can notice that
	// the asset changed underneath it — somebody saving that theme in its own
	// editor is exactly the case this control is used for — without parsing it
	// sixty times a second.
	std::string themeOverrideJson;
	std::string themeOverrideFor;      // the path that JSON was read from
	// 0 = the mode the preview resolved to, 1 = Light, 2 = Dark. Separate from
	// the theme because "the same theme, in the other mode" is the commoner of
	// the two questions.
	int         themeModeOverride = 0;
	// The interaction state the selection is shown in (g_stateKind's values).
	// View state: not saved, not in undo.
	int         previewState = 0;
	// Draw where the arrow keys / the pad go from every focusable element.
	// View state too.
	bool        showFocusPaths = false;
	// The Effects section: which state's effects it lists (UIEffectState), and
	// the rows the author added that still stand at their neutral value (bit =
	// kFxRows index) — a row must not vanish because a slider passed through 0.
	int         fxState = 0;
	uint8_t     fxShown[4] = {};
	int         fxShownFor = 0;

	// Designer drag. mode: 0 = none, 1 = move element, 2 = resize element,
	// 3 = rubber band over the canvas (nothing under the press), 4 = the pivot
	// marker (dragStartPos is where the element was, dragStartPivot its pivot).
	int    dragMode = 0;
	float  dragStartPivot[2] = {};
	// Try: what the pointer is on and what has the focus, as the frame says it.
	std::string tryStatus;
	int    resizeHandle = -1;        // 0..7: corners+edges (see handleOffsets)
	ImVec2 dragStartMouse;
	float  dragStartPos[2]  = {};
	float  dragStartSize[2] = {};
	bool   dragDidEdit = false;      // push one undo snapshot per completed drag
	// The other members of a group move, with where each STARTED: the drag
	// block runs twice a frame and writes from the start values both times
	// (see applyDrag), so every member needs its own pair, not a delta.
	struct GroupStart { int id; float x, y; };
	std::vector<GroupStart> dragGroup;
	// Whether the rubber band ADDS to the selection (Shift held at the press)
	// or replaces it.
	bool   marqueeAdd = false;
	// A press inside the current selection keeps that selection so it can be
	// DRAGGED — otherwise an element something else lies over could be selected
	// and then never moved, because the press that starts the drag re-picks the
	// thing on top of it. The pick is not thrown away though, only deferred: if
	// the button comes up without the mouse having travelled, it was a click and
	// this is what it would have selected.
	int    pendingPick = 0;
	bool   hasPendingPick = false;
	// Snapping (docs/he-apps-plan.md D4). On by default — an editor that lines
	// nothing up is one where every layout is hand-typed numbers — and held off
	// for one drag with ALT. Alt rather than Ctrl because on the Mac ImGui's
	// Ctrl IS the command key, and Ctrl+click is a right click there.
	//
	// View state, like the zoom and the theme preview beside it: whether
	// somebody wants help while dragging is not part of the widget.
	bool   snapOn = true;
	// The lines the last snap caught, in canvas units, drawn for the length of
	// the drag. Filled by the drag block itself so the guide is the line the
	// element actually sat on, not one recomputed a frame later.
	HE::UISnapLine snapGuide[2];
	bool   hasSnapGuide[2] = { false, false };
	// Details panel: is the corner radius shown as one number or as four? A
	// display mode, not a value — an element whose corners already differ is
	// always shown as four whatever this says.
	bool   cornerPerSide = false;

	// The palette's search box (left column). View state, never saved.
	std::string paletteFilter;

	// "Move To" (Ctrl+Shift+M or the element menu): a request from wherever it
	// was asked for, opened at the panel's level next frame, and the search
	// box inside it. View state.
	bool        openMoveTo = false;
	std::string moveToFilter;
	// A drag in the canvas that hangs the selection into another element (a
	// Ctrl drag, or any drag of something a layout box places): the element
	// under the pointer that would take it, and where among its children —
	// recomputed every frame of the drag, read on release. -1 = no target.
	int         hangTarget = -1;
	int         hangBefore = 0;

	// The arrow keys move the selection only while the CANVAS has the keyboard
	// (written by drawCanvas, read a frame later by the shortcuts): in the
	// hierarchy and in Details they are ImGui's own navigation.
	bool   canvasFocused = false;
	// A held arrow key is one undo step: committed when the keys are up again.
	bool   nudgePending = false;

	// ── Hidden and locked IN THE DESIGNER (the eye and padlock on a row) ─────
	// Working aids, like a layer's eye in a paint program: a hidden element is
	// not drawn on the canvas and cannot be clicked there, a locked one is
	// drawn but cannot be clicked, dragged or nudged. Both reach down to the
	// children. View state: not saved with the widget, not in undo, and
	// nothing the running game ever sees (that is the Visible property).
	std::vector<int> designHidden, designLocked;
	// The hierarchy's search box. Non-empty = a flat list of the matches.
	std::string hierarchyFilter;
	// A right click on the canvas that was not a pan: open the element menu.
	bool   rightPanned = false;
	bool   openCanvasMenu = false;

	// The toolbar's Try: the canvas shows a live instance (TryRun) instead of
	// the document, and takes its input. Rebuilt whenever the document changes;
	// gone when Try is switched off. View state.
	bool   tryMode = false;
	std::shared_ptr<TryRun> tryRun;

	// ── Pre Construct at design time (docs/widget-pre-construct-design.md §5) ─
	// Whether it runs is Preferences ▸ Editor ▸ Panels ▸ Widgets (on by default,
	// like UMG). This is what the last sandboxed run of the widget's PreConstruct
	// left behind. View state, never saved: the canvas shows these values for one
	// frame at a time (DesignTimePreview).
	struct DesignView
	{
		bool ran = false;
		// Instance element id → the properties PreConstruct changed, final
		// values. Ids below hostNextId are the document's own elements.
		std::unordered_map<int, std::vector<std::pair<std::string, UIPropValue>>> writes;
		// WidgetRef element (instance ids) → how far its embed's local ids were
		// moved; nested embeds are keyed by their ref's instance id too.
		std::unordered_map<int, int> embedOffset;
		int hostNextId = 0;
		std::vector<std::string> refused;   // engine calls the sandbox turned down
	} design;
	// What the last run saw: the committed document (the undo snapshot) and the
	// embedded assets, which are re-checked twice a second.
	std::string designDocSeen, designEmbedSeen, designEmbedNow;
	double      designEmbedCheckAt = 0.0;
	bool        designWasOn = false;

	// Graph canvas — the shared GraphEditor component owns pan/zoom/selection/
	// drag; these are the host-side bits it can't own.
	int    selectedGraphNode = 0;
	int    currentGraph = 0;         // visible sub-graph: 0 = event graph, else a FunctionEntry id
	HGH::GraphTabs graphTabs;        // the tab strip over the canvas, and each graph's own view
	bool   gFocusSelected = false;   // center on selectedGraphNode next frame
	GraphEditor::State geState;
	int    gDropElem = 0;            // element dragged onto the graph (Get/Set popup)
	bool   gOpenDropPopup = false;   // request to open the element Get/Set popup next frame
	std::string selectedVar;        // graph variable selected in the left panel (editing)
	bool        selectedExtract = false;   // the Extract on Destruct entry is in the details
	std::string varNameEdit;       // in-progress rename text for the selected variable
	std::string varNameEditFor;     // which variable varNameEdit currently mirrors
	std::string gDropVar;           // variable dragged onto the graph
	bool   gOpenVarDrop = false;     // request to open the variable Get/Set popup next frame
	std::string gEvtNameEdit;        // scratch buffer for a widget-scope Event name (uniqueness)
	int    gEvtNameEditFor = 0;
	// …and for a function's name, which its Call/Return nodes are renamed with.
	HcEditorUtil::FnNameEdit fnNameEdit;
	// In-editor compile check (Compile button in the graph header): the last
	// result for THIS widget's graph; an error anchors to a node (red halo).
	bool        compileHas = false;
	bool        compileOk  = false;
	std::string compileMsg;
	int         compileNode = 0;
	double      compileAt  = 0.0;   // when the check ran (ImGui::GetTime)

	// Undo/redo: combined snapshots (treeJson + '\x1f' + graphJson).
	std::vector<std::string> undo;
	int undoPos = -1;

	std::string name;                // filename for the header
	std::string relPath;             // content-root-relative path of this asset
};
AssetPanelState<State> s_states;

// ── Layout math (via UIWidgetTree's shared layout, mirrors the runtime) ───────
struct Rect { ImVec2 mn, mx; };

// Element rect in CANVAS units — thin wrapper over the shared layout helper so
// the editor and runtime agree pixel-for-pixel. `canvas` null = the authored
// canvas; a resolved one lays the tree out for a specific screen (preview).
Rect elementCanvasRect(const UIWidgetTree& tree, const UIElement& e,
                       const HE::UIWidgetCanvas* canvas = nullptr)
{
	const HE::UIWidgetRect r = HE::uiElementRect(tree, e, canvas);
	return { { r.x, r.y }, { r.x + r.w, r.y + r.h } };
}

// Parent rect in CANVAS units (canvas root for parentId 0). Used to place the
// anchor marker and drop point.
Rect parentCanvasRect(const UIWidgetTree& tree, int parentId,
                      const HE::UIWidgetCanvas* canvas = nullptr)
{
	Rect parent{ {0.0f, 0.0f},
	             { canvas ? canvas->width  : tree.canvasWidth,
	               canvas ? canvas->height : tree.canvasHeight } };
	if (parentId != 0)
		if (const UIElement* p = tree.find(parentId))
			parent = elementCanvasRect(tree, *p, canvas);
	return parent;
}

const char* typeName(UIWidgetType t) { return HE::uiWidgetTypeName(t); }

// Element display name (custom name, else type name).
std::string elementName(const UIElement& e)
{
	return e.name.empty() ? std::string(e.typeName()) : e.name;
}

// Generic property read helpers (return sensible fallbacks when absent).
// ── The theme the PREVIEW resolves bound colours against ────────────────────
// The runtime resolves a bound colour when it creates the widget: uiApplyTheme
// writes the role's value into the ordinary property, against whatever mode is
// in force. The designer never created anything, so it was drawing the literal
// that happened to be stored — which for the shipped components is the light
// palette they were generated with. Result: a page that is dark in the preview
// and light in the designer, for the same asset.
//
// Resolved on the READ side rather than by applying the theme to the tree,
// because the tree the designer draws IS the authored document: writing
// resolved colours into it would put them in the file.
//
// Set once per frame by whatever is about to draw, from the editor's own widget
// runtime — the same object the live preview asks — so the two cannot disagree
// about either the theme or the mode.
const HE::UITheme* g_previewTheme = nullptr;
HE::UIThemeMode    g_previewMode  = HE::UIThemeMode::Dark;

// The interaction state the canvas shows the SELECTION in (toolbar "State"):
// 0 = as authored, 1 = hovered, 2 = pressed, 3 = focused, 4 = disabled. A way
// of looking, like the theme preview — nothing is written to the widget.
// Read by emitTreeQuads; set by drawCanvas for the frame it draws.
// The document whose page emitTreeQuads is drawing (its content path), while a
// designer canvas draws: its elements get materials of their OWN for their
// parameter values and state effects (WidgetManager::resolveElementAssets'
// ownKey), so dragging a value rewrites one material instead of leaving one
// behind per step. `g_ownReleases` are the documents closed since: forget() has
// no content manager to unload from, the next canvas drawn does it.
const std::string*       g_ownKeyDoc = nullptr;
std::vector<std::string> g_ownReleases;
// A widget (content path) somebody asked to open in a tab of its own: a double
// click on an embedded one, or "Open Widget". The editor's tab bar takes it.
std::string              g_openRequest;
int              g_stateKind = 0;
std::vector<int> g_stateIds;

// A value the element holds, resolved through the theme when the theme has
// something to say about it — a role binding, or the element's style.
//
// Asked, not written, and asked through the SAME function the runtime writes
// with (uiThemeValueFor). This used to be a second copy of uiApplyTheme's rule
// here, which held for exactly as long as there was one rule; a style is a
// second one, and a designer that knew only the first would show an unthemed
// button beside a themed preview.
glm::vec4 themedColor(const UIElement& e, const char* name, const glm::vec4& literal)
{
	HE::UIPropValue v;
	if (g_previewTheme &&
	    HE::uiThemeValueFor(e, *g_previewTheme, g_previewMode, name, v) &&
	    v.type == UIPropType::Color)
		return v.col;
	return literal;
}

// Does the theme decide this property, so that typing a value here would be
// overwritten the next time the theme or the mode changes? That is the question
// every read-only field in the details panel is asking, and since styles it is
// no longer "is a role bound": a style decides properties nobody bound, and a
// LOCKED property is decided by neither — the lock is what makes it yours.
bool themeDecides(const UIElement& e, const char* prop)
{
	if (!g_previewTheme)
	{
		const std::string& r = e.themeRoleFor(prop);
		return !r.empty() && r != HE::kUIThemeLiteral;
	}
	HE::UIPropValue v;
	return HE::uiThemeValueFor(e, *g_previewTheme, g_previewMode, prop, v);
}

float themedFloat(const UIElement& e, const char* name, float literal)
{
	HE::UIPropValue v;
	if (g_previewTheme &&
	    HE::uiThemeValueFor(e, *g_previewTheme, g_previewMode, name, v) &&
	    v.type == UIPropType::Float)
		return v.f;
	return literal;
}

// Resolve the designer's theme override — when it is picked, and thereafter
// whenever the asset it came from has changed. Parsing a theme's JSON sixty
// times a second to get the same nine colours back would be silly; comparing the
// string it was parsed FROM is a memcmp of a few kilobytes, and it is what makes
// an edit in the theme editor show up here at once. Somebody saving that theme
// next door is the case this control exists for.
//
// An asset that cannot be read falls back to following the preview rather than
// to white: the point of the control is to SEE a theme, and a silent white one
// looks like a bug in the widget.
void resolvePreviewTheme(State& st, AppContext& ctx)
{
	if (st.themeSource == 1 || st.themeSource == 2)
	{
		st.themeOverride   = st.themeSource == 1 ? HE::uiDefaultTheme() : HE::uiAmberTheme();
		st.themeOverrideOk = true;
		st.themeOverrideFor.clear();
		st.themeOverrideJson.clear();
		return;
	}
	// Which asset the canvas should resolve against: the one picked in the
	// toolbar, or — while the toolbar says "from the preview" — the theme this
	// WIDGET names for itself, because that is what the runtime would use for it.
	const std::string path = st.themeSource == 3 ? st.themeAssetPath
	                       : st.themeSource == 0 ? st.tree.themeAsset : std::string();
	if (path.empty() || !ctx.contentManager)
	{
		st.themeOverrideOk = false;
		st.themeOverrideFor.clear();
		st.themeOverrideJson.clear();
		return;
	}

	const HE::UUID id = ctx.contentManager->loadAsset(path);
	// The getter points into the manager's dense asset vector, so the JSON is
	// read out here and now — one more loadAsset would move it.
	const ThemeAsset* a = id == HE::UUID{} ? nullptr : ctx.contentManager->getTheme(id);
	const std::string json = a ? a->json : std::string();
	// What was last ATTEMPTED, not what last succeeded: an unreadable theme must
	// be attempted once and then left alone, or the warning below is printed
	// sixty times a second.
	if (path == st.themeOverrideFor && json == st.themeOverrideJson) return;
	st.themeOverrideFor  = path;
	st.themeOverrideJson = json;
	st.themeOverrideOk   = a && HE::uiThemeFromJson(json, st.themeOverride);
	if (!st.themeOverrideOk)
		HE_LOG_WARN(Editor, "UI Designer: '%s' is not a readable theme", path.c_str());
}

// What the toolbar cell says it is drawing with. Short by design — it sits in a
// strip beside four other cells — and it names the MODE only when the mode is
// being forced, since "Default" already means "and whatever mode the preview is
// in".
std::string previewThemeLabel(const State& st)
{
	std::string s;
	switch (st.themeSource)
	{
		case 1:  s = "Default"; break;
		case 2:  s = "Amber";   break;
		case 3:  s = std::filesystem::path(st.themeAssetPath).stem().string(); break;
		// "From the preview" is the widget's OWN theme where it names one — that
		// is what the runtime would use for it, so it is what the cell should
		// say rather than a word that hides it.
		default: s = st.tree.themeAsset.empty()
			? std::string("Preview")
			: std::filesystem::path(st.tree.themeAsset).stem().string();
			break;
	}
	if (st.themeModeOverride == 1) s += " / Light";
	if (st.themeModeOverride == 2) s += " / Dark";
	return s;
}

std::string propStringOr(const UIElement& e, const char* name, const std::string& fb)
{
	const UIPropValue v = e.getProp(name);
	return v.type == UIPropType::String ? v.s : fb;
}
float propFloatOr(const UIElement& e, const char* name, float fb)
{
	const UIPropValue v = e.getProp(name);
	return themedFloat(e, name, v.type == UIPropType::Float ? v.f : fb);
}

// ── Design-time values never reach the document ───────────────────────────────
// While drawCanvas shows what PreConstruct sets (DesignTimePreview, further
// down), those values sit in st.tree — and a drag released or a palette drop
// commits from inside that same frame. Everything that WRITES the document out
// (the undo snapshot, the live asset, the save) holds one of these for the
// length of the write, which takes the shown values out and puts them back.
void designValuesOut();
void designValuesBack();
struct DesignValuesOut
{
	DesignValuesOut()  { designValuesOut(); }
	~DesignValuesOut() { designValuesBack(); }
	DesignValuesOut(const DesignValuesOut&) = delete;
	DesignValuesOut& operator=(const DesignValuesOut&) = delete;
};

// ── Undo (combined tree + graph snapshot; '\x1f' = ASCII Unit Separator) ──────
std::string makeSnapshot(const State& st)
{
	const DesignValuesOut authored;
	return HE::uiWidgetTreeToJson(st.tree) + '\x1f' + HC::toJson(st.graph);
}

void pushUndo(State& st)
{
	const std::string snap = makeSnapshot(st);
	if (st.undoPos >= 0 && st.undoPos < (int)st.undo.size() && st.undo[st.undoPos] == snap)
		return;
	st.undo.resize(st.undoPos + 1);
	st.undo.push_back(snap);
	if (st.undo.size() > 64) st.undo.erase(st.undo.begin());
	st.undoPos = (int)st.undo.size() - 1;
}

bool restoreSnapshot(State& st, int pos)
{
	if (pos < 0 || pos >= (int)st.undo.size()) return false;
	const std::string& snap = st.undo[pos];
	const size_t sep = snap.find('\x1f');
	// KeepUnfinished: a snapshot is the author's document mid-edit. A parameter
	// "Add Parameter" just made has no property yet; read strictly, every undo
	// landing on a snapshot that holds it would lose the row.
	HE::uiWidgetTreeFromJson(snap.substr(0, sep), st.tree,
	                         HE::UIWidgetParamRead::KeepUnfinished);
	if (sep != std::string::npos)
		HC::fromJson(snap.substr(sep + 1), st.graph);
	st.undoPos = pos;
	if (st.selected != 0 && !st.tree.find(st.selected)) st.selected = 0;
	if (st.selectedGraphNode != 0 && !st.graph.findNode(st.selectedGraphNode))
		st.selectedGraphNode = 0;
	st.dirty = true;
	return true;
}

// ── Asset IO ───────────────────────────────────────────────────────────────────
void loadState(State& st, AppContext& ctx, const std::string& assetPath)
{
	st.name = std::filesystem::path(assetPath).stem().string();
	if (!ctx.contentManager) return;

	st.relPath = ctx.contentManager->toContentRelativePath(assetPath);

	st.assetId = ctx.contentManager->loadAsset(st.relPath);
	if (const UIWidgetAsset* a = ctx.contentManager->getWidget(st.assetId))
	{
		// Kept like an undo snapshot keeps them: Save writes a half-declared
		// parameter out, and reopening the tab must not be what drops it.
		if (!a->treeJson.empty())
			HE::uiWidgetTreeFromJson(a->treeJson, st.tree,
			                         HE::UIWidgetParamRead::KeepUnfinished);
		if (!a->graphJson.empty()) HC::fromJson(a->graphJson, st.graph);
	}

	st.loaded = true;
	pushUndo(st);           // baseline snapshot
	st.dirty = false;
}

// Returns false when the write did not happen — the close/quit prompt reports a
// failed save instead of quietly continuing and dropping the edits.
bool saveState(State& st, AppContext& ctx)
{
	if (!ctx.contentManager) return false;
	UIWidgetAsset* a = ctx.contentManager->getWidgetMutable(st.assetId);
	if (!a)
	{
		HE_LOG_ERROR(Editor, "%s",
			"UIEditorPanel: widget asset vanished — cannot save");
		return false;
	}
	{
		const DesignValuesOut authored;
		a->treeJson  = HE::uiWidgetTreeToJson(st.tree);
	}
	a->graphJson = HC::toJson(st.graph);
	if (!ctx.contentManager->saveAsset(*a)) return false;
	st.dirty = false;
	return true;
}

// Keep the live asset in sync on every edit, so PIE picks up unsaved edits too
// (mirrors the material editor's live-apply behavior). Disk write happens on Save.
void applyToAsset(State& st, AppContext& ctx)
{
	if (!ctx.contentManager) return;
	if (UIWidgetAsset* a = ctx.contentManager->getWidgetMutable(st.assetId))
	{
		const DesignValuesOut authored;
		a->treeJson  = HE::uiWidgetTreeToJson(st.tree);
		a->graphJson = HC::toJson(st.graph);
	}
}

void commitEdit(State& st, AppContext& ctx)
{
	pushUndo(st);
	st.dirty = true;
	applyToAsset(st, ctx);
}

// ── Element factory / placement ─────────────────────────────────────────────────
// Add an element under `parentId`, centered in the parent (or at an explicit
// canvas point when provided). Returns the new element id.
int addElementAt(State& st, UIWidgetType type, int parentId, const ImVec2* canvasPt)
{
	std::unique_ptr<UIElement> e = HE::makeUIElement(type);
	if (!e) return 0;
	e->parentId = parentId;
	e->name = std::string(typeName(type));

	const Rect parent = parentCanvasRect(st.tree, parentId);
	if (canvasPt)
	{
		// anchor TopLeft, pivot 0.5: position = drop point relative to parent TL.
		HE::uiSetAnchorPreset(*e, 0);
		e->posX = canvasPt->x - parent.mn.x;
		e->posY = canvasPt->y - parent.mn.y;
	}
	else
	{
		HE::uiSetAnchorPreset(*e, 5); // MiddleCenter
		e->posX = 0.0f; e->posY = 0.0f;
	}
	return st.tree.add(std::move(e));
}

// Add a WidgetRef that embeds `widgetPath`. Same placement rules as any other
// element; the path is what turns the empty slot into that widget at runtime.
const HE::UIWidgetTree* embeddedTreeFor(AppContext& ctx, const std::string& path);

int addWidgetRefAt(State& st, AppContext& ctx, const std::string& widgetPath, int parentId,
                   const ImVec2* canvasPt)
{
	const int id = addElementAt(st, UIWidgetType::WidgetRef, parentId, canvasPt);
	if (UIElement* e = st.tree.find(id))
	{
		e->setProp("Widget", HE::UIPropValue::ofString(widgetPath));
		// Named after the widget it embeds, so the hierarchy reads as a list of
		// what is on the page rather than three rows of "WidgetRef".
		e->name = std::filesystem::path(widgetPath).stem().string();
		// As big as the widget was authored, so what is drawn and what can be
		// clicked are the same rectangle: a settings page left at the ref
		// type's 200 x 100 either drew past its own box or came out a thumbnail.
		// Shrunk (aspect kept) to fit the parent, and kept inside it.
		const HE::UIWidgetTree* sub = embeddedTreeFor(ctx, widgetPath);
		if (sub && sub->canvasWidth > 0.0f && sub->canvasHeight > 0.0f)
		{
			const Rect parent = parentCanvasRect(st.tree, parentId);
			const float pw = parent.mx.x - parent.mn.x, ph = parent.mx.y - parent.mn.y;
			float k = 1.0f;
			if (pw > 0.0f && ph > 0.0f)
				k = std::min({ 1.0f, pw / sub->canvasWidth, ph / sub->canvasHeight });
			e->sizeX = sub->canvasWidth * k;
			e->sizeY = sub->canvasHeight * k;
			if (canvasPt && pw > 0.0f && ph > 0.0f)
			{
				// addElementAt: anchored top-left, the drop point is the pivot.
				const float lx = e->sizeX * e->pivotX, ly = e->sizeY * e->pivotY;
				e->posX = std::clamp(e->posX, lx, std::max(lx, pw - (e->sizeX - lx)));
				e->posY = std::clamp(e->posY, ly, std::max(ly, ph - (e->sizeY - ly)));
			}
		}
	}
	return id;
}

int duplicateSubtree(State& st, int srcId, int parentId)
{
	const UIElement* src = st.tree.find(srcId);
	if (!src) return 0;
	std::unique_ptr<UIElement> copy = src->clone();
	copy->parentId = parentId;
	if (parentId == src->parentId) { copy->posX += 20.0f; copy->posY += 20.0f; }
	const int newId = st.tree.add(std::move(copy));
	for (int c : st.tree.childrenOf(srcId))
		duplicateSubtree(st, c, newId);
	return newId;
}

// ── The selection, as a set (docs/he-apps-plan.md D4) ───────────────────────
// `selected` is the primary and `selectedMore` the rest; these are the only
// places that write the second one. Everything that reads the selection as a
// whole goes through selectionIds(), so the two cannot disagree for longer
// than a frame.
std::vector<int> selectionIds(const State& st)
{
	std::vector<int> ids;
	if (st.selected != 0) ids.push_back(st.selected);
	for (int id : st.selectedMore)
		if (id != st.selected) ids.push_back(id);
	return ids;
}

bool isSelected(const State& st, int id)
{
	if (id == 0) return false;
	if (st.selected == id) return true;
	return std::find(st.selectedMore.begin(), st.selectedMore.end(), id) != st.selectedMore.end();
}

// Once per designer frame: drop what the tree no longer holds, and collapse
// the set when the primary has been REPLACED by a single pick somewhere (an
// add, a drop, a hierarchy click) — that pick meant "this one", and the set
// would otherwise drag the old members along behind the new selection.
void normalizeSelection(State& st)
{
	if (st.selectedMore.empty()) return;
	st.selectedMore.erase(std::remove_if(st.selectedMore.begin(), st.selectedMore.end(),
		[&](int id) { return id == 0 || !st.tree.find(id); }), st.selectedMore.end());
	if (st.selected == 0 || !isSelected(st, st.selected)) { st.selectedMore.clear(); return; }
	// Each member once. The press that hands the primary's role to a selected
	// ancestor pushes the old primary in beside an ancestor that is already
	// there, and a set that holds an id twice would toggle it twice.
	std::vector<int> once;
	for (int id : st.selectedMore)
		if (id != st.selected && std::find(once.begin(), once.end(), id) == once.end())
			once.push_back(id);
	st.selectedMore.swap(once);
}

void selectOnly(State& st, int id)
{
	st.selected = id;
	st.selectedMore.clear();
}

// Shift+click: in or out of the set. The one just added becomes the primary,
// so Details shows what was clicked last; removing the primary hands that
// role to the last remaining member.
void selectToggle(State& st, int id)
{
	if (id == 0) return;
	if (isSelected(st, id))
	{
		std::vector<int> rest = selectionIds(st);
		rest.erase(std::remove(rest.begin(), rest.end(), id), rest.end());
		st.selectedMore.clear();
		st.selected = rest.empty() ? 0 : rest.back();
		for (int r : rest) if (r != st.selected) st.selectedMore.push_back(r);
		return;
	}
	if (st.selected != 0) st.selectedMore.push_back(st.selected);
	st.selected = id;
}

void selectSet(State& st, const std::vector<int>& ids)
{
	st.selectedMore.clear();
	st.selected = ids.empty() ? 0 : ids.back();
	for (int id : ids) if (id != st.selected) st.selectedMore.push_back(id);
}

// ── Group operations: every one works on the ROOTS of the selection ─────────
// (uiSelectionRoots), so a panel and the button inside it are one thing to
// delete, to duplicate and to copy. None of these commit: the caller does,
// once, because that is one undo step.
void deleteSelection(State& st)
{
	for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
		st.tree.removeSubtree(id);
	selectOnly(st, 0);
}

void duplicateSelection(State& st)
{
	std::vector<int> fresh;
	for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
		if (const UIElement* n = st.tree.find(id))
			if (const int d = duplicateSubtree(st, id, n->parentId); d != 0)
				fresh.push_back(d);
	if (!fresh.empty()) selectSet(st, fresh);
}

// One hierarchy step (Alt+arrows, the Move menu) for every root of the
// selection, the whole subtree each. Down and Out walk the roots back to
// front, so two neighbours moved together keep their order; each keeps its
// place on the canvas (uiStepElement).
bool canStepSelection(const State& st, HE::UIHierarchyStep step)
{
	for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
		if (HE::uiCanStepElement(st.tree, id, step)) return true;
	return false;
}

bool stepSelection(State& st, HE::UIHierarchyStep step)
{
	std::vector<int> roots = HE::uiSelectionRoots(st.tree, selectionIds(st));
	if (step == HE::UIHierarchyStep::Down || step == HE::UIHierarchyStep::Out)
		std::reverse(roots.begin(), roots.end());
	bool any = false;
	for (int id : roots) any |= HE::uiStepElement(st.tree, id, step);
	return any;
}

// Can every root of the selection go into `target` (0 = the canvas)?
bool canMoveSelectionInto(const State& st, int target)
{
	const std::vector<int> roots = HE::uiSelectionRoots(st.tree, selectionIds(st));
	if (roots.empty()) return false;
	for (int id : roots)
		if (!st.tree.canMoveElement(id, target)) return false;
	return true;
}

// ── Hidden / locked in the designer (State::designHidden, designLocked) ─────
// Is `id`, or anything above it, in `ids`? The eye and the padlock reach down.
bool designFlagged(const State& st, const std::vector<int>& ids, int id)
{
	if (ids.empty()) return false;
	for (int guard = 0; id != 0 && guard < 256; ++guard)
	{
		if (std::find(ids.begin(), ids.end(), id) != ids.end()) return true;
		const UIElement* e = st.tree.find(id);
		id = e ? e->parentId : 0;
	}
	return false;
}
bool designHidden(const State& st, int id) { return designFlagged(st, st.designHidden, id); }
bool designLocked(const State& st, int id) { return designFlagged(st, st.designLocked, id); }
void designToggle(std::vector<int>& ids, int id)
{
	const auto it = std::find(ids.begin(), ids.end(), id);
	if (it == ids.end()) ids.push_back(id);
	else                 ids.erase(it);
}
// Once per frame: an id the tree no longer holds must not wait for the next
// element that is given it (undo rewinds nextId).
void pruneDesignFlags(State& st)
{
	for (std::vector<int>* ids : { &st.designHidden, &st.designLocked })
		ids->erase(std::remove_if(ids->begin(), ids->end(),
			[&](int id) { return !st.tree.find(id); }), ids->end());
}

// The arrow keys: every root of the selection that places itself, by (dx, dy)
// of its own units. One placed by a layout box is skipped, as a drag skips it —
// its position is a number nothing reads — and so is a locked one. True when
// anything moved.
bool nudgeSelection(State& st, float dx, float dy)
{
	bool moved = false;
	for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
	{
		UIElement* e = st.tree.find(id);
		if (!e || designLocked(st, id)) continue;
		const UIElement* par = e->parentId != 0 ? st.tree.find(e->parentId) : nullptr;
		if (par && par->laysOutChildren()) continue;
		e->posX += dx;
		e->posY += dy;
		moved = true;
	}
	return moved;
}

// ── Clipboard ────────────────────────────────────────────────────────────────
// One per process, shared by every widget tab, so a card copied in one widget
// pastes into another — the same arrangement as HcClipboard for graph nodes.
// The payload is the clipboard document uiElementsToClipboard writes, which is
// the file's own element form, so a type added later needs nothing here.
std::string& elementClipboard()
{
	static std::string s_clip;
	return s_clip;
}
// How often the current clipboard has been pasted beside its original: the
// n-th paste lands n steps further, or every Ctrl+V after the first would put
// its copy exactly on top of the one before. Reset by the next copy.
int& elementPasteRun()
{
	static int s_run = 0;
	return s_run;
}

bool copySelection(const State& st)
{
	const std::string doc = HE::uiElementsToClipboard(st.tree, selectionIds(st));
	if (doc.empty()) return false;
	elementClipboard() = doc;
	elementPasteRun() = 0;
	return true;
}

// Where a paste lands: INTO the primary when it takes children, otherwise
// beside it, and on the canvas when nothing is selected. That is what a
// selection means to a paste — "here" — and it is the same answer the
// hierarchy gives a palette drop. Shifted by the duplicate's twenty when the
// copy lands where its original still is, so the two do not sit on top of
// each other.
bool pasteClipboard(State& st)
{
	const std::string& doc = elementClipboard();
	if (doc.empty()) return false;
	int parent = 0;
	if (const UIElement* n = st.tree.find(st.selected))
		parent = n->acceptsChildren() ? n->id : n->parentId;
	// The originals' parent, read out of the document: if the first root came
	// from this very parent, the copy is landing beside it.
	bool sameParent = false;
	{
		const nlohmann::json j = nlohmann::json::parse(doc, nullptr, false);
		if (j.is_object())
			for (const auto& o : j.value("elements", nlohmann::json::array()))
			{
				const int p = o.value("parent", 0);
				bool inDoc = false;
				for (const auto& o2 : j["elements"]) if (o2.value("id", -1) == p) { inDoc = true; break; }
				if (!inDoc) { sameParent = p == parent; break; }
			}
	}
	const float off = sameParent ? 20.0f * static_cast<float>(elementPasteRun() + 1) : 0.0f;
	const std::vector<int> fresh = HE::uiElementsFromClipboard(st.tree, doc, parent, off, off);
	if (fresh.empty()) return false;
	if (sameParent) ++elementPasteRun();
	selectSet(st, fresh);
	return true;
}

// ── Asset-slot widget: dropdown over the project's assets of a given type ─────
// A combo listing every matching asset (picked by content-relative path), with
// a "(none)" entry to clear the slot. The combo is also a drag-drop target for
// content-browser assets ("HE_ASSET_PATH"), so both workflows write the same
// content-relative path. Returns true when the path was changed.
// A material this widget may actually use: only the UI domain is drawn in
// screen space, and a Surface material on a widget is shaded by a sun that is
// not there. Anything that cannot be read (not loaded yet) stays listed rather
// than silently vanishing from the picker.
bool isUiDomainMaterial(AppContext& ctx, const std::string& relPath)
{
	if (!ctx.contentManager) return true;
	const HE::UUID id = ctx.contentManager->loadAsset(relPath);
	const MaterialAsset* m = id == HE::UUID{} ? nullptr : ctx.contentManager->getMaterial(id);
	return !m || m->domain == static_cast<uint8_t>(HE::MatDomain::UserInterface);
}

// ── One label position for the whole Details panel ──────────────────────────
// The panel used three: above the field (Name, Tab index), left of it (the
// asset slots, the anchor grid) and ImGui's own right-hand label beside every
// Drag/Combo, which in 300 px cut "Corner Radius" and "Hover Cursor" off at the
// edge (Thema 92 audit). Every row now goes the EditorWidgets::Row way: the name
// on its own line, the control at full width underneath. Checkboxes keep their
// label beside the box, which is what a checkbox looks like everywhere.
//
// This is the half of a Row for controls Row does not wrap — a combo opened by
// hand, a greyed-out value with a theme button on the name's line. The caller
// draws the control next, "##"-labelled and SetNextItemWidth(-FLT_MIN).
// scripts/editor_help_audit.py scans calls to this by name, so a label written
// here is counted like any other.
// Room a role button took at the right of the CONTROL's line, in the label
// column layout: the control after it stops short of it (detailControlWidth).
static float s_roleReserve = 0.0f;
float detailControlWidth()
{
	const float r = s_roleReserve;
	s_roleReserve = 0.0f;
	return r > 0.0f ? -r : -FLT_MIN;
}

void detailLabel(const char* label)
{
	// In the label column (the Details pane opens one) the name goes left of
	// the control, like every Row; the panel used to stack them.
	s_roleReserve = 0.0f;
	if (EditorWidgets::Row::labelCell(label))
	{
		EditorWidgets::helpForLabel(label);
		return;
	}
	const char* hash = std::strstr(label, "##");
	ImGui::TextUnformatted(label, hash);
	EditorWidgets::helpForLabel(label);
}

// A collapsible section of the Details panel. Replaces the SeparatorText rules,
// which could not be folded: a selected Image ran past the bottom of a 1600 px
// screen. ImGui keeps each header's open state per label in this window, so a
// section folded once stays folded for every element that has one — which is
// what "I never need Surface" means. The body gets its own id scope, because a
// CollapsingHeader opens none and "Width" is a row in more than one section.
struct DetailSection
{
	bool open;
	DetailSection(const char* label, bool defaultOpen)
	{
		ImGui::Spacing();
		open = ImGui::CollapsingHeader(label,
			defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
		EditorWidgets::helpForLabel(label);
		ImGui::PushID(label);
	}
	~DetailSection() { ImGui::PopID(); }
	DetailSection(const DetailSection&) = delete;
	DetailSection& operator=(const DetailSection&) = delete;
};

bool assetSlot(AppContext& ctx, const char* label, std::string& path,
               HE::AssetType wantType, const char* idSuffix,
               bool (*accept)(AppContext&, const std::string&) = nullptr)
{
	bool changed = false;
	detailLabel(label);
	const std::string shown = path.empty()
		? "(none)" : std::filesystem::path(path).stem().string();
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
	if (ImGui::BeginCombo((std::string("##combo_") + idSuffix).c_str(), shown.c_str()))
	{
		if (ImGui::Selectable("(none)", path.empty()) && !path.empty())
		{
			path.clear();
			changed = true;
		}
		for (const auto& a : HcEditorUtil::listAssets(ctx.contentManager, wantType))
		{
			// A rejected asset is still shown when it is the CURRENT value, so
			// an already-authored reference never disappears from its own slot.
			if (accept && path != a.path && !accept(ctx, a.path)) continue;
			if (ImGui::Selectable((a.label + "##" + a.path).c_str(), path == a.path))
			{
				path    = a.path;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	// The tooltip exists because the combo shows only the file STEM — the whole
	// content-relative path is what the hover is for, and paths are the longest
	// single strings this editor ever prints. A tooltip window sizes itself to its
	// widest line, so an unwrapped one turns into a ribbon stretched across the
	// display: nothing is cut off, and it looks as cheap as a sideways scrollbar.
	// The wrap column is given as an absolute x because a tooltip auto-fits its
	// width to its contents — asking it to wrap "at the window's right edge" is
	// asking the text to wrap where the text itself decided to end.
	if (ImGui::IsItemHovered() && !path.empty())
	{
		ImGui::BeginTooltip();
		{
			// The guard must pop while the tooltip is still the current window;
			// running the destructor after EndTooltip would pop the panel's stack
			// instead. Same rule at every guard in this file.
			EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
			ImGui::TextUnformatted(path.c_str());
		}
		ImGui::EndTooltip();
	}
	// Path-valued slot: the widget's own undo (committed by the caller) covers it,
	// so only the drop resolution is shared.
	if (const EditorWidgets::AssetDrop drop = EditorWidgets::acceptAssetDrop(ctx, wantType))
	{
		path    = drop.relPath;
		changed = true;
	}
	return changed;
}

// ── Hierarchy panel (recursive tree) ───────────────────────────────────────────
// Who is whose child, built once per frame. Every row used to ask
// UIWidgetTree::childrenOf, a scan of all elements plus a vector, so a page of n
// elements cost n² per frame (EDT-1802). Static so the vectors keep their
// capacity; a parent that lost its children keeps an empty entry.
//
// Ids, not pointers, as childrenOf gave: a drop or the context menu's Delete
// edits the tree in the middle of the walk. From that row on the index is stale
// and the rest of the frame asks the tree, exactly as every row used to.
struct HierarchyIndex
{
	std::unordered_map<int, std::vector<int>> children;   // parentId → child ids, tree order
	std::unordered_map<int, UIElement*>       byId;

	void rebuild(const HE::UIWidgetTree& tree)
	{
		for (auto& [parent, kids] : children) kids.clear();
		byId.clear();
		for (const auto& e : tree.elements)
		{
			children[e->parentId].push_back(e->id);
			byId[e->id] = e.get();
		}
	}
	const std::vector<int>& of(int parentId) const
	{
		static const std::vector<int> kNone;
		const auto it = children.find(parentId);
		return it == children.end() ? kNone : it->second;
	}
	UIElement* find(int id) const
	{
		const auto it = byId.find(id);
		return it == byId.end() ? nullptr : it->second;
	}
};

// ── Rows scrolled out of the column are not submitted ─────────────────────────
// The Outliner's scheme (OutlinerPanel.cpp, "Rows scrolled out of the panel"): a
// row outside the column only answers whether it is open, under the id its
// TreeNodeEx would have used, pushes that id when it is, and adds its height to a
// run laid out as one Dummy before the next row that shows. Folds and the ids of
// the rows below are therefore the same as with every row drawn. The height is
// measured off two consecutive drawn rows; until then everything is drawn.
// While a drag is in the air every row is drawn: the source row has to keep
// submitting its drag source, wherever it has scrolled to.
bool  s_hierarchyClipping = true;
float s_hierarchyRowStep  = 0.0f;
int   s_hierarchyRowsDrawn = 0;

struct HierarchyClip
{
	float top = 0.0f, bottom = 0.0f;   // the column's visible band, screen y
	float step = 0.0f;                 // row height incl. spacing; 0 = draw every row
	float skipped = 0.0f;              // clipped rows not laid out yet
	float measureFrom = -1.0f;         // where the last drawn row started

	// The clipped run as one Dummy: a Dummy adds the item spacing itself.
	void flush()
	{
		if (skipped <= 0.0f) return;
		ImGui::Dummy(ImVec2(1.0f, std::max(0.0f, skipped - ImGui::GetStyle().ItemSpacing.y)));
		skipped = 0.0f;
	}
};

// The row's label, which is also its id ("Name##hn<id>"; the widget designer's UI
// test derives row ids from it). One buffer, so a row costs no allocation.
const char* hierarchyLabel(const UIElement& n)
{
	static std::string s_label;
	if (n.name.empty()) s_label.assign(n.typeName());
	else                s_label.assign(n.name);
	char id[24];
	std::snprintf(id, sizeof(id), "##hn%d", n.id);
	s_label += id;
	return s_label.c_str();
}

// ── The element menu ─────────────────────────────────────────────────────────
// What a right click on a hierarchy row and on the canvas both open, between
// the caller's BeginPopup and EndPopup. Everything means the whole selection
// (its roots); Change Type means the primary, the one Details shows.
// `structureEdit` is set when the tree changed: the caller commits, once.
// ── Move To ──────────────────────────────────────────────────────────────────
// Every element the selection could hang into, as the hierarchy shows them
// (indented, tree order), with a search box that has the keyboard when it
// opens: Ctrl+Shift+M, type a few letters, Enter. The whole subtree moves and
// keeps its place on the canvas; one undo step.
void drawMoveToPopup(State& st, AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("UI Hierarchy");
	if (st.openMoveTo)
	{
		st.openMoveTo = false;
		st.moveToFilter.clear();
		ImGui::OpenPopup("##uiw_moveto");
	}
	ImGui::SetNextWindowSizeConstraints(ImVec2(260.0f, 0.0f), ImVec2(420.0f, 480.0f));
	if (!ImGui::BeginPopup("##uiw_moveto")) return;
	ImGui::TextDisabled("Move the selection into");
	if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
	ImGui::SetNextItemWidth(-1.0f);
	const bool enter = ImGui::InputTextWithHint("##moveto_find", "Search", &st.moveToFilter,
	                                            ImGuiInputTextFlags_EnterReturnsTrue);
	EditorWidgets::helpForKey("ui.hierarchy-moveto");
	std::string needle = st.moveToFilter;
	for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

	// Depth-first, the hierarchy's own order.
	std::vector<std::pair<int, int>> rows;   // (id, depth); id 0 = the canvas
	rows.push_back({ 0, 0 });
	std::vector<std::pair<int, int>> stack;
	const std::vector<int> roots0 = st.tree.childrenOf(0);
	for (auto it = roots0.rbegin(); it != roots0.rend(); ++it) stack.push_back({ *it, 1 });
	while (!stack.empty())
	{
		const auto [id, depth] = stack.back();
		stack.pop_back();
		rows.push_back({ id, depth });
		const std::vector<int> kids = st.tree.childrenOf(id);
		for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back({ *it, depth + 1 });
	}
	int chosen = -1, firstHit = -1;
	ImGui::BeginChild("##moveto_list", ImVec2(0.0f, 300.0f), ImGuiChildFlags_None);
	for (const auto& [id, depth] : rows)
	{
		const UIElement* e = id != 0 ? st.tree.find(id) : nullptr;
		if (id != 0 && !e) continue;
		std::string label = e ? (e->name.empty() ? std::string(e->typeName()) : e->name)
		                      : std::string("Canvas");
		if (!needle.empty())
		{
			std::string hay = label + " " + (e ? e->typeName() : "");
			for (char& c : hay) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			if (hay.find(needle) == std::string::npos) continue;
		}
		const bool ok = canMoveSelectionInto(st, id);
		if (ok && firstHit < 0) firstHit = id;
		if (needle.empty()) ImGui::Indent(static_cast<float>(depth) * 12.0f + 0.001f);
		ImGui::BeginDisabled(!ok);
		char buf[16]; std::snprintf(buf, sizeof buf, "##mt%d", id);
		if (ImGui::Selectable((label + (e ? std::string("  (") + e->typeName() + ")" : "") + buf).c_str(), false))
			chosen = id;
		ImGui::EndDisabled();
		if (needle.empty()) ImGui::Unindent(static_cast<float>(depth) * 12.0f + 0.001f);
	}
	ImGui::EndChild();
	if (enter && chosen < 0) chosen = firstHit;
	if (chosen >= 0)
	{
		bool any = false;
		for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
			any |= HE::uiMoveElementKeepingRect(st.tree, id, chosen, 0);
		if (any) commitEdit(st, ctx);
		ImGui::CloseCurrentPopup();
	}
	if (ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
}

void drawElementMenu(State& st, bool& structureEdit)
{
	HE::Ed::Help::Scope helpScope("UI Hierarchy");
	const bool any = st.selected != 0;
	// An embedded widget is edited where it lives, in a tab of its own.
	if (const UIElement* ref = any ? st.tree.find(st.selected) : nullptr;
	    ref && ref->type() == UIWidgetType::WidgetRef)
	{
		const std::string path = ref->getProp("Widget").s;
		if (EditorWidgets::menuItem("Open Widget", nullptr, false, !path.empty())) g_openRequest = path;
		ImGui::Separator();
	}
	if (EditorWidgets::menuItem("Copy", nullptr, false, any)) copySelection(st);
	if (EditorWidgets::menuItem("Cut", nullptr, false, any))
	{
		if (copySelection(st)) { deleteSelection(st); structureEdit = true; }
	}
	if (EditorWidgets::menuItem("Paste", nullptr, false, !elementClipboard().empty()))
	{
		if (pasteClipboard(st)) structureEdit = true;
	}
	ImGui::Separator();
	if (EditorWidgets::menuItem("Duplicate", nullptr, false, any))
	{
		duplicateSelection(st);
		structureEdit = true;
	}
	// Into a new container that takes their place. Only among siblings: what
	// "the place of" two elements under two parents is, nobody can say.
	bool siblings = any;
	if (any)
	{
		const std::vector<int> roots = HE::uiSelectionRoots(st.tree, selectionIds(st));
		const UIElement* first = roots.empty() ? nullptr : st.tree.find(roots.front());
		for (int id : roots)
			if (const UIElement* e = st.tree.find(id); !first || !e || e->parentId != first->parentId)
				siblings = false;
	}
	const bool wrapOpen = ImGui::BeginMenu("Wrap In", siblings);
	EditorWidgets::helpForLabel("Wrap In");
	if (wrapOpen)
	{
		static constexpr UIWidgetType kContainers[] = {
			UIWidgetType::Panel, UIWidgetType::VerticalBox, UIWidgetType::HorizontalBox,
			UIWidgetType::WrapBox, UIWidgetType::Grid, UIWidgetType::ScrollBox, UIWidgetType::Button,
		};
		for (UIWidgetType t : kContainers)
			if (ImGui::MenuItem(HE::uiWidgetTypeName(t)))
				// The authored canvas, not a preview screen: the numbers written
				// are the document's.
				if (const int wrap = HE::uiWrapElements(st.tree, selectionIds(st), t); wrap != 0)
				{
					selectOnly(st, wrap);
					structureEdit = true;
				}
		ImGui::EndMenu();
	}
	const UIElement* primary = any ? st.tree.find(st.selected) : nullptr;
	const bool typeOpen = ImGui::BeginMenu("Change Type",
		primary && primary->type() != UIWidgetType::WidgetRef);
	EditorWidgets::helpForLabel("Change Type");
	if (typeOpen)
	{
		const UIWidgetType was = primary->type();   // `primary` dies with the change
		for (int t = 0; t < static_cast<int>(UIWidgetType::COUNT); ++t)
		{
			const UIWidgetType type = static_cast<UIWidgetType>(t);
			if (type == UIWidgetType::WidgetRef || type == was) continue;
			if (ImGui::MenuItem(HE::uiWidgetTypeName(type), nullptr, false,
			                    HE::uiCanChangeElementType(st.tree, st.selected, type)))
				if (HE::uiChangeElementType(st.tree, st.selected, type)) structureEdit = true;
		}
		ImGui::EndMenu();
	}
	// The whole subtree, one step through the hierarchy or anywhere at all.
	// Every one keeps the element where it stands on the canvas.
	const bool moveOpen = ImGui::BeginMenu("Move", any);
	EditorWidgets::helpForLabel("Move");
	if (moveOpen)
	{
		using Step = HE::UIHierarchyStep;
		static constexpr struct { const char* label; const char* keys; Step step; } kSteps[] = {
			{ "Move Up",       "Alt+Up",    Step::Up },
			{ "Move Down",     "Alt+Down",  Step::Down },
			{ "Out of Parent", "Alt+Left",  Step::Out },
			{ "Into Previous", "Alt+Right", Step::In },
		};
		for (const auto& k : kSteps)
			if (EditorWidgets::menuItem(k.label, k.keys, false, canStepSelection(st, k.step)))
				if (stepSelection(st, k.step)) structureEdit = true;
		if (EditorWidgets::menuItem("Move To...", "Ctrl+Shift+M"))
			st.openMoveTo = true;
		ImGui::EndMenu();
	}
	ImGui::Separator();
	// The eye and the padlock of the rows, for the whole selection at once:
	// every member takes the state the primary is switched to.
	const auto flagItem = [&](const char* label, std::vector<int>& ids)
	{
		const bool on = any && std::find(ids.begin(), ids.end(), st.selected) != ids.end();
		if (!EditorWidgets::menuItem(label, nullptr, on, any)) return;
		for (int id : selectionIds(st))
			if ((std::find(ids.begin(), ids.end(), id) != ids.end()) == on) designToggle(ids, id);
	};
	flagItem("Hidden In Designer", st.designHidden);
	flagItem("Locked In Designer", st.designLocked);
	ImGui::Separator();
	if (EditorWidgets::dangerMenuItem("Delete", any))
	{
		deleteSelection(st);
		structureEdit = true;
	}
}

// The eye and the padlock at the right edge of a hierarchy row, over the row
// (the Outliner's scheme: items of their own, so a click on one is not a click
// on the row). An open eye and an open padlock only show while the pointer is
// on the row (`hot`); a hidden or locked element keeps its mark, in the accent.
// One a parent hides or locks shows the mark dimmed: the switch is up there.
void drawHierarchyRowIcons(State& st, int id, const ImVec2& rowMin, const ImVec2& rowMax, bool hot)
{
	const float rowH = rowMax.y - rowMin.y;
	const float sz = std::floor(rowH * 0.9f);   // a tree row is barely a line high
	const float y  = std::floor(rowMin.y + (rowH - sz) * 0.5f);
	const ImVec2 lockMin(rowMax.x - 4.0f - sz, y);
	const ImVec2 eyeMin(lockMin.x - 3.0f - sz, y);
	ImGuiWindow* win = ImGui::GetCurrentWindow();
	ImDrawList* dl = win->DrawList;
	ImGui::PushID(id);
	const auto icon = [&](const char* idStr, const ImVec2& mn, std::vector<int>& ids, bool up,
	                      const char* helpKey, bool eye)
	{
		const bool own = std::find(ids.begin(), ids.end(), id) != ids.end();
		const ImRect bb(mn, ImVec2(mn.x + sz, mn.y + sz));
		const ImGuiID iid = win->GetID(idStr);
		if (!ImGui::ItemAdd(bb, iid)) return;
		bool hovered = false, held = false;
		const bool pressed = ImGui::ButtonBehavior(bb, iid, &hovered, &held);
		if (own || up || hot || hovered)
		{
			const ImU32 col = hovered ? ImGui::GetColorU32(HE::Ed::Theme::AccentBright)
			                : own     ? ImGui::GetColorU32(HE::Ed::Theme::Accent)
			                          : ImGui::GetColorU32(HE::Ed::Theme::alpha(
			                                ImGui::GetStyleColorVec4(ImGuiCol_Text), up ? 0.45f : 0.35f));
			if (eye) EditorWidgets::drawEye(dl, bb.Min, sz, col, !(own || up));
			else     EditorWidgets::drawPadlock(dl, bb.Min, sz, col, own || up);
		}
		EditorWidgets::helpForKey(helpKey);
		if (pressed) designToggle(ids, id);
	};
	icon("##eye",  eyeMin,  st.designHidden, designHidden(st, id), "ui.designer-hide", true);
	icon("##lock", lockMin, st.designLocked, designLocked(st, id), "ui.designer-lock", false);
	ImGui::PopID();
}

// Does the hierarchy's search box keep this element? Name or type, any case.
bool hierarchyMatches(const UIElement& e, const std::string& needleLower)
{
	const auto has = [&](std::string s)
	{
		for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		return s.find(needleLower) != std::string::npos;
	};
	return has(e.name) || has(e.typeName());
}

void drawHierarchyNode(State& st, AppContext& ctx, int nodeId, const HierarchyIndex& index,
                       HierarchyClip& clip, bool& structureEdit)
{
	// structureEdit: this frame already changed the tree (see HierarchyIndex).
	UIElement* n = structureEdit ? st.tree.find(nodeId) : index.find(nodeId);
	if (!n) return;
	std::vector<int> fresh;
	if (structureEdit) fresh = st.tree.childrenOf(nodeId);
	const std::vector<int>& children = structureEdit ? fresh : index.of(nodeId);

	const float cursorY = ImGui::GetCursorScreenPos().y;
	if (clip.measureFrom >= 0.0f && clip.skipped == 0.0f && cursorY > clip.measureFrom)
		s_hierarchyRowStep = cursorY - clip.measureFrom;
	clip.measureFrom = -1.0f;
	const float rowTop = cursorY + clip.skipped;
	if (clip.step > 0.0f && (rowTop + clip.step < clip.top || rowTop > clip.bottom))
	{
		clip.skipped += clip.step;
		if (children.empty()) return;
		// DefaultOpen: a row nobody has folded yet is open.
		const ImGuiID id = ImGui::GetID(hierarchyLabel(*n));
		if (ImGui::GetStateStorage()->GetInt(id, 1) == 0) return;
		ImGui::TreePushOverrideID(id);
		for (int c : children)
			drawHierarchyNode(st, ctx, c, index, clip, structureEdit);
		ImGui::TreePop();
		return;
	}
	clip.flush();
	clip.measureFrom = ImGui::GetCursorScreenPos().y;
	++s_hierarchyRowsDrawn;

	// AllowOverlap: the eye and the padlock sit ON the row (drawHierarchyRowIcons).
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
	                           ImGuiTreeNodeFlags_SpanAvailWidth |
	                           ImGuiTreeNodeFlags_AllowOverlap |
	                           ImGuiTreeNodeFlags_DefaultOpen;
	if (children.empty())      flags |= ImGuiTreeNodeFlags_Leaf;
	if (isSelected(st, nodeId)) flags |= ImGuiTreeNodeFlags_Selected;

	const bool open = ImGui::TreeNodeEx(hierarchyLabel(*n), flags);
	const bool rowHot = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
	// The row's box, taken while the tree node is still the last item: the three
	// drop zones below are read out of it, and BeginDragDropSource submits no
	// item of its own but the payload accept blocks do their own bookkeeping.
	const ImVec2 rowMin = ImGui::GetItemRectMin();
	const ImVec2 rowMax = ImGui::GetItemRectMax();
	// Shift adds to or takes from the selection; a plain click is the
	// selection. Shift and not Ctrl, because on the Mac ImGui's Ctrl is the
	// command key and Ctrl+click is a right click there.
	if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
	{
		if (ImGui::GetIO().KeyShift) selectToggle(st, nodeId);
		else                         selectOnly(st, nodeId);
	}

	// Drag source: reparent by dropping onto another node (or the canvas root).
	if (ImGui::BeginDragDropSource())
	{
		ImGui::SetDragDropPayload("HE_UIWIDGET_NODE", &nodeId, sizeof(int));
		ImGui::TextUnformatted(elementName(*n).c_str());
		ImGui::EndDragDropSource();
	}
	if (ImGui::BeginDragDropTarget())
	{
		// ── Three zones per row, not one ─────────────────────────────────────
		// Onto the middle of a container still means "inside it"; the top and
		// bottom edges mean "in front of this row" and "behind it", which is
		// what puts a Spacer BETWEEN two children of a Vertical Box instead of
		// only ever at the end. A leaf has no inside, so its middle falls to
		// whichever edge is nearer — today a drop on a leaf does nothing at all.
		//
		// AcceptBeforeDelivery is what makes the zone known while the drag is
		// still in the air, which is what the insertion marker is drawn from;
		// AcceptNoDrawDefaultRect because a box around the row would say
		// "inside" for all three of them. Applied only on IsDelivery().
		if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_NODE",
				ImGuiDragDropFlags_AcceptBeforeDelivery |
				ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
		{
			const int dragged = *static_cast<const int*>(p->Data);
			const float h   = rowMax.y - rowMin.y;
			const float rel = h > 0.0f ? (ImGui::GetMousePos().y - rowMin.y) / h : 0.5f;
			// Containers take children (see UIElement::acceptsChildren) — a
			// Panel, a layout box, and a Button, whose caption and icon ARE
			// children — and get the wide middle. Every other element can
			// hold children too (refusesChildren); its middle is narrower,
			// so that "between two leaves" stays easy to hit.
			const bool container = n->acceptsChildren();
			const bool holds = !n->refusesChildren();
			const bool before = container ? rel < 0.30f : holds ? rel < 0.35f : rel < 0.50f;
			const bool after  = container ? rel > 0.70f : holds ? rel > 0.65f : !before;

			int targetParent = nodeId;   // "into"
			int beforeSibling = 0;
			if (before || after)
			{
				targetParent = n->parentId;
				beforeSibling = nodeId;
				if (after)
				{
					// "after this row" is "in front of the row after it", or the
					// end when there is none — moveElement speaks only of what
					// comes NEXT, because an index means something else the
					// moment the dragged element leaves the vector.
					beforeSibling = 0;
					const auto sibs = st.tree.childrenOf(n->parentId);
					for (std::size_t i = 0; i + 1 < sibs.size(); ++i)
						if (sibs[i] == nodeId) { beforeSibling = sibs[i + 1]; break; }
				}
			}
			// Dropping something in front of or behind itself is a gesture that
			// asks for nothing; without this, "after A" while dragging the row
			// that already follows A would read as "before A's next sibling",
			// which is the dragged element, which moveElement reads as the end.
			const bool noop = dragged == nodeId || (beforeSibling == dragged && dragged != 0);
			if (!noop && st.tree.canMoveElement(dragged, targetParent))
			{
				// The marker: a line along the edge it would land at, at this
				// row's indent so that "in front of the first child" does not
				// look like "behind the box".
				ImDrawList* dl = ImGui::GetWindowDrawList();
				const ImU32 col = ImGui::GetColorU32(ImGuiCol_DragDropTarget);
				if (before || after)
				{
					const float y = before ? rowMin.y : rowMax.y;
					dl->AddLine(ImVec2(rowMin.x, y), ImVec2(rowMax.x, y), col, 2.0f);
				}
				else
					dl->AddRect(rowMin, rowMax, col, 0.0f, 0, 2.0f);

				// The whole subtree goes, and it stays where it was on the
				// canvas: anchor kept, position and size re-expressed in the
				// new parent (a box places it, of course).
				if (p->IsDelivery() &&
				    HE::uiMoveElementKeepingRect(st.tree, dragged, targetParent, beforeSibling))
					structureEdit = true;
			}
		}
		if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_NEW"))
		{
			const int t = *static_cast<const int*>(p->Data);
			// New elements nest inside a container; otherwise share the
			// target's parent.
			const int parent = n->acceptsChildren() ? nodeId : n->parentId;
			st.selected = addElementAt(st, static_cast<UIWidgetType>(t), parent, nullptr);
			structureEdit = true;
		}
		// …and one of the project's own widgets, embedded as a WidgetRef.
		if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_REF"))
		{
			const int parent = n->acceptsChildren() ? nodeId : n->parentId;
			st.selected = addWidgetRefAt(st, ctx,static_cast<const char*>(p->Data), parent, nullptr);
			structureEdit = true;
		}
		ImGui::EndDragDropTarget();
	}

	// Context menu: copy / cut / paste / duplicate / delete. On a row that is
	// part of the selection the menu means the WHOLE selection — that is what
	// right-clicking one of several highlighted rows means everywhere else —
	// and on any other row it means that row alone.
	char ctxId[24];
	std::snprintf(ctxId, sizeof(ctxId), "##hctx%d", nodeId);
	if (ImGui::BeginPopupContextItem(ctxId))
	{
		if (!isSelected(st, nodeId)) selectOnly(st, nodeId);
		drawElementMenu(st, structureEdit);
		ImGui::EndPopup();
	}
	// Last: the drag source, the drop target and the menu above all hang on
	// the tree node as the last item.
	drawHierarchyRowIcons(st, nodeId, rowMin, rowMax, rowHot);

	if (open)
	{
		for (int c : children)
			drawHierarchyNode(st, ctx, c, index, clip, structureEdit);
		ImGui::TreePop();
	}
}

// ── Text alignment: nine positions, drawn as nine ───────────────────────────
// The first property that could not be a generic UIPropDesc row. "Align H" and
// "Align V" are two ints, but what the author is choosing is ONE thing: where in
// its box the text sits. Two number fields would make them type 0..2 twice and
// work out in their head which is which, so they get the same 3×3 grid the
// anchor picker uses — deliberately, because it is the same kind of question one
// level further in (the anchor places the ELEMENT in its parent, this places the
// GLYPHS in the element).
//
// And because the two ARE that similar, they must not LOOK alike: the anchor
// grid is 4×4 amber dots and bars, this one is 3×3 and draws stacked text lines
// in a cool grey. Two identical grids in one panel is a control the author
// reaches for by position and gets wrong — which is exactly what happened.
// The marker in a cell: two stacked lines — a paragraph seen from far away —
// ragged on the side the text hangs off, sitting in that third of the box.
void textAlignMark(const ImVec2& mn, const ImVec2& mx, int col, int row, bool active)
{
	const float pad = 5.0f;
	const ImVec2 in0(mn.x + pad, mn.y + pad), in1(mx.x - pad, mx.y - pad);
	const float w = in1.x - in0.x, h = in1.y - in0.y;
	const float gap = 3.0f;
	// Block of two lines, placed top / middle / bottom.
	const float top = in0.y + (row == 0 ? 0.0f : row == 1 ? (h - gap) * 0.5f : h - gap);
	const ImU32 markCol = IM_COL32(205, 210, 225, active ? 255 : 150);
	const float len[2] = { w, w * 0.62f };   // long line, short line
	for (int i = 0; i < 2; ++i)
	{
		const float slack = w - len[i];
		const float x = in0.x + (col == 0 ? 0.0f : col == 1 ? slack * 0.5f : slack);
		const float y = top + static_cast<float>(i) * gap;
		ImGui::GetWindowDrawList()->AddLine(ImVec2(x, y), ImVec2(x + len[i], y), markCol, 1.6f);
	}
}

// The same question for a control whose text has no box of its own to sit high
// or low in (UIElement::textAlign): the grid's middle row alone, so the two
// read as one control. No cell lit is Default — what that control has always
// done — and a click on the lit cell goes back to it.
void drawTextAlignRow(UIElement& e, bool& edit, bool& committed)
{
	ImGui::TextUnformatted("Text Align");
	ImGui::BeginGroup();
	for (int col = 0; col < 3; ++col)
	{
		if (col > 0) ImGui::SameLine();
		const bool active = e.textAlign == col;
		if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
		char id[16]; std::snprintf(id, sizeof id, "##tar%d", col);
		if (ImGui::Button(id, ImVec2(22.0f, 22.0f)))
		{ e.textAlign = active ? -1 : col; edit = committed = true; }
		if (active) ImGui::PopStyleColor();
		textAlignMark(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), col, 1, active);
	}
	ImGui::EndGroup();
	EditorWidgets::helpForLabel("Text Align");
}

void drawTextAlignGrid(UIElement& e, bool& edit, bool& committed)
{
	const int curH = e.getProp("Align H").i;
	const int curV = e.getProp("Align V").i;

	// Name above the grid, like every other row of the panel.
	ImGui::TextUnformatted("Text Align");
	ImGui::BeginGroup();
	{
		const float cell = 22.0f;
		for (int row = 0; row < 3; ++row)
		{
			for (int col = 0; col < 3; ++col)
			{
				if (col > 0) ImGui::SameLine();
				const bool active = curH == col && curV == row;
				if (active) ImGui::PushStyleColor(ImGuiCol_Button,
					ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
				char id[16]; std::snprintf(id, sizeof id, "##ta%d", row * 3 + col);
				if (ImGui::Button(id, ImVec2(cell, cell)))
				{
					e.setProp("Align H", UIPropValue::ofInt(col));
					e.setProp("Align V", UIPropValue::ofInt(row));
					edit = committed = true;
				}
				if (active) ImGui::PopStyleColor();

				textAlignMark(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), col, row, active);
			}
		}
	}
	ImGui::EndGroup();
	EditorWidgets::helpForLabel("Text Align");
}

// ── "Where does this colour come from?" ──────────────────────────────────────
// A small button on every colour row, at the right end of the line that carries
// the row's name: unbound it says "Literal", bound it
// names the theme role, and the swatch beside it goes read-only because the
// theme owns that value now (docs/he-apps-plan.md D1).
//
// Drawn HERE, next to every colour, rather than as a separate list of bindings
// somewhere else: the question "is this colour mine or the theme's" is about
// THIS row, and an author who has to look in a second place to answer it will
// not use the theme at all.
// Which vocabulary a property may bind to. The property decides, never the name:
// the size steps and the text levels both contain "Small", and only the thing it
// sits on says which one is meant (see uiApplyTheme).
// NoRole is the fourth case and it is not a vocabulary: it is a number a style
// may decide although nothing in the role vocabularies can name it (a slider's
// minimum, a box's spacing). Such a row still needs the button — otherwise it is
// simply greyed out with nothing to click and no way back, which is the "why can
// I not press this" the help rules exist for.
enum class ThemeBindKind { Color, TextLevel, SizeStep, NoRole };

void drawThemeRoleButton(UIElement& e, const std::string& prop, bool& committed,
                         ThemeBindKind kind = ThemeBindKind::Color)
{
	// Its own scope — a helper that borrows the caller's is filed under whichever
	// function happens to sit above it in this file. Same lesson as
	// drawSurfaceStyle.
	HE::Ed::Help::Scope helpScope("UI Widget");
	const std::string bound = e.themeRoleFor(prop);
	// Is this one of the values the element's STYLE decides? Three states share
	// the "not bound to a role" case now, and telling them apart is the whole
	// job of this button: typed here, decided by the style, or locked against
	// the theme on purpose.
	const bool locked = bound == HE::kUIThemeLiteral;
	bool styled = false;
	if (bound.empty() && g_previewTheme)
		for (const std::string& p : HE::uiThemeDecidedProps(e, *g_previewTheme))
			if (p == prop) { styled = true; break; }

	const char* label = locked ? "Locked" : bound.empty() ? (styled ? "Style" : "Literal")
	                                                      : bound.c_str();
	// On the NAME's line, flush right — called between detailLabel and the
	// control. The control underneath takes the whole width, so a button after
	// it would land past the panel's edge.
	// In the label column the name has no line of its own: the button sits at
	// the right end of the control's line instead, and the control after it
	// is narrowed by its width (detailControlWidth).
	const bool  inlineRow = EditorWidgets::Row::inlineActive();
	const float ctrlX     = ImGui::GetCursorPosX();
	const float btnW      = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
	if (!inlineRow) ImGui::SameLine();
	{
		const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - btnW;
		if (x > ImGui::GetCursorPosX()) ImGui::SetCursorPosX(x);
	}
	if (inlineRow)
	{
		// A SmallButton is shorter than a frame: centred on the control's line.
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().FramePadding.y);
	}
	ImGui::PushID((prop + "##role").c_str());
	if (ImGui::SmallButton(label)) ImGui::OpenPopup("##rolepick");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip(
			locked ? "This value is held against the theme: no role and no style\n"
			         "may write it. That is what a component parameter sets."
			: styled ? "This value comes from the theme's style for this element.\n"
			           "Editing it here would be overwritten the next time the\n"
			           "theme or the mode changes."
			: bound.empty()
				? "This value is typed in here. Pick a theme entry instead and every\n"
				  "element bound to it changes together — including light/dark."
				: "This value comes from the theme. Editing it here would be\n"
				  "overwritten the next time the theme or the mode changes.");
	if (ImGui::BeginPopup("##rolepick"))
	{
		if (ImGui::Selectable("Literal (type it here)", bound.empty()))
		{ e.setThemeRole(prop, ""); committed = true; }
		if (ImGui::Selectable("Locked (keep this value)", locked))
		{ e.setThemeRole(prop, HE::kUIThemeLiteral); committed = true; }
		if (kind != ThemeBindKind::NoRole) ImGui::Separator();
		const int n = kind == ThemeBindKind::NoRole
			? 0
			: kind == ThemeBindKind::Color
			? static_cast<int>(HE::UIThemeRole::COUNT)
			: kind == ThemeBindKind::TextLevel
				? static_cast<int>(HE::UIThemeTextLevel::COUNT)
				: static_cast<int>(HE::UIThemeSize::COUNT);
		for (int i = 0; i < n; ++i)
		{
			const char* name =
				kind == ThemeBindKind::Color
					? HE::uiThemeRoleName(static_cast<HE::UIThemeRole>(i))
					: kind == ThemeBindKind::TextLevel
						? HE::uiThemeTextLevelName(static_cast<HE::UIThemeTextLevel>(i))
						: HE::uiThemeSizeName(static_cast<HE::UIThemeSize>(i));
			if (ImGui::Selectable(name, bound == name))
			{ e.setThemeRole(prop, name); committed = true; }
		}
		ImGui::EndPopup();
	}
	ImGui::PopID();
	if (inlineRow)
	{
		ImGui::SameLine();
		ImGui::SetCursorPosX(ctrlX);
		s_roleReserve = btnW + ImGui::GetStyle().ItemSpacing.x;
	}
}

// A colour the theme may decide: the name with its role button on one line, the
// swatch underneath, greyed while the theme holds it. The shape all four colour
// rows of the Surface section had written out by hand. The label comes first so
// scripts/editor_help_audit.py can read it like any other row's.
void drawBoundColor(const char* label, UIElement& n, glm::vec4& c, bool& edit, bool& committed)
{
	// Stacked even in the label column: four channel fields and a swatch
	// need the pane's whole width, which a 300 px pane has only once.
	EditorWidgets::Row::StackedLabels stacked;
	detailLabel(label);
	drawThemeRoleButton(n, label, committed);
	ImGui::BeginDisabled(themeDecides(n, label));
	ImGui::SetNextItemWidth(detailControlWidth());
	edit |= ImGui::ColorEdit4((std::string("##") + label).c_str(), &c.r);
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	ImGui::EndDisabled();
	EditorWidgets::helpForLabel(label);
}

// ── The material's parameters, for this element ──────────────────────────────
// One row per parameter the element's material exposes, showing the material's
// own value until it is changed here. A changed value is the ELEMENT's
// (UIElement::materialParams): saved with the widget and applied when the
// widget is created, so a fixed value needs no Set Material Param in a graph
// and the material asset itself is not touched.
void drawMaterialParams(const AppContext& ctx, UIElement& n, bool& edit, bool& committed)
{
	HE::Ed::Help::Scope helpScope("UI Widget");
	if (n.material.empty() || !ctx.contentManager) return;
	const MaterialAsset* mat = ctx.contentManager->getMaterial(ctx.contentManager->loadAsset(n.material));
	if (!mat || mat->graphParamNames.empty()) return;

	EditorWidgets::subHeading("Parameters (this element)");
	int resetAt = -1;   // erased after the loop: the rows index into the list
	for (size_t i = 0; i < mat->graphParamNames.size(); ++i)
	{
		const std::string& nm = mat->graphParamNames[i];
		if (nm.empty()) continue;
		const HE::MatParamKind kind = i < mat->graphParamTypes.size()
			? static_cast<HE::MatParamKind>(mat->graphParamTypes[i]) : HE::MatParamKind::Float;
		int own = -1;
		for (size_t j = 0; j < n.materialParams.size(); ++j)
			if (n.materialParams[j].name == nm) { own = static_cast<int>(j); break; }
		float val[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		for (int k = 0; k < 4; ++k)
			val[k] = own >= 0 ? n.materialParams[static_cast<size_t>(own)].value[k]
			       : (i * 4 + static_cast<size_t>(k) < mat->shaderParamData.size()
			              ? mat->shaderParamData[i * 4 + static_cast<size_t>(k)] : 0.0f);
		// The range the graph gave the parameter: a slider where it has one.
		const float lo = i * 2 + 1 < mat->graphParamMinMax.size() ? mat->graphParamMinMax[i * 2] : 0.0f;
		const float hi = i * 2 + 1 < mat->graphParamMinMax.size() ? mat->graphParamMinMax[i * 2 + 1] : 0.0f;

		ImGui::PushID(static_cast<int>(i));
		bool changed = false;
		switch (kind)
		{
		case HE::MatParamKind::Color: changed = EditorWidgets::Row::colorEdit4(nm.c_str(), val); break;
		case HE::MatParamKind::Vec2:  changed = EditorWidgets::Row::dragFloat2(nm.c_str(), val, 0.01f); break;
		case HE::MatParamKind::Vec4:  changed = EditorWidgets::Row::dragFloat4(nm.c_str(), val, 0.01f); break;
		case HE::MatParamKind::Bool:
		{
			bool b = val[0] > 0.5f;
			if (EditorWidgets::checkbox(nm.c_str(), &b)) { val[0] = b ? 1.0f : 0.0f; changed = committed = true; }
			break;
		}
		default:
			changed = lo < hi ? EditorWidgets::Row::sliderFloat(nm.c_str(), val, lo, hi)
			                  : EditorWidgets::Row::dragFloat(nm.c_str(), val, 0.01f);
			break;
		}
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		if (i < mat->graphParamTooltips.size() && !mat->graphParamTooltips[i].empty() &&
		    ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
			ImGui::SetTooltip("%s", mat->graphParamTooltips[i].c_str());
		if (changed)
		{
			if (own < 0)
			{
				n.materialParams.push_back({ nm, {} });
				own = static_cast<int>(n.materialParams.size()) - 1;
			}
			std::copy(val, val + 4, n.materialParams[static_cast<size_t>(own)].value);
			edit = true;
		}
		// Only on a row that IS the element's: the way back to the material's value.
		else if (own >= 0 && EditorWidgets::smallButton("Use Material's Value")) resetAt = own;
		ImGui::PopID();
	}
	if (resetAt >= 0)
	{
		n.materialParams.erase(n.materialParams.begin() + resetAt);
		committed = true;
	}
}

// ── Surface style ("Schicht 0", docs/he-apps-plan.md D5) ─────────────────────
// Rounding, border and gradient live on the BASE, not in any type's property
// table, so the generic loop below never saw them and until now they could only
// be set from a graph. This is their editor.
//
// The four radii are the reason this is handwritten. One number is what almost
// every element wants, four is what a tab or a chat bubble needs, and two
// separate controls for one idea is how an author ends up with a rounding they
// cannot explain. So: one field while the corners agree, a 2×2 grid laid out
// like the box itself once they do not, and one checkbox between the two.
void drawSurfaceStyle(State& st, UIElement& n, bool& edit, bool& committed)
{
	// Its own scope, though the only caller already pushes the same one: a
	// helper that names its scope is a helper the audit can place, and one that
	// borrows the caller's is filed under whichever function happens to sit
	// above it in this file.
	HE::Ed::Help::Scope helpScope("UI Widget");
	// The heading is the caller's: a folding section of the Details panel.

	// Expanded either because the author asked, or because the values ALREADY
	// differ — collapsing that into one field would silently throw three of
	// them away.
	// A corner is never rounder than half the element's shorter side (the
	// renderer clamps it there), so the fields stop there too: past it the
	// number grew and nothing on screen did. The drag covers that range in
	// about two hundred pixels of travel, whatever the element's size.
	const HE::UIWidgetRect surfaceRect = HE::uiElementRect(st.tree, n);
	const float radiusCap   = std::max(0.0f, std::min(surfaceRect.w, surfaceRect.h) * 0.5f);
	const float radiusSpeed = std::max(0.05f, radiusCap / 200.0f);

	const bool differ = !n.uniformCornerRadius();
	bool perCorner = differ || st.cornerPerSide;
	if (EditorWidgets::checkbox("Per Corner", &perCorner))
	{
		st.cornerPerSide = perCorner;
		// Folding back up keeps the top-left corner and gives it to the other
		// three, which is the only answer that does not need a rule nobody can
		// remember.
		if (!perCorner) { n.cornerRadius = glm::vec4(n.cornerRadius.x); committed = true; }
	}
	if (!perCorner)
	{
		const bool radiusBound = themeDecides(n, "Corner Radius");
		float r = n.cornerRadius.x;
		detailLabel("Corner Radius");
		drawThemeRoleButton(n, "Corner Radius", committed, ThemeBindKind::SizeStep);
		ImGui::BeginDisabled(radiusBound);
		ImGui::SetNextItemWidth(detailControlWidth());
		if (ImGui::DragFloat("##Corner Radius", &r, radiusSpeed, 0.0f, radiusCap, "%.2f",
		                     ImGuiSliderFlags_AlwaysClamp))
		{ n.cornerRadius = glm::vec4(std::clamp(r, 0.0f, radiusCap)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::EndDisabled();
		EditorWidgets::helpForLabel("Corner Radius");
	}
	else
	{
		// Laid out where the corners ARE: top row top-left/top-right, bottom row
		// bottom-left/bottom-right. Reading the grid is reading the box.
		const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x)
		                * 0.5f;
		float* const cell[4] = { &n.cornerRadius.x, &n.cornerRadius.y,      // TL, TR
		                         &n.cornerRadius.w, &n.cornerRadius.z };    // BL, BR
		static const char* kId[4] = { "##crTL", "##crTR", "##crBL", "##crBR" };
		for (int i = 0; i < 4; ++i)
		{
			if (i % 2) ImGui::SameLine();
			ImGui::SetNextItemWidth(w);
			if (ImGui::DragFloat(kId[i], cell[i], radiusSpeed, 0.0f, radiusCap, "%.3f",
			                     ImGuiSliderFlags_AlwaysClamp))
			{ *cell[i] = std::clamp(*cell[i], 0.0f, radiusCap); edit = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		ImGui::TextDisabled("Corners: top-left / top-right, then bottom.");
		EditorWidgets::helpForLabel("Per Corner");
	}

	if (EditorWidgets::Row::dragFloat("Border Width", &n.borderWidth, 0.25f, 0.0f, 1000.0f))
	{ n.borderWidth = std::max(0.0f, n.borderWidth); edit = true; }
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	if (n.borderWidth > 0.0f)
		drawBoundColor("Border Color", n, n.borderColor, edit, committed);

	if (EditorWidgets::checkbox("Gradient", &n.gradient)) committed = true;
	if (n.gradient)
	{
		drawBoundColor("Gradient Color", n, n.gradientColor, edit, committed);
		static const char* kShapes[] = { "Linear", "Radial" };
		detailLabel("Gradient Shape");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool shapeOpen = ImGui::BeginCombo("##Gradient Shape",
			kShapes[n.gradientShape == 1 ? 1 : 0]);
		if (!shapeOpen) EditorWidgets::helpForLabel("Gradient Shape");
		if (shapeOpen)
		{
			for (int i = 0; i < 2; ++i)
				if (ImGui::Selectable(kShapes[i], n.gradientShape == i))
				{ n.gradientShape = i; committed = true; }
			ImGui::EndCombo();
		}
		// A radial fade has no direction, so the angle is not offered rather
		// than offered and ignored.
		if (n.gradientShape != 1)
		{
			edit |= EditorWidgets::Row::dragFloat("Gradient Angle", &n.gradientAngle, 1.0f,
			                                      -360.0f, 360.0f, "%.0f\xc2\xb0");
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
	}

	if (EditorWidgets::checkbox("Shadow", &n.shadow)) committed = true;
	if (n.shadow)
	{
		drawBoundColor("Shadow Color", n, n.shadowColor, edit, committed);
		if (EditorWidgets::Row::dragFloat("Shadow Blur", &n.shadowBlur, 0.5f, 0.0f, 500.0f))
		{ n.shadowBlur = std::max(0.0f, n.shadowBlur); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		float off[2] = { n.shadowOffsetX, n.shadowOffsetY };
		if (EditorWidgets::Row::dragFloat2("Shadow Offset", off, 0.5f))
		{ n.shadowOffsetX = off[0]; n.shadowOffsetY = off[1]; edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
	}

	if (EditorWidgets::checkbox("Inner Shadow", &n.innerShadow)) committed = true;
	if (n.innerShadow)
	{
		drawBoundColor("Inner Shadow Color", n, n.innerShadowColor, edit, committed);
		if (EditorWidgets::Row::dragFloat("Inner Shadow Blur", &n.innerShadowBlur, 0.5f, 0.0f, 500.0f))
		{ n.innerShadowBlur = std::max(0.0f, n.innerShadowBlur); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
	}
}

// ── Generic property editor ─────────────────────────────────────────────────────
// Draws one editable widget for a UIPropDesc; reads via getProp, writes via
// setProp. `edit` set on any change this frame (live view), `committed` when an
// edit finished (undo snapshot + live asset).
// How far one pixel of drag moves an unranged number. Half a unit suits a
// position or a size; on a slider that runs from 0 to 1 it is half the range
// per pixel. So where the element itself says what range its numbers live in
// (a Slider's Min/Max, a number field's Min Value/Max Value), the drag covers
// that range in about two hundred pixels, and `lo`/`hi` come back as the
// bounds a value inside it may take (lo >= hi = none).
// How far `in` is from the four sides of `out`: left, top, right, bottom.
// Negative where it reaches past that side.
void edgeDistances(const HE::UIWidgetRect& in, const HE::UIWidgetRect& out, float d[4])
{
	d[0] = in.x - out.x;
	d[1] = in.y - out.y;
	d[2] = (out.x + out.w) - (in.x + in.w);
	d[3] = (out.y + out.h) - (in.y + in.h);
}

float propDragSpeed(const UIElement& e, const std::string& name, float& lo, float& hi)
{
	lo = hi = 0.0f;
	const char* minName = nullptr; const char* maxName = nullptr;
	for (const UIPropDesc& d : e.properties())
	{
		if (d.type != UIPropType::Float) continue;
		if (d.name == "Min" || d.name == "Min Value") minName = d.name == "Min" ? "Min" : "Min Value";
		if (d.name == "Max" || d.name == "Max Value") maxName = d.name == "Max" ? "Max" : "Max Value";
	}
	if (!minName || !maxName) return 0.5f;
	const float mn = e.getProp(minName).f, mx = e.getProp(maxName).f;
	const float range = std::fabs(mx - mn);
	const bool isBound = name == minName || name == maxName;
	if (!isBound && name != "Value" && name != "Value Low" && name != "Step") return 0.5f;
	// The bounds themselves have no range to go by but their own size.
	const float span = isBound ? std::max({ range, std::fabs(mn), std::fabs(mx) }) : range;
	if (span <= 0.0f) return isBound ? 0.01f : 0.5f;
	if (name == "Value" || name == "Value Low") { lo = std::min(mn, mx); hi = std::max(mn, mx); }
	return span / 200.0f;
}

void drawPropertyWidget(UIElement& e, const UIPropDesc& pd, bool& edit, bool& committed)
{
	const std::string id = "##p_" + pd.name;
	switch (pd.type)
	{
	case UIPropType::Float:
	{
		// A font size can come from the theme's typography levels, and a gap from
		// its spacing steps, the same way a colour comes from a role — that is
		// what makes "every heading on every screen" one number instead of forty.
		// Not every number can be bound by hand (there is no size step that means
		// "a slider's minimum"), but any number a STYLE names is decided by the
		// theme — so the two questions are separate: what may be bound here, and
		// what is already answered elsewhere.
		const bool bindable = HE::uiThemeScaleBindable(pd.name);
		const bool bound = themeDecides(e, pd.name.c_str());
		float v = themedFloat(e, pd.name.c_str(), e.getProp(pd.name).f);
		const bool ranged = pd.minV < pd.maxV;
		// Name above, role button at the end of that line, value underneath at
		// full width — see detailLabel.
		detailLabel(pd.name.c_str());
		if (bindable)
			drawThemeRoleButton(e, pd.name, committed,
			                    HE::uiThemeScaleFor(pd.name) == HE::UIThemeScale::Text
			                        ? ThemeBindKind::TextLevel
			                        : ThemeBindKind::SizeStep);
		// A number the style decided, that no role vocabulary can name: the row
		// is greyed out, so it needs the button that says why and lets you take
		// it back.
		else if (bound) drawThemeRoleButton(e, pd.name, committed, ThemeBindKind::NoRole);
		ImGui::BeginDisabled(bound);
		ImGui::SetNextItemWidth(detailControlWidth());
		float lo = 0.0f, hi = 0.0f;
		const float speed = ranged ? 0.0f : propDragSpeed(e, pd.name, lo, hi);
		const bool ch = ranged
			? ImGui::SliderFloat(id.c_str(), &v, pd.minV, pd.maxV)
			: ImGui::DragFloat(id.c_str(), &v, speed, lo, hi, "%.3f",
			                   lo < hi ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None);
		if (ch) { e.setProp(pd.name, UIPropValue::ofFloat(v)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::EndDisabled();
		EditorWidgets::helpForLabel(pd.name.c_str());
		break;
	}
	case UIPropType::Int:
	{
		int v = e.getProp(pd.name).i;
		if (EditorWidgets::Row::dragInt((pd.name + id).c_str(), &v, 1.0f))
			{ e.setProp(pd.name, UIPropValue::ofInt(v)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		break;
	}
	case UIPropType::Bool:
	{
		bool v = e.getProp(pd.name).b;
		if (EditorWidgets::checkbox((pd.name + id).c_str(), &v))
			{ e.setProp(pd.name, UIPropValue::ofBool(v)); committed = true; }
		break;
	}
	case UIPropType::String:
	{
		std::string v = e.getProp(pd.name).s;
		// Multi-line properties (Text) get a real text box so a newline can be
		// typed — a single-line InputText swallows Enter and the value could
		// never contain one.
		const bool changed = pd.multiline
			? EditorWidgets::Row::inputTextMultiline((pd.name + id).c_str(), &v,
			                                         ImGui::GetTextLineHeight() * 4.0f)
			: EditorWidgets::Row::inputText((pd.name + id).c_str(), &v);
		if (changed) { e.setProp(pd.name, UIPropValue::ofString(v)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		break;
	}
	case UIPropType::Color:
	{
		// A bound colour is the theme's, so the swatch is shown and not edited:
		// a value that is overwritten on the next mode switch is worse than one
		// that cannot be typed.
		const bool bound = themeDecides(e, pd.name.c_str());
		// The swatch shows what the CANVAS shows: the theme's value where the
		// theme decides, the stored one otherwise. A field that disagrees with
		// the picture beside it is worse than no field.
		glm::vec4 v = themedColor(e, pd.name.c_str(), e.getProp(pd.name).col);
		EditorWidgets::Row::StackedLabels stacked;   // as drawBoundColor: needs the width
		detailLabel(pd.name.c_str());
		drawThemeRoleButton(e, pd.name, committed);
		ImGui::BeginDisabled(bound);
		ImGui::SetNextItemWidth(detailControlWidth());
		if (ImGui::ColorEdit4(id.c_str(), &v.x))
			{ e.setProp(pd.name, UIPropValue::ofColor(v)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::EndDisabled();
		EditorWidgets::helpForLabel(pd.name.c_str());
		break;
	}
	case UIPropType::Vec2:
	{
		glm::vec2 v = e.getProp(pd.name).v2;
		if (EditorWidgets::Row::dragFloat2((pd.name + id).c_str(), &v.x, 0.5f))
			{ e.setProp(pd.name, UIPropValue::ofVec2(v)); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		break;
	}
	case UIPropType::StringList:
	{
		// Small list editor: one InputText + delete per row, plus an add button.
		ImGui::TextUnformatted(pd.name.c_str());
		std::vector<std::string> list = e.getProp(pd.name).list;
		bool listEdit = false, listCommit = false;
		int removeAt = -1;
		for (int i = 0; i < (int)list.size(); ++i)
		{
			ImGui::PushID(i);
			ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28.0f);
			if (ImGui::InputText((id + "_row").c_str(), &list[i])) listEdit = true;
			listCommit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::SameLine();
			if (EditorWidgets::dangerSmallButton("\xc3\x97")) { removeAt = i; listCommit = true; }
			ImGui::PopID();
		}
		if (removeAt >= 0) list.erase(list.begin() + removeAt);
		if (ImGui::SmallButton((std::string("+") + id + "_add").c_str()))
			{ list.push_back("Item"); listCommit = true; }
		if (listEdit || listCommit)
		{
			UIPropValue v; v.type = UIPropType::StringList; v.list = list;
			e.setProp(pd.name, v);
			if (listEdit) edit = true;
			if (listCommit) committed = true;
		}
		break;
	}
	}
}

// Defined further down with the canvas drawing it serves; the details panel
// needs it too, to read what the referenced widget declares.
const HE::UIWidgetTree* embeddedTreeFor(AppContext& ctx, const std::string& path);

// ── Setting a component's parameters, on the page that embeds it ─────────────
// One row per parameter the referenced widget DECLARES. What is drawn is chosen
// by the type of the property the parameter points at, so a "Label" is a text
// box and a "Accent" is a colour swatch without this panel knowing anything
// about either component.
//
// A parameter that has not been set is not an empty value: it is the
// component's own default, shown here so the author can see what they would be
// changing, and the row says which of the two it is looking at.
void drawParamValues(HE::UIWidgetRef& ref, const HE::UIWidgetTree& sub,
                     bool& edit, bool& committed)
{
	// Its own scope, not the caller's: a helper that borrows one is filed under
	// whichever function happens to sit above it in this file.
	HE::Ed::Help::Scope helpScope("UI Widget");
	if (sub.params.empty())
	{
		ImGui::TextDisabled("This widget declares no parameters.");
		return;
	}
	// No heading of its own: the Details section this is drawn in is called
	// "Parameters".

	for (const HE::UIWidgetParam& p : sub.params)
	{
		const UIElement* target = sub.find(p.elementId);
		if (!target) continue;
		// The declaration may name a property the element no longer has — the
		// component was edited after this parameter was declared. Saying so is
		// the whole point of looking it up here rather than trusting the name.
		const std::vector<UIPropDesc> props = target->properties();
		const UIPropDesc* pd = nullptr;
		for (const UIPropDesc& d : props) if (d.name == p.property) { pd = &d; break; }
		if (!pd)
			for (const UIPropDesc& d : HE::uiBaseProperties())
				if (d.name == p.property) { pd = &d; break; }
		if (!pd)
		{
			ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
				"%s: points at a property that no longer exists.", p.name.c_str());
			continue;
		}

		ImGui::PushID(p.name.c_str());
		const HE::UIPropValue* set = ref.paramValue(p.name);
		// The value on screen: what this copy was told, or — when it was told
		// nothing — what the component itself holds.
		HE::UIPropValue v = set ? *set : target->getPropAny(p.property);
		bool changed = false;

		// The knob's NAME goes above its control, not beside it. ImGui puts a
		// label to the right by default, and beside a control stretched to the
		// panel that means the name sits in the far corner, reading as if it
		// belonged to whatever is next to it. Every row here goes through the
		// editor's own label-above rows, like the rest of the tool.
		const std::string label = p.name + "##pv";
		switch (pd->type)
		{
		case UIPropType::Float:
		{
			float lo = 0.0f, hi = 0.0f;
			const float speed = propDragSpeed(*target, pd->name, lo, hi);
			changed = pd->minV < pd->maxV
				? EditorWidgets::Row::sliderFloat(label.c_str(), &v.f, pd->minV, pd->maxV)
				: EditorWidgets::Row::dragFloat(label.c_str(), &v.f, speed, lo, hi);
			break;
		}
		case UIPropType::Int:
			changed = EditorWidgets::Row::dragInt(label.c_str(), &v.i, 1.0f);
			break;
		case UIPropType::Bool:
			// The one exception, and deliberately: a tick box is small and its
			// label belongs beside it — that is what a checkbox looks like
			// everywhere, and it is what the rest of this editor does too.
			changed = ImGui::Checkbox(label.c_str(), &v.b);
			if (changed) committed = true;
			break;
		case UIPropType::String:
			changed = pd->multiline
				? EditorWidgets::Row::inputTextMultiline(
					label.c_str(), &v.s, ImGui::GetTextLineHeight() * 3.0f)
				: EditorWidgets::Row::inputText(label.c_str(), &v.s);
			break;
		case UIPropType::Color:
			changed = EditorWidgets::Row::colorEdit4(label.c_str(), &v.col.x);
			break;
		case UIPropType::Vec2:
			changed = EditorWidgets::Row::dragFloat2(label.c_str(), &v.v2.x, 0.5f);
			break;
		case UIPropType::StringList:
		{
			// The same small editor the property panel uses. It earns its place:
			// a choice row whose OPTIONS cannot be set is a component that shows
			// somebody else's list, which is no component at all.
			ImGui::TextUnformatted(p.name.c_str());
			int removeAt = -1;
			for (int i = 0; i < static_cast<int>(v.list.size()); ++i)
			{
				ImGui::PushID(i);
				ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28.0f);
				if (ImGui::InputText("##lrow", &v.list[i])) changed = true;
				if (ImGui::IsItemDeactivatedAfterEdit()) { changed = true; committed = true; }
				ImGui::SameLine();
				if (EditorWidgets::dangerSmallButton("\xc3\x97"))
				{ removeAt = i; changed = true; committed = true; }
				ImGui::PopID();
			}
			if (removeAt >= 0) v.list.erase(v.list.begin() + removeAt);
			if (ImGui::SmallButton("+##ladd"))
			{ v.list.push_back("Item"); changed = true; committed = true; }
			EditorWidgets::helpForLabel("+");
			break;
		}
		}
		if (changed) { v.type = pd->type; ref.setParamValue(p.name, &v); edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();

		if (!p.help.empty() && ImGui::IsItemHovered())
			ImGui::SetTooltip("%s", p.help.c_str());

		// Only offered once there is something to go back FROM. A "Default"
		// button on an untouched row would suggest it is currently something
		// else.
		if (set)
		{
			ImGui::SameLine();
			if (ImGui::SmallButton("Default"))
			{ ref.setParamValue(p.name, nullptr); committed = true; }
			EditorWidgets::helpForLabel("Default");
		}
		ImGui::PopID();
	}
	EditorWidgets::helpForLabel("Parameters");
}

// ── What this widget offers whoever embeds it ────────────────────────────────
// The component author's half of D2. A parameter names one property of one
// element and gives that pair a name of its own, so a page that embeds this
// widget stores "Label" and not "element 7's Text" — and this widget stays free
// to be rebuilt inside without breaking a single page that uses it.
//
// It sits on the CANVAS panel, not on the element's, because it is a property
// of the widget as a whole: the list of knobs a component has is one list, and
// an author looking for "what does this component offer" must not have to click
// through every element to assemble it.
void drawParameterDeclarations(State& st, AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Canvas");
	// The heading is the caller's: the "Parameters" section of the panel.
	ImGui::TextWrapped("What a page that embeds this widget can set. Each one "
	                   "points at a property of one element; whatever that "
	                   "property holds here is the default.");

	int removeAt = -1;
	for (int i = 0; i < static_cast<int>(st.tree.params.size()); ++i)
	{
		HE::UIWidgetParam& p = st.tree.params[i];
		ImGui::PushID(i);

		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 28.0f);
		ImGui::InputText("##pname", &p.name);
		EditorWidgets::helpForLabel("Parameter Name");
		if (ImGui::IsItemDeactivatedAfterEdit()) commitEdit(st, ctx);
		ImGui::SameLine();
		if (EditorWidgets::dangerSmallButton("\xc3\x97")) removeAt = i;

		// Which element it writes. Shown by the same name the hierarchy uses, so
		// what is picked here is findable up there.
		const UIElement* target = st.tree.find(p.elementId);
		detailLabel("Element");
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (ImGui::BeginCombo("##Element", target ? elementName(*target).c_str() : "(none)"))
		{
			for (const auto& ep : st.tree.elements)
			{
				if (!ep) continue;
				if (ImGui::Selectable(elementName(*ep).c_str(), ep->id == p.elementId))
				{
					p.elementId = ep->id;
					// The property came from the OLD element's table and may not
					// exist on this one. Cleared rather than carried over: a row
					// naming a property its element does not have writes nothing,
					// silently, which is the failure this panel exists to prevent.
					p.property.clear();
					commitEdit(st, ctx);
				}
			}
			ImGui::EndCombo();
		}
		EditorWidgets::helpForLabel("Element");

		// …and which of that element's properties. Only the ones it really has,
		// read from the same table the details panel above is built from.
		if (target)
		{
			detailLabel("Property");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##Property",
			                      p.property.empty() ? "(none)" : p.property.c_str()))
			{
				// The type's own first, because that is what an author came for
				// — then the ones every element has, of which "Visible" is the
				// one components reach for constantly (a help line that only the
				// rows with help show).
				for (const UIPropDesc& pd : target->properties())
					if (ImGui::Selectable(pd.name.c_str(), pd.name == p.property))
					{ p.property = pd.name; commitEdit(st, ctx); }
				ImGui::Separator();
				for (const UIPropDesc& pd : HE::uiBaseProperties())
					if (ImGui::Selectable(pd.name.c_str(), pd.name == p.property))
					{ p.property = pd.name; commitEdit(st, ctx); }
				ImGui::EndCombo();
			}
			EditorWidgets::helpForLabel("Property");
		}

		EditorWidgets::Row::inputText("Help", &p.help);
		if (ImGui::IsItemDeactivatedAfterEdit()) commitEdit(st, ctx);

		ImGui::PopID();
		ImGui::Spacing();
	}
	if (removeAt >= 0)
	{
		st.tree.params.erase(st.tree.params.begin() + removeAt);
		commitEdit(st, ctx);
	}

	if (ImGui::Button("Add Parameter"))
	{
		// Pre-pointed at whatever is selected, because an author who wants to
		// expose a property has almost always just been looking at it.
		HE::UIWidgetParam p;
		p.name      = "Parameter";
		p.elementId = st.tree.find(st.selected) ? st.selected : 0;
		st.tree.params.push_back(std::move(p));
		commitEdit(st, ctx);
	}
	EditorWidgets::helpForLabel("Add Parameter");
}

// Texture slot: the plain "put this picture on it" path, tinted by the
// element's own colour. A material, when set, wins — it owns the pixels.
void drawTextureSlot(AppContext& ctx, UIElement& n, bool& committed)
{
	HE::Ed::Help::Scope helpScope("UI Widget");
	if (assetSlot(ctx, "Texture", n.texture, HE::AssetType::Texture, "tex"))
	{
		// Resolve straight away so the designer shows the picture without
		// waiting for a play session (the runtime resolves the same way).
		n.textureAssetId = (!n.texture.empty() && ctx.contentManager)
			? ctx.contentManager->loadAsset(n.texture) : HE::UUID{};
		committed = true;
	}
	// The source size, for the same reason the runtime resolves it: 9-slice
	// margins are in source pixels and have to become UVs somewhere.
	if (n.textureAssetId != HE::UUID{} && ctx.contentManager)
	{
		if (const TextureAsset* ta = ctx.contentManager->getTexture(n.textureAssetId))
		{ n.textureW = ta->width; n.textureH = ta->height; }
		if (n.textureW > 0)
			ImGui::TextDisabled("Source %u x %u px", n.textureW, n.textureH);
	}
	if (!n.material.empty())
		ImGui::TextDisabled("A material is set — it draws instead of this.");
}

// ── 9-slice: one idea, four numbers and a switch ─────────────────────────────
// Four "Slice Left/Top/Right/Bottom" rows between the tint and the flip made
// the commonest case, no slicing at all, the longest thing on an Image's panel.
// Here they are one row in the order CSS and UMG use (L, T, R, B), under a
// heading that says whether slicing is on, folded away until somebody opens it.
// The PROPERTIES stay four, by the same names: graphs and files set them one at
// a time, and nothing about how they are stored changes here.
void drawNineSlice(UIElement& n, bool& edit, bool& committed)
{
	HE::Ed::Help::Scope helpScope("UI Widget");
	static const char* kName[4] = { "Slice Left", "Slice Top", "Slice Right", "Slice Bottom" };
	float m[4];
	for (int i = 0; i < 4; ++i) m[i] = n.getProp(kName[i]).f;
	const bool on = m[0] > 0.0f || m[1] > 0.0f || m[2] > 0.0f || m[3] > 0.0f;
	char head[128];
	if (on)
		std::snprintf(head, sizeof head, "9-Slice   %g, %g, %g, %g###nineslice",
		              m[0], m[1], m[2], m[3]);
	else
		std::snprintf(head, sizeof head, "9-Slice   off###nineslice");
	const bool open = ImGui::TreeNodeEx(head, ImGuiTreeNodeFlags_SpanAvailWidth);
	EditorWidgets::helpForKey("UI Widget/9-Slice");
	if (!open) return;

	// Margins are counted in the texture's pixels, so without one there is
	// nothing for them to measure.
	const bool noTexture = n.texture.empty();
	if (noTexture) ImGui::TextDisabled("Needs a texture: the margins are in its pixels.");
	ImGui::BeginDisabled(noTexture);
	if (EditorWidgets::Row::dragFloat4("Margins (L, T, R, B)", m, 0.5f, 0.0f, 10000.0f, "%.0f"))
	{
		for (int i = 0; i < 4; ++i)
			n.setProp(kName[i], UIPropValue::ofFloat(std::max(0.0f, m[i])));
		edit = true;
	}
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	bool fill = n.getProp("Slice Fill Centre").b;
	if (EditorWidgets::checkbox("Slice Fill Centre", &fill))
	{ n.setProp("Slice Fill Centre", UIPropValue::ofBool(fill)); committed = true; }
	ImGui::EndDisabled();
	ImGui::TreePop();
}

// ── What the element SHOWS, first ────────────────────────────────────────────
// The type's own section, named after the type and opened at the top of the
// panel. It used to come after Layout, Theme and a bare "Properties" rule, with
// the texture two sections further down: for an Image, "which picture" was the
// seventh thing on the panel and the tint and 9-slice that belong to that
// picture stood apart from it (Thema 92 audit). Everything that answers "what
// is in it" is gathered here — the type's properties, the texture, the font, a
// list's row, a component's parameters. Layout and the rest follow.
void drawContentSection(State& st, AppContext& ctx, UIElement& n, bool& edit, bool& committed)
{
	HE::Ed::Help::Scope helpScope("UI Widget");
	const std::vector<UIPropDesc> props = n.properties();
	bool hasText = false;
	for (const UIPropDesc& pd : props) if (pd.name == "FontSize") { hasText = true; break; }
	const bool isImage = n.type() == UIWidgetType::Image;
	const bool isRef   = n.type() == UIWidgetType::WidgetRef;
	if (props.empty() && !n.hasTextureSlot() && !hasText && !isRef
	    && n.type() != UIWidgetType::ListView)
		return;

	// A placed component's section holds what that copy of it is told.
	const HE::UIWidgetTree* sub = nullptr;
	std::string refPath;
	if (isRef)
	{
		refPath = n.getProp("Widget").s;
		sub = refPath.empty() ? nullptr : embeddedTreeFor(ctx, refPath);
	}
	const std::string heading = isRef ? std::string(sub ? "Parameters" : "Component")
	                                  : std::string(n.typeName());
	DetailSection section(heading.c_str(), true);
	if (!section.open) return;

	// For an Image the picture IS the element, so its slot leads.
	if (isImage && n.hasTextureSlot()) drawTextureSlot(ctx, n, committed);

	for (const UIPropDesc& pd : props)
	{
		// The Image's 9-slice is drawn as one folded row below the loop, and
		// its two flips share a line: they are one question, "which way round".
		if (isImage && pd.name.rfind("Slice ", 0) == 0) continue;
		if (isImage && pd.name == "Flip Vertical") continue;
		// A component's asset path is not a knob (see the comment at the foot
		// of this function); the generic loop used to print it as a text box
		// anyway, above the parameters it now heads.
		if (isRef && pd.name == "Widget") continue;
		if (isImage && pd.name == "Flip Horizontal")
		{
			bool h = n.getProp("Flip Horizontal").b, v = n.getProp("Flip Vertical").b;
			if (EditorWidgets::checkbox("Flip Horizontal", &h))
			{ n.setProp("Flip Horizontal", UIPropValue::ofBool(h)); committed = true; }
			// Side by side only when stacked: in the label column each box
			// has its name in the column, so a pair would run off the pane.
			if (!EditorWidgets::Row::inlineActive()) ImGui::SameLine();
			if (EditorWidgets::checkbox("Flip Vertical", &v))
			{ n.setProp("Flip Vertical", UIPropValue::ofBool(v)); committed = true; }
			continue;
		}
		// "Align H"/"Align V" are one control, not two number fields: which
		// of nine positions the text sits in is a thing you point at. Drawn
		// once, at the H row, and the V row is skipped.
		if (pd.name == "Align V") continue;
		if (pd.name == "Align H") { drawTextAlignGrid(n, edit, committed); continue; }
		// A list's row template is an ASSET, drawn with the picker below —
		// a path one has to type correctly is the reason the list would be
		// empty at run time with nothing to say why.
		if (pd.name == "Row Widget") continue;
		// The action a glyph shows is an asset too, picked the same way.
		if (pd.name == "Input Action")
		{
			std::string path = n.getProp("Input Action").s;
			if (assetSlot(ctx, "Input Action", path, HE::AssetType::InputAction, "glyphact"))
			{
				n.setProp("Input Action", HE::UIPropValue::ofString(path));
				committed = true;
			}
			continue;
		}
		// …and its item count is runtime state. It is a property because a
		// graph SETS it by name; it is not a field here because a number
		// typed into the designer is thrown away the moment the list runs.
		if (pd.name == "Item Count") continue;
		// Three named modes, not the numbers 0, 1 and 2.
		if (pd.name == "Selection" && n.type() == UIWidgetType::ListView)
		{
			static const char* kModes[] = { "None", "Single", "Multiple" };
			int mode = std::clamp(n.getProp("Selection").i, 0, 2);
			if (EditorWidgets::Row::combo("Selection", &mode, kModes, 3))
			{
				n.setProp("Selection", HE::UIPropValue::ofInt(mode));
				edit = committed = true;
			}
			continue;
		}
		// Where the room nobody fills goes, by name (UIBoxJustify).
		if (pd.name == "Justify")
		{
			static const char* kJustify[] = { "Start", "Center", "End",
			                                  "Space Between", "Space Around", "Space Evenly" };
			int j = std::clamp(n.getProp("Justify").i, 0, 5);
			if (EditorWidgets::Row::combo("Justify", &j, kJustify, 6))
			{
				n.setProp("Justify", HE::UIPropValue::ofInt(j));
				edit = committed = true;
			}
			continue;
		}
		// A bitmask is a number nobody can read. One tick box per section,
		// labelled with the section's own name — the same move the list's
		// three named modes are, for the same reason: what the author means
		// is "open this one", not "set bit 2".
		if (pd.name == "Expanded" && n.type() == UIWidgetType::Accordion)
		{
			const auto* ac = dynamic_cast<const HE::UIAccordion*>(&n);
			std::vector<std::string> names;
			for (const auto& cp : st.tree.elements)
				if (cp && cp->parentId == n.id)
					names.push_back(cp->name.empty() ? std::string("Section") : cp->name);
			ImGui::TextUnformatted("Expanded");
			EditorWidgets::helpForLabel("Expanded");
			if (names.empty())
				ImGui::TextDisabled("Drop something in: its children are the sections.");
			const int shown = std::min<int>(static_cast<int>(names.size()),
			                                HE::UIAccordion::kMaxSections);
			for (int i = 0; i < shown; ++i)
			{
				const uint32_t bit = 1u << static_cast<unsigned>(i);
				bool on = (static_cast<uint32_t>(n.getProp("Expanded").i) & bit) != 0u;
				// Through the SAME toggle the runtime uses, so Allow
				// Multiple behaves here exactly as it does when the heading
				// is clicked in the running application.
				if (ImGui::Checkbox((names[i] + "##acc" + std::to_string(i)).c_str(), &on))
				{
					const uint32_t next = HE::UIAccordion::toggledMask(
						static_cast<uint32_t>(n.getProp("Expanded").i), i,
						static_cast<int>(names.size()),
						ac ? ac->allowMultiple : true);
					n.setProp("Expanded", HE::UIPropValue::ofInt(static_cast<int>(next)));
					edit = committed = true;
				}
			}
			if (static_cast<int>(names.size()) > HE::UIAccordion::kMaxSections)
				ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
					"%d sections; everything past the 32nd stays folded.",
					static_cast<int>(names.size()));
			continue;
		}
		drawPropertyWidget(n, pd, edit, committed);
	}
	if (isImage) drawNineSlice(n, edit, committed);

	// Any other element with a texture: after its own properties, where a
	// background picture for a panel or a button belongs.
	if (!isImage && n.hasTextureSlot()) drawTextureSlot(ctx, n, committed);

	// Font slot for text-bearing elements (a "FontSize" property marks them).
	if (hasText)
	{
		committed |= assetSlot(ctx, "Font", n.font, HE::AssetType::Font, "font");
		ImGui::TextDisabled("Empty = default UI font.");
		// Where the control's own text sits (UIElement::textAlign). Text and the
		// Combo Box have the 3×3 grid above instead, and ignore this one.
		bool ownGrid = false;
		for (const UIPropDesc& d : n.properties()) ownGrid = ownGrid || d.name == "Align H";
		if (!ownGrid) drawTextAlignRow(n, edit, committed);
	}

	// The row a ListView repeats. Picked like any other asset, and never the
	// widget being edited — a list whose row is the page it sits on is the same
	// circle a self-embedding WidgetRef is, and the runtime refuses it.
	if (n.type() == UIWidgetType::ListView)
	{
		std::string path = n.getProp("Row Widget").s;
		if (assetSlot(ctx, "Row Widget", path, HE::AssetType::Widget, "lvrow"))
		{
			if (path == st.relPath)
				ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
					"A list cannot use the widget it sits in as its row.");
			else
			{
				n.setProp("Row Widget", HE::UIPropValue::ofString(path));
				committed = true;
			}
		}
		EditorWidgets::helpForLabel("Row Widget");
		ImGui::TextDisabled("How many rows there are comes from the running\n"
		                    "application (Set List Count); the list then asks\n"
		                    "On Row Bind to fill in each one it puts up.");
	}

	// ── A placed component is a CONTROL, not a reference to one ──────────────
	// What sits on the page is a Card, a Form Row, a Title Bar. That it happens
	// to be carried by a WidgetRef is how the engine grafts it, not something an
	// author has to hold in their head — so the panel does not offer to re-point
	// it at a different asset, any more than it offers to turn a Button into a
	// Text. Change your mind, delete it and drag the other one in.
	//
	// The asset path is shown ONLY when it does not resolve. A component whose
	// widget was renamed or deleted would otherwise be a blank slot with nothing
	// to say for itself, and there would be no way to find out what it used to
	// be — the same rule as an unreadable grid track: visible and fixable beats
	// silent and gone.
	if (isRef)
	{
		if (!sub)
		{
			ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
				refPath.empty() ? "This component points at nothing."
				                : "This component's widget cannot be loaded.");
			if (!refPath.empty()) ImGui::TextDisabled("%s", refPath.c_str());
			ImGui::TextDisabled("Delete it and drag the component in again.");
		}
		else if (auto* wr = dynamic_cast<HE::UIWidgetRef*>(&n))
			// What this copy of it is told. Read from the referenced asset every
			// frame rather than cached on the ref: the component is edited in
			// another tab, and a knob that appears only after a reload is a knob
			// nobody finds.
			drawParamValues(*wr, *sub, edit, committed);
	}
}

// ── Details panel ──────────────────────────────────────────────────────────────
void drawDetails(State& st, AppContext& ctx)
{
	UIElement* n = st.tree.find(st.selected);
	if (!n)
	{
		// Canvas settings when nothing is selected.
		// The same folding sections and label-above rows as an element's panel.
		HE::Ed::Help::Scope helpScope("Canvas");
		if (DetailSection canvasSection("Canvas", true); canvasSection.open)
		{
		// Each field commits on its own release: the one check after both used
		// to see only Height, so a Width drag never became an undo step.
		bool edit = false, done = false;
		edit |= EditorWidgets::Row::dragFloat("Width",  &st.tree.canvasWidth,  1.0f, 64.0f, 7680.0f,
		                                      "%.0f");
		done |= ImGui::IsItemDeactivatedAfterEdit();
		edit |= EditorWidgets::Row::dragFloat("Height", &st.tree.canvasHeight, 1.0f, 64.0f, 4320.0f,
		                                      "%.0f");
		done |= ImGui::IsItemDeactivatedAfterEdit();
		if (edit) { st.dirty = true; }
		if (done) commitEdit(st, ctx);

		// How the canvas above meets a screen that is not exactly this size.
		detailLabel("Scale");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool scaleOpen = ImGui::BeginCombo("##Scale", HE::uiCanvasScaleModeName(st.tree.scaleMode));
		if (!scaleOpen) EditorWidgets::helpForLabel("Scale");
		if (scaleOpen)
		{
			for (int m = 0; m <= static_cast<int>(HE::UICanvasScaleMode::ConstantPixel); ++m)
			{
				const auto mode = static_cast<HE::UICanvasScaleMode>(m);
				if (ImGui::Selectable(HE::uiCanvasScaleModeName(mode), st.tree.scaleMode == mode))
				{
					st.tree.scaleMode = mode;
					st.dirty = true;
					commitEdit(st, ctx);
				}
			}
			ImGui::EndCombo();
		}
		// The paragraph that used to be written out here is the help entry now —
		// same words, and reachable with F1 instead of only by hovering.

		// What this widget IS, in a sentence or two — shown wherever somebody is
		// about to reach for it, the palette above all.
		ImGui::Spacing();
		if (EditorWidgets::Row::inputTextMultiline(
				"Description", &st.tree.description, ImGui::GetTextLineHeight() * 3.0f))
			st.dirty = true;
		if (ImGui::IsItemDeactivatedAfterEdit()) commitEdit(st, ctx);
		} // end of the Canvas section

		// ── This widget's own theme ──────────────────────────────────────────
		// The project names one theme and everything resolves against it; a
		// single widget may say otherwise. Empty is the normal answer, and the
		// slot says so rather than making the project's theme look optional.
		// Application projects only. A game's widget that already names a theme
		// keeps it (the tree is saved as it was read); it is just not offered.
		if (ctx.projectManager && projectSupportsThemes(ctx.projectManager->currentProject()))
		if (DetailSection themeSection("Theme", true); themeSection.open)
		{
		{
			std::string path = st.tree.themeAsset;
			if (assetSlot(ctx, "Theme", path, HE::AssetType::Theme, "widgettheme"))
			{
				st.tree.themeAsset = path;
				commitEdit(st, ctx);
			}
			EditorWidgets::helpForLabel("Theme");
			if (st.tree.themeAsset.empty())
				ImGui::TextDisabled("Follows the project's theme.");
			else
				ImGui::TextDisabled("Overrides the project's, for this widget and\n"
				                    "everything embedded in it.");
		}

		// ── Hand the whole widget to the theme ───────────────────────────────
		// An element read from a file that predates styles follows none, which is
		// what keeps opening an old widget from repainting it. That rule is right
		// and it makes exactly one thing tedious: a widget authored before styles
		// would have to be switched over element by element, which is the
		// per-value work styles exist to end.
		ImGui::Spacing();
		{
			// Both counted over the same loop: the element vector is indexed by
			// id and holds a hole wherever one was deleted, so its size is not
			// how many elements there are.
			int following = 0, total = 0;
			for (const auto& ep : st.tree.elements)
				if (ep) { ++total; if (ep->themeStyled) ++following; }
			if (EditorWidgets::button("Follow the Theme", ImVec2(160.0f, 0.0f)))
			{
				for (auto& ep : st.tree.elements) if (ep) ep->themeStyled = true;
				commitEdit(st, ctx);
			}
			EditorWidgets::helpForLabel("Follow the Theme");
			// Under the button: beside it the sentence ran off a narrow pane.
			EditorWidgets::hint(total == 1 ? "%d of %d element follows the theme."
			                               : "%d of %d elements follow the theme.", following, total);
		}
		} // end of the Theme section

		if (DetailSection paramSection("Parameters", true); paramSection.open)
			drawParameterDeclarations(st, ctx);

		if (DetailSection previewSection("Preview", true); previewSection.open)
		{
			detailLabel("Preview size");
			ImGui::SetNextItemWidth(-FLT_MIN);
			// The designer draws the AUTHORED canvas; this is what that canvas
			// turns into on a real screen. Purely a view setting, never saved.
			static const struct { const char* label; float w, h; } kPreviews[] = {
				{ "Authored size", 0.0f, 0.0f },
				{ "1280 x 720",   1280.0f,  720.0f },
				{ "1920 x 1080",  1920.0f, 1080.0f },
				{ "2560 x 1080",  2560.0f, 1080.0f },   // 21:9
				{ "3840 x 2160",  3840.0f, 2160.0f },
				{ "1080 x 1920",  1080.0f, 1920.0f },   // portrait
			};
			const int count = static_cast<int>(sizeof(kPreviews) / sizeof(kPreviews[0]));
			st.previewIndex = std::clamp(st.previewIndex, 0, count - 1);
			if (ImGui::BeginCombo("##previewsize", kPreviews[st.previewIndex].label))
			{
				for (int i = 0; i < count; ++i)
					if (ImGui::Selectable(kPreviews[i].label, st.previewIndex == i))
						st.previewIndex = i;
				ImGui::EndCombo();
			}
			st.previewW = kPreviews[st.previewIndex].w;
			st.previewH = kPreviews[st.previewIndex].h;
			if (st.previewIndex != 0)
			{
				const HE::UIWidgetCanvas c =
					HE::uiResolveCanvas(st.tree, st.previewW, st.previewH);
				ImGui::TextDisabled("Canvas %.0f x %.0f units, scale %.2f x %.2f",
				                    c.width, c.height, c.scaleX, c.scaleY);
			}
		}

		ImGui::Spacing();
		ImGui::TextWrapped("These are the canvas settings. Select an element on the canvas "
		                   "or in the hierarchy to edit its properties.");
		return;
	}

	// Everything below belongs to the selected widget. The layout fields change
	// their MEANING with the anchor — "Position X" becomes "Left/Right" when the
	// element is stretched across that axis — which is the single thing about
	// this panel people get wrong, so each of the shapes has its own entry.
	HE::Ed::Help::Scope helpScope("UI Widget");

	bool edit      = false; // any value changed this frame (live view update)
	bool committed = false; // an edit finished (undo snapshot + live asset)

	// ── Several selected: a change here is a change of all of them ───────────
	// The panel shows the primary. What its rows changed is found afterwards,
	// by comparing its properties with what they were, and written to every
	// other selected element that has a property of that name and type — so no
	// row needs to know about the selection, and one release is one undo step
	// for all of them (the commit at the end comes after the copy).
	// shortcut: what is not a property (name, pivot, anchors, material
	// parameters) stays the primary's alone; add them here when asked for.
	std::vector<std::pair<std::string, HE::UIPropValue>> before;
	if (!st.selectedMore.empty())
	{
		for (const UIPropDesc& d : n->allProperties()) before.emplace_back(d.name, n->getPropAny(d.name));
		ImGui::TextDisabled("%d selected: a change here goes to all of them.",
		                    static_cast<int>(st.selectedMore.size()) + 1);
	}

	// What KIND of thing this is. For a placed component that is the component's
	// own name — "Card", "Form Row" — and not "WidgetRef", which is the
	// machinery underneath and says nothing to the person who dragged it in.
	if (n->type() == UIWidgetType::WidgetRef)
	{
		const std::string wp = n->getProp("Widget").s;
		ImGui::TextDisabled("%s", wp.empty()
			? "Component"
			: std::filesystem::path(wp).stem().string().c_str());
	}
	else
		ImGui::TextDisabled("%s", n->typeName());
	ImGui::Separator();

	EditorWidgets::Row::inputText("Name", &n->name);
	committed |= ImGui::IsItemDeactivatedAfterEdit();

	// ── The order is the order of the questions ──────────────────────────────
	// What it shows, where it sits, what the theme says about it — open. How its
	// surface is drawn, which material, how it takes the pointer — folded, and
	// kept folded once somebody folds them. The sections used to follow the
	// class hierarchy instead, and none of them could be put away.
	drawContentSection(st, ctx, *n, edit, committed);

	if (DetailSection layoutSection("Layout", true); layoutSection.open)
	{

	// A child of a layout container does not place itself: anchors, position
	// and the size on the box's axis are the box's business. Showing the
	// anchor grid there would be offering a control that does nothing.
	const UIElement* layoutParent = n->parentId != 0 ? st.tree.find(n->parentId) : nullptr;
	if (layoutParent && !layoutParent->laysOutChildren()) layoutParent = nullptr;
	if (layoutParent)
	{
		const bool vert = layoutParent->stacksVertically();
		ImGui::TextDisabled("Placed by the %s above it.", layoutParent->typeName());

		// ── Where the child sits inside its slot ─────────────────────────
		// Shared by the three containers that read it (box, grid, wrap box);
		// the tab, splitter and accordion slots are full-size by construction
		// and get no row, which is the same "no control that does nothing"
		// rule the anchor grid follows above. `withH` is false in a wrap box:
		// there the slot IS the child's width, so a horizontal alignment
		// would be a combo whose four entries all look the same.
		auto slotAlignRows = [&](bool withH)
		{
			static const char* kH[] = { "Fill", "Left", "Center", "Right" };
			static const char* kV[] = { "Fill", "Top", "Center", "Bottom" };
			if (withH)
			{
				int h = std::clamp((int)n->slotHAlign, 0, (int)UISlotHAlign::COUNT - 1);
				if (EditorWidgets::Row::combo("Slot Align H", &h, kH, (int)UISlotHAlign::COUNT))
				{ n->slotHAlign = (UISlotHAlign)h; edit = committed = true; }
			}
			int v = std::clamp((int)n->slotVAlign, 0, (int)UISlotVAlign::COUNT - 1);
			if (EditorWidgets::Row::combo("Slot Align V", &v, kV, (int)UISlotVAlign::COUNT))
			{ n->slotVAlign = (UISlotVAlign)v; edit = committed = true; }
			// Four sides in one row, in the order CSS and UMG both use, so a
			// number typed here means the same thing it means everywhere else.
			float pad[4] = { n->slotPadLeft, n->slotPadTop, n->slotPadRight, n->slotPadBottom };
			if (EditorWidgets::Row::dragFloat4("Slot Padding (L, T, R, B)", pad, 0.5f, 0.0f, 1000.0f))
			{
				n->slotPadLeft   = std::max(0.0f, pad[0]); n->slotPadTop    = std::max(0.0f, pad[1]);
				n->slotPadRight  = std::max(0.0f, pad[2]); n->slotPadBottom = std::max(0.0f, pad[3]);
				edit = true;
			}
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		};
		// A wrap box gives every child its OWN size on both axes and ignores
		// Slot Fill — a child that ate the leftover space would take the whole
		// first line and there would never be a second one. So it gets the two
		// size fields and not the fill, which is the opposite of a plain box.
		if (layoutParent->type() == UIWidgetType::Grid)
		{
			// A grid child names its CELL, not a size: the cell is the slot, the
			// way a box's slot is. -1 means "the next free one", which is what a
			// form wants — fill it top to bottom and never type a coordinate.
			int cell[2] = { n->gridColumn, n->gridRow };
			detailLabel("Cell (col, row)");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::DragInt2("##Cell (col, row)", cell, 0.1f, -1, 999))
			{ n->gridColumn = cell[0] < -1 ? -1 : cell[0];
			  n->gridRow    = cell[1] < -1 ? -1 : cell[1]; edit = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Cell (col, row)");
			int span[2] = { n->gridColumnSpan, n->gridRowSpan };
			detailLabel("Span (cols, rows)");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::DragInt2("##Span (cols, rows)", span, 0.1f, 1, 99))
			{ n->gridColumnSpan = span[0] < 1 ? 1 : span[0];
			  n->gridRowSpan    = span[1] < 1 ? 1 : span[1]; edit = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Span (cols, rows)");
			slotAlignRows(/*withH=*/true);
			// Its own size is read by an `auto` track and by any axis whose
			// alignment is not Fill — everywhere else the cell decides — so it
			// stays editable and says when it is the cell that wins.
			edit |= EditorWidgets::Row::dragFloat2("Size", &n->sizeX, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			if (n->slotHAlign == UISlotHAlign::Fill && n->slotVAlign == UISlotVAlign::Fill)
				ImGui::TextDisabled("Only an \"auto\" track reads this size.");
			edit |= EditorWidgets::Row::dragFloat2("Pivot", &n->pivotX, 0.01f, 0.0f, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		else if (layoutParent->type() == UIWidgetType::WrapBox)
		{
			slotAlignRows(/*withH=*/false);
			edit |= EditorWidgets::Row::dragFloat("Width",  &n->sizeX, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			edit |= EditorWidgets::Row::dragFloat("Height", &n->sizeY, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			edit |= EditorWidgets::Row::dragFloat2("Pivot", &n->pivotX, 0.01f, 0.0f, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		else {
		edit |= EditorWidgets::Row::dragFloat("Slot Fill", &n->slotFill, 0.05f, 0.0f, 100.0f);
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		if (n->slotFill < 0.0f) n->slotFill = 0.0f;
		// The tooltip that stood here named the axis ("keep my own height") and
		// the entry cannot, since it is one sentence for both. Worth the trade:
		// the entry is also what F1 opens, and the axis is on screen anyway.
		slotAlignRows(/*withH=*/true);
		// A size field is offered exactly where the layout reads it. Along the
		// axis that is a slot that does not fill, or a filling one whose
		// alignment keeps the child's own size; across it, any alignment but
		// Fill. Offering the other one would be a number the next frame
		// overwrites — the rule the stretched-anchor fields follow below.
		const bool alongOwn  = n->slotFill <= 0.0f
			|| (vert ? n->slotVAlign != UISlotVAlign::Fill : n->slotHAlign != UISlotHAlign::Fill);
		const bool acrossOwn = vert ? n->slotHAlign != UISlotHAlign::Fill
		                            : n->slotVAlign != UISlotVAlign::Fill;
		const bool showW = vert ? acrossOwn : alongOwn;
		const bool showH = vert ? alongOwn  : acrossOwn;
		if (showW)
		{
			edit |= EditorWidgets::Row::dragFloat("Width",  &n->sizeX, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		if (showH)
		{
			edit |= EditorWidgets::Row::dragFloat("Height", &n->sizeY, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		edit |= EditorWidgets::Row::dragFloat2("Pivot", &n->pivotX, 0.01f, 0.0f, 1.0f);
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		} // end of the stacked-box branch
	}
	else
	{

	// A stretched axis is not authored as "position and size": the element has
	// no size of its own there, it has two margins from the anchored edges. So
	// the two fields ARE the margins on that axis, and stay position/size on
	// the axis that is still a point. This is what "anchored to a whole side"
	// means in practice, and it is why the fields have to change with the
	// anchor rather than the anchor quietly redefining what they mean.
	const bool stretchX = n->anchorMaxX > n->anchorMinX + 1e-4f;
	const bool stretchY = n->anchorMaxY > n->anchorMinY + 1e-4f;
	{
		float left, right, top, bottom;
		HE::uiAnchorInsetsX(*n, left, right);
		HE::uiAnchorInsetsY(*n, top, bottom);

		if (stretchX && stretchY)
		{
			float lt[2] = { left, top }, rb[2] = { right, bottom };
			bool changed = EditorWidgets::Row::dragFloat2("Offset TL", lt, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			changed |= EditorWidgets::Row::dragFloat2("Offset BR", rb, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			if (changed)
			{
				HE::uiSetAnchorInsetsX(*n, lt[0], rb[0]);
				HE::uiSetAnchorInsetsY(*n, lt[1], rb[1]);
				edit = true;
			}
		}
		else if (stretchX)
		{
			float lr[2] = { left, right };
			if (EditorWidgets::Row::dragFloat2("Left/Right", lr, 1.0f))
			{ HE::uiSetAnchorInsetsX(*n, lr[0], lr[1]); edit = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			edit |= EditorWidgets::Row::dragFloat("Position Y", &n->posY, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			edit |= EditorWidgets::Row::dragFloat("Height", &n->sizeY, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		else if (stretchY)
		{
			edit |= EditorWidgets::Row::dragFloat("Position X", &n->posX, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			edit |= EditorWidgets::Row::dragFloat("Width", &n->sizeX, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			float tb[2] = { top, bottom };
			if (EditorWidgets::Row::dragFloat2("Top/Bottom", tb, 1.0f))
			{ HE::uiSetAnchorInsetsY(*n, tb[0], tb[1]); edit = true; }
			committed |= ImGui::IsItemDeactivatedAfterEdit();
		}
		else
		{
			edit |= EditorWidgets::Row::dragFloat2("Position", &n->posX, 1.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			// An element that sizes itself to its content owns those numbers:
			// showing them editable would be offering a value that is
			// overwritten before it is ever drawn. The element answers which
			// axes that is (autoSizedAxes) rather than one property being read
			// here, because the answer differs per type and per switch — a
			// wrapping label authors its width and measures only its height.
			const int measured = n->autoSizedAxes();
			// Disabled only when BOTH are measured: half a DragFloat2 cannot be
			// greyed, and greying the pair would take away a number the author
			// still owns.
			ImGui::BeginDisabled(measured == (HE::UIElement::kAxisX | HE::UIElement::kAxisY));
			edit |= EditorWidgets::Row::dragFloat2("Size", &n->sizeX, 1.0f, 1.0f, 10000.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::EndDisabled();
			if (measured == (HE::UIElement::kAxisX | HE::UIElement::kAxisY))
				ImGui::TextDisabled("Measured from the content (Min/Max Size below).");
			else if (measured & HE::UIElement::kAxisX)
				ImGui::TextDisabled("The width is measured from the content.");
			else if (measured & HE::UIElement::kAxisY)
				ImGui::TextDisabled("The height is measured from the content.");
		}
	}
	edit |= EditorWidgets::Row::dragFloat2("Pivot", &n->pivotX, 0.01f, 0.0f, 1.0f);
	committed |= ImGui::IsItemDeactivatedAfterEdit();

	// Anchor: the UMG 4×4 grid. The first three rows and columns are the nine
	// points the anchor has always been; the fourth of each stretches the
	// element across that whole axis of its parent — a complete side, and both
	// together the whole available space. Each cell draws what it does: a dot,
	// a bar along the side it spans, or a filled square. Its name goes above it
	// like every other row's.
	ImGui::TextUnformatted("Anchor");
	ImGui::BeginGroup();
	{
		const int   current = HE::uiAnchorPresetOf(*n);
		const float cell    = 22.0f;
		ImDrawList* dl      = ImGui::GetWindowDrawList();
		for (int row = 0; row < 4; ++row)
		{
			for (int col = 0; col < 4; ++col)
			{
				if (col > 0) ImGui::SameLine();
				const int a = row * 4 + col;
				const bool active = current == a;
				if (active) ImGui::PushStyleColor(ImGuiCol_Button,
					ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
				char id[16]; std::snprintf(id, sizeof id, "##a%d", a);
				if (ImGui::Button(id, ImVec2(cell, cell)))
				{
					// Keep the element where it is: only what happens when the
					// parent resizes changes.
					HE::uiReanchorKeepingRect(st.tree, *n, a);
					committed = true;
				}
				if (active) ImGui::PopStyleColor();

				// The marker: 0..1 inside the cell, mapping the anchor rect.
				float x0, y0, x1, y1;
				HE::uiAnchorPresetRect(a, x0, y0, x1, y1);
				const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
				const float pad = 5.0f;
				const ImVec2 in0(mn.x + pad, mn.y + pad), in1(mx.x - pad, mx.y - pad);
				const ImVec2 p0(in0.x + x0 * (in1.x - in0.x), in0.y + y0 * (in1.y - in0.y));
				const ImVec2 p1(in0.x + x1 * (in1.x - in0.x), in0.y + y1 * (in1.y - in0.y));
				const ImU32 markCol = IM_COL32(255, 170, 40, active ? 255 : 190);
				if (x0 == x1 && y0 == y1) dl->AddCircleFilled(p0, 2.5f, markCol);
				else if (x0 == x1)        dl->AddLine(p0, p1, markCol, 2.0f);
				else if (y0 == y1)        dl->AddLine(p0, p1, markCol, 2.0f);
				else                      dl->AddRectFilled(p0, p1, IM_COL32(255, 170, 40, active ? 200 : 120));
			}
		}
	}
	ImGui::EndGroup();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Where in the parent this element hangs.\n"
		                  "The last row and column stretch it across that whole\n"
		                  "side; the bottom-right cell fills the parent entirely.\n"
		                  "Re-anchoring keeps the element exactly where it is.");
	} // end of the anchored (non-box-child) branch

	// ── The floor and the ceiling ────────────────────────────────────────────
	// Below both branches on purpose: a bound is the one size rule that means
	// the same thing whoever does the placing. In a box the box decides the
	// extent and these hold it; on an anchor the anchor does and these hold it;
	// with Size To Content the measurement does. That is why they are not up in
	// the branch that draws "Size", where they would look like a property of
	// authored sizes only.
	edit |= EditorWidgets::Row::dragFloat2("Min Size", &n->minSizeX, 1.0f, 0.0f, 10000.0f);
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	edit |= EditorWidgets::Row::dragFloat2("Max Size", &n->maxSizeX, 1.0f, 0.0f, 10000.0f);
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	if (n->minSizeX < 0.0f) n->minSizeX = 0.0f;
	if (n->minSizeY < 0.0f) n->minSizeY = 0.0f;
	if (n->maxSizeX < 0.0f) n->maxSizeX = 0.0f;
	if (n->maxSizeY < 0.0f) n->maxSizeY = 0.0f;

	// The four tooltips that stood here are entries now, so F1 reaches them too.
	int layer = n->layer;
	if (EditorWidgets::Row::dragInt("Layer", &layer, 1.0f)) { n->layer = layer; edit = true; }
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	if (EditorWidgets::checkbox("Visible", &n->visible)) committed = true;
	if (!EditorWidgets::Row::inlineActive()) ImGui::SameLine();   // see Flip above
	if (EditorWidgets::checkbox("Enabled", &n->enabled)) committed = true;
	edit |= EditorWidgets::Row::dragFloat("Rotation", &n->rotation, 0.5f, -360.0f, 360.0f,
	                                      "%.1f\xc2\xb0");
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	edit |= EditorWidgets::Row::sliderFloat("Opacity", &n->renderOpacity, 0.0f, 1.0f);
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	} // end of the Layout section

	// ── Which style of the theme this element follows ────────────────────────
	// One control for the element's whole look, above the values it decides.
	// Binding property by property still exists — it is the small button beside
	// each value — but it is the exception now, not the way you theme a button.
	if (DetailSection themeSection("Theme", true); themeSection.open)
	{
		const std::string typeStyle = n->typeName();

		// Whether the theme dresses this element at all, and — when it does not
		// follow its own type — which style by name it points at instead. The
		// list is whatever the theme in the toolbar holds right now, so switching
		// the preview theme switches what can be picked here.
		const std::string shown = !n->themeStyled ? std::string("None")
			: n->themeStyle.empty() ? typeStyle : n->themeStyle;
		detailLabel("Style");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool open = ImGui::BeginCombo("##Style", shown.c_str());
		if (!open) EditorWidgets::helpForLabel("Style");
		if (open)
		{
			if (ImGui::Selectable("None (this element decides for itself)", !n->themeStyled))
			{ n->themeStyled = false; committed = true; }
			// The style named after the element's own TYPE: "dress this like the
			// project's buttons", and the default for anything newly placed.
			if (ImGui::Selectable(typeStyle.c_str(),
			                      n->themeStyled && n->themeStyle.empty()))
			{ n->themeStyled = true; n->themeStyle.clear(); committed = true; }
			// Everything the theme calls something else. Variants ("Button.success")
			// are NOT offered here — they are picked as a Tag below, because a
			// variant of another type is not a thing this element can be. Their
			// names are the author's, so the help audit cannot see them, and
			// there is nothing to explain: the entry is the style's name.
			if (g_previewTheme)
			{
				// Only styles with a name of their OWN. Another type's style is
				// not something this element can claim — under the cascade a
				// selector belongs to its type — and after the theme editor's
				// "Add Every Value" there are eighteen of those to scroll past.
				auto isTypeName = [](const std::string& k)
				{
					for (HE::UIWidgetType t : HE::uiWidgetTypeRegistry())
						if (k == HE::uiWidgetTypeName(t)) return true;
					return false;
				};
				bool ruled = false;
				for (const auto& [key, style] : g_previewTheme->styles)
				{
					if (isTypeName(key) || !HE::uiThemeSelectorTag(key).empty()) continue;
					if (!ruled) { ImGui::Separator(); ruled = true; }
					if (ImGui::Selectable(key.c_str(),
					                      n->themeStyled && n->themeStyle == key))
					{ n->themeStyled = true; n->themeStyle = key; committed = true; }
				}
			}
			ImGui::EndCombo();
		}

		// ── The tag: which KIND of its type this element is ──────────────────
		// "Button.success". The list is what the theme defines for this type, so
		// a tag is picked from what exists rather than typed from memory — and an
		// element that carries one still takes everything its plain type says.
		const std::vector<std::string> tags =
			g_previewTheme ? g_previewTheme->tagsFor(typeStyle) : std::vector<std::string>();
		ImGui::BeginDisabled(!n->themeStyled);
		detailLabel("Tag");
		ImGui::SetNextItemWidth(-FLT_MIN);
		const bool tagOpen = ImGui::BeginCombo("##Tag",
			n->themeTag.empty() ? "(none)" : n->themeTag.c_str());
		if (!tagOpen) EditorWidgets::helpForLabel("Tag");
		if (tagOpen)
		{
			if (ImGui::Selectable("(none)", n->themeTag.empty()))
			{ n->themeTag.clear(); committed = true; }
			for (const std::string& tag : tags)
				if (ImGui::Selectable(tag.c_str(), n->themeTag == tag))
				{ n->themeTag = tag; committed = true; }
			// A tag the theme no longer defines stays pickable so it can be SEEN;
			// dropping it silently is how an element ends up carrying a word
			// nobody can find.
			if (!n->themeTag.empty() &&
			    std::find(tags.begin(), tags.end(), n->themeTag) == tags.end())
				ImGui::Selectable((n->themeTag + " (not in this theme)").c_str(), true);
			ImGui::EndCombo();
		}
		ImGui::EndDisabled();

		const int decided = n->themeStyled && g_previewTheme
			? static_cast<int>(HE::uiThemeDecidedProps(*n, *g_previewTheme).size()) : 0;
		// "On this panel", not "below": the element's own section stands above.
		if (!n->themeStyled)
			ImGui::TextDisabled("Every value on this panel is this element's own.");
		else if (decided > 0)
			ImGui::TextDisabled("%d value%s on this panel come%s from the theme.", decided,
			                    decided == 1 ? "" : "s", decided == 1 ? "s" : "");
		else
			// Not an error: pointing an element at a style is half the work, and
			// the theme editor is where the other half happens.
			ImGui::TextDisabled("The theme decides nothing about this element yet.");
	}

	// "Schicht 0": the style of the element's own surface. Only where there IS
	// one — the same question the material slot asks, and the reason a Text
	// label is not offered a border that would outline nothing.
	// Folded by default: most elements keep the theme's surface.
	if (n->hasSurfaceStyle())
		if (DetailSection surfaceSection("Surface", false); surfaceSection.open)
			drawSurfaceStyle(st, *n, edit, committed);

	// Material slot (only types that expose one — text runs have no quad).
	// Folded: a material replaces everything above it, which is the exception.
	if (n->hasMaterialSlot())
		// …but open once there IS one: its parameters are rows to work with.
		if (DetailSection materialSection("Material", !n->material.empty() || !n->partMaterials.empty());
		    materialSection.open)
		{
			const std::string materialBefore = n->material;
			committed |= assetSlot(ctx, "Material", n->material,
			                       HE::AssetType::Material, "mat", &isUiDomainMaterial);
			// Another material: the old one's values would silently land on
			// parameters of the same name.
			if (n->material != materialBefore) n->materialParams.clear();
			ImGui::TextDisabled("Only User Interface materials are offered here.");
			if (!n->material.empty() && !isUiDomainMaterial(ctx, n->material))
				ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
					"This is a Surface material: it will not draw correctly here.");
			drawMaterialParams(ctx, *n, edit, committed);
			// The type's other parts (UIElement::materialParts), one slot each.
			// Literal labels, so each has its help entry.
			static const struct { const char* part; const char* label; } kPartRows[] = {
				{ "Track", "Track Material" }, { "Handle", "Handle Material" }, { "Mark", "Mark Material" } };
			for (const char* part : n->materialParts())
				for (const auto& row : kPartRows)
				{
					if (std::strcmp(row.part, part) != 0) continue;
					auto it = std::find_if(n->partMaterials.begin(), n->partMaterials.end(),
					                       [&](const UIElement::PartMaterial& p) { return p.part == part; });
					std::string path = it != n->partMaterials.end() ? it->material : std::string();
					if (!assetSlot(ctx, row.label, path, HE::AssetType::Material, row.label, &isUiDomainMaterial))
						continue;
					if (it != n->partMaterials.end()) it->material = path;
					else n->partMaterials.push_back({ part, path, {} });
					committed = true;
				}
		}

	// What the element does when hovered, pressed, focused or disabled
	// (UIElement::stateEffects). Picking a state here also switches the
	// toolbar's State preview to it, so the canvas shows what is being edited.
	if (DetailSection fxSection("Effects", false); fxSection.open)
	{
		HE::Ed::Help::Scope helpScope("UI Widget Effects");
		if (st.fxShownFor != n->id) { st.fxShownFor = n->id; std::memset(st.fxShown, 0, sizeof(st.fxShown)); }
		static const char* const kStates[] = { "Hovered", "Pressed", "Focused", "Disabled" };
		if (EditorWidgets::Row::combo("State", &st.fxState, kStates, 4)) st.previewState = st.fxState + 1;
		st.fxState = std::clamp(st.fxState, 0, 3);
		HE::UIStateEffect& fx = n->stateEffects[st.fxState];
		uint8_t& shown = st.fxShown[st.fxState];
		const bool slot = n->hasMaterialSlot();   // Glow and Sheen need one (see UIStateEffect)

		enum { Tint, Scale, Offset, Desaturate, Glow, Sheen, kFxRows };
		static const char* const kNames[kFxRows] = { "Tint", "Scale", "Offset", "Desaturate", "Glow", "Sheen" };
		const bool active[kFxRows] = { fx.tint.a > 0.0f, fx.scale != 1.0f,
		                               fx.offsetX != 0.0f || fx.offsetY != 0.0f,
		                               fx.desaturate > 0.0f, fx.glow.a > 0.0f, fx.sheen > 0.0f };
		auto reset = [&](int row, bool on)
		{
			const HE::UIStateEffect neutral;
			switch (row)
			{
			case Tint:       fx.tint = on ? glm::vec4(1.0f, 1.0f, 1.0f, 0.3f) : neutral.tint; break;
			case Scale:      fx.scale = on ? 1.05f : 1.0f; break;
			case Offset:     fx.offsetX = 0.0f; fx.offsetY = on ? -2.0f : 0.0f; break;
			case Glow:       fx.glow = on ? glm::vec4(1.0f, 1.0f, 1.0f, 0.8f) : neutral.glow; break;
			case Sheen:      fx.sheen = on ? 0.6f : 0.0f; break;
			case Desaturate: fx.desaturate = on ? 1.0f : 0.0f; break;
			}
			if (on) shown |= 1u << row; else shown &= ~(1u << row);
			committed = true;
		};
		bool any = false;
		for (int row = 0; row < kFxRows; ++row)
		{
			if (!active[row] && !(shown & (1u << row))) continue;
			if (row >= Glow && !slot) continue;
			any = true;
			ImGui::PushID(row);
			switch (row)
			{
			case Tint:       edit |= EditorWidgets::Row::colorEdit4("Tint", &fx.tint.x); break;
			case Scale:      edit |= EditorWidgets::Row::sliderFloat("Scale", &fx.scale, 0.5f, 1.5f); break;
			case Offset:     edit |= EditorWidgets::Row::dragFloat2("Offset", &fx.offsetX, 0.5f); break;
			case Glow:       edit |= EditorWidgets::Row::colorEdit4("Glow", &fx.glow.x); break;
			case Sheen:      edit |= EditorWidgets::Row::sliderFloat("Sheen", &fx.sheen, 0.0f, 1.0f); break;
			case Desaturate: edit |= EditorWidgets::Row::sliderFloat("Desaturate", &fx.desaturate, 0.0f, 1.0f); break;
			}
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			if (EditorWidgets::smallButton("Remove")) reset(row, false);
			ImGui::PopID();
		}
		if (!any) ImGui::TextDisabled("No effect in this state.");
		if (EditorWidgets::button("Add Effect")) ImGui::OpenPopup("##addfx");
		if (ImGui::BeginPopup("##addfx"))
		{
			for (int row = 0; row < kFxRows; ++row)
			{
				if (active[row] || (shown & (1u << row)) || (row >= Glow && !slot)) continue;
				if (EditorWidgets::menuItem(kNames[row])) reset(row, true);
			}
			ImGui::EndPopup();
		}
		if (slot && fx.needsShader() && !n->material.empty())
			ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f),
				"The element's Material replaces Glow and Sheen.");
		// One time for all four states, and for the built-in hover colours too.
		edit |= EditorWidgets::Row::sliderFloat("Transition", &n->transition, 0.0f, 2.0f, "%.2f s");
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		// Hover and press only reach an element that takes the pointer; a
		// button does already, a panel has to be told.
		if (EditorWidgets::checkbox("Takes Pointer", &n->takesPointer)) committed = true;
	}

	// A property fed by a variable of this widget's graph, or offered to the
	// page that embeds the widget as a parameter — both without a node.
	if (DetailSection bindSection("Bindings", false); bindSection.open)
	{
		HE::Ed::Help::Scope helpScope("UI Widget Bindings");
		std::string unbind;
		for (const auto& [prop, var] : n->varBindings)
		{
			ImGui::PushID(prop.c_str());
			// A variable that was renamed or deleted reads as 0 at run time,
			// which for a Value or an Opacity is an element that vanished.
			const bool known = std::any_of(st.graph.variables.begin(), st.graph.variables.end(),
				[&](const HorizonCode::Variable& gv) { return gv.name == var; });
			if (known) ImGui::Text("%s  =  variable %s", prop.c_str(), var.c_str());
			else ImGui::TextColored(ImVec4(0.86f, 0.48f, 0.12f, 1.0f), "%s  =  variable %s (missing)",
			                        prop.c_str(), var.c_str());
			ImGui::SameLine();
			if (EditorWidgets::smallButton("Remove")) unbind = prop;
			ImGui::PopID();
		}
		if (!unbind.empty()) { n->setVarBinding(unbind, ""); committed = true; }
		// Shown, not edited: a parameter belongs to the widget and is renamed
		// and removed in its Parameters list.
		for (const HE::UIWidgetParam& p : st.tree.params)
			if (p.elementId == n->id)
				ImGui::TextDisabled("%s  =  parameter %s", p.property.c_str(), p.name.c_str());

		if (EditorWidgets::button("Add Binding")) ImGui::OpenPopup("##addbind");
		if (ImGui::BeginPopup("##addbind"))
		{
			for (const UIPropDesc& pd : n->allProperties())
			{
				// A list has no single value to bind, and a property that decides
				// the material may build a shader for every new value. A picture is
				// only looked up.
				if (pd.type == UIPropType::StringList ||
				    (HE::uiPropChangesAssets(pd.name) && pd.name != "Texture")) continue;
				if (!ImGui::BeginMenu(pd.name.c_str())) continue;
				for (const HorizonCode::Variable& v : st.graph.variables)
				{
					HorizonCode::Value probe; probe.type = v.type; probe.isArray = v.isArray;
					HE::UIPropValue ignored;
					if (!uiPropFromScriptValue(probe, pd.type, ignored)) continue;
					if (ImGui::MenuItem(v.name.c_str(), nullptr, n->varBindingFor(pd.name) == v.name))
					{ n->setVarBinding(pd.name, v.name); committed = true; }
				}
				ImGui::Separator();
				if (EditorWidgets::menuItem("New Parameter"))
				{
					// Named after the property, numbered until it is free.
					std::string name = pd.name;
					for (int k = 2; std::any_of(st.tree.params.begin(), st.tree.params.end(),
					         [&](const HE::UIWidgetParam& p) { return p.name == name; }); ++k)
						name = pd.name + " " + std::to_string(k);
					st.tree.params.push_back({ name, n->id, pd.name, {} });
					committed = true;
				}
				ImGui::EndMenu();
			}
			ImGui::EndPopup();
		}
		if (st.graph.variables.empty())
			ImGui::TextDisabled("This widget's graph has no variables yet.");
	}

	// Pointer interaction: hit-testability + the cursor shown on hover. Folded,
	// like Surface: the defaults are what almost every element wants.
	if (DetailSection interactionSection("Interaction", false); interactionSection.open)
	{
	HE::Ed::Help::Scope helpScope("UI Widget");   // the Effects section above has its own
	if (EditorWidgets::checkbox("Hit Testable", &n->hitTestable)) committed = true;
	// Directly under it, and deliberately not phrased as its opposite: this is
	// the other thing a press here can mean, and the two are independent.
	if (EditorWidgets::checkbox("Window Drag", &n->windowDrag)) committed = true;
	if (EditorWidgets::checkbox("Clip Children", &n->clipChildren)) committed = true;
	if (EditorWidgets::checkbox("Focus Frame", &n->focusFrame)) committed = true;
	// Beside the focus frame, because both are about the keyboard and this is
	// the one row that says where Tab goes next. 0 = the order of the tree on
	// the left, which is what an author reads anyway.
	if (EditorWidgets::Row::inputInt("Tab Index", &n->tabIndex)) committed = true;
	// One per widget, so ticking it here takes it from wherever it was.
	if (n->interactive())
	{
		bool start = st.tree.startFocus == n->id;
		if (EditorWidgets::checkbox("Start Focus", &start))
		{ st.tree.startFocus = start ? n->id : 0; committed = true; }
	}
	if (EditorWidgets::checkbox("Accepts Drop", &n->acceptsDrop)) committed = true;
	if (EditorWidgets::checkbox("Draggable", &n->draggable)) committed = true;
	if (n->draggable)
		if (EditorWidgets::Row::inputText("Drag Payload", &n->dragPayload)) committed = true;
	detailLabel("Hover Cursor");
	ImGui::SetNextItemWidth(-FLT_MIN);
	const bool cursorOpen = ImGui::BeginCombo("##Hover Cursor", HE::uiCursorName(n->hoverCursor));
	if (!cursorOpen) EditorWidgets::helpForLabel("Hover Cursor");
	if (cursorOpen)
	{
		for (int c = 0; c < (int)HE::UICursor::COUNT; ++c)
			if (ImGui::Selectable(HE::uiCursorName((HE::UICursor)c), (int)n->hoverCursor == c))
			{ n->hoverCursor = (HE::UICursor)c; committed = true; }
		ImGui::EndCombo();
	}
	// The three sounds of something you can use. Paths to audio assets; the
	// preview in the designer stays silent, a running widget plays them.
	if (n->interactive())
	{
		committed |= assetSlot(ctx, "Hover Sound", n->hoverSound, HE::AssetType::Audio, "hoversnd");
		committed |= assetSlot(ctx, "Click Sound", n->clickSound, HE::AssetType::Audio, "clicksnd");
		committed |= assetSlot(ctx, "Focus Sound", n->focusSound, HE::AssetType::Audio, "focussnd");
	}

	// What the element says about itself after the pointer has rested on it.
	// Here rather than among the type's own properties because every element can
	// have one — a tooltip is a sentence about a control, not a kind of control.
	{
		char buf[512];
		const std::size_t n2 = std::min(n->tooltip.size(), sizeof(buf) - 1);
		std::memcpy(buf, n->tooltip.c_str(), n2);
		buf[n2] = '\0';
		if (EditorWidgets::Row::inputText("Tooltip", buf, sizeof(buf)))
		{ n->tooltip = buf; edit = true; }
		committed |= ImGui::IsItemDeactivatedAfterEdit();
	}
	} // end of the Interaction section

	for (const auto& [name, was] : before)
	{
		const HE::UIPropValue is = n->getPropAny(name);
		if (was.f == is.f && was.i == is.i && was.b == is.b && was.v2 == is.v2 &&
		    was.col == is.col && was.s == is.s && was.list == is.list) continue;
		for (int id : st.selectedMore)
			if (UIElement* m = st.tree.find(id))
				for (const UIPropDesc& d : m->allProperties())
				{
					if (d.name != name || d.type != is.type) continue;
					// A pair (Position, Size…) is two fields: only the one that
					// was changed goes over, or setting X would stack them on one Y.
					HE::UIPropValue to = is;
					if (is.type == UIPropType::Vec2)
					{
						to = m->getPropAny(name);
						if (was.v2.x != is.v2.x) to.v2.x = is.v2.x;
						if (was.v2.y != is.v2.y) to.v2.y = is.v2.y;
					}
					m->setPropAny(name, to);
					break;
				}
		edit = true;
	}

	if (edit) st.dirty = true;
	if (committed) commitEdit(st, ctx);
}

// Forward-declared so the Designer details can spawn graph event nodes.
void addOrFocusEvent(State& st, AppContext& ctx, const std::string& eventName,
                     const UIEventDesc& desc, int elem);

// Events section shown under the selected element in the Designer — each button
// adds (or focuses) the matching event node in the logic graph and jumps to
// Graph mode (Unreal-style "add event → wire it up in the graph"). Events come
// from the element type's events() list.
// ── The selected key, edited where it was clicked ────────────────────────────
// This row is what replaced the round trip through the details panel. Clicking a
// key puts the playhead on it, so the canvas already shows the moment whose
// value stands in this field: change the number and the picture changes with it,
// which is the shortest loop an animation editor can have.
void drawKeyEditor(State& st, AppContext& ctx, HE::UIAnimClip& clip)
{
	// Its own scope although its only caller already opened the same one: a
	// helper that relies on the scope of whoever called it is a helper whose
	// tooltips move when it is called from somewhere else, and the coverage
	// audit reads it where it stands rather than where it runs.
	HE::Ed::Help::Scope helpScope("UI Timeline");
	ImGui::Separator();
	const bool haveTrack = st.trackSel >= 0 && st.trackSel < static_cast<int>(clip.tracks.size());
	if (!haveTrack || st.keySel < 0 ||
	    st.keySel >= static_cast<int>(clip.tracks[st.trackSel].keys.size()))
	{
		// The bar above already says to pick a track or a key; a second line
		// saying it again only appears once a track is picked.
		if (haveTrack) ImGui::TextDisabled("Click a key to edit its value here.");
		return;
	}
	HE::UIAnimTrack& tr  = clip.tracks[st.trackSel];
	HE::UIAnimKey&   key = tr.keys[st.keySel];

	bool edited = false, committed = false;

	// Speeds relative to what is being dragged. A fixed 5 ms per pixel is a
	// crawl across a ten-second clip and, on the value side, a fixed 0.5 per
	// pixel throws a 0..1 opacity to -7 or 12 in one flick — which the element
	// clamps, so the fade it was meant to be looks like a pop (Thema 107).
	ImGui::SetNextItemWidth(110.0f);
	if (ImGui::DragFloat("Time", &key.time, std::max(clip.duration / 200.0f, 0.001f),
	                     0.0f, clip.duration, "%.3f s"))
	{
		// The playhead rides along, so the canvas keeps showing the key being
		// moved rather than the instant it has just left.
		key.time = std::clamp(key.time, 0.0f, clip.duration);
		st.playhead = key.time;
		edited = true;
	}
	committed |= ImGui::IsItemDeactivatedAfterEdit();
	EditorWidgets::helpForLabel("Time");

	// Deliberately NOT re-sorted afterwards: the index this row is holding
	// would move under it mid-drag. Evaluation does not depend on the order
	// (see uiAnimEvaluate), so the only cost is a file whose keys are listed
	// out of order, and the only gain would be tidiness nobody sees.
	ImGui::SameLine(); ImGui::SetNextItemWidth(220.0f);
	switch (key.value.type)
	{
	case UIPropType::Float:
	{
		// The property's own range where it has one (Render Opacity 0..1): the
		// field then cannot hold a number the element would only clamp away.
		float lo = 0.0f, hi = 0.0f;
		if (const UIElement* e = st.tree.find(tr.element))
			for (const UIPropDesc& pd : e->allProperties())
				if (pd.name == tr.prop) { lo = pd.minV; hi = pd.maxV; break; }
		const bool ranged = lo < hi;
		if (ImGui::DragFloat("Value", &key.value.f, ranged ? (hi - lo) / 200.0f : 0.5f,
		                     lo, hi, "%.3f",
		                     ranged ? ImGuiSliderFlags_AlwaysClamp : ImGuiSliderFlags_None))
			edited = true;
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		EditorWidgets::helpForLabel("Value");
		break;
	}
	case UIPropType::Color:
		if (ImGui::ColorEdit4("Value", &key.value.col.x)) edited = true;
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		EditorWidgets::helpForLabel("Value");
		break;
	case UIPropType::Vec2:
		if (ImGui::DragFloat2("Value", &key.value.v2.x, 0.5f)) edited = true;
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		EditorWidgets::helpForLabel("Value");
		break;
	case UIPropType::Bool:
		// A switch (Visible, Enabled): on or off from this key until the next.
		// A click is the whole edit, so it commits at once.
		if (ImGui::Checkbox("Value", &key.value.b)) { edited = true; committed = true; }
		EditorWidgets::helpForLabel("Value");
		break;
	default:
		// Only reachable through a hand-edited file — Add Track offers nothing
		// else. Said out loud rather than hidden: a key you can neither see nor
		// edit is a file nobody can repair.
		ImGui::TextDisabled("(this key's type cannot be edited here)");
		break;
	}

	// A key that steps has no curve into it (uiAnimEvaluate ignores the ease),
	// so there is no Ease to offer — a choice that changes nothing is a lie.
	if (HE::uiAnimTypeInterpolates(key.value.type))
	{
		ImGui::SameLine(); ImGui::SetNextItemWidth(130.0f);
		const bool easeOpen = ImGui::BeginCombo("Ease", HE::uiEaseName(key.ease));
		if (!easeOpen) EditorWidgets::helpForLabel("Ease");
		if (easeOpen)
		{
			for (int c = 0; c < static_cast<int>(HE::UIEase::COUNT); ++c)
			{
				const auto e = static_cast<HE::UIEase>(c);
				if (ImGui::Selectable(HE::uiEaseName(e), key.ease == e))
				{ key.ease = e; committed = true; }
			}
			ImGui::EndCombo();
		}
	}

	ImGui::SameLine();
	if (EditorWidgets::dangerSmallButton("Delete Key"))
	{
		tr.keys.erase(tr.keys.begin() + st.keySel);
		st.keySel = -1;
		committed = true;
	}
	EditorWidgets::helpForLabel("Delete Key");

	if (edited) st.dirty = true;
	if (committed) commitEdit(st, ctx);
}

// ── Panel sizes ──────────────────────────────────────────────────────────────
// The designer's three side panels - hierarchy/palette on the left, details on the
// right, the timeline under the canvas - are as wide (or high) as the user drags
// them, in BOTH views, and the sizes outlive the widget and the session: how much
// room the details panel wants is a property of the person and their monitor, not
// of the widget that happens to be open.
namespace PanelSize
{
	constexpr float kSplit    = 6.0f;      // the draggable gap between two panels
	constexpr float kLeftDef  = 230.0f, kLeftMin  = 140.0f;
	constexpr float kRightDef = 300.0f, kRightMin = 200.0f;
	constexpr float kTimeDef  = 210.0f, kTimeMin  = 90.0f;
	constexpr float kCanvasMin = 160.0f;   // what the canvas keeps however far a panel is dragged

	float leftW = kLeftDef, rightW = kRightDef, timelineH = kTimeDef;
	// The palette's components as rows of one line instead of tiles: the same
	// kind of preference (how much fits on this person's screen).
	bool  paletteList = false;
	bool  loaded = false;

	void load(AppContext& ctx)
	{
		if (loaded || !ctx.globalState) return;
		loaded = true;
		leftW     = ctx.globalState->getCustomConfigFloat("UIDesignerLeftW",     kLeftDef);
		rightW    = ctx.globalState->getCustomConfigFloat("UIDesignerRightW",    kRightDef);
		timelineH = ctx.globalState->getCustomConfigFloat("UIDesignerTimelineH", kTimeDef);
		paletteList = ctx.globalState->getCustomConfigBool("UIDesignerPaletteList", false);
	}

	void save(AppContext& ctx)
	{
		if (!ctx.globalState) return;
		ctx.globalState->setCustomConfigEntry("UIDesignerLeftW",     leftW);
		ctx.globalState->setCustomConfigEntry("UIDesignerRightW",    rightW);
		ctx.globalState->setCustomConfigEntry("UIDesignerTimelineH", timelineH);
		ctx.globalState->setCustomConfigEntry("UIDesignerPaletteList", paletteList);
		ctx.globalState->writeConfig();
	}

	// A drag handle between two panels. `size` is the panel it belongs to; `sign` is
	// which way dragging grows it (+1 = dragging right/down makes it bigger, -1 =
	// the opposite). The handle is drawn as a thin line that brightens under the
	// mouse; double-click puts the size back to `defaultSize`. Returns true on the
	// frame the drag ended, which is when the caller persists the result.
	bool handle(const char* id, bool vertical, float& size, float sign, float minSize,
	            float maxSize, float defaultSize)
	{
		static float s_startSize = 0.0f;
		const ImVec2 avail = ImGui::GetContentRegionAvail();
		const ImVec2 dim   = vertical ? ImVec2(kSplit, avail.y) : ImVec2(avail.x, kSplit);
		const ImVec2 p     = ImGui::GetCursorScreenPos();
		ImGui::InvisibleButton(id, dim);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
		const bool active  = ImGui::IsItemActive();
		if (ImGui::IsItemActivated()) s_startSize = size;
		bool released = false;
		if (active)
		{
			const ImVec2 d = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
			size = std::clamp(s_startSize + sign * (vertical ? d.x : d.y), minSize,
			                  std::max(minSize, maxSize));
		}
		if (ImGui::IsItemDeactivated()) released = true;
		if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		{
			size = std::clamp(defaultSize, minSize, std::max(minSize, maxSize));
			released = true;
		}
		if (hovered || active)
		{
			ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
			if (ImGui::BeginItemTooltip())
			{
				ImGui::TextUnformatted("Drag to resize, double-click to reset");
				ImGui::EndTooltip();
			}
		}
		const ImU32 col = ImGui::GetColorU32(active ? ImGuiCol_SeparatorActive
		                                    : hovered ? ImGuiCol_SeparatorHovered
		                                              : ImGuiCol_Separator);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		if (vertical)
		{
			const float x = std::floor(p.x + kSplit * 0.5f);
			dl->AddLine(ImVec2(x, p.y + 2.0f), ImVec2(x, p.y + dim.y - 2.0f), col, active || hovered ? 2.0f : 1.0f);
		}
		else
		{
			const float y = std::floor(p.y + kSplit * 0.5f);
			dl->AddLine(ImVec2(p.x + 2.0f, y), ImVec2(p.x + dim.x - 2.0f, y), col, active || hovered ? 2.0f : 1.0f);
		}
		return released;
	}
}

// ── The view of each document, remembered ────────────────────────────────────
// Zoom, pan, preview size and snapping are view state and not part of the
// widget — but closing a tab (or the editor) used to throw them away, and the
// next visit began at "fit" again. Kept per document by its absolute path (so
// two projects' "UI/Menu" do not share one), the last 48 of them, in the
// editor's config beside the panel sizes.
namespace DocView
{
	struct View { std::string path; float zoom = 1.0f, panX = 0.0f, panY = 0.0f; int preview = 0; bool snap = true; };
	std::vector<View> all;      // oldest first
	bool   loaded  = false;
	double dirtyAt = -1.0;      // ImGui time of the last change not yet written
	bool   inMemory = false;    // a test asked for the memory without a config

	void load(AppContext& ctx)
	{
		if (loaded || !ctx.globalState) return;
		loaded = true;
		const nlohmann::json j = nlohmann::json::parse(
			ctx.globalState->getCustomConfigString("UIDesignerViews", "[]"), nullptr, false);
		if (!j.is_array()) return;
		for (const auto& e : j)
			if (e.is_array() && e.size() == 6 && e[0].is_string() && e[1].is_number() && e[2].is_number() &&
			    e[3].is_number() && e[4].is_number_integer() && e[5].is_boolean())
				all.push_back({ e[0].get<std::string>(), std::clamp(e[1].get<float>(), 0.15f, 8.0f),
				                e[2].get<float>(), e[3].get<float>(), e[4].get<int>(), e[5].get<bool>() });
	}

	// A freshly loaded document takes the view it was left with.
	void apply(State& st, const std::string& path)
	{
		for (const View& v : all)
			if (v.path == path)
			{ st.zoom = v.zoom; st.pan = ImVec2(v.panX, v.panY); st.previewIndex = v.preview; st.snapOn = v.snap; }
	}

	// Every frame: note what the view is now, and write it once it has been
	// still for a second (a wheel zoom is many frames, one file write).
	void note(const State& st, const std::string& path, AppContext& ctx)
	{
		// No config to keep it in (the headless tests): nothing is remembered,
		// or one test's zoom would be the next one's first frame.
		if (!ctx.globalState && !inMemory) return;
		const View now{ path, st.zoom, st.pan.x, st.pan.y, st.previewIndex, st.snapOn };
		auto it = std::find_if(all.begin(), all.end(), [&](const View& v) { return v.path == path; });
		const bool isDefault = now.zoom == 1.0f && now.panX == 0.0f && now.panY == 0.0f && now.preview == 0 && now.snap;
		if (it == all.end() ? !isDefault
		                    : it->zoom != now.zoom || it->panX != now.panX || it->panY != now.panY ||
		                      it->preview != now.preview || it->snap != now.snap)
		{
			if (it != all.end()) all.erase(it);
			all.push_back(now);
			if (all.size() > 48) all.erase(all.begin());
			dirtyAt = ImGui::GetTime();
		}
		if (dirtyAt < 0.0 || ImGui::GetTime() - dirtyAt < 1.0 || !ctx.globalState) return;
		dirtyAt = -1.0;
		nlohmann::json j = nlohmann::json::array();
		for (const View& v : all)
			j.push_back(nlohmann::json::array({ v.path, v.zoom, v.panX, v.panY, v.preview, v.snap }));
		ctx.globalState->setCustomConfigEntry("UIDesignerViews", j.dump());
		ctx.globalState->writeConfig();
	}
}

// ── The timeline (docs/he-apps-plan.md B8) ───────────────────────────────────
// The strip under the canvas: the widget's clips, their tracks, their keys, and
// a playhead you can drag. What the animation editor of every engine looks like,
// with the vocabulary this one already has — a track is an element's property,
// a key is a value at a time, and the easing sits on the key.
//
// An animation is edited HERE, not in the details panel. That was the first
// version and it asked people to hold two documents in their head at once: the
// canvas showed the clip, the details panel wrote the widget's own values, and a
// switch between them decided which of the two you were looking at. So: with a
// clip open the canvas always shows it, a key is selected by clicking it, and
// its value is typed in this strip. The details panel goes back to being what it
// is everywhere else — the widget's authored state, seen by closing the clip.
// SameLine only while the next item still fits: the strip's bar wraps to a
// second row in a narrow dock instead of running off the right edge.
static void timelineSameLine(float nextW)
{
	const float sp    = ImGui::GetStyle().ItemSpacing.x;
	const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
	if (ImGui::GetItemRectMax().x + sp + nextW <= right) ImGui::SameLine();
}
static float timelineButtonW(const char* label)
{
	return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

// The transport's glyphs, drawn rather than spelled: "|<", ">|" and "x" in the
// body font read as text, not as the controls every timeline shows. The id
// stays the old label, so tests and the help table still find the button.
enum class TimelineGlyph { ToStart, ToEnd, Play, Stop, Remove };
static float timelineGlyphW() { return std::floor(ImGui::GetFontSize() * 1.6f); }
static bool timelineGlyphButton(const char* id, TimelineGlyph g, bool danger = false)
{
	const float  h  = ImGui::GetFontSize();   // a SmallButton's height
	// On the text baseline of the line, as SmallButton places itself
	// (ImGuiButtonFlags_AlignTextBaseLine): beside a framed field it sits lower.
	if (const float base = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset; base > 0.0f)
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + base);
	const bool   pressed = ImGui::InvisibleButton(id, ImVec2(timelineGlyphW(), h));
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	const bool   hov = ImGui::IsItemHovered(), act = ImGui::IsItemActive();
	ImDrawList*  dl = ImGui::GetWindowDrawList();
	// dangerSmallButton's red wash, so the row's Remove reads like every other one.
	const ImU32 bg = danger
		? (act ? IM_COL32(133, 41, 41, 128) : hov ? IM_COL32(168, 59, 59, 82) : IM_COL32(153, 51, 51, 51))
		: ImGui::GetColorU32(act ? ImGuiCol_ButtonActive : hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button);
	dl->AddRectFilled(a, b, bg, ImGui::GetStyle().FrameRounding);
	const ImU32  fg = danger ? IM_COL32(242, 122, 115, 255) : ImGui::GetColorU32(ImGuiCol_Text);
	const ImVec2 c(std::floor((a.x + b.x) * 0.5f), std::floor((a.y + b.y) * 0.5f));
	const float  r = std::floor(h * 0.28f);
	switch (g)
	{
	case TimelineGlyph::ToStart:
		dl->AddRectFilled(ImVec2(c.x - r - 2.0f, c.y - r), ImVec2(c.x - r, c.y + r + 1.0f), fg);
		dl->AddTriangleFilled(ImVec2(c.x + r, c.y - r), ImVec2(c.x + r, c.y + r + 1.0f), ImVec2(c.x - r + 1.0f, c.y + 0.5f), fg);
		break;
	case TimelineGlyph::ToEnd:
		dl->AddRectFilled(ImVec2(c.x + r, c.y - r), ImVec2(c.x + r + 2.0f, c.y + r + 1.0f), fg);
		dl->AddTriangleFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r - 1.0f, c.y + 0.5f), ImVec2(c.x - r, c.y + r + 1.0f), fg);
		break;
	case TimelineGlyph::Play:
		dl->AddTriangleFilled(ImVec2(c.x - r + 1.0f, c.y - r), ImVec2(c.x + r + 1.0f, c.y + 0.5f), ImVec2(c.x - r + 1.0f, c.y + r + 1.0f), fg);
		break;
	case TimelineGlyph::Stop:
		dl->AddRectFilled(ImVec2(c.x - r + 1.0f, c.y - r + 1.0f), ImVec2(c.x + r, c.y + r), fg, 1.0f);
		break;
	case TimelineGlyph::Remove:
		dl->AddLine(ImVec2(c.x - r + 1.0f, c.y - r + 1.0f), ImVec2(c.x + r, c.y + r), fg, 1.6f);
		dl->AddLine(ImVec2(c.x + r, c.y - r + 1.0f), ImVec2(c.x - r + 1.0f, c.y + r), fg, 1.6f);
		break;
	}
	return pressed;
}

void drawTimeline(State& st, AppContext& ctx, float height)
{
	HE::Ed::Help::Scope helpScope("UI Timeline");
	// NoScrollWithMouse because the wheel belongs to the lane: it zooms the
	// time axis, and a strip that scrolled its own rows instead the moment a
	// third track appeared would be zoom that works until you use it.
	ImGui::BeginChild("##uiw_timeline", ImVec2(0.0f, height), ImGuiChildFlags_Borders,
	                  ImGuiWindowFlags_NoScrollWithMouse);

	const int clipCount = static_cast<int>(st.tree.animations.size());
	if (st.clipIndex >= clipCount) { st.clipIndex = clipCount - 1; st.playhead = 0.0f; }

	// ── The bar: which clip, how long, and the transport ─────────────────────
	ImGui::SetNextItemWidth(180.0f);
	const std::string shown = st.clipIndex < 0
		? std::string("(no animation)") : st.tree.animations[st.clipIndex].name;
	const bool open = ImGui::BeginCombo("##clip", shown.c_str());
	if (!open) EditorWidgets::helpForLabel("Animation");
	if (open)
	{
		// Closing the clip is a real choice, not an absence of one: it is how
		// you get the canvas back to the widget's own values, so it has to be
		// reachable after the first animation exists.
		if (ImGui::Selectable("(none)##c", st.clipIndex < 0))
		{ st.clipIndex = -1; st.playhead = 0.0f; st.trackSel = -1; st.keySel = -1; st.clipPlaying = false; }
		for (int i = 0; i < clipCount; ++i)
			if (ImGui::Selectable((st.tree.animations[i].name + "##c").c_str(), i == st.clipIndex))
			{
				st.clipIndex = i; st.playhead = 0.0f; st.trackSel = -1; st.keySel = -1;
				st.clipPlaying = false; st.clipZoom = 1.0f; st.clipScroll = 0.0f;
			}
		ImGui::EndCombo();
	}
	ImGui::SameLine();
	if (EditorWidgets::smallButton("New")) ImGui::OpenPopup("##newclip");
	if (ImGui::BeginPopup("##newclip"))
	{
		ImGui::TextDisabled("A name for the animation");
		ImGui::SetNextItemWidth(180.0f);
		if (ImGui::InputText("##newclipname", &st.newClipName,
		                     ImGuiInputTextFlags_EnterReturnsTrue) &&
		    !st.newClipName.empty())
		{
			HE::UIAnimClip c;
			c.name = st.newClipName;
			c.duration = 1.0f;
			st.tree.animations.push_back(std::move(c));
			st.clipIndex = static_cast<int>(st.tree.animations.size()) - 1;
			st.playhead = 0.0f;
			st.trackSel = -1; st.keySel = -1;
			st.clipZoom = 1.0f; st.clipScroll = 0.0f;
			st.newClipName.clear();
			commitEdit(st, ctx);
			ImGui::CloseCurrentPopup();
		}
		ImGui::TextDisabled("(type a name, then Enter)");
		ImGui::EndPopup();
	}
	else EditorWidgets::helpForLabel("New");

	if (st.clipIndex < 0)
	{
		// None at all: the strip is this one line (see the layout), and the
		// sentence sits on it.
		if (clipCount == 0)
		{
			ImGui::SameLine();
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("No animation yet. \"New\" makes one.");
		}
		else
			EditorWidgets::hint("No animation open. A track is a property of an "
			                    "element, and a key is what that property is at a moment.");
		ImGui::EndChild();
		return;
	}
	HE::UIAnimClip& clip = st.tree.animations[st.clipIndex];

	// ── Renaming one, with the graph following it ────────────────────────────
	// The name IS the identity — a graph plays a clip by name — so a rename is
	// a retargeting job and not a text edit. This graph's own Play/Stop nodes
	// are rewritten here, and the rest of the project is ASKED about through the
	// same dialog every other HorizonCode rename uses. Nothing is rewritten
	// behind anyone's back, and nothing that names it is left unmentioned.
	timelineSameLine(timelineButtonW("Rename"));
	if (EditorWidgets::smallButton("Rename"))
	{
		st.clipRenameEdit = clip.name;
		ImGui::OpenPopup("##renameclip");
	}
	if (ImGui::BeginPopup("##renameclip"))
	{
		ImGui::TextDisabled("A new name for this animation");
		ImGui::SetNextItemWidth(180.0f);
		if (ImGui::InputText("##renameclipname", &st.clipRenameEdit,
		                     ImGuiInputTextFlags_EnterReturnsTrue) &&
		    !st.clipRenameEdit.empty())
		{
			const std::string before = clip.name;
			const std::string after  = st.clipRenameEdit;
			// Taken only when it is free: two clips of one name would make every
			// Play node ambiguous, which is the state this whole control exists
			// to keep the widget out of.
			bool taken = false;
			for (const HE::UIAnimClip& c : st.tree.animations)
				if (&c != &clip && c.name == after) taken = true;
			if (!taken && after != before)
			{
				clip.name = after;
				const HcRename::Target t{ st.relPath, HcRename::Member::Animation,
				                          before, after };
				const HcRename::Plan p = HcRename::planGraph(
					st.graph, HcRename::Role::Declares, { st.relPath }, st.relPath, {}, t);
				HcRename::apply(st.graph, p, t);
				commitEdit(st, ctx);
				HcRenameDialog::requestAfterRename(ctx, t, { st.relPath });
			}
			ImGui::CloseCurrentPopup();
		}
		ImGui::TextDisabled("(type a name, then Enter)");
		ImGui::EndPopup();
	}
	else EditorWidgets::helpForLabel("Rename");

	timelineSameLine(timelineButtonW("Delete"));
	if (EditorWidgets::dangerSmallButton("Delete"))
	{
		st.tree.animations.erase(st.tree.animations.begin() + st.clipIndex);
		st.clipIndex = -1; st.trackSel = -1; st.keySel = -1; st.clipPlaying = false;
		commitEdit(st, ctx);
		ImGui::EndChild();
		return;
	}
	EditorWidgets::helpForLabel("Delete");

	timelineSameLine(90.0f + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize("Length").x);
	ImGui::SetNextItemWidth(90.0f);
	if (ImGui::DragFloat("Length", &clip.duration, 0.05f, 0.05f, 600.0f, "%.2f s"))
	{
		st.dirty = true;
		st.playhead = std::clamp(st.playhead, 0.0f, clip.duration);
	}
	if (ImGui::IsItemDeactivatedAfterEdit()) commitEdit(st, ctx);
	EditorWidgets::helpForLabel("Length");

	timelineSameLine(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize("Loop").x);
	if (EditorWidgets::checkbox("Loop", &clip.loop)) commitEdit(st, ctx);
	// Where the animation stops having anything to say: the last key, capped by
	// the length. The designer plays to here and the lane greys out the rest,
	// so what you watch is what the runtime will run (see uiAnimPlayEnd).
	float playEnd = HE::uiAnimPlayEnd(clip);
	// The transport's two ends. "To End" goes to the end of the LENGTH, not to
	// the last key: it is how you get to the moment a fade should arrive at, and
	// a playhead parked on the last key is already somewhere you can see. With
	// it, "a key at the end" is two clicks and no aiming (Thema 107).
	// The three transport buttons move as one, so a wrap never splits them.
	const float sp = ImGui::GetStyle().ItemSpacing.x;
	timelineSameLine(timelineGlyphW() * 3.0f + sp * 2.0f);
	if (timelineGlyphButton("|<", TimelineGlyph::ToStart)) { st.playhead = 0.0f; st.clipPlaying = false; }
	EditorWidgets::helpForLabel("|<");
	ImGui::SameLine();
	if (timelineGlyphButton(st.clipPlaying ? "Stop" : "Play", st.clipPlaying ? TimelineGlyph::Stop : TimelineGlyph::Play))
	{
		st.clipPlaying = !st.clipPlaying;
		if (st.clipPlaying && st.playhead >= playEnd) st.playhead = 0.0f;
	}
	// By KEY, not by label: the button says Play or Stop depending on what it
	// would do, and a label-keyed tooltip would exist for one of the two.
	EditorWidgets::helpForKey("ui.timeline-play");
	ImGui::SameLine();
	if (timelineGlyphButton(">|", TimelineGlyph::ToEnd)) { st.playhead = clip.duration; st.clipPlaying = false; }
	EditorWidgets::helpForLabel(">|");

	// Where we are, in the unit the clip is actually in. A 400 ms hover read as
	// "0.40 s" is arithmetic the reader has to do; below two seconds the
	// interesting digits are milliseconds, above it they are not.
	auto fmtTime = [&](char* buf, size_t n, float t)
	{
		if (playEnd <= 2.0f) std::snprintf(buf, n, "%.0f ms", t * 1000.0f);
		else                 std::snprintf(buf, n, "%.2f s", t);
	};
	// Against the last key, not against the length: the second number is what
	// the reader is counting towards, and counting towards a moment nothing
	// happens at is the confusion the greyed tail beside it is also about.
	char nowTxt[24], endTxt[24];
	fmtTime(nowTxt, sizeof(nowTxt), st.playhead);
	fmtTime(endTxt, sizeof(endTxt), playEnd);
	char timeTxt[56];
	std::snprintf(timeTxt, sizeof(timeTxt), "%s / %s", nowTxt, endTxt);
	timelineSameLine(ImGui::CalcTextSize(timeTxt).x);
	ImGui::TextDisabled("%s", timeTxt);
	// The motion is over before the length is: offer to spread it across the
	// whole length. One click repairs a fade keyed 0 → 50 ms in a one-second
	// clip (Thema 107) without re-placing a key by hand, and keeps the spacing
	// of clips with more keys than two.
	if (playEnd > 0.0f && playEnd < clip.duration - 0.0005f)
	{
		timelineSameLine(timelineButtonW("Stretch to Length"));
		if (EditorWidgets::smallButton("Stretch to Length"))
		{
			const float f = clip.duration / playEnd;
			HE::uiAnimStretchToLength(clip);
			// The canvas keeps showing the same moment of the motion.
			st.playhead = std::clamp(st.playhead * f, 0.0f, clip.duration);
			st.clipPlaying = false;
			playEnd = HE::uiAnimPlayEnd(clip);
			commitEdit(st, ctx);
		}
		EditorWidgets::helpForLabel("Stretch to Length");
	}

	// The zoom controls sit here, on the bar, but they can only be APPLIED once
	// the lane's width is known a few lines further down — zooming around a
	// point needs the point in pixels. So the bar records the intent.
	int  zoomIntent = 0;
	bool zoomFit = false;
	timelineSameLine(timelineButtonW("Zoom Out") + timelineButtonW("Zoom In") + timelineButtonW("Fit") + sp * 2.0f);
	if (EditorWidgets::smallButton("Zoom Out")) zoomIntent = -1;
	EditorWidgets::helpForLabel("Zoom Out");
	ImGui::SameLine();
	if (EditorWidgets::smallButton("Zoom In")) zoomIntent = 1;
	EditorWidgets::helpForLabel("Zoom In");
	ImGui::SameLine();
	if (EditorWidgets::smallButton("Fit")) zoomFit = true;
	EditorWidgets::helpForLabel("Fit");
	if (st.clipZoom > 1.001f) { ImGui::SameLine(); ImGui::TextDisabled("%.0f%%", st.clipZoom * 100.0f); }

	// Playing here is the DESIGNER's own preview — the runtime is not involved,
	// and the editor draws every frame anyway, so it needs no pump.
	if (st.clipPlaying)
	{
		st.playhead += ImGui::GetIO().DeltaTime;
		if (st.playhead >= playEnd)
		{
			if (clip.loop && playEnd > 0.0f) st.playhead = std::fmod(st.playhead, playEnd);
			else { st.playhead = playEnd; st.clipPlaying = false; }
		}
	}

	// ── Tracks and keys ──────────────────────────────────────────────────────
	constexpr float kNameW = 208.0f;
	constexpr float kRowH  = 22.0f;
	const ImVec2 area = ImGui::GetContentRegionAvail();
	const float  laneW = std::max(60.0f, area.x - kNameW - 8.0f);
	const ImVec2 top   = ImGui::GetCursorScreenPos();
	ImDrawList*  dl    = ImGui::GetWindowDrawList();
	const float  laneL = top.x + kNameW, laneR = laneL + laneW;

	// Seconds ⇄ pixels, the one conversion everything below shares — the ruler,
	// the diamonds, the playhead and every hit test. It lives in its own header
	// because it is the one part of an animation editor that can be checked
	// without a window (see UITimelineMath.h).
	HE::Ed::UITimelineView view{ laneL, laneW, clip.duration, st.clipZoom, st.clipScroll };
	view.clampScroll();   // Length may have shrunk under a scrolled view

	// The wheel over the lane zooms at the pointer, Shift+wheel pans. Plain
	// wheel zooms rather than pans on purpose: at fit there is nothing to pan
	// to, so panning would be the gesture that does nothing most of the time.
	const ImVec2 mp = ImGui::GetIO().MousePos;
	const bool overLane = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
	                      mp.x >= laneL && mp.x <= laneR &&
	                      mp.y >= top.y && mp.y <= top.y + area.y;
	const float wheel = ImGui::GetIO().MouseWheel;
	if (overLane && wheel != 0.0f)
	{
		if (ImGui::GetIO().KeyShift)
		{ view.scroll -= wheel * view.visibleSpan() * 0.15f; view.clampScroll(); }
		else view.zoomAt(view.zoom * std::pow(1.25f, wheel), mp.x);
	}
	// The buttons zoom around the PLAYHEAD — that is what somebody pressing +
	// is looking at — falling back to the middle of the view when it is off
	// screen, because anchoring on something invisible reads as a jump.
	if (zoomIntent != 0)
	{
		const bool onScreen = st.playhead >= view.scroll &&
		                      st.playhead <= view.scroll + view.visibleSpan();
		view.zoomAt(view.zoom * (zoomIntent > 0 ? 1.5f : 1.0f / 1.5f),
		            onScreen ? view.xOf(st.playhead) : laneL + laneW * 0.5f);
	}
	if (zoomFit) { view.zoom = 1.0f; view.scroll = 0.0f; }
	// Playback follows the playhead when it runs out of the view. Scrubbing
	// deliberately does not: there the pointer IS the playhead, and a view that
	// slid under it would fight the hand holding it.
	if (st.clipPlaying) view.reveal(st.playhead);
	st.clipZoom = view.zoom; st.clipScroll = view.scroll;

	// Where a pointer on the lane is pointing, pulled onto the moments people
	// aim at: the two ends of the clip and every key (but the one being
	// dragged). A key dropped "at the end" by hand lands a few pixels short —
	// that is how the fade in Thema 107 came to end 50 ms into a one-second
	// clip. Alt lets go of the pull for the rare key that belongs right beside
	// another one.
	auto snapped = [&](float t, int skipTrack, int skipKey)
	{
		if (ImGui::GetIO().KeyAlt) return t;
		std::vector<float> targets{ 0.0f, clip.duration };
		for (int ti = 0; ti < static_cast<int>(clip.tracks.size()); ++ti)
			for (int ki = 0; ki < static_cast<int>(clip.tracks[ti].keys.size()); ++ki)
				if (ti != skipTrack || ki != skipKey)
					targets.push_back(clip.tracks[ti].keys[ki].time);
		return HE::Ed::uiTimelineSnap(t, targets, 6.0f / view.pixelsPerSecond());
	};

	// The ruler. Labels stand on the 1-2-5 rung that keeps them ~64 px apart,
	// so zooming in turns seconds into milliseconds by itself, and a half-step
	// tick without a label gives the eye something to halve.
	dl->PushClipRect(ImVec2(laneL, top.y), ImVec2(laneR, top.y + area.y), true);
	dl->AddRectFilled(ImVec2(laneL, top.y), ImVec2(laneR, top.y + 18.0f),
	                  IM_COL32(28, 26, 24, 255));
	const float step  = HE::Ed::uiTimelineTickStep(view.pixelsPerSecond());
	const float first = std::floor(view.scroll / step) * step;
	const float last  = view.scroll + view.visibleSpan();
	// Counted, not accumulated: a step of a millisecond added a thousand times
	// is not the same number as a thousand milliseconds.
	for (int n = 0; n < 4096; ++n)
	{
		const float t = first + step * static_cast<float>(n);
		if (t > last + step) break;
		if (t < -0.0001f || t > clip.duration + 0.0001f) continue;
		const float x = view.xOf(t);
		dl->AddLine(ImVec2(x, top.y), ImVec2(x, top.y + 18.0f), IM_COL32(90, 86, 80, 255));
		if (t + step * 0.5f <= clip.duration)
		{
			const float hx = view.xOf(t + step * 0.5f);
			dl->AddLine(ImVec2(hx, top.y + 11.0f), ImVec2(hx, top.y + 18.0f),
			            IM_COL32(64, 61, 57, 255));
		}
		char lbl[24];
		if (step >= 1.0f)        std::snprintf(lbl, sizeof(lbl), "%.0f s", t);
		else if (step >= 0.001f) std::snprintf(lbl, sizeof(lbl), "%.0f ms", t * 1000.0f);
		else                     std::snprintf(lbl, sizeof(lbl), "%.2f ms", t * 1000.0f);
		dl->AddText(ImVec2(x + 3.0f, top.y + 2.0f), IM_COL32(150, 145, 138, 255), lbl);
	}
	dl->PopClipRect();

	// The ruler strip takes clicks and drags: that is the scrub.
	ImGui::SetCursorScreenPos(ImVec2(laneL, top.y));
	ImGui::InvisibleButton("##ruler", ImVec2(laneW, 18.0f));
	if (ImGui::IsItemActive())
	{
		st.playhead = snapped(view.tOf(ImGui::GetMousePos().x), -1, -1);
		st.clipPlaying = false;
	}

	// One row per track, and the keys on it.
	int removeTrack = -1;
	for (int i = 0; i < static_cast<int>(clip.tracks.size()); ++i)
	{
		HE::UIAnimTrack& tr = clip.tracks[i];
		const float rowY = top.y + 20.0f + kRowH * static_cast<float>(i);
		ImGui::PushID(i);

		// The name: the element as the hierarchy shows it, then the property.
		const UIElement* e = st.tree.find(tr.element);
		const std::string label = (e ? (e->name.empty() ? std::string(e->typeName()) : e->name)
		                             : std::string("(gone)")) + "  ·  " + tr.prop;
		// The "x" is placed from the lane back, not after the name: a key at 0 ms
		// has its 12 px button centred on the lane's left edge, and the "x" is
		// submitted first, so wherever the two overlap ImGui gives the pointer to
		// the "x". Laid out after a fixed-width name it reached 9 px into the
		// lane and covered that key completely (Thema 114). The name stops a
		// full ItemSpacing short because a Selectable widens its own hit rect by
		// half of it on each side.
		const ImGuiStyle& style = ImGui::GetStyle();
		const float xW    = timelineGlyphW();
		const float xLeft = laneL - 6.0f - 3.0f - xW;
		ImGui::SetCursorScreenPos(ImVec2(top.x, rowY + 2.0f));
		if (ImGui::Selectable((label + "##t").c_str(), st.trackSel == i, 0,
		                      ImVec2(xLeft - top.x - style.ItemSpacing.x, kRowH - 4.0f)))
			{ st.trackSel = i; st.keySel = -1; }
		ImGui::SetCursorScreenPos(ImVec2(xLeft, rowY + 2.0f));
		if (timelineGlyphButton("x", TimelineGlyph::Remove, true)) removeTrack = i;
		EditorWidgets::helpForKey("UI Timeline/Remove Track");

		// The lane, and a diamond per key. Dragging one moves it in time, which
		// is the one edit a timeline has to have.
		dl->PushClipRect(ImVec2(laneL, top.y), ImVec2(laneR, top.y + area.y), true);
		dl->AddRectFilled(ImVec2(laneL, rowY), ImVec2(laneR, rowY + kRowH),
		                  st.trackSel == i ? IM_COL32(46, 42, 38, 255) : IM_COL32(34, 32, 30, 255));
		dl->PopClipRect();
		for (int k = 0; k < static_cast<int>(tr.keys.size()); ++k)
		{
			HE::UIAnimKey& key = tr.keys[k];
			const float cx = view.xOf(key.time), cy = rowY + kRowH * 0.5f;
			// A key scrolled out of the lane gets no button at all. Clipping is
			// a drawing matter; an invisible button at x = -400 would still sit
			// on top of the track NAME and eat its clicks.
			if (cx < laneL - 6.0f || cx > laneR + 6.0f) continue;
			ImGui::PushID(k);
			ImGui::SetCursorScreenPos(ImVec2(cx - 6.0f, cy - 6.0f));
			ImGui::InvisibleButton("##key", ImVec2(12.0f, 12.0f));
			const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
			const bool picked = st.trackSel == i && st.keySel == k;
			// Clicking a key goes TO it: it becomes the one the strip edits and
			// the playhead lands on its time, so the canvas shows exactly the
			// moment whose value is now in the field below. Selecting a key and
			// then editing a value belonging to some other instant is the
			// confusion this editor is meant to be free of.
			if (ImGui::IsItemActivated())
			{
				st.trackSel = i;
				st.keySel = k;
				st.playhead = key.time;
				st.clipPlaying = false;
				st.keyGrabDx = ImGui::GetMousePos().x - cx;
			}
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			{
				key.time = snapped(view.tOf(ImGui::GetMousePos().x - st.keyGrabDx), i, k);
				st.playhead = key.time;
				st.dirty = true;
				st.trackSel = i;
				st.keySel = k;
				st.keyDragged = true;
			}
			// IsItemDeactivatedAfterEdit is no use here: an InvisibleButton never
			// reports itself as EDITED, so the undo snapshot has to be hung on
			// "the drag ended and it actually moved something".
			if (ImGui::IsItemDeactivated() && st.keyDragged)
			{ st.keyDragged = false; commitEdit(st, ctx); }
			// A right-click on a key is where its curve and its removal live —
			// the two things you want on a key and nowhere else to put them.
			if (ImGui::BeginPopupContextItem("##keymenu"))
			{
				// A switch's key steps and has no easing (see drawKeyEditor).
				if (HE::uiAnimTypeInterpolates(key.value.type))
				{
					ImGui::TextDisabled("Easing into this key");
					for (int c = 0; c < static_cast<int>(HE::UIEase::COUNT); ++c)
					{
						const auto ease = static_cast<HE::UIEase>(c);
						if (ImGui::Selectable(HE::uiEaseName(ease), key.ease == ease))
						{ key.ease = ease; commitEdit(st, ctx); }
					}
					ImGui::Separator();
				}
				if (EditorWidgets::dangerMenuItem("Delete Key"))
				{
					tr.keys.erase(tr.keys.begin() + k);
					if (st.trackSel == i && st.keySel >= k) st.keySel = -1;
					commitEdit(st, ctx);
					ImGui::EndPopup();
					ImGui::PopID();
					break;
				}
				ImGui::EndPopup();
			}
			const ImU32 col = hot ? IM_COL32(255, 214, 140, 255) : IM_COL32(230, 170, 60, 255);
			const ImVec2 d[4] = { { cx, cy - 6.0f }, { cx + 6.0f, cy }, { cx, cy + 6.0f }, { cx - 6.0f, cy } };
			dl->PushClipRect(ImVec2(laneL, top.y), ImVec2(laneR, top.y + area.y), true);
			dl->AddConvexPolyFilled(d, 4, col);
			// The selected key wears a ring rather than another fill: which key
			// you are editing has to be readable next to which key the pointer
			// happens to be over, and two shades of amber are not.
			if (picked)
			{
				const ImVec2 o[4] = { { cx, cy - 9.0f }, { cx + 9.0f, cy }, { cx, cy + 9.0f }, { cx - 9.0f, cy } };
				dl->AddPolyline(o, 4, IM_COL32(255, 250, 240, 255), ImDrawFlags_Closed, 1.5f);
			}
			dl->PopClipRect();
			ImGui::PopID();
		}
		ImGui::PopID();
	}
	if (removeTrack >= 0)
	{
		clip.tracks.erase(clip.tracks.begin() + removeTrack);
		st.trackSel = -1;
		st.keySel = -1;
		commitEdit(st, ctx);
	}

	const float laneBottom = std::max(
		top.y + 20.0f + kRowH * static_cast<float>(clip.tracks.size()) + 4.0f, top.y + 40.0f);

	// After the last key the animation is over: nothing moves there any more, so
	// nothing plays there either, and the lane says so instead of leaving a
	// stretch that looks like part of the clip. The difference between "this is
	// 200 ms long" and "this is 200 ms in a two second box" is one somebody has
	// to be able to SEE, or they spend the wait wondering what is happening.
	if (playEnd < clip.duration - 0.0005f)
	{
		const float x = view.xOf(playEnd);
		dl->PushClipRect(ImVec2(laneL, top.y), ImVec2(laneR, top.y + area.y), true);
		dl->AddRectFilled(ImVec2(std::max(x, laneL), top.y), ImVec2(laneR, laneBottom),
		                  IM_COL32(16, 15, 14, 170));
		dl->AddLine(ImVec2(x, top.y), ImVec2(x, laneBottom), IM_COL32(130, 124, 114, 200));
		dl->PopClipRect();
	}

	// The playhead, over everything, carrying its own time: the ruler says where
	// the ticks are, this says where YOU are, and at a glance the two together
	// are the answer to "how far in is this".
	{
		const float x = view.xOf(st.playhead);
		dl->PushClipRect(ImVec2(laneL, top.y), ImVec2(laneR, top.y + area.y), true);
		dl->AddLine(ImVec2(x, top.y), ImVec2(x, laneBottom),
		            IM_COL32(255, 240, 200, 220), 1.5f);
		// Re-read after this frame's scrubbing and playing: the bar's copy was
		// printed before either happened, and a tag that trails the line it is
		// attached to by a frame is worse than no tag.
		fmtTime(nowTxt, sizeof(nowTxt), st.playhead);
		const ImVec2 sz = ImGui::CalcTextSize(nowTxt);
		// Kept inside the lane: a tag that hangs off the left edge at time zero
		// is unreadable exactly when the number is most obviously right.
		const float tagX = std::clamp(x + 3.0f, laneL, laneR - sz.x - 6.0f);
		dl->AddRectFilled(ImVec2(tagX, top.y), ImVec2(tagX + sz.x + 6.0f, top.y + 16.0f),
		                  IM_COL32(120, 90, 30, 235), 2.0f);
		dl->AddText(ImVec2(tagX + 3.0f, top.y + 1.0f), IM_COL32(255, 245, 225, 255), nowTxt);
		dl->PopClipRect();
	}

	// ── Adding tracks and keys ───────────────────────────────────────────────
	ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + 24.0f + kRowH *
		static_cast<float>(clip.tracks.size())));
	UIElement* sel = st.tree.find(st.selected);
	ImGui::BeginDisabled(!sel);
	if (EditorWidgets::smallButton("Add Track")) ImGui::OpenPopup("##addtrack");
	ImGui::EndDisabled();
	if (ImGui::BeginPopup("##addtrack"))
	{
		ImGui::TextDisabled("A property of the selected element");
		if (sel)
		{
			// Two passes: what glides (numbers, colours, points) first, then
			// the switches under their own heading, so it is plain before the
			// click that those jump. Which property is offered at all is
			// uiAnimTrackOffer's call — one rule the tests can hold down.
			const std::vector<UIPropDesc> props = sel->allProperties();
			for (int pass = 0; pass < 2; ++pass)
			{
				bool headed = false;
				for (const UIPropDesc& pd : props)
				{
					if (HE::uiAnimTypeInterpolates(pd.type) != (pass == 0)) continue;
					const HE::UIAnimTrackOffer offer = HE::uiAnimTrackOffer(*sel, pd);
					if (offer == HE::UIAnimTrackOffer::No) continue;
					bool have = false;
					for (const HE::UIAnimTrack& tr : clip.tracks)
						if (tr.element == sel->id && tr.prop == pd.name) have = true;
					if (have) continue;
					if (pass == 1 && !headed)
					{
						ImGui::Separator();
						ImGui::TextDisabled("Switches (jump at each key)");
						headed = true;
					}
					// Greyed, not hidden: Enabled is on every element, and one
					// that is missing from the list only here would be searched
					// for. The tooltip says why it is grey.
					const bool noEffect = offer == HE::UIAnimTrackOffer::NoEffect;
					ImGui::BeginDisabled(noEffect);
					const bool picked = ImGui::Selectable(pd.name.c_str());
					ImGui::EndDisabled();
					if (noEffect) EditorWidgets::helpForKey("ui.timeline-track-no-effect");
					if (!picked || noEffect) continue;
					HE::UIAnimTrack tr;
					tr.element = sel->id;
					tr.prop    = pd.name;
					// A track starts with the value the element has now, at the
					// playhead — an empty track is a row that evaluates to nothing.
					const UIPropValue now = sel->getPropAny(pd.name);
					// A switch also gets that value at 0. Before its first key a
					// track holds the first key's value, so a Visible track made
					// at 0.8 s and set to off there would hide the element from
					// the very start — not what "off at 0.8" means.
					if (!HE::uiAnimTypeInterpolates(pd.type) && st.playhead > 0.0f)
						tr.keys.push_back({ 0.0f, now, HE::UIEase::Linear });
					tr.keys.push_back({ st.playhead, now, HE::UIEase::Linear });
					clip.tracks.push_back(std::move(tr));
					st.trackSel = static_cast<int>(clip.tracks.size()) - 1;
					st.keySel = static_cast<int>(clip.tracks.back().keys.size()) - 1;
					commitEdit(st, ctx);
					pass = 2;   // one pick per click; the popup closes on it
					break;
				}
			}
		}
		ImGui::EndPopup();
	}
	else EditorWidgets::helpForLabel("Add Track");

	ImGui::SameLine();
	const bool canKey = st.trackSel >= 0 && st.trackSel < static_cast<int>(clip.tracks.size());
	// A key on the selected track at `at`, holding what the clip shows there.
	// Shared by "Key" (at the playhead) and "Key at End" (at the length).
	auto addKeyAt = [&](float at)
	{
		HE::UIAnimTrack& tr = clip.tracks[st.trackSel];
		if (const UIElement* e = st.tree.find(tr.element))
		{
			st.playhead = at;
			// What the CLIP says here, not what the element holds: with the
			// canvas showing the animation, a key made of the authored value
			// would make the picture jump the moment it was added. Adding a key
			// changes nothing about the animation until you edit it, which is
			// what "add a key" means everywhere. An empty track has nothing to
			// say, so there the authored value is the only candidate.
			UIPropValue v = e->getPropAny(tr.prop);
			std::vector<HE::UIAnimSample> samples;
			HE::uiAnimEvaluate(clip, st.playhead, samples);
			for (const HE::UIAnimSample& s : samples)
				if (s.element == tr.element && s.prop == tr.prop && s.value.type == v.type)
					v = s.value;
			// A key at this moment already? Replace it. Two keys at one time
			// evaluate deterministically but mean nothing to a person.
			bool replaced = false;
			for (HE::UIAnimKey& k : tr.keys)
				if (std::fabs(k.time - st.playhead) < 0.001f) { k.value = v; replaced = true; }
			if (!replaced) tr.keys.push_back({ st.playhead, v, HE::UIEase::Linear });
			std::stable_sort(tr.keys.begin(), tr.keys.end(),
				[](const HE::UIAnimKey& a, const HE::UIAnimKey& b){ return a.time < b.time; });
			// Sorting moved the indices under the selection, so it is found
			// again by TIME — and the new key is selected either way, because
			// the next thing anybody does is type its value.
			st.keySel = -1;
			for (int k = 0; k < static_cast<int>(tr.keys.size()); ++k)
				if (std::fabs(tr.keys[k].time - st.playhead) < 0.001f) st.keySel = k;
			commitEdit(st, ctx);
		}
	};
	ImGui::BeginDisabled(!canKey);
	if (EditorWidgets::smallButton("Key")) addKeyAt(st.playhead);
	ImGui::EndDisabled();
	EditorWidgets::helpForLabel("Key");
	// The end state in one click: a fade is "this at the start, that at the
	// end", and the end is the moment hardest to hit by hand. The key goes
	// exactly on the length, is selected, and the playhead sits on it, so the
	// Value field below is already the end state waiting to be typed.
	ImGui::SameLine();
	ImGui::BeginDisabled(!canKey);
	if (EditorWidgets::smallButton("Key at End")) { st.clipPlaying = false; addKeyAt(clip.duration); }
	ImGui::EndDisabled();
	EditorWidgets::helpForLabel("Key at End");
	ImGui::SameLine();
	ImGui::TextDisabled("%s", canKey
		? "Adds a key at the playhead (or at the end), holding what the animation shows there."
		: "Pick a track first, or click a key to edit it.");

	drawKeyEditor(st, ctx, clip);
	ImGui::EndChild();
}

std::string spacedTypeName(const char* n);   // below, with the palette

void drawDetailsEvents(State& st, AppContext& ctx)
{
	UIElement* n = st.tree.find(st.selected);
	if (!n) return;
	const std::vector<UIEventDesc> evs = n->allEvents();
	if (evs.empty()) return;

	// Open by default, unlike Surface and Interaction: it is the last section
	// and short, and it is the way from this element into its logic.
	DetailSection section("Events", true);
	if (!section.open) return;
	// The events already in the graph are listed (a click goes to the node);
	// the rest sit in one "Add Event" menu. A button per event made a wall of
	// a dozen full-width bars on every element.
	auto exists = [&](const UIEventDesc& d) {
		for (const auto& g : st.graph.nodes)
			if (g.type == NT::Event && g.s == d.name && g.elem == n->id) return true;
		return false;
	};
	bool anyMissing = false;
	for (const UIEventDesc& d : evs)
	{
		if (!exists(d)) { anyMissing = true; continue; }
		const std::string label = spacedTypeName(d.name.c_str()) + "##ev" + d.name;
		if (EditorWidgets::button(label.c_str(), ImVec2(-1.0f, 0)))
			addOrFocusEvent(st, ctx, d.name, d, n->id);
	}
	if (!anyMissing) return;
	ImGui::SetNextItemWidth(-1.0f);
	if (ImGui::BeginCombo("##addEvent", "Add Event..."))
	{
		for (const UIEventDesc& d : evs)
			if (!exists(d) && ImGui::Selectable(spacedTypeName(d.name.c_str()).c_str()))
				addOrFocusEvent(st, ctx, d.name, d, n->id);
		ImGui::EndCombo();
	}
}

// ── Canvas ─────────────────────────────────────────────────────────────────────
// Handle layout: 0..3 corners (TL,TR,BL,BR), 4..7 edges (T,B,L,R).
void handleDelta(int handle, const ImVec2& d, ImVec2& dMin, ImVec2& dMax)
{
	dMin = ImVec2(0, 0); dMax = ImVec2(0, 0);
	switch (handle)
	{
		case 0: dMin = d; break;                          // TL
		case 1: dMin.y = d.y; dMax.x = d.x; break;        // TR
		case 2: dMin.x = d.x; dMax.y = d.y; break;        // BL
		case 3: dMax = d; break;                          // BR
		case 4: dMin.y = d.y; break;                      // T
		case 5: dMax.y = d.y; break;                      // B
		case 6: dMin.x = d.x; break;                      // L
		case 7: dMax.x = d.x; break;                      // R
	}
}

// ── What the designer adds on top of the picture ────────────────────────────
// The canvas is the renderer's picture of the runtime's own quads (see
// drawCanvas), so nothing a widget LOOKS like is drawn here. What is drawn is
// what the runtime does NOT show and an author needs to see: the bounds and
// padding of boxes and grids, a grid's tracks, a list's ghost rows, a spacer's
// arrows, a slot's dashes and a reference's outline.
void drawElementAids(ImDrawList* dl, const UIElement& n, const ImVec2& mn,
                     const ImVec2& mx, float s, const HE::UIWidgetTree* tree = nullptr)
{
	switch (n.type())
	{
	case UIWidgetType::WidgetRef:
	{
		// Just the outline of the slot: the embedded widget itself is drawn on
		// top of this by the caller, which is also the one that knows whether
		// the reference resolved (and writes the name when it did not).
		dl->AddRect(mn, mx, IM_COL32(150, 210, 160, 110));
		break;
	}
	case UIWidgetType::Grid:
	{
		// The whole designer value of a grid is SEEING the tracks. An empty one
		// that draws only its outline is a rectangle you cannot aim into.
		dl->AddRect(mn, mx, IM_COL32(120, 190, 255, 90));
		const float pad = propFloatOr(n, "Padding", 0.0f) * s;
		const ImVec2 i0(mn.x + pad, mn.y + pad), i1(mx.x - pad, mx.y - pad);
		if (i1.x > i0.x && i1.y > i0.y)
		{
			if (pad > 0.5f) dl->AddRect(i0, i1, IM_COL32(120, 190, 255, 50));
			// The lines come from the SAME solver the runtime lays out with
			// (uiGridTracks), so what is drawn here is where a child really
			// lands — an even split would show an author a grid that does not
			// exist. Proportions rather than absolutes, because the preview is
			// at whatever scale the canvas view is.
			const auto* g = dynamic_cast<const HE::UIGrid*>(&n);
			if (g && tree)
			{
				std::vector<float> cw, rh;
				HE::uiGridTracks(*tree, *g, nullptr, cw, rh);
				const ImU32 line = IM_COL32(120, 190, 255, 70);
				auto ticks = [&](const std::vector<float>& t, float lo, float hi, bool vertical)
				{
					float sum = 0.0f;
					for (float v : t) sum += v;
					if (sum <= 0.0f || t.size() < 2) return;
					float at = 0.0f;
					for (std::size_t i = 0; i + 1 < t.size(); ++i)
					{
						at += t[i];
						const float p = lo + (hi - lo) * (at / sum);
						if (vertical) dl->AddLine(ImVec2(p, i0.y), ImVec2(p, i1.y), line);
						else          dl->AddLine(ImVec2(i0.x, p), ImVec2(i1.x, p), line);
					}
				};
				ticks(cw, i0.x, i1.x, true);
				ticks(rh, i0.y, i1.y, false);
			}
		}
		break;
	}
	case UIWidgetType::WrapBox:
	case UIWidgetType::VerticalBox:
	case UIWidgetType::HorizontalBox:
	{
		// A box draws nothing at runtime; in the designer it shows its bounds
		// and its padding, so an empty one is not an invisible thing you cannot
		// aim at.
		dl->AddRect(mn, mx, IM_COL32(120, 190, 255, 90));
		const float pad = propFloatOr(n, "Padding", 0.0f) * s;
		if (pad > 0.5f)
			dl->AddRect(ImVec2(mn.x + pad, mn.y + pad), ImVec2(mx.x - pad, mx.y - pad),
			            IM_COL32(120, 190, 255, 50));
		break;
	}
	case UIWidgetType::ListView:
	{
		// Its surface is in the picture. What is drawn here is what the designer
		// CANNOT have: the rows, which only exist while the application runs.
		// Ghost rows at the authored height, so the row size and the padding are
		// something you can see and aim at instead of two numbers in a panel.
		const float pad  = propFloatOr(n, "Padding", 4.0f) * s;
		const float rowH = std::max(2.0f, propFloatOr(n, "Row Height", 40.0f) * s);
		const float gap  = propFloatOr(n, "Spacing", 2.0f) * s;
		const std::string tpl = propStringOr(n, "Row Widget", "");
		const ImU32 ghost = tpl.empty() ? IM_COL32(200, 120, 120, 70)
		                                : IM_COL32(150, 210, 160, 70);
		// Below the header band, which the runtime draws itself (it is in the
		// renderer's picture underneath).
		float y = mn.y + pad;
		if (const auto* lvp = dynamic_cast<const HE::UIListView*>(&n))
			y += lvp->headerExtent() * s;
		for (int i = 0; i < 64 && y + rowH <= mx.y - pad; ++i)
		{
			dl->AddRect(ImVec2(mn.x + pad, y), ImVec2(mx.x - pad, y + rowH), ghost);
			y += rowH + gap;
		}
		// A list without a template can never show anything, and that is the
		// single most likely reason one looks empty when it runs.
		if (tpl.empty())
			dl->AddText(nullptr, 12.0f * std::max(0.6f, s),
				ImVec2(mn.x + pad + 4, mn.y + pad + 2),
				IM_COL32(230, 170, 170, 200), "no Row Widget");
		dl->AddRect(mn, mx, IM_COL32(120, 190, 255, 90));
		break;
	}
	case UIWidgetType::Spacer:
	{
		// Invisible at runtime, and therefore drawn HERE — a gap you cannot see
		// in the designer is a gap you cannot grab, resize or even find again.
		// Dashes plus a double-headed arrow along the axis it pushes on.
		dl->AddRect(mn, mx, IM_COL32(150, 150, 165, 80));
		const float w = mx.x - mn.x, h = mx.y - mn.y;
		const ImU32 arrow = IM_COL32(150, 150, 165, 120);
		const float cx = (mn.x + mx.x) * 0.5f, cy = (mn.y + mx.y) * 0.5f;
		const float tip = std::min(6.0f, std::min(w, h) * 0.3f);
		if (h >= w)   // taller than wide: it pushes downwards
		{
			dl->AddLine(ImVec2(cx, mn.y + 2), ImVec2(cx, mx.y - 2), arrow);
			dl->AddTriangleFilled(ImVec2(cx, mn.y + 1), ImVec2(cx - tip * 0.5f, mn.y + 1 + tip),
			                      ImVec2(cx + tip * 0.5f, mn.y + 1 + tip), arrow);
			dl->AddTriangleFilled(ImVec2(cx, mx.y - 1), ImVec2(cx - tip * 0.5f, mx.y - 1 - tip),
			                      ImVec2(cx + tip * 0.5f, mx.y - 1 - tip), arrow);
		}
		else
		{
			dl->AddLine(ImVec2(mn.x + 2, cy), ImVec2(mx.x - 2, cy), arrow);
			dl->AddTriangleFilled(ImVec2(mn.x + 1, cy), ImVec2(mn.x + 1 + tip, cy - tip * 0.5f),
			                      ImVec2(mn.x + 1 + tip, cy + tip * 0.5f), arrow);
			dl->AddTriangleFilled(ImVec2(mx.x - 1, cy), ImVec2(mx.x - 1 - tip, cy - tip * 0.5f),
			                      ImVec2(mx.x - 1 - tip, cy + tip * 0.5f), arrow);
		}
		break;
	}
	case UIWidgetType::ContextMenu:
		// Not there until it is opened, and therefore drawn HERE: a handle the
		// size of one entry, so it can be found, selected and moved.
		dl->AddRect(mn, mx, IM_COL32(150, 190, 240, 140));
		dl->AddText(ImVec2(mn.x + 4.0f, mn.y + 2.0f), IM_COL32(150, 190, 240, 200), "Context Menu");
		break;
	case UIWidgetType::Toast:
		// Empty until a graph shows a message, and therefore drawn HERE: the
		// place and size of one message.
		dl->AddRect(mn, mx, IM_COL32(150, 190, 240, 140), 6.0f);
		dl->AddText(ImVec2(mn.x + 4.0f, mn.y + 2.0f), IM_COL32(150, 190, 240, 200), "Toast");
		break;
	case UIWidgetType::SafeArea:
		// Draws nothing at run time; here its edge is the thing being authored.
		dl->AddRect(mn, mx, IM_COL32(120, 220, 160, 140));
		dl->AddText(ImVec2(mn.x + 4.0f, mn.y + 2.0f), IM_COL32(120, 220, 160, 200), "Safe Area");
		break;
	case UIWidgetType::NamedSlot:
	{
		// A hole with a name on it. Dashed so it reads as "something goes here"
		// and not as a panel somebody forgot to colour; the name is what the
		// page's child has to be called to land in it.
		const ImU32 col = IM_COL32(230, 190, 120, 140);
		const float dash = 6.0f, gap = 4.0f;
		auto dashed = [&](ImVec2 a, ImVec2 b)
		{
			const float len = std::hypot(b.x - a.x, b.y - a.y);
			if (len <= 0.0f) return;
			const ImVec2 d((b.x - a.x) / len, (b.y - a.y) / len);
			for (float t = 0.0f; t < len; t += dash + gap)
			{
				const float e = std::min(len, t + dash);
				dl->AddLine(ImVec2(a.x + d.x * t, a.y + d.y * t),
				            ImVec2(a.x + d.x * e, a.y + d.y * e), col);
			}
		};
		dashed(mn, ImVec2(mx.x, mn.y)); dashed(ImVec2(mx.x, mn.y), mx);
		dashed(mx, ImVec2(mn.x, mx.y)); dashed(ImVec2(mn.x, mx.y), mn);
		const std::string cap = "[" + (n.name.empty() ? std::string("slot") : n.name) + "]";
		dl->AddText(nullptr, 12.0f * std::max(0.6f, s), ImVec2(mn.x + 4, mn.y + 3), col, cap.c_str());
		break;
	}
	default: break;
	}
}

// ── Embedded widgets in the designer ─────────────────────────────────────────
// A WidgetRef is grafted in by the RUNTIME, so the designer used to show only
// the slot it would fill. That made a page of embedded rows an arrangement of
// empty boxes. This draws the referenced widget where it will actually be: its
// tree is laid out against a canvas the size of the ref element's rect, which
// is exactly what the runtime does when it anchors that asset's roots inside it.
//
// The parsed trees are cached by path and re-read whenever the asset's JSON
// changes, so editing the embedded widget in another tab shows up here without
// re-parsing it every frame in every ref.
const HE::UIWidgetTree* embeddedTreeFor(AppContext& ctx, const std::string& path)
{
	if (path.empty() || !ctx.contentManager) return nullptr;
	const HE::UUID id = ctx.contentManager->loadAsset(path);
	const UIWidgetAsset* asset = id == HE::UUID{} ? nullptr : ctx.contentManager->getWidget(id);
	if (!asset) return nullptr;

	struct Cached { std::string json; HE::UIWidgetTree tree; bool ok = false; };
	static std::unordered_map<std::string, Cached> s_cache;
	Cached& c = s_cache[path];
	if (c.json != asset->treeJson)
	{
		c.json = asset->treeJson;
		c.ok   = HE::uiWidgetTreeFromJson(asset->treeJson, c.tree);
	}
	return c.ok ? &c.tree : nullptr;
}

// ── Pre Construct at design time (docs/widget-pre-construct-design.md §5) ────
// What the last sandboxed run left behind, for everything drawCanvas draws this
// frame — set and cleared by drawCanvas, like g_previewTheme. Null = off.
const State::DesignView* g_design = nullptr;

// How far the embed under the WidgetRef with INSTANCE id `instRef` was moved,
// or -1 when nothing ran or that ref has no embed.
int designOffsetOf(int instRef)
{
	if (!g_design || instRef <= 0) return -1;
	const auto it = g_design->embedOffset.find(instRef);
	return it == g_design->embedOffset.end() ? -1 : it->second;
}

// An embedded widget's PreConstruct, written into a COPY of its tree (local
// ids; `offset` turns them into the run's instance ids).
void applyDesignWrites(HE::UIWidgetTree& t, int offset)
{
	if (!g_design || offset < 0) return;
	for (auto& ep : t.elements)
	{
		if (!ep) continue;
		const auto it = g_design->writes.find(ep->id + offset);
		if (it == g_design->writes.end()) continue;
		for (const auto& [prop, v] : it->second)
			if (ep->getPropAny(prop).type == v.type) ep->setPropAny(prop, v);
	}
}

// Re-run the widget's PreConstruct when what it would see has changed: the
// committed document (the undo snapshot every finished edit pushes — so a drag
// re-runs when it is let go, not on every pixel) or one of the embedded assets.
// The run happens on a throwaway WidgetManager whose runtime has only the
// design-time Services: no world, no files, no network (HE::impl::designTimeCallApi).
void refreshDesignTimeRun(State& st, AppContext& ctx)
{
	if (!EditorSettingsPanel::widgetRunPreConstruct() || !ctx.contentManager)
	{
		st.design = {};
		st.designWasOn = false;
		return;
	}
	// The embedded assets, as JSON in the content manager — another tab saving
	// (or live-applying) one of them shows up here. Twice a second is plenty
	// for that, and it keeps a page of thirty refs from hashing every frame.
	const double now = ImGui::GetTime();
	if (now >= st.designEmbedCheckAt)
	{
		st.designEmbedCheckAt = now + 0.5;
		std::string key;
		for (const auto& ep : st.tree.elements)
		{
			const auto* ref = ep ? dynamic_cast<const HE::UIWidgetRef*>(ep.get()) : nullptr;
			if (!ref || ref->widgetPath.empty()) continue;
			const HE::UUID id = ctx.contentManager->loadAsset(ref->widgetPath);
			if (const UIWidgetAsset* a = id == HE::UUID{} ? nullptr : ctx.contentManager->getWidget(id))
				key += ref->widgetPath + '#' +
				       std::to_string(std::hash<std::string>{}(a->treeJson)) + '#' +
				       std::to_string(std::hash<std::string>{}(a->graphJson)) + ';';
		}
		st.designEmbedNow = std::move(key);
	}
	const std::string& doc = st.undoPos >= 0 && st.undoPos < (int)st.undo.size()
	                         ? st.undo[st.undoPos] : std::string();
	if (st.designWasOn && doc == st.designDocSeen && st.designEmbedNow == st.designEmbedSeen)
		return;
	st.designWasOn     = true;
	st.designDocSeen   = doc;
	st.designEmbedSeen = st.designEmbedNow;

	// The sandbox. The manager is declared after the runtime it runs on, so it
	// goes first; neither fires anything on the way out.
	std::vector<std::string> refused;
	HorizonCode::Runtime rt;
	WidgetManager wm;
	wm.setRuntime(&rt);
	HorizonCode::Runtime::Services svc;
	svc.callApi = HE::impl::designTimeCallApi(&wm, &refused);
	rt.setServices(std::move(svc));
	// The theme the canvas resolves against, so a PreConstruct that reads a
	// themed colour reads the one on screen.
	if (g_previewTheme) wm.setTheme(*g_previewTheme);
	wm.setThemePreference(g_previewMode == HE::UIThemeMode::Light ? HE::UIThemePreference::Light
	                                                               : HE::UIThemePreference::Dark);
	wm.setOwnMaterialKey(st.relPath + "@run");   // re-run on every edit: no material per value
	const WidgetManager::DesignTimeRun run =
		wm.runDesignTimePreConstruct(*ctx.contentManager, st.relPath, st.tree, st.graph);

	st.design = {};
	st.design.ran        = run.created;
	st.design.hostNextId = st.tree.nextId;
	for (const WidgetManager::DesignTimeRun::Write& w : run.writes)
		st.design.writes[w.elem].push_back({ w.prop, w.value });
	for (const WidgetManager::DesignTimeRun::Embed& e : run.embeds)
		st.design.embedOffset[e.refElem] = e.idOffset;
	st.design.refused = std::move(refused);
}

// ── Try: the live instance ───────────────────────────────────────────────────
// Built when Try is switched on and again whenever the committed document
// changes (commitEdit has put that document into the content manager, which is
// where createWidget reads it), so an edit in Details shows at once and every
// rebuild starts the widget from its beginning. Null while Try is off.
TryRun* refreshTryRun(State& st, AppContext& ctx)
{
	if (!st.tryMode || !ctx.contentManager || st.relPath.empty())
	{
		st.tryRun.reset();
		return nullptr;
	}
	const std::string& doc = st.undoPos >= 0 && st.undoPos < (int)st.undo.size()
	                         ? st.undo[st.undoPos] : std::string();
	if (!st.tryRun || st.tryRun->docSeen != doc)
	{
		auto run = std::make_shared<TryRun>();
		run->docSeen = doc;
		run->wm.setRuntime(&run->rt);
		HorizonCode::Runtime::Services svc;
		svc.callApi = HE::impl::designTimeCallApi(&run->wm, &run->refused);
		run->rt.setServices(std::move(svc));
		// The theme the canvas resolves against, as the design-time run does.
		if (g_previewTheme) run->wm.setTheme(*g_previewTheme);
		run->wm.setThemePreference(g_previewMode == HE::UIThemeMode::Light ? HE::UIThemePreference::Light
		                                                                   : HE::UIThemePreference::Dark);
		run->wm.setOwnMaterialKey(st.relPath + "@try");
		run->widget = run->wm.createWidget(*ctx.contentManager, st.relPath);
		if (run->widget != 0) run->wm.showWidget(run->widget);
		st.tryRun = std::move(run);
	}
	return st.tryRun->widget != 0 ? st.tryRun.get() : nullptr;
}

// One frame of input and time for the live instance, the way the game's own
// loop feeds a widget manager (GameApplication): the pointer in the widget's
// pixels, a double click, and — while the canvas has the keyboard — text,
// the editing keys of a focused field, or focus navigation. The keys are
// OWNED (`owner`), so ImGui's own keyboard navigation does not act on them too.
void driveTryRun(TryRun& tr, float vpW, float vpH, float px, float py,
                 bool valid, bool down, bool keyboard, ImGuiID owner)
{
	WidgetManager& wm = tr.wm;
	const ImGuiIO& io = ImGui::GetIO();
	// The right button pans the canvas, so the widget gets a right click only
	// from one that did not travel: down for this one frame on its release, up
	// again on the next, which is the press and release the manager waits for.
	const bool rightClick = valid && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
	    io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] < io.MouseDragThreshold * io.MouseDragThreshold;
	wm.processPointer(vpW, vpH, px, py, down, valid, rightClick);
	if (valid && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		if (!wm.selectWordAtPointer(vpW, vpH, px, py)) wm.activateAtPointer(vpW, vpH, px, py);

	if (keyboard)
	{
		const auto key = [&](ImGuiKey k)
		{
			ImGui::SetKeyOwner(k, owner);
			return ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, owner);
		};
		const bool shift = io.KeyShift, alt = io.KeyAlt, ctrl = io.KeyCtrl || io.KeySuper;
		using TE = WidgetManager::TextEdit;
		if (key(ImGuiKey_Tab)) wm.focusNext(shift, vpW, vpH);
		if (wm.isEditingText())
		{
			// Characters only arrive while the platform's text input is on, and
			// the backend switches that on from this request.
			ImGuiContext& g = *ImGui::GetCurrentContext();
			g.PlatformImeData.WantTextInput = true;
			g.PlatformImeData.ViewportId    = ImGui::GetWindowViewport()->ID;
			for (const ImWchar c : io.InputQueueCharacters)
			{
				char utf8[5] = {};
				if (c >= 0x20 && c != 0x7f && ImTextCharToUtf8(utf8, c) > 0) wm.inputText(utf8);
			}
			if (key(ImGuiKey_Backspace))
			{
				if (ctrl || alt) wm.editFocusedText(TE::DeleteWordLeft, false);
				else             wm.inputBackspace();
			}
			if (key(ImGuiKey_Delete))     wm.editFocusedText(TE::Delete, false);
			if (key(ImGuiKey_LeftArrow))  wm.editFocusedText((ctrl || alt) ? TE::WordLeft  : TE::Left,  shift);
			if (key(ImGuiKey_RightArrow)) wm.editFocusedText((ctrl || alt) ? TE::WordRight : TE::Right, shift);
			if (key(ImGuiKey_Home))       wm.editFocusedText(TE::Home, shift);
			if (key(ImGuiKey_End))        wm.editFocusedText(TE::End,  shift);
			if (key(ImGuiKey_UpArrow))    wm.editFocusedText(TE::Up,   shift);
			if (key(ImGuiKey_DownArrow))  wm.editFocusedText(TE::Down, shift);
			if (key(ImGuiKey_Enter) || key(ImGuiKey_KeypadEnter)) wm.inputSubmit();
			if (key(ImGuiKey_Escape))     wm.stopEditingText();
			if (ctrl && key(ImGuiKey_A))  wm.editFocusedText(TE::SelectAll, false);
			if (ctrl && key(ImGuiKey_Z))  { if (shift) wm.redoFocusedText(); else wm.undoFocusedText(); }
			if (ctrl && key(ImGuiKey_Y))  wm.redoFocusedText();
			if (ctrl && (key(ImGuiKey_C) || key(ImGuiKey_X)))
			{
				const bool cut = ImGui::IsKeyDown(ImGuiKey_X, owner);
				const std::string sel = wm.focusedSelection();
				if (!sel.empty())
				{
					ImGui::SetClipboardText(sel.c_str());
					if (cut) wm.deleteFocusedSelection();
				}
			}
			if (ctrl && key(ImGuiKey_V))
				if (const char* clip = ImGui::GetClipboardText(); clip && *clip) wm.inputText(clip);
		}
		else
		{
			using ND = WidgetManager::NavDir;
			if (key(ImGuiKey_UpArrow))    wm.navigate(ND::Up,    vpW, vpH);
			if (key(ImGuiKey_DownArrow))  wm.navigate(ND::Down,  vpW, vpH);
			if (key(ImGuiKey_LeftArrow))  wm.navigate(ND::Left,  vpW, vpH);
			if (key(ImGuiKey_RightArrow)) wm.navigate(ND::Right, vpW, vpH);
			if (key(ImGuiKey_Enter) || key(ImGuiKey_Space)) wm.activateFocused();
			if (key(ImGuiKey_Escape)) wm.closeTopLayer();
		}
		// The gamepad, as the game's loop reads it (GameApplication): a press of
		// the D-pad is ONE step however long it is held, south activates, and
		// east closes the top layer from inside a text field too.
		const auto pad = [&](ImGuiKey k)
		{
			ImGui::SetKeyOwner(k, owner);
			return ImGui::IsKeyPressed(k, ImGuiInputFlags_None, owner);
		};
		if (pad(ImGuiKey_GamepadFaceRight)) wm.closeTopLayer();
		if (!wm.isEditingText() || wm.hasOpenDropdown())
		{
			using ND = WidgetManager::NavDir;
			if      (pad(ImGuiKey_GamepadDpadUp))    wm.navigate(ND::Up,    vpW, vpH);
			else if (pad(ImGuiKey_GamepadDpadDown))  wm.navigate(ND::Down,  vpW, vpH);
			else if (pad(ImGuiKey_GamepadDpadLeft))  wm.navigate(ND::Left,  vpW, vpH);
			else if (pad(ImGuiKey_GamepadDpadRight)) wm.navigate(ND::Right, vpW, vpH);
			if (pad(ImGuiKey_GamepadFaceDown)) wm.activateFocused();
			// The left stick, diagonals included. The game hands it over only
			// in its UI-only input mode; Try is always that.
			const auto axis = [](ImGuiKey k) { return ImGui::GetKeyData(k)->AnalogValue; };
			wm.navigateStick(axis(ImGuiKey_GamepadLStickRight) - axis(ImGuiKey_GamepadLStickLeft),
			                 axis(ImGuiKey_GamepadLStickDown)  - axis(ImGuiKey_GamepadLStickUp), vpW, vpH);
		}
	}

	tr.rt.update(io.DeltaTime);
	wm.tick(io.DeltaTime);
	// A call a Tick turns down would be listed sixty times a second.
	std::sort(tr.refused.begin(), tr.refused.end());
	tr.refused.erase(std::unique(tr.refused.begin(), tr.refused.end()), tr.refused.end());
}

// The run's values for the document's OWN elements, in the tree for exactly as
// long as this object lives — ScrubPreview's rule and for its reason: nothing
// outside one frame's drawing may see them, not the save, not an undo
// snapshot, not the collaboration mirror. A value somebody changed during the
// frame (a drag, a nudge) is NOT put back: their edit wins over the preview.
struct DesignTimePreview;
DesignTimePreview* g_designPreview = nullptr;   // the one in force, for DesignValuesOut

struct DesignTimePreview
{
	HE::UIWidgetTree* tree = nullptr;
	// `taken` = put back to `authored` by a DesignValuesOut that is still open.
	struct Saved { int elem; std::string prop; UIPropValue authored, shown; bool taken = false; };
	std::vector<Saved> saved;
	int outDepth = 0;   // DesignValuesOut nests (commitEdit → pushUndo → makeSnapshot)

	explicit DesignTimePreview(State& st)
	{
		if (!EditorSettingsPanel::widgetRunPreConstruct() || !st.design.ran || st.design.writes.empty()) return;
		tree = &st.tree;
		for (const auto& [elem, props] : st.design.writes)
		{
			// An embed's element: drawEmbeddedTree writes those into its copy.
			if (elem >= st.design.hostNextId) continue;
			UIElement* e = tree->find(elem);
			if (!e) continue;
			for (const auto& [prop, v] : props)
			{
				const UIPropValue cur = e->getPropAny(prop);
				if (cur.type != v.type) continue;
				e->setPropAny(prop, v);
				saved.push_back({ elem, prop, cur, e->getPropAny(prop) });
			}
		}
		g_designPreview = this;
	}
	// The authored values back in wherever the shown one is still there. Where
	// it is not, somebody changed it this frame (a drag, a nudge, an open clip
	// on top) and that value is left alone — an edit is the document now.
	void takeOut()
	{
		for (auto it = saved.rbegin(); it != saved.rend(); ++it)
		{
			UIElement* e = tree->find(it->elem);
			if (!e || !WidgetManager::samePropValue(e->getPropAny(it->prop), it->shown)) continue;
			e->setPropAny(it->prop, it->authored);
			it->taken = true;
		}
	}
	// …and the shown values back on the canvas for the rest of the frame.
	void putBack()
	{
		for (Saved& s : saved)
		{
			if (!s.taken) continue;
			s.taken = false;
			UIElement* e = tree->find(s.elem);
			if (!e || e->getPropAny(s.prop).type != s.shown.type) continue;
			s.authored = e->getPropAny(s.prop);
			e->setPropAny(s.prop, s.shown);
		}
	}
	~DesignTimePreview()
	{
		if (!tree) return;
		if (g_designPreview == this) g_designPreview = nullptr;
		if (outDepth == 0) takeOut();
	}
	DesignTimePreview(const DesignTimePreview&) = delete;
	DesignTimePreview& operator=(const DesignTimePreview&) = delete;
};

void designValuesOut()
{
	if (DesignTimePreview* p = g_designPreview)
		if (p->outDepth++ == 0) p->takeOut();
}
void designValuesBack()
{
	if (DesignTimePreview* p = g_designPreview)
		if (p->outDepth > 0 && --p->outDepth == 0) p->putBack();
}

// One element's designer aids, shared by the page and everything embedded in
// it (the element itself is in the renderer's picture underneath).
void drawElementIn(ImDrawList* dl, AppContext&, const HE::UIWidgetTree& tree,
                   const UIElement& n, const ImVec2& mn, const ImVec2& mx, float s)
{
	drawElementAids(dl, n, mn, mx, s, &tree);
}

// The embedded widget's canvas laid against `slotW` x `slotH` host units — the
// one call both the drawing and the slot lookup go through, so the two cannot
// place a component's roots differently. See drawEmbeddedTree for why the slot
// is handed over in canvas units and not screen pixels.
HE::UIWidgetCanvas embeddedCanvasFor(const HE::UIWidgetTree& tree, float slotW, float slotH)
{
	return HE::uiResolveCanvas(tree, std::max(1.0f, slotW), std::max(1.0f, slotH));
}

// The embedded copy as it will be measured: parameters applied, auto-size run.
// A COPY, because auto-size mutates the tree it measures and the cached one
// must stay as the asset wrote it.
HE::UIWidgetTree laidEmbeddedCopy(const HE::UIWidgetTree& tree, const HE::UIWidgetRef* ref,
                                  const HE::UIWidgetCanvas& canvas, int designOffset = -1)
{
	HE::UIWidgetTree laid = tree;
	if (ref && !ref->paramValues.empty())
		HE::uiApplyWidgetParams(laid, ref->paramValues);
	// …then what its own PreConstruct set, which at runtime also runs after the
	// parameters went in and before anything is measured.
	applyDesignWrites(laid, designOffset);
	HE::uiApplyAutoSize(laid, &canvas);
	HE::uiUpdateScrollExtents(laid);
	return laid;
}

// ── Where a page's content lands inside a component (NamedSlot) ─────────────
// Once per frame, before the page is laid out: every WidgetRef learns where the
// NamedSlots of the widget it embeds are, so a child authored under the ref is
// placed into the slot here exactly as the graft will place it at runtime. The
// rects are in the EMBEDDED widget's units — UIWidgetTree's parentRectOf does
// the scale-mode arithmetic — and the canvas size and mode go with them, since
// that arithmetic needs both and only the graft used to fill them in.
//
// A ref with no children skips the layout: it costs a full pass over the
// embedded tree, and a page of thirty form rows has thirty refs and no content
// in any of them.
void refreshDesignSlots(AppContext& ctx, HE::UIWidgetTree& page, const HE::UIWidgetCanvas* canvas)
{
	for (auto& ep : page.elements)
	{
		auto* ref = ep ? dynamic_cast<HE::UIWidgetRef*>(ep.get()) : nullptr;
		if (!ref) continue;
		ref->designSlots.clear();
		const HE::UIWidgetTree* sub = embeddedTreeFor(ctx, ref->widgetPath);
		if (!sub) { ref->contentW = ref->contentH = 0.0f; continue; }
		ref->contentW    = sub->canvasWidth;
		ref->contentH    = sub->canvasHeight;
		ref->contentMode = sub->scaleMode;
		bool hasChild = false;
		for (const auto& cp : page.elements)
			if (cp && cp->parentId == ref->id) { hasChild = true; break; }
		if (!hasChild) continue;

		const HE::UIWidgetRect r = HE::uiElementRect(page, *ref, canvas);
		const HE::UIWidgetCanvas subCanvas = embeddedCanvasFor(*sub, r.w, r.h);
		const HE::UIWidgetTree laid = laidEmbeddedCopy(*sub, ref, subCanvas, designOffsetOf(ref->id));
		for (const auto& sp : laid.elements)
			if (sp && sp->type() == UIWidgetType::NamedSlot)
				ref->designSlots.push_back({ sp->name, HE::uiElementRect(laid, *sp, &subCanvas) });
	}
}

// Draw `tree` into the rect [mn, mx] — the whole tree, in paint order, with the
// same clipping rule the runtime uses. `depth` bounds the recursion so a circle
// of widgets embedding each other cannot hang the editor. `host` is the tree
// the ref sits in, when the caller has it: with it, a slot the page has filled
// hides its default content here as it will at runtime. `designOffset` is where
// this copy's ids sit in the last design-time run (designOffsetOf), -1 = none.
void drawEmbeddedTree(ImDrawList* dl, AppContext& ctx, const HE::UIWidgetTree& tree,
                      const HE::UIWidgetRef* ref,
                      const ImVec2& mn, const ImVec2& mx, float s, int depth,
                      const HE::UIWidgetTree* host = nullptr, int designOffset = -1)
{
	constexpr int kMaxDepth = 4;
	if (depth > kMaxDepth) return;

	// The ref element's rect is this widget's SCREEN, so its own canvas meets it
	// by exactly the rule a real screen uses — the same call, and therefore the
	// same answer the runtime gives. Stretch scales it into the slot;
	// ConstantPixel leaves its units alone and lets its anchors do the placing.
	//
	// The slot has to be handed over in CANVAS UNITS, not in the screen pixels
	// the designer happens to be zoomed to: under Stretch the zoom cancels out
	// either way, but under ConstantPixel "one unit is one pixel" would have
	// meant one SCREEN pixel, and the embedded widget came out 1/zoom too big.
	const float slotW = std::max(1.0f, (mx.x - mn.x) / std::max(0.0001f, s));
	const float slotH = std::max(1.0f, (mx.y - mn.y) / std::max(0.0001f, s));
	const HE::UIWidgetCanvas canvas = embeddedCanvasFor(tree, slotW, slotH);
	// canvas.scale converts one of ITS units into a host canvas unit; `s` then
	// takes that to the screen.
	const float subX = canvas.scaleX * s, subY = canvas.scaleY * s;
	auto toScreen = [&](float x, float y)
	{ return ImVec2(mn.x + x * subX, mn.y + y * subY); };

	// What this particular copy was told, applied BEFORE it is measured: a
	// parameter that changes a label changes how wide that label wants to be.
	//
	// This is why parameters are element properties and not script variables.
	// Of a graph only Pre Construct runs in the designer, and only when its
	// switch is on — a knob that only a graph could turn would leave a page of
	// five form rows showing five identical labels here whenever it is off,
	// and the designer would be lying about the one thing it exists to show.
	HE::UIWidgetTree laid = laidEmbeddedCopy(tree, ref, canvas, designOffset);

	// A slot the page has filled hides its default content, as the graft makes
	// it. The rule is the graft's: a child named after a slot fills that one,
	// any other child fills the first. ownIdFloor 0 = every child of the slot
	// is "its own" here, since nothing of the page's is in this copy.
	if (host && ref)
	{
		std::vector<HE::UINamedSlot*> slots;
		for (auto& sp : laid.elements)
			if (auto* ns = sp ? dynamic_cast<HE::UINamedSlot*>(sp.get()) : nullptr)
				slots.push_back(ns);
		if (!slots.empty())
			for (const auto& cp : host->elements)
			{
				if (!cp || cp->parentId != ref->id) continue;
				HE::UINamedSlot* target = slots.front();
				for (HE::UINamedSlot* ns : slots) if (ns->name == cp->name) { target = ns; break; }
				target->filled = true;
				target->ownIdFloor = 0;
			}
	}

	struct Item { const UIElement* n; int key; HE::UIWidgetRect r; };
	std::vector<Item> items;
	for (const auto& ep : laid.elements)
	{
		const UIElement& e = *ep;
		if (!HE::uiElementEffectiveVisible(laid, e)) continue;
		int d = 0;
		for (const UIElement* c = &e; c->parentId != 0 && d < 255; ++d)
		{
			const UIElement* p = laid.find(c->parentId);
			if (!p) break;
			c = p;
		}
		items.push_back({ &e, e.layer * 256 + d, HE::uiElementRect(laid, e, &canvas) });
	}
	std::stable_sort(items.begin(), items.end(),
		[](const Item& a, const Item& b){ return a.key < b.key; });

	for (const Item& it : items)
	{
		const ImVec2 emn = toScreen(it.r.x, it.r.y);
		const ImVec2 emx = toScreen(it.r.x + it.r.w, it.r.y + it.r.h);
		HE::UIWidgetRect clip{};
		const bool clipped = HE::uiElementClipRect(laid, *it.n, clip, &canvas);
		if (clipped)
		{
			if (clip.w <= 0.0f || clip.h <= 0.0f) continue;
			dl->PushClipRect(toScreen(clip.x, clip.y),
			                 toScreen(clip.x + clip.w, clip.y + clip.h), true);
		}
		// Font sizes and corner radii scale with the EMBEDDED widget's factor,
		// not the page's: inside here, one of its units is subY screen pixels.
		drawElementIn(dl, ctx, laid, *it.n, emn, emx, subY);
		// …and a widget inside the embedded widget, one level further down.
		if (it.n->type() == UIWidgetType::WidgetRef)
			if (const HE::UIWidgetTree* sub =
				embeddedTreeFor(ctx, it.n->getProp("Widget").s))
				drawEmbeddedTree(dl, ctx, *sub,
				                 dynamic_cast<const HE::UIWidgetRef*>(it.n),
				                 emn, emx, subY, depth + 1, nullptr,
				                 designOffset < 0 ? -1 : designOffsetOf(designOffset + it.n->id));
		if (clipped) dl->PopClipRect();
	}
}

// ── The canvas through the renderer ──────────────────────────────────────────
// The same tree, turned into the quads the RUNTIME would hand its renderer:
// one HE::uiEmitElement per element (WidgetManager::extract's own producer),
// assets resolved the way a live widget resolves them. The renderer then draws
// them with the game's own UI pass, so materials, fonts, Pixelated, clipping,
// shadows and rotation look here exactly as they will in play.
//
// `tree` is a COPY the caller may write to (theme applied, assets resolved).
// `layout` is what the tree is laid out against (null = its authored canvas),
// `kx`/`ky` turn one of its units into a target pixel and `off` is where its
// origin lands in the target. `outer` is a clip in target pixels inherited from
// whatever this tree sits in (w <= 0 = none). The recursion into embedded
// widgets mirrors drawEmbeddedTree, so the picture and the aids drawn on top of
// it put a component's elements in the same places.
glm::vec4 intersectClip(const glm::vec4& a, const glm::vec4& b)
{
	if (a.z <= 0.0f) return b;
	if (b.z <= 0.0f) return a;
	const float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
	const float x1 = std::min(a.x + a.z, b.x + b.z), y1 = std::min(a.y + a.w, b.y + b.w);
	return { x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) };
}

// ── Draw order across embedded widgets ───────────────────────────────────────
// At runtime an embedded widget's elements are grafted into the page's tree,
// and the whole of it is painted in ONE order: by (layer, depth), and among
// equals by where the element stands in the tree's vector — the page's own
// elements first, then each graft in the order its reference was expanded
// (breadth first, WidgetManager's graft queue). The design view draws an
// embedded widget from a tree of its own, so each element's quads are a span
// that carries the same two things, and the spans are put in that order at the
// end: `key` is the element's sort key with its depth counted from the PAGE,
// `rank` is [nesting level, the reference's index at each level…, the
// element's index], compared left to right.
struct QuadSpan { int key; std::vector<int> rank; std::size_t first, count; };

void emitTreeSpans(AppContext& ctx, HE::UIWidgetTree& tree, const HE::UIWidgetCanvas* layout,
                   float kx, float ky, const glm::vec2& off, const glm::vec4& outer,
                   int depth, const HE::UIWidgetTree* host, const HE::UIWidgetRef* hostRef,
                   int designOffset, int depthBase, const std::vector<int>& rankPrefix,
                   std::vector<QuadSpan>& spans, std::vector<UIRenderObject>& out);

void emitTreeQuads(AppContext& ctx, HE::UIWidgetTree& tree, const HE::UIWidgetCanvas* layout,
                   float kx, float ky, const glm::vec2& off, const glm::vec4& outer,
                   int depth, const HE::UIWidgetTree* host, const HE::UIWidgetRef* hostRef,
                   int designOffset, std::vector<UIRenderObject>& out)
{
	std::vector<QuadSpan> spans;
	std::vector<UIRenderObject> raw;
	emitTreeSpans(ctx, tree, layout, kx, ky, off, outer, depth, host, hostRef, designOffset,
	              0, { 0 }, spans, raw);
	std::stable_sort(spans.begin(), spans.end(), [](const QuadSpan& a, const QuadSpan& b)
	{ return a.key != b.key ? a.key < b.key : a.rank < b.rank; });
	out.reserve(out.size() + raw.size());
	for (const QuadSpan& s : spans)
		for (std::size_t i = 0; i < s.count; ++i) out.push_back(std::move(raw[s.first + i]));
}

void emitTreeSpans(AppContext& ctx, HE::UIWidgetTree& tree, const HE::UIWidgetCanvas* layout,
                   float kx, float ky, const glm::vec2& off, const glm::vec4& outer,
                   int depth, const HE::UIWidgetTree* host, const HE::UIWidgetRef* hostRef,
                   int designOffset, int depthBase, const std::vector<int>& rankPrefix,
                   std::vector<QuadSpan>& spans, std::vector<UIRenderObject>& out)
{
	// The page is depth 0, so this allows drawEmbeddedTree's four levels below it.
	constexpr int kMaxDepth = 5;
	if (depth > kMaxDepth) return;

	// A slot the page has filled hides its default content — drawEmbeddedTree's
	// rule, for the same reason.
	if (host && hostRef)
	{
		std::vector<HE::UINamedSlot*> slots;
		for (auto& sp : tree.elements)
			if (auto* ns = sp ? dynamic_cast<HE::UINamedSlot*>(sp.get()) : nullptr)
				slots.push_back(ns);
		if (!slots.empty())
			for (const auto& cp : host->elements)
			{
				if (!cp || cp->parentId != hostRef->id) continue;
				HE::UINamedSlot* target = slots.front();
				for (HE::UINamedSlot* ns : slots) if (ns->name == cp->name) { target = ns; break; }
				target->filled = true;
				target->ownIdFloor = 0;
			}
	}

	// Resolved every frame, which is a hash lookup for an asset that is loaded.
	// One that is NOT is a disk probe and an error in the log, sixty times a
	// second, so a path that missed is left out (on this copy) for two seconds
	// before it is asked for again — long enough to be quiet, short enough that
	// a texture imported a moment later shows up.
	static std::unordered_map<std::string, double> s_missedAt;
	const double now = ImGui::GetTime();
	auto recentlyMissed = [&](const std::string& p)
	{
		if (p.empty()) return false;
		const auto it = s_missedAt.find(p);
		return it != s_missedAt.end() && now - it->second < 2.0;
	};
	std::unordered_map<int, HE::UUID> materials;
	if (ctx.contentManager)
		for (auto& ep : tree.elements)
			if (ep)
			{
				UIElement& e = *ep;
				if (recentlyMissed(e.texture))  e.texture.clear();
				if (recentlyMissed(e.font))     e.font.clear();
				if (recentlyMissed(e.material)) e.material.clear();
				// The page's own elements only: what it embeds is an asset as
				// saved, whose values nobody drags here.
				std::string ownKey;
				if (depth == 0 && g_ownKeyDoc) ownKey = *g_ownKeyDoc + "#" + std::to_string(e.id);
				const HE::UUID m = WidgetManager::resolveElementAssets(*ctx.contentManager, e,
				                                                       ownKey.empty() ? nullptr : &ownKey);
				if (m != HE::UUID{}) materials[e.id] = m;
				if (!e.texture.empty()  && e.textureAssetId == HE::UUID{}) s_missedAt[e.texture]  = now;
				if (!e.font.empty()     && e.fontAtlasKey == 0)            s_missedAt[e.font]     = now;
				if (!e.material.empty() && m == HE::UUID{})                s_missedAt[e.material] = now;
			}

	HE::UIWidgetCanvas canvas;
	canvas.width  = layout ? layout->width  : tree.canvasWidth;
	canvas.height = layout ? layout->height : tree.canvasHeight;
	canvas.scaleX = kx;
	canvas.scaleY = ky;

	struct Item { UIElement* n; int key; HE::UIWidgetRect r; int depth, index; };
	std::vector<Item> items;
	for (std::size_t ei = 0; ei < tree.elements.size(); ++ei)
	{
		UIElement& e = *tree.elements[ei];
		if (!HE::uiElementEffectiveVisible(tree, e)) continue;
		int d = 0;
		for (const UIElement* c = &e; c->parentId != 0 && d < 255; ++d)
		{
			const UIElement* p = tree.find(c->parentId);
			if (!p) break;
			// What the page put into a component's slot: the runtime hangs it
			// UNDER that slot, so it is as much deeper as the slot sits in the
			// component (and draws over the component's own elements).
			// shortcut: a slot that is itself inside a component nested in
			// the component is counted as that component's root; follow the
			// nesting if such a page ever draws in another order than it runs.
			if (const auto* ref = dynamic_cast<const HE::UIWidgetRef*>(p))
				if (const HE::UIWidgetTree* sub = embeddedTreeFor(ctx, ref->widgetPath))
				{
					const UIElement* slot = nullptr;
					for (const auto& sp : sub->elements)
						if (sp && sp->type() == UIWidgetType::NamedSlot && (!slot || sp->name == c->name))
						{
							const bool named = sp->name == c->name;
							slot = sp.get();
							if (named) break;
						}
					for (const UIElement* s = slot; s && d < 255; s = s->parentId ? sub->find(s->parentId) : nullptr)
						++d;
				}
			c = p;
		}
		items.push_back({ &e, e.layer * 256 + d, HE::uiElementRect(tree, e, layout),
		                  d, static_cast<int>(ei) });
	}
	std::stable_sort(items.begin(), items.end(),
		[](const Item& a, const Item& b){ return a.key < b.key; });

	for (const Item& it : items)
	{
		const auto mit = materials.find(it.n->id);
		const HE::UUID mat = mit != materials.end() ? mit->second : HE::UUID{};
		const std::size_t first = out.size();
		// The state the toolbar asks to see the selection in (page elements only:
		// an embedded component's insides are not what is selected).
		auto isStated = [&](int id)
		{
			return depth == 0 && g_stateKind != 0 &&
				std::find(g_stateIds.begin(), g_stateIds.end(), id) != g_stateIds.end();
		};
		auto stateOf = [&](int id)
		{
			HE::UIElementRenderState s;
			if (isStated(id))
			{
				s.hovered = g_stateKind == 1 || g_stateKind == 2;
				s.pressed = g_stateKind == 2;
				s.focused = g_stateKind == 3;
			}
			return s;
		};
		const bool stated = isStated(it.n->id);
		HE::UIElementRenderState rs = stateOf(it.n->id);
		// Children go where their parents' state effects take them, as at
		// runtime (WidgetManager::extract folds the same chain).
		if (depth == 0 && g_stateKind != 0)
		{
			int guard = 0;
			const UIElement* cur = it.n;
			while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
			{
				const UIElement* p = tree.find(cur->parentId);
				if (!p) break;
				rs.inherited = rs.inherited.then(HE::uiStateEffectXform(
					tree, *p, HE::uiElementRect(tree, *p, layout), canvas, stateOf(p->id)));
				cur = p;
			}
		}
		if (!HE::uiEmitElement(tree, *it.n, it.r, canvas, rs, mat, out))
			continue;
		// Focus wears the runtime's ring, right after the element as it does there.
		if (stated && g_stateKind == 3)
			HE::uiEmitRing(tree, HE::uiFocusRingTarget(tree, *it.n), canvas,
			               HE::kUIFocusRingColour, out);
		for (std::size_t i = first; i < out.size(); ++i)
		{
			UIRenderObject& q = out[i];
			q.position += off;
			q.rotationPivot += off;
			if (q.clipRect.z > 0.0f && q.clipRect.w > 0.0f)
			{ q.clipRect.x += off.x; q.clipRect.y += off.y; }
			if (outer.z > 0.0f)
			{
				q.clipRect = intersectClip(q.clipRect, outer);
				// Clipped away entirely: a zero-sized scissor would read as
				// "unclipped" downstream, so the quad is made invisible instead.
				if (q.clipRect.z <= 0.0f || q.clipRect.w <= 0.0f)
				{ q.color.a = 0.0f; q.borderWidth = 0.0f; q.size = glm::vec2(0.0f); }
			}
		}
		{
			QuadSpan span{ HE::uiSortKey(it.n->layer, it.depth + depthBase), rankPrefix,
			               first, out.size() - first };
			span.rank.push_back(it.index);
			spans.push_back(std::move(span));
		}

		if (it.n->type() != UIWidgetType::WidgetRef) continue;
		const auto* ref = dynamic_cast<const HE::UIWidgetRef*>(it.n);
		const HE::UIWidgetTree* sub = embeddedTreeFor(ctx, it.n->getProp("Widget").s);
		if (!sub) continue;
		// The ref's own clip (from ITS ancestors) bounds everything inside it.
		glm::vec4 inner = outer;
		HE::UIWidgetRect clip{};
		if (HE::uiElementClipRect(tree, *it.n, clip, layout))
		{
			inner = intersectClip(inner, { off.x + clip.x * kx, off.y + clip.y * ky,
			                               std::max(0.0f, clip.w * kx), std::max(0.0f, clip.h * ky) });
			if (inner.z <= 0.0f || inner.w <= 0.0f) continue;
		}
		const HE::UIWidgetCanvas subCanvas = embeddedCanvasFor(*sub, it.r.w, it.r.h);
		const int subOffset = depth == 0 ? designOffsetOf(it.n->id)
		                    : designOffset < 0 ? -1 : designOffsetOf(designOffset + it.n->id);
		HE::UIWidgetTree laid = laidEmbeddedCopy(*sub, ref, subCanvas, subOffset);
		const std::size_t firstSub = out.size();
		// One level further in, under this reference: its roots are one deeper
		// than the reference itself, as the graft hangs them.
		std::vector<int> subRank = rankPrefix;
		subRank[0] += 1;
		subRank.push_back(it.index);
		emitTreeSpans(ctx, laid, &subCanvas, subCanvas.scaleX * kx, subCanvas.scaleY * ky,
		              { off.x + it.r.x * kx, off.y + it.r.y * ky }, inner, depth + 1,
		              depth == 0 ? &tree : nullptr, ref, subOffset,
		              depthBase + it.depth + 1, subRank, spans, out);

		// At runtime the embedded elements are the ref's CHILDREN, so its Render
		// Opacity and its rotation (and its ancestors') fold down onto them in
		// uiEmitElement. Here they are a tree of their own and never met the ref,
		// so the same two are applied to what they just emitted.
		const float alpha = HE::uiElementEffectiveOpacity(tree, *it.n);
		if (alpha < 1.0f)
			for (std::size_t i = firstSub; i < out.size(); ++i)
			{
				out[i].color.a *= alpha;
				if (out[i].materialAssetId != HE::UUID{}) out[i].uiState.z = out[i].color.a;
			}
		HE::UIRotation rot;
		if (HE::uiElementRotation(tree, *it.n, rot, &canvas))
		{
			// The ref's frame turns every point x into R(x - src) + dst. A quad
			// that turns about its own pivot c keeps doing so about where c went,
			// by the sum of the two angles (an unrotated one: about its middle).
			const float rad = rot.degrees * 3.14159265358979323846f / 180.0f;
			const float cs = std::cos(rad), sn = std::sin(rad);
			const glm::vec2 src(off.x + rot.srcX * kx, off.y + rot.srcY * ky);
			const glm::vec2 dst(off.x + rot.dstX * kx, off.y + rot.dstY * ky);
			for (std::size_t i = firstSub; i < out.size(); ++i)
			{
				UIRenderObject& q = out[i];
				const glm::vec2 c = q.rotation != 0.0f ? q.rotationPivot : q.position + q.size * 0.5f;
				const glm::vec2 d = c - src;
				const glm::vec2 moved(dst.x + d.x * cs - d.y * sn, dst.y + d.x * sn + d.y * cs);
				q.position     += moved - c;
				q.rotationPivot = moved;
				q.rotation     += rad;
			}
		}
	}
}

// ── The canvas of an application that ships on the software renderer ─────────
// Its picture is the CPU rasterizer's, so that is what the designer shows: the
// quads go through a SoftwareRenderer of the editor's own (RasterizeUI, the
// app's own texture decode and draw) and the pixels are uploaded through the
// editor's renderer. Materials therefore fall back to Schicht 0 here, exactly
// as they do in the shipped application.
//
// Rasterized and uploaded only when the quads change (or once a second, for a
// texture that finished loading under the same id) — a CPU frame plus an
// upload every frame for a canvas nobody touches would be waste. There is no
// in-place texture update on IRenderer, so a changed picture is a new texture;
// the old one is released a few frames later, never while a frame in flight
// may still sample it.
void* softwareCanvas(AppContext& ctx, const std::vector<UIRenderObject>& quads,
                     uint32_t w, uint32_t h, const glm::vec4& clear, uint32_t slot)
{
	static std::unique_ptr<IRenderer> s_cpu;
	if (!s_cpu)
	{
		if (!RendererFactory::Available(HE::RendererBackend::Software)) return nullptr;
		s_cpu = RendererFactory::Create(HE::RendererBackend::Software);
		if (!s_cpu) return nullptr;
		s_cpu->Initialize(nullptr);
	}
	s_cpu->SetContentManager(ctx.contentManager);

	struct Slot
	{
		std::vector<UIRenderObject> quads;
		uint32_t w = 0, h = 0;
		void*  tex = nullptr;
		double at  = -1.0;
		IRenderer* owner = nullptr;
		bool animated = false;
	};
	struct Retired { void* tex; IRenderer* owner; int frame; };
	static Slot s_slots[IRenderer::kUIPreviewSlots];
	static std::vector<Retired> s_retired;

	// A texture is released only through the renderer that made it, and only
	// while that is still the editor's renderer: after a backend switch the old
	// one is gone, and its textures went with it.
	const int frame = ImGui::GetFrameCount();
	for (std::size_t i = 0; i < s_retired.size();)
		if (s_retired[i].owner != ctx.renderer || frame - s_retired[i].frame > 3)
		{
			if (s_retired[i].owner == ctx.renderer)
				ctx.renderer->DestroyImGuiTexture(s_retired[i].tex);
			s_retired.erase(s_retired.begin() + static_cast<std::ptrdiff_t>(i));
		}
		else ++i;

	Slot& s = s_slots[std::min<uint32_t>(slot, IRenderer::kUIPreviewSlots - 1)];
	if (s.owner != ctx.renderer) s = Slot{};
	const double now = ImGui::GetTime();
	// A material that reads the clock or the backdrop changes under the same
	// quads, so such a picture is never reused.
	const bool same = s.tex && s.owner == ctx.renderer && s.w == w && s.h == h &&
	                  !s.animated && now - s.at < 1.0 && s.quads == quads;
	if (same) return s.tex;

	std::vector<uint8_t> px;
	bool animated = false;
	if (!s_cpu->RasterizeUI(quads, w, h, clear, px, &animated)) return nullptr;
	void* tex = ctx.renderer->CreateImGuiTexture(px.data(), int(w), int(h));
	if (!tex) return nullptr;
	if (s.tex) s_retired.push_back({ s.tex, s.owner, frame });
	s.tex = tex; s.owner = ctx.renderer; s.w = w; s.h = h; s.at = now; s.quads = quads;
	s.animated = animated;
	return tex;
}

// The open clip's values, in the tree for exactly as long as this object lives.
// See the comment at its use in drawCanvas for why it is an RAII guard and not
// a pair of calls.
struct ScrubPreview
{
	HE::UIWidgetTree* tree = nullptr;
	std::vector<std::pair<std::pair<int, std::string>, UIPropValue>> saved;

	explicit ScrubPreview(State& st)
	{
		if (st.clipIndex < 0 ||
		    st.clipIndex >= static_cast<int>(st.tree.animations.size())) return;
		std::vector<HE::UIAnimSample> samples;
		HE::uiAnimEvaluate(st.tree.animations[st.clipIndex], st.playhead, samples);
		if (samples.empty()) return;
		tree = &st.tree;
		for (const HE::UIAnimSample& s : samples)
		{
			UIElement* e = tree->find(s.element);
			if (!e) continue;
			const UIPropValue cur = e->getPropAny(s.prop);
			// A track whose property changed type under it is skipped rather
			// than written — the same check the runtime makes.
			if (cur.type != s.value.type) continue;
			saved.push_back({ { s.element, s.prop }, cur });
			e->setPropAny(s.prop, s.value);
		}
	}
	~ScrubPreview()
	{
		if (!tree) return;
		for (const auto& [where, value] : saved)
			if (UIElement* e = tree->find(where.first)) e->setPropAny(where.second, value);
	}
	ScrubPreview(const ScrubPreview&) = delete;
	ScrubPreview& operator=(const ScrubPreview&) = delete;
};

// The reset-view button in the bottom-right corner of a canvas: it zooms the
// view back until the whole thing fits again.
//
// Two halves, because ImGui hands a click to whichever overlapping item was
// submitted FIRST: the canvas is one big InvisibleButton, so a button submitted
// after it never saw a click (the canvas started a drag instead). Submit() runs
// before the canvas, owns the corner, and the plate is painted by Draw() after
// everything else so it stays on top of what the canvas drew.
struct FitCorner
{
	ImVec2 p0{ 0, 0 }, p1{ 0, 0 };
	bool   pressed = false;
	bool   hot     = false;
};

FitCorner fitCornerSubmit(const char* id, const ImVec2& origin, const ImVec2& avail)
{
	FitCorner c;
	const float size = ImGui::GetFrameHeight() + 4.0f;
	const float gap  = 10.0f;
	c.p0 = ImVec2(origin.x + avail.x - size - gap, origin.y + avail.y - size - gap);
	c.p1 = ImVec2(c.p0.x + size, c.p0.y + size);
	ImGui::SetCursorScreenPos(c.p0);
	c.pressed = ImGui::InvisibleButton(id, ImVec2(size, size));
	c.hot     = ImGui::IsItemHovered();
	if (c.hot) ImGui::SetTooltip("Fit the view \xe2\x80\x94 zoom and pan back until everything is in");
	// Back to where the canvas surface starts, so it is laid out as before.
	ImGui::SetCursorScreenPos(origin);
	return c;
}

void fitCornerDraw(const FitCorner& c)
{
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float size = c.p1.x - c.p0.x;
	dl->AddRectFilled(c.p0, c.p1, c.hot ? IM_COL32(58, 58, 64, 235) : IM_COL32(32, 32, 36, 215), 5.0f);
	dl->AddRect(c.p0, c.p1, IM_COL32(255, 255, 255, c.hot ? 60 : 30), 5.0f);
	EditorToolbar::iconFit(dl, ImVec2((c.p0.x + c.p1.x) * 0.5f, (c.p0.y + c.p1.y) * 0.5f),
	                       size * 0.55f,
	                       c.hot ? IM_COL32(235, 235, 240, 255) : IM_COL32(190, 190, 198, 255));
}

// ── Component palette ────────────────────────────────────────────────────────
// The palette used to be one button per type in registry order — twenty-four
// identical bars with no hint of which is a layout box and which is an input.
// It is a grid of tiles now, each with a small drawing of what the component
// looks like, under headings that say what KIND of thing it is.

// "HorizontalBox" → "Horizontal Box": the on-disk type name, readable.
std::string spacedTypeName(const char* n)
{
	std::string out;
	for (const char* p = n; *p; ++p)
	{
		if (p != n && std::isupper(static_cast<unsigned char>(*p)) &&
		    !std::isupper(static_cast<unsigned char>(p[-1])))
			out += ' ';
		out += *p;
	}
	return out;
}

// A 24 px-ish pictogram of the component, centred on `c`. Plain strokes, so it
// takes the tile's colour and needs no texture.
// How big the palette's tiles are, against a 1080-point-tall screen. The tiles
// were fixed sizes in the points the UI is laid out in, so on a screen with more
// points (a 1440p or 4K monitor at 100 %) they were a smaller part of it — and on
// a Retina laptop and a 27" monitor the same palette looked like two different
// panels. Scaled with the height of the monitor the editor is on, in those same
// points, they take the same share of it everywhere. Never below 1: a laptop
// keeps the size it has. Without a monitor list (headless) the window's height
// stands in for the monitor's.
float paletteScreenScale()
{
	const ImGuiViewport* vp = ImGui::GetMainViewport();
	if (!vp) return 1.0f;
	float height = vp->Size.y;
	const ImVec2 centre(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f);
	for (const ImGuiPlatformMonitor& m : ImGui::GetPlatformIO().Monitors)
		if (centre.x >= m.MainPos.x && centre.x < m.MainPos.x + m.MainSize.x &&
		    centre.y >= m.MainPos.y && centre.y < m.MainPos.y + m.MainSize.y)
		{
			height = m.MainSize.y;
			break;
		}
	// In steps of a twentieth, so a window dragged between monitors of nearly the
	// same size does not shuffle the tiles.
	return std::clamp(std::round(height / 1080.0f * 20.0f) / 20.0f, 1.0f, 2.5f);
}

void paletteGlyph(ImDrawList* dl, const ImVec2& c, float size, UIWidgetType t, ImU32 col)
{
	const float h  = size * 0.5f;
	const float th = std::max(1.2f, size * 0.07f);
	const ImU32 dim = (col & 0x00FFFFFFu) | (0x70u << 24);
	const auto P = [&](float x, float y) { return ImVec2(c.x + x * h, c.y + y * h); };
	const auto box = [&](float x0, float y0, float x1, float y1, ImU32 cc, float r = 0.12f)
	{ dl->AddRect(P(x0, y0), P(x1, y1), cc, r * size, 0, th); };
	const auto fill = [&](float x0, float y0, float x1, float y1, ImU32 cc, float r = 0.1f)
	{ dl->AddRectFilled(P(x0, y0), P(x1, y1), cc, r * size); };
	const auto line = [&](float x0, float y0, float x1, float y1, ImU32 cc = 0)
	{ dl->AddLine(P(x0, y0), P(x1, y1), cc ? cc : col, th); };

	switch (t)
	{
	case UIWidgetType::Panel:       box(-0.9f, -0.7f, 0.9f, 0.7f, col); fill(-0.9f, -0.7f, 0.9f, 0.7f, dim); break;
	case UIWidgetType::Image:
		box(-0.9f, -0.7f, 0.9f, 0.7f, col);
		dl->AddTriangleFilled(P(-0.7f, 0.5f), P(-0.15f, -0.15f), P(0.4f, 0.5f), col);
		dl->AddCircleFilled(P(0.45f, -0.3f), 0.15f * h * 2.0f, col); break;
	case UIWidgetType::Text:
		line(-0.7f, -0.6f, 0.7f, -0.6f); line(0.0f, -0.6f, 0.0f, 0.7f); break;
	case UIWidgetType::Button:
		box(-0.9f, -0.45f, 0.9f, 0.45f, col, 0.2f); line(-0.4f, 0.0f, 0.4f, 0.0f); break;
	case UIWidgetType::CheckBox:
		box(-0.7f, -0.7f, 0.7f, 0.7f, col);
	{
		const ImVec2 tick[3] = { P(-0.4f, 0.0f), P(-0.1f, 0.35f), P(0.45f, -0.35f) };
		dl->AddPolyline(tick, 3, col, 0, th);
		break;
	}
	case UIWidgetType::RadioButton:
		dl->AddCircle(c, 0.7f * h, col, 0, th); dl->AddCircleFilled(c, 0.32f * h, col); break;
	case UIWidgetType::Slider:
		line(-0.9f, 0.0f, 0.9f, 0.0f, dim); line(-0.9f, 0.0f, 0.2f, 0.0f);
		dl->AddCircleFilled(P(0.2f, 0.0f), 0.3f * h, col); break;
	case UIWidgetType::ProgressBar:
		box(-0.9f, -0.3f, 0.9f, 0.3f, col, 0.15f); fill(-0.9f, -0.3f, 0.2f, 0.3f, col, 0.15f); break;
	case UIWidgetType::TextInput:
		box(-0.9f, -0.45f, 0.9f, 0.45f, col); line(-0.5f, -0.2f, -0.5f, 0.2f); break;
	case UIWidgetType::ComboBox:
		box(-0.9f, -0.45f, 0.9f, 0.45f, col);
		dl->AddTriangleFilled(P(0.35f, -0.12f), P(0.75f, -0.12f), P(0.55f, 0.18f), col); break;
	case UIWidgetType::VerticalBox:
		for (int i = 0; i < 3; ++i) fill(-0.8f, -0.8f + i * 0.58f, 0.8f, -0.4f + i * 0.58f, i == 1 ? col : dim);
		break;
	case UIWidgetType::HorizontalBox:
		for (int i = 0; i < 3; ++i) fill(-0.8f + i * 0.58f, -0.8f, -0.4f + i * 0.58f, 0.8f, i == 1 ? col : dim);
		break;
	case UIWidgetType::WrapBox:
		fill(-0.9f, -0.7f, -0.2f, -0.2f, col); fill(-0.05f, -0.7f, 0.9f, -0.2f, dim);
		fill(-0.9f, 0.1f, 0.3f, 0.6f, dim); fill(0.45f, 0.1f, 0.9f, 0.6f, col); break;
	case UIWidgetType::Grid:
		for (int r = 0; r < 2; ++r) for (int q = 0; q < 2; ++q)
			fill(-0.85f + q * 0.95f, -0.85f + r * 0.95f, -0.1f + q * 0.95f, -0.1f + r * 0.95f,
			     (r + q) % 2 ? dim : col);
		break;
	case UIWidgetType::ScrollBox:
		box(-0.8f, -0.8f, 0.8f, 0.8f, col); fill(0.45f, -0.6f, 0.65f, 0.1f, col, 0.05f); break;
	case UIWidgetType::Spacer:
		line(-0.9f, 0.0f, 0.9f, 0.0f); line(-0.9f, -0.35f, -0.9f, 0.35f); line(0.9f, -0.35f, 0.9f, 0.35f); break;
	case UIWidgetType::ContextMenu:
		box(-0.7f, -0.8f, 0.7f, 0.8f, col); line(-0.4f, -0.4f, 0.4f, -0.4f);
		line(-0.4f, 0.0f, 0.4f, 0.0f); line(-0.4f, 0.4f, 0.4f, 0.4f); break;
	case UIWidgetType::SafeArea:
		box(-0.9f, -0.7f, 0.9f, 0.7f, dim); box(-0.6f, -0.4f, 0.6f, 0.4f, col); break;
	case UIWidgetType::Toast:
		box(-0.9f, 0.1f, 0.9f, 0.75f, col); line(-0.5f, 0.42f, 0.5f, 0.42f);
		box(-0.9f, -0.75f, 0.9f, -0.1f, dim); break;
	case UIWidgetType::Carousel:
		box(-0.5f, -0.75f, 0.5f, 0.35f, col);
		line(-0.75f, -0.45f, -0.9f, -0.2f); line(-0.9f, -0.2f, -0.75f, 0.05f);
		line(0.75f, -0.45f, 0.9f, -0.2f); line(0.9f, -0.2f, 0.75f, 0.05f);
		fill(-0.35f, 0.6f, -0.15f, 0.8f, dim); fill(-0.1f, 0.6f, 0.1f, 0.8f, col);
		fill(0.15f, 0.6f, 0.35f, 0.8f, dim); break;
	case UIWidgetType::InputGlyph:
		box(-0.7f, -0.7f, 0.7f, 0.7f, col); line(-0.25f, -0.3f, -0.25f, 0.3f);
		line(-0.25f, -0.3f, 0.25f, -0.3f); line(-0.25f, 0.0f, 0.15f, 0.0f); line(-0.25f, 0.3f, 0.25f, 0.3f); break;
	case UIWidgetType::Separator:
		line(-0.9f, 0.0f, 0.9f, 0.0f); line(-0.6f, -0.45f, 0.6f, -0.45f, dim); line(-0.6f, 0.45f, 0.6f, 0.45f, dim); break;
	case UIWidgetType::Splitter:
		box(-0.9f, -0.7f, 0.9f, 0.7f, col); line(0.0f, -0.7f, 0.0f, 0.7f); break;
	case UIWidgetType::NamedSlot:
		for (int i = 0; i < 4; ++i)
		{
			const float a = -0.8f + i * 0.45f;
			line(a, -0.7f, a + 0.25f, -0.7f); line(a, 0.7f, a + 0.25f, 0.7f);
			line(-0.9f, a - 0.1f, -0.9f, a + 0.15f); line(0.9f, a - 0.1f, 0.9f, a + 0.15f);
		}
		break;
	case UIWidgetType::TabBox:
		fill(-0.9f, -0.75f, -0.1f, -0.3f, col, 0.1f); fill(0.0f, -0.75f, 0.6f, -0.3f, dim, 0.1f);
		box(-0.9f, -0.3f, 0.9f, 0.75f, col); break;
	case UIWidgetType::Accordion:
		fill(-0.9f, -0.85f, 0.9f, -0.45f, col); box(-0.9f, -0.4f, 0.9f, 0.1f, dim);
		fill(-0.9f, 0.2f, 0.9f, 0.6f, col); break;
	case UIWidgetType::ListView:
		for (int i = 0; i < 3; ++i) { dl->AddCircleFilled(P(-0.7f, -0.55f + i * 0.55f), 0.1f * h * 2.0f, col);
			line(-0.4f, -0.55f + i * 0.55f, 0.9f, -0.55f + i * 0.55f); }
		break;
	case UIWidgetType::TreeView:
		line(-0.8f, -0.6f, 0.4f, -0.6f); line(-0.45f, -0.05f, 0.8f, -0.05f);
		line(-0.45f, 0.55f, 0.8f, 0.55f); line(-0.8f, -0.6f, -0.8f, 0.55f, dim);
		line(-0.8f, 0.55f, -0.45f, 0.55f, dim); line(-0.8f, -0.05f, -0.45f, -0.05f, dim); break;
	case UIWidgetType::DatePicker:
		box(-0.85f, -0.75f, 0.85f, 0.75f, col); fill(-0.85f, -0.75f, 0.85f, -0.3f, col, 0.05f);
		for (int r = 0; r < 2; ++r) for (int q = 0; q < 3; ++q)
			dl->AddCircleFilled(P(-0.5f + q * 0.5f, 0.05f + r * 0.35f), 0.08f * h * 2.0f, dim);
		break;
	case UIWidgetType::ColorPicker:
		box(-0.85f, -0.75f, 0.85f, 0.75f, col); fill(-0.65f, -0.55f, 0.2f, 0.55f, dim);
		fill(0.4f, -0.55f, 0.65f, 0.55f, col, 0.05f); break;
	default:
		box(-0.8f, -0.8f, 0.8f, 0.8f, col); break;
	}
}

void drawCanvas(State& st, AppContext& ctx, const ImVec2& avail)
{
	// What a bound colour resolves to, for everything this frame draws — taken
	// from the editor's OWN widget runtime, which is the same object the live
	// preview resolves against. Asking it rather than keeping a second copy is
	// what stops the designer and the preview from showing two different themes
	// for one asset (see themedColor).
	if (ctx.world)
	{
		g_previewTheme = &ctx.world->widgets().theme();
		g_previewMode  = ctx.world->widgets().themeMode();
	}
	// The theme asset behind the canvas — the one picked in the toolbar, or the
	// one this widget names for itself — is re-read when the file changed, so
	// saving it in its own editor lands here in the same frame. Costs a string
	// compare when nothing happened.
	if (st.themeSource != 1 && st.themeSource != 2) resolvePreviewTheme(st, ctx);
	// …unless this tab is looking at the widget under another theme, or in the
	// other mode. Two independent overrides on top of the same default, so
	// "the project's theme, dark" and "the preview's theme, dark" are both
	// reachable — and neither writes anything back into the runtime.
	if (st.themeSource != 0 && st.themeOverrideOk) g_previewTheme = &st.themeOverride;
	if (st.themeModeOverride != 0)
		g_previewMode = st.themeModeOverride == 1 ? HE::UIThemeMode::Light
		                                         : HE::UIThemeMode::Dark;

	// ── The open clip, at the playhead ───────────────────────────────────────
	// Applied for the length of THIS function and taken back on the way out, so
	// nothing outside one frame's drawing ever sees a scrubbed value: not the
	// save, not an undo snapshot, not the collaboration mirror. A preview that
	// leaks into the document is data loss dressed up as a preview, and the
	// alternative — restoring at five call sites — is five places to forget.
	//
	// Inside the frame it applies to the picking as well as the picture, which
	// is right: you click what you can see.
	//
	// Under it, by the same rule, what the widget's PreConstruct sets (§5 of
	// docs/widget-pre-construct-design.md): re-run when the document changed,
	// applied first and taken back last, so an open clip plays on top of it
	// the way an animation plays over a constructed widget at runtime.
	refreshDesignTimeRun(st, ctx);
	struct DesignScope
	{
		explicit DesignScope(const State& s)
		{ g_design = EditorSettingsPanel::widgetRunPreConstruct() && s.design.ran ? &s.design : nullptr; }
		~DesignScope() { g_design = nullptr; }
	} const designScope(st);
	const DesignTimePreview designPreview(st);
	const ScrubPreview scrub(st);
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImVec2 origin = ImGui::GetCursorScreenPos();

	const FitCorner fitBtn = fitCornerSubmit("##uifit", origin, avail);
	if (fitBtn.pressed) { st.zoom = 1.0f; st.pan = ImVec2(0, 0); }

	// Invisible button = canvas interaction surface (captures mouse, no move of window).
	ImGui::InvisibleButton("##uicanvas", avail,
		ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
		ImGuiButtonFlags_MouseButtonMiddle);
	const bool hovered = ImGui::IsItemHovered();
	const bool canvasHeld = ImGui::IsItemActive();   // a press that began on it
	const ImVec2 mouse = ImGui::GetMousePos();
	st.canvasFocused = ImGui::IsWindowFocused();

	// What the designer lays out in: the authored canvas, or — once a preview
	// screen is picked in Details → Canvas — exactly what the runtime resolves
	// for that screen. Under a uniform scale mode that canvas has a DIFFERENT
	// size than the authored one, and seeing that is the entire point: it is
	// where an edge-anchored element proves it still reaches the edge.
	const bool previewing = st.previewIndex != 0 && st.previewW > 0.0f && st.previewH > 0.0f;
	const HE::UIWidgetCanvas previewCanvas = previewing
		? HE::uiResolveCanvas(st.tree, st.previewW, st.previewH)
		: HE::UIWidgetCanvas{};
	const HE::UIWidgetCanvas* layoutCanvas = previewing ? &previewCanvas : nullptr;
	const float canvasW = previewing ? previewCanvas.width  : st.tree.canvasWidth;
	const float canvasH = previewing ? previewCanvas.height : st.tree.canvasHeight;

	// Fit scale, then user zoom / pan.
	const float fit = std::min(avail.x / canvasW, avail.y / canvasH) * 0.92f;
	const float s = std::max(0.02f, fit * st.zoom);
	const ImVec2 canvasPx(canvasW * s, canvasH * s);
	const ImVec2 cTL(origin.x + (avail.x - canvasPx.x) * 0.5f + st.pan.x,
	                 origin.y + (avail.y - canvasPx.y) * 0.5f + st.pan.y);

	auto toScreen = [&](const ImVec2& c) { return ImVec2(cTL.x + c.x * s, cTL.y + c.y * s); };
	auto toCanvas = [&](const ImVec2& p) { return ImVec2((p.x - cTL.x) / s, (p.y - cTL.y) / s); };

	// ── Try: the live instance takes this frame's input ──────────────────────
	// Its "screen" is the canvas rectangle as drawn here, in framebuffer
	// pixels, and its display scale is what one canvas unit measures in them —
	// with those two the runtime resolves the very canvas the designer shows
	// (uiResolveCanvasFor), in every scale mode, at every zoom.
	const ImVec2 tryFb = ImGui::GetIO().DisplayFramebufferScale;
	const float  tryVpW = canvasPx.x * tryFb.x, tryVpH = canvasPx.y * tryFb.y;
	const float  tryPx = (mouse.x - cTL.x) * tryFb.x, tryPy = (mouse.y - cTL.y) * tryFb.y;
	TryRun* const tr = refreshTryRun(st, ctx);
	if (tr)
	{
		tr->wm.setDisplayScale(s * tryFb.x);
		driveTryRun(*tr, tryVpW, tryVpH, tryPx, tryPy, hovered || canvasHeld,
		            canvasHeld && ImGui::IsMouseDown(ImGuiMouseButton_Left),
		            st.canvasFocused, ImGui::GetID("##uitrykeys"));
		// The cursor the element under the pointer asks for, as in the game.
		if (hovered || canvasHeld)
			EditorWidgets::setMouseCursorForUI(static_cast<int>(tr->wm.hoverCursor()));
	}

	// ── Wheel / swipe over the canvas ────────────────────────────────────────
	// The same grammar as the HorizonCode graph. Mouse: the wheel zooms about the
	// cursor. Trackpad: the two-finger swipe PANS the view and the pinch — which
	// arrives as Ctrl/Cmd+scroll — zooms; the modifier is checked first so a zoom
	// can never fall through into a pan.
	//
	// Gated on the canvas REGION, not on the surface button's hover: an element
	// under the cursor, the reset button in the corner, or a drag in flight all
	// turn that hover off, and wheel input must not die when the pointer crosses
	// them. An open popup owns the wheel (its own list scrolls), as in the graph.
	// The pointer is never warped: a pan moves the picture under a still cursor,
	// and a zoom keeps the canvas point under the cursor where it was.
	const bool popupOpen =
		ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
	const bool wheelHot =
		!popupOpen &&
		mouse.x >= origin.x && mouse.y >= origin.y &&
		mouse.x <  origin.x + avail.x && mouse.y < origin.y + avail.y &&
		ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
		                       ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
	if (wheelHot)
	{
		const ImGuiIO& gio = ImGui::GetIO();
		const bool zoomMod = gio.KeyCtrl || gio.KeySuper;
		// Zoom about the cursor: the canvas point under it stays where it is.
		const auto zoomBy = [&](float factor)
		{
			const ImVec2 before = toCanvas(mouse);
			st.zoom = std::clamp(st.zoom * factor, 0.15f, 8.0f);
			const float s2 = std::max(0.02f, fit * st.zoom);
			st.pan.x += mouse.x - (origin.x + (avail.x - canvasW * s2) * 0.5f
			                       + st.pan.x + before.x * s2);
			st.pan.y += mouse.y - (origin.y + (avail.y - canvasH * s2) * 0.5f
			                       + st.pan.y + before.y * s2);
		};
		// The pinch (macOS: the native magnify event, see EditorInput.h).
		if (const float pinch = EditorInput::pinchDelta(); pinch != 0.0f)
			zoomBy(std::max(0.1f, 1.0f + pinch * 2.0f));
		// Try: the wheel belongs to a scroll box under the cursor first, and
		// what it does not take still moves the view.
		if (tr && !zoomMod && gio.MouseWheel != 0.0f &&
		    tr->wm.processWheel(tryVpW, tryVpH, tryPx, tryPy, gio.MouseWheel))
		{
		}
		else if (EditorInput::trackpadActive() && !zoomMod)
		{
			constexpr float kSwipeToPx = 16.0f;   // wheel units → canvas pixels
			st.pan.x += gio.MouseWheelH * kSwipeToPx;
			st.pan.y += gio.MouseWheel  * kSwipeToPx;
		}
		else if (gio.MouseWheel != 0.0f)
			zoomBy(1.0f + gio.MouseWheel * 0.1f);
	}
	if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
	                ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
	{
		const ImVec2 d = ImGui::GetIO().MouseDelta;
		st.pan.x += d.x; st.pan.y += d.y;
	}

	// Background + canvas rect + grid.
	dl->AddRectFilled(origin, ImVec2(origin.x + avail.x, origin.y + avail.y),
	                  IM_COL32(28, 28, 30, 255));
	dl->AddRectFilled(cTL, ImVec2(cTL.x + canvasPx.x, cTL.y + canvasPx.y),
	                  IM_COL32(12, 12, 14, 255));

	// Auto-sizing elements fit themselves before the rects resolve, so the
	// designer shows the same box the runtime will (see uiApplyAutoSize).
	HE::uiApplyAutoSize(st.tree, layoutCanvas);
	// …and every WidgetRef learns where its component's slots are, so a child
	// authored under it resolves into the slot below, not over the whole ref.
	refreshDesignSlots(ctx, st.tree, layoutCanvas);

	// ── The picture, drawn by the renderer ───────────────────────────────────
	// The widget as the game will draw it: the tree's quads (emitTreeQuads)
	// through the active backend's own UI pass, into a target the size of the
	// VISIBLE part of the canvas in framebuffer pixels — sharp on a Retina
	// screen and never larger than the panel, however far it is zoomed in.
	// A backend without that path (nullptr) gets the CPU rasterizer's picture
	// of the same quads; ImGui only draws the designer's aids on top.
	const float grid = 64.0f * s;
	void* canvasTex = nullptr;
	bool  cpuCanvas = false;
	ImVec2 visMn(std::max(cTL.x, origin.x), std::max(cTL.y, origin.y));
	ImVec2 visMx(std::min(cTL.x + canvasPx.x, origin.x + avail.x),
	             std::min(cTL.y + canvasPx.y, origin.y + avail.y));
	if (ctx.renderer && visMx.x > visMn.x + 1.0f && visMx.y > visMn.y + 1.0f)
	{
		const ImVec2 fb = ImGui::GetIO().DisplayFramebufferScale;
		const int tw = static_cast<int>(std::ceil((visMx.x - visMn.x) * fb.x));
		const int th = static_cast<int>(std::ceil((visMx.y - visMn.y) * fb.y));
		const glm::vec2 off((cTL.x - visMn.x) * fb.x, (cTL.y - visMn.y) * fb.y);
		std::vector<UIRenderObject> quads;
		// The grid goes in UNDER the widget, as hairline quads, so the picture
		// can stay opaque and still have the grid behind it.
		if (grid > 8.0f)
			for (int axis = 0; axis < 2; ++axis)
				for (float t = 0.0f; t <= (axis ? canvasPx.y : canvasPx.x) + 0.5f; t += grid)
				{
					UIRenderObject g;
					g.color = { 1.0f, 1.0f, 1.0f, 10.0f / 255.0f };
					g.position = axis ? glm::vec2(off.x, off.y + t * fb.y) : glm::vec2(off.x + t * fb.x, off.y);
					g.size     = axis ? glm::vec2(canvasPx.x * fb.x, fb.y) : glm::vec2(fb.x, canvasPx.y * fb.y);
					quads.push_back(g);
				}
		// Try: the live instance's own quads, moved to where the canvas starts
		// in this target (what emitTreeQuads does with `off`).
		if (tr)
		{
			std::vector<UIRenderObject> live;
			tr->wm.extract(tryVpW, tryVpH, live);
			for (UIRenderObject& q : live)
			{
				q.position += off;
				q.rotationPivot += off;
				if (q.clipRect.z > 0.0f && q.clipRect.w > 0.0f)
				{ q.clipRect.x += off.x; q.clipRect.y += off.y; }
				quads.push_back(std::move(q));
			}
		}
		// A copy: the theme resolves bound colours INTO the tree at runtime, and
		// the document must keep what the author wrote (see g_previewTheme).
		HE::UIWidgetTree page = tr ? HE::UIWidgetTree{} : st.tree;
		// Hidden in the designer: gone from the picture (children with it — the
		// opacity folds down), still there for the layout, so nothing around it
		// moves. On the copy only; the document never hears of it.
		for (int hid : st.designHidden)
			if (UIElement* e = page.find(hid)) e->renderOpacity = 0.0f;
		if (g_previewTheme) HE::uiApplyTheme(page, *g_previewTheme, g_previewMode);
		HE::uiApplyAutoSize(page, layoutCanvas);
		HE::uiUpdateScrollExtents(page);   // an overflowing Scroll Box shows its bar, as at runtime
		// The toolbar's State, on the selection: Disabled is the element's own
		// switch (so its children grey out with it, as at runtime), the others
		// are the render state emitTreeQuads hands each selected element.
		g_stateKind = st.previewState;
		g_stateIds  = selectionIds(st);
		if (st.previewState == 4)
			for (int sid : g_stateIds)
				if (UIElement* e = page.find(sid)) e->enabled = false;
		if (ctx.contentManager)
			for (const std::string& closed : g_ownReleases)
			{
				// The canvas's ("#"), the design-time run's and Try's ("@run#", "@try#").
				WidgetManager::releaseOwnMaterials(*ctx.contentManager, closed + "#");
				WidgetManager::releaseOwnMaterials(*ctx.contentManager, closed + "@");
			}
		g_ownReleases.clear();
		g_ownKeyDoc = &st.relPath;
		emitTreeQuads(ctx, page, layoutCanvas, s * fb.x, s * fb.y, off, glm::vec4(0.0f),
		              0, nullptr, nullptr, -1, quads);
		g_ownKeyDoc = nullptr;
		g_stateKind = 0;
		g_stateIds.clear();
		// One target per designer drawn this frame: two docked side by side
		// must not show each other's picture (IRenderer::kUIPreviewSlots).
		static int slotFrame = -1, slotNext = 0;
		if (slotFrame != ImGui::GetFrameCount()) { slotFrame = ImGui::GetFrameCount(); slotNext = 0; }
		const glm::vec4 clear(12.0f / 255.0f, 12.0f / 255.0f, 14.0f / 255.0f, 1.0f);
		const uint32_t slot = static_cast<uint32_t>(slotNext++);
		// An application with Advanced Shader Effects off SHIPS on the software
		// renderer (BackendRules::forExport), so that is the picture it gets.
		cpuCanvas = ctx.projectManager &&
		            ctx.projectManager->currentProject().appProject &&
		            !ctx.projectManager->currentProject().advancedShaderEffects;
		canvasTex = cpuCanvas
			? softwareCanvas(ctx, quads, static_cast<uint32_t>(tw), static_cast<uint32_t>(th), clear, slot)
			: ctx.renderer->RenderUIPreview(quads, static_cast<uint32_t>(tw),
			                                static_cast<uint32_t>(th), clear, slot);
		// A backend with no GPU preview (Vulkan, D3D) still gets the runtime's
		// quads, drawn on the CPU.
		if (!canvasTex && !cpuCanvas)
		{
			cpuCanvas = true;
			canvasTex = softwareCanvas(ctx, quads, static_cast<uint32_t>(tw),
			                           static_cast<uint32_t>(th), clear, slot);
		}
	}
	if (canvasTex)
	{
		// The GL target is bottom-up; an uploaded CPU picture is top-down on
		// every backend.
		const bool flipY = !cpuCanvas && ctx.backend == HE::RendererBackend::OpenGL;
		dl->AddImage(reinterpret_cast<ImTextureID>(canvasTex), visMn, visMx,
		             flipY ? ImVec2(0, 1) : ImVec2(0, 0), flipY ? ImVec2(1, 0) : ImVec2(1, 1));
	}
	else if (grid > 8.0f)
	{
		for (float x = cTL.x; x <= cTL.x + canvasPx.x + 0.5f; x += grid)
			dl->AddLine(ImVec2(x, cTL.y), ImVec2(x, cTL.y + canvasPx.y), IM_COL32(255,255,255,10));
		for (float y = cTL.y; y <= cTL.y + canvasPx.y + 0.5f; y += grid)
			dl->AddLine(ImVec2(cTL.x, y), ImVec2(cTL.x + canvasPx.x, y), IM_COL32(255,255,255,10));
	}
	dl->AddRect(cTL, ImVec2(cTL.x + canvasPx.x, cTL.y + canvasPx.y),
	            tr ? IM_COL32(255, 170, 40, 255) : IM_COL32(90, 90, 100, 255));
	// Try: the picture is the widget itself and the pointer is ITS pointer — no
	// aids, no selection, no drag, no menu. The frame says so, and what the
	// sandbox turned down is named where the author is looking.
	if (tr)
	{
		dl->AddText(ImVec2(origin.x + 6.0f, origin.y + 4.0f), IM_COL32(255, 190, 90, 255),
		            "Try: the widget is live. Nothing you do here changes the document.");
		// What the pointer is on and what has the focus, by name: "why does
		// this not react" is nearly always one of the two being something else.
		{
			const HE::UIWidgetTree* live = tr->widget != 0 ? tr->wm.tree(tr->widget) : nullptr;
			const auto nameOf = [&](int id) -> std::string
			{
				const UIElement* e = live && id != 0 ? live->find(id) : nullptr;
				return e ? e->name : std::string("nothing");
			};
			st.tryStatus = "Pointer on: " + nameOf(tr->wm.hoveredElement(tr->widget)) +
			               "     Focus: " + nameOf(tr->wm.focusedElement());
			dl->AddText(ImVec2(origin.x + 6.0f, origin.y + 6.0f + ImGui::GetTextLineHeight()),
			            IM_COL32(230, 190, 110, 220), st.tryStatus.c_str());
		}
		if (!tr->refused.empty())
		{
			std::string msg = "Skipped in the designer: ";
			const std::size_t n = tr->refused.size();
			for (std::size_t i = 0; i < n && i < 4; ++i)
			{
				if (i) msg += ", ";
				const HE::impl::ApiFn* fn = HE::impl::find(tr->refused[i]);
				msg += fn && fn->displayName ? fn->displayName : tr->refused[i].c_str();
			}
			if (n > 4) msg += ", +" + std::to_string(n - 4);
			dl->AddText(ImVec2(origin.x + 6.0f, origin.y + avail.y - ImGui::GetTextLineHeight() - 4.0f),
			            IM_COL32(230, 190, 110, 220), msg.c_str());
		}
		st.dragMode = 0;
		fitCornerDraw(fitBtn);
		return;
	}
	// Paint order: (layer, depth) ascending — same rule as the runtime.
	struct DrawItem { const UIElement* n; int layer; int depth; Rect r; };
	std::vector<DrawItem> items;
	for (const auto& ep : st.tree.elements)
	{
		const UIElement& n = *ep;
		if (!HE::uiElementEffectiveVisible(st.tree, n)) continue;
		// Hidden in the designer: no aids, and nothing to click (topmostAt
		// walks this list).
		if (designHidden(st, n.id)) continue;
		int depth = 0;
		for (const UIElement* c = &n; c->parentId != 0 && depth < 255; ++depth)
		{
			const UIElement* p = st.tree.find(c->parentId);
			if (!p) break;
			c = p;
		}
		// An embedded widget's content is a level deeper than its ref and comes
		// after the page's own elements of that level (emitTreeQuads), so the
		// ref is picked where its content is drawn: over a later sibling.
		const int isRef = n.type() == UIWidgetType::WidgetRef ? 1 : 0;
		items.push_back({ &n, (n.layer * 256 + depth + isRef) * 2 + isRef, depth,
		                  elementCanvasRect(st.tree, n, layoutCanvas) });
	}
	std::stable_sort(items.begin(), items.end(),
		[](const DrawItem& a, const DrawItem& b){ return a.layer < b.layer; });

	dl->PushClipRect(cTL, ImVec2(cTL.x + canvasPx.x, cTL.y + canvasPx.y), true);
	for (const DrawItem& it : items)
	{
		const ImVec2 mn = toScreen(it.r.mn), mx = toScreen(it.r.mx);
		// A clipping ancestor cuts this element off in the designer exactly as
		// it will at runtime (the scissor there, an ImGui clip rect here) —
		// otherwise "Clip Children" is a setting whose effect you cannot see
		// until you press play.
		HE::UIWidgetRect clip{};
		const bool clipped = HE::uiElementClipRect(st.tree, *it.n, clip, layoutCanvas);
		if (clipped)
		{
			if (clip.w <= 0.0f || clip.h <= 0.0f) continue;
			const ImVec2 cmn = toScreen(ImVec2(clip.x, clip.y));
			const ImVec2 cmx = toScreen(ImVec2(clip.x + clip.w, clip.y + clip.h));
			dl->PushClipRect(cmn, cmx, true);
		}
		// The element itself: its picture at full resolution, and the
		// inherited opacity / disabled dim the runtime applies — a menu authored
		// at half opacity has to LOOK half here too.
		drawElementIn(dl, ctx, st.tree, *it.n, mn, mx, s);
		// A WidgetRef shows the widget it embeds, laid out in its slot exactly
		// as the runtime will graft it in. Only when the reference does NOT
		// resolve does the slot fall back to naming what it is missing.
		if (it.n->type() == UIWidgetType::WidgetRef)
		{
			const std::string wp = it.n->getProp("Widget").s;
			if (const HE::UIWidgetTree* sub = embeddedTreeFor(ctx, wp))
				drawEmbeddedTree(dl, ctx, *sub,
				                 dynamic_cast<const HE::UIWidgetRef*>(it.n), mn, mx, s, 0,
				                 &st.tree, designOffsetOf(it.n->id));
			else
			{
				const std::string label = wp.empty()
					? std::string("(no widget)")
					: std::filesystem::path(wp).stem().string() + " (missing)";
				dl->AddText(nullptr, 12.0f * std::max(0.6f, s), ImVec2(mn.x + 4, mn.y + 4),
				            IM_COL32(190, 230, 200, 200), label.c_str());
			}
		}
		if (clipped) dl->PopClipRect();
	}
	dl->PopClipRect();

	// The toolbar's Focus view: from every element the keyboard can land on,
	// an arrow to where each direction takes it (HE::uiNavTarget, the function
	// the runtime walks with), and a ring on the widget's Start Focus. The
	// designer has no graph running, so "can land on" is the element's own
	// answer — one made clickable only by an event node is not in the picture.
	if (st.showFocusPaths)
	{
		const auto reachable = [&](const UIElement& e)
		{
			return (e.interactive() || e.takesPointer || e.draggable) && e.tabIndex >= 0 &&
			       HE::uiElementEffectiveVisible(st.tree, e) && HE::uiElementEffectiveEnabled(st.tree, e);
		};
		const auto centreOf = [&](const UIElement& e)
		{
			const Rect r = elementCanvasRect(st.tree, e, layoutCanvas);
			return toScreen(ImVec2((r.mn.x + r.mx.x) * 0.5f, (r.mn.y + r.mx.y) * 0.5f));
		};
		const ImU32 col = IM_COL32(255, 200, 60, 230);
		for (const auto& ep : st.tree.elements)
		{
			if (!ep || !reachable(*ep)) continue;
			const ImVec2 a = centreOf(*ep);
			dl->AddCircleFilled(a, 3.0f, col);
			if (ep->id == st.tree.startFocus)
			{
				dl->AddCircle(a, 9.0f, col, 0, 2.0f);
				dl->AddText(ImVec2(a.x + 12.0f, a.y - 7.0f), col, "Start");
			}
			for (int dir = 0; dir < 4; ++dir)
			{
				const UIElement* to = st.tree.find(HE::uiNavTarget(st.tree, layoutCanvas, ep->id, dir, reachable));
				if (!to) continue;
				// Pulled a little to the right of its own direction, so the way
				// there and the way back are two lines and not one.
				const ImVec2 b = centreOf(*to);
				const float len = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
				if (len < 1.0f) continue;
				const ImVec2 d((b.x - a.x) / len, (b.y - a.y) / len), nrm(-d.y * 4.0f, d.x * 4.0f);
				const ImVec2 p0(a.x + nrm.x, a.y + nrm.y), p1(b.x + nrm.x - d.x * 8.0f, b.y + nrm.y - d.y * 8.0f);
				dl->AddLine(p0, p1, col, 1.5f);
				dl->AddTriangleFilled(p1, ImVec2(p1.x - d.x * 8.0f + nrm.x, p1.y - d.y * 8.0f + nrm.y),
				                      ImVec2(p1.x - d.x * 8.0f - nrm.x, p1.y - d.y * 8.0f - nrm.y), col);
			}
		}
	}

	// What the Pre Construct sandbox turned down, where the author is looking:
	// a value the graph would load at runtime is missing on the canvas, and
	// this says which call it was — the one to put behind Is Design Time.
	if (g_design && !g_design->refused.empty())
	{
		std::string msg = "Pre Construct skipped in the designer: ";
		const std::size_t n = g_design->refused.size();
		for (std::size_t i = 0; i < n && i < 4; ++i)
		{
			if (i) msg += ", ";
			const HE::impl::ApiFn* fn = HE::impl::find(g_design->refused[i]);
			msg += fn && fn->displayName ? fn->displayName : g_design->refused[i].c_str();
		}
		if (n > 4) msg += ", +" + std::to_string(n - 4);
		dl->AddText(ImVec2(origin.x + 6.0f, origin.y + avail.y - ImGui::GetTextLineHeight() - 4.0f),
		            IM_COL32(230, 190, 110, 220), msg.c_str());
	}

	// ── Selection outline, resize handles, anchor marker ─────────────────────
	const float hs = 4.0f; // handle half-size in px
	int hoveredHandle = -1;
	bool pivotHot = false;   // the pointer is on the pivot marker, or holds it
	UIElement* sel = st.tree.find(st.selected);
	// The other members of the selection: an outline each, thinner than the
	// primary's and without handles — the handles resize ONE element, and the
	// primary is the one Details shows, so it is the one that gets them.
	for (int id : st.selectedMore)
	{
		const UIElement* m = st.tree.find(id);
		if (!m || id == st.selected) continue;
		const Rect mr = elementCanvasRect(st.tree, *m, layoutCanvas);
		dl->AddRect(toScreen(mr.mn), toScreen(mr.mx), IM_COL32(255, 170, 40, 200), 0, 0, 1.5f);
	}
	if (sel)
	{
		const Rect selRect = elementCanvasRect(st.tree, *sel, layoutCanvas);
		const ImVec2 mn = toScreen(selRect.mn), mx = toScreen(selRect.mx);
		dl->AddRect(mn, mx, IM_COL32(255, 170, 40, 255), 0, 0, 2.0f);

		// A child of a layout box is placed BY the box: no anchor marker and no
		// handles, because dragging either would be a control that does nothing.
		const UIElement* boxParent = sel->parentId != 0 ? st.tree.find(sel->parentId) : nullptr;
		if (boxParent && !boxParent->laysOutChildren()) boxParent = nullptr;
		if (boxParent)
		{
			const Rect br = elementCanvasRect(st.tree, *boxParent, layoutCanvas);
			const ImVec2 bmn = toScreen(br.mn), bmx = toScreen(br.mx);
			dl->AddRect(bmn, bmx, IM_COL32(120, 190, 255, 160), 0, 0, 1.5f);
		}
		else
		{

		// Anchor marker inside the parent rect: a crosshair while the anchor is
		// a point, the anchored rectangle itself once it spans a side — that
		// outline IS the thing the element now follows when the parent resizes,
		// so it has to be visible rather than inferred from the details panel.
		const HE::UIWidgetRect ar = HE::uiElementAnchorRect(st.tree, *sel, layoutCanvas);
		const ImVec2 amn = toScreen(ImVec2(ar.x, ar.y));
		const ImVec2 amx = toScreen(ImVec2(ar.x + ar.w, ar.y + ar.h));
		if (ar.w <= 0.01f && ar.h <= 0.01f)
		{
			dl->AddCircle(amn, 5.0f, IM_COL32(255, 170, 40, 200), 0, 1.5f);
			dl->AddLine(ImVec2(amn.x - 8, amn.y), ImVec2(amn.x + 8, amn.y), IM_COL32(255,170,40,160));
			dl->AddLine(ImVec2(amn.x, amn.y - 8), ImVec2(amn.x, amn.y + 8), IM_COL32(255,170,40,160));
		}
		else
		{
			// Inflated by a hair so it reads as the frame around the element
			// rather than as a second outline drawn on top of it.
			dl->AddRect(ImVec2(amn.x - 2.0f, amn.y - 2.0f), ImVec2(amx.x + 2.0f, amx.y + 2.0f),
			            IM_COL32(255, 170, 40, 150), 0, 0, 1.5f);
			const ImVec2 corners[4] = { amn, ImVec2(amx.x, amn.y), ImVec2(amn.x, amx.y), amx };
			for (const ImVec2& c : corners)
				dl->AddCircleFilled(c, 3.0f, IM_COL32(255, 170, 40, 200));
		}

		// Handles: corners + edge midpoints.
		const ImVec2 hpos[8] = {
			mn, ImVec2(mx.x, mn.y), ImVec2(mn.x, mx.y), mx,
			ImVec2((mn.x+mx.x)*0.5f, mn.y), ImVec2((mn.x+mx.x)*0.5f, mx.y),
			ImVec2(mn.x, (mn.y+mx.y)*0.5f), ImVec2(mx.x, (mn.y+mx.y)*0.5f) };
		for (int i = 0; i < 8; ++i)
		{
			const bool hov = std::abs(mouse.x - hpos[i].x) <= hs + 2 &&
			                 std::abs(mouse.y - hpos[i].y) <= hs + 2;
			if (hov && !designLocked(st, sel->id)) hoveredHandle = i;   // locked: no resize
			dl->AddRectFilled(ImVec2(hpos[i].x - hs, hpos[i].y - hs),
			                  ImVec2(hpos[i].x + hs, hpos[i].y + hs),
			                  hov ? IM_COL32(255, 210, 120, 255) : IM_COL32(255, 170, 40, 255));
		}
		} // end of the freely-placed (non-box-child) branch

		// The pivot: the point of the element that sits at its position, and
		// that it turns and scales around. A ringed dot in the element's own
		// rect, white on dark so it reads apart from the orange anchor marker
		// (which says where in the PARENT the position is measured from). Drawn
		// last, over the handles: at 0/0.5/1 it lies exactly on one.
		//
		// It can be taken hold of and put somewhere else in the element. A
		// resize handle under it wins (the corner is the commoner grab; the
		// Pivot row reaches those values), an element too small to press beside
		// the dot keeps the press for moving, and inside a layout box the
		// position is the box's, so there is nothing to keep in place.
		{
			const ImVec2 pv(mn.x + (mx.x - mn.x) * sel->pivotX, mn.y + (mx.y - mn.y) * sel->pivotY);
			pivotHot = st.dragMode == 4 ||
				(hovered && st.dragMode == 0 && hoveredHandle < 0 && !boxParent &&
				 !designLocked(st, sel->id) && mx.x - mn.x >= 28.0f && mx.y - mn.y >= 28.0f &&
				 std::abs(mouse.x - pv.x) <= 6.5f && std::abs(mouse.y - pv.y) <= 6.5f);
			dl->AddCircleFilled(pv, 5.5f, pivotHot ? IM_COL32(255, 170, 40, 255) : IM_COL32(20, 20, 20, 230));
			dl->AddCircle(pv, 5.5f, IM_COL32(255, 255, 255, 255), 0, 1.5f);
			dl->AddCircleFilled(pv, 2.0f, IM_COL32(255, 255, 255, 255));
		}
	}

	// The cursor says what the handle under it does — a plain arrow over a
	// resize grip is the editor claiming there is nothing to grab. Handles are
	// 0..3 corners (TL, TR, BL, BR) then 4..7 edges (T, B, L, R); while a drag
	// is running the cursor follows the handle being HELD, not the one hovered.
	{
		static const ImGuiMouseCursor kHandleCursor[8] = {
			ImGuiMouseCursor_ResizeNWSE, ImGuiMouseCursor_ResizeNESW,
			ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeNWSE,
			ImGuiMouseCursor_ResizeNS,   ImGuiMouseCursor_ResizeNS,
			ImGuiMouseCursor_ResizeEW,   ImGuiMouseCursor_ResizeEW };
		const int active = (st.dragMode == 2 && st.resizeHandle >= 0)
			? st.resizeHandle : (hovered ? hoveredHandle : -1);
		if (pivotHot)
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
		else if (active >= 0 && active < 8)
			ImGui::SetMouseCursor(kHandleCursor[active]);
		else if (st.dragMode == 1)
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);   // moving it
	}

	// ── Mouse interaction ─────────────────────────────────────────────────────
	// `items` is in paint order, so walking it backwards is walking the stack
	// from the top down — the first rect the point falls into is the element
	// that is drawn over all the others there.
	auto topmostAt = [&](const ImVec2& canvasPt) -> int
	{
		for (auto it = items.rbegin(); it != items.rend(); ++it)
		{
			if (canvasPt.x < it->r.mn.x || canvasPt.x > it->r.mx.x ||
			    canvasPt.y < it->r.mn.y || canvasPt.y > it->r.mx.y) continue;
			// The part of an element a clipping ancestor cuts away is not on
			// screen, so it cannot be clicked here either — same rule the
			// runtime hit test follows.
			HE::UIWidgetRect clip{};
			if (HE::uiElementClipRect(st.tree, *it->n, clip, layoutCanvas))
				if (canvasPt.x < clip.x || canvasPt.x > clip.x + clip.w ||
				    canvasPt.y < clip.y || canvasPt.y > clip.y + clip.h) continue;
			// Locked in the designer: the click goes through to what is under it.
			if (designLocked(st, it->n->id)) continue;
			return it->n->id;
		}
		return 0;
	};
	// What a rubber band takes: not what is hidden or locked in the designer.
	const auto bandable = [&](int id) { return !designHidden(st, id) && !designLocked(st, id); };

	// ── Right click: the element menu ────────────────────────────────────────
	// The right button also pans, so the menu opens on a release that did not
	// travel. On an element outside the selection it selects that one first;
	// on empty canvas it selects nothing (Paste is then all the menu offers).
	// Only the request is recorded: the menu changes the tree, and it runs
	// after this function, once the previews above have let go of it.
	if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) st.rightPanned = true;
	if (ImGui::IsMouseReleased(ImGuiMouseButton_Right))
	{
		if (hovered && !st.rightPanned)
		{
			const int top = topmostAt(toCanvas(mouse));
			if (top == 0 || !isSelected(st, top)) selectOnly(st, top);
			st.openCanvasMenu = true;
		}
		st.rightPanned = false;
	}

	if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		st.hasPendingPick = false;
		// An embedded widget is edited where it lives: a double click opens it.
		if (const UIElement* ref = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)
		        ? st.tree.find(topmostAt(toCanvas(mouse))) : nullptr;
		    ref && ref->type() == UIWidgetType::WidgetRef && !ref->getProp("Widget").s.empty())
		{
			g_openRequest = ref->getProp("Widget").s;
			selectOnly(st, ref->id);
		}
		else if (sel && pivotHot)
		{
			st.dragMode = 4;
			st.dragStartMouse = mouse;
			st.dragStartPos[0] = sel->posX;     st.dragStartPos[1] = sel->posY;
			st.dragStartPivot[0] = sel->pivotX; st.dragStartPivot[1] = sel->pivotY;
			st.dragDidEdit = false;
			// A press that does not travel was a click on what lies there, as
			// everywhere else: the dot must not make the middle unclickable.
			st.pendingPick    = topmostAt(toCanvas(mouse));
			st.hasPendingPick = true;
		}
		else if (sel && hoveredHandle >= 0)
		{
			st.dragMode = 2;
			st.resizeHandle = hoveredHandle;
			st.dragStartMouse = mouse;
			st.dragStartPos[0] = sel->posX;  st.dragStartPos[1] = sel->posY;
			st.dragStartSize[0] = sel->sizeX; st.dragStartSize[1] = sel->sizeY;
			st.dragDidEdit = false;
		}
		else
		{
			// Elements that place themselves are the only draggable ones: inside
			// a layout box the position is computed, so a drag would move a
			// number nothing reads. Re-ordering there is the hierarchy's job.
			auto draggable = [&](const UIElement* n2)
			{
				if (!n2 || designLocked(st, n2->id)) return false;
				const UIElement* par = n2->parentId != 0 ? st.tree.find(n2->parentId) : nullptr;
				return !par || !par->laysOutChildren();
			};
			const ImVec2 cpt = toCanvas(mouse);
			const int top = topmostAt(cpt);
			const bool shift = ImGui::GetIO().KeyShift;

			// A press inside the CURRENT selection grabs that selection, even
			// when something else lies over it — otherwise an element under
			// another one could be selected from the hierarchy and then never
			// moved, because the very press that starts the drag re-picks the
			// thing on top.
			//
			// The pick is only deferred, not lost: a press that comes up again
			// without the mouse having travelled was a click, and a click still
			// selects what is on top. So the selection is sticky for DRAGGING
			// and never sticky for LOOKING — which is what keeps a full-screen
			// panel from becoming a selection one can no longer get out of.
			//
			// With several selected the same deferral is what lets the GROUP be
			// dragged by any of its members: the press on a member keeps the
			// set, and only a click (no travel) collapses it to that member.
			bool grabSelection = false;
			if (sel && !shift && draggable(sel))
			{
				if (isSelected(st, top) && top != sel->id)
					grabSelection = true;
				else if (sel->id != top)
				{
					const Rect sr = elementCanvasRect(st.tree, *sel, layoutCanvas);
					grabSelection = cpt.x >= sr.mn.x && cpt.x <= sr.mx.x &&
					                cpt.y >= sr.mn.y && cpt.y <= sr.mx.y;
				}
			}
			if (shift)
			{
				// Shift+click is only ever about the SET: in or out, no drag.
				// On empty canvas it starts a band that ADDS to the selection.
				if (top != 0) selectToggle(st, top);
			}
			else if (grabSelection)
			{
				st.pendingPick    = top;
				st.hasPendingPick = true;
			}
			else if (top == 0 || !isSelected(st, top))
			{
				selectOnly(st, top);
			}
			else
			{
				// A press on the primary itself, or on a member with the primary
				// not draggable: keep the set, and a click collapses it.
				st.pendingPick    = top;
				st.hasPendingPick = true;
			}
			if (top == 0 && !grabSelection)
			{
				// Nothing under the press: a drag from here is a rubber band.
				// Shift on the press keeps what was selected and adds to it;
				// the plain press already deselected above. (A press on a
				// clipped-away part of the selection is a grab, not a band.)
				st.dragMode = 3;
				st.dragStartMouse = mouse;
				st.dragDidEdit = false;
				st.marqueeAdd = shift;
			}
			else if (!shift)
			{
				// A group is dragged by its ROOTS (uiSelectionRoots): a child of
				// a selected panel follows its panel and would be moved twice
				// otherwise. So when the primary is such a child, the panel
				// above it takes over as the primary for the drag — it is the
				// thing that moves, and the snap has to be measured on it,
				// because its frame is the child's and moves along.
				const std::vector<int> roots = HE::uiSelectionRoots(st.tree, selectionIds(st));
				if (!roots.empty() && std::find(roots.begin(), roots.end(), st.selected) == roots.end())
				{
					int cur = st.selected;
					for (std::size_t guard = 0; cur != 0 && guard <= st.tree.elements.size(); ++guard)
					{
						const UIElement* p = st.tree.find(cur);
						cur = p ? p->parentId : 0;
						if (std::find(roots.begin(), roots.end(), cur) != roots.end()) break;
					}
					if (cur != 0)
					{
						st.selectedMore.push_back(st.selected);
						st.selected = cur;
					}
				}
				// Something a layout box places cannot be moved by its
				// position, but it can be carried somewhere else: a drag of
				// it hangs it into whatever it is let go over (mode 5),
				// another place in the same box included.
				if (UIElement* n2 = st.tree.find(st.selected);
				    n2 && !draggable(n2) && !designLocked(st, n2->id))
				{
					st.dragMode = 5;
					st.dragStartMouse = mouse;
					st.dragDidEdit = false;
					st.hangTarget = -1;
				}
				if (UIElement* n2 = st.tree.find(st.selected); n2 && draggable(n2))
				{
					st.dragMode = 1;
					st.hangTarget = -1;
					st.dragStartMouse = mouse;
					st.dragStartPos[0] = n2->posX; st.dragStartPos[1] = n2->posY;
					st.dragDidEdit = false;
					st.dragGroup.clear();
					for (int id : roots)
					{
						if (id == n2->id) continue;
						if (const UIElement* m = st.tree.find(id); m && draggable(m))
							st.dragGroup.push_back({ id, m->posX, m->posY });
					}
				}
			}
		}
	}

	// ── The rubber band ──────────────────────────────────────────────────────
	// Drawn from the press to the cursor once the mouse has travelled; what it
	// holds is decided on release (uiElementsInside), and drawn as a preview
	// meanwhile so the author sees what a release would take.
	if (st.dragMode == 3 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		const float travel = std::max(std::abs(mouse.x - st.dragStartMouse.x),
		                              std::abs(mouse.y - st.dragStartMouse.y));
		if (travel >= 4.0f) st.dragDidEdit = true;   // it became a band, not a click
		if (st.dragDidEdit)
		{
			const ImVec2 a(std::min(mouse.x, st.dragStartMouse.x), std::min(mouse.y, st.dragStartMouse.y));
			const ImVec2 b(std::max(mouse.x, st.dragStartMouse.x), std::max(mouse.y, st.dragStartMouse.y));
			dl->AddRectFilled(a, b, IM_COL32(255, 170, 40, 30));
			dl->AddRect(a, b, IM_COL32(255, 170, 40, 200), 0, 0, 1.0f);
			const ImVec2 ca = toCanvas(a), cb = toCanvas(b);
			const HE::UIWidgetRect box{ ca.x, ca.y, cb.x - ca.x, cb.y - ca.y };
			for (int id : HE::uiElementsInside(st.tree, box, layoutCanvas))
				if (const UIElement* m = bandable(id) ? st.tree.find(id) : nullptr)
				{
					const Rect mr = elementCanvasRect(st.tree, *m, layoutCanvas);
					dl->AddRect(toScreen(mr.mn), toScreen(mr.mx), IM_COL32(255, 170, 40, 120), 0, 0, 1.0f);
				}
		}
	}

	if ((st.dragMode == 1 || st.dragMode == 2) && ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		UIElement* n2 = st.tree.find(st.selected);
		// Nothing moves until the mouse has actually travelled. A few pixels of
		// slack is what separates a click from a drag — without it every click
		// nudges what it selects by a pixel and pushes an undo step for it, and
		// the deferred pick above would never fire.
		const float travel = std::max(std::abs(mouse.x - st.dragStartMouse.x),
		                              std::abs(mouse.y - st.dragStartMouse.y));
		if (!st.dragDidEdit && travel < 4.0f) n2 = nullptr;
		if (n2)
		{
			const ImVec2 d((mouse.x - st.dragStartMouse.x) / s,
			               (mouse.y - st.dragStartMouse.y) / s);
			st.dragDidEdit = true;
			// Always written from the values the drag STARTED at, never from the
			// fields as they stand: this runs twice per frame — once to see where
			// the plain drag lands, once with the snap correction folded in — and
			// a second incremental pass would apply the delta twice.
			const auto applyDrag = [&](const ImVec2& dd)
			{
				if (st.dragMode == 1)
				{
					n2->posX = st.dragStartPos[0] + dd.x;
					n2->posY = st.dragStartPos[1] + dd.y;
					// The rest of the group, by the same delta from where each
					// one started — the snap correction folded into `dd` moves
					// them all, which is what keeps the group rigid.
					for (const State::GroupStart& g : st.dragGroup)
						if (UIElement* m = st.tree.find(g.id))
						{
							m->posX = g.x + dd.x;
							m->posY = g.y + dd.y;
						}
				}
				else if (st.dragMode == 2)
				{
					// Per-axis: dragging the min edge shifts pos by d*(1-pivot) and
					// shrinks size; the max edge grows size and shifts pos by d*pivot.
					ImVec2 dMin, dMax;
					handleDelta(st.resizeHandle, dd, dMin, dMax);
					float nx = st.dragStartSize[0] - dMin.x + dMax.x;
					float ny = st.dragStartSize[1] - dMin.y + dMax.y;
					// The floor is on the RESULTING rect, not on the field: on a
					// stretched axis the field is the difference to the anchored
					// span and is normally negative (an inset), so clamping it at 1
					// would make those handles unusable.
					const HE::UIWidgetRect ar = HE::uiElementAnchorRect(st.tree, *n2, layoutCanvas);
					nx = std::max(1.0f - ar.w, nx);
					ny = std::max(1.0f - ar.h, ny);
					n2->sizeX = nx;
					n2->sizeY = ny;
					n2->posX = st.dragStartPos[0] + dMin.x * (1.0f - n2->pivotX) + dMax.x * n2->pivotX;
					n2->posY = st.dragStartPos[1] + dMin.y * (1.0f - n2->pivotY) + dMax.y * n2->pivotY;
				}
			};
			applyDrag(d);

			// ── Snapping ─────────────────────────────────────────────────────
			// The correction is measured on the RESOLVED rect and then added
			// back to `d`, which works for both gestures for the same reason:
			// handleDelta routes d.x into whichever of dMin/dMax the handle
			// owns, and a rect's moving edge follows that component 1:1.
			st.hasSnapGuide[0] = st.hasSnapGuide[1] = false;
			if (st.snapOn && !ImGui::GetIO().KeyAlt)
			{
				// A resize offers only the edge under the cursor. The other one
				// is standing still, and snapping it would move a side nobody
				// took hold of. Handles: 0..3 corners TL/TR/BL/BR, 4..7 T/B/L/R.
				int maskX = HE::kUISnapAll, maskY = HE::kUISnapAll;
				if (st.dragMode == 2)
				{
					static const int kMaskX[8] = { HE::kUISnapMin, HE::kUISnapMax,
						HE::kUISnapMin, HE::kUISnapMax, 0, 0, HE::kUISnapMin, HE::kUISnapMax };
					static const int kMaskY[8] = { HE::kUISnapMin, HE::kUISnapMin,
						HE::kUISnapMax, HE::kUISnapMax, HE::kUISnapMin, HE::kUISnapMax, 0, 0 };
					const int h = std::clamp(st.resizeHandle, 0, 7);
					maskX = kMaskX[h]; maskY = kMaskY[h];
				}
				std::vector<HE::UISnapLine> cands =
					HE::uiSnapCandidates(st.tree, *n2, layoutCanvas);
				// A sibling that is moving WITH the group is no line to catch:
				// it keeps its distance whatever the correction, so a catch on
				// it would re-apply every frame and walk the whole group away
				// from the mouse. The frame's lines carry fromId 0 and stay.
				if (!st.dragGroup.empty())
					cands.erase(std::remove_if(cands.begin(), cands.end(),
						[&](const HE::UISnapLine& L)
						{
							for (const State::GroupStart& g : st.dragGroup)
								if (g.id == L.fromId) return true;
							return false;
						}), cands.end());
				const HE::UIWidgetRect r0 = HE::uiElementRect(st.tree, *n2, layoutCanvas);
				const HE::UISnapResult sn =
					HE::uiSnapDelta(r0, cands, 6.0f / s, maskX, maskY);
				if (sn.lineX >= 0 || sn.lineY >= 0)
				{
					applyDrag(ImVec2(d.x + sn.dx, d.y + sn.dy));
					// Only claim a guide the element actually reached. A Min/Max
					// bound that bites stops the rect short of the line, and a
					// guide drawn there would promise an alignment that is not
					// on screen.
					const HE::UIWidgetRect r1 = HE::uiElementRect(st.tree, *n2, layoutCanvas);
					const float ownX[3] = { r1.x, r1.x + r1.w * 0.5f, r1.x + r1.w };
					const float ownY[3] = { r1.y, r1.y + r1.h * 0.5f, r1.y + r1.h };
					const auto reached = [](const float (&own)[3], float pos)
					{
						for (float v : own) if (std::abs(v - pos) < 0.5f) return true;
						return false;
					};
					if (sn.lineX >= 0 && reached(ownX, cands[sn.lineX].pos))
						{ st.snapGuide[0] = cands[sn.lineX]; st.hasSnapGuide[0] = true; }
					if (sn.lineY >= 0 && reached(ownY, cands[sn.lineY].pos))
						{ st.snapGuide[1] = cands[sn.lineY]; st.hasSnapGuide[1] = true; }
				}
			}
			st.dirty = true;
		}
	}

	// ── The pivot, dragged ───────────────────────────────────────────────────
	// The element stays where it is: its position is where the PIVOT sits, so
	// the position moves by what the pivot moved — turned with the element,
	// because it turns about that very point. 0, 0.5 and 1 catch (Alt: not).
	// shortcut: only the element's own Rotation is taken into account; under a
	// rotated parent the element shifts a little, fix if rotated containers
	// with re-pivoted children become common.
	if (st.dragMode == 4 && ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		UIElement* n2 = st.tree.find(st.selected);
		const float travel = std::max(std::abs(mouse.x - st.dragStartMouse.x),
		                              std::abs(mouse.y - st.dragStartMouse.y));
		if (n2 && (st.dragDidEdit || travel >= 4.0f))
		{
			st.dragDidEdit = true;
			// From the values the drag started at, like the other two gestures.
			n2->posX = st.dragStartPos[0];     n2->posY = st.dragStartPos[1];
			n2->pivotX = st.dragStartPivot[0]; n2->pivotY = st.dragStartPivot[1];
			const HE::UIWidgetRect r = HE::uiElementRect(st.tree, *n2, layoutCanvas);
			if (r.w > 0.0f && r.h > 0.0f)
			{
				const float a = n2->rotation * 3.14159265f / 180.0f, cs = std::cos(a), sn = std::sin(a);
				// The pointer, turned back into the element's upright rect.
				const ImVec2 c = toCanvas(mouse);
				const ImVec2 p0(r.x + n2->pivotX * r.w, r.y + n2->pivotY * r.h);
				const float ux = c.x - p0.x, uy = c.y - p0.y;
				float pv[2] = { (p0.x + ux * cs + uy * sn - r.x) / r.w,
				                (p0.y - ux * sn + uy * cs - r.y) / r.h };
				for (float& v : pv)
				{
					v = std::clamp(v, 0.0f, 1.0f);
					if (!ImGui::GetIO().KeyAlt)
						for (const float t : { 0.0f, 0.5f, 1.0f }) if (std::abs(v - t) < 0.04f) v = t;
				}
				const float dx = (pv[0] - n2->pivotX) * r.w, dy = (pv[1] - n2->pivotY) * r.h;
				n2->pivotX = pv[0]; n2->pivotY = pv[1];
				n2->posX += dx * cs - dy * sn;
				n2->posY += dx * sn + dy * cs;
			}
			st.dirty = true;
		}
	}

	// ── Hanging the selection into another element ───────────────────────────
	// A Ctrl (Cmd) drag of a freely placed selection, or any drag of something a
	// layout box places, lets go INTO the element under the pointer: the
	// topmost one that is not part of what is carried. With Ctrl that may be
	// any element at all (refusesChildren aside); without it — the box
	// children's plain drag — only a container (acceptsChildren), so a drag
	// across a few labels does not bury itself in one of them. Under a layout
	// box the pointer also picks the place among the children.
	if ((st.dragMode == 1 || st.dragMode == 5) && ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		const bool ctrlNow = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
		const float travel = std::max(std::abs(mouse.x - st.dragStartMouse.x),
		                              std::abs(mouse.y - st.dragStartMouse.y));
		st.hangTarget = -1;
		st.hangBefore = 0;
		if ((st.dragMode == 5 && travel >= 4.0f) || (st.dragMode == 1 && ctrlNow && st.dragDidEdit))
		{
			if (st.dragMode == 5) st.dragDidEdit = true;
			const std::vector<int> roots = HE::uiSelectionRoots(st.tree, selectionIds(st));
			const ImVec2 cpt = toCanvas(mouse);
			const auto carried = [&](int id)
			{
				for (int r : roots) if (st.tree.isDescendantOf(id, r)) return true;
				return false;
			};
			int target = 0;
			for (auto it = items.rbegin(); it != items.rend(); ++it)
			{
				if (cpt.x < it->r.mn.x || cpt.x > it->r.mx.x || cpt.y < it->r.mn.y || cpt.y > it->r.mx.y)
					continue;
				if (carried(it->n->id) || designLocked(st, it->n->id)) continue;
				if (it->n->refusesChildren()) continue;
				if (!ctrlNow && !it->n->acceptsChildren()) continue;
				target = it->n->id;
				break;
			}
			if (canMoveSelectionInto(st, target))
			{
				st.hangTarget = target;
				const UIElement* tp = target != 0 ? st.tree.find(target) : nullptr;
				ImU32 col = IM_COL32(90, 220, 140, 230);
				if (tp && tp->laysOutChildren())
				{
					// In front of the first child whose middle lies past the
					// pointer, along the box's axis; behind them all otherwise.
					const bool vert = tp->stacksVertically();
					for (int c : st.tree.childrenOf(target))
					{
						const UIElement* ce = st.tree.find(c);
						if (!ce || carried(c) || !ce->visible) continue;
						const HE::UIWidgetRect r = HE::uiElementRect(st.tree, *ce, layoutCanvas);
						const float mid = vert ? r.y + r.h * 0.5f : r.x + r.w * 0.5f;
						if ((vert ? cpt.y : cpt.x) < mid)
						{
							st.hangBefore = c;
							const ImVec2 a = toScreen(vert ? ImVec2(r.x, r.y) : ImVec2(r.x, r.y));
							const ImVec2 b = toScreen(vert ? ImVec2(r.x + r.w, r.y) : ImVec2(r.x, r.y + r.h));
							dl->AddLine(a, b, col, 3.0f);
							break;
						}
					}
				}
				Rect tr{ ImVec2(0.0f, 0.0f), ImVec2(canvasW, canvasH) };
				if (tp) tr = elementCanvasRect(st.tree, *tp, layoutCanvas);
				dl->AddRect(toScreen(tr.mn), toScreen(tr.mx), col, 0.0f, 0, 2.0f);
				const std::string label = "Into " + (tp ? (tp->name.empty() ? std::string(tp->typeName()) : tp->name)
				                                        : std::string("Canvas"));
				const ImVec2 at(mouse.x + 14.0f, mouse.y + 10.0f);
				const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
				dl->AddRectFilled(ImVec2(at.x - 4.0f, at.y - 2.0f), ImVec2(at.x + ts.x + 4.0f, at.y + ts.y + 2.0f),
				                  IM_COL32(20, 22, 28, 230), 3.0f);
				dl->AddText(at, col, label.c_str());
			}
		}
	}

	// ── How far from the frame ───────────────────────────────────────────────
	// While an element is moved or resized: its distance to the four sides of
	// what it sits in (its parent, or the canvas), in canvas units, on a line
	// from each side — the numbers one would otherwise read off the Details
	// panel after letting go.
	if ((st.dragMode == 1 || st.dragMode == 2) && st.dragDidEdit)
		if (const UIElement* n2 = st.tree.find(st.selected))
		{
			const HE::UIWidgetRect r = HE::uiElementRect(st.tree, *n2, layoutCanvas);
			HE::UIWidgetRect frame{ 0.0f, 0.0f, canvasW, canvasH };
			if (const UIElement* par = n2->parentId != 0 ? st.tree.find(n2->parentId) : nullptr)
				frame = HE::uiElementRect(st.tree, *par, layoutCanvas);
			float d[4];
			edgeDistances(r, frame, d);
			const ImVec2 mid(r.x + r.w * 0.5f, r.y + r.h * 0.5f);
			const ImVec2 from[4] = { { r.x, mid.y }, { mid.x, r.y }, { r.x + r.w, mid.y }, { mid.x, r.y + r.h } };
			const ImVec2 to[4]   = { { frame.x, mid.y }, { mid.x, frame.y },
			                         { frame.x + frame.w, mid.y }, { mid.x, frame.y + frame.h } };
			const ImU32 col = IM_COL32(150, 200, 255, 220);
			for (int i = 0; i < 4; ++i)
			{
				if (d[i] < 0.5f) continue;   // on the side, or past it: nothing to measure
				const ImVec2 a = toScreen(from[i]), b = toScreen(to[i]);
				dl->AddLine(a, b, col, 1.0f);
				char txt[16]; std::snprintf(txt, sizeof txt, "%.0f", d[i]);
				const ImVec2 ts = ImGui::CalcTextSize(txt);
				const ImVec2 at((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f);
				dl->AddRectFilled(ImVec2(at.x - 3.0f, at.y - 1.0f), ImVec2(at.x + ts.x + 3.0f, at.y + ts.y + 1.0f),
				                  IM_COL32(20, 22, 28, 220), 3.0f);
				dl->AddText(at, col, txt);
			}
			if (st.dragMode == 2)
			{
				// A resize also says what it has made.
				char txt[32]; std::snprintf(txt, sizeof txt, "%.0f x %.0f", r.w, r.h);
				const ImVec2 ts = ImGui::CalcTextSize(txt);
				const ImVec2 at = toScreen(ImVec2(mid.x, r.y + r.h));
				dl->AddRectFilled(ImVec2(at.x - ts.x * 0.5f - 3.0f, at.y + 5.0f),
				                  ImVec2(at.x + ts.x * 0.5f + 3.0f, at.y + ts.y + 7.0f), IM_COL32(20, 22, 28, 220), 3.0f);
				dl->AddText(ImVec2(at.x - ts.x * 0.5f, at.y + 6.0f), col, txt);
			}
		}

	// The guides, drawn after the canvas so they lie over what they align to and
	// clipped to it so they stop at its edge. A middle reads dashed, an edge
	// solid: the two are different promises and the picture should say which.
	if (st.dragMode != 0 && (st.hasSnapGuide[0] || st.hasSnapGuide[1]))
	{
		dl->PushClipRect(cTL, ImVec2(cTL.x + canvasPx.x, cTL.y + canvasPx.y), true);
		for (int a = 0; a < 2; ++a)
		{
			if (!st.hasSnapGuide[a]) continue;
			const HE::UISnapLine& L = st.snapGuide[a];
			const ImU32 col = L.center ? IM_COL32(120, 220, 255, 200)
			                           : IM_COL32(255, 90, 160, 220);
			const ImVec2 p0 = L.vertical ? toScreen(ImVec2(L.pos, 0.0f))
			                             : toScreen(ImVec2(0.0f, L.pos));
			const ImVec2 p1 = L.vertical ? toScreen(ImVec2(L.pos, canvasH))
			                             : toScreen(ImVec2(canvasW, L.pos));
			if (!L.center) { dl->AddLine(p0, p1, col, 1.0f); continue; }
			const float len = L.vertical ? (p1.y - p0.y) : (p1.x - p0.x);
			for (float t = 0.0f; t < len; t += 10.0f)
			{
				const float t2 = std::min(len, t + 5.0f);
				dl->AddLine(L.vertical ? ImVec2(p0.x, p0.y + t) : ImVec2(p0.x + t, p0.y),
				            L.vertical ? ImVec2(p0.x, p0.y + t2) : ImVec2(p0.x + t2, p0.y),
				            col, 1.0f);
			}
		}
		dl->PopClipRect();
	}
	if (st.dragMode != 0 && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
	{
		if (st.dragMode == 3)
		{
			// The band closes: what lies wholly inside it is the selection, or
			// joins it when Shift started the band. Nothing to commit — a
			// selection is not an edit.
			if (st.dragDidEdit)
			{
				const ImVec2 a(std::min(mouse.x, st.dragStartMouse.x), std::min(mouse.y, st.dragStartMouse.y));
				const ImVec2 b(std::max(mouse.x, st.dragStartMouse.x), std::max(mouse.y, st.dragStartMouse.y));
				const ImVec2 ca = toCanvas(a), cb = toCanvas(b);
				const HE::UIWidgetRect box{ ca.x, ca.y, cb.x - ca.x, cb.y - ca.y };
				std::vector<int> ids = st.marqueeAdd ? selectionIds(st) : std::vector<int>{};
				for (int id : HE::uiElementsInside(st.tree, box, layoutCanvas))
					if (bandable(id) && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
				selectSet(st, ids);
			}
		}
		else if (st.dragDidEdit && (st.dragMode == 1 || st.dragMode == 5) && st.hangTarget >= 0)
		{
			// Let go over a new home: every root goes, whole subtree, and lands
			// where the pointer took it — a moved element where it now is, one
			// a box placed where the pointer carried it.
			const ImVec2 c0 = toCanvas(st.dragStartMouse), c1 = toCanvas(mouse);
			const float dx = st.dragMode == 5 ? c1.x - c0.x : 0.0f;
			const float dy = st.dragMode == 5 ? c1.y - c0.y : 0.0f;
			for (int id : HE::uiSelectionRoots(st.tree, selectionIds(st)))
				if (const UIElement* e = st.tree.find(id))
				{
					HE::UIWidgetRect land = HE::uiElementRect(st.tree, *e, layoutCanvas);
					land.x += dx; land.y += dy;
					HE::uiMoveElementKeepingRect(st.tree, id, st.hangTarget, st.hangBefore,
					                             layoutCanvas, &land);
				}
			commitEdit(st, ctx);
		}
		else if (st.dragDidEdit && st.dragMode != 5) commitEdit(st, ctx);
		// It never became a drag, so it was a click after all: the pick the
		// press held back happens now — and a click is a selection of ONE.
		else if (st.hasPendingPick) selectOnly(st, st.pendingPick);
		st.hasPendingPick = false;
		st.dragMode = 0;
		st.hangTarget = -1;
		st.resizeHandle = -1;
		st.dragGroup.clear();
		st.hasSnapGuide[0] = st.hasSnapGuide[1] = false;
	}

	// ── Palette drop onto the canvas (new element; nested when over a container) ──
	// Where a drop LANDS: the topmost container under the cursor, 0 = the canvas
	// itself. Same painter order as the pick, so what you see on top is what
	// takes the drop.
	auto containerAt = [&](const ImVec2& canvasPt) -> int
	{
		for (auto it = items.rbegin(); it != items.rend(); ++it)
			if (it->n->acceptsChildren() &&
			    canvasPt.x >= it->r.mn.x && canvasPt.x <= it->r.mx.x &&
			    canvasPt.y >= it->r.mn.y && canvasPt.y <= it->r.mx.y)
				return it->n->id;
		return 0;
	};
	if (ImGui::BeginDragDropTarget())
	{
		if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_NEW"))
		{
			const int t = *static_cast<const int*>(p->Data);
			const ImVec2 cpt = toCanvas(mouse);
			st.selected = addElementAt(st, static_cast<UIWidgetType>(t), containerAt(cpt), &cpt);
			commitEdit(st, ctx);
		}
		// One of the project's own widgets, dropped where the cursor is.
		if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_REF"))
		{
			const ImVec2 cpt = toCanvas(mouse);
			st.selected = addWidgetRefAt(st, ctx,static_cast<const char*>(p->Data),
			                             containerAt(cpt), &cpt);
			commitEdit(st, ctx);
		}
		ImGui::EndDragDropTarget();
	}
	fitCornerDraw(fitBtn);
}

// ═══════════════════════════════════════════════════════════════════════════════
//  Graph mode — HorizonCode visual-scripting editor
// ═══════════════════════════════════════════════════════════════════════════════

// Shared with the Level Script / Game Instance / HorizonCode Class editors (see
// HcGraphHost): pin layout, node plumbing, the node menus, the clipboard
// shortcuts, and the node-detail rows every frontend spells identically
// (HcGraphHost::drawCommonNodeDetails).
//
// What is still written out in this file, and why:
//   • the canvas hooks — element-bound node titles, the element/variable drops,
//     the widget's own undo commit;
//   • drawGraphNodeDetails — the VARIABLE editor (there is no HcGraphHost
//     counterpart) plus the node rows that read differently here than in a level
//     script: Event (bound to a UI element), Get/Set Property (widget-only),
//     FunctionEntry, FunctionCall and Bind/Emit Event;
//   • drawGraphVariables — a UI-element browser the other frontends have no use
//     for, plus a variables/functions list laid out differently from theirs.
// Every OTHER node type in drawGraphNodeDetails is shared already; do not add a
// case back here without a reason of the same kind.

std::string elemLabel(const State& st, int elemId)
{
	if (elemId == 0) return "(Any)";
	const UIElement* e = st.tree.find(elemId);
	if (!e) return "(missing)";
	return elementName(*e);
}

// The widget editor is the one frontend with something to add: a node bound to
// a UI element says WHICH element. Everything else is the shared table, so only
// the three element-bearing cases live here.
std::string graphNodeTitle(const State& st, const HC::Node& n)
{
	const char* base = HC::nodeDisplayName(n.type);
	switch (n.type)
	{
		case NT::Event:
			return (n.s.empty() ? std::string(base) : n.s) + " [" + elemLabel(st, n.elem) + "]";
		case NT::GetProperty:
			return "Get " + elemLabel(st, n.elem) + "." + (n.s.empty() ? std::string("prop") : n.s);
		case NT::SetProperty:
			return "Set " + elemLabel(st, n.elem) + "." + (n.s.empty() ? std::string("prop") : n.s);
		// The by-reference pair names the property but NOT the element: which
		// one it lands on is a pin, and a title that answered a question the
		// node leaves open would be a title that lies half the time.
		// "Get Label1": the canvas draws it as a one-row pill, because the title
		// ends with the output's label (the element's name).
		case NT::GetElement:
			return "Get " + elemLabel(st, n.elem);
		case NT::GetPropertyOn:
			return "Get (Ref) ." + (n.s.empty() ? std::string("prop") : n.s);
		case NT::SetPropertyOn:
			return "Set (Ref) ." + (n.s.empty() ? std::string("prop") : n.s);
		default:
			return HGH::defaultNodeTitle(n);
	}
}

// Add a node into the visible sub-graph (the shared helper, bound to this
// widget's current sub-graph).
int addGraphNode(State& st, NT type, const ImVec2& graphPos)
{
	return HGH::addNode(st.graph, type, graphPos, st.currentGraph);
}

// A Get Element bound to `e`: the node as every path here makes it (add menu,
// element drop, drag-off). Unattached — callers add it with HGH::addNode or
// copy it as a drag offer.
HC::Node elementRefNode(const UIElement& e)
{
	HC::Node n;
	n.type      = NT::GetElement;
	n.elem      = e.id;
	n.s         = elementName(e);               // the output pin's label
	n.className = HE::uiClassKey(e.type());     // what dragging off it lists
	return n;
}

int addElementRef(State& st, const UIElement& e, const ImVec2& graphPos)
{
	HC::Node n = elementRefNode(e);
	n.x = graphPos.x; n.y = graphPos.y;
	n.subgraph = st.currentGraph;
	return st.graph.addNode(std::move(n));
}

// Which node types this frontend offers: a widget graph has a self-widget
// (Show/Hide Self) and element properties, so it lists the Property and Widget
// categories the level-script editor leaves out.
const HGH::MenuOpts kMenus = {
	/*addCategories*/ { "Property", "Flow", "Events", "Reference",
	                    "Literals", "Math", "Logic", "String",
	                    "Widget", "UI", "Array", "Set", "Map", "Debug" },
	/*addExcluded*/   { NT::Event, NT::FunctionEntry,
	                    NT::GetVariable, NT::SetVariable, NT::GetElement },
	/*dragExcluded*/  { NT::Event, NT::FunctionEntry, NT::FunctionCall,
	                    NT::FunctionReturn, NT::GetVariable, NT::SetVariable,
	                    NT::GetProperty, NT::SetProperty, NT::EngineCall,
	                    NT::CallExternal, NT::GetExternal, NT::SetExternal,
	                    NT::BindEvent, NT::GetElement },
};

// Add or focus an Event node for `elem`/`eventName`; switch to Graph mode.
void addOrFocusEvent(State& st, AppContext& ctx, const std::string& eventName,
                     const UIEventDesc& desc, int elem)
{
	for (auto& gn : st.graph.nodes)
		if (gn.type == NT::Event && gn.s == eventName && gn.elem == elem)
		{
			st.selectedGraphNode = gn.id;
			st.currentGraph = 0;   // events live in the event graph
			st.viewMode = 1;
			st.gFocusSelected = true;
			return;
		}
	// Stagger new event nodes so they don't stack exactly.
	int existing = 0;
	for (const auto& gn : st.graph.nodes)
		if (gn.type == NT::Event) ++existing;
	HC::Node n;
	n.type = NT::Event;
	n.s = eventName;
	n.elem = elem;
	n.hasArg = desc.hasArg;
	n.propType = HE::uiPropTypeToPin(desc.argType);
	n.x = 40.0f;
	n.y = 40.0f + existing * 120.0f;
	n.subgraph = 0;   // events live in the event graph
	st.selectedGraphNode = st.graph.addNode(std::move(n));
	st.currentGraph = 0;
	st.viewMode = 1;
	st.gFocusSelected = true;
	commitEdit(st, ctx);
}

// ── Graph left panel: element variables + functions ──────────────────────────
// Deliberately NOT shared with LevelScriptPanel's drawVariables, though the ROW
// itself now is (HcGraphHost::variableRow — a variable has to look the same
// wherever it is listed, and the user picks that look once, on Preferences ▸
// Editor ▸ HorizonCode). What differs is everything around the row: this one
// opens with a UI-element browser the other frontends have nothing to put in
// and drags a "HE_UIWGRAPH_ELEM"/"HE_UIWGRAPH_VAR" payload.
void drawGraphVariables(State& st, AppContext& ctx)
{
	// ── Widget elements (drag → Get/Set a UI element property) ────────────────
	// SeparatorText like every other category in this panel, even though this one
	// has nothing to add to it: the sections that DO carry a "+" now draw a rule,
	// and a lone heading in the old style reads as a different kind of thing.
	ImGui::SeparatorText("Widget Elements");
	ImGui::TextWrapped("Drag an element onto the graph to read or write its properties.");
	ImGui::Spacing();

	// Grouped by widget type. Full-width Selectables (no Bullet + ImVec2(-1)
	// combo, which clipped the label to one character).
	static const UIWidgetType kTypeOrder[] = {
		UIWidgetType::Panel, UIWidgetType::Image, UIWidgetType::Text,
		UIWidgetType::Button, UIWidgetType::CheckBox, UIWidgetType::Slider,
		UIWidgetType::ProgressBar, UIWidgetType::TextInput, UIWidgetType::ComboBox,
		UIWidgetType::RadioButton, UIWidgetType::TreeView,
	};
	for (UIWidgetType t : kTypeOrder)
	{
		bool header = false;
		for (const auto& ep : st.tree.elements)
		{
			const UIElement& n = *ep;
			if (n.type() != t) continue;
			if (!header) { ImGui::TextDisabled("%s", typeName(t)); header = true; }
			ImGui::PushID(n.id);
			if (ImGui::Selectable(elementName(n).c_str(), st.selected == n.id))
				st.selected = n.id;
			if (ImGui::BeginDragDropSource())
			{
				const int eid = n.id;
				ImGui::SetDragDropPayload("HE_UIWGRAPH_ELEM", &eid, sizeof(int));
				ImGui::Text("%s", elementName(n).c_str());
				ImGui::EndDragDropSource();
			}
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("%s — drag to graph for Get/Set", n.typeName());
			ImGui::PopID();
		}
		if (header) ImGui::Spacing();
	}

	// ── Graph variables (user-defined, persistent per running widget) ─────────
	if (EditorWidgets::sectionHeaderAdd("Variables", "##addvar", "Add a variable"))
	{
		HC::Variable v;
		v.name = HGH::uniqueVarName(st.graph);
		v.type = PT::Float;
		st.graph.variables.push_back(v);
		st.selectedVar = v.name;
		st.selectedGraphNode = 0;
		commitEdit(st, ctx);
	}

	// Read once for the whole list, not once per row: it goes through the config
	// store, and every row in a frame has to agree anyway.
	const HcEditorUtil::VariableRowStyle rowStyle = HGH::variableRowStyle();

	auto varRow = [&](const HC::Variable& v)
	{
		const std::string pullNote = HcExtractUi::listNote(st.graph, v, HcPullUi::listNote(v));
		if (HGH::variableRow(v, st.selectedVar == v.name, rowStyle,
		                     pullNote.empty() ? nullptr : pullNote.c_str()))
		{
			st.selectedVar = v.name;
			st.selectedGraphNode = 0; // editing the variable, not a node
		}
		HcPullUi::listTooltip(v);
		if (ImGui::BeginDragDropSource())
		{
			// Payload = the variable name (fixed-size buffer for stable copy).
			char buf[64] = {};
			std::strncpy(buf, v.name.c_str(), sizeof(buf) - 1);
			ImGui::SetDragDropPayload("HE_UIWGRAPH_VAR", buf, sizeof(buf));
			ImGui::Text("%s", v.name.c_str());
			ImGui::EndDragDropSource();
		}
		// The type is on the row itself now, so the hover only has to say what
		// dragging does.
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("%s — drag to graph for Get/Set",
			                  HGH::variableTypeLabel(v).c_str());
	};
	for (const auto& v : st.graph.variables)
		if (v.scope == 0) varRow(v);

	// Function-locals of the OPEN function sub-graph: fresh per invocation,
	// usable only inside that function.
	if (st.currentGraph != 0)
	{
		if (EditorWidgets::sectionHeaderAdd("Local Variables", "##addlvar", "Add a local variable — reset to its default on every call"))
		{
			HC::Variable v;
			v.name = HGH::uniqueVarName(st.graph);
			v.type = PT::Float;
			v.scope = st.currentGraph;   // owned by the open function
			st.graph.variables.push_back(v);
			st.selectedVar = v.name;
			st.selectedGraphNode = 0;
			commitEdit(st, ctx);
		}
		for (const auto& v : st.graph.variables)
			if (v.scope == st.currentGraph) varRow(v);
	}

	// ── Graphs: the event graph + one sub-graph per function ──────────────────
	// Named, like the level script panel names it: the Event Graph entry used to
	// sit under nothing at all, which left it looking like a stray row belonging
	// to the variable list above it.
	ImGui::SeparatorText("Graphs");
	{
		HE::Ed::Help::Scope helpScope("UI Graph");
		if (EditorWidgets::selectable("Event Graph", st.currentGraph == 0))
		{ st.currentGraph = 0; st.selectedGraphNode = 0; st.selectedVar.clear(); }
	}

	if (EditorWidgets::sectionHeaderAdd("Functions", "##addfn", "Add a function"))
	{
		// A function is its own sub-graph: a start (entry) + a Return node.
		HC::Node fn; fn.type = NT::FunctionEntry; fn.s = HGH::uniqueFunctionName(st.graph);
		fn.x = 40.0f; fn.y = 40.0f;
		const int fnId = st.graph.addNode(std::move(fn));
		HC::Node* entry = st.graph.findNode(fnId);
		entry->subgraph = fnId;
		const std::string fnName = entry->s;
		st.currentGraph = fnId;
		const int retId = addGraphNode(st, NT::FunctionReturn, ImVec2(420.0f, 40.0f));
		st.graph.findNode(retId)->s = fnName;
		st.selectedGraphNode = fnId;
		st.selectedVar.clear();
		st.gFocusSelected = true;
		commitEdit(st, ctx);
	}

	for (const auto& gn : st.graph.nodes)
	{
		if (gn.type != NT::FunctionEntry) continue;
		const std::string label = (gn.s.empty() ? "(unnamed)" : gn.s)
			+ "##fn" + std::to_string(gn.id);
		if (ImGui::Selectable(label.c_str(), st.currentGraph == gn.id))
		{
			st.currentGraph = gn.id;             // open the function's sub-graph
			st.selectedGraphNode = gn.id;
			st.selectedVar.clear();
			st.gFocusSelected = true;
		}
		ImGui::SameLine();
		ImGui::TextDisabled(gn.access == 0 ? "public" : "private");
	}

	// Extract on Destruct (design §3.8) — the same section as the class tabs'.
	// Any other selection wins, so the places that pick a node or a variable
	// need not know about it.
	if (st.selectedGraphNode != 0 || !st.selectedVar.empty()) st.selectedExtract = false;
	ImGui::Spacing();
	if (HcExtractUi::drawSidebarEntry(st.graph, st.selectedExtract, nullptr))
	{ st.selectedExtract = true; st.selectedGraphNode = 0; st.selectedVar.clear(); }
}

// ── Graph node details (right panel) ─────────────────────────────────────────
void drawGraphNodeDetails(State& st, AppContext& ctx)
{
	HC::Node* n = st.graph.findNode(st.selectedGraphNode);
	if (!n)
	{
		// A graph variable selected in the left panel → edit it here.
		//
		// STILL DUPLICATED, knowingly: LevelScriptPanel::drawVariableDetails is a
		// near-identical copy. Unlike the node-detail rows below it, this one cannot
		// go through HcGraphHost::Host as it stands — it needs three pieces of
		// per-host scratch state the Host does not model (the name-edit buffer, which
		// variable that buffer belongs to, and the host's selected-variable name).
		// Fixing it properly means giving Host a small "selection" block first.
		if (HC::Variable* v = !st.selectedVar.empty() ? st.graph.findVariable(st.selectedVar) : nullptr)
		{
			// A variable's Name and a node's Name are not the same question, so
			// they are not the same scope either.
			HE::Ed::Help::Scope helpScope("UI Variable");
			ImGui::TextDisabled("Variable");
			ImGui::Separator();

			// Edit the name through a scratch buffer, NOT v->name directly: the
			// variable is looked up by name (st.selectedVar), and Get/Set nodes
			// reference it by name too. Mutating v->name per keystroke would make
			// findVariable(selectedVar) miss on the next frame — the editor would
			// vanish and only one character would land. Commit the rename atomically
			// on deactivate instead. Re-seed the buffer whenever a different
			// variable is shown.
			if (st.varNameEditFor != v->name)
			{
				st.varNameEdit = v->name;
				st.varNameEditFor = v->name;
			}
			ImGui::InputText("Name", &st.varNameEdit);
			EditorWidgets::helpForLabel("Name");
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				const std::string oldName = v->name;
				const std::string nn = st.varNameEdit;
				// Keep it unique + non-empty, and rename the Get/Set nodes using it.
				if (nn.empty() || (nn != oldName && st.graph.findVariable(nn)))
				{
					st.varNameEdit = oldName; // reject clashes / blanks → revert buffer
				}
				else if (nn != oldName)
				{
					v->name = nn;
					for (auto& gn : st.graph.nodes)
						if ((gn.type == NT::GetVariable || gn.type == NT::SetVariable) && gn.s == oldName)
							gn.s = nn;
					HcExtract::renameVariable(st.graph, oldName, nn);   // the Extract on Destruct table
					st.selectedVar = nn;
					st.varNameEditFor = nn;
					commitEdit(st, ctx);
				}
			}

			// Searchable type dropdown: default value types + object (class) types.
			const PT oldType = v->type;
			const std::string oldTypeName = v->typeName;
			if (HcEditorUtil::drawTypePicker("Type", ctx.contentManager, v->type, &v->className, &v->typeName))
			{
				// A different Enum/Struct DEFINITION counts as a type change too.
				if (v->type != oldType || v->typeName != oldTypeName)
				{
					v->defaultItems.clear(); // array slots hold the OLD element type
					v->s.clear();            // enum default entry name belongs to the old enum
					// Retype the Get/Set nodes and drop links that no longer typecheck.
					for (auto& gn : st.graph.nodes)
						if ((gn.type == NT::GetVariable || gn.type == NT::SetVariable) && gn.s == v->name)
						{
							gn.propType = v->type;
							gn.typeName = v->typeName;
							const HGH::PinRanges r = HGH::pinRanges(gn);
							const int valuePin = gn.type == NT::GetVariable ? r.dataOut0 : r.dataIn0;
							HGH::removePinLinks(st.graph, gn.id, valuePin);
						}
				}
				commitEdit(st, ctx);
			}

			// Locals have no access modifier — they are never visible outside
			// their function, let alone through a reference.
			if (v->scope != 0)
			{
				const HC::Node* fn = st.graph.findNode(v->scope);
				ImGui::TextDisabled("Local to: %s", fn && !fn->s.empty() ? fn->s.c_str() : "(function)");
			}
			else
			{
				int vaccess = v->access;
				if (ImGui::Combo("Access", &vaccess, "Public\0Private\0"))
				{
					v->access = vaccess;
					if (vaccess != 0) v->exposeOnSpawn = false;   // a creator only reaches public ones
					commitEdit(st, ctx);
				}
				EditorWidgets::helpForLabel("Access");

				// Expose on Spawn (docs/widget-pre-construct-design.md §6): every
				// Create Widget of this widget grows an input for it, set before
				// PreConstruct. Public only — the runtime sets it the way Set
				// (Ref) does, and that cannot reach a private one.
				ImGui::BeginDisabled(v->access != 0);
				bool spawn = v->exposeOnSpawn && v->access == 0;
				if (EditorWidgets::checkbox("Expose on Spawn", &spawn))
					{ v->exposeOnSpawn = spawn; commitEdit(st, ctx); }
				ImGui::EndDisabled();
				if (v->access != 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					ImGui::SetTooltip("%s", "Only a public variable can be handed in by Create Widget.");
				EditorWidgets::helpForLabel("Expose on Spawn");

				// Pull on Construct — the SAME drawing as the level-script
				// details (HcPullUi), not a third copy.
				if (HcPullUi::drawSection(*v, st.graph)) commitEdit(st, ctx);

				// Extract on Destruct: where this variable goes (shown only).
				if (HcExtractUi::drawVariableLine(st.graph, *v))
				{ st.selectedVar.clear(); st.selectedGraphNode = 0; st.selectedExtract = true; return; }
			}

			// Single value, or a container of the type. Changing it re-types the
			// matching Get/Set nodes' value pins and drops now-mismatched links.
			if (HcEditorUtil::drawContainerPicker("Container", v->isArray, v->container) ||
			    (v->kind() == HorizonCode::ContainerKind::Map &&
			     HcEditorUtil::drawKeyTypePicker("Key", v->keyType, v->keyTypeName)))
			{
				// The authored slots belong to the OLD shape.
				v->defaultItems.clear();
				v->defaultKeys.clear();
				for (auto& gn : st.graph.nodes)
					if ((gn.type == NT::GetVariable || gn.type == NT::SetVariable) && gn.s == v->name)
					{
						gn.isArray = v->isArray; gn.container = v->container;
						gn.keyType = v->keyType; gn.keyTypeName = v->keyTypeName;
						const HGH::PinRanges r = HGH::pinRanges(gn);
						HGH::removePinLinks(st.graph, gn.id, gn.type == NT::GetVariable ? r.dataOut0 : r.dataIn0);
					}
				commitEdit(st, ctx);
			}

			if (!v->isArray)
			{
				// Default value editor (seeds the runtime store at widget creation).
				ImGui::SeparatorText(HcPullUi::defaultSectionLabel(*v));
				bool ed = false;
				switch (v->type)
				{
					case PT::Float:
					case PT::Double: ed = ImGui::DragFloat("##vdef", &v->f[0], 0.1f); break;
					case PT::Int:  { int iv = (int)v->f[0]; if (ImGui::DragInt("##vdef", &iv)) { v->f[0] = (float)iv; ed = true; } break; }
					case PT::Bool: { bool b = v->f[0] != 0.0f; if (ImGui::Checkbox("##vdef", &b)) { v->f[0] = b ? 1.0f : 0.0f; ed = true; } break; }
					case PT::String: ImGui::InputText("##vdef", &v->s); break;
					case PT::Vec2:   ed = ImGui::DragFloat2("##vdef", v->f, 0.1f); break;
					case PT::Color:  ed = ImGui::ColorEdit4("##vdef", v->f); break;
					case PT::Transform:
						ed |= ImGui::DragFloat3("Position##vdef", &v->tpos.x, 0.1f);
						EditorWidgets::helpForLabel("Position##vdef");
						ed |= ImGui::DragFloat3("Rotation##vdef", &v->trot.x, 0.5f);
						EditorWidgets::helpForLabel("Rotation##vdef");
						ed |= ImGui::DragFloat3("Scale##vdef",    &v->tscl.x, 0.05f);
						EditorWidgets::helpForLabel("Scale##vdef");
						break;
					case PT::Enum:
					{
						// The default is the entry NAME (renumber-safe; resolved at seed).
						HE::EnumDef def;
						if (!HE::TypeRegistry::instance().getEnum(v->typeName, def) || def.entries.empty())
						{ ImGui::TextDisabled("(no definition)"); break; }
						const char* shown = v->s.empty() ? def.entries.front().name.c_str() : v->s.c_str();
						if (ImGui::BeginCombo("##vdef", shown))
						{
							for (const auto& e : def.entries)
								if (ImGui::Selectable(e.name.c_str(), e.name == v->s))
								{ v->s = e.name; ed = true; }
							ImGui::EndCombo();
						}
						break;
					}
					case PT::Struct: break;   // drawn below (own section)
					default: break;
				}
				if (v->type == PT::Struct && HcEditorUtil::drawStructDefaultEditor(*v))
					{ ed = true; commitEdit(st, ctx); }
				if (ed) st.dirty = true;
				if (ImGui::IsItemDeactivatedAfterEdit()) commitEdit(st, ctx);
			}
			else if (HcEditorUtil::drawArrayDefaultEditor(*v)) // slot list seeds the array
			{
				st.dirty = true;
				commitEdit(st, ctx);
			}

			ImGui::Spacing();
			ImGui::Separator();
			if (EditorWidgets::removeButton("Delete Variable"))
			{
				const std::string gone = v->name;
				st.graph.variables.erase(std::remove_if(st.graph.variables.begin(), st.graph.variables.end(),
					[&](const HC::Variable& vv){ return vv.name == gone; }), st.graph.variables.end());
				// Leave orphaned Get/Set nodes in place (harmless; read a default).
				st.selectedVar.clear();
				commitEdit(st, ctx);
			}
			return;
		}

		if (st.selectedExtract)
		{
			if (HcExtractUi::drawDetails(st.graph, "HE_UIWGRAPH_VAR")) commitEdit(st, ctx);
			return;
		}

		ImGui::TextDisabled("Graph");
		ImGui::Separator();
		ImGui::TextWrapped("Right-click the canvas to add a node. Drag between pins to "
		                   "connect. Alt+click a pin clears its links. Select a node to "
		                   "edit it here.");
		return;
	}

	HE::Ed::Help::Scope helpScope("UI Graph Node");

	bool committed = false;
	ImGui::TextDisabled("%s", HC::nodeDisplayName(n->type));
	ImGui::Separator();

	auto elementCombo = [&](const char* label, bool includeAny)
	{
		const std::string cur = includeAny && n->elem == 0 ? std::string("(Any)")
			: elemLabel(st, n->elem);
		if (ImGui::BeginCombo(label, cur.c_str()))
		{
			if (includeAny && EditorWidgets::selectable("(Any)", n->elem == 0))
				{ n->elem = 0; committed = true; }
			for (const auto& ep : st.tree.elements)
			{
				const UIElement& e = *ep;
				const std::string nm = elementName(e);
				if (ImGui::Selectable((nm + "##e" + std::to_string(e.id)).c_str(), n->elem == e.id))
					{ n->elem = e.id; committed = true; }
			}
			ImGui::EndCombo();
		}
	};

	// Rows that read the same in every HorizonCode frontend come from HcGraphHost;
	// the switch below only covers what this editor words differently (see the file
	// header above this section for the full list). onEdit maps the shared rows onto
	// this panel's two-stage edit model: a dragged value only marks the asset dirty,
	// a finished one snapshots for undo.
	HGH::Host common;
	common.graph   = &st.graph;
	common.content = ctx.contentManager;
	common.onEdit  = [&](bool c){ if (c) committed = true; else st.dirty = true; };
	if (HGH::drawCommonNodeDetails(common, *n))
	{
		// The single widget-specific addition to a shared row: this editor's variable
		// list is the left-hand panel, so an unset Get/Set Variable points at it.
		if ((n->type == NT::GetVariable || n->type == NT::SetVariable) && n->s.empty())
			ImGui::TextDisabled("Pick a variable from the list on the left.");
	}
	else switch (n->type)
	{
	case NT::Event:
	{
		elementCombo("Element", /*includeAny=*/true);
		// Event name from the bound element's events() (or free text when Any).
		const UIElement* tgt = st.tree.find(n->elem);
		const std::vector<UIEventDesc> evs = tgt ? tgt->allEvents() : std::vector<UIEventDesc>{};
		if (!evs.empty())
		{
			if (ImGui::BeginCombo("Event", n->s.empty() ? "(none)" : n->s.c_str()))
			{
				for (const UIEventDesc& d : evs)
					if (ImGui::Selectable(d.name.c_str(), n->s == d.name))
					{
						n->s = d.name;
						n->hasArg = d.hasArg;
						n->propType = HE::uiPropTypeToPin(d.argType);
						committed = true;
					}
				ImGui::EndCombo();
			}
		}
		else
		{
			// Widget-scope (Any element): free text plus the lifecycle events every
			// widget fires — Construct (on create), Tick (per frame, dt arg) and
			// Destruct (on destroy). Unique per element: no two handlers of the same
			// (event, element), and a lifecycle event can't be added twice.
			auto used = [&](const std::string& nm) {
				for (const auto& g : st.graph.nodes)
					if (g.type == NT::Event && g.id != n->id && g.elem == n->elem && g.s == nm)
						return true;
				return false;
			};
			if (st.gEvtNameEditFor != n->id) { st.gEvtNameEdit = n->s; st.gEvtNameEditFor = n->id; }
			ImGui::InputText("Event", &st.gEvtNameEdit);
			EditorWidgets::helpForLabel("Event");
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				if (!st.gEvtNameEdit.empty() && used(st.gEvtNameEdit)) st.gEvtNameEdit = n->s; // reject dup
				else { n->s = st.gEvtNameEdit; committed = true; }
			}
			static const char* kLifecycle[] = { "PreConstruct", "Construct", "Tick", "FixedTick", "Destruct" };
			for (int k = 0; k < IM_ARRAYSIZE(kLifecycle); ++k)
			{
				if (k) ImGui::SameLine();
				const bool u = used(kLifecycle[k]);
				if (u) ImGui::BeginDisabled();
				if (ImGui::SmallButton(kLifecycle[k]))
				{
					n->s = kLifecycle[k]; st.gEvtNameEdit = n->s;
					n->hasArg = (n->s == "Tick" || n->s == "FixedTick");
					n->propType = PT::Float;
					n->elem = 0;
					committed = true;
				}
				if (u) ImGui::EndDisabled();
			}
		}
		ImGui::TextDisabled("Fires when the bound element raises this event.");
		break;
	}

	case NT::GetProperty:
	case NT::SetProperty:
	{
		elementCombo("Element", /*includeAny=*/false);
		const UIElement* tgt = st.tree.find(n->elem);
		// allProperties: type-specific props + the shared base ones (Visible,
		// Hit Testable, Position, Size, Layer, Hover Cursor, Material, Font).
		const std::vector<UIPropDesc> props = tgt ? tgt->allProperties() : std::vector<UIPropDesc>{};
		const bool propOpen = ImGui::BeginCombo("Property", n->s.empty() ? "(none)" : n->s.c_str());
		if (!propOpen) EditorWidgets::helpForLabel("Property");
		if (propOpen)
		{
			for (const UIPropDesc& pd : props)
				if (ImGui::Selectable(pd.name.c_str(), n->s == pd.name))
				{
					const PT before = n->propType;
					n->s = pd.name;
					n->propType = HE::uiPropTypeToPin(pd.type);
					// Value-pin type changed → drop links that no longer typecheck.
					if (n->propType != before)
					{
						const HGH::PinRanges r = HGH::pinRanges(*n);
						const int valuePin = n->type == NT::GetProperty ? r.dataOut0 : r.dataIn0;
						HGH::removePinLinks(st.graph, n->id, valuePin);
					}
					committed = true;
				}
			ImGui::EndCombo();
		}
		break;
	}

	// Kept here: this editor's access labels and the "who can call this" hint are
	// widget-specific (UI.Widget.callFunction, not a script's own function).
	case NT::FunctionEntry:
	{
		// Through a scratch buffer, so the Call + Return nodes can be renamed with
		// it: InputText writes into the node per keystroke, so a name read here at
		// the top of the frame is already the NEW one by the time the edit ends.
		// See HcEditorUtil::seedFunctionName.
		HcEditorUtil::seedFunctionName(*n, st.fnNameEdit);
		ImGui::InputText("Name", &st.fnNameEdit.buf);
		EditorWidgets::helpForLabel("Name");
		if (ImGui::IsItemDeactivatedAfterEdit())
		{
			const std::string before = n->s;
			if (HcEditorUtil::commitFunctionName(st.graph, *n, st.fnNameEdit, st.relPath))
			{
				committed = true;
				// This graph is done; the rest of the project is asked about, never
				// rewritten behind the user's back.
				HcRenameDialog::requestAfterRename(
					ctx, { st.relPath, HcRename::Member::Function, before, n->s }, { st.relPath });
			}
		}
		int access = n->access;
		if (ImGui::Combo("Access", &access, "Public\0Private\0"))
			{ n->access = access; committed = true; }
		EditorWidgets::helpForLabel("Access");
		ImGui::TextDisabled(n->access == 0
			? "Callable from scripts via\nwidget:callFunction()."
			: "Internal — not script-callable.");
		HcEditorUtil::drawFunctionInterface(st.graph, *n, committed);
		break;
	}

	// Kept here: this copy lists unnamed functions too, the level-script copy skips
	// them. Same widget otherwise.
	case NT::FunctionCall:
	{
		const bool fnOpen = ImGui::BeginCombo("Function", n->s.empty() ? "(none)" : n->s.c_str());
		if (!fnOpen) EditorWidgets::helpForLabel("Function");
		if (fnOpen)
		{
			for (const auto& fn : st.graph.nodes)
				if (fn.type == NT::FunctionEntry)
					if (ImGui::Selectable(fn.s.c_str(), n->s == fn.s))
						{ n->s = fn.s; HC::syncFunctionSignatures(st.graph); committed = true; }
			ImGui::EndCombo();
		}
		break;
	}

	// Kept here: the hint says "widget's Event" where the level script says
	// "script's Event".
	case NT::BindEvent:
	case NT::EmitEvent:
	{
		ImGui::InputText("Event", &n->s);
		committed |= ImGui::IsItemDeactivatedAfterEdit();
		EditorWidgets::helpForLabel("Event");
		ImGui::TextDisabled(n->type == NT::BindEvent
			? "When Target fires this event, this\nwidget's Event of the same name runs."
			: "Broadcast to everyone bound to this\nwidget's event of this name.");
		// The OnDestroyed handler for "tell me when Target dies" (design §3.8).
		if (n->type == NT::BindEvent)
		{
			const std::string target = n->className.empty()
				? HcRename::targetClassOf(st.graph, *n, std::string(), std::string())
				: n->className;
			if (HcExtractUi::drawBindEventHelper(st.graph, *n, target)) committed = true;
		}
		break;
	}
	default:
		ImGui::TextDisabled("No editable properties.");
		break;
	}

	ImGui::Spacing();
	ImGui::Separator();
	if (EditorWidgets::removeButton("Delete Node"))
	{
		st.graph.removeNode(n->id);
		st.selectedGraphNode = 0;
		committed = true;
	}

	if (committed) commitEdit(st, ctx);
}

// ── Graph node canvas ────────────────────────────────────────────────────────
// The canvas itself, the node palette, the drag-off menu and the clipboard
// shortcuts come from HcGraphHost (shared with the Level Script / Game Instance
// / HorizonCode Class editors). Host-specific here: element-bound node titles,
// the widget lifecycle events at the top of the add menu, the element/variable
// drops, and the widget's own undo commit.
void drawGraphCanvas(State& st, AppContext& ctx, const ImVec2& avail)
{
	// Sync the host's selection/focus into the shared canvas state.
	st.geState.selected = st.selectedGraphNode;
	if (st.gFocusSelected) { st.geState.focusNode = st.selectedGraphNode; st.gFocusSelected = false; }
	// Reset a stale sub-graph (e.g. its function was deleted).
	if (st.currentGraph != 0)
	{ const HC::Node* e = st.graph.findNode(st.currentGraph);
	  if (!e || e->type != NT::FunctionEntry) st.currentGraph = 0; }

	HGH::Host host;
	host.graph        = &st.graph;
	host.ge           = &st.geState;
	host.selectedNode = &st.selectedGraphNode;
	host.currentGraph = st.currentGraph;
	host.content      = ctx.contentManager;
	host.giGraph      = ctx.gameInstanceGraph;
	// What a Get Self resolves to — the same key the cross-asset rename uses.
	host.selfKey      = st.relPath;
	// The last compile check's error node gets a red halo.
	host.errorNode    = (st.compileHas && !st.compileOk) ? st.compileNode : 0;
	// …which pulses once after the compile (visual cue V9, EditorRewards.h).
	if (host.errorNode != 0)
		host.errorPulse = HE::Ed::Rewards::errorPulse(ImGui::GetTime() - st.compileAt);
	// …and a node the interpreter just ran a fading amber one. The runtime
	// keys a widget's instances by the asset path it was created from, which
	// is this content-relative path.
	host.traceKey     = st.relPath;
	host.title        = [&st](const HC::Node& n){ return graphNodeTitle(st, n); };
	// A value still being dragged only marks the tab dirty; a finished edit also
	// pushes an undo snapshot and re-applies the graph to the live asset.
	host.onEdit       = [&st, &ctx](bool committed){
		st.dirty = true;
		if (committed) commitEdit(st, ctx); };
	// Every element as a reference (Get Element), for a wire that wants an
	// object — a Target pin, a Ref variable. Its properties are then one drag
	// further: off the reference, as Get/Set (Ref), like a class's variables.
	host.dragOffers = [&st]{
		std::vector<HGH::Host::DragOffer> out;
		for (const auto& ep : st.tree.elements)
		{
			if (!ep) continue;
			HGH::Host::DragOffer o;
			o.proto = elementRefNode(*ep);
			o.label = graphNodeTitle(st, o.proto);
			out.push_back(std::move(o));
		}
		return out; };
	// What a widget's own graph can put in a string pin: the animations this
	// widget carries (its own and the ones its embedded components brought), and
	// its elements by the names they have in the designer. Both are lists the
	// registry cannot know and the author should not have to spell.
	host.paramChoices = [&st, &ctx](const HC::Node& node, const std::string& param)
		-> std::vector<std::string>
	{
		std::vector<std::string> out;
		if (node.s.rfind("UI.Widget.", 0) != 0) return out;
		// Named elements, optionally of one type. A name is what a graph can
		// hold on to; an element without one is the asset's private business,
		// which is also why it cannot be addressed and is not offered.
		auto named = [&st, &out](std::optional<HE::UIWidgetType> only)
		{
			for (const auto& ep : st.tree.elements)
				if (ep && !ep->name.empty() && (!only || ep->type() == *only))
					out.push_back(ep->name);
		};
		if (param == "clip")
		{
			for (const HE::UIAnimClip& c : st.tree.animations) out.push_back(c.name);
			// An embedded component's clips play by name too (WidgetManager
			// searches the embeds), so a page can offer what its parts brought.
			for (const auto& ep : st.tree.elements)
				if (ep && ep->type() == HE::UIWidgetType::WidgetRef)
					if (const HE::UIWidgetTree* sub =
					        embeddedTreeFor(ctx, ep->getProp("Widget").s))
						for (const HE::UIAnimClip& c : sub->animations)
							if (std::find(out.begin(), out.end(), c.name) == out.end())
								out.push_back(c.name);
		}
		else if (param == "name" && node.s != "UI.Widget.callFunction") named(std::nullopt);
		else if (param == "element" || param == "parent") named(std::nullopt);
		// Only the lists: a Set List Count pointed at a Button is a call that
		// cannot work, and a menu that offers it is a menu that lies.
		else if (param == "list") named(HE::UIWidgetType::ListView);
		else if (param == "name")
		{
			// This widget's own public functions. A call at a widget somebody
			// else made cannot be listed from here, and guessing at one would
			// be worse than the text box.
			for (const HC::Node& fn : st.graph.nodes)
				if (fn.type == NT::FunctionEntry && !fn.s.empty() && fn.access == 0)
					out.push_back(fn.s);
		}
		return out;
	};
	host.menus        = &kMenus;

	GraphEditor::Model m = HGH::buildModel(host);

	// Searchable add-node palette: the widget lifecycle events + the shared tail
	// (generic node categories + per-function Call + engine API + Get/Set).
	m.drawAddMenu = [&st, &host]() -> int {
		int created = 0;
		const std::string q = HGH::beginAddMenu();
		auto matches = [&](const std::string& name, const std::string& cat)
		{ return q.empty() || HGH::lower(name).find(q) != std::string::npos
		      || HGH::lower(cat).find(q) != std::string::npos; };

		// Widget lifecycle events (PreConstruct before any Construct of the widget
		// and its embeds, Construct on create, Tick per frame, Destruct on destroy)
		// + Custom Event — addable straight from the menu, event graph only,
		// unique per name (element events still come from the Designer).
		if (st.currentGraph == 0)
		{
			auto used = [&st](const std::string& nm){
				for (const auto& gn : st.graph.nodes)
					if (gn.type == NT::Event && gn.elem == 0 && gn.s == nm) return true;
				return false; };
			bool eh = false;
			static const char* kLifecycle[] = { "PreConstruct", "Construct", "Tick", "FixedTick", "Destruct" };
			for (const char* ev : kLifecycle)
			{
				if (!matches(ev, "Events")) continue;
				if (!eh) { ImGui::TextDisabled("Events"); eh = true; }
				const bool u = used(ev);
				if (HcEditorUtil::searchMenuItem(ev, u))
				{
					const int id = addGraphNode(st, NT::Event, st.geState.addMenuGraphPos);
					HC::Node* nn = st.graph.findNode(id);
					nn->s = ev; nn->elem = 0;
					nn->hasArg = std::string(ev) == "Tick" || std::string(ev) == "FixedTick";   // both carry dt
					nn->propType = PT::Float;
					created = id; ImGui::CloseCurrentPopup();
				}
				if (u) { ImGui::SameLine(); ImGui::TextDisabled("(added)"); }
			}
			if (matches("Custom Event", "Events"))
			{
				if (!eh) { ImGui::TextDisabled("Events"); eh = true; }
				if (HcEditorUtil::searchMenuItem("Custom Event"))
				{ created = addGraphNode(st, NT::Event, st.geState.addMenuGraphPos); ImGui::CloseCurrentPopup(); }
			}
			if (eh) ImGui::Spacing();
		}

		// This widget's elements, each as a reference ("Get Label1"): what a
		// graph reaches an element's properties through, one drag further on.
		{
			bool elh = false;
			for (std::size_t i = 0; i < st.tree.elements.size(); ++i)
			{
				const auto& ep = st.tree.elements[i];
				if (!ep) continue;
				const std::string lbl = "Get " + elementName(*ep);
				if (!matches(lbl, "Elements")) continue;
				if (!elh) { ImGui::TextDisabled("Elements"); elh = true; }
				if (HcEditorUtil::searchMenuItem(lbl + "##el" + std::to_string(ep->id)))
				{ created = addElementRef(st, *ep, st.geState.addMenuGraphPos); ImGui::CloseCurrentPopup(); }
			}
			if (elh) ImGui::Spacing();
		}

		if (const int c = HGH::drawAddMenuTail(host, q)) created = c;
		HGH::endAddMenu();
		return created;
	};

	m.dropPayloads = { "HE_UIWGRAPH_ELEM", "HE_UIWGRAPH_VAR" };
	m.onDrop = [&st](const char* type, const void* data, ImVec2 gp){
		st.geState.addMenuGraphPos = gp;
		if (std::string(type) == "HE_UIWGRAPH_ELEM")
			{ st.gDropElem = *static_cast<const int*>(data); st.gOpenDropPopup = true; }
		else
			{ st.gDropVar = static_cast<const char*>(data); st.gOpenVarDrop = true; }
	};

	const ImVec2 canvasOrigin = ImGui::GetCursorScreenPos();
	// Submitted before the canvas so it gets the click (see FitCorner).
	const FitCorner gFit = fitCornerSubmit("##uigfit", canvasOrigin, avail);
	if (gFit.pressed) { st.geState.zoom = 1.0f; st.geState.pan = ImVec2(60, 60); }
	const bool changed = GraphEditor::draw("##hc_graphcanvas", m, st.geState, avail);
	fitCornerDraw(gFit);
	st.selectedGraphNode = st.geState.selected;
	if (changed) commitEdit(st, ctx);
	// Mid-drag: the node has moved, so the document is dirty and a peer should
	// be seeing it. Not commitEdit — that pushes an undo step, and a drag is one
	// step, not one per frame.
	else if (st.geState.liveEdit) st.dirty = true;

	HGH::handleGraphKeys(host, canvasOrigin, avail);

	// Variables-panel drop → Get/Set popup for the dropped element's properties.
	if (st.gOpenDropPopup) { ImGui::OpenPopup("##graph_elem_drop"); st.gOpenDropPopup = false; }
	if (ImGui::BeginPopup("##graph_elem_drop"))
	{
		HE::Ed::Help::Scope helpScope("UI Graph");
		ImGui::TextDisabled("%s", elemLabel(st, st.gDropElem).c_str());
		ImGui::Separator();
		const UIElement* tgt = st.tree.find(st.gDropElem);
		// ALL of them, not just the type's own: the runtime reads and writes
		// through getPropAny/setPropAny, so Visible, Render Opacity, Position,
		// Size, Rotation, Tooltip and the surface styles were all settable from
		// a graph already — this menu was simply not offering them, which reads
		// as "a button has no Visible" rather than as a menu being short.
		//
		// allProperties() puts the type's own first and the shared ones after,
		// so the split below is where one list ends and the other begins.
		const std::vector<UIPropDesc> props = tgt ? tgt->allProperties()
		                                         : std::vector<UIPropDesc>{};
		const std::size_t ownCount = tgt ? tgt->properties().size() : 0u;
		auto makePropNode = [&](NT type, const UIPropDesc& pd)
		{
			const int id = addGraphNode(st, type, st.geState.addMenuGraphPos);
			HC::Node* nn = st.graph.findNode(id);
			nn->elem = st.gDropElem;
			nn->s = pd.name;
			nn->propType = HE::uiPropTypeToPin(pd.type);
			// The by-reference pair addresses the element by NAME instead —
			// filled in here, because the name of the element you dropped is
			// the one piece of it the node cannot work out for itself.
			if (type == NT::GetPropertyOn || type == NT::SetPropertyOn)
			{
				HC::Value v; v.type = PT::String; v.s = tgt ? tgt->name : std::string();
				nn->pinDefaults[1] = std::move(v);
			}
			st.selectedGraphNode = id;
			commitEdit(st, ctx);
		};
		// Same rule as everywhere a submenu carries an entry: ask while the header
		// is still the last item, and only while the submenu is shut.
		// One list, drawn twice, with a rule between the two halves: the type's
		// own properties first, because that is what somebody who dropped a
		// Slider came for, then the ones every element has.
		// Get and Set make the element's REFERENCE and the property node on it,
		// wired — Blueprint's shape: the element is an object, the property a
		// member read or written through it (Get/Set (Ref)), exactly as a class's
		// public variable is. The old direct Get/Set Property nodes still load
		// and run; they are just no longer what this menu makes.
		auto makeRefPair = [&](NT type, const UIPropDesc& pd)
		{
			if (!tgt) return;
			const ImVec2 at = st.geState.addMenuGraphPos;
			const int ref = addElementRef(st, *tgt, ImVec2(at.x - 150.0f, at.y));
			const int id  = addGraphNode(st, type, at);
			HC::Node* nn = st.graph.findNode(id);
			nn->s = pd.name;
			nn->propType = HE::uiPropTypeToPin(pd.type);
			nn->className = HE::uiClassKey(tgt->type());
			st.graph.connect(ref, HGH::pinRanges(*st.graph.findNode(ref)).dataOut0,
			                 id, HGH::pinRanges(*nn).dataIn0);   // → Target
			st.selectedGraphNode = id;
			commitEdit(st, ctx);
		};
		auto propItems = [&](NT type)
		{
			for (std::size_t i = 0; i < props.size(); ++i)
			{
				if (i == ownCount && i != 0) ImGui::Separator();
				if (!ImGui::MenuItem(props[i].name.c_str())) continue;
				if (type == NT::GetExternal || type == NT::SetExternal) makeRefPair(type, props[i]);
				else makePropNode(type, props[i]);
			}
		};
		if (tgt && EditorWidgets::menuItem("Reference"))
		{
			st.selectedGraphNode = addElementRef(st, *tgt, st.geState.addMenuGraphPos);
			commitEdit(st, ctx);
		}
		const bool getOpen = ImGui::BeginMenu("Get", !props.empty());
		if (!getOpen) EditorWidgets::helpForLabel("Get");
		if (getOpen) { propItems(NT::GetExternal); ImGui::EndMenu(); }
		const bool setOpen = ImGui::BeginMenu("Set", !props.empty());
		if (!setOpen) EditorWidgets::helpForLabel("Set");
		if (setOpen) { propItems(NT::SetExternal); ImGui::EndMenu(); }

		// …and the same two through a reference, which is how every other class
		// is reached. Offered only for a NAMED element: these address it by
		// name, and an element without one cannot be pointed at.
		ImGui::Separator();
		const bool named = tgt && !tgt->name.empty();
		ImGui::BeginDisabled(!named);
		const bool getRefOpen = ImGui::BeginMenu("Get Ref", named && !props.empty());
		if (!getRefOpen) EditorWidgets::helpForLabel("Get Ref");
		if (getRefOpen) { propItems(NT::GetPropertyOn); ImGui::EndMenu(); }
		const bool setRefOpen = ImGui::BeginMenu("Set Ref", named && !props.empty());
		if (!setRefOpen) EditorWidgets::helpForLabel("Set Ref");
		if (setRefOpen) { propItems(NT::SetPropertyOn); ImGui::EndMenu(); }
		ImGui::EndDisabled();
		if (!named)
			ImGui::TextDisabled("Give the element a name to reach it by reference.");

		// A slot holding a component is the other kind of reference: the thing
		// in it is an INSTANCE, with functions, events and public variables of
		// its own. That one is not a property at all, so it is its own entry.
		if (named && tgt->type() == UIWidgetType::WidgetRef)
		{
			if (EditorWidgets::menuItem("Get Widget Ref"))
			{
				const int id = addGraphNode(st, NT::EngineCall, st.geState.addMenuGraphPos);
				HC::Node* nn = st.graph.findNode(id);
				if (const HE::impl::ApiFn* fn = HE::impl::find("UI.Widget.child"))
				{
					nn->s = fn->id;
					nn->hasArg = fn->isExec;
					for (const auto& p : fn->params)
						nn->params.push_back(HE::impl::toFuncParam(p));
					for (const auto& r : fn->results)
						nn->results.push_back(HE::impl::toFuncParam(r));
					HC::Value v; v.type = PT::String; v.s = tgt->name;
					nn->pinDefaults[1] = std::move(v);
				}
				st.selectedGraphNode = id;
				commitEdit(st, ctx);
			}
			EditorWidgets::helpForLabel("Get Widget Ref");
		}
		ImGui::EndPopup();
	}

	// Variables-panel drop → Get/Set node for the dropped variable.
	if (st.gOpenVarDrop) { ImGui::OpenPopup("##graph_var_drop"); st.gOpenVarDrop = false; }
	if (ImGui::BeginPopup("##graph_var_drop"))
	{
		HE::Ed::Help::Scope helpScope("UI Graph");
		const HC::Variable* v = st.graph.findVariable(st.gDropVar);
		// A function-local can only be placed inside its owning function's graph.
		const bool scopeOk = v && (v->scope == 0 || v->scope == st.currentGraph);
		ImGui::TextDisabled("%s", st.gDropVar.c_str());
		ImGui::Separator();
		auto makeVarNode = [&](NT type)
		{
			const int id = addGraphNode(st, type, st.geState.addMenuGraphPos);
			HC::Node* nn = st.graph.findNode(id);
			nn->s = st.gDropVar;
			nn->propType = v ? v->type : PT::Float;
			nn->isArray = v ? v->isArray : false;
			if (v)
			{
				nn->typeName = v->typeName;
				nn->container = v->container;   // Array vs Set vs Map, and its key
				nn->keyType = v->keyType; nn->keyTypeName = v->keyTypeName;
			}
			st.selectedGraphNode = id;
			st.selectedVar.clear();
			commitEdit(st, ctx);
		};
		if (EditorWidgets::menuItem("Get", nullptr, false, scopeOk)) makeVarNode(NT::GetVariable);
		if (EditorWidgets::menuItem("Set", nullptr, false, scopeOk)) makeVarNode(NT::SetVariable);
		if (v && !scopeOk)
			ImGui::TextDisabled("Local to another function.");
		ImGui::EndPopup();
	}
}

} // namespace

namespace UIEditorPanel
{

bool isWidgetAsset(const std::string& path)
{
	return EditorAssetTypeCache::is(path, HE::AssetType::Widget);
}

CollabDocSync::DocBindings collabDocs(const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	if (!st || !st->loaded) return {};
	CollabDocSync::DocBindings out;
	out.push_back({ CollabDocSync::Scope::Primary,
	                CollabDocSync::forUIWidgetTree(st->tree), &st->collabTreeMirror });
	out.push_back({ CollabDocSync::Scope::LogicGraph,
	                CollabDocSync::forHorizonCodeGraph(st->graph), &st->collabGraphMirror });
	return out;
}

bool isDirty(const std::string& assetPath) { return s_states.dirty(assetPath); }

// ── Addressed by content-relative path (the MCP widget tools) ────────────────
// The state map is keyed by ABSOLUTE path, because that is the key EditorUI's
// tab bar uses. MCP addresses assets content-relatively, and State::relPath is
// the same string loadState put there — so the lookup is a walk, exactly as
// HorizonCodeClassPanel::classStateByContentPath is, and for the same reason:
// two conventions, one of which is the tab bar's and not ours to change.
namespace
{
State* stateByContentPath(const std::string& contentPath)
{
	State* found = nullptr;
	s_states.forEach([&](const std::string&, State& st) {
		if (!found && st.loaded && !st.relPath.empty() && st.relPath == contentPath)
			found = &st;
	});
	return found;
}
} // namespace

HE::UIWidgetTree* liveTree(const std::string& contentPath)
{
	State* st = stateByContentPath(contentPath);
	return st ? &st->tree : nullptr;
}

void markEdited(AppContext& ctx, const std::string& contentPath)
{
	State* st = stateByContentPath(contentPath);
	if (!st) return;
	// The selection is an id, and an MCP client may have just removed the
	// element it names. Everything the details panel draws hangs off that
	// lookup, so it is dropped HERE rather than left to fail one frame later —
	// the same clean-up restoreSnapshot does after an undo, and for the same
	// reason: a tree the panel did not change itself may have lost it.
	if (st->selected != 0 && !st->tree.find(st->selected)) st->selected = 0;
	commitEdit(*st, ctx);
}

bool isDirtyByContentPath(const std::string& contentPath)
{
	const State* st = stateByContentPath(contentPath);
	return st && st->dirty;
}

bool saveByContentPath(AppContext& ctx, const std::string& contentPath)
{
	State* st = stateByContentPath(contentPath);
	// A path this panel does not hold has nothing to write, and the widget tools
	// only ask about one it said it holds — so false here is a real failure.
	return st && saveState(*st, ctx);
}

bool reloadFromDisk(const std::string& assetPath)
{
	// A collaboration peer's change just landed in the file. Dropping `loaded`
	// makes the next frame re-read it while the rest of the State — view, camera,
	// undo — survives. The dirty flag is cleared deliberately: while a peer holds
	// the asset's lock this panel is read-only anyway, so anything "unsaved" here
	// is stale, not precious.
	auto* st = s_states.find(assetPath);
	if (!st) return false;
	st->loaded = false;
	st->dirty = false;
	// The mirror describes the document that is about to be replaced. Leaving
	// it would make the first diff after the reload report the difference
	// between the peer's file and our old graph as OUR edit.
	st->collabTreeMirror = {};
	st->collabGraphMirror = {};
	return true;
}


void appendDirtyPaths(std::vector<std::string>& out) { s_states.appendDirtyPaths(out); }

void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out)
{
	ContentManager* cm = ctx.contentManager;
	if (!cm) return;
	s_states.forEach([&](const std::string&, State& st) {
		if (!st.dirty || st.relPath.empty()) return;
		out.push_back({ cm->resolveSavePath(st.relPath), [cm, &st](const std::string& dest) {
			const UIWidgetAsset* a = cm->getWidget(st.assetId);
			if (!a) return false;
			// saveState's two lines, into a copy.
			UIWidgetAsset copy = *a;
			copy.treeJson  = HE::uiWidgetTreeToJson(st.tree);
			copy.graphJson = HC::toJson(st.graph);
			return cm->writeAssetTo(copy, dest);
		} });
	});
}
void forget(const std::string& assetPath)
{
	if (const State* st = s_states.find(assetPath)) g_ownReleases.push_back(st->relPath);
	s_states.forget(assetPath);
}
void dropTryRuns()
{
	s_states.forEach([](const std::string&, State& st) { st.tryRun.reset(); });
}

bool save(AppContext& ctx, const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	// A tab this panel never opened has nothing to write — the caller asks every
	// panel about every path, so "not mine" must read as success.
	if (!st || !st->dirty) return true;
	return saveState(*st, ctx);
}

void render(AppContext& ctx, const std::string& assetPath,
            const ImVec2& pos, const ImVec2& size)
{
	State& st = s_states[assetPath];
	DocView::load(ctx);
	if (!st.loaded) { loadState(st, ctx, assetPath); DocView::apply(st, assetPath); }
	DocView::note(st, assetPath, ctx);
	normalizeSelection(st);
	HcPullUi::bindFrom(ctx);   // the variable details may write a pull source
	HcExtractUi::bindFrom(ctx);  // …and the Extract on Destruct table a struct asset
	// A reveal aimed at this widget's graph — a console line's "go to node":
	// the graph side of the split, the node's sub-graph, the node selected and
	// framed. Same moves as "Show the node that failed" below, minus the button.
	if (int revealNode = 0; HcExecTrace::takeRevealNode(st.relPath, revealNode))
	{
		if (const HC::Node* n = st.graph.findNode(revealNode))
		{
			st.viewMode          = 1;
			st.currentGraph      = n->subgraph;
			st.selectedGraphNode = n->id;
			st.gFocusSelected    = true;
		}
	}

	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin(("##uiwidget_" + assetPath).c_str(), nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

	// ── Toolbar ───────────────────────────────────────────────────────────────
	bool openThemePopup = false;
	bool openStatePopup = false;
	bool openAlignPopup = false;
	{
		namespace T = EditorToolbar;
		T::Bar bar;
		T::assetHeader(bar, assetPath, st.dirty);
		// Save sits right beside the folder button: the two things you reach for
		// on every tab, in the same place. The right edge is the view switch's.
		if (T::saveButton(bar, st.dirty, /*atLeft=*/true)) saveState(st, ctx);

		// Designer | Graph, the UMG split, at the right edge. Two radio buttons
		// became a segmented pair in one well: they are one choice, and the well
		// is what says so. Declared first only so the left-hand wells below know
		// how much room is theirs; it is drawn at the right regardless.
		bar.rightGroup(bar.labelGroupWidth({ "Designer", "Graph" }));
		if (bar.item("##uidesigner", T::iconWidget, "Designer", st.viewMode == 0, true,
		             "Lay the widget out"))
		{
			st.viewMode = 0;
		}
		if (bar.item("##uigraph", T::iconCode, "Graph", st.viewMode == 1, true,
		             "The widget\'s HorizonCode logic"))
		{
			st.viewMode = 1;
		}
		bar.endGroup();

		// Snapping is a way of DRAGGING, not a property of the widget. Nothing
		// here is saved. (The reset-view button lives in the canvas corner.)
		if (st.viewMode == 0)
		{
			bar.group();
			if (bar.item("##uisnap", T::iconGrid, "Snap", st.snapOn, !st.tryMode,
			             "Line elements up while dragging (hold Alt to ignore)",
			             "ui.snap"))
			{
				st.snapOn = !st.snapOn;
			}
			// …and beside it the one-shot version of the same help: lining up
			// what is ALREADY placed. Greyed out with nothing selected, because
			// it has nothing to line up.
			if (bar.item("##uialign", T::iconLayers, "Align", false, st.selected != 0 && !st.tryMode,
			             "Line the selected elements up", "ui.align"))
			{
				openAlignPopup = true;
			}
			bar.endGroup();
		}

		// Which theme the canvas draws with. In the bar rather than in Details
		// because it is a way of LOOKING at the widget, and because it has to be
		// one click away: the whole use of it is flicking between two themes and
		// watching what moves. (Pre Construct is a Preferences setting now:
		// Editor ▸ Panels ▸ Widgets.) Application projects only, like the
		// Theme section in Details.
		if (st.viewMode == 0)
		{
			if (ctx.projectManager && projectSupportsThemes(ctx.projectManager->currentProject()))
			{
				bar.group();
				if (bar.item("##uitheme", T::iconBrush, previewThemeLabel(st).c_str(),
				             st.themeSource != 0 || st.themeModeOverride != 0, true,
				             "Draw the canvas with another theme", "ui.theme-preview"))
				{
					// Re-read on every open: a theme asset saved in its own editor a
					// second ago is exactly the one somebody comes here to look at.
					resolvePreviewTheme(st, ctx);
					openThemePopup = true;
				}
				bar.endGroup();
			}

			// …and the state the selection is shown in: what a button looks like
			// under the pointer, pressed, focused or switched off, without pressing
			// Play. Also a way of LOOKING — the widget is not touched.
			static const char* const kStateNames[] = { "Normal", "Hovered", "Pressed", "Focused", "Disabled" };
			bar.group();
			if (bar.item("##uistate", T::iconEye, kStateNames[std::clamp(st.previewState, 0, 4)],
			             st.previewState != 0, !st.tryMode,
			             "Show the selection hovered, pressed, focused or disabled", "ui.state-preview"))
				openStatePopup = true;
			// …and where the keyboard and the gamepad walk: one arrow per
			// direction from every element they can land on.
			if (bar.item("##uifocus", T::iconBranch, "Focus", st.showFocusPaths, !st.tryMode,
			             "Show where the arrow keys and the gamepad move the focus", "ui.focus-paths"))
				st.showFocusPaths = !st.showFocusPaths;
			if (bar.item("##uitry", T::iconPlay, "Try", st.tryMode, true,
			             "Use the widget on the canvas: hover, click, type. Nothing changes the document",
			             "ui.designer-try"))
				st.tryMode = !st.tryMode;
			bar.endGroup();
		}

		// A C++ project writes a widget's logic as a native class (Thema 360):
		// Engine::UI::Widget, and a class asset naming this widget, from which the
		// engine registers it before each build. One per widget.
		if (ctx.projectManager && !ctx.projectManager->currentProject().path.empty() &&
		    ctx.projectManager->currentProject().scriptLanguage == ProjectScriptLanguage::Cpp && !st.relPath.empty())
		{
			const std::filesystem::path projRoot =
				std::filesystem::path(ctx.projectManager->currentProject().path).parent_path();
			const std::string cls = HE::tools::cppIdentifier(std::filesystem::path(st.relPath).stem().string()) + "Logic";
			const bool exists = std::filesystem::exists(projRoot / "Source" / (cls + ".h"));
			bar.group();
			if (bar.item("##uicppclass", T::iconCode, "C++ Class", exists, !exists,
			             exists ? "This widget's C++ class exists (Source/)" : "Write this widget's logic as a C++ class",
			             "ui.cpp-class"))
			{
				std::string header;
				if (writeNativeClass(projRoot.string(), cls, "Widget", &header, st.relPath))
				{
					HE_LOG_INFO(Editor, "%s", ("Editor: created the widget's C++ class at " + header).c_str());
					ctx.contentRefreshPending = true;
				}
				else
					HE_LOG_ERROR(Editor, "%s", ("Editor: could not write the C++ class for " + st.relPath).c_str());
			}
			bar.endGroup();
		}
	}

	// Outside the bar: a popup has to be opened after the strip's draw channels
	// are merged, or it is drawn into a channel that no longer exists.
	if (openAlignPopup) ImGui::OpenPopup("##uialignpick");
	if (ImGui::BeginPopup("##uialignpick"))
	{
		// Against what: the selection's own bounds with several, the frame
		// (parent or canvas) with one — uiAlignElements says which. Every entry
		// is a literal, for the help audit.
		HE::Ed::Help::Scope helpScope("UI Align");
		const auto align = [&](HE::UIAlignOp op)
		{
			// Measured in the canvas the designer is SHOWING — the preview
			// screen when one is picked — so what lines up is what is on screen.
			const bool previewing = st.previewIndex != 0 && st.previewW > 0.0f && st.previewH > 0.0f;
			const HE::UIWidgetCanvas canvas = previewing
				? HE::uiResolveCanvas(st.tree, st.previewW, st.previewH) : HE::UIWidgetCanvas{};
			if (HE::uiAlignElements(st.tree, selectionIds(st), op, previewing ? &canvas : nullptr) > 0)
				commitEdit(st, ctx);
		};
		const int count = static_cast<int>(HE::uiSelectionRoots(st.tree, selectionIds(st)).size());
		ImGui::TextDisabled(count >= 2 ? "Within the selection" : "Within the frame");
		if (EditorWidgets::menuItem("Left"))   align(HE::UIAlignOp::Left);
		if (EditorWidgets::menuItem("Center")) align(HE::UIAlignOp::HCenter);
		if (EditorWidgets::menuItem("Right"))  align(HE::UIAlignOp::Right);
		ImGui::Separator();
		if (EditorWidgets::menuItem("Top"))    align(HE::UIAlignOp::Top);
		if (EditorWidgets::menuItem("Middle")) align(HE::UIAlignOp::VCenter);
		if (EditorWidgets::menuItem("Bottom")) align(HE::UIAlignOp::Bottom);
		ImGui::Separator();
		if (EditorWidgets::menuItem("Distribute Horizontally", nullptr, false, count >= 3))
			align(HE::UIAlignOp::DistributeH);
		if (EditorWidgets::menuItem("Distribute Vertically", nullptr, false, count >= 3))
			align(HE::UIAlignOp::DistributeV);
		ImGui::EndPopup();
	}
	if (openStatePopup) ImGui::OpenPopup("##uistatepick");
	if (ImGui::BeginPopup("##uistatepick"))
	{
		// Literal labels, one per entry, for the help audit.
		HE::Ed::Help::Scope helpScope("UI State Preview");
		if (EditorWidgets::menuItem("Normal",   nullptr, st.previewState == 0)) st.previewState = 0;
		if (EditorWidgets::menuItem("Hovered",  nullptr, st.previewState == 1)) st.previewState = 1;
		if (EditorWidgets::menuItem("Pressed",  nullptr, st.previewState == 2)) st.previewState = 2;
		if (EditorWidgets::menuItem("Focused",  nullptr, st.previewState == 3)) st.previewState = 3;
		if (EditorWidgets::menuItem("Disabled", nullptr, st.previewState == 4)) st.previewState = 4;
		// Focused draws exactly like Normal unless the element has a focus
		// frame, which read as a switch that does nothing.
		bool anyFocusFrame = false;
		for (int sid : selectionIds(st))
			if (const UIElement* e = st.tree.find(sid); e && e->focusFrame) anyFocusFrame = true;
		if (!anyFocusFrame)
			ImGui::TextDisabled("Focused looks like Normal until\nInteraction > Focus Frame is on.");
		ImGui::EndPopup();
	}
	if (openThemePopup) ImGui::OpenPopup("##uithemepick");
	if (ImGui::BeginPopup("##uithemepick"))
	{
		HE::Ed::Help::Scope helpScope("UI Theme Preview");
		const ImGuiSelectableFlags keep = ImGuiSelectableFlags_NoAutoClosePopups;
		// Every fixed entry is written out with its label as a literal rather
		// than fed through a lambda, because the help audit reads literals and a
		// control it cannot see is a control with no entry and nobody noticing.
		auto choose = [&](int source, const std::string& path)
		{
			st.themeSource    = source;
			st.themeAssetPath = path;
			resolvePreviewTheme(st, ctx);
		};
		ImGui::TextDisabled("Theme");
		if (ImGui::Selectable("From the preview", st.themeSource == 0, keep))
			choose(0, std::string());
		EditorWidgets::helpForLabel("From the preview");
		if (ImGui::Selectable("Default", st.themeSource == 1, keep))
			choose(1, std::string());
		EditorWidgets::helpForLabel("Default");
		if (ImGui::Selectable("Amber", st.themeSource == 2, keep))
			choose(2, std::string());
		EditorWidgets::helpForLabel("Amber");
		// The project's own themes. Their labels are asset names, so the audit
		// cannot see them — and there is nothing to explain about one anyway:
		// the entry IS the asset's name.
		const std::vector<HcEditorUtil::ClassRef> themes =
			HcEditorUtil::listAssets(ctx.contentManager, HE::AssetType::Theme);
		if (!themes.empty()) ImGui::Separator();
		for (const HcEditorUtil::ClassRef& a : themes)
		{
			const bool on = st.themeSource == 3 && st.themeAssetPath == a.path;
			if (ImGui::Selectable((a.label + "##" + a.path).c_str(), on, keep))
				choose(3, a.path);
		}

		ImGui::Separator();
		ImGui::TextDisabled("Mode");
		if (ImGui::Selectable("Follow the preview", st.themeModeOverride == 0, keep))
			st.themeModeOverride = 0;
		EditorWidgets::helpForLabel("Follow the preview");
		if (ImGui::Selectable("Light", st.themeModeOverride == 1, keep))
			st.themeModeOverride = 1;
		EditorWidgets::helpForLabel("Light");
		if (ImGui::Selectable("Dark", st.themeModeOverride == 2, keep))
			st.themeModeOverride = 2;
		EditorWidgets::helpForLabel("Dark");
		ImGui::EndPopup();
	}

	// ── Keyboard shortcuts (skip while typing in a field) ────────────────────
	// WantTextInput as well as IsAnyItemActive: an InputText that has keyboard
	// focus without being "active" this frame still owns the keystrokes.
	const bool typing = ImGui::IsAnyItemActive() || ImGui::GetIO().WantTextInput;
	// Try: nothing is edited, so no editing key acts — with the canvas focused
	// every key is the live widget's (driveTryRun), and Delete in one of its
	// text fields must not delete the selected element. Saving stays.
	const bool tryKeys = st.viewMode == 0 && st.tryMode;
	if (tryKeys && !st.canvasFocused && !typing && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
	    (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper) && ImGui::IsKeyPressed(ImGuiKey_S))
		saveState(st, ctx);
	if (!typing && !tryKeys && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
	{
		const bool ctrl = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeySuper;
		if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S)) saveState(st, ctx);
		if (ctrl && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z))
			{ restoreSnapshot(st, st.undoPos - 1); applyToAsset(st, ctx); }
		if ((ctrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z)) ||
		    (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y)))
			{ restoreSnapshot(st, st.undoPos + 1); applyToAsset(st, ctx); }

		// Delete only — Backspace is the text-editing key and a near-miss on it
		// used to destroy the selected element/node (same rule as GraphEditor).
		const bool del = ImGui::IsKeyPressed(ImGuiKey_Delete);
		if (st.viewMode == 0)
		{
			// Every one of these means the WHOLE selection (its roots — see
			// deleteSelection), and each is one undo step however many
			// elements it touched.
			if (del && st.selected != 0)
			{
				deleteSelection(st);
				commitEdit(st, ctx);
			}
			if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D) && st.selected != 0)
			{
				duplicateSelection(st);
				commitEdit(st, ctx);
			}
			if (ctrl && ImGui::IsKeyPressed(ImGuiKey_C) && st.selected != 0)
				copySelection(st);
			if (ctrl && ImGui::IsKeyPressed(ImGuiKey_X) && st.selected != 0)
				if (copySelection(st))
				{
					deleteSelection(st);
					commitEdit(st, ctx);
				}
			if (ctrl && ImGui::IsKeyPressed(ImGuiKey_V))
				if (pasteClipboard(st)) commitEdit(st, ctx);
			// Everything on the canvas — its top-level elements, which is what
			// a group operation on "all" acts on anyway.
			if (ctrl && ImGui::IsKeyPressed(ImGuiKey_A))
				selectSet(st, st.tree.childrenOf(0));

			// ── Alt+arrows carry the selection through the hierarchy ─────────
			// The whole subtree, one undo step a press, the rect kept: Up and
			// Down among the siblings, Left out of the parent, Right into the
			// sibling above. Ctrl+Shift+M picks any target by name.
			const bool alt = ImGui::GetIO().KeyAlt;
			if (alt && !ctrl && st.selected != 0)
			{
				using Step = HE::UIHierarchyStep;
				static constexpr struct { ImGuiKey key; Step step; } kSteps[] = {
					{ ImGuiKey_UpArrow, Step::Up }, { ImGuiKey_DownArrow, Step::Down },
					{ ImGuiKey_LeftArrow, Step::Out }, { ImGuiKey_RightArrow, Step::In },
				};
				for (const auto& k : kSteps)
					if (ImGui::IsKeyPressed(k.key, ImGuiInputFlags_Repeat) && stepSelection(st, k.step))
						commitEdit(st, ctx);
			}
			if (ctrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_M) && st.selected != 0)
				st.openMoveTo = true;

			// ── The arrow keys move the selection ────────────────────────────
			// One unit a press, ten with Shift, repeating while held. Only
			// while the canvas has the keyboard, and the keys are OWNED for as
			// long as it does: unowned, ImGui's keyboard navigation would walk
			// its focus over the panel with every press.
			if (st.canvasFocused && !ctrl && !alt)
			{
				static constexpr struct { ImGuiKey key; float dx, dy; } kArrows[] = {
					{ ImGuiKey_LeftArrow, -1.0f, 0.0f }, { ImGuiKey_RightArrow, 1.0f, 0.0f },
					{ ImGuiKey_UpArrow,   0.0f, -1.0f }, { ImGuiKey_DownArrow,  0.0f, 1.0f },
				};
				const ImGuiID owner = ImGui::GetID("##uinudge");
				const float step = ImGui::GetIO().KeyShift ? 10.0f : 1.0f;
				bool held = false;
				for (const auto& a : kArrows)
				{
					ImGui::SetKeyOwner(a.key, owner);
					held |= ImGui::IsKeyDown(a.key, owner);
					if (ImGui::IsKeyPressed(a.key, ImGuiInputFlags_Repeat, owner)
					    && nudgeSelection(st, a.dx * step, a.dy * step))
						st.nudgePending = true;
				}
				if (st.nudgePending && !held)
				{
					st.nudgePending = false;
					commitEdit(st, ctx);
				}
			}
			else if (st.nudgePending)   // the canvas lost the keyboard mid-hold
			{
				st.nudgePending = false;
				commitEdit(st, ctx);
			}
		}
		else
		{
			if (del && st.selectedGraphNode != 0)
			{
				st.graph.removeNode(st.selectedGraphNode);
				st.selectedGraphNode = 0;
				commitEdit(st, ctx);
			}
		}
	}

	drawMoveToPopup(st, ctx);

	// ── Three-pane layout ─────────────────────────────────────────────────────
	// Sizes are the user's (PanelSize), clamped each frame to what the window can hold:
	// a narrow window must never push the canvas below its minimum.
	PanelSize::load(ctx);
	const float totalW = ImGui::GetContentRegionAvail().x;
	const float sideRoom = std::max(0.0f, totalW - PanelSize::kCanvasMin - 2.0f * PanelSize::kSplit - 2.0f);
	float leftW  = std::clamp(PanelSize::leftW,  PanelSize::kLeftMin,  std::max(PanelSize::kLeftMin,  sideRoom - PanelSize::kRightMin));
	float rightW = std::clamp(PanelSize::rightW, PanelSize::kRightMin, std::max(PanelSize::kRightMin, sideRoom - leftW));
	bool  layoutChanged = false;

	if (st.viewMode == 0)
	{
		// ═══ Designer: palette + hierarchy | canvas | element details ═══
		// The left column is TWO scrolling panes, half the height each. One pane
		// meant that scrolling down to a component pushed the hierarchy off the
		// bottom, and the hierarchy is what you are dropping the component INTO:
		// the two lists are used together, so neither may scroll the other away.
		// Try: the canvas is the widget in use, so everything that edits it is
		// greyed out — palette, hierarchy, timeline, details. Read once: the
		// three Begin/EndDisabled pairs below must agree within the frame.
		const bool tryLock = st.tryMode;
		ImGui::BeginDisabled(tryLock);
		ImGui::BeginChild("##uiw_left", ImVec2(leftW, 0), ImGuiChildFlags_Borders,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		{
			// What is left once both headings and their rules are paid for,
			// halved. Measured rather than guessed, so the split stays even
			// under Preferences ▸ UI Font Scale.
			const float chrome = 2.0f * (ImGui::GetTextLineHeightWithSpacing() +
			                             ImGui::GetStyle().ItemSpacing.y * 2.0f);
			const float halfH  = std::max(60.0f,
				(ImGui::GetContentRegionAvail().y - chrome) * 0.5f);

			ImGui::TextDisabled("Palette");
			ImGui::Separator();
			ImGui::BeginChild("##uiw_palette", ImVec2(0.0f, halfH));

			// Its own scope, so every type button below is looked up as
			// "UI Palette/<TypeName>" without a call site naming a key. It stays
			// open across the hierarchy below, as it did when this was one pane:
			// the hierarchy pushes its own and that is what decides there.
			HE::Ed::Help::Scope paletteScope("UI Palette");

			// Find a component by name. Typing opens every heading that has a
			// hit; the grid underneath shows only those.
			// …and beside it, rows instead of tiles: every component on one
			// line with its whole name, three times as many to the screen.
			const bool listMode = PanelSize::paletteList;
			ImGui::SetNextItemWidth(-(ImGui::CalcTextSize("List").x + ImGui::GetStyle().FramePadding.x * 2.0f +
			                          ImGui::GetStyle().ItemSpacing.x));
			ImGui::InputTextWithHint("##uipalettesearch", "Search components", &st.paletteFilter);
			ImGui::SameLine();
			if (listMode) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
			if (EditorWidgets::button("List")) { PanelSize::paletteList = !listMode; layoutChanged = true; }
			if (listMode) ImGui::PopStyleColor();
			const std::string needle = [&] {
				std::string n = st.paletteFilter;
				for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				return n; }();
			const auto matches = [&](UIWidgetType t) {
				if (needle.empty()) return true;
				std::string n = spacedTypeName(typeName(t));
				for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				return n.find(needle) != std::string::npos; };

			// A plain click adds (centered on the canvas or under the selected
			// panel); dragging the tile onto the canvas/hierarchy places it there.
			const float tileScale = paletteScreenScale();
			const auto tile = [&](UIWidgetType t, const ImVec2& size) -> bool
			{
				ImGui::PushID(static_cast<int>(t));
				const bool clicked = ImGui::InvisibleButton("##tile", size);
				const bool hot     = ImGui::IsItemHovered();
				const ImVec2 p0 = ImGui::GetItemRectMin(), p1 = ImGui::GetItemRectMax();
				ImDrawList* dl  = ImGui::GetWindowDrawList();
				// Through GetColorU32, so the tiles dim with the pane while Try
				// has it switched off.
				dl->AddRectFilled(p0, p1, ImGui::GetColorU32(hot ? IM_COL32(60, 60, 68, 255) : IM_COL32(38, 38, 43, 255)), 5.0f);
				dl->AddRect(p0, p1, ImGui::GetColorU32(IM_COL32(255, 255, 255, hot ? 55 : 22)), 5.0f);
				if (listMode)
				{
					// A row: the glyph small at the left, the whole name beside it.
					const float h = p1.y - p0.y;
					paletteGlyph(dl, ImVec2(p0.x + h * 0.5f + 2.0f, (p0.y + p1.y) * 0.5f), h - 8.0f, t,
					             ImGui::GetColorU32(hot ? IM_COL32(240, 240, 245, 255) : IM_COL32(190, 192, 202, 255)));
					dl->PushClipRect(p0, p1, true);
					dl->AddText(ImVec2(p0.x + h + 6.0f, p0.y + (h - ImGui::GetFontSize()) * 0.5f),
					            ImGui::GetColorU32(IM_COL32(215, 215, 222, 255)), spacedTypeName(typeName(t)).c_str());
					dl->PopClipRect();
				}
				else
				{
				const float gs = 28.0f * tileScale;
				paletteGlyph(dl, ImVec2((p0.x + p1.x) * 0.5f, p0.y + 8.0f * tileScale + gs * 0.5f), gs, t,
				             ImGui::GetColorU32(hot ? IM_COL32(240, 240, 245, 255) : IM_COL32(190, 192, 202, 255)));
				// The label: on one line when it fits, else broken at its space
				// ("Horizontal" / "Box"), and only then shortened — never cut
				// mid-letter. A notch smaller than body text, and growing with the
				// tile on a larger screen.
				ImFont* font   = ImGui::GetFont();
				// Capped near body size: scaled with the tile, the names grew past
				// every other text in the editor on a large monitor.
				const float fs = ImGui::GetFontSize() * std::min(0.86f * tileScale, 1.0f);
				const auto widthOf = [&](const std::string& t)
				{ return font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t.c_str()).x; };
				const float maxW = size.x - 4.0f * tileScale;
				const auto fitLine = [&](std::string line)
				{
					while (line.size() > 3 && widthOf(line) > maxW)
					{
						line.pop_back();
						if (widthOf(line + "...") <= maxW) { line += "..."; break; }
					}
					return line;
				};
				std::string full = spacedTypeName(typeName(t));
				std::vector<std::string> lines;
				const size_t sp = full.find(' ');
				if (widthOf(full) <= maxW || sp == std::string::npos)
					lines.push_back(fitLine(full));
				else
				{
					lines.push_back(fitLine(full.substr(0, sp)));
					lines.push_back(fitLine(full.substr(sp + 1)));
				}
				const float lineH = fs + 1.0f;
				float ty = p1.y - lineH * lines.size() - 4.0f * tileScale;
				for (const std::string& ln : lines)
				{
					dl->AddText(font, fs, ImVec2((p0.x + p1.x - widthOf(ln)) * 0.5f, ty),
					            ImGui::GetColorU32(IM_COL32(215, 215, 222, 255)), ln.c_str());
					ty += lineH;
				}
				} // tiles
				// What this element IS. The scan that audits tooltip coverage
				// only reads literal labels, so it never saw one of these
				// buttons at all — third gap of that kind. A runtime test asks
				// the registry instead (test_editor_help.cpp).
				EditorWidgets::helpForLabel(typeName(t));
				if (ImGui::BeginDragDropSource())
				{
					const int ti = static_cast<int>(t);
					ImGui::SetDragDropPayload("HE_UIWIDGET_NEW", &ti, sizeof(int));
					ImGui::TextUnformatted(spacedTypeName(typeName(t)).c_str());
					ImGui::EndDragDropSource();
				}
				ImGui::PopID();
				return clicked;
			};

			// What kind of thing each component is. A type missing from the
			// table lands under "Other" instead of vanishing, so a new type is
			// visible the day it is registered.
			struct Group { const char* title; std::vector<UIWidgetType> types; };
			static const Group kGroups[] = {
				{ "Common",  { UIWidgetType::Panel, UIWidgetType::Text, UIWidgetType::Image,
				               UIWidgetType::Button, UIWidgetType::ProgressBar,
				               UIWidgetType::InputGlyph, UIWidgetType::Toast } },
				{ "Input",   { UIWidgetType::CheckBox, UIWidgetType::RadioButton, UIWidgetType::Slider,
				               UIWidgetType::TextInput, UIWidgetType::ComboBox,
				               UIWidgetType::DatePicker, UIWidgetType::ColorPicker,
				               UIWidgetType::ContextMenu } },
				{ "Layout",  { UIWidgetType::VerticalBox, UIWidgetType::HorizontalBox,
				               UIWidgetType::WrapBox, UIWidgetType::Grid, UIWidgetType::ScrollBox,
				               UIWidgetType::Spacer, UIWidgetType::Separator, UIWidgetType::Splitter,
				               UIWidgetType::SafeArea,
				               UIWidgetType::NamedSlot } },
				{ "Containers & Lists", { UIWidgetType::TabBox, UIWidgetType::Carousel, UIWidgetType::Accordion,
				               UIWidgetType::ListView, UIWidgetType::TreeView } },
			};
			std::vector<UIWidgetType> other;
			for (UIWidgetType t : HE::uiWidgetTypeRegistry())
			{
				// WidgetRef is not offered as a bare type: every widget of the
				// project is listed by name under "User Defined" below, and an
				// empty reference you then have to point somewhere is the same
				// thing with an extra step. It stays in the REGISTRY, though —
				// that is what loads the type back out of a saved widget.
				if (t == UIWidgetType::WidgetRef) continue;
				bool placed = false;
				for (const Group& g : kGroups)
					if (std::find(g.types.begin(), g.types.end(), t) != g.types.end()) placed = true;
				if (!placed) other.push_back(t);
			}

			// The tiles share the column's width equally. (The pane's own padding
			// and scrollbar are already out of this number: the child is measured
			// from inside.) The column count is the most that keep a tile at
			// least kMinW wide (62 points on a 1080-point-tall screen — wide enough
			// for "Vertical" and "Horizontal" whole, the longest words — and more on a bigger one); when the pane is too
			// narrow for that many, there is one column fewer and every tile is
			// correspondingly larger.
			const float kMinW = 62.0f * tileScale, kTileH = 78.0f * tileScale;
			const float spacing = ImGui::GetStyle().ItemSpacing.x;
			const float availW  = ImGui::GetContentRegionAvail().x;
			const int   cols    = listMode ? 1
				: std::max(1, static_cast<int>((availW + spacing) / (kMinW + spacing)));
			const ImVec2 tileSz(std::floor((availW - spacing * (cols - 1)) / cols),
			                    listMode ? ImGui::GetFrameHeight() : kTileH);

			const auto drawGroup = [&](const char* title, const std::vector<UIWidgetType>& types)
			{
				std::vector<UIWidgetType> shown;
				for (UIWidgetType t : types) if (matches(t)) shown.push_back(t);
				if (shown.empty()) return;
				if (!needle.empty()) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
				// NoTreePushOnOpen: a tree node indents what is inside it, and the
				// tiles were sized for the full pane — the indent pushed the last
				// column past the edge (hence a sideways scroll). Without the push
				// there is no indent, no TreePop, and the width measured above is
				// the width the tiles really get.
				if (!ImGui::TreeNodeEx(title, ImGuiTreeNodeFlags_DefaultOpen |
				                              ImGuiTreeNodeFlags_SpanAvailWidth |
				                              ImGuiTreeNodeFlags_NoTreePushOnOpen)) return;
				int col = 0;
				for (UIWidgetType t : shown)
				{
					if (col > 0) ImGui::SameLine();
					if (tile(t, tileSz))
					{
						int parent = 0;
						if (const UIElement* selN = st.tree.find(st.selected))
							parent = selN->acceptsChildren() ? selN->id : selN->parentId;
						st.selected = addElementAt(st, t, parent, nullptr);
						commitEdit(st, ctx);
					}
					col = (col + 1) % cols;
				}
			};
			for (const Group& g : kGroups) drawGroup(g.title, g.types);
			if (!other.empty()) drawGroup("Other", other);

			// ── User Defined ─────────────────────────────────────────────────
			// Every other widget in the project, ready to be dropped in as a
			// WidgetRef. This one is left out: a widget that embeds itself is
			// refused at runtime, so it is not offered here either.
			{
				// The palette is on screen whenever a widget tab is, so it reads
				// the ContentManager's file index in place: no walk, no copy per
				// frame. It walked both content roots and opened every .hasset
				// in every frame before (EDT-1801).
				static const std::vector<ContentManager::AssetFileEntry> kNoWidgets;
				const ContentManager::AssetFileList widgetFiles = ctx.contentManager
					? ctx.contentManager->assetFiles(HE::AssetType::Widget) : nullptr;
				const auto& widgets = widgetFiles ? *widgetFiles : kNoWidgets;
				// Two lists, not one. The engine's own components arrive under
				// the "Engine/" prefix and would otherwise sit in the middle of
				// the project's own widgets in alphabetical order — where an
				// author cannot tell "something I made" from "something that
				// came with the engine", which is the only distinction that
				// matters when you are looking for a form row.
				auto isEngine = [](const std::string& p)
				{ return p.rfind("Engine/", 0) == 0; };
				// The engine's game blocks (widget_gen writes them there).
				auto isGameBlock = [](const std::string& p)
				{ return p.rfind("Engine/Widgets/Game/", 0) == 0; };

				auto drawOne = [&](const ContentManager::AssetFileEntry& a)
				{
					ImGui::PushID(a.path.c_str());
					const bool clicked = ImGui::Button(a.label.c_str(), ImVec2(-1.0f, 0));
					if (ImGui::BeginDragDropSource())
					{
						// The path travels with the payload (including its
						// terminator) — the drop sites turn it into a WidgetRef.
						ImGui::SetDragDropPayload("HE_UIWIDGET_REF", a.path.c_str(),
						                          a.path.size() + 1);
						ImGui::TextUnformatted(a.label.c_str());
						ImGui::EndDragDropSource();
					}
					// What the widget says about ITSELF, when it says anything.
					// A name is not a description, and the twelve shipped
					// components are exactly the case where the difference
					// decides whether somebody has to place one to find out
					// what it does.
					if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
					{
						const HE::UIWidgetTree* t = embeddedTreeFor(ctx, a.path);
						if (t && !t->description.empty())
							ImGui::SetTooltip("%s\n\n%s", t->description.c_str(),
							                  a.path.c_str());
						else
							ImGui::SetTooltip("%s\nEmbedded as a WidgetRef: authored once,\n"
							                  "used here.", a.path.c_str());
					}
					if (clicked)
					{
						int parent = 0;
						if (const UIElement* selN = st.tree.find(st.selected))
							parent = selN->acceptsChildren() ? selN->id : selN->parentId;
						st.selected = addWidgetRefAt(st, ctx,a.path, parent, nullptr);
						commitEdit(st, ctx);
					}
					ImGui::PopID();
				};

				int own = 0;
				for (const auto& a : widgets)
					if (a.path != st.relPath && !isEngine(a.path)) ++own;

				ImGui::Spacing();
				ImGui::TextDisabled("User Defined");
				ImGui::Separator();
				if (own == 0) ImGui::TextDisabled("(no other widgets yet)");
				for (const auto& a : widgets)
					if (a.path != st.relPath && !isEngine(a.path)) drawOne(a);

				// ── Components ───────────────────────────────────────────────
				// What ships with the engine (docs/he-apps-plan.md D2). Copyable
				// and editable like anything else under Engine/: a project that
				// wants a different form row saves over it and gets its own.
				//
				// Application projects only: the shipped components are an
				// application's vocabulary (title bar, form rows, status bar),
				// and a game's widget has no use for them. They stay on disk and
				// in the Content Browser; only the palette stops offering them.
				// A game gets the other half: health bar, dialogue box, pause
				// menu, settings page, inventory.
				const bool app = ctx.projectManager && ctx.projectManager->currentProject().appProject;
				ImGui::Spacing();
				ImGui::TextDisabled(app ? "Components" : "Game Blocks");
				ImGui::Separator();
				// The example looks are whole screens to open and copy from,
				// not something to embed: neither kind of project is offered them.
				for (const auto& a : widgets)
					if (a.path != st.relPath && isEngine(a.path) && isGameBlock(a.path) != app &&
					    a.path.rfind("Engine/Widgets/Examples/", 0) != 0) drawOne(a);
			}
			ImGui::EndChild();

			ImGui::TextDisabled("Hierarchy");
			// The drop zones are the one thing in this panel that cannot explain
			// itself by being hovered: a zone is a third of a row, it has no
			// label, and reading a tooltip while holding a drag is not a thing
			// anybody does. So the heading carries it.
			EditorWidgets::helpMarker("ui.hierarchy-drop");
			ImGui::Separator();
			// Find an element by name or type. While something is typed the
			// tree is a flat list of the hits (no drag and drop: a list of hits
			// has no "between").
			ImGui::SetNextItemWidth(-1.0f);
			ImGui::InputTextWithHint("##uihierarchysearch", "Search widgets", &st.hierarchyFilter);
			EditorWidgets::helpForKey("ui.hierarchy-search");
			pruneDesignFlags(st);
			ImGui::BeginChild("##uiw_tree", ImVec2(0.0f, 0.0f));

			// Canvas root: select-none target + reparent-to-root drop target.
			HE::Ed::Help::Scope helpScope("UI Hierarchy");
			const bool rootSel = st.selected == 0;
			if (EditorWidgets::selectable("Canvas##uiwroot", rootSel)) st.selected = 0;
			if (ImGui::BeginDragDropTarget())
			{
				if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_NODE"))
				{
					// The Canvas row is the whole root, not a place in it: onto
					// it means "out of every container, at the end". Dropping
					// BETWEEN two roots is what the roots' own rows are for.
					const int dragged = *static_cast<const int*>(p->Data);
					if (HE::uiMoveElementKeepingRect(st.tree, dragged, 0, 0)) commitEdit(st, ctx);
				}
				if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_NEW"))
				{
					const int t = *static_cast<const int*>(p->Data);
					st.selected = addElementAt(st, static_cast<UIWidgetType>(t), 0, nullptr);
					commitEdit(st, ctx);
				}
				if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_UIWIDGET_REF"))
				{
					st.selected = addWidgetRefAt(st, ctx,static_cast<const char*>(p->Data), 0, nullptr);
					commitEdit(st, ctx);
				}
				ImGui::EndDragDropTarget();
			}

			bool structureEdit = false;
			if (!st.hierarchyFilter.empty())
			{
				std::string needle = st.hierarchyFilter;
				for (char& ch : needle) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				// Ids first: a menu on one row may change the tree under the loop.
				std::vector<int> hits;
				for (const auto& ep : st.tree.elements)
					if (ep && hierarchyMatches(*ep, needle)) hits.push_back(ep->id);
				s_hierarchyRowsDrawn = 0;
				for (int id : hits)
				{
					const UIElement* e = st.tree.find(id);
					if (!e) continue;
					++s_hierarchyRowsDrawn;
					ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen |
					                           ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap;
					if (isSelected(st, id)) flags |= ImGuiTreeNodeFlags_Selected;
					ImGui::TreeNodeEx(hierarchyLabel(*e), flags);
					const bool rowHot = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
					const ImVec2 rowMin = ImGui::GetItemRectMin(), rowMax = ImGui::GetItemRectMax();
					if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
					{
						if (ImGui::GetIO().KeyShift) selectToggle(st, id);
						else                         selectOnly(st, id);
					}
					char ctxId[24];
					std::snprintf(ctxId, sizeof(ctxId), "##hctx%d", id);
					if (ImGui::BeginPopupContextItem(ctxId))
					{
						if (!isSelected(st, id)) selectOnly(st, id);
						drawElementMenu(st, structureEdit);
						ImGui::EndPopup();
					}
					drawHierarchyRowIcons(st, id, rowMin, rowMax, rowHot);
				}
				if (hits.empty()) ImGui::TextDisabled("No widget matches.");
			}
			else
			{
				static HierarchyIndex s_index;
				s_index.rebuild(st.tree);
				HierarchyClip clip;
				const ImVec2 winPos = ImGui::GetWindowPos();
				clip.top    = winPos.y;
				clip.bottom = winPos.y + ImGui::GetWindowHeight();
				clip.step   = s_hierarchyClipping && !ImGui::GetDragDropPayload()
				            ? s_hierarchyRowStep : 0.0f;
				s_hierarchyRowsDrawn = 0;
				for (int rootId : s_index.of(0))
					drawHierarchyNode(st, ctx, rootId, s_index, clip, structureEdit);
				clip.flush();
			}
			if (structureEdit) commitEdit(st, ctx);
			ImGui::EndChild();
		}
		ImGui::EndChild();
		ImGui::EndDisabled();

		ImGui::SameLine(0.0f, 0.0f);
		if (PanelSize::handle("##uiw_split_left", true, PanelSize::leftW, +1.0f,
		                      PanelSize::kLeftMin, sideRoom - rightW, PanelSize::kLeftDef))
			layoutChanged = true;
		leftW = PanelSize::leftW = std::clamp(PanelSize::leftW, PanelSize::kLeftMin,
			std::max(PanelSize::kLeftMin, sideRoom - rightW));
		ImGui::SameLine(0.0f, 0.0f);

		// The middle column is the canvas with the TIMELINE under it, the way
		// every animation editor is laid out: what you are looking at above,
		// when it happens below.
		const float midW = std::max(PanelSize::kCanvasMin,
			totalW - leftW - rightW - 2.0f * PanelSize::kSplit - 1.0f);
		ImGui::BeginChild("##uiw_mid", ImVec2(midW, 0));
		{
			const float spacingY = ImGui::GetStyle().ItemSpacing.y;
			const float availY   = ImGui::GetContentRegionAvail().y;
			const float maxTimeline = availY - PanelSize::kCanvasMin - PanelSize::kSplit - 2.0f * spacingY;
			// A widget without an animation has nothing for the strip to show:
			// it is one line (the "New" that makes the first one) and the
			// canvas has the rest. The height the user dragged is kept for the
			// day there is one.
			const bool  noClips = st.tree.animations.empty();
			const float oneLine = ImGui::GetFrameHeight() + 2.0f * ImGui::GetStyle().WindowPadding.y;
			const float timelineH = noClips ? oneLine
				: std::clamp(PanelSize::timelineH, PanelSize::kTimeMin, std::max(PanelSize::kTimeMin, maxTimeline));
			ImGui::BeginChild("##uiw_canvas",
				ImVec2(0, availY - timelineH - PanelSize::kSplit - 2.0f * spacingY),
				ImGuiChildFlags_Borders,
				ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
			drawCanvas(st, ctx, ImGui::GetContentRegionAvail());
			// The canvas's right-click menu, asked for inside drawCanvas and
			// run here: it changes the tree, and by now nothing in that
			// function holds on to it any more.
			if (st.openCanvasMenu) { ImGui::OpenPopup("##uicanvasctx"); st.openCanvasMenu = false; }
			if (ImGui::BeginPopup("##uicanvasctx"))
			{
				bool menuEdit = false;
				drawElementMenu(st, menuEdit);
				ImGui::EndPopup();
				if (menuEdit) commitEdit(st, ctx);
			}
			ImGui::EndChild();
			// The timeline's top edge: dragging it UP makes the strip taller.
			if (noClips) ImGui::Dummy(ImVec2(0.0f, PanelSize::kSplit));   // nothing to drag
			else
			{
				PanelSize::timelineH = timelineH;
				if (PanelSize::handle("##uiw_split_timeline", false, PanelSize::timelineH, -1.0f,
				                      PanelSize::kTimeMin, maxTimeline, PanelSize::kTimeDef))
					layoutChanged = true;
			}
			ImGui::BeginDisabled(tryLock);
			drawTimeline(st, ctx, noClips ? oneLine
				: std::clamp(PanelSize::timelineH, PanelSize::kTimeMin, std::max(PanelSize::kTimeMin, maxTimeline)));
			ImGui::EndDisabled();
		}
		ImGui::EndChild();

		ImGui::SameLine(0.0f, 0.0f);
		if (PanelSize::handle("##uiw_split_right", true, PanelSize::rightW, -1.0f,
		                      PanelSize::kRightMin, sideRoom - leftW, PanelSize::kRightDef))
			layoutChanged = true;
		rightW = PanelSize::rightW = std::clamp(PanelSize::rightW, PanelSize::kRightMin,
			std::max(PanelSize::kRightMin, sideRoom - leftW));
		ImGui::SameLine(0.0f, 0.0f);

		ImGui::BeginDisabled(tryLock);
		ImGui::BeginChild("##uiw_details", ImVec2(rightW, 0), ImGuiChildFlags_Borders);
		{
			// Names in a column, as in the scene's Details panel.
			EditorWidgets::Row::InlineLabels labelColumn;
			drawDetails(st, ctx);
		}
		if (st.selected != 0) drawDetailsEvents(st, ctx);
		ImGui::EndChild();
		ImGui::EndDisabled();
	}
	else
	{
		// ═══ Graph: variables + functions | node canvas | node details ═══
		ImGui::BeginChild("##uiw_gleft", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
		{
			// No wrap guard on this pane, and the reason is worth writing down
			// because the obvious reading of "230 px against long element and
			// variable names" says there should be one. Those names are drawn with
			// Selectable, and Selectable does not consult the wrap position at all:
			// it measures with CalcTextSize(wrap_width = -1) and renders through
			// RenderTextClipped, so it clips whether one is pushed or not. The one
			// line here that IS a sentence — "Drag an element onto the graph…" —
			// uses TextWrapped, which wraps itself.
			//
			// What a pushed wrap position DID reach was the trailing TextDisabled
			// after each row: the variable's type ("Struct InventoryItem") and a
			// function's "public"/"private", both placed with SameLine after a
			// name of unknown length. Whatever the name leaves over is all they
			// have to wrap in, so a long name pushed the type onto a second line — and
			// with a truly long one, ImGui's one-pixel minimum wrap width puts a
			// couple of characters per line and the row becomes a column. The type
			// is in the row's hover tooltip as well, so clipping it costs the
			// reader nothing the pane was not already offering.
			drawGraphVariables(st, ctx);
		}
		ImGui::EndChild();

		ImGui::SameLine(0.0f, 0.0f);
		if (PanelSize::handle("##uiw_gsplit_left", true, PanelSize::leftW, +1.0f,
		                      PanelSize::kLeftMin, sideRoom - rightW, PanelSize::kLeftDef))
			layoutChanged = true;
		leftW = PanelSize::leftW = std::clamp(PanelSize::leftW, PanelSize::kLeftMin,
			std::max(PanelSize::kLeftMin, sideRoom - rightW));
		ImGui::SameLine(0.0f, 0.0f);

		ImGui::BeginChild("##uiw_gcanvas",
			ImVec2(std::max(PanelSize::kCanvasMin,
			                totalW - leftW - rightW - 2.0f * PanelSize::kSplit - 1.0f), 0),
			ImGuiChildFlags_Borders,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		// The graph tabs (Event Graph + one per open function, each with its own
		// pan and zoom), then the compile result and the check itself — the canvas
		// gets its own strip, same as the HorizonCode class tab.
		namespace T = EditorToolbar;
		if (HGH::drawGraphTabs(st.graphTabs, st.graph, st.currentGraph, st.geState,
		                       "widget:" + st.relPath))
		{ st.selectedGraphNode = 0; st.selectedVar.clear(); }
		T::Bar uiBar;
		// Success fades after a few seconds; an error stays until it is fixed
		// or the next check — same reasoning as the class graph's strip.
		const bool showCompile = st.compileHas &&
			(!st.compileOk || ImGui::GetTime() - st.compileAt < 6.0);
		if (showCompile)
		{
			uiBar.group();
			// Visual cue V9 (EditorRewards.h): the written check, as in the
			// class graph's strip.
			const float stroke = st.compileOk
				? HE::Ed::Rewards::compileCheck(ImGui::GetTime() - st.compileAt) : -1.0f;
			if (stroke >= 0.0f)
			{
				const ImVec2 c = uiBar.readout([](ImDrawList*, const ImVec2&, float, ImU32) {},
				                               st.compileMsg.c_str(), T::kGood);
				const float s = uiBar.iconSize();
				HE::Ed::Rewards::drawCheckMark(c.x - s * 0.5f, c.y - s * 0.5f, s, stroke, 1.0f);
			}
			else
				uiBar.readout(st.compileOk ? T::iconCheck : T::iconWarning,
				              st.compileMsg.c_str(), st.compileOk ? T::kGood : T::kBad);
			uiBar.endGroup();
		}
		uiBar.rightGroup(uiBar.labelGroupWidth({ "Compile" }));
		const bool uiCompile = uiBar.item("##uicompile", T::iconHammer, "Compile", false, true,
			"Translate this widget\'s script to C++ the way a packaged export\n"
			"would. Errors highlight the offending node; a clean result means\n"
			"the script ships compiled (otherwise it runs interpreted).");
		uiBar.endGroup();
		if (uiCompile)
		{
			// The single-class check a packaged export would run (JSON round
			// trip, then generate); key = the content-relative asset path.
			HE::hccg::ClassSource src;
			src.key   = st.relPath.empty() ? st.name : st.relPath;
			src.label = st.name;
			HorizonCode::fromJson(HorizonCode::toJson(st.graph), src.graph);
			const HE::hccg::Result res = HE::hccg::generate({ src }, {});
			st.compileHas  = true;
			st.compileAt   = ImGui::GetTime();
			st.compileNode = 0;
			if (!res.fallbacks.empty())
			{
				st.compileOk   = false;
				st.compileMsg  = res.fallbacks[0].reason;
				st.compileNode = res.fallbacks[0].node;
				// Reward tone (EditorRewards.h): COMPILE FAILED — no moment.
				HE::Ed::Rewards::sound(ctx, HE::Ed::Rewards::Tone::CompileFailed);
				if (const HC::Node* n = st.graph.findNode(st.compileNode))
				{
					st.currentGraph      = n->subgraph;
					st.selectedGraphNode = n->id;
					st.geState.focusNode = n->id;
					st.geState.selected  = n->id;
				}
			}
			else
			{
				size_t lines = 0;
				for (const auto& f : res.files)
					lines += (size_t)std::count(f.contents.begin(), f.contents.end(), '\n');
				st.compileOk  = true;
				st.compileMsg = "Compiles clean — " + std::to_string(lines) + " lines of C++";
				// Reward moment (EditorRewards.h): COMPILED CLEAN.
				HE::Ed::Rewards::fire(ctx, HE::Ed::Rewards::Moment::CompiledClean);
				for (const auto& w : res.warnings)
					HE_LOG_WARN(Editor, "%s",
						("HorizonCode compile check: " + w).c_str());
			}
		}
		// The result itself is on the strip above; what stays here is the one
		// thing a strip cannot carry — the jump to the node that failed.
		if (st.compileHas && !st.compileOk)
		{
			{
				if (st.compileNode != 0)
				{
					HE::Ed::Help::Scope helpScope("UI Graph");
					if (EditorWidgets::smallButton("Show the node that failed"))
						if (const HC::Node* n = st.graph.findNode(st.compileNode))
						{
							st.currentGraph      = n->subgraph;
							st.selectedGraphNode = n->id;
							st.geState.focusNode = n->id;
							st.geState.selected  = n->id;
						}
				}
			}
		}
		drawGraphCanvas(st, ctx, ImGui::GetContentRegionAvail());
		ImGui::EndChild();

		ImGui::SameLine(0.0f, 0.0f);
		if (PanelSize::handle("##uiw_gsplit_right", true, PanelSize::rightW, -1.0f,
		                      PanelSize::kRightMin, sideRoom - leftW, PanelSize::kRightDef))
			layoutChanged = true;
		rightW = PanelSize::rightW = std::clamp(PanelSize::rightW, PanelSize::kRightMin,
			std::max(PanelSize::kRightMin, sideRoom - leftW));
		ImGui::SameLine(0.0f, 0.0f);

		ImGui::BeginChild("##uiw_gdetails", ImVec2(rightW, 0), ImGuiChildFlags_Borders);
		{
			// Almost everything this pane prints under its widgets is a sentence —
			// "Fires when the bound element raises this event.", "Callable from
			// scripts via widget:callFunction()." — and none of them fit in
			// 300 px. Clipped they lose their last words silently, which is worse
			// than not showing them at all.
			EditorWidgets::WrapText wrap;
			drawGraphNodeDetails(st, ctx);
		}
		ImGui::EndChild();
	}

	if (layoutChanged) PanelSize::save(ctx);

	// ── Application projects: save as you design ─────────────────────────────
	// The live preview rebuilds itself when an asset is SAVED, so an unsaved
	// change is an invisible one — and "why is nothing happening" is a bad first
	// experience of a live preview (docs/he-apps-plan.md E2).
	//
	// Held back until the mouse is up and no field is being typed into: saving on
	// every frame of a drag would rebuild the preview dozens of times across one
	// gesture, and each rebuild throws the app's state away.
	if (ctx.appLivePreview && st.dirty &&
	    !ImGui::IsAnyMouseDown() && !ImGui::IsAnyItemActive())
		saveState(st, ctx);

	ImGui::End();
}

void setHierarchyRowClipping(bool on) { s_hierarchyClipping = on; }
void setPreviewState(const std::string& assetPath, int state)
{
	if (State* st = s_states.find(assetPath)) st->previewState = std::clamp(state, 0, 4);
}
void setFocusPaths(const std::string& assetPath, bool on)
{
	if (State* st = s_states.find(assetPath)) st->showFocusPaths = on;
}
void setDesignHidden(const std::string& assetPath, int elementId, bool hidden)
{
	State* st = s_states.find(assetPath);
	if (st && (std::find(st->designHidden.begin(), st->designHidden.end(), elementId)
	           != st->designHidden.end()) != hidden)
		designToggle(st->designHidden, elementId);
}
void setDesignLocked(const std::string& assetPath, int elementId, bool locked)
{
	State* st = s_states.find(assetPath);
	if (st && (std::find(st->designLocked.begin(), st->designLocked.end(), elementId)
	           != st->designLocked.end()) != locked)
		designToggle(st->designLocked, elementId);
}
void setHierarchyFilter(const std::string& assetPath, const std::string& text)
{
	if (State* st = s_states.find(assetPath)) st->hierarchyFilter = text;
}
void setTryMode(const std::string& assetPath, bool on)
{
	if (State* st = s_states.find(assetPath)) st->tryMode = on;
}
void setPreviewSize(const std::string& assetPath, int index)
{
	if (State* st = s_states.find(assetPath)) st->previewIndex = index;
}
int addWidgetRef(AppContext& ctx, const std::string& assetPath, const std::string& widgetPath)
{
	State* st = s_states.find(assetPath);
	return st ? addWidgetRefAt(*st, ctx, widgetPath, 0, nullptr) : 0;
}
float dragSpeedFor(const HE::UIElement& e, const std::string& prop, float& lo, float& hi)
{
	return propDragSpeed(e, prop, lo, hi);
}
const HE::UIWidgetTree* tryTree(const std::string& assetPath)
{
	const State* st = s_states.find(assetPath);
	return st && st->tryRun && st->tryRun->widget != 0 ? st->tryRun->wm.tree(st->tryRun->widget) : nullptr;
}
int selectedElement(const std::string& assetPath)
{
	const State* st = s_states.find(assetPath);
	return st ? st->selected : 0;
}
int  hierarchyRowsDrawn()             { return s_hierarchyRowsDrawn; }

std::string takeOpenRequest()
{
	std::string r = std::move(g_openRequest);
	g_openRequest.clear();
	return r;
}
std::string tryStatus(const std::string& assetPath)
{
	const State* st = s_states.find(assetPath);
	return st && st->tryMode ? st->tryStatus : std::string();
}
void distancesToFrame(const HE::UIWidgetRect& in, const HE::UIWidgetRect& frame, float d[4])
{
	edgeDistances(in, frame, d);
}
float canvasZoom(const std::string& assetPath)
{
	const State* st = s_states.find(assetPath);
	return st ? st->zoom : 0.0f;
}
void setCanvasZoom(const std::string& assetPath, float zoom)
{
	if (State* st = s_states.find(assetPath)) st->zoom = zoom;
}
void setPaletteList(bool on) { PanelSize::paletteList = on; }
void keepViewsInMemory(bool on)
{
	DocView::inMemory = on;
	DocView::all.clear();
}

} // namespace UIEditorPanel
