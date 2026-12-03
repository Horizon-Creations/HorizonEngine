#pragma once
#include "EditorDragCues.h"
#include <imgui.h>
#include <array>
#include <functional>
#include <string>
#include <vector>

// ── GraphEditor ──────────────────────────────────────────────────────────────
// A shared ImGui node-graph canvas used by BOTH the material node editor and the
// HorizonCode (visual scripting) editor, so the two look and behave identically.
// The component owns the common frontend — pan/zoom, grid, node boxes, pins,
// bezier links, drag-to-connect, node move, single/multi/box selection, delete,
// the right-click add-node popup and the keyboard shortcuts — while the host
// adapts its own graph (material shader nodes vs HorizonCode code nodes)
// through the Model callbacks.
//
// Shortcuts the canvas itself owns (all gated on the cursor being over it and
// nothing consuming text input): Delete removes the selection, Space opens the
// add palette at the cursor, Ctrl/Cmd+A selects everything, Home fits the graph,
// a plain F tap frames the selection and Q straightens the selection's wires.
// Node shortcuts ("hold B, click" → Branch) are host data — see quickSpawns.
// Host-specific chrome (comments, per-node parameter widgets, previews) is drawn
// through the body/decoration hooks in the SAME canvas transform.

namespace GraphEditor {

using DragCue = HE::Ed::DragCue;

// Which container a data pin carries, as far as the CANVAS is concerned: it only
// decides which glyph is drawn. Deliberately the canvas's own enum and not
// HorizonCode's ContainerKind — this component is shared with the material,
// particle and animator graphs, none of which know HorizonCode exists. Hosts
// that do (HcGraphHost) map onto it.
enum class Container : unsigned char { None = 0, Array, Set, Map };

// One pin as the host describes it for a node this frame. `id` is the host's own
// pin index (material: per-side index; HorizonCode: unified index) — the
// component passes it back verbatim to connect()/clearPinLinks() and matches
// link endpoints by (side, id). Pins are laid out top-to-bottom per side in the
// order the host returns them.
struct Pin
{
    int         id;
    std::string label;
    ImU32       color;
    bool        input;   // left column (true) or right column (false)
    bool        isExec;  // draw as a triangle (exec flow) vs a circle (data)
    // "Is it a container at all", kept for the hosts that predate `container`
    // and still say only this (material / particle / animator pins). Widened,
    // not replaced, exactly like HorizonCode::PinDesc::isArray: a host that has
    // not learned about Set/Map still gets the array glyph rather than a scalar
    // one. containerOf() below resolves the pair.
    bool        isArray = false;
    Container   container = Container::None;
    // Map pins only: the color of the KEY type, drawn as the glyph's left
    // column (the value type keeps `color` on the right). 0 = no key color, so
    // the glyph is single-colored — which is every non-Map pin.
    ImU32       keyColor = 0;
};

// The kind a pin actually draws as. The legacy row is `isArray == true,
// container == None`, which reads as Array — this is the one place that says so.
inline Container containerOf(const Pin& p)
{
    if (p.container != Container::None) return p.container;
    return p.isArray ? Container::Array : Container::None;
}

// ── Quick spawn ("hold a key, click") ────────────────────────────────────────
// What the host is told when a bound key fires: where the node goes, plus the
// pin the user was dragging a wire off at that moment (0 = none, an ordinary
// click on empty canvas). When a pin IS supplied the host should wire the new
// node to it — the same auto-wiring its drag-off menu already does, just
// without the menu.
struct QuickSpawnCtx
{
    ImVec2 pos;                // graph-space drop point
    int    linkNode  = 0;      // node the in-flight link drag started from
    int    linkPin   = 0;      // …and its pin
    bool   linkInput = false;  // that pin is an INPUT (so the new node feeds it)
};

struct QuickSpawn
{
    ImGuiKey key;
    // Create (and, given a pin, wire) the node. Returns the new node id — or 0
    // when the host opened a popup of its own instead, in which case nothing is
    // selected and no undo point is taken here.
    std::function<int(const QuickSpawnCtx&)> spawn;
    // Fires only while Shift is held; an entry without it only while it is not.
    bool shift = false;
    // May end an in-flight link drag. False for popup entries: the drag would
    // have to survive until the user picks something, which it cannot.
    bool wireable = true;
};

// Persistent per-graph canvas state. The host owns one and passes it each frame;
// the component reads and mutates it (pan/zoom/selection/drag).
struct State
{
    ImVec2 pan  = ImVec2(40.0f, 40.0f);
    float  zoom = 1.0f;

    // Where this graph was last looked at is remembered under this key (GraphViewStore.h):
    // set by the host before draw() — an asset-unique string — and left empty for a
    // canvas that should not remember (a throwaway preview). The first draw adopts
    // the stored view; every later one records the current one.
    std::string viewKey;
    bool        viewRestored = false;

    int              selected = 0;   // primary selection (0 = none)
    std::vector<int> selection;      // all selected ids (multi-select)

    // Set by the host to recenter on a node next frame (e.g. selected from a
    // side panel); consumed by the component.
    int  focusNode = 0;
    // Host sets this before draw() to skip canvas mouse interaction for one
    // frame (e.g. while it is dragging a comment box). Drawing still happens.
    bool suppressInteraction = false;
    // Host-owned chrome state that has to live as long as the canvas does: the
    // comment box whose title is being typed (0 = none). Here rather than on
    // the host's model because the model is rebuilt every frame and the host
    // side that draws the boxes (HcGraphHost) has no state of its own.
    int  editingComment = 0;

    // ── Internal interaction state (component-owned) ──
    int    dragNode = 0;             // node being moved (0 = none)
    ImVec2 dragStartMouse;
    ImVec2 dragStartPos;             // graph-space
    bool   dragMoved = false;
    // Pressed a node that was ALREADY part of the multi-selection (no shift): the
    // whole group drags; a click with no drag collapses to just this node on
    // release. 0 = the press started a fresh single selection.
    int    selectClickNode = 0;
    // Draw order on top of the graph's own: ids that have been touched, oldest
    // first, drawn AFTER everyone else. Grabbing a node has to bring it to the
    // front — dragging one along BEHIND its neighbours looks like the canvas is
    // fighting you, and it is the one moment where the reader's attention is on
    // exactly this node.
    //
    // Ids only, resolved against what the graph is showing every frame: the same
    // small integer means a different node in another sub-graph, the same trap
    // the selection above had to be taught about.
    std::vector<int> raised;
    int    linkSrcNode = 0, linkSrcPin = 0;
    bool   linkSrcInput = false;
    bool   linkGrab = false;         // this drag detached an existing link (removal)
    bool   boxSel = false;
    ImVec2 boxStart;                 // screen-space
    ImVec2 addMenuGraphPos;          // graph-space drop point for the add popup
    int    ctxNode = 0;              // node whose right-click context menu is open
    // Hover-tooltip bookkeeping: node under the cursor last frame + how long
    // the cursor has rested on it (the tooltip shows after a short delay).
    int    hoverNode = 0;
    float  hoverTime = 0.0f;
    // Source pin of a link drag that was released on empty canvas (opens the
    // filtered drag-off menu next frame).
    int    dragOffNode = 0, dragOffPin = 0;
    bool   dragOffInput = false;
    // F is bound twice on purpose (F+click drops a For Each, a plain F tap
    // frames the selection): this remembers whether the current F press already
    // spawned something, so the release only frames when it did not.
    bool   fSpawned = false;
    // A right/middle drag that began on the canvas is panning. Latched here
    // rather than read from the canvas button's active state, because that goes
    // dead when the tab renders disabled — which is exactly when someone is
    // reading a graph a peer holds, and reading one still means moving around
    // it. See the pan block in draw().
    bool   panning = false;
    // Drag cue edges (Model::onDragCue): the pin the wire in hand is over
    // (node 0 = none), the drag-off menu a drop opened (Drop/Cancel when it
    // ends), and a payload of ours being dragged / over the canvas
    // (0 none, 1 accepted type, 2 foreign type) / delivered.
    int    cueNode = 0, cuePin = 0;
    bool   cueInput = false;
    bool   cueMenu = false;
    bool   cuePayload = false;
    int    cuePayloadOver = 0;
    bool   cuePayloadDropped = false;

    // ── Set by draw(), read by the host ──
    // The document changed THIS FRAME in the middle of a gesture — a node drag
    // that is moving something but whose button is still down. Deliberately not
    // reported through draw()'s return value: hosts push an undo snapshot on
    // that, and one snapshot per drag is right where one per frame is not.
    //
    // Hosts should fold this into their dirty flag. It is unsaved work either
    // way, and for a collaborated graph it is what makes a peer see the node
    // move as it moves instead of jumping when the mouse comes up.
    bool   liveEdit = false;
};

// The host bridges its graph to the canvas through these callbacks. Required
// ones are marked; the rest are optional (leave empty to disable that feature).
struct Model
{
    // ── Required ──
    std::function<std::vector<int>()>         nodeIds;      // all node ids
    std::function<void(int id, float& x, float& y)> getPos; // graph-space position
    std::function<void(int id, float x, float y)>   setPos;
    std::function<std::string(int id)>        title;        // header text
    std::function<ImU32(int id)>              headerColor;
    std::function<std::vector<Pin>(int id)>   pins;
    // Links as (srcNode, srcPin, dstNode, dstPin); src is an OUTPUT pin, dst an INPUT.
    std::function<std::vector<std::array<int, 4>>()> links;
    // Connect an output→input pin (already oriented by the component). The host
    // validates types and returns whether it connected.
    std::function<bool(int outNode, int outPin, int inNode, int inPin)> connect;

    // ── Optional ──
    // A node's family mark (HorizonCode Design B, Thema 360): a stripe of this
    // colour down the left edge of the header (0 = none) and a short tag at its
    // right end ("RND", "PHY"). Both say where the node comes from without a
    // second node or a coloured header that would clash with the header colours'
    // own meaning (events red, functions purple).
    std::function<ImU32(int id)>       headerStripe;
    std::function<std::string(int id)> headerTag;
    std::function<void(int node, int pin, bool input)> clearPinLinks; // Alt+click a pin
    std::function<void(int id)>  removeNode;                          // Delete
    // Draw the host's own add-node menu items (called inside a BeginPopup). The
    // graph-space drop point is in state.addMenuGraphPos. Return the new node id
    // (for auto-select), or 0.
    std::function<int()>         drawAddMenu;
    // Extra body height (graph units) to reserve under the pins for on-node
    // widgets, and the callback that draws them. bodyMin/Max are screen px.
    std::function<float(int id)> nodeBodyHeight;
    std::function<void(int id, ImVec2 bodyMin, ImVec2 bodyMax, float zoom)> drawNodeBody;
    // Inline default editors on UNCONNECTED data-input pins (simple types): the
    // component places a small widget next to the pin label and calls the draw
    // callback inside it (font already scaled to the zoom). Wired pins never
    // show one. `pinHasInlineEditor` decides per (node, pin).
    std::function<bool(int node, int pin)> pinHasInlineEditor;
    std::function<void(int node, int pin)> drawPinInlineEditor;
    // How much room that editor needs, in GRAPH units (unset, or 0, = the
    // default). The slot is clipped to this and the node grows to hold it, so a
    // control that is wider than a number box — a dropdown, which has to show a
    // name AND its arrow — asks for the room instead of being cut off in a slot
    // sized for "1.0". It works the other way too: a checkbox asks for its own
    // square, so a node is not widened by a number-box slot it does not use.
    std::function<float(int node, int pin)> pinInlineEditorWidth;
    // Decorations drawn behind / in front of the nodes in the canvas transform
    // (comments, preview halos). origin/pan/zoom map graph→screen:
    // screen = origin + pan + graph*zoom.
    std::function<void(ImDrawList*, ImVec2 origin, ImVec2 pan, float zoom)> drawBehind;
    std::function<void(ImDrawList*, ImVec2 origin, ImVec2 pan, float zoom)> drawFront;
    // Runs BEFORE node interaction (host-owned chrome such as comment boxes).
    // `hovered` = the canvas is hovered this frame; return true to consume the
    // mouse so the component skips its own node/selection/pan handling.
    std::function<bool(ImVec2 origin, ImVec2 pan, float zoom, bool hovered)> interactBehind;
    // Optional per-node outline color (0 = none): drawn as a thick halo around
    // the node box, over the normal border. Used for error/status markers
    // (e.g. a HorizonCode compile error anchored to a node).
    std::function<ImU32(int nodeId)> nodeOutline;
    // Hover documentation: called inside a tooltip after the cursor has rested
    // on a node for a moment, to draw what the node does and what its pins are.
    // The component decides WHEN (and wraps the prose); the host decides what it
    // looks like — which is what lets the pin list use the same coloured glyphs
    // this canvas draws the pins with, instead of a string approximating them.
    std::function<void(int nodeId)> drawNodeTooltip;
    // Right-click on a node opens a popup; the host draws its items here.
    std::function<void(int nodeId)> drawNodeContextMenu;
    // Double-click on a node (e.g. open a referenced function).
    std::function<void(int nodeId)> onNodeDoubleClick;
    // Double-click on a WIRE over empty canvas: the host gets the link's four
    // endpoints and the graph-space point, and typically splices a reroute in
    // there. Unset = a double-click on a wire is a double-click on the canvas.
    std::function<void(int srcNode, int srcPin, int dstNode, int dstPin, ImVec2 graphPos)>
        onLinkDoubleClick;
    // Which nodes are REROUTES — a knot in a wire with one pin per side. Drawn
    // as a dot of the pin's colour instead of a box (kRerouteW square, no title,
    // pins on its left and right edge), with a tighter pin hit circle so the
    // middle of the dot still moves it. Unset = no node is one.
    std::function<bool(int nodeId)> nodeIsReroute;
    // A link dragged off (srcNode, srcPin) and released on EMPTY canvas: the host
    // shows a menu filtered to nodes compatible with that pin, creates one, and
    // connects it. srcInput = the source pin is an input (so the new node feeds
    // it). Returns the new node id (auto-selected), or 0. When unset, an empty
    // drag just cancels.
    std::function<int(int srcNode, int srcPin, bool srcInput, ImVec2 graphPos)> drawPinDragMenu;

    // "Hold a key and click empty canvas" node shortcuts (and the same keys
    // during a link drag, which spawn pre-wired). Empty = no shortcuts. The
    // component only decides WHEN one fires and with what context; which node a
    // key stands for, and how it is wired, stays with the host.
    std::vector<QuickSpawn> quickSpawns;

    // Accept ImGui drag-drop payloads dropped onto the canvas (e.g. an element or
    // a variable). The component makes the canvas a drop target for each listed
    // payload type and calls `onDrop` with the matched type + data + graph point.
    std::vector<const char*> dropPayloads;
    std::function<void(const char* type, const void* data, ImVec2 graphPos)> onDrop;

    // Drag and drop cues (EditorDragCues.h): told about pickup, entering a pin
    // or the canvas with something it would / would not take, drop and cancel —
    // once per event, never per frame. Purely observing: what the drag does is
    // the same with or without it. Unset = silent and free.
    std::function<void(DragCue)> onDragCue;
    // Would connect(outNode, outPin, inNode, inPin) succeed? Asked only when
    // the wire in hand enters a pin (for onDragCue), never per frame, and must
    // not change the graph. Unset = any output↔input pair on another node counts.
    std::function<bool(int outNode, int outPin, int inNode, int inPin)> canConnect;

    // Operator symbol for a compact pure node ("+", ">", "AND"): the node then
    // drops its title strip and pin labels and draws the symbol large in its
    // middle, the way Blueprint draws math nodes. Empty (or unset) = the node
    // keeps its title. Only asked for nodes that are compact anyway.
    std::function<std::string(int nodeId)> compactTitle;

    // Feature flags.
    bool multiSelect = false;
    // Render exec-less, body-less nodes (pure getters / literals) as compact
    // chips (no header bar, fit-to-content width). Off by default so data-flow
    // graphs like the material editor keep their normal framed nodes.
    bool compactPureNodes = false;
};

// Draw the canvas + handle interaction inside the current window, filling
// `size`. `id` scopes ImGui ids + popups. Returns true when the host graph was
// mutated this frame (the host should snapshot/commit for undo).
bool draw(const char* id, const Model& model, State& state, const ImVec2& size);

// A node's layout in GRAPH units, exactly as draw() lays it out (width fits the
// content; see measureNode in GraphEditor.cpp). For hosts that draw something
// around a node — a preview halo — and for tests, instead of re-deriving it.
struct NodeLayout
{
    ImVec2 size;            // the box
    float  editorX = 0.0f;  // inline-editor column from the left edge (0 = none)
};
NodeLayout nodeLayout(const Model& model, int nodeId);
// Centre of a pin, from the node's top-left, in graph units.
ImVec2 pinGraphOffset(const Model& model, int nodeId, int pinId, bool input);

// Shared visual constants (exposed so hosts can align their side panels / body
// widgets to the same metrics). kNodeW is no longer every node's width, only
// the width a node with an on-node body never goes below.
constexpr float kNodeW  = 176.0f;
constexpr float kTitleH = 24.0f;
constexpr float kRowH   = 20.0f;
constexpr float kPinR   = 5.0f;
// A reroute's box: square, with the dot in the middle and its two pins on the
// left and right edge. Wide enough that the middle third is a grab handle
// between the two pin hit circles (see pinAt), small enough to read as a knot.
constexpr float kRerouteW = 22.0f;
// The slot an inline pin editor gets when the host asks for nothing else. Wide
// enough for a number or a checkbox, which is what it was invented for.
constexpr float kPinEditorW = 58.0f;

// ── Hit geometry ─────────────────────────────────────────────────────────────
// What the mouse has to hit is deliberately BIGGER than what the eye sees. A
// pin is a 5 px dot sitting exactly ON the node's edge, so aiming at one is
// aiming at a 10 px target that is half outside the box — and the input pins,
// which is where a wire ends up, are the ones a cursor arrives at from the
// empty side. The visible radius stays kPinR; the hit radius is this, and
// overlapping hit circles are resolved by NEAREST CENTRE (see pinAt), which is
// what keeps a fatter target from stealing its neighbour's clicks.
//
// The screen-space floor matters at low zoom: rows are kRowH * zoom apart, so
// at zoom 0.3 the whole node is 6 px tall per row and a radius that shrank with
// it would be unhittable. Overlap there is expected and correct — the nearest
// centre still picks the pin the user aimed at.
float pinHitRadius(float zoom);

// Grow applied to a node's rectangle for hover/click tests. The frame is drawn
// at 1 px and clicking exactly ON the border used to fall through to the canvas
// (deselect, or the start of a box-select), which reads as "the click missed".
constexpr float kNodeHitPad = 3.0f;

// Standard category → header color and pin-type → color helpers, so both
// editors share one palette. Hosts map their own categories/types onto these.
ImU32 categoryColor(const char* category);

// Scale embedded ImGui widgets to the canvas zoom. Font scale alone is not
// enough — FramePadding/spacing/grab are in pixels and would keep full size,
// making the widgets overflow the shrunken node box; scale those too so a
// node's widgets track its box. Every node-graph host (material, HorizonCode,
// particle, animator state machine) draws its on-node widgets inside this pair.
//
// Inside a node BODY, draw() has already pushed a zoom-scaled style, and a
// host's pushWidgetScale there used to scale that again: paddings went with
// zoom², so a body at 0.6 was cramped and at 1.5 its widgets overflowed. The
// nesting count makes a call inside a body a no-op.
inline int& widgetScaleNesting() { static int n = 0; return n; }
inline void pushWidgetScale(float z)
{
    if (widgetScaleNesting()++ > 0) return;
    const ImGuiStyle& s = ImGui::GetStyle();
    const ImVec2 fp = s.FramePadding, is = s.ItemSpacing, iis = s.ItemInnerSpacing;
    const float  fr = s.FrameRounding, gm = s.GrabMinSize;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,     ImVec2(fp.x * z, fp.y * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,      ImVec2(is.x * z, is.y * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(iis.x * z, iis.y * z));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,    fr * z);
    ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize,      gm * z);
    ImGui::SetWindowFontScale(z);
}
inline void popWidgetScale()
{
    if (--widgetScaleNesting() > 0) return;
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleVar(5);
}

} // namespace GraphEditor
