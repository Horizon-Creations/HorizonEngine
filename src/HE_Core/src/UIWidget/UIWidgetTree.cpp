#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/UILayoutScope.h>
#include <Diagnostics/Logger.h>
#include <cstdint>
#include <GraphCommon/GraphJson.h>
#include <GraphCommon/GraphModel.h>
#include <UIWidget/UIElements.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

namespace HE {

// ── The layout scope's hooks (see UILayoutScope.h) ───────────────────────────
// Declared up here because find() and every layout walk below ask them; the
// scope itself is defined after the layout, next to the GridSolved it caches.
namespace
{
    // What the value memo holds for one element. `have` says which of the
    // fields are filled in; an unfilled one is computed the old way and then
    // written here.
    struct LayoutMemo
    {
        enum : uint8_t { kRect = 1, kUnbounded = 2, kScale = 4,
                         kVisible = 8, kEnabled = 16, kOpacity = 32,
                         kChildClip = 64, kChainRot = 128 };
        uint32_t     gen = 0;     // the scope generation `have` belongs to
        uint8_t      have = 0;
        bool         visible = false, enabled = false;
        // Whether this element and everything above clip its CHILDREN (the
        // edges are in the scope's clipEdges, which only a clip question
        // allocates), and whether it or anything above it rotates. Bits in
        // the padding byte: the memo is reset per element per frame, and a
        // bigger entry measurably slowed auto-size down.
        enum : uint8_t { kBitClip = 1, kBitRot = 2 };
        uint8_t      bits = 0;
        float        opacity = 1.0f, scaleX = 1.0f, scaleY = 1.0f;
        UIWidgetRect rect{}, unbounded{};
    };
    static_assert(sizeof(LayoutMemo) <= 52, "kept small: reset per element per frame");

    // The element with this id from the active scope's table, or null when no
    // scope is active for `tree` or the table does not know the id — the caller
    // then falls back to the walk, so a table that missed something is slow,
    // never wrong.
    const UIElement* scopedFind(const UIWidgetTree& tree, int id);
    // The children of `parentId` in tree order, from the active scope. False =
    // no scope; walk the tree.
    bool scopedChildren(const UIWidgetTree& tree, int parentId,
                        const UIElement* const*& outKids, int& outCount);
    // True with the answer when a scope knows `childId`'s place under `parentId`.
    bool scopedChildIndex(const UIWidgetTree& tree, int parentId, int childId, int& out);
    bool scopedChildCount(const UIWidgetTree& tree, int parentId, int& out);
    // The memo slot of `e`, or null when values are not being memoized for this
    // tree — or not on this canvas, when `canvasMatters` (rects and unit scales
    // are in canvas units; visibility, enabled state and opacity are not).
    LayoutMemo* memoFor(const UIWidgetTree& tree, const UIElement& e,
                        const UIWidgetCanvas* canvas, bool canvasMatters);
    // The same split in two, for a loop over many siblings: the scope (null =
    // no memo on this canvas) once, then each element's slot from it.
    UILayoutScope::Impl* memoScope(const UIWidgetTree& tree, const UIWidgetCanvas* canvas);
    LayoutMemo* memoIn(UILayoutScope::Impl& s, const UIElement& e);

    // The walks behind the memoized public answers, unchanged.
    float uiElementEffectiveOpacityWalk(const UIWidgetTree& tree, const UIElement& e);
    bool  uiElementEffectiveEnabledWalk(const UIWidgetTree& tree, const UIElement& e);

    template <class F>
    void forEachChild(const UIWidgetTree& tree, int parentId, F&& f)
    {
        const UIElement* const* kids = nullptr;
        int n = 0;
        if (scopedChildren(tree, parentId, kids, n))
        {
            for (int i = 0; i < n; ++i) f(*kids[i]);
            return;
        }
        for (const auto& sp : tree.elements)
            if (sp && sp->parentId == parentId) f(*sp);
    }
}

// A widget tree is a parent-id TREE, not a link graph: it shares find/add id
// handling with the node graphs (GraphModel.h) but has no links, hence no
// connect/disconnect and a removeSubtree instead of removeNode.
UIElement* UIWidgetTree::find(int id)
{
    // The scope's table holds const pointers because the scope only reads; the
    // elements themselves are this tree's own, so handing one back mutable is
    // exactly what the walk below would do.
    if (const UIElement* e = scopedFind(*this, id)) return const_cast<UIElement*>(e);
    return HE::graph::findNodeById(elements, id);
}
const UIElement* UIWidgetTree::find(int id) const
{
    if (const UIElement* e = scopedFind(*this, id)) return e;
    return HE::graph::findNodeById(elements, id);
}

std::vector<int> UIWidgetTree::childrenOf(int parentId) const
{
    std::vector<int> out;
    forEachChild(*this, parentId, [&](const UIElement& e){ out.push_back(e.id); });
    return out;
}

bool UIWidgetTree::isDescendantOf(int id, int ancestorId) const
{
    int cur = id;
    for (size_t guard = 0; guard <= elements.size(); ++guard)
    {
        if (cur == ancestorId) return true;
        const UIElement* n = find(cur);
        if (!n) return false;
        cur = n->parentId;
        if (cur == 0) return ancestorId == 0;
    }
    return false;
}

void UIWidgetTree::removeSubtree(int id)
{
    std::vector<int> doomed{ id };
    for (size_t i = 0; i < doomed.size(); ++i)
        for (int c : childrenOf(doomed[i]))
            doomed.push_back(c);
    elements.erase(std::remove_if(elements.begin(), elements.end(),
        [&](const std::unique_ptr<UIElement>& e){
            return std::find(doomed.begin(), doomed.end(), e->id) != doomed.end();
        }), elements.end());
}

int UIWidgetTree::add(std::unique_ptr<UIElement> e)
{
    return HE::graph::appendNode(elements, nextId, std::move(e));
}

int UIWidgetTree::add(UIWidgetType type)
{
    auto e = makeUIElement(type);
    e->name = e->typeName();
    return add(std::move(e));
}

// ── Moving an element ────────────────────────────────────────────────────────

namespace
{
    // Two containers hold a child INDEX rather than a child: a Tab Box knows
    // which page shows as a number, an Accordion knows which sections are open
    // as a bitmask over numbers. Reorder underneath them and those numbers go
    // on pointing at the same PLACE while the children have moved — the shown
    // page jumps, the open sections wander.
    //
    // So: read what those numbers MEAN before the move (which element is the
    // active page, which elements are the open sections) and write them back
    // from the new indices afterwards. Nothing to do for a Splitter, whose
    // panes are the indices themselves — swapping its two children is exactly
    // the wanted effect, not a thing to undo.
    struct ChildIndexState
    {
        int              activeTabId  = 0;   // element id of the shown page
        int              activeTabIdx = 0;   // …and where it sat, for the clamp
        std::vector<int> openSectionIds;     // element ids of the open sections
    };

    ChildIndexState captureChildIndexState(const UIWidgetTree& tree, int parentId)
    {
        ChildIndexState s;
        const UIElement* p = parentId == 0 ? nullptr : tree.find(parentId);
        if (!p) return s;
        const std::vector<int> kids = tree.childrenOf(parentId);
        const int count = static_cast<int>(kids.size());
        if (const auto* tb = uiCast<UITabBox>(p))
        {
            // The same clamp hidesChild uses, so "which page is showing" here
            // means what the user is actually looking at.
            const int active = (tb->activeTab >= 0 && tb->activeTab < count) ? tb->activeTab : 0;
            s.activeTabIdx = active;
            if (active < count) s.activeTabId = kids[static_cast<std::size_t>(active)];
        }
        else if (const auto* ac = uiCast<UIAccordion>(p))
        {
            const uint32_t m = ac->effectiveMask(count);
            for (int i = 0; i < count && i < UIAccordion::kMaxSections; ++i)
                if (m & (1u << static_cast<unsigned>(i)))
                    s.openSectionIds.push_back(kids[static_cast<std::size_t>(i)]);
        }
        return s;
    }

    void applyChildIndexState(UIWidgetTree& tree, int parentId, const ChildIndexState& s)
    {
        UIElement* p = parentId == 0 ? nullptr : tree.find(parentId);
        if (!p) return;
        if (auto* tb = uiCast<UITabBox>(p))
        {
            const int idx = s.activeTabId ? uiChildIndexOf(tree, parentId, s.activeTabId) : -1;
            if (idx >= 0) { tb->activeTab = idx; return; }
            // The page that was showing left the box. hidesChild would fall
            // back to page 0 on its own, but a silent jump to the front is
            // worse than staying as near as possible to where one was.
            const int count = uiChildCountOf(tree, parentId);
            tb->activeTab = count > 0 ? std::min(s.activeTabIdx, count - 1) : 0;
        }
        else if (auto* ac = uiCast<UIAccordion>(p))
        {
            uint32_t m = 0u;
            for (int openId : s.openSectionIds)
            {
                const int idx = uiChildIndexOf(tree, parentId, openId);
                if (idx >= 0 && idx < UIAccordion::kMaxSections)
                    m |= 1u << static_cast<unsigned>(idx);
            }
            // A section dragged IN gets no bit, i.e. arrives closed. Opening it
            // is one click; a body that unfolds itself on a drop is a jump.
            ac->expanded = static_cast<int>(m);
        }
    }
}

bool UIWidgetTree::canMoveElement(int id, int newParentId) const
{
    if (id == 0 || !find(id)) return false;
    if (newParentId == 0) return true;          // the canvas always takes children
    const UIElement* p = find(newParentId);
    // Any element may hold children (UIElement::refusesChildren): which ones a
    // drop nests into BY DEFAULT is the designer's acceptsChildren question.
    if (!p || p->refusesChildren()) return false;
    // No element inside itself or inside its own subtree. isDescendantOf counts
    // an element as its own ancestor, so this covers "dropped onto itself" too.
    return !isDescendantOf(newParentId, id);
}

bool UIWidgetTree::moveElement(int id, int newParentId, int beforeSiblingId)
{
    if (!canMoveElement(id, newParentId)) return false;

    UIElement* moved = find(id);
    const int oldParentId = moved->parentId;

    // Read before the order changes under them; see ChildIndexState.
    const ChildIndexState oldState = captureChildIndexState(*this, oldParentId);
    const ChildIndexState newState = newParentId == oldParentId
                                   ? oldState : captureChildIndexState(*this, newParentId);

    // A marker pointing at a place that is not there any more means the end,
    // not a refusal — see the header.
    if (beforeSiblingId == id) beforeSiblingId = 0;
    if (beforeSiblingId != 0)
    {
        const UIElement* sib = find(beforeSiblingId);
        if (!sib || sib->parentId != newParentId) beforeSiblingId = 0;
    }

    auto byId = [](int wanted) {
        return [wanted](const std::unique_ptr<UIElement>& e){ return e && e->id == wanted; };
    };
    auto it = std::find_if(elements.begin(), elements.end(), byId(id));
    if (it == elements.end()) return false;     // canMoveElement already said otherwise
    std::unique_ptr<UIElement> owned = std::move(*it);
    elements.erase(it);
    owned->parentId = newParentId;

    // The insertion point is looked up AFTER the erase, which is the whole
    // reason this takes a sibling id: the index of anything past the old slot
    // has just changed by one.
    auto at = beforeSiblingId == 0
            ? elements.end()
            : std::find_if(elements.begin(), elements.end(), byId(beforeSiblingId));
    if (at == elements.end()) elements.push_back(std::move(owned));
    else                      elements.insert(at, std::move(owned));

    applyChildIndexState(*this, oldParentId, oldState);
    if (newParentId != oldParentId) applyChildIndexState(*this, newParentId, newState);
    return true;
}

// ── Layout ───────────────────────────────────────────────────────────────────

namespace
{
    // The 3×3 point anchors, in the order the legacy "anchor" field numbered
    // them: 0 = TopLeft … 8 = BottomRight.
    void anchorPoint01(int a, float& ax, float& ay)
    {
        static const float pts[9][2] = {
            {0.0f,0.0f},{0.5f,0.0f},{1.0f,0.0f},
            {0.0f,0.5f},{0.5f,0.5f},{1.0f,0.5f},
            {0.0f,1.0f},{0.5f,1.0f},{1.0f,1.0f} };
        const int i = (a < 0 || a > 8) ? 0 : a;
        ax = pts[i][0]; ay = pts[i][1];
    }

    bool nearly(float a, float b) { return std::fabs(a - b) < 1e-4f; }

    // One axis of the layout, shared by both: `lo`/`hi` are the anchored span
    // inside the parent, `pos`/`size` the element's two fields, `pivot` its
    // pivot on this axis. Where the span is zero this is exactly the old
    // point-anchor formula, which is why every existing asset lays out
    // unchanged.
    void solveAxis(float lo, float hi, float pos, float size, float pivot,
                   float& outMin, float& outSize)
    {
        const float span = hi - lo;
        outSize = span + size;
        const float ref = lo + pivot * span;      // the anchor point at the pivot
        outMin = ref + pos - pivot * outSize;
    }

    // The canvas as a rect.
    UIWidgetRect canvasRectOf(const UIWidgetTree& tree, const UIWidgetCanvas* canvas)
    {
        if (canvas) return { 0.0f, 0.0f, canvas->width, canvas->height };
        return { 0.0f, 0.0f, tree.canvasWidth, tree.canvasHeight };
    }

    UIWidgetRect parentRectOf(const UIWidgetTree& tree, const UIElement& e,
                              const UIWidgetCanvas* canvas)
    {
        UIWidgetRect parent = canvasRectOf(tree, canvas);
        if (e.parentId != 0)
            if (const UIElement* p = tree.find(e.parentId))
            {
                parent = uiElementRect(tree, *p, canvas);
                // A child of a WidgetRef in the DESIGNER: its parent is really
                // the component's NamedSlot, which the designer has located
                // (designSlots) but not grafted. The slot's rect is in the
                // embedded widget's units; the ref's rect is that widget's
                // screen, so the same scale-mode arithmetic the graft uses
                // turns one into the other. At runtime designSlots is empty
                // and the child's parent IS the slot, so this never runs.
                if (const auto* ref = uiCast<UIWidgetRef>(p))
                    if (const UIWidgetRef::DesignSlot* s = ref->designSlotFor(e.name);
                        s && ref->contentW > 0.0f && ref->contentH > 0.0f)
                    {
                        const UIWidgetCanvas sub = uiResolveCanvasFor(
                            ref->contentW, ref->contentH, ref->contentMode, parent.w, parent.h);
                        parent = { parent.x + s->rect.x * sub.scaleX,
                                   parent.y + s->rect.y * sub.scaleY,
                                   s->rect.w * sub.scaleX, s->rect.h * sub.scaleY };
                    }
            }
        return parent;
    }
}

const char* uiCanvasScaleModeName(UICanvasScaleMode m)
{
    switch (m)
    {
    case UICanvasScaleMode::Stretch:       return "Stretch";
    case UICanvasScaleMode::FitInside:     return "Fit Inside";
    case UICanvasScaleMode::FillOutside:   return "Fill Outside";
    case UICanvasScaleMode::MatchWidth:    return "Match Width";
    case UICanvasScaleMode::MatchHeight:   return "Match Height";
    case UICanvasScaleMode::ConstantPixel: return "Constant Pixel";
    }
    return "Stretch";
}

int uiNavTarget(const UIWidgetTree& tree, const UIWidgetCanvas* canvas, int fromElem, int dir,
                const std::function<bool(const UIElement&)>& focusable)
{
    auto centre = [&](const UIElement& e, float& cx, float& cy)
    {
        const UIWidgetRect r = uiElementRect(tree, e, canvas);
        cx = r.x + r.w * 0.5f; cy = r.y + r.h * 0.5f;
    };
    const UIElement* from = fromElem != 0 ? tree.find(fromElem) : nullptr;
    float fx = 0.0f, fy = 0.0f;
    if (from) centre(*from, fx, fy);

    int   best = 0;
    float bestCost = 0.0f;
    for (const auto& ep : tree.elements)
    {
        const UIElement& e = *ep;
        if (e.id == fromElem || !focusable(e)) continue;
        float cx = 0.0f, cy = 0.0f;
        centre(e, cx, cy);
        float cost = 0.0f;
        if (!from)
        {
            // Nothing focused yet: take the top-most, then left-most candidate,
            // which is where a menu expects to start.
            cost = cy * 10000.0f + cx;
        }
        else
        {
            const float dx = cx - fx, dy = cy - fy;
            // Along the direction, and how far off to the side. The lateral
            // term is weighted so a candidate straight ahead beats a nearer one
            // that is well off to the side — that is what makes a grid feel
            // like a grid.
            // The direction as a unit vector (y runs down): the four of the
            // keys and the D-pad, then the four diagonals a stick can point at.
            static const float kDir[8][2] = {
                { 0.0f, -1.0f }, { 0.0f, 1.0f }, { -1.0f, 0.0f }, { 1.0f, 0.0f },
                { -0.70710678f, -0.70710678f }, { 0.70710678f, -0.70710678f },
                { -0.70710678f,  0.70710678f }, { 0.70710678f,  0.70710678f } };
            const float* u = kDir[dir >= 0 && dir < 8 ? dir : 3];
            const float along   = dx * u[0] + dy * u[1];
            const float lateral = std::fabs(dx * u[1] - dy * u[0]);
            if (along <= 0.5f) continue;   // not in this direction at all
            cost = along + lateral * 2.0f;
        }
        if (best == 0 || cost < bestCost) { best = e.id; bestCost = cost; }
    }
    return best;
}

UIWidgetCanvas uiResolveCanvas(const UIWidgetTree& tree, float vpWidth, float vpHeight,
                               float displayScale)
{
    if (tree.inWorld)
    {
        // A plate in the world: the authored canvas fills the plate's picture,
        // whatever scale mode the asset was authored with for the day it covers a screen.
        UIWidgetCanvas c;
        c.width  = std::max(1.0f, tree.canvasWidth);
        c.height = std::max(1.0f, tree.canvasHeight);
        c.scaleX = vpWidth  / c.width;
        c.scaleY = vpHeight / c.height;
        return c;
    }
    return uiResolveCanvasFor(tree.canvasWidth, tree.canvasHeight, tree.scaleMode,
                              vpWidth, vpHeight, displayScale);
}

UIWidgetCanvas uiResolveCanvasFor(float authoredW, float authoredH, UICanvasScaleMode mode,
                                  float vpWidth, float vpHeight, float displayScale)
{
    const float vw = std::max(1.0f, vpWidth), vh = std::max(1.0f, vpHeight);
    const float rw = std::max(1.0f, authoredW), rh = std::max(1.0f, authoredH);
    const float sx = vw / rw, sy = vh / rh;

    UIWidgetCanvas c;
    if (mode == UICanvasScaleMode::Stretch)
    {
        // The authored canvas IS the layout canvas; the two axes take whatever
        // factor they need to cover the viewport.
        c.scaleX = sx; c.scaleY = sy;
        c.width  = rw; c.height = rh;
        return c;
    }

    float s = 1.0f;
    switch (mode)
    {
    case UICanvasScaleMode::FitInside:     s = std::min(sx, sy); break;
    case UICanvasScaleMode::FillOutside:   s = std::max(sx, sy); break;
    case UICanvasScaleMode::MatchWidth:    s = sx; break;
    case UICanvasScaleMode::MatchHeight:   s = sy; break;
    // One unit is one device-independent pixel: on an unscaled display that is
    // one real pixel, and on a 200% one it is two, which is what keeps a
    // 14-unit label 14 units TALL to the eye instead of shrinking it by half.
    case UICanvasScaleMode::ConstantPixel: s = std::max(0.05f, displayScale); break;
    case UICanvasScaleMode::Stretch:       break; // handled above
    }
    s = std::max(s, 1e-4f);
    // One factor for both axes, and a canvas as big as the screen really is in
    // those units. Nothing is distorted and nothing is letterboxed: a wider
    // screen simply HAS more canvas, which is exactly what an element anchored
    // to its right edge needs.
    c.scaleX = c.scaleY = s;
    c.width  = vw / s;
    c.height = vh / s;
    return c;
}

void uiAnchorPresetRect(int preset, float& minX, float& minY, float& maxX, float& maxY)
{
    // col/row 3 is the stretched one; 0/1/2 are the three point positions.
    static const float lo[4] = { 0.0f, 0.5f, 1.0f, 0.0f };
    static const float hi[4] = { 0.0f, 0.5f, 1.0f, 1.0f };
    const int p   = (preset < 0 || preset >= kUIAnchorPresetCount) ? 0 : preset;
    const int row = p / 4, col = p % 4;
    minX = lo[col]; maxX = hi[col];
    minY = lo[row]; maxY = hi[row];
}

int uiAnchorPresetOf(const UIElement& e)
{
    for (int p = 0; p < kUIAnchorPresetCount; ++p)
    {
        float x0, y0, x1, y1;
        uiAnchorPresetRect(p, x0, y0, x1, y1);
        if (nearly(x0, e.anchorMinX) && nearly(y0, e.anchorMinY) &&
            nearly(x1, e.anchorMaxX) && nearly(y1, e.anchorMaxY))
            return p;
    }
    return -1;
}

void uiSetAnchorPreset(UIElement& e, int preset)
{
    uiAnchorPresetRect(preset, e.anchorMinX, e.anchorMinY, e.anchorMaxX, e.anchorMaxY);
}

void uiReanchorKeepingRect(const UIWidgetTree& tree, UIElement& e, int preset)
{
    const UIWidgetRect keep   = uiElementRect(tree, e);
    const UIWidgetRect parent = parentRectOf(tree, e, nullptr);
    uiSetAnchorPreset(e, preset);

    // Invert solveAxis for the new span: size becomes the difference to the
    // anchored span, pos the offset of the pivot from the anchor reference.
    auto rebuild = [](float parentLo, float parentSize, float aMin, float aMax,
                      float keepMin, float keepSize, float pivot,
                      float& pos, float& size)
    {
        const float lo   = parentLo + aMin * parentSize;
        const float hi   = parentLo + aMax * parentSize;
        const float span = hi - lo;
        size = keepSize - span;
        const float ref = lo + pivot * span;
        pos = keepMin + pivot * keepSize - ref;
    };
    rebuild(parent.x, parent.w, e.anchorMinX, e.anchorMaxX, keep.x, keep.w, e.pivotX,
            e.posX, e.sizeX);
    rebuild(parent.y, parent.h, e.anchorMinY, e.anchorMaxY, keep.y, keep.h, e.pivotY,
            e.posY, e.sizeY);
}

void uiAnchorFromLegacyPoint(UIElement& e, int ninePoint)
{
    float ax, ay;
    anchorPoint01(ninePoint, ax, ay);
    e.anchorMinX = e.anchorMaxX = ax;
    e.anchorMinY = e.anchorMaxY = ay;
}

int uiAnchorLegacyPointOf(const UIElement& e)
{
    if (!nearly(e.anchorMinX, e.anchorMaxX) || !nearly(e.anchorMinY, e.anchorMaxY))
        return -1;
    for (int i = 0; i < 9; ++i)
    {
        float ax, ay;
        anchorPoint01(i, ax, ay);
        if (nearly(ax, e.anchorMinX) && nearly(ay, e.anchorMinY)) return i;
    }
    return -1;
}

UIWidgetRect uiElementAnchorRect(const UIWidgetTree& tree, const UIElement& e,
                                 const UIWidgetCanvas* canvas)
{
    const UIWidgetRect parent = parentRectOf(tree, e, canvas);
    UIWidgetRect a;
    a.x = parent.x + e.anchorMinX * parent.w;
    a.y = parent.y + e.anchorMinY * parent.h;
    a.w = (e.anchorMaxX - e.anchorMinX) * parent.w;
    a.h = (e.anchorMaxY - e.anchorMinY) * parent.h;
    return a;
}

namespace
{
    // What a child COSTS its container on one axis beyond its own size: the two
    // slot margins on that axis, in the child's units. The walk that places,
    // the box that measures itself and the scroll box that counts its overflow
    // all add this, so a margin is never in one and missing from another.
    float slotPadX(const UIElement& c) { return std::max(0.0f, c.slotPadLeft) + std::max(0.0f, c.slotPadRight); }
    float slotPadY(const UIElement& c) { return std::max(0.0f, c.slotPadTop)  + std::max(0.0f, c.slotPadBottom); }

    // ── From the slot to the child's rect ────────────────────────────────────
    // The container decides the SLOT; this decides where the child sits in it.
    // First the slot's own margins come off, then on each axis the child either
    // takes what is left (Fill, the only behaviour there used to be) or keeps
    // its own size and is pinned to a side or the middle. Its own size is not
    // clamped to the slot: a child wider than its slot shows over the edge,
    // which is visible and fixable, where a silently shrunk one is not.
    //
    // `us`/`vs` convert the child's units to the host's (an element inside an
    // embedded widget is padded and sized in that widget's terms).
    UIWidgetRect alignInSlot(const UIElement& c, const UIWidgetRect& slot,
                             float us, float vs)
    {
        UIWidgetRect r{ slot.x + std::max(0.0f, c.slotPadLeft) * us,
                        slot.y + std::max(0.0f, c.slotPadTop)  * vs,
                        std::max(0.0f, slot.w - slotPadX(c) * us),
                        std::max(0.0f, slot.h - slotPadY(c) * vs) };
        if (c.slotHAlign != UISlotHAlign::Fill)
        {
            const float w = c.sizeX * us;
            if      (c.slotHAlign == UISlotHAlign::Center) r.x += (r.w - w) * 0.5f;
            else if (c.slotHAlign == UISlotHAlign::Right)  r.x += r.w - w;
            r.w = w;
        }
        if (c.slotVAlign != UISlotVAlign::Fill)
        {
            const float h = c.sizeY * vs;
            if      (c.slotVAlign == UISlotVAlign::Center) r.y += (r.h - h) * 0.5f;
            else if (c.slotVAlign == UISlotVAlign::Bottom) r.y += r.h - h;
            r.h = h;
        }
        return r;
    }

    // The slot a layout container hands one of its children.
    //
    // Along the box's axis every visible child takes its own size plus its two
    // slot margins, unless its slotFill is > 0: those share what is left after
    // the fixed ones and the gaps, in proportion, margins inside the share.
    // Across the axis the slot is the full inner extent. An invisible child
    // takes no space, so hiding one closes the gap instead of leaving a hole
    // where it used to be. The slot then goes through alignInSlot, which is
    // where the margins come off and a non-Fill alignment keeps the child's
    // own size.
    UIWidgetRect boxSlotRect(const UIWidgetTree& tree, const UIElement& box,
                             const UIElement& child, const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, box, canvas);
        // Read through the property table rather than a cast: every container
        // type declares these two by name, so a Grid or a scroll box added
        // later is laid out by this same code without touching it.
        // The box's own numbers are in its widget's units too (a box inside an
        // embedded widget is padded in that widget's terms).
        float bus = 1.0f, bvs = 1.0f;
        uiElementUnitScale(tree, box, bus, bvs, canvas);
        const bool  vert = box.stacksVertically();
        const float axisScale = vert ? bvs : bus;
        // Every type that reaches this walk is a UIBoxBase (vertical,
        // horizontal, scroll); the property read is the fallback for one that
        // is not, which then has one Padding and nothing else.
        const auto* bb = uiCast<UIBoxBase>(&box);
        // Read straight off the box: a property lookup by name is a string
        // compare per row, and this runs for every box child every frame.
        const float pad  = std::max(0.0f, bb ? bb->padding : box.getProp("Padding").f);
        const float gap  = std::max(0.0f, bb ? bb->spacing : box.getProp("Spacing").f) * axisScale;
        const float padL = (bb ? bb->insetLeft()   : pad) * bus;
        const float padT = (bb ? bb->insetTop()    : pad) * bvs;
        const float padR = (bb ? bb->insetRight()  : pad) * bus;
        const float padB = (bb ? bb->insetBottom() : pad) * bvs;
        const int   justify = bb ? bb->justify : 0;
        const bool  reverse = bb && bb->reverse;

        UIWidgetRect inner{ b.x + padL, b.y + padT,
                            std::max(0.0f, b.w - padL - padR),
                            std::max(0.0f, b.h - padT - padB) };
        const float axisSpace = vert ? inner.h : inner.w;

        // One pass over the siblings for the totals, a second to walk to this
        // child. Stateless on its own; inside a layout scope the siblings come
        // from the scope's child table, and with values memoized the second
        // pass writes EVERY visible sibling's slot as it walks past it — the
        // same arithmetic in the same order, so the box is walked once a frame
        // instead of once per child.
        float fixed = 0.0f, fillSum = 0.0f;
        int   count = 0;
        forEachChild(tree, box.id, [&](const UIElement& sp)
        {
            if (!sp.visible) return;
            ++count;
            // A child's own size is in the same units as the box's (they are in
            // the same widget), so one axis factor converts both.
            if (sp.slotFill > 0.0f) fillSum += sp.slotFill;
            else                    fixed += (vert ? sp.sizeY + slotPadY(sp)
                                                   : sp.sizeX + slotPadX(sp)) * axisScale;
        });
        const float gaps = count > 1 ? gap * static_cast<float>(count - 1) : 0.0f;
        const float leftover = std::max(0.0f, axisSpace - fixed - gaps);

        // What nobody fills is distributed by Justify; a filling child has
        // already taken it all.
        float lead = 0.0f, extraGap = 0.0f;
        if (fillSum <= 0.0f) uiBoxJustifyOffsets(justify, leftover, count, lead, extraGap);
        const float step = gap + extraGap;

        // A scroll box shifts its whole stack along the axis. It is the only
        // thing that distinguishes it from a plain vertical box — the clipping
        // that makes the shift readable is the ordinary clipChildren.
        //
        // Reversed, the walk is the same in the same tree order and runs from
        // the FAR end backwards: the first child lands last on the axis.
        const float axisLo = vert ? inner.y : inner.x;
        float cursor = reverse ? axisLo + axisSpace - lead : axisLo + lead;
        if (reverse && axisSpace < fixed + gaps)
            cursor = axisLo + fixed + gaps;   // overflowing: still starts at the top/left
        if (const auto* sb = uiCast<UIScrollBox>(&box))
            cursor -= sb->scrollOffset * axisScale;
        const UIWidgetRect out{ inner.x, inner.y, inner.w, inner.h };
        UILayoutScope::Impl* scope = memoScope(tree, canvas);
        const bool  memoAll = scope && memoIn(*scope, child) != nullptr;
        bool         found = false;
        UIWidgetRect result = out;
        forEachChild(tree, box.id, [&](const UIElement& sp)
        {
            if (!sp.visible || (found && !memoAll)) return;
            const float extent = (sp.slotFill > 0.0f && fillSum > 0.0f)
                ? leftover * (sp.slotFill / fillSum)
                : (vert ? sp.sizeY + slotPadY(sp)
                        : sp.sizeX + slotPadX(sp)) * axisScale;
            const float at = reverse ? cursor - extent : cursor;
            const UIWidgetRect slot = vert ? UIWidgetRect{ inner.x, at, inner.w, extent }
                                           : UIWidgetRect{ at, inner.y, extent, inner.h };
            if (!found && sp.id == child.id)
            {
                result = alignInSlot(child, slot, bus, bvs);
                found = true;
            }
            if (memoAll)
                if (LayoutMemo* m = memoIn(*scope, sp))
                {
                    m->unbounded = alignInSlot(sp, slot, bus, bvs);
                    m->have |= LayoutMemo::kUnbounded;
                }
            cursor += reverse ? -(extent + step) : extent + step;
        });
        return result;
    }

    // ── The Grid, solved in one go ───────────────────────────────────────────
    // Where every child sits, and how wide and tall every track came out. One
    // function because the two answers depend on each other: an `auto` track is
    // as big as the children IN it, and which children those are is the
    // placement. Splitting them would mean placing twice.
    //
    // Stateless like every other container's walk — nothing is cached on the
    // grid, so nothing can be stale. It costs one pass over the siblings per
    // rect query, which is the same bargain boxSlotRect already makes.
    struct GridSolved
    {
        std::vector<float> colPos, colSize;   // host units, relative to the inner rect
        std::vector<float> rowPos, rowSize;
        std::vector<int>   who;               // element id per cell, 0 = empty
        int cols = 1, rows = 1;
        // What the fixed and `auto` tracks add up to, gaps included. Weighted
        // tracks count as nothing here, exactly as a filling child counts as
        // nothing when a box measures itself.
        float contentW = 0.0f, contentH = 0.0f;
        // Each placed element's first cell in reading order and the span walked
        // from it, filled once by indexCells. It used to be a scan of every
        // cell per question, and the questions are one per child per `auto`
        // track — a 150-child grid with auto rows asked over a million.
        struct Cell { int col, row, cs, rs; };
        std::unordered_map<int, Cell> cells;
        void indexCells()
        {
            cells.clear();
            for (int r = 0; r < rows; ++r)
                for (int c = 0; c < cols; ++c)
                {
                    const int elemId = who[static_cast<std::size_t>(r) * cols + c];
                    if (elemId == 0 || cells.count(elemId)) continue;
                    // Walk the run to recover the span it was placed with.
                    int cs = 1; while (c + cs < cols &&
                                       who[static_cast<std::size_t>(r) * cols + c + cs] == elemId) ++cs;
                    int rs = 1; while (r + rs < rows &&
                                       who[static_cast<std::size_t>(r + rs) * cols + c] == elemId) ++rs;
                    cells.emplace(elemId, Cell{ c, r, cs, rs });
                }
        }
        int cellOf(int elemId, int& col, int& row, int& cs, int& rs) const
        {
            // 0 is what an EMPTY cell holds, so an element with id 0 (only a
            // hand-edited file has one) lands on the first free cell — as it
            // always did, by the scan this table replaced.
            if (elemId == 0)
            {
                for (int r = 0; r < rows; ++r)
                    for (int c = 0; c < cols; ++c)
                        if (who[static_cast<std::size_t>(r) * cols + c] == 0)
                        {
                            col = c; row = r;
                            cs = 1; while (col + cs < cols &&
                                           who[static_cast<std::size_t>(r) * cols + col + cs] == 0) ++cs;
                            rs = 1; while (row + rs < rows &&
                                           who[static_cast<std::size_t>(row + rs) * cols + col] == 0) ++rs;
                            return 1;
                        }
                return 0;
            }
            const auto it = cells.find(elemId);
            if (it == cells.end()) return 0;
            col = it->second.col; row = it->second.row;
            cs  = it->second.cs;  rs  = it->second.rs;
            return 1;
        }
    };

    GridSolved solveGrid(const UIWidgetTree& tree, const UIGrid& grid,
                         const UIWidgetCanvas* canvas)
    {
        GridSolved g;
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, grid, us, vs, canvas);

        std::vector<const UIElement*> kids;
        forEachChild(tree, grid.id, [&](const UIElement& sp){ if (sp.visible) kids.push_back(&sp); });

        g.cols = static_cast<int>(grid.colTracks.size());
        if (g.cols < 1) g.cols = 1;

        // How many rows there have to be. Declared ones first; if the children
        // need more, the LAST declared token is repeated — a settings form with
        // twenty rows should not have to declare twenty of them.
        int needed = static_cast<int>(grid.rowTracks.size());
        if (needed < 1) needed = 1;
        {
            int cells = 0;
            for (const UIElement* k : kids)
            {
                const int cs = std::clamp(k->gridColumnSpan, 1, g.cols);
                const int rs = std::max(1, k->gridRowSpan);
                if (k->gridRow >= 0) needed = std::max(needed, k->gridRow + rs);
                else                 cells += cs * rs;
            }
            const int autoRows = (cells + g.cols - 1) / g.cols;
            needed = std::max(needed, autoRows > 0 ? autoRows : 1);
        }
        g.rows = needed;
        g.who.assign(static_cast<std::size_t>(g.rows) * g.cols, 0);

        auto fits = [&](int c, int r, int cs, int rs)
        {
            if (c < 0 || r < 0 || c + cs > g.cols || r + rs > g.rows) return false;
            for (int y = r; y < r + rs; ++y)
                for (int x = c; x < c + cs; ++x)
                    if (g.who[static_cast<std::size_t>(y) * g.cols + x] != 0) return false;
            return true;
        };
        auto mark = [&](int c, int r, int cs, int rs, int id)
        {
            for (int y = r; y < r + rs; ++y)
                for (int x = c; x < c + cs; ++x)
                    if (y < g.rows && x < g.cols)
                        g.who[static_cast<std::size_t>(y) * g.cols + x] = id;
        };

        // PINNED children first, whatever their order in the tree: an element
        // that names its cell must get it, and an automatic one that happens to
        // come earlier must not be able to take it.
        for (const UIElement* k : kids)
        {
            if (k->gridColumn < 0 || k->gridRow < 0) continue;
            const int cs = std::clamp(k->gridColumnSpan, 1, g.cols);
            const int rs = std::max(1, k->gridRowSpan);
            mark(std::min(k->gridColumn, g.cols - 1), std::min(k->gridRow, g.rows - 1),
                 cs, rs, k->id);
        }
        // …then the rest, into the next free cell, reading order.
        int cursor = 0;
        for (const UIElement* k : kids)
        {
            if (k->gridColumn >= 0 && k->gridRow >= 0) continue;
            const int cs = std::clamp(k->gridColumnSpan, 1, g.cols);
            const int rs = std::max(1, k->gridRowSpan);
            bool placed = false;
            for (int i = cursor; i < g.rows * g.cols && !placed; ++i)
            {
                const int c = i % g.cols, r = i / g.cols;
                if (!fits(c, r, cs, rs)) continue;
                mark(c, r, cs, rs, k->id);
                cursor = i + 1;
                placed = true;
            }
            // No room left: it takes no cell and gets a zero-height slot below,
            // which is visible and fixable rather than drawn on top of a
            // neighbour.
        }
        g.indexCells();

        // ── Track sizes ──────────────────────────────────────────────────────
        const UIWidgetRect b = uiElementRect(tree, grid, canvas);
        const float gapX = std::max(0.0f, grid.spacing)    * us;
        const float gapY = std::max(0.0f, grid.rowSpacing) * vs;
        const float innerW = std::max(0.0f, b.w - (grid.insetLeft() + grid.insetRight()) * us);
        const float innerH = std::max(0.0f, b.h - (grid.insetTop() + grid.insetBottom()) * vs);

        auto solveAxisTracks = [&](const std::vector<UIGridTrack>& tracks, int count,
                                   float avail, float gap, float unit, bool horizontal,
                                   std::vector<float>& size, std::vector<float>& pos,
                                   float& content)
        {
            size.assign(static_cast<std::size_t>(count), 0.0f);
            float fixedSum = 0.0f, weightSum = 0.0f;
            for (int i = 0; i < count; ++i)
            {
                // Rows past the declared ones repeat the last token.
                const UIGridTrack& t = tracks[static_cast<std::size_t>(
                    std::min<int>(i, static_cast<int>(tracks.size()) - 1))];
                if (t.kind == UIGridTrack::Kind::Fixed)
                { size[i] = t.value * unit; fixedSum += size[i]; }
                else if (t.kind == UIGridTrack::Kind::Auto)
                {
                    // As big as the biggest thing IN it. Only children that span
                    // ONE track contribute: a child stretched over three columns
                    // says nothing about how wide any one of them has to be.
                    float m = 0.0f;
                    for (const UIElement* k : kids)
                    {
                        int c = 0, r = 0, cs = 1, rs = 1;
                        if (!g.cellOf(k->id, c, r, cs, rs)) continue;
                        // Its slot margins are part of what it needs from the
                        // track — the same sum the box walk adds along its axis.
                        if (horizontal) { if (c != i || cs != 1) continue; m = std::max(m, (k->sizeX + slotPadX(*k)) * unit); }
                        else            { if (r != i || rs != 1) continue; m = std::max(m, (k->sizeY + slotPadY(*k)) * unit); }
                    }
                    size[i] = m; fixedSum += m;
                }
                else weightSum += t.value;
            }
            const float gaps = count > 1 ? gap * static_cast<float>(count - 1) : 0.0f;
            content = fixedSum + gaps;
            const float leftover = std::max(0.0f, avail - fixedSum - gaps);
            if (weightSum > 0.0f)
                for (int i = 0; i < count; ++i)
                {
                    const UIGridTrack& t = tracks[static_cast<std::size_t>(
                        std::min<int>(i, static_cast<int>(tracks.size()) - 1))];
                    if (t.kind == UIGridTrack::Kind::Weight)
                        size[i] = leftover * (t.value / weightSum);
                }
            pos.assign(static_cast<std::size_t>(count), 0.0f);
            float at = 0.0f;
            for (int i = 0; i < count; ++i) { pos[i] = at; at += size[i] + gap; }
        };

        solveAxisTracks(grid.colTracks, g.cols, innerW, gapX, us, true,
                        g.colSize, g.colPos, g.contentW);
        solveAxisTracks(grid.rowTracks, g.rows, innerH, gapY, vs, false,
                        g.rowSize, g.rowPos, g.contentH);
        return g;
    }

    // The grid solved once per scope when values are memoized (every child of
    // a grid asks for the whole solve), null otherwise. Defined with the scope.
    const GridSolved* scopedGrid(const UIWidgetTree& tree, const UIGrid& grid,
                                 const UIWidgetCanvas* canvas);

    // ── A tab's page gets everything under the strip ─────────────────────────
    // Every page, not only the active one: a page that is not showing still has
    // a real rect, so switching to it does not have to lay it out from nothing
    // and an auto-sized element inside it has a width to measure against. What
    // makes it invisible is hidesChild, and that is the only thing that does.
    UIWidgetRect tabSlotRect(const UIWidgetTree& tree, const UITabBox& tabs,
                             const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, tabs, canvas);
        float bus = 1.0f, bvs = 1.0f;
        uiElementUnitScale(tree, tabs, bus, bvs, canvas);
        // A carousel has no strip; its page is what its arrows and dots leave.
        if (const auto* car = uiCast<UICarousel>(&tabs))
            return car->parts(b, bvs, uiChildCountOf(tree, tabs.id),
                              canvas && canvas->scaleX > 0.0f
                                  ? bvs * canvas->scaleY / canvas->scaleX : bvs).page;
        const float strip = std::min(b.h, tabs.tabHeight * bvs);
        return { b.x, b.y + strip, b.w, std::max(0.0f, b.h - strip) };
    }

    // ── A section's body, under its own heading ──────────────────────────────
    // Not boxSlotRect: the headings sit BETWEEN the bodies and a folded body is
    // zero high, which the box walk (own size, gaps, slot fill) cannot say. The
    // heights come straight out of the tree here rather than out of the
    // element's drawing cache, so a rect is right on the frame a child was
    // added — the cache is one frame behind by construction.
    UIWidgetRect accordionSlotRect(const UIWidgetTree& tree, const UIAccordion& acc,
                                   const UIElement& child, const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, acc, canvas);
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, acc, us, vs, canvas);

        std::vector<float> bodies;
        int idx = -1, i = 0;
        forEachChild(tree, acc.id, [&](const UIElement& cp)
        {
            if (cp.id == child.id) idx = i;
            bodies.push_back(cp.sizeY);
            ++i;
        });
        // Not one of mine, or past the 32nd section: an empty slot at the top
        // rather than the whole rect, so an element that ended up in here is
        // invisible instead of a full-size sheet over the stack.
        if (idx < 0 || idx >= UIAccordion::kMaxSections) return { b.x, b.y, 0.0f, 0.0f };

        std::vector<UIAccordion::Slot> slots;
        UIAccordion::sectionLayout(0.0f, acc.headerHeight, acc.spacing, bodies,
                                   acc.effectiveMask(static_cast<int>(bodies.size())),
                                   slots);
        const UIAccordion::Slot& s = slots[static_cast<std::size_t>(idx)];
        return { b.x, b.y + (s.bodyY - acc.scrollOffset) * vs, b.w, s.bodyH * vs };
    }

    // ── Two panes and the gap between them ───────────────────────────────────
    UIWidgetRect splitSlotRect(const UIWidgetTree& tree, const UISplitter& sp,
                               const UIElement& child, const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, sp, canvas);
        float bus = 1.0f, bvs = 1.0f;
        uiElementUnitScale(tree, sp, bus, bvs, canvas);

        const float len = sp.vertical ? b.h : b.w;
        const float divScale = sp.vertical ? bvs : bus;
        const float div = std::min(sp.dividerSize * divScale, len);
        // The SAME clamp the drag and the divider's own drawing use, in the same
        // units — a ratio the layout honoured but the divider drew elsewhere is
        // a splitter you cannot grab where you see it.
        const float first = sp.clampedRatio(len, divScale) * std::max(0.0f, len - div);

        const int idx = uiChildIndexOf(tree, sp.id, child.id);
        if (idx == 0)
            return sp.vertical ? UIWidgetRect{ b.x, b.y, b.w, first }
                               : UIWidgetRect{ b.x, b.y, first, b.h };
        if (idx == 1)
            return sp.vertical
                ? UIWidgetRect{ b.x, b.y + first + div, b.w, std::max(0.0f, len - first - div) }
                : UIWidgetRect{ b.x + first + div, b.y, std::max(0.0f, len - first - div), b.h };
        // A third child and beyond: nothing. hidesChild already keeps it off the
        // screen and out of the hit test; an empty rect is what stops it from
        // quietly influencing anything that measures.
        return { b.x, b.y, 0.0f, 0.0f };
    }

    UIWidgetRect gridSlotRect(const UIWidgetTree& tree, const UIGrid& grid,
                              const UIElement& child, const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, grid, canvas);
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, grid, us, vs, canvas);
        const UIWidgetRect inner{ b.x + grid.insetLeft() * us, b.y + grid.insetTop() * vs, 0.0f, 0.0f };

        GridSolved solvedHere;
        const GridSolved* cached = scopedGrid(tree, grid, canvas);
        if (!cached) solvedHere = solveGrid(tree, grid, canvas);
        const GridSolved& g = cached ? *cached : solvedHere;
        int c = 0, r = 0, cs = 1, rs = 1;
        if (!g.cellOf(child.id, c, r, cs, rs)) return { inner.x, inner.y, 0.0f, 0.0f };

        const float gapX = std::max(0.0f, grid.spacing)    * us;
        const float gapY = std::max(0.0f, grid.rowSpacing) * vs;
        float w = 0.0f, h = 0.0f;
        for (int i = c; i < c + cs && i < g.cols; ++i) w += g.colSize[i];
        for (int i = r; i < r + rs && i < g.rows; ++i) h += g.rowSize[i];
        // The gaps a span swallows belong to the span: two columns plus the gap
        // between them is what "spans two" means.
        w += gapX * static_cast<float>(std::min(cs, g.cols - c) - 1);
        h += gapY * static_cast<float>(std::min(rs, g.rows - r) - 1);
        // The cell is the slot; margins and alignment happen inside it.
        return alignInSlot(child, { inner.x + g.colPos[c], inner.y + g.rowPos[r],
                                    std::max(0.0f, w), std::max(0.0f, h) }, us, vs);
    }

    // The slot a WrapBox hands one of its children.
    //
    // A row until it cannot be one: children run along X and break to a new line
    // when the next one would not fit. Line height is the tallest child ON THAT
    // LINE, so a row of chips with one tall entry does not push every other line
    // apart as well.
    //
    // Stateless like the box's walk, and for the same reason: no cached line
    // table to invalidate, and the lists are short. `outContentHeight` is an optional
    // by-product for the caller that wants the total height (size-to-content)
    // rather than one child's rect.
    UIWidgetRect wrapSlotRect(const UIWidgetTree& tree, const UIWrapBox& box,
                              const UIElement* child, const UIWidgetCanvas* canvas,
                              float* outContentHeight = nullptr)
    {
        const UIWidgetRect b = uiElementRect(tree, box, canvas);
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, box, us, vs, canvas);

        const float gapX = std::max(0.0f, box.spacing)     * us;
        const float gapY = std::max(0.0f, box.lineSpacing) * vs;
        const float padL = box.insetLeft() * us, padT = box.insetTop() * vs;
        const UIWidgetRect inner{ b.x + padL, b.y + padT,
                                  std::max(0.0f, b.w - padL - box.insetRight() * us),
                                  std::max(0.0f, b.h - padT - box.insetBottom() * vs) };

        // Two passes over the children rather than one: a child's place on a
        // line is known the moment it is reached, but the line's HEIGHT is not
        // known until the line is full, and a slot aligned to the bottom or
        // the middle of its line needs that height. The first pass breaks the
        // lines and records each one's height; the second places.
        struct Placed { const UIElement* e; float x, y, w, h; int line; };
        std::vector<Placed> placed;
        std::vector<float>  lineHeights;
        float x = inner.x, y = inner.y, lineH = 0.0f;
        forEachChild(tree, box.id, [&](const UIElement& sp)
        {
            if (!sp.visible) return;
            // The slot is the child plus its margins: that is what runs along
            // the line and what the line has to be tall enough for.
            const float w = (sp.sizeX + slotPadX(sp)) * us;
            const float h = (sp.sizeY + slotPadY(sp)) * vs;
            // A break only when something is already on this line: a child wider
            // than the whole box still gets its own line rather than an empty
            // one above it.
            if (x > inner.x + 0.001f && x + w > inner.x + inner.w + 0.001f)
            {
                lineHeights.push_back(lineH);
                x = inner.x;
                y += lineH + gapY;
                lineH = 0.0f;
            }
            placed.push_back({ &sp, x, y, w, h, static_cast<int>(lineHeights.size()) });
            x += w + gapX;
            lineH = std::max(lineH, h);
        });
        lineHeights.push_back(lineH);
        if (outContentHeight) *outContentHeight = (y + lineH) - inner.y;

        UIWidgetRect found{ inner.x, inner.y, 0.0f, 0.0f };
        if (!child) return found;

        // Justify, per line: what a line leaves free on its right is spread by
        // the same rule a straight box uses. Shifts x only, so where the lines
        // broke (and the content height) is untouched by it.
        if (box.justify != 0 && !placed.empty())
        {
            std::size_t i = 0;
            while (i < placed.size())
            {
                std::size_t j = i;
                float used = 0.0f;
                while (j < placed.size() && placed[j].line == placed[i].line)
                    used += placed[j++].w;
                const int n = static_cast<int>(j - i);
                used += gapX * static_cast<float>(n - 1);
                float lead = 0.0f, extra = 0.0f;
                uiBoxJustifyOffsets(box.justify, inner.w - used, n, lead, extra);
                for (std::size_t k = i; k < j; ++k)
                    placed[k].x += lead + extra * static_cast<float>(k - i);
                i = j;
            }
        }
        // Fill on the line's axis means what it always did here — the child's
        // own height, at the top of the line — and not "as tall as the tallest
        // thing on this line": a row of chips with one tall entry must not grow
        // every chip beside it. Top/Center/Bottom pin the child's own height
        // within the line.
        const auto slotOf = [&](const Placed& p, const UIElement& aligned)
        {
            UIWidgetRect slot{ p.x, p.y, p.w, p.h };
            if (aligned.slotVAlign != UISlotVAlign::Fill)
                slot.h = lineHeights[static_cast<std::size_t>(p.line)];
            return alignInSlot(aligned, slot, us, vs);
        };
        // With values memoized every child's slot is written now, as the box
        // does: the lines were broken for all of them anyway.
        if (memoFor(tree, *child, canvas, true))
            for (const Placed& p : placed)
                if (LayoutMemo* m = memoFor(tree, *p.e, canvas, true))
                {
                    m->unbounded = slotOf(p, *p.e);
                    m->have |= LayoutMemo::kUnbounded;
                }
        for (const Placed& p : placed)
            if (p.e->id == child->id)
                // The CHILD asked, not the placed entry with its id: the same
                // element unless a hand-edited file repeats an id.
                return slotOf(p, *child);
        return found;                            // not a child of this box
    }

    // The slot a ListView hands one of its rows.
    //
    // Deliberately NOT the walk above. A box finds a child's place by adding up
    // everything before it, which is exactly what a virtualized list cannot do:
    // the rows before this one do not exist. A row's place comes from the ITEM
    // it shows — index times step — so ten realized rows can stand anywhere in
    // ten thousand, and scrolling is one subtraction.
    UIWidgetRect listSlotRect(const UIWidgetTree& tree, const UIListView& list,
                              const UIElement& child, const UIWidgetCanvas* canvas)
    {
        const UIWidgetRect b = uiElementRect(tree, list, canvas);
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, list, us, vs, canvas);

        const float padX = std::max(0.0f, list.padding) * us;
        const float padY = std::max(0.0f, list.padding) * vs;
        UIWidgetRect out{ b.x + padX, b.y + padY,
                          std::max(0.0f, b.w - 2.0f * padX),
                          std::max(0.0f, b.h - 2.0f * padY) };

        const auto* ref = uiCast<UIWidgetRef>(&child);
        const int   idx = ref ? ref->rowIndex : -1;
        // Anything that is not a realized row gets a zero-height slot at the top
        // rather than the whole inner rect: an element that ended up in here by
        // hand should be invisible, not a full-size sheet over the list.
        if (idx < 0) { out.h = 0.0f; return out; }

        // Below the header band, when there is one. The same shift innerHeight,
        // rowAt, the scrollbar's top and the list's own highlight quads make —
        // finding only some of them builds an offset that shows up as a click
        // landing on the row above the one under the pointer.
        out.y += list.headerExtent() * vs;
        out.y += (idx * list.rowStep() - list.scrollOffset) * vs;
        out.h  = list.rowHeight * vs;
        return out;
    }
}

// ── The layout scope (see UILayoutScope.h) ───────────────────────────────────

struct UILayoutScope::Impl
{
    const UIWidgetTree* tree = nullptr;
    bool                hasCanvas = false;
    UIWidgetCanvas      canvas{};
    bool                values = false;
    Impl*               prev = nullptr;          // the scope this one was opened inside

    // STRUCTURE. `elems` is tree.elements by index; `index` maps an id to the
    // FIRST element carrying it, which is what the linear find returns.
    std::vector<const UIElement*> elems;
    std::unordered_map<int, int>  index;
    // The same map as a flat table when the ids are dense enough (they are
    // handed out by a counter, so they nearly always are): an id → index
    // lookup is asked several times per element per frame, and a hash probe
    // was a measurable share of it. Empty = use `index`.
    std::vector<int>              denseIndex;
    // Children grouped by their parentId VALUE — a parent that is not in the
    // tree still has its children counted, exactly like the walk counts them —
    // and in tree order inside each group.
    struct Range { int begin = 0, count = 0; };
    std::unordered_map<int, Range> kids;
    std::vector<Range>             denseKids;    // by parent id, when denseIndex is used
    std::vector<const UIElement*>  order;
    std::vector<int>               childPos;     // element index → place among its siblings

    // VALUES, by element index; empty until memoizeValues. An entry counts only
    // while its `gen` is the scope's: bumping `gen` forgets every value at once,
    // which is how auto-size borrows the memo between two of its own writes.
    std::vector<LayoutMemo>             memo;
    std::unordered_map<int, GridSolved> grids;   // by the grid's element index
    std::unordered_map<int, uint32_t>   gridAt;  // stamp each grid was solved at
    uint32_t                            gen = 0;
    // Forgetting PART of the memo (auto-size wrote one size): the subtree under
    // an element is stale when its `dirtyAt` is newer than an entry's `at`.
    // Checked lazily up the parent chain, and only once anything is dirty, so
    // marking is O(1) however big the subtree is.
    std::vector<std::array<float, 4>>   clipEdges; // by element index, see LayoutMemo::bits
    std::vector<uint32_t>               dirtyAt;   // by element index
    std::vector<uint32_t>               memoAt;    // stamp each memo entry was started at
    std::vector<int>                    parentIdx; // by element index, -1 = none
    uint32_t                            stamp = 0, lastDirty = 0;
    // Auto-size's borrowed values, still true of the tree (see memoizeValues).
    bool                                kept = false;

    void forgetValues() { ++gen; grids.clear(); gridAt.clear(); }
};

namespace
{
    // Per thread, so a tree laid out on one thread never sees another thread's
    // tables; a stack, so a scope opened inside another one (a different tree)
    // hands the outer one back when it closes.
    // Every layout question looks this up, several times per element per
    // frame. In a shared library on Linux the default TLS model is a call into
    // the dynamic loader each time (__tls_get_addr, ~10% of a hit test);
    // initial-exec is a plain register-relative load. One pointer fits the
    // static TLS reserve even when the library is dlopen'ed (Python host).
#if defined(__linux__) && (defined(__GNUC__) || defined(__clang__))
    __attribute__((tls_model("initial-exec")))
#endif
    thread_local UILayoutScope::Impl* t_layoutScopes = nullptr;

    UILayoutScope::Impl* activeScope(const UIWidgetTree& tree)
    {
        for (UILayoutScope::Impl* s = t_layoutScopes; s; s = s->prev)
            if (s->tree == &tree) return s;
        return nullptr;
    }

    // The element index of `id`, or -1. Checked against the element itself, so
    // an entry that went stale (an id rewritten under an open scope) is a miss
    // and the caller walks, rather than an answer about the wrong element.
    // Inlined into every memo lookup: measurably faster with GCC/Clang. Left
    // to MSVC's own judgement (not measured separately on Windows).
#if defined(__GNUC__) || defined(__clang__)
    inline __attribute__((always_inline))
#endif
    int scopedIndexOf(const UILayoutScope::Impl& s, int id)
    {
        int i = -1;
        if (!s.denseIndex.empty())
        {
            if (id < 0 || static_cast<std::size_t>(id) >= s.denseIndex.size()) return -1;
            i = s.denseIndex[static_cast<std::size_t>(id)];
            if (i < 0) return -1;
        }
        else
        {
            const auto it = s.index.find(id);
            if (it == s.index.end()) return -1;
            i = it->second;
        }
        const UIElement* e = s.elems[static_cast<std::size_t>(i)];
        return e && e->id == id ? i : -1;
    }

    const UILayoutScope::Impl::Range* kidsOf(const UILayoutScope::Impl& s, int parentId)
    {
        if (!s.denseKids.empty())
            return parentId >= 0 && static_cast<std::size_t>(parentId) < s.denseKids.size()
                ? &s.denseKids[static_cast<std::size_t>(parentId)] : nullptr;
        const auto it = s.kids.find(parentId);
        return it == s.kids.end() ? nullptr : &it->second;
    }

    const UIElement* scopedFind(const UIWidgetTree& tree, int id)
    {
        const UILayoutScope::Impl* s = activeScope(tree);
        if (!s) return nullptr;
        const int i = scopedIndexOf(*s, id);
        return i >= 0 ? s->elems[static_cast<std::size_t>(i)] : nullptr;
    }

    bool scopedChildren(const UIWidgetTree& tree, int parentId,
                        const UIElement* const*& outKids, int& outCount)
    {
        const UILayoutScope::Impl* s = activeScope(tree);
        if (!s) return false;
        const UILayoutScope::Impl::Range* r = kidsOf(*s, parentId);
        outKids  = r ? s->order.data() + r->begin : nullptr;
        outCount = r ? r->count : 0;
        return true;
    }

    bool scopedChildIndex(const UIWidgetTree& tree, int parentId, int childId, int& out)
    {
        const UILayoutScope::Impl* s = activeScope(tree);
        if (!s) return false;
        const int i = scopedIndexOf(*s, childId);
        if (i < 0) return false;
        out = s->elems[static_cast<std::size_t>(i)]->parentId == parentId
            ? s->childPos[static_cast<std::size_t>(i)] : -1;
        return true;
    }

    bool scopedChildCount(const UIWidgetTree& tree, int parentId, int& out)
    {
        const UILayoutScope::Impl* s = activeScope(tree);
        if (!s) return false;
        const UILayoutScope::Impl::Range* r = kidsOf(*s, parentId);
        out = r ? r->count : 0;
        return true;
    }

    bool sameCanvas(const UILayoutScope::Impl& s, const UIWidgetCanvas* canvas)
    {
        if (!canvas) return !s.hasCanvas;
        return s.hasCanvas &&
               canvas->scaleX == s.canvas.scaleX && canvas->scaleY == s.canvas.scaleY &&
               canvas->width  == s.canvas.width  && canvas->height == s.canvas.height &&
               canvas->safeLeft  == s.canvas.safeLeft  && canvas->safeTop    == s.canvas.safeTop &&
               canvas->safeRight == s.canvas.safeRight && canvas->safeBottom == s.canvas.safeBottom;
    }

    LayoutMemo* memoFor(const UIWidgetTree& tree, const UIElement& e,
                        const UIWidgetCanvas* canvas, bool canvasMatters)
    {
        UILayoutScope::Impl* s = activeScope(tree);
        if (!s || !s->values) return nullptr;
        if (canvasMatters && !sameCanvas(*s, canvas)) return nullptr;
        return memoIn(*s, e);
    }

    // True when element `i` or one above it was marked dirty after `at`.
    bool staleSince(const UILayoutScope::Impl& s, int i, uint32_t at)
    {
        if (at > s.lastDirty || s.dirtyAt.empty()) return false;
        for (std::size_t guard = 0; i >= 0 && guard <= s.elems.size(); ++guard)
        {
            if (s.dirtyAt[static_cast<std::size_t>(i)] > at) return true;
            i = s.parentIdx[static_cast<std::size_t>(i)];
        }
        return false;
    }

    // Only reached while auto-size has marked something dirty.
    void restartIfStale(UILayoutScope::Impl& s, int i, LayoutMemo& m)
    {
        uint32_t& at = s.memoAt[static_cast<std::size_t>(i)];
        if (!m.have) at = s.stamp;   // nothing in it yet: it starts now
        else if (staleSince(s, i, at)) { m = LayoutMemo{}; m.gen = s.gen; at = s.stamp; }
    }

    LayoutMemo* memoIn(UILayoutScope::Impl& s, const UIElement& e)
    {
        const int i = scopedIndexOf(s, e.id);
        // An element that is not THIS tree's (a copy, a probe the caller made
        // up) shares nothing with the table.
        if (i < 0 || s.elems[static_cast<std::size_t>(i)] != &e) return nullptr;
        LayoutMemo& m = s.memo[static_cast<std::size_t>(i)];
        if (m.gen != s.gen)
        {
            m = LayoutMemo{}; m.gen = s.gen;
            if (!s.memoAt.empty()) s.memoAt[static_cast<std::size_t>(i)] = s.stamp;
        }
        else if (s.lastDirty != 0) restartIfStale(s, i, m);
        return &m;
    }

    UILayoutScope::Impl* memoScope(const UIWidgetTree& tree, const UIWidgetCanvas* canvas)
    {
        UILayoutScope::Impl* s = activeScope(tree);
        return s && s->values && sameCanvas(*s, canvas) ? s : nullptr;
    }

    const GridSolved* scopedGrid(const UIWidgetTree& tree, const UIGrid& grid,
                                 const UIWidgetCanvas* canvas)
    {
        if (!memoFor(tree, grid, canvas, true)) return nullptr;
        UILayoutScope::Impl& s = *activeScope(tree);
        const int i = scopedIndexOf(s, grid.id);
        auto it = s.grids.find(i);
        if (it != s.grids.end() && s.lastDirty != 0 && staleSince(s, i, s.gridAt[i]))
        { s.grids.erase(it); it = s.grids.end(); }
        // Solved BEFORE it goes into the map: the solve asks for the grid's own
        // rect, which may solve an enclosing grid and insert that one first.
        if (it == s.grids.end())
        {
            const uint32_t at = s.stamp;
            GridSolved g = solveGrid(tree, grid, canvas);
            it = s.grids.insert_or_assign(i, std::move(g)).first;
            s.gridAt[i] = at;
        }
        return &it->second;
    }
}

UILayoutScope::UILayoutScope(const UIWidgetTree& tree, const UIWidgetCanvas* canvas)
    : m_impl(std::make_unique<Impl>())
{
    Impl& s = *m_impl;
    s.tree = &tree;
    if (canvas) { s.hasCanvas = true; s.canvas = *canvas; }

    const std::size_t n = tree.elements.size();
    s.elems.resize(n);
    s.childPos.assign(n, -1);
    int maxId = -1, maxParent = -1;
    bool negative = false;
    for (std::size_t i = 0; i < n; ++i)
    {
        const UIElement* e = tree.elements[i].get();
        s.elems[i] = e;
        if (!e) continue;
        maxId = std::max(maxId, e->id);
        maxParent = std::max(maxParent, e->parentId);
        negative |= e->id < 0 || e->parentId < 0;
    }
    // Dense when the largest id is within a few times the element count (ids
    // come from a counter, so they nearly always are): plain arrays indexed by
    // id instead of hash maps, which are a heap node per entry, rebuilt every
    // frame, and a probe per question. First element with an id wins, exactly
    // as `index` (emplace) decides. A parent id past the largest element id
    // (a parent that is not in the tree) is still a valid key.
    const int top = std::max(maxId, maxParent);
    if (!negative && top >= 0 && static_cast<std::size_t>(top) <= 8 * n + 4096)
    {
        s.denseIndex.assign(static_cast<std::size_t>(top) + 1, -1);
        s.denseKids.assign(static_cast<std::size_t>(top) + 1, Impl::Range{});
        for (std::size_t i = 0; i < n; ++i)
            if (const UIElement* e = s.elems[i])
            {
                if (s.denseIndex[static_cast<std::size_t>(e->id)] < 0)
                    s.denseIndex[static_cast<std::size_t>(e->id)] = static_cast<int>(i);
                ++s.denseKids[static_cast<std::size_t>(e->parentId)].count;
            }
        int at = 0;
        for (Impl::Range& r : s.denseKids) { r.begin = at; at += r.count; r.count = 0; }
        s.order.resize(static_cast<std::size_t>(at));
        for (std::size_t i = 0; i < n; ++i)
            if (const UIElement* e = s.elems[i])
            {
                Impl::Range& r = s.denseKids[static_cast<std::size_t>(e->parentId)];
                s.childPos[i] = r.count;
                s.order[static_cast<std::size_t>(r.begin + r.count++)] = e;
            }
    }
    else
    {
        s.index.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            if (const UIElement* e = s.elems[i])
            {
                s.index.emplace(e->id, static_cast<int>(i));
                ++s.kids[e->parentId].count;
            }
        int at = 0;
        for (auto& [parentId, r] : s.kids) { r.begin = at; at += r.count; r.count = 0; }
        s.order.resize(static_cast<std::size_t>(at));
        for (std::size_t i = 0; i < n; ++i)
            if (const UIElement* e = s.elems[i])
            {
                Impl::Range& r = s.kids[e->parentId];
                s.childPos[i] = r.count;
                s.order[static_cast<std::size_t>(r.begin + r.count++)] = e;
            }
    }

    s.prev = t_layoutScopes;
    t_layoutScopes = &s;
}

UILayoutScope::~UILayoutScope()
{
    // Scopes close in reverse order of opening; unlinking from the middle is
    // only the defensive answer to one that did not.
    for (Impl** link = &t_layoutScopes; *link; link = &(*link)->prev)
        if (*link == m_impl.get()) { *link = m_impl->prev; break; }
}

void UILayoutScope::memoizeValues(bool reuseAutoSize)
{
    const bool reuse = reuseAutoSize && m_impl->kept &&
                       m_impl->memo.size() == m_impl->elems.size();
    m_impl->kept = false;
    m_impl->values = true;
    if (reuse) return;
    m_impl->lastDirty = 0;   // every entry starts over below; nothing is stale
    m_impl->memo.assign(m_impl->elems.size(), LayoutMemo{});
    m_impl->forgetValues();
}

namespace
{
    // Auto-size WRITES sizes, one element at a time, and the next element's
    // rect may depend on the size just written (a box stacks its children by
    // their sizes). So it may not run on a frozen memo — but in a steady frame
    // almost no write changes anything, and re-solving every rect up its whole
    // parent chain for nothing was most of what a frame cost.
    //
    // So auto-size BORROWS the memo of a structure scope on its canvas: values
    // are remembered, and every write that changes a size forgets all of them
    // at once (forgetValues, O(1)). Sizes are the only layout input auto-size
    // and the element overrides write; a frame where nothing moved solves each
    // rect once. Lent and taken back here, so callers see a structure scope
    // before and after, exactly as they opened it.
    struct BorrowedMemo
    {
        UILayoutScope::Impl* s = nullptr;
        BorrowedMemo(const UIWidgetTree& tree, const UIWidgetCanvas* canvas)
        {
            UILayoutScope::Impl* a = activeScope(tree);
            if (!a || a->values || !sameCanvas(*a, canvas)) return;
            s = a;
            s->values = true;
            s->memo.assign(s->elems.size(), LayoutMemo{});
            s->forgetValues();
            // Only auto-size marks parts dirty, so only it needs the parents.
            const std::size_t n = s->elems.size();
            s->dirtyAt.assign(n, 0u);
            s->memoAt.assign(n, 0u);
            s->stamp = s->lastDirty = 0;
            s->parentIdx.assign(n, -1);
            for (std::size_t i = 0; i < n; ++i)
                if (const UIElement* e = s->elems[i]; e && e->parentId != 0)
                    s->parentIdx[i] = scopedIndexOf(*s, e->parentId);
        }
        ~BorrowedMemo()
        {
            if (!s) return;
            // Off for everyone else, but kept: every write auto-size made went
            // through wrote(), so what is left is true of the tree as it now
            // is, and memoizeValues(true) can take it over.
            s->values = false;
            s->kept = true;
        }
        // `e`'s size was written. If it changed, what depends on it is forgotten:
        // its own subtree (anchored to its rect), and when its parent lays its
        // children out, the parent's whole subtree (the siblings move). Nothing
        // above or beside that reads a child's size — a container that sizes
        // itself to its content writes that size later, through here as well.
        // Forgetting everything instead made the first frame of a new widget,
        // where nearly every text measures itself, quadratic.
        void wrote(const UIElement& e, float before, float after) const
        {
            if (!s || before == after) return;
            int root = scopedIndexOf(*s, e.id);
            if (root < 0 || s->elems[static_cast<std::size_t>(root)] != &e)
            { s->forgetValues(); return; }   // not this tree's element: play safe
            if (const int pi = s->parentIdx[static_cast<std::size_t>(root)];
                pi >= 0 && s->elems[static_cast<std::size_t>(pi)]->laysOutChildren())
                root = pi;
            s->dirtyAt[static_cast<std::size_t>(root)] = ++s->stamp;
            s->lastDirty = s->stamp;
        }
    };
}

namespace
{
void uiElementUnitScaleWalk(const UIWidgetTree& tree, const UIElement& e,
                            float& outScaleX, float& outScaleY, const UIWidgetCanvas* canvas)
{
    outScaleX = outScaleY = 1.0f;
    // Nearest WidgetRef above this element, if any.
    int guard = 0;
    const UIElement* cur = &e;
    while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
    {
        const UIElement* p = tree.find(cur->parentId);
        if (!p) return;
        if (const auto* ref = uiCast<UIWidgetRef>(p))
        {
            if (ref->contentW <= 0.0f || ref->contentH <= 0.0f) return;
            // The ref's rect is that widget's screen, and its own scale mode
            // decides how its canvas meets it — the same call the real screen
            // goes through. Its rect already carries any scaling from a
            // WidgetRef further up, so this one factor is the whole story.
            // No display scale here on purpose: r is in the HOST's canvas
            // units, and the host's own factor already carries it (see the
            // note on uiResolveCanvasFor).
            const UIWidgetRect r = uiElementRect(tree, *ref, canvas);
            const UIWidgetCanvas sub = uiResolveCanvasFor(ref->contentW, ref->contentH,
                                                          ref->contentMode, r.w, r.h);
            outScaleX = sub.scaleX;
            outScaleY = sub.scaleY;
            return;
        }
        cur = p;
    }
}
}

void uiElementUnitScale(const UIWidgetTree& tree, const UIElement& e,
                        float& outScaleX, float& outScaleY, const UIWidgetCanvas* canvas)
{
    LayoutMemo* m = memoFor(tree, e, canvas, true);
    if (m && (m->have & LayoutMemo::kScale))
    {
        outScaleX = m->scaleX; outScaleY = m->scaleY;
        return;
    }
    uiElementUnitScaleWalk(tree, e, outScaleX, outScaleY, canvas);
    if (m) { m->scaleX = outScaleX; m->scaleY = outScaleY; m->have |= LayoutMemo::kScale; }
}

void uiGridTracks(const UIWidgetTree& tree, const UIGrid& grid,
                  const UIWidgetCanvas* canvas,
                  std::vector<float>& outColumns, std::vector<float>& outRows)
{
    const GridSolved g = solveGrid(tree, grid, canvas);
    outColumns = g.colSize;
    outRows    = g.rowSize;
}

namespace
{
    // The floor and the ceiling, applied to the FINISHED rectangle. Every way an
    // element can get a rect runs through here, which is the point: the bound has
    // to hold for a box's child (whose size field the box ignores) and for a
    // stretched anchor (whose size field is a negative inset) just as much as for
    // an element that places itself.
    //
    // The bounds are in the element's own units, the rect is in canvas pixels, so
    // one conversion each. Where a bound bites, the element keeps its PIVOT where
    // it was — a centred element stays centred, a left-pinned one keeps its left
    // edge. And the floor is applied after the ceiling, so a max below a min
    // loses: "never smaller than this" is the promise a layout can keep.
    void applySizeBounds(const UIWidgetTree& tree, const UIElement& e,
                         const UIWidgetCanvas* canvas, UIWidgetRect& r)
    {
        if (e.minSizeX <= 0.0f && e.minSizeY <= 0.0f &&
            e.maxSizeX <= 0.0f && e.maxSizeY <= 0.0f) return;
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, e, us, vs, canvas);
        const auto bound = [](float extent, float lo, float hi)
        {
            if (hi > 0.0f && extent > hi) extent = hi;
            if (lo > 0.0f && extent < lo) extent = lo;
            return extent;
        };
        const float w = bound(r.w, e.minSizeX * us, e.maxSizeX * us);
        const float h = bound(r.h, e.minSizeY * vs, e.maxSizeY * vs);
        r.x += (r.w - w) * e.pivotX;
        r.y += (r.h - h) * e.pivotY;
        r.w = w;
        r.h = h;
    }
}

namespace
{
    // How many rect solves are nested on this thread. A rect asks its parent's
    // rect (parentRectOf, and every slot walk), so the nesting is the parent
    // chain; a hand-edited file that makes the chain a cycle would otherwise
    // recurse until the stack is gone.
    thread_local std::size_t t_rectNesting = 0;
    struct RectNesting
    {
        RectNesting()  { ++t_rectNesting; }
        ~RectNesting() { --t_rectNesting; }
    };
}

UIWidgetRect uiElementRect(const UIWidgetTree& tree, const UIElement& e,
                           const UIWidgetCanvas* canvas)
{
    // Inside a scope with values memoized, a rect is solved once: the parent
    // chain every child walks up is then one lookup per step, not a solve.
    LayoutMemo* m = memoFor(tree, e, canvas, true);
    if (m && (m->have & LayoutMemo::kRect)) return m->rect;
    // Deeper than there are elements means the chain loops: the canvas, which
    // is what an element with no parent gets.
    if (t_rectNesting > tree.elements.size() + 1)
        return canvasRectOf(tree, canvas);
    const RectNesting nesting;
    UIWidgetRect r = uiElementRectUnbounded(tree, e, canvas);
    applySizeBounds(tree, e, canvas, r);
    if (e.type() == UIWidgetType::SafeArea)
    {
        // Clipped, not moved: whatever of it lies in the cut-off margin goes,
        // and a safe area somebody made smaller than the screen stays that.
        const UIWidgetRect cr = canvasRectOf(tree, canvas);
        const float cw = cr.w, ch = cr.h;
        const float os = static_cast<const UISafeArea&>(e).overscan * 0.01f;
        const float x0 = std::max(r.x, cr.x + std::max(canvas ? canvas->safeLeft : 0.0f, cw * os));
        const float y0 = std::max(r.y, cr.y + std::max(canvas ? canvas->safeTop  : 0.0f, ch * os));
        const float x1 = std::min(r.x + r.w, cr.x + cw - std::max(canvas ? canvas->safeRight  : 0.0f, cw * os));
        const float y1 = std::min(r.y + r.h, cr.y + ch - std::max(canvas ? canvas->safeBottom : 0.0f, ch * os));
        r = { x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0) };
    }
    if (m) { m->rect = r; m->have |= LayoutMemo::kRect; }
    return r;
}

namespace
{
    UIWidgetRect rectUnboundedWalk(const UIWidgetTree& tree, const UIElement& e,
                                   const UIWidgetCanvas* canvas);
}

// Split out so the bound is applied in exactly one place instead of at each of
// the seven ways out of this walk.
UIWidgetRect uiElementRectUnbounded(const UIWidgetTree& tree, const UIElement& e,
                                    const UIWidgetCanvas* canvas)
{
    // A box or a wrap box may already have written this one while placing a
    // sibling (see boxSlotRect).
    LayoutMemo* m = memoFor(tree, e, canvas, true);
    if (m && (m->have & LayoutMemo::kUnbounded)) return m->unbounded;
    const UIWidgetRect r = rectUnboundedWalk(tree, e, canvas);
    if (m) { m->unbounded = r; m->have |= LayoutMemo::kUnbounded; }
    return r;
}

namespace
{
UIWidgetRect rectUnboundedWalk(const UIWidgetTree& tree, const UIElement& e,
                               const UIWidgetCanvas* canvas)
{
    // A child of a layout container does not place itself: the box does, and
    // the child's own anchors and position are not consulted at all.
    if (e.parentId != 0)
        if (const UIElement* p = tree.find(e.parentId); p && p->laysOutChildren())
        {
            // Three walks, because they are three different questions. A box
            // stacks along one axis; a list places by ITEM INDEX (the rows
            // before this one do not exist); a wrap box runs and breaks.
            if (const auto* lv = uiCast<UIListView>(p))
                return listSlotRect(tree, *lv, e, canvas);
            if (const auto* wb = uiCast<UIWrapBox>(p))
                return wrapSlotRect(tree, *wb, &e, canvas);
            if (const auto* gr = uiCast<UIGrid>(p))
                return gridSlotRect(tree, *gr, e, canvas);
            if (const auto* tb = uiCast<UITabBox>(p))
                return tabSlotRect(tree, *tb, canvas);
            if (const auto* sp = uiCast<UISplitter>(p))
                return splitSlotRect(tree, *sp, e, canvas);
            if (const auto* ac = uiCast<UIAccordion>(p))
                return accordionSlotRect(tree, *ac, e, canvas);
            return boxSlotRect(tree, *p, e, canvas);
        }

    const UIWidgetRect parent = parentRectOf(tree, e, canvas);
    const float lox = parent.x + e.anchorMinX * parent.w;
    const float hix = parent.x + e.anchorMaxX * parent.w;
    const float loy = parent.y + e.anchorMinY * parent.h;
    const float hiy = parent.y + e.anchorMaxY * parent.h;

    // Inside an embedded widget the element's own numbers are in THAT widget's
    // units; the anchors are fractions and need no conversion.
    float us = 1.0f, vs = 1.0f;
    uiElementUnitScale(tree, e, us, vs, canvas);

    UIWidgetRect r;
    solveAxis(lox, hix, e.posX * us, e.sizeX * us, e.pivotX, r.x, r.w);
    solveAxis(loy, hiy, e.posY * vs, e.sizeY * vs, e.pivotY, r.y, r.h);
    return r;
}
}

// left = pos - pivot*size and right = -left - size, from solveAxis with the
// span divided out. Both are the distance from the anchored edge inward, so a
// margin of 20 on each side is (20, 20) whatever the parent's width is.
void uiAnchorInsetsX(const UIElement& e, float& left, float& right)
{
    left  = e.posX - e.pivotX * e.sizeX;
    right = -left - e.sizeX;
}
void uiAnchorInsetsY(const UIElement& e, float& top, float& bottom)
{
    top    = e.posY - e.pivotY * e.sizeY;
    bottom = -top - e.sizeY;
}
void uiSetAnchorInsetsX(UIElement& e, float left, float right)
{
    e.sizeX = -(left + right);
    e.posX  = left + e.pivotX * e.sizeX;
}
void uiSetAnchorInsetsY(UIElement& e, float top, float bottom)
{
    e.sizeY = -(top + bottom);
    e.posY  = top + e.pivotY * e.sizeY;
}

std::vector<const UIThemeStyle*> uiThemeStylesFor(const UIElement& e, const UITheme& theme)
{
    std::vector<const UIThemeStyle*> out;
    if (!e.themeStyled) return out;
    // CSS's specificity, and in CSS's order:
    //
    //   Button           a type selector      (0,0,1)   weakest
    //   Card             a class selector     (0,1,0)
    //   Button.success   both at once         (0,1,1)   strongest
    //
    // Which is why the tag comes LAST and not the name an element points at: a
    // variant of this very type says more about it than a look shared with
    // everything else that carries the same class. Getting this order from CSS
    // rather than inventing one is the point — an author who knows CSS already
    // knows what wins here.
    //
    // They LAYER, all three: a "Card" that names one colour leaves the rest to
    // the type's style, which is what a class means everywhere it exists. A name
    // that no longer resolves therefore costs the element nothing.
    const std::string type = e.typeName();
    if (const UIThemeStyle* s = theme.styleFor(type)) out.push_back(s);
    if (!e.themeStyle.empty())
        if (const UIThemeStyle* s = theme.styleFor(e.themeStyle)) out.push_back(s);
    if (!e.themeTag.empty())
        if (const UIThemeStyle* s = theme.styleFor(uiThemeSelector(type, e.themeTag)))
            out.push_back(s);
    return out;
}

std::vector<std::string> uiThemeDecidedProps(const UIElement& e, const UITheme& theme)
{
    std::vector<std::string> out;
    for (const UIThemeStyle* s : uiThemeStylesFor(e, theme))
        for (const auto& [prop, v] : s->values)
        {
            bool seen = false;
            for (const std::string& have : out) if (have == prop) seen = true;
            if (!seen) out.push_back(prop);
        }
    return out;
}

bool uiThemeValueFor(const UIElement& e, const UITheme& theme, UIThemeMode mode,
                     const std::string& prop, UIPropValue& out)
{
    const UIPropValue cur = e.getPropAny(prop);
    const std::string& bound = e.themeRoleFor(prop);

    // Decided somewhere else and locked against the theme — a component
    // parameter, most of the time. Not the same as no binding: no binding lets
    // the style answer, this one does not.
    if (bound == kUIThemeLiteral) return false;

    if (!bound.empty())
    {
        // WHAT a binding means is decided by the property's TYPE, not by the
        // stored name. One map carries all of them, so a colour, a text size and
        // a rounding are bound, saved and edited the same way.
        if (cur.type == UIPropType::Color)
        {
            const UIThemeRole role = uiThemeRoleFromName(bound);
            // A name that no longer resolves leaves the property alone rather
            // than painting it white: an element bound to a renamed role keeps
            // the last value it had, which is visible and fixable, instead of
            // vanishing. It does NOT fall through to the style either — the
            // binding is still there, it is only broken, and repainting it from
            // somewhere else would hide that.
            if (role == UIThemeRole::COUNT) return false;
            out = UIPropValue::ofColor(theme.colorFor(role, mode));
            return true;
        }
        if (cur.type == UIPropType::Float)
        {
            // WHICH scale the step is read from is the property's decision, not
            // the stored name's: all three vocabularies overlap ("Small" is in
            // two of them), so the name alone could never say. uiThemeScaleFor
            // is that rule, and the designer's role button asks the same one.
            const UIThemeScale scale = uiThemeScaleFor(prop);
            if (scale == UIThemeScale::Text)
            {
                const UIThemeTextLevel lvl = uiThemeTextLevelFromName(bound);
                if (lvl == UIThemeTextLevel::COUNT) return false;
                out = UIPropValue::ofFloat(theme.textSize[static_cast<int>(lvl)]);
                return true;
            }
            const UIThemeSize step = uiThemeSizeFromName(bound);
            if (step == UIThemeSize::COUNT) return false;
            const float* steps = scale == UIThemeScale::Spacing ? theme.spacing
                                                                : theme.radius;
            out = UIPropValue::ofFloat(steps[static_cast<int>(step)]);
            return true;
        }
        return false;
    }

    // The cascade, most specific LAST — so the last style that names this
    // property is the one that answers, and everything it does not name falls
    // through to the base underneath it.
    const UIThemeStyleValue* v = nullptr;
    for (const UIThemeStyle* s : uiThemeStylesFor(e, theme))
        if (const UIThemeStyleValue* hit = s->find(prop)) v = hit;
    if (!v) return false;
    // A style may name a property this type does not have — that is what lets
    // one named style cover a Panel and a Button at once. The type has to match
    // as well: a colour entry cannot decide a number.
    if (v->isColor && cur.type == UIPropType::Color)
    {
        const int mi = static_cast<int>(mode) < static_cast<int>(UIThemeMode::COUNT)
            ? static_cast<int>(mode) : 0;
        out = UIPropValue::ofColor(v->color[mi]);
        return true;
    }
    if (!v->isColor && cur.type == UIPropType::Float)
    {
        out = UIPropValue::ofFloat(v->number);
        return true;
    }
    return false;
}

int uiApplyTheme(UIElement& e, const UITheme& theme, UIThemeMode mode)
{
    int written = 0;
    auto write = [&](const std::string& prop)
    {
        UIPropValue v;
        if (!uiThemeValueFor(e, theme, mode, prop, v)) return;
        e.setPropAny(prop, v);
        ++written;
    };
    // Everything the element bound by hand…
    for (const auto& [prop, boundName] : e.themeRoles) write(prop);
    // …and then everything its styles decide that it did not bind itself. Each
    // property once, however many styles of the cascade named it — write() asks
    // uiThemeValueFor, which already knows which of them wins. The themeRoleFor
    // check is what keeps a bound property from being written twice, and it is
    // also why a binding beats the styles rather than the other way round.
    for (const std::string& prop : uiThemeDecidedProps(e, theme))
        if (e.themeRoleFor(prop).empty()) write(prop);
    return written;
}

int uiApplyTheme(UIWidgetTree& tree, const UITheme& theme, UIThemeMode mode)
{
    int written = 0;
    for (auto& ep : tree.elements)
        if (ep) written += uiApplyTheme(*ep, theme, mode);
    return written;
}

namespace
{
// Slot `i` of a per-frame label cache, set to `name` (or `fallback` when the
// name is empty). The string already standing there is reused, so a frame in
// which no name changed allocates nothing; the caller trims the cache to the
// child count afterwards.
void setCachedLabel(std::vector<std::string>& labels, std::size_t i,
                    const std::string& name, const char* fallback)
{
    if (i == labels.size()) labels.emplace_back();
    if (name.empty()) labels[i].assign(fallback);
    else              labels[i].assign(name);
}
}

void uiApplyAutoSize(UIWidgetTree& tree, const UIWidgetCanvas* canvas, float fontScale)
{
    // What each Tab Box's strip will SAY, refreshed before anything draws. The
    // labels are the page names, so renaming a page in the designer shows up on
    // its tab without a second field to keep in step.
    //
    // A cache, and only for the drawing: which page shows and which tab a click
    // hit are both answered from the tree itself (hidesChild, tabAtPoint), so
    // the worst a stale entry can cost is a label one frame old.
    for (auto& e : tree.elements)
    {
        auto* tabs = uiCast<UITabBox>(e.get());
        if (!tabs) continue;
        std::size_t pages = 0;
        forEachChild(tree, tabs->id, [&](const UIElement& c)
        {
            // An unnamed page still needs something on its tab, or the strip
            // grows a gap nobody can click with any confidence.
            setCachedLabel(tabs->tabLabels, pages++, c.name, "Page");
        });
        tabs->tabLabels.resize(pages);
    }

    // The measured extent, held between the element's floor and its ceiling. The
    // rect is bounded anyway (applySizeBounds), but the SIZE FIELD has to be too:
    // it is what a parent box adds up when it stacks its children, so a box that
    // measured itself twice as tall as its Max would push its siblings down by a
    // height it does not have.
    const auto held = [](const UIElement& e, float v, bool xAxis)
    {
        const float hi = xAxis ? e.maxSizeX : e.maxSizeY;
        const float lo = xAxis ? e.minSizeX : e.minSizeY;
        if (hi > 0.0f && v > hi) v = hi;
        return lo > 0.0f ? std::max(lo, v) : v;
    };

    // The width handed over is the one the anchor already decides. Where the
    // anchor is a point that is just the element's own size (nothing changes);
    // where it stretches, it is the span the parent gives it, which is what a
    // wrapping text has to be measured against.
    const BorrowedMemo memo(tree, canvas);
    for (auto& e : tree.elements)
    {
        if (!e) continue;
        const float wasX = e->sizeX, wasY = e->sizeY;
        // The width is handed over in the element's OWN units: it measures its
        // content in those (a font size is authored there), and inside an
        // embedded widget the resolved rect is in the host's units instead.
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, *e, us, vs, canvas);
        e->applyAutoSize(uiElementRect(tree, *e, canvas).w / std::max(1e-4f, us), fontScale);
        // …and the floor and the ceiling apply to what it just wrote, exactly
        // as they do to a container that measured itself. ONLY to the axes the
        // element actually measures: on an authored axis the size field is the
        // author's number (or, under a stretching anchor, an inset rather than
        // a width), and clamping that would rewrite a file nobody edited.
        const int axes = e->autoSizedAxes();
        if (axes & UIElement::kAxisX) e->sizeX = held(*e, e->sizeX, true);
        if (axes & UIElement::kAxisY) e->sizeY = held(*e, e->sizeY, false);
        memo.wrote(*e, wasX, e->sizeX);
        memo.wrote(*e, wasY, e->sizeY);
    }

    // Then the containers that size themselves to what is in them, INNERMOST
    // FIRST: a box that holds a box has to be measured after the one inside it
    // has found its own size, or it would measure last frame's.
    std::vector<std::pair<int, UIBoxBase*>> boxes;   // (depth, box)
    for (auto& ep : tree.elements)
    {
        auto* box = uiCast<UIBoxBase>(ep.get());
        if (!box || !box->sizeToContent) continue;
        int depth = 0, guard = 0;
        for (const UIElement* c = box;
             c->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1;)
        {
            const UIElement* p = tree.find(c->parentId);
            if (!p) break;
            ++depth; c = p;
        }
        boxes.emplace_back(depth, box);
    }
    std::sort(boxes.begin(), boxes.end(),
              [](const auto& a, const auto& b){ return a.first > b.first; });

    for (auto& [depth, box] : boxes)
    {
        // A wrap box is measured by WRAPPING, not by stacking — and only on the
        // height. Its width is what the children are wrapped against, so
        // measuring that from them would be the question answering itself.
        if (auto* wb = uiCast<UIWrapBox>(box))
        {
            float content = 0.0f;
            wrapSlotRect(tree, *wb, nullptr, canvas, &content);
            float wus = 1.0f, wvs = 1.0f;
            uiElementUnitScale(tree, *wb, wus, wvs, canvas);
            const float wasY = wb->sizeY;
            wb->sizeY = held(*wb, content / std::max(1e-4f, wvs) + wb->insetTop() + wb->insetBottom(), false);
            memo.wrote(*wb, wasY, wb->sizeY);
            continue;
        }
        // A grid is measured by its TRACKS. Fixed and `auto` ones add up;
        // weighted ones count as nothing, exactly as a filling child counts as
        // nothing when a box measures itself — a share of the leftover is what
        // this is trying to compute.
        if (auto* gr = uiCast<UIGrid>(box))
        {
            const GridSolved sg = solveGrid(tree, *gr, canvas);
            float gus = 1.0f, gvs = 1.0f;
            uiElementUnitScale(tree, *gr, gus, gvs, canvas);
            const float wasX = gr->sizeX, wasY = gr->sizeY;
            gr->sizeX = held(*gr, sg.contentW / std::max(1e-4f, gus) + gr->insetLeft() + gr->insetRight(), true);
            gr->sizeY = held(*gr, sg.contentH / std::max(1e-4f, gvs) + gr->insetTop() + gr->insetBottom(), false);
            memo.wrote(*gr, wasX, gr->sizeX);
            memo.wrote(*gr, wasY, gr->sizeY);
            continue;
        }
        const bool  vert = box->stacksVertically();
        const float gap  = std::max(0.0f, box->spacing);
        float along = 0.0f, across = 0.0f;
        int   count = 0;
        forEachChild(tree, box->id, [&](const UIElement& cp)
        {
            if (!cp.visible) return;
            ++count;
            // A filling child's size IS the leftover this is computing, so it
            // contributes nothing along the axis — across it still counts. The
            // slot margins are part of the child's cost on both axes, exactly
            // as boxSlotRect charges them.
            if (cp.slotFill <= 0.0f) along += vert ? cp.sizeY + slotPadY(cp)
                                                   : cp.sizeX + slotPadX(cp);
            across = std::max(across, vert ? cp.sizeX + slotPadX(cp)
                                           : cp.sizeY + slotPadY(cp));
        });
        if (count > 1) along += gap * static_cast<float>(count - 1);
        const float w = (vert ? across : along) + box->insetLeft() + box->insetRight();
        const float h = (vert ? along : across) + box->insetTop() + box->insetBottom();
        const float wasX = box->sizeX, wasY = box->sizeY;
        box->sizeX = held(*box, w, true);
        box->sizeY = held(*box, h, false);
        memo.wrote(*box, wasX, box->sizeX);
        memo.wrote(*box, wasY, box->sizeY);
    }
}

namespace
{
    struct ClipEdges { float x0, y0, x1, y1; };

    // The clip `p` hands its children: its own rect when it clips (less a
    // header band it keeps), cut by what everything above it hands down.
    // Kept as edges, so the order the clips are met in cannot change the
    // result — which is what lets each element's answer be remembered and
    // reused by all of its children.
    bool childClipOf(const UIWidgetTree& tree, const UIElement& p,
                     const UIWidgetCanvas* canvas, ClipEdges& out, int depth)
    {
        LayoutMemo* m = memoFor(tree, p, canvas, true);
        std::array<float, 4>* slot = nullptr;
        if (m)
        {
            UILayoutScope::Impl& sc = *activeScope(tree);
            if (sc.clipEdges.size() != sc.memo.size()) sc.clipEdges.assign(sc.memo.size(), {});
            slot = &sc.clipEdges[static_cast<std::size_t>(m - sc.memo.data())];
            if (m->have & LayoutMemo::kChildClip)
            {
                out = { (*slot)[0], (*slot)[1], (*slot)[2], (*slot)[3] };
                return (m->bits & LayoutMemo::kBitClip) != 0;
            }
        }
        bool any = false;
        ClipEdges acc{};
        if (p.clipChildren)
        {
            UIWidgetRect r = uiElementRect(tree, p, canvas);
            // A parent may keep a band of its own rect for itself — a table's
            // header is the one that does. Its children are cut off BELOW that
            // band, or a row scrolled half out of view paints over the titles.
            if (const float ti = p.childClipTopInset(); ti > 0.0f)
            {
                float pus = 1.0f, pvs = 1.0f;
                uiElementUnitScale(tree, p, pus, pvs, canvas);
                const float d = std::min(ti * pvs, r.h);
                r.y += d;
                r.h  = std::max(0.0f, r.h - d);
            }
            acc = { r.x, r.y, r.x + r.w, r.y + r.h };
            any = true;
        }
        // Bounded by the element count, so a cycle in a hand-edited file
        // cannot recurse forever.
        if (p.parentId != 0 && depth < static_cast<int>(tree.elements.size()))
            if (const UIElement* up = tree.find(p.parentId))
            {
                ClipEdges a{};
                if (childClipOf(tree, *up, canvas, a, depth + 1))
                {
                    if (!any) acc = a;
                    else acc = { std::max(acc.x0, a.x0), std::max(acc.y0, a.y0),
                                 std::min(acc.x1, a.x1), std::min(acc.y1, a.y1) };
                    any = true;
                }
            }
        if (m)
        {
            // The recursion above may have grown the table; find the slot again.
            UILayoutScope::Impl& sc = *activeScope(tree);
            slot = &sc.clipEdges[static_cast<std::size_t>(m - sc.memo.data())];
            *slot = { acc.x0, acc.y0, acc.x1, acc.y1 };
            if (any) m->bits |= LayoutMemo::kBitClip; else m->bits = static_cast<uint8_t>(m->bits & ~LayoutMemo::kBitClip);
            m->have |= LayoutMemo::kChildClip;
        }
        out = acc;
        return any;
    }

    // Whether `p` or anything above it is turned.
    bool chainRotates(const UIWidgetTree& tree, const UIElement& p, int depth)
    {
        LayoutMemo* m = memoFor(tree, p, nullptr, false);
        if (m && (m->have & LayoutMemo::kChainRot)) return (m->bits & LayoutMemo::kBitRot) != 0;
        // Exactly zero, not "small": a chain of tiny angles still adds up to
        // one the full walk below has to see.
        bool rot = p.rotation != 0.0f;
        if (!rot && p.parentId != 0 && depth < static_cast<int>(tree.elements.size()))
            if (const UIElement* up = tree.find(p.parentId))
                rot = chainRotates(tree, *up, depth + 1);
        if (m)
        {
            if (rot) m->bits |= LayoutMemo::kBitRot; else m->bits = static_cast<uint8_t>(m->bits & ~LayoutMemo::kBitRot);
            m->have |= LayoutMemo::kChainRot;
        }
        return rot;
    }
}

bool uiElementClipRect(const UIWidgetTree& tree, const UIElement& e,
                       UIWidgetRect& out, const UIWidgetCanvas* canvas)
{
    bool any = false;
    ClipEdges acc{};
    // A text field clips its OWN content, without anyone having to tick a box:
    // text longer than the field scrolls sideways under the caret, and glyphs
    // that scrolled out have to stop at the edge instead of spilling across
    // whatever sits next to the field.
    if (e.type() == UIWidgetType::TextInput)
    {
        const UIWidgetRect r = uiElementRect(tree, e, canvas);
        acc = { r.x, r.y, r.x + r.w, r.y + r.h };
        any = true;
    }
    if (e.parentId != 0)
        if (const UIElement* p = tree.find(e.parentId))
        {
            ClipEdges a{};
            if (childClipOf(tree, *p, canvas, a, 0))
            {
                if (!any) acc = a;
                else acc = { std::max(acc.x0, a.x0), std::max(acc.y0, a.y0),
                             std::min(acc.x1, a.x1), std::min(acc.y1, a.y1) };
                any = true;
            }
        }
    if (any) out = { acc.x0, acc.y0, acc.x1 - acc.x0, acc.y1 - acc.y0 };
    return any;
}

// ── Snapping and alignment guides (docs/he-apps-plan.md D4) ──────────────────

std::vector<UISnapLine> uiSnapCandidates(const UIWidgetTree& tree, const UIElement& e,
                                         const UIWidgetCanvas* canvas)
{
    std::vector<UISnapLine> out;
    // Three lines per axis for every rect that offers itself: the two edges and
    // the middle. Six per neighbour, and the same six for the parent — an
    // element centred in its panel is as much an alignment as one flush to a
    // sibling's edge, and both fall out of the same push.
    const auto push = [&out](const UIWidgetRect& r, int id)
    {
        out.push_back({ r.x,                 true,  false, id });
        out.push_back({ r.x + r.w * 0.5f,    true,  true,  id });
        out.push_back({ r.x + r.w,           true,  false, id });
        out.push_back({ r.y,                 false, false, id });
        out.push_back({ r.y + r.h * 0.5f,    false, true,  id });
        out.push_back({ r.y + r.h,           false, false, id });
    };

    // The frame around it: the parent's rect, or the canvas when it is a root.
    if (e.parentId != 0)
    {
        if (const UIElement* p = tree.find(e.parentId))
            push(uiElementRect(tree, *p, canvas), 0);
    }
    else
    {
        push(canvasRectOf(tree, canvas), 0);
    }

    for (const auto& sp : tree.elements)
    {
        if (!sp || sp->id == e.id || sp->parentId != e.parentId) continue;
        // Only what is on screen. The designer paints the same set, and a guide
        // snapping to a hidden page would be the editor lining an element up
        // with something nobody can see.
        if (!uiElementEffectiveVisible(tree, *sp)) continue;
        push(uiElementRect(tree, *sp, canvas), sp->id);
    }
    return out;
}

UISnapResult uiSnapDelta(const UIWidgetRect& rect, const std::vector<UISnapLine>& candidates,
                         float threshold, int maskX, int maskY)
{
    UISnapResult res;
    if (threshold <= 0.0f) return res;

    // The rect's own three lines per axis, in mask-bit order.
    const float ownX[3] = { rect.x, rect.x + rect.w * 0.5f, rect.x + rect.w };
    const float ownY[3] = { rect.y, rect.y + rect.h * 0.5f, rect.y + rect.h };
    const int   bits[3] = { kUISnapMin, kUISnapCenter, kUISnapMax };

    float bestX = threshold, bestY = threshold;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        const UISnapLine& L = candidates[i];
        const float* own = L.vertical ? ownX : ownY;
        const int    m   = L.vertical ? maskX : maskY;
        for (int k = 0; k < 3; ++k)
        {
            if (!(m & bits[k])) continue;
            const float d = L.pos - own[k];
            const float a = std::abs(d);
            // Strictly nearer, so the first candidate in the list wins a tie —
            // and the parent's lines come first, which is the frame an author
            // means when a neighbour happens to sit on the same coordinate.
            if (L.vertical) { if (a < bestX) { bestX = a; res.dx = d; res.lineX = static_cast<int>(i); } }
            else            { if (a < bestY) { bestY = a; res.dy = d; res.lineY = static_cast<int>(i); } }
        }
    }
    return res;
}

int uiChildIndexOf(const UIWidgetTree& tree, int parentId, int childId)
{
    // The fast place the header promised: a scope has every element's place
    // among its siblings in a table (CORE-601 — hidesChild asks this for every
    // element on every visibility walk).
    if (int scoped = -1; scopedChildIndex(tree, parentId, childId, scoped)) return scoped;
    int i = 0;
    for (const auto& ep : tree.elements)
    {
        if (!ep || ep->parentId != parentId) continue;
        if (ep->id == childId) return i;
        ++i;
    }
    return -1;
}

int uiChildCountOf(const UIWidgetTree& tree, int parentId)
{
    if (int scoped = 0; scopedChildCount(tree, parentId, scoped)) return scoped;
    int n = 0;
    for (const auto& ep : tree.elements)
        if (ep && ep->parentId == parentId) ++n;
    return n;
}

namespace
{
// `ancestorsLeft` bounds the climb: a parent chain longer than the tree has
// elements is a cycle from a hand-edited file, and ends the walk as "shown".
bool effectiveVisibleWalk(const UIWidgetTree& tree, const UIElement& e,
                          std::size_t ancestorsLeft)
{
    if (!e.visible) return false;
    if (e.parentId == 0) return true;
    LayoutMemo* m = memoFor(tree, e, nullptr, false);
    if (m && (m->have & LayoutMemo::kVisible)) return m->visible;
    const UIElement* p = tree.find(e.parentId);
    if (!p || ancestorsLeft == 0) return true;
    // …and whether the PARENT is showing it. A Tab Box hides every page but
    // one, and this is the single place that has to know, because everything
    // that asks "is this on screen" — the extract, the hit test, the designer —
    // already comes through here.
    const bool shown = !p->hidesChild(tree, e) &&
                       effectiveVisibleWalk(tree, *p, ancestorsLeft - 1);
    if (m) { m->visible = shown; m->have |= LayoutMemo::kVisible; }
    return shown;
}
}

bool uiElementEffectiveVisible(const UIWidgetTree& tree, const UIElement& e)
{
    return effectiveVisibleWalk(tree, e, tree.elements.size() + 1);
}

void uiUpdateScrollExtents(UIWidgetTree& tree)
{
    // Whether anything a rect depends on moved; if so, the values auto-size
    // left in an open scope are not true any more (memoizeValues(true)).
    bool moved = false;
    const auto setF = [&moved](float& field, float v) { moved |= field != v; field = v; };
    for (auto& bp : tree.elements)
    {
        // A list measures itself from its item COUNT, not from its children —
        // the whole point is that most of them are not there. Its clamp is the
        // scroll box's, though, so both end up at the same last line.
        if (auto* lv = uiCast<UIListView>(bp.get()))
        {
            setF(lv->contentExtent, lv->measuredExtent());
            setF(lv->scrollOffset, std::clamp(lv->scrollOffset, 0.0f, lv->maxScroll()));
            continue;
        }
        // A tree measures itself from the rows its folds leave visible — the
        // same idea as the list's count, with the fold state in the sum.
        if (auto* tv = uiCast<UITreeView>(bp.get()))
        {
            setF(tv->contentExtent, tv->measuredExtent());
            setF(tv->scrollOffset, std::clamp(tv->scrollOffset, 0.0f, tv->maxScroll()));
            continue;
        }
        // An accordion measures the same walk twice over: what its headings say
        // and how tall its bodies are is exactly what its content extent is
        // made of, so the caches render() draws from are filled HERE — after
        // auto-size, so a body that measured itself this frame is already the
        // right height, and before any rect is asked for.
        if (auto* acc = uiCast<UIAccordion>(bp.get()))
        {
            const std::vector<float> bodiesBefore = std::move(acc->sectionBodies);
            acc->sectionBodies.clear();
            std::size_t sections = 0;
            forEachChild(tree, acc->id, [&](const UIElement& cp)
            {
                // An unnamed section still needs something on its heading, or
                // the stack grows a band nobody can aim at with any confidence.
                setCachedLabel(acc->sectionLabels, sections++, cp.name, "Section");
                acc->sectionBodies.push_back(cp.sizeY);
            });
            acc->sectionLabels.resize(sections);
            moved |= acc->sectionBodies != bodiesBefore;
            const int n = static_cast<int>(acc->sectionBodies.size());
            if (n > UIAccordion::kMaxSections && !acc->warnedOverflow)
            {
                acc->warnedOverflow = true;
                HE_LOG_WARN(Widget, "Accordion '%s' has %d sections and Expanded is a "
                                    "32-bit mask: everything past the 32nd stays folded.",
                            acc->name.c_str(), n);
            }
            setF(acc->contentExtent, UIAccordion::contentHeight(
                acc->headerHeight, acc->spacing, acc->sectionBodies,
                acc->effectiveMask(n)));
            setF(acc->scrollOffset, std::clamp(acc->scrollOffset, 0.0f, acc->maxScroll()));
            continue;
        }
        auto* sb = uiCast<UIScrollBox>(bp.get());
        if (!sb) continue;
        // The stacked height of the visible children, in the same terms the
        // slot algorithm uses: own size unless the slot fills, plus the gaps.
        // A filling child cannot make the content taller than the box — that is
        // what filling MEANS — so it contributes nothing to the overflow.
        float total = 0.0f;
        int   count = 0;
        forEachChild(tree, sb->id, [&](const UIElement& cp)
        {
            if (!cp.visible) return;
            ++count;
            if (cp.slotFill <= 0.0f) total += cp.sizeY + slotPadY(cp);
        });
        if (count > 1) total += std::max(0.0f, sb->spacing) * static_cast<float>(count - 1);
        setF(sb->contentExtent, total);
        setF(sb->scrollOffset, std::clamp(sb->scrollOffset, 0.0f, sb->maxScroll()));
    }
    if (moved)
        if (UILayoutScope::Impl* s = activeScope(tree)) s->kept = false;
}

// Any element that says it scrolls — the scroll box and the list view today.
// Asking the element rather than testing its type is what keeps the wheel, the
// clamp and the layout from each growing their own list of the types that move.
bool uiScrollBy(UIWidgetTree& tree, int id, float delta)
{
    UIElement* e = tree.find(id);
    float* off = e ? e->scrollOffsetPtr() : nullptr;
    if (!off) return false;
    const float maxOff = e->maxScrollAmount();
    if (maxOff <= 0.0f) return false;
    const float before = *off;
    *off = std::clamp(before + delta, 0.0f, maxOff);
    // At either end the wheel belongs to whatever is behind this box.
    return *off != before;
}

float uiElementEffectiveOpacity(const UIWidgetTree& tree, const UIElement& e)
{
    LayoutMemo* m = memoFor(tree, e, nullptr, false);
    if (m && (m->have & LayoutMemo::kOpacity)) return m->opacity;
    const float a = uiElementEffectiveOpacityWalk(tree, e);
    if (m) { m->opacity = a; m->have |= LayoutMemo::kOpacity; }
    return a;
}

namespace
{
float uiElementEffectiveOpacityWalk(const UIWidgetTree& tree, const UIElement& e)
{
    float a = std::clamp(e.renderOpacity, 0.0f, 1.0f);
    // Iterative, not recursive: this runs per element per frame, and the guard
    // bounds a parent chain that a hand-edited file could have made cyclic.
    int guard = 0;
    const UIElement* cur = &e;
    while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
    {
        const UIElement* p = tree.find(cur->parentId);
        if (!p) break;
        a *= std::clamp(p->renderOpacity, 0.0f, 1.0f);
        cur = p;
    }
    return a;
}
}

namespace
{
constexpr float kPi = 3.14159265358979323846f;
}

bool uiElementRotation(const UIWidgetTree& tree, const UIElement& e,
                       UIRotation& out, const UIWidgetCanvas* canvas)
{
    // Anything to do at all? Almost every element in almost every widget
    // leaves here, from a remembered answer per element.
    if (e.rotation == 0.0f &&
        (e.parentId == 0 || [&]{ const UIElement* p = tree.find(e.parentId);
                                 return !p || !chainRotates(tree, *p, 0); }()))
        return false;
    float total = e.rotation;
    {
        int guard = 0;
        const UIElement* cur = &e;
        while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
        {
            const UIElement* p = tree.find(cur->parentId);
            if (!p) break;
            total += p->rotation;
            cur = p;
        }
        if (std::fabs(total) < 1e-4f && std::fabs(e.rotation) < 1e-4f)
        {
            // A chain that cancels out to zero degrees still MOVES the element
            // (two opposite rotations about different points are a
            // translation), so only a chain with no rotation at all is free.
            bool any = false;
            int g2 = 0;
            const UIElement* c2 = &e;
            while (c2->parentId != 0 && g2++ < static_cast<int>(tree.elements.size()) + 1)
            {
                const UIElement* p = tree.find(c2->parentId);
                if (!p) break;
                if (std::fabs(p->rotation) > 1e-4f) { any = true; break; }
                c2 = p;
            }
            if (!any) return false;
        }
    }

    const UIWidgetRect r = uiElementRect(tree, e, canvas);
    out.degrees = total;
    out.srcX = r.x + e.pivotX * r.w;
    out.srcY = r.y + e.pivotY * r.h;

    // Carry that pivot up through every rotating ancestor, innermost first —
    // each one turns it about its OWN pivot in the unrotated layout.
    float px = out.srcX, py = out.srcY;
    int guard = 0;
    const UIElement* cur = &e;
    while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
    {
        const UIElement* p = tree.find(cur->parentId);
        if (!p) break;
        if (std::fabs(p->rotation) > 1e-4f)
        {
            const UIWidgetRect pr = uiElementRect(tree, *p, canvas);
            const float ax = pr.x + p->pivotX * pr.w;
            const float ay = pr.y + p->pivotY * pr.h;
            const float a  = p->rotation * kPi / 180.0f;
            const float c = std::cos(a), s = std::sin(a);
            const float dx = px - ax, dy = py - ay;
            px = ax + dx * c - dy * s;
            py = ay + dx * s + dy * c;
        }
        cur = p;
    }
    out.dstX = px;
    out.dstY = py;
    return true;
}

void uiUnrotatePoint(const UIRotation& r, float x, float y, float& outX, float& outY)
{
    const float a = -r.degrees * kPi / 180.0f;
    const float c = std::cos(a), s = std::sin(a);
    const float dx = x - r.dstX, dy = y - r.dstY;
    outX = r.srcX + dx * c - dy * s;
    outY = r.srcY + dx * s + dy * c;
}

bool uiElementEffectiveEnabled(const UIWidgetTree& tree, const UIElement& e)
{
    if (!e.enabled) return false;
    LayoutMemo* m = memoFor(tree, e, nullptr, false);
    if (m && (m->have & LayoutMemo::kEnabled)) return m->enabled;
    const bool on = uiElementEffectiveEnabledWalk(tree, e);
    if (m) { m->enabled = on; m->have |= LayoutMemo::kEnabled; }
    return on;
}

namespace
{
bool uiElementEffectiveEnabledWalk(const UIWidgetTree& tree, const UIElement& e)
{
    int guard = 0;
    const UIElement* cur = &e;
    while (cur->parentId != 0 && guard++ < static_cast<int>(tree.elements.size()) + 1)
    {
        const UIElement* p = tree.find(cur->parentId);
        if (!p) break;
        if (!p->enabled) return false;
        cur = p;
    }
    return true;
}
}

// ── JSON ─────────────────────────────────────────────────────────────────────
// The element writer/reader comes first; the tree serializers are assembled from
// it, so the per-element form collaboration sends (CollabDocSync) and the on-disk
// form cannot drift apart.

namespace
{
// The corner radius a freshly made element of `type` starts with; false when
// there is no element of that type. Built once per type and thread, not once
// per element saved: collaboration sends every edited element through here.
bool defaultCornerRadius(UIWidgetType type, glm::vec4& out)
{
    struct Slot { bool known = false, exists = false; glm::vec4 radius{ 0.0f }; };
    thread_local std::array<Slot, 256> cache;
    Slot& slot = cache[static_cast<std::size_t>(type)];
    if (!slot.known)
    {
        const std::unique_ptr<UIElement> proto = makeUIElement(type);
        slot.known  = true;
        slot.exists = proto != nullptr;
        if (proto) slot.radius = proto->cornerRadius;
    }
    out = slot.radius;
    return slot.exists;
}

nlohmann::json uiElementToJsonObj(const UIElement& e)
{
    nlohmann::json o = {
        { "id",      e.id },
        { "parent",  e.parentId },
        { "type",    e.typeName() },  // by name → schema-evolution safe
        { "name",    e.name },
        { "pos",     { e.posX, e.posY } },
        { "size",    { e.sizeX, e.sizeY } },
        { "pivot",   { e.pivotX, e.pivotY } },
        // The 9-point field an anchor POINT has always been written as, so a
        // document full of them is byte-identical to what earlier versions
        // wrote. An anchor that spans a side (or the whole parent) has no
        // 9-point name and carries its rectangle instead; "anchor" then stays
        // at 0 for a reader that only knows the old field.
        { "anchor",  std::max(0, uiAnchorLegacyPointOf(e)) },
        { "layer",   e.layer },
        { "visible", e.visible },
    };
    if (uiAnchorLegacyPointOf(e) < 0)
    {
        o["anchorMin"] = { e.anchorMinX, e.anchorMinY };
        o["anchorMax"] = { e.anchorMaxX, e.anchorMaxY };
    }
    if (!e.material.empty()) o["material"] = e.material;
    for (const UIElement::PartMaterial& p : e.partMaterials)
        if (!p.material.empty()) o["partMaterials"][p.part] = p.material;
    // Only once there are any, so a widget saved before this existed is the
    // same bytes after a load and a save.
    if (!e.materialParams.empty())
    {
        nlohmann::json ps = nlohmann::json::object();
        for (const UIElement::MaterialParam& p : e.materialParams)
            ps[p.name] = { p.value[0], p.value[1], p.value[2], p.value[3] };
        o["materialParams"] = std::move(ps);
    }
    if (!e.texture.empty())  o["texture"]  = e.texture;
    if (!e.font.empty())     o["font"]     = e.font;
    if (!e.hitTestable)      o["hitTestable"] = false;
    if (e.takesPointer)      o["takesPointer"] = true;
    if (e.windowDrag)        o["windowDrag"] = true;
    // Written only when it says something, so every widget authored before
    // tooltips existed saves byte-identical.
    if (!e.tooltip.empty())  o["tooltip"] = e.tooltip;
    if (!e.hoverSound.empty()) o["hoverSound"] = e.hoverSound;
    if (!e.clickSound.empty()) o["clickSound"] = e.clickSound;
    if (!e.focusSound.empty()) o["focusSound"] = e.focusSound;
    if (e.clipChildren)      o["clipChildren"] = true;
    if (e.focusFrame)        o["focusFrame"] = true;
    if (e.acceptsDrop)       o["acceptsDrop"] = true;
    if (e.draggable)         o["draggable"] = true;
    if (!e.dragPayload.empty()) o["dragPayload"] = e.dragPayload;
    if (e.renderOpacity < 1.0f) o["renderOpacity"] = e.renderOpacity;
    if (e.textAlign >= 0)    o["textAlign"] = e.textAlign;
    // Written only when there IS one, like every other addition to this list:
    // 0 is the old behaviour, so a widget that never asked for a transition
    // saves byte-identical.
    if (e.transition > 0.0f) o["transition"] = e.transition;
    // Same rule again, per state and per value: only what was set is written.
    for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
    {
        const UIStateEffect& fx = e.stateEffects[s];
        if (!fx.active()) continue;
        nlohmann::json& j = o["stateEffects"][kUIEffectStateKeys[s]];
        if (fx.scale != 1.0f) j["scale"] = fx.scale;
        if (fx.tint.a > 0.0f) j["tint"] = { fx.tint.r, fx.tint.g, fx.tint.b, fx.tint.a };
        if (fx.offsetX != 0.0f || fx.offsetY != 0.0f) j["offset"] = { fx.offsetX, fx.offsetY };
        if (fx.glow.a > 0.0f) j["glow"] = { fx.glow.r, fx.glow.g, fx.glow.b, fx.glow.a };
        if (fx.sheen > 0.0f)      j["sheen"] = fx.sheen;
        if (fx.desaturate > 0.0f) j["desaturate"] = fx.desaturate;
    }
    // Same rule, and here it matters twice over: 0 means "take my place from the
    // tree", which is what every element authored before Tab Index existed does.
    if (e.tabIndex != 0)     o["tabIndex"] = e.tabIndex;
    if (!e.enabled)          o["enabled"] = false;
    if (e.slotFill > 0.0f)   o["slotFill"] = e.slotFill;
    // The slot's alignment and margins, only once set: Fill and 0 are what every
    // element authored before them did, so those save byte-identically. The
    // alignment goes out as its NAME, like every enum that is an on-disk format
    // here, so a value inserted into the enum one day cannot re-read as another.
    if (e.slotHAlign != UISlotHAlign::Fill) o["slotAlignH"] = uiSlotHAlignName(e.slotHAlign);
    if (e.slotVAlign != UISlotVAlign::Fill) o["slotAlignV"] = uiSlotVAlignName(e.slotVAlign);
    if (e.slotPadLeft > 0.0f || e.slotPadTop > 0.0f || e.slotPadRight > 0.0f || e.slotPadBottom > 0.0f)
        o["slotPadding"] = { e.slotPadLeft, e.slotPadTop, e.slotPadRight, e.slotPadBottom };
    // The floor and the ceiling. "minSize" is the key the four container types
    // already wrote when it lived on them, written under the same condition and
    // into the same object, so a box that carries one saves byte-identically;
    // "maxSize" is new and follows the same "only once set" rule.
    if (e.minSizeX > 0.0f || e.minSizeY > 0.0f) o["minSize"] = { e.minSizeX, e.minSizeY };
    if (e.maxSizeX > 0.0f || e.maxSizeY > 0.0f) o["maxSize"] = { e.maxSizeX, e.maxSizeY };
    // Written only when the element really sits in a named cell, so every widget
    // authored before grids existed saves byte-identical.
    if (e.gridColumn >= 0)     o["gridColumn"] = e.gridColumn;
    if (e.gridRow >= 0)        o["gridRow"]    = e.gridRow;
    if (e.gridColumnSpan > 1)  o["gridColSpan"] = e.gridColumnSpan;
    if (e.gridRowSpan > 1)     o["gridRowSpan"] = e.gridRowSpan;
    if (e.rotation != 0.0f)  o["rotation"] = e.rotation;
    if (e.hoverCursor != HE::UICursor::Default)
        o["hoverCursor"] = static_cast<int>(e.hoverCursor);
    // Only once set, like every optional field above, so an element authored
    // before borders existed saves byte-identically.
    // Only when it differs from what this TYPE starts with. Writing every
    // non-zero radius would add a `cornerRadius: 6` to every Button ever saved,
    // for a value that is already the default — the same "only once set" rule
    // every other optional field above follows.
    //
    // Three shapes, in order of how ordinary they are: unchanged writes nothing,
    // one number for all four corners keeps the ORIGINAL scalar key (so a widget
    // that only ever had one rounding still saves and loads exactly as it did),
    // and only genuinely different corners cost the four-element array.
    glm::vec4 defaultRadius{};
    if (!defaultCornerRadius(e.type(), defaultRadius) || e.cornerRadius != defaultRadius)
    {
        if (e.uniformCornerRadius()) o["cornerRadius"] = e.cornerRadius.x;
        else o["cornerRadii"] = { e.cornerRadius.x, e.cornerRadius.y,
                                  e.cornerRadius.z, e.cornerRadius.w };
    }
    if (e.borderWidth > 0.0f)
    {
        o["borderWidth"] = e.borderWidth;
        o["borderColor"] = { e.borderColor.r, e.borderColor.g,
                             e.borderColor.b, e.borderColor.a };
    }
    if (e.gradient)
    {
        o["gradient"]      = true;
        o["gradientColor"] = { e.gradientColor.r, e.gradientColor.g,
                               e.gradientColor.b, e.gradientColor.a };
        o["gradientAngle"] = e.gradientAngle;
        // Only the radial one is written: linear is what every gradient authored
        // so far is, and absent has to keep meaning exactly that.
        if (e.gradientShape == 1) o["gradientShape"] = 1;
    }
    // Both shadows follow the same "only once switched on" rule as everything
    // else here, so a widget without one saves byte-identically to before.
    if (e.shadow)
    {
        o["shadow"]        = true;
        o["shadowColor"]   = { e.shadowColor.r, e.shadowColor.g,
                               e.shadowColor.b, e.shadowColor.a };
        o["shadowBlur"]    = e.shadowBlur;
        o["shadowOffset"]  = { e.shadowOffsetX, e.shadowOffsetY };
    }
    // Only when something IS bound, like every optional field here — an element
    // that decided its own colours saves byte-identically to before themes.
    if (!e.themeRoles.empty())
    {
        nlohmann::json roles = nlohmann::json::object();
        for (const auto& [prop, role] : e.themeRoles) roles[prop] = role;
        o["themeRoles"] = std::move(roles);
    }
    // Same rule again: an element whose text is written out in one language
    // saves byte-identically to before catalogues existed.
    if (!e.textKeys.empty())
    {
        nlohmann::json keys = nlohmann::json::object();
        for (const auto& [prop, key] : e.textKeys) keys[prop] = key;
        o["textKeys"] = std::move(keys);
    }
    if (!e.varBindings.empty())
    {
        nlohmann::json vars = nlohmann::json::object();
        for (const auto& [prop, var] : e.varBindings) vars[prop] = var;
        o["varBindings"] = std::move(vars);
    }
    // Only when switched ON, like everything else optional here — so a widget
    // authored before styles existed still saves byte-identically. That the key
    // then cannot tell "predates styles" from "switched off" is fine: both mean
    // the same thing, that the theme's styles leave this element alone.
    if (e.themeStyled)
    {
        o["themeStyled"] = true;
        if (!e.themeStyle.empty()) o["themeStyle"] = e.themeStyle;
        if (!e.themeTag.empty())   o["themeTag"]   = e.themeTag;
    }
    if (e.innerShadow)
    {
        o["innerShadow"]      = true;
        o["innerShadowColor"] = { e.innerShadowColor.r, e.innerShadowColor.g,
                                  e.innerShadowColor.b, e.innerShadowColor.a };
        o["innerShadowBlur"]  = e.innerShadowBlur;
    }
    e.writeJson(o); // type-specific fields
    return o;
}

// The element type is part of its identity: a Button cannot be turned into a
// Slider in place, so the caller gets a freshly constructed element of the
// stored type rather than a mutation of an existing one.
std::unique_ptr<UIElement> uiElementFromJsonObj(const nlohmann::json& o)
{
    const UIWidgetType type = uiWidgetTypeFromName(o.value("type", std::string("Panel")));
    std::unique_ptr<UIElement> e = makeUIElement(type);
    e->id       = o.value("id", 0);
    e->parentId = o.value("parent", 0);
    e->name     = o.value("name", std::string());
    if (const auto& p = o.value("pos",   nlohmann::json::array()); p.size() >= 2)
    { e->posX = p[0].get<float>(); e->posY = p[1].get<float>(); }
    if (const auto& s = o.value("size",  nlohmann::json::array()); s.size() >= 2)
    { e->sizeX = s[0].get<float>(); e->sizeY = s[1].get<float>(); }
    if (const auto& p = o.value("pivot", nlohmann::json::array()); p.size() >= 2)
    { e->pivotX = p[0].get<float>(); e->pivotY = p[1].get<float>(); }
    // An anchor rectangle wins when present; otherwise the 9-point field is
    // read as the point anchor it always named.
    uiAnchorFromLegacyPoint(*e, o.value("anchor", 0));
    if (const auto& a = o.value("anchorMin", nlohmann::json::array()); a.size() >= 2)
    { e->anchorMinX = a[0].get<float>(); e->anchorMinY = a[1].get<float>(); }
    if (const auto& a = o.value("anchorMax", nlohmann::json::array()); a.size() >= 2)
    { e->anchorMaxX = a[0].get<float>(); e->anchorMaxY = a[1].get<float>(); }
    e->layer    = o.value("layer", 0);
    e->visible  = o.value("visible", true);
    e->material = o.value("material", std::string());
    if (const auto pm = o.find("partMaterials"); pm != o.end() && pm->is_object())
        for (const auto& [part, path] : pm->items())
            if (path.is_string()) e->partMaterials.push_back({ part, path.get<std::string>(), {} });
    if (const auto ps = o.find("materialParams"); ps != o.end() && ps->is_object())
        for (auto it = ps->begin(); it != ps->end(); ++it)
        {
            UIElement::MaterialParam p; p.name = it.key();
            if (it.value().is_array())
                for (size_t k = 0; k < 4 && k < it.value().size(); ++k)
                    if (it.value()[k].is_number()) p.value[k] = it.value()[k].get<float>();
            e->materialParams.push_back(std::move(p));
        }
    e->texture  = o.value("texture", std::string());
    e->font     = o.value("font", std::string());
    e->hitTestable   = o.value("hitTestable", true);
    e->takesPointer  = o.value("takesPointer", false);
    e->windowDrag    = o.value("windowDrag", false);
    e->tooltip       = o.value("tooltip", std::string());
    e->hoverSound    = o.value("hoverSound", std::string());
    e->clickSound    = o.value("clickSound", std::string());
    e->focusSound    = o.value("focusSound", std::string());
    e->clipChildren  = o.value("clipChildren", false);
    e->focusFrame    = o.value("focusFrame", false);
    e->acceptsDrop   = o.value("acceptsDrop", false);
    e->draggable     = o.value("draggable", false);
    e->dragPayload   = o.value("dragPayload", std::string{});
    e->renderOpacity = o.value("renderOpacity", 1.0f);
    e->textAlign     = std::clamp(o.value("textAlign", -1), -1, 2);
    e->transition    = std::max(0.0f, o.value("transition", 0.0f));
    if (const auto fxs = o.find("stateEffects"); fxs != o.end() && fxs->is_object())
        for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
        {
            const auto j = fxs->find(kUIEffectStateKeys[s]);
            if (j == fxs->end() || !j->is_object()) continue;
            UIStateEffect& fx = e->stateEffects[s];
            fx.scale = std::max(0.0f, j->value("scale", 1.0f));
            if (const auto t = j->find("tint"); t != j->end() && t->is_array() && t->size() == 4)
                fx.tint = { (*t)[0].get<float>(), (*t)[1].get<float>(),
                            (*t)[2].get<float>(), (*t)[3].get<float>() };
            if (const auto off = j->find("offset"); off != j->end() && off->is_array() && off->size() == 2)
            { fx.offsetX = (*off)[0].get<float>(); fx.offsetY = (*off)[1].get<float>(); }
            if (const auto g = j->find("glow"); g != j->end() && g->is_array() && g->size() == 4)
                fx.glow = { (*g)[0].get<float>(), (*g)[1].get<float>(),
                            (*g)[2].get<float>(), (*g)[3].get<float>() };
            fx.sheen      = std::clamp(j->value("sheen", 0.0f), 0.0f, 1.0f);
            fx.desaturate = std::clamp(j->value("desaturate", 0.0f), 0.0f, 1.0f);
        }
    e->tabIndex      = o.value("tabIndex", 0);
    e->enabled       = o.value("enabled", true);
    e->slotFill      = o.value("slotFill", 0.0f);
    // A name nobody knows reads as Fill — the behaviour the file had before
    // the key existed, not an arbitrary side.
    e->slotHAlign    = uiSlotHAlignFromName(o.value("slotAlignH", std::string{}));
    e->slotVAlign    = uiSlotVAlignFromName(o.value("slotAlignV", std::string{}));
    if (const auto& m = o.value("slotPadding", nlohmann::json::array()); m.size() >= 4)
    {
        e->slotPadLeft   = std::max(0.0f, m[0].get<float>());
        e->slotPadTop    = std::max(0.0f, m[1].get<float>());
        e->slotPadRight  = std::max(0.0f, m[2].get<float>());
        e->slotPadBottom = std::max(0.0f, m[3].get<float>());
    }
    if (const auto& m = o.value("minSize", nlohmann::json::array()); m.size() >= 2)
    { e->minSizeX = std::max(0.0f, m[0].get<float>()); e->minSizeY = std::max(0.0f, m[1].get<float>()); }
    if (const auto& m = o.value("maxSize", nlohmann::json::array()); m.size() >= 2)
    { e->maxSizeX = std::max(0.0f, m[0].get<float>()); e->maxSizeY = std::max(0.0f, m[1].get<float>()); }
    e->gridColumn     = o.value("gridColumn", -1);
    e->gridRow        = o.value("gridRow", -1);
    e->gridColumnSpan = std::max(1, o.value("gridColSpan", 1));
    e->gridRowSpan    = std::max(1, o.value("gridRowSpan", 1));
    e->rotation      = o.value("rotation", 0.0f);
    e->hoverCursor = static_cast<HE::UICursor>(
        o.value("hoverCursor", static_cast<int>(HE::UICursor::Default)));
    // Absent = keep the TYPE's default (a Button's 6, a ComboBox's 4), not zero:
    // every widget authored before the radius was a property must still look the
    // way it looked. The element was constructed with its default just above.
    // The scalar key is the one every widget saved so far carries, and it means
    // all four corners — which is why it is still READ first and still written
    // whenever the four agree. The array is the newer, rarer shape and wins when
    // both are somehow present.
    if (const auto cr = o.find("cornerRadius"); cr != o.end() && cr->is_number())
        e->cornerRadius = glm::vec4(cr->get<float>());
    if (const auto cs = o.find("cornerRadii");
        cs != o.end() && cs->is_array() && cs->size() == 4)
        e->cornerRadius = { (*cs)[0].get<float>(), (*cs)[1].get<float>(),
                            (*cs)[2].get<float>(), (*cs)[3].get<float>() };
    e->borderWidth = o.value("borderWidth", 0.0f);
    if (const auto bc = o.find("borderColor");
        bc != o.end() && bc->is_array() && bc->size() == 4)
        e->borderColor = { (*bc)[0].get<float>(), (*bc)[1].get<float>(),
                           (*bc)[2].get<float>(), (*bc)[3].get<float>() };
    e->gradient      = o.value("gradient", false);
    e->gradientAngle = o.value("gradientAngle", 0.0f);
    e->gradientShape = o.value("gradientShape", 0) == 1 ? 1 : 0;
    e->shadow     = o.value("shadow", false);
    e->shadowBlur = o.value("shadowBlur", e->shadowBlur);
    if (const auto sc = o.find("shadowColor");
        sc != o.end() && sc->is_array() && sc->size() == 4)
        e->shadowColor = { (*sc)[0].get<float>(), (*sc)[1].get<float>(),
                           (*sc)[2].get<float>(), (*sc)[3].get<float>() };
    if (const auto so = o.find("shadowOffset");
        so != o.end() && so->is_array() && so->size() == 2)
    { e->shadowOffsetX = (*so)[0].get<float>(); e->shadowOffsetY = (*so)[1].get<float>(); }
    if (const auto roles = o.find("themeRoles"); roles != o.end() && roles->is_object())
        for (auto it = roles->begin(); it != roles->end(); ++it)
            if (it.value().is_string())
                e->setThemeRole(it.key(), it.value().get<std::string>());
    if (const auto keys = o.find("textKeys"); keys != o.end() && keys->is_object())
        for (auto it = keys->begin(); it != keys->end(); ++it)
            if (it.value().is_string())
                e->setTextKey(it.key(), it.value().get<std::string>());
    if (const auto vars = o.find("varBindings"); vars != o.end() && vars->is_object())
        for (auto it = vars->begin(); it != vars->end(); ++it)
            if (it.value().is_string())
                e->setVarBinding(it.key(), it.value().get<std::string>());
    // Missing means FALSE here, against the field's own default of true: an
    // element that predates styles kept the colours somebody typed into it, and
    // opening that widget must not repaint it. New elements are constructed, not
    // read, which is where the true comes from.
    e->themeStyled = o.value("themeStyled", false);
    e->themeStyle  = o.value("themeStyle", std::string());
    e->themeTag    = o.value("themeTag", std::string());
    e->innerShadow     = o.value("innerShadow", false);
    e->innerShadowBlur = o.value("innerShadowBlur", e->innerShadowBlur);
    if (const auto ic = o.find("innerShadowColor");
        ic != o.end() && ic->is_array() && ic->size() == 4)
        e->innerShadowColor = { (*ic)[0].get<float>(), (*ic)[1].get<float>(),
                                (*ic)[2].get<float>(), (*ic)[3].get<float>() };
    if (const auto gc = o.find("gradientColor");
        gc != o.end() && gc->is_array() && gc->size() == 4)
        e->gradientColor = { (*gc)[0].get<float>(), (*gc)[1].get<float>(),
                             (*gc)[2].get<float>(), (*gc)[3].get<float>() };
    e->readJson(o); // type-specific fields
    return e;
}
} // namespace

std::string uiWidgetTreeToJson(const UIWidgetTree& tree)
{
    nlohmann::json j;
    j["canvasWidth"]  = tree.canvasWidth;
    j["canvasHeight"] = tree.canvasHeight;
    // Only written once it is not the default, so every widget authored before
    // scale modes existed saves byte-identical.
    if (tree.scaleMode != UICanvasScaleMode::Stretch)
        j["scaleMode"] = static_cast<int>(tree.scaleMode);
    j["nextId"]       = tree.nextId;
    // Only once written, so a widget that says nothing about itself saves
    // byte-identical to before descriptions existed.
    if (!tree.description.empty()) j["description"] = tree.description;
    if (!tree.themeAsset.empty())  j["themeAsset"]  = tree.themeAsset;
    if (tree.startFocus != 0)      j["startFocus"]  = tree.startFocus;

    // The knobs this widget offers its hosts. Only once it declares one, so a
    // page (which is every widget authored before components existed) saves
    // byte-identical. An array because the declaration order is the order a
    // host's details panel shows them in.
    if (!tree.params.empty())
    {
        nlohmann::json jp = nlohmann::json::array();
        for (const UIWidgetParam& p : tree.params)
        {
            nlohmann::json o;
            o["name"]    = p.name;
            o["element"] = p.elementId;
            o["prop"]    = p.property;
            if (!p.help.empty()) o["help"] = p.help;
            jp.push_back(std::move(o));
        }
        j["params"] = std::move(jp);
    }

    // Authored animations, and only when there are any — a widget without a
    // timeline saves byte-identically to before they existed.
    if (!tree.animations.empty())
    {
        nlohmann::json ja = nlohmann::json::array();
        for (const UIAnimClip& c : tree.animations)
        {
            nlohmann::json jc;
            jc["name"]     = c.name;
            jc["duration"] = c.duration;
            if (c.loop) jc["loop"] = true;
            nlohmann::json jt = nlohmann::json::array();
            for (const UIAnimTrack& tr : c.tracks)
            {
                nlohmann::json jtr;
                jtr["elem"] = tr.element;
                jtr["prop"] = tr.prop;
                nlohmann::json jk = nlohmann::json::array();
                for (const UIAnimKey& k : tr.keys)
                {
                    nlohmann::json jkey;
                    jkey["t"] = k.time;
                    // The value goes through the same writer every property
                    // value uses, so a key of a new type never needs a second
                    // encoder that learns about it later.
                    uiPropValueToJson(jkey["v"], k.value);
                    if (k.ease != UIEase::Linear) jkey["ease"] = uiEaseName(k.ease);
                    jk.push_back(std::move(jkey));
                }
                jtr["keys"] = std::move(jk);
                jt.push_back(std::move(jtr));
            }
            jc["tracks"] = std::move(jt);
            ja.push_back(std::move(jc));
        }
        j["animations"] = std::move(ja);
    }

    nlohmann::json je = nlohmann::json::array();
    for (const auto& e : tree.elements) je.push_back(uiElementToJsonObj(*e));
    j["elements"] = std::move(je);
    return j.dump(2);
}

int uiApplyWidgetParams(UIWidgetTree& tree,
                        const std::vector<std::pair<std::string, UIPropValue>>& values)
{
    int written = 0;
    for (const auto& [name, value] : values)
    {
        // Which declaration this value belongs to. Nothing found = the
        // component's author renamed or dropped that knob; see the header for
        // why that is a drop and not a guess.
        const UIWidgetParam* decl = nullptr;
        for (const UIWidgetParam& p : tree.params)
            if (p.name == name) { decl = &p; break; }
        if (!decl) continue;

        UIElement* e = tree.find(decl->elementId);
        if (!e) continue;

        // Written through the same setPropAny every other writer uses, so a
        // property with a custom slot (a Grid's track list re-parses on write)
        // does its work here too — a parameter must not be a second, quieter
        // way into a field.
        //
        // The stored value carries its own type; the property has one too, and
        // they can disagree once a component's author changes a Text into a
        // number. The property's type wins, because it is the one the element
        // actually reads.
        const UIPropValue cur = e->getPropAny(decl->property);
        e->setPropAny(decl->property, uiPropValueCoerce(value, cur.type));
        // A parameter and the theme would otherwise fight every time the theme
        // changes, with the theme winning silently a frame later. Saying it
        // once, here, is the whole resolution: telling a component what colour
        // to be takes that colour out of the theme's hands.
        //
        // LOCKED, not merely un-bound. Un-binding was enough while only a role
        // could answer for a property; a style answers for properties nobody
        // bound, so an un-bound parameter would be painted over by the style of
        // the element's type at the next uiApplyTheme.
        e->setThemeRole(decl->property, kUIThemeLiteral);
        ++written;
    }
    return written;
}

namespace
{
bool widgetTreeFromText(const std::string& json, UIWidgetTree& out,
                        UIWidgetParamRead paramRead)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;

    UIWidgetTree t;
    t.canvasWidth  = j.value("canvasWidth",  1920.0f);
    t.canvasHeight = j.value("canvasHeight", 1080.0f);
    {
        const int sm = j.value("scaleMode", 0);
        t.scaleMode = (sm >= 0 && sm <= static_cast<int>(UICanvasScaleMode::ConstantPixel))
            ? static_cast<UICanvasScaleMode>(sm) : UICanvasScaleMode::Stretch;
    }
    t.nextId       = j.value("nextId", 1);
    t.description  = j.value("description", std::string());
    t.themeAsset   = j.value("themeAsset", std::string());
    t.startFocus   = j.value("startFocus", 0);

    if (const auto jp = j.find("params"); jp != j.end() && jp->is_array())
        for (const auto& o : *jp)
        {
            if (!o.is_object()) continue;
            UIWidgetParam p;
            p.name      = o.value("name", std::string());
            p.elementId = o.value("element", 0);
            p.property  = o.value("prop", std::string());
            p.help      = o.value("help", std::string());
            // A declaration missing either half names nothing and would be a
            // row in the host's panel that writes into the void — unless this
            // is the author's own document, where it is a row still being
            // filled in (see UIWidgetParamRead).
            if (paramRead == UIWidgetParamRead::DropUnfinished &&
                (p.name.empty() || p.property.empty() || p.elementId <= 0)) continue;
            t.params.push_back(std::move(p));
        }

    if (const auto ja = j.find("animations"); ja != j.end() && ja->is_array())
        for (const auto& jc : *ja)
        {
            if (!jc.is_object()) continue;
            UIAnimClip c;
            c.name     = jc.value("name", std::string());
            c.duration = jc.value("duration", 1.0f);
            c.loop     = jc.value("loop", false);
            // A clip with no name cannot be played — the name IS the identity —
            // and a duration of zero is a timeline with no length.
            if (c.name.empty() || c.duration <= 0.0f) continue;
            if (const auto jt = jc.find("tracks"); jt != jc.end() && jt->is_array())
                for (const auto& jtr : *jt)
                {
                    if (!jtr.is_object()) continue;
                    UIAnimTrack tr;
                    tr.element = jtr.value("elem", 0);
                    tr.prop    = jtr.value("prop", std::string());
                    if (tr.element <= 0 || tr.prop.empty()) continue;
                    if (const auto jk = jtr.find("keys"); jk != jtr.end() && jk->is_array())
                        for (const auto& jkey : *jk)
                        {
                            if (!jkey.is_object() || !jkey.contains("v")) continue;
                            UIAnimKey k;
                            k.time  = jkey.value("t", 0.0f);
                            k.value = uiPropValueFromJson(jkey["v"]);
                            k.ease  = uiEaseFromName(jkey.value("ease", std::string()));
                            tr.keys.push_back(std::move(k));
                        }
                    // A track with no keys says nothing; dropping it here keeps
                    // the editor from showing a row that cannot be evaluated.
                    if (!tr.keys.empty()) c.tracks.push_back(std::move(tr));
                }
            t.animations.push_back(std::move(c));
        }

    // ── Migration: a Button's caption becomes a Text child ───────────────────
    // A Button used to draw its own centred string. It is a surface now, and
    // what sits on it is made of children — so a caption authored under the old
    // rule is turned into one here rather than being dropped.
    //
    // Collected first and added after the loop: appending to t.elements while
    // iterating the JSON is fine, but the new children need ids from t.nextId,
    // which is only final once every stored id has been seen.
    struct LegacyCaption
    {
        int         buttonId;
        std::string text;
        float       fontSize;
        glm::vec4   color;
    };
    std::vector<LegacyCaption> captions;

    for (const auto& o : j.value("elements", nlohmann::json::array()))
    {
        if (!o.is_object()) continue;
        std::unique_ptr<UIElement> e = uiElementFromJsonObj(o);
        HE::graph::bumpNextId(t.nextId, e->id);
        // ── Migration: a negative parent means the canvas ────────────────────
        // Ids start at 1, so a parentId below zero can never name an element —
        // it is the old app templates' way of writing "no parent"
        // (ProjectManager's shell(), fixed at the source). Drawing coped with
        // it, because parentRectOf falls back to the canvas rect, but every
        // loop that enumerates roots asks for parentId == 0 and found nothing.
        // Repaired on load so widgets already saved to disk get a hierarchy
        // back without the user rebuilding the project.
        if (e->parentId < 0) e->parentId = 0;
        // Keyed on the legacy JSON KEY, not on any field: once this widget has
        // been saved again the key is gone and the migration is inert, which is
        // what stops it from running twice and stacking up labels.
        if (e->type() == UIWidgetType::Button)
            if (const auto txt = o.find("text");
                txt != o.end() && txt->is_string() && !txt->get<std::string>().empty())
            {
                glm::vec4 tc{ 1.0f, 1.0f, 1.0f, 1.0f };
                if (const auto c = o.find("textColor");
                    c != o.end() && c->is_array() && c->size() == 4)
                    tc = { (*c)[0].get<float>(), (*c)[1].get<float>(),
                           (*c)[2].get<float>(), (*c)[3].get<float>() };
                captions.push_back({ e->id, txt->get<std::string>(),
                                     o.value("fontSize", 20.0f), tc });
            }
        t.elements.push_back(std::move(e));
    }

    for (const LegacyCaption& lc : captions)
    {
        auto label = makeUIElement(UIWidgetType::Text);
        label->id       = t.nextId++;
        label->parentId = lc.buttonId;
        label->name     = "Label";
        // Centred and stretched across the button, which is exactly where the
        // built-in caption used to be drawn.
        uiSetAnchorPreset(*label, kUIAnchorFill);
        label->posX = label->posY = 0.0f;
        label->sizeX = label->sizeY = 0.0f;
        // A caption must never swallow the click meant for the button under it.
        label->hitTestable = false;
        if (auto* txt = uiCast<UIText>(label.get()))
        {
            txt->text     = lc.text;
            txt->fontSize = lc.fontSize;
            txt->color    = lc.color;
            // Centred both ways — exactly where the built-in caption was drawn.
            txt->alignH   = 1;
            txt->alignV   = 1;
            // Auto-size would shrink the label to its own text and undo the
            // stretch that centres it in the button.
            txt->autoSize = false;
        }
        t.elements.push_back(std::move(label));
    }

    out = std::move(t);
    return true;
}
}

bool uiWidgetTreeFromJson(const std::string& json, UIWidgetTree& out,
                          UIWidgetParamRead paramRead)
{
    // json::value() throws when a key holds the wrong type ("canvasWidth":
    // "wide"). A hand-edited file is not a reason to take the frame path down
    // with it; the document is refused whole and `out` stays as it was.
    try
    {
        return widgetTreeFromText(json, out, paramRead);
    }
    catch (const nlohmann::json::exception&)
    {
        return false;
    }
}

// ── The text catalog ─────────────────────────────────────────────────────────
const std::string* UITextCatalog::find(const std::string& lang,
                                       const std::string& key) const
{
    const auto look = [&](const std::string& l) -> const std::string*
    {
        for (const auto& [name, entries] : languages)
        {
            if (name != l) continue;
            for (const auto& [k, text] : entries) if (k == key) return &text;
            return nullptr;   // the language is here and does not have the key
        }
        return nullptr;
    };
    if (const std::string* s = look(lang)) return s;
    return lang == fallback ? nullptr : look(fallback);
}

void UITextCatalog::set(const std::string& lang, const std::string& key,
                        const std::string& text)
{
    for (auto& [name, entries] : languages)
        if (name == lang)
        {
            for (auto& [k, v] : entries) if (k == key) { v = text; return; }
            entries.emplace_back(key, text);
            return;
        }
    languages.push_back({ lang, { { key, text } } });
}

std::vector<std::string> UITextCatalog::languageNames() const
{
    std::vector<std::string> out;
    out.reserve(languages.size());
    for (const auto& lang : languages) out.push_back(lang.first);
    return out;
}

std::string uiTextCatalogToJson(const UITextCatalog& c)
{
    nlohmann::json o = nlohmann::json::object();
    o["fallback"] = c.fallback;
    // An ARRAY of languages, each an array of pairs: nlohmann sorts the keys of
    // an object, and this file is read by people who translate it — losing the
    // author's order would reshuffle every language on every save.
    nlohmann::json langs = nlohmann::json::array();
    for (const auto& [name, entries] : c.languages)
    {
        nlohmann::json l = nlohmann::json::object();
        l["language"] = name;
        nlohmann::json items = nlohmann::json::array();
        for (const auto& [k, text] : entries)
            items.push_back(nlohmann::json::object({ { "key", k }, { "text", text } }));
        l["entries"] = std::move(items);
        langs.push_back(std::move(l));
    }
    o["languages"] = std::move(langs);
    return o.dump(2);
}

bool uiTextCatalogFromJson(const std::string& json, UITextCatalog& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    UITextCatalog c;
    c.fallback = j.value("fallback", std::string("en"));
    // set() scans the language list and then every entry of the language, which
    // makes n keys cost n^2 compares. The load keeps its own position index
    // instead: first-write order and "a repeated key overwrites in place" are
    // exactly what set() does.
    std::unordered_map<std::string, std::size_t> languageAt;                  // → c.languages
    std::vector<std::unordered_map<std::string, std::size_t>> entryAt;        // per language
    if (const auto langs = j.find("languages"); langs != j.end() && langs->is_array())
        for (const auto& l : *langs)
        {
            if (!l.is_object()) continue;
            const std::string name = l.value("language", std::string());
            if (name.empty()) continue;
            const auto entries = l.find("entries");
            if (entries == l.end() || !entries->is_array()) continue;
            for (const auto& item : *entries)
            {
                if (!item.is_object()) continue;
                const std::string k = item.value("key", std::string());
                if (k.empty()) continue;
                std::string text = item.value("text", std::string());
                const auto [lang, newLanguage] = languageAt.try_emplace(name, c.languages.size());
                if (newLanguage)
                {
                    c.languages.push_back({ name, {} });
                    entryAt.emplace_back();
                }
                auto& list = c.languages[lang->second].second;
                const auto [entry, newKey] = entryAt[lang->second].try_emplace(k, list.size());
                if (newKey) list.emplace_back(k, std::move(text));
                else        list[entry->second].second = std::move(text);
            }
        }
    out = std::move(c);
    return true;
}

int uiApplyTextCatalog(UIElement& e, const UITextCatalog& c, const std::string& lang)
{
    int written = 0;
    for (const auto& [prop, key] : e.textKeys)
    {
        const std::string* text = c.find(lang, key);
        if (!text) continue;
        // Only String properties: a key bound to a colour is an authoring
        // mistake, and writing the translation into it through a coercion would
        // turn that mistake into a black label nobody can explain.
        const UIPropValue cur = e.getPropAny(prop);
        if (cur.type != UIPropType::String) continue;
        if (cur.s == *text) continue;   // already says it; not a change to redraw
        e.setPropAny(prop, UIPropValue::ofString(*text));
        ++written;
    }
    return written;
}

int uiApplyTextCatalog(UIWidgetTree& tree, const UITextCatalog& c, const std::string& lang)
{
    int written = 0;
    for (auto& ep : tree.elements)
        if (ep) written += uiApplyTextCatalog(*ep, c, lang);
    return written;
}

// ── Contrast (WCAG 2.1) ──────────────────────────────────────────────────────
namespace
{
float srgbToLinear(float c)
{
    c = std::clamp(c, 0.0f, 1.0f);
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// Which property of an element is its SURFACE — the thing anything drawn on it
// stands on. Null for the types that paint no pixel: a vertical box, a spacer,
// a label. They are transparent, so the question passes straight through them
// to whatever is behind, which is exactly what the walk below wants.
//
// A per-type answer rather than a list of likely names, because the wrong guess
// is silent: a Slider's "Track Color" and a CheckBox's "Box Color" are surfaces
// of a PART, not of the element, and measuring a label against one of them
// would report a number about a place no text ever appears.
const char* surfacePropOf(const UIElement& e)
{
    switch (e.type())
    {
    case UIWidgetType::Panel:       return "Color";
    case UIWidgetType::Image:       return "Tint";
    case UIWidgetType::Button:      return "Normal Color";
    case UIWidgetType::TextInput:   return "Back Color";
    case UIWidgetType::ComboBox:    return "Back Color";
    case UIWidgetType::ListView:    return "Back Color";
    case UIWidgetType::ProgressBar: return "Back Color";
    case UIWidgetType::Toast:       return "Back Color";
    case UIWidgetType::TabBox:      return "Tab Color";
    // The heading band, not the body: the body is whatever the author put in
    // the section and has its own surface, and the only text an accordion draws
    // itself is the heading.
    case UIWidgetType::Accordion:   return "Header Color";
    case UIWidgetType::DatePicker:  return "Back Color";
    // The ColorPicker's background is a surface, but nothing READABLE stands on
    // it: its field and its strips are the colour under test, and measuring a
    // marker ring against them would report a number about a colour the author
    // did not choose.
    case UIWidgetType::ColorPicker: return "Back Color";
    case UIWidgetType::TreeView:    return "Back Color";
    default:                        return nullptr;
    }
}

// …and which one carries text that has to be read.
const char* textPropOf(const UIElement& e)
{
    switch (e.type())
    {
    case UIWidgetType::Text:      return "Color";
    case UIWidgetType::CheckBox:  return "Text Color";
    case UIWidgetType::TextInput: return "Text Color";
    case UIWidgetType::ComboBox:  return "Text Color";
    case UIWidgetType::TabBox:    return "Text Color";
    case UIWidgetType::Accordion: return "Text Color";
    case UIWidgetType::DatePicker: return "Text Color";
    case UIWidgetType::RadioButton: return "Text Color";
    case UIWidgetType::TreeView:   return "Text Color";
    case UIWidgetType::Toast:      return "Text Color";
    default:                      return nullptr;
    }
}

glm::vec4 colorProp(const UIElement& e, const char* name)
{
    const UIPropValue v = e.getPropAny(name);
    return v.type == UIPropType::Color ? v.col : glm::vec4(0.0f);
}

// `src` laid over `dst`. Both sRGB, and the mix is done in sRGB on purpose:
// this asks what an 8-bit framebuffer ends up holding, and that is what every
// backend's "over" blend writes into it.
glm::vec4 over(const glm::vec4& src, const glm::vec4& dst)
{
    const float a = std::clamp(src.a, 0.0f, 1.0f);
    return glm::vec4(glm::mix(glm::vec3(dst), glm::vec3(src), a), 1.0f);
}
} // namespace

float uiRelativeLuminance(const glm::vec4& srgb)
{
    return 0.2126f * srgbToLinear(srgb.r)
         + 0.7152f * srgbToLinear(srgb.g)
         + 0.0722f * srgbToLinear(srgb.b);
}

float uiContrastRatio(const glm::vec4& a, const glm::vec4& b)
{
    const float la = uiRelativeLuminance(a), lb = uiRelativeLuminance(b);
    const float hi = std::max(la, lb), lo = std::min(la, lb);
    return (hi + 0.05f) / (lo + 0.05f);
}

std::vector<UIContrastFinding> uiCheckContrast(const UIWidgetTree& tree,
                                               const glm::vec4& backdrop,
                                               float minRatio)
{
    std::vector<UIContrastFinding> out;
    for (const auto& ep : tree.elements)
    {
        if (!ep) continue;
        const UIElement& e = *ep;
        const char* tp = textPropOf(e);
        if (!tp) continue;

        // What this text stands on. Its own surface when it has one (a field
        // paints its own background), else the nearest ancestor that has one,
        // else the page. Everything between is transparent and composited in
        // order, so a tinted overlay over a dark panel is measured as what the
        // eye gets and not as either of the two.
        int againstId = 0;
        const char* againstProp = nullptr;
        std::vector<const UIElement*> chain;
        int guard = 0;
        // A PICTURE under the text: a textured Image drawn before it in the
        // same parent, at any level on the way up (the parchment under a card's
        // text). Its colours are in the texture, which this check cannot read,
        // and measuring against whatever lies behind the picture would report
        // a number about a place the text does not stand on. Not judged.
        bool onPicture = false;
        for (const UIElement* c = &e;
             c && !onPicture && guard++ <= static_cast<int>(tree.elements.size());)
        {
            if (const char* sp = surfacePropOf(*c))
            {
                chain.push_back(c);
                // The lowest one is what the finding names: the surface the
                // text is actually written on, whatever is stacked behind it.
                if (!againstProp) { againstId = c->id; againstProp = sp; }
                // Opaque: nothing behind it can show through, so stop.
                if (colorProp(*c, sp).a >= 0.999f) break;
            }
            for (const auto& sp : tree.elements)
            {
                if (!sp || sp.get() == c) break;
                if (sp->parentId == c->parentId && sp->type() == UIWidgetType::Image &&
                    sp->visible && !sp->texture.empty())
                { onPicture = true; break; }
            }
            c = c->parentId != 0 ? tree.find(c->parentId) : nullptr;
        }
        if (onPicture) continue;
        glm::vec4 back = backdrop;
        back.a = 1.0f;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            back = over(colorProp(**it, surfacePropOf(**it)), back);

        const glm::vec4 authored = colorProp(e, tp);
        const glm::vec4 text = over(authored, back);
        const float ratio = uiContrastRatio(text, back);

        // WCAG's own exception: large text is legible at a lower ratio, and 24
        // px is where it puts the line. Scaled rather than hard-coded to 3, so
        // a project that asks for AAA (7) gets AAA's large-text bar (4.5) too.
        const UIPropValue fs = e.getPropAny("FontSize");
        const float fontSize = fs.type == UIPropType::Float ? fs.f : 0.0f;
        const float required = fontSize >= 24.0f ? minRatio * (3.0f / 4.5f) : minRatio;
        if (ratio >= required) continue;

        out.push_back({ e.id, tp, againstId, againstProp ? againstProp : "",
                        text, back, ratio, required, fontSize });
    }
    return out;
}

// ── Item-level JSON, public (collaboration addresses single elements) ───────
std::string uiElementToJson(const UIElement& e) { return uiElementToJsonObj(e).dump(); }

std::unique_ptr<UIElement> uiElementFromJson(const std::string& json)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return nullptr;
    // A mistyped field ("id": "x") makes json::value() throw; the callers are
    // fed by collaboration peers and hand-edited files, so it is a refusal.
    try
    {
        return uiElementFromJsonObj(j);
    }
    catch (const nlohmann::json::exception&)
    {
        return nullptr;
    }
}

// ── A selection of several elements (docs/he-apps-plan.md D4) ────────────────

std::vector<int> uiSelectionRoots(const UIWidgetTree& tree, const std::vector<int>& ids)
{
    const auto selected = [&ids](int id)
    { return std::find(ids.begin(), ids.end(), id) != ids.end(); };
    std::vector<int> out;
    // Walking the tree rather than `ids` is what makes the answer come back in
    // paint order whatever order the ids were clicked in.
    for (const auto& ep : tree.elements)
    {
        if (!ep || !selected(ep->id)) continue;
        bool covered = false;
        int cur = ep->parentId;
        for (std::size_t guard = 0; cur != 0 && guard <= tree.elements.size(); ++guard)
        {
            if (selected(cur)) { covered = true; break; }
            const UIElement* p = tree.find(cur);
            cur = p ? p->parentId : 0;
        }
        if (!covered) out.push_back(ep->id);
    }
    return out;
}

std::vector<int> uiElementsInside(const UIWidgetTree& tree, const UIWidgetRect& box,
                                  const UIWidgetCanvas* canvas)
{
    const float bx1 = box.x + box.w, by1 = box.y + box.h;
    std::vector<int> hit;
    for (const auto& ep : tree.elements)
    {
        if (!ep || !uiElementEffectiveVisible(tree, *ep)) continue;
        const UIWidgetRect r = uiElementRect(tree, *ep, canvas);
        if (r.x >= box.x && r.y >= box.y && r.x + r.w <= bx1 && r.y + r.h <= by1)
            hit.push_back(ep->id);
    }
    return uiSelectionRoots(tree, hit);
}

// ── Copy and paste ───────────────────────────────────────────────────────────

std::string uiElementsToClipboard(const UIWidgetTree& tree, const std::vector<int>& ids)
{
    const std::vector<int> roots = uiSelectionRoots(tree, ids);
    if (roots.empty()) return std::string();
    // The roots and everything under them, gathered by id first…
    std::vector<int> take = roots;
    for (std::size_t i = 0; i < take.size(); ++i)
        for (int c : tree.childrenOf(take[i]))
            take.push_back(c);
    // …then written in TREE order, so the document keeps what lies over what
    // and a paste can add the elements front to back without a second pass.
    nlohmann::json je = nlohmann::json::array();
    for (const auto& ep : tree.elements)
        if (ep && std::find(take.begin(), take.end(), ep->id) != take.end())
            je.push_back(uiElementToJsonObj(*ep));
    nlohmann::json doc;
    doc["elements"] = std::move(je);
    return doc.dump();
}

std::vector<int> uiElementsFromClipboard(UIWidgetTree& tree, const std::string& json,
                                         int parentId, float offsetX, float offsetY)
{
    std::vector<int> out;
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return out;
    if (parentId != 0)
    {
        const UIElement* p = tree.find(parentId);
        if (!p || p->refusesChildren()) return out;
    }
    const nlohmann::json& arr = j.value("elements", nlohmann::json::array());
    if (!arr.is_array() || arr.empty()) return out;

    // Two passes, because the document is in PAINT order and a child may well
    // be painted before its parent (moveElement moves the parent's entry, not
    // the child's): first every element gets its fresh id, then the parent
    // links are rewritten through the finished map. A parent link that names
    // nothing in the document is what makes an element a root.
    std::vector<std::pair<int, int>> remap;   // old id → new id
    std::vector<int> added;
    for (const auto& o : arr)
    {
        std::unique_ptr<UIElement> e = uiElementFromJsonObj(o);
        if (!e) continue;
        const int oldId = e->id;
        const int fresh = tree.add(std::move(e));
        remap.emplace_back(oldId, fresh);
        added.push_back(fresh);
    }
    for (int fresh : added)
    {
        UIElement* e = tree.find(fresh);
        if (!e) continue;
        int newParent = 0;
        bool root = true;
        for (const auto& m : remap)
            if (m.first == e->parentId) { newParent = m.second; root = false; break; }
        if (root)
        {
            newParent = parentId;
            e->posX += offsetX;
            e->posY += offsetY;
            out.push_back(fresh);
        }
        e->parentId = newParent;
    }
    return out;
}

// ── Lining a selection up ────────────────────────────────────────────────────

int uiAlignElements(UIWidgetTree& tree, const std::vector<int>& ids, UIAlignOp op,
                    const UIWidgetCanvas* canvas)
{
    struct Item { UIElement* e; UIWidgetRect r; };
    std::vector<Item> items;
    for (int id : uiSelectionRoots(tree, ids))
    {
        UIElement* e = tree.find(id);
        if (!e) continue;
        // Placed by its box: nothing here can move it.
        if (e->parentId != 0)
            if (const UIElement* p = tree.find(e->parentId); p && p->laysOutChildren())
                continue;
        items.push_back({ e, uiElementRect(tree, *e, canvas) });
    }
    if (items.empty()) return 0;

    // The frame the edges are measured against.
    UIWidgetRect frame{};
    if (items.size() >= 2)
    {
        float x0 = items[0].r.x, y0 = items[0].r.y;
        float x1 = x0 + items[0].r.w, y1 = y0 + items[0].r.h;
        for (const Item& it : items)
        {
            x0 = std::min(x0, it.r.x);           y0 = std::min(y0, it.r.y);
            x1 = std::max(x1, it.r.x + it.r.w);  y1 = std::max(y1, it.r.y + it.r.h);
        }
        frame = { x0, y0, x1 - x0, y1 - y0 };
    }
    else
    {
        const UIElement& e = *items[0].e;
        if (e.parentId != 0)
        {
            const UIElement* p = tree.find(e.parentId);
            if (!p) return 0;
            frame = uiElementRect(tree, *p, canvas);
        }
        else
        {
            frame = canvasRectOf(tree, canvas);
        }
    }

    // The distance each rect has to move, in canvas units. Written as a
    // position delta divided by the element's unit scale, which is how
    // uiElementRect turns posX into a rect edge.
    const auto moveBy = [&](Item& it, float dx, float dy)
    {
        if (std::abs(dx) < 0.0001f && std::abs(dy) < 0.0001f) return false;
        float us = 1.0f, vs = 1.0f;
        uiElementUnitScale(tree, *it.e, us, vs, canvas);
        if (us <= 0.0f) us = 1.0f;
        if (vs <= 0.0f) vs = 1.0f;
        it.e->posX += dx / us;
        it.e->posY += dy / vs;
        return true;
    };

    int moved = 0;
    switch (op)
    {
    case UIAlignOp::Left:
        for (Item& it : items) moved += moveBy(it, frame.x - it.r.x, 0.0f);
        break;
    case UIAlignOp::HCenter:
        for (Item& it : items)
            moved += moveBy(it, (frame.x + frame.w * 0.5f) - (it.r.x + it.r.w * 0.5f), 0.0f);
        break;
    case UIAlignOp::Right:
        for (Item& it : items) moved += moveBy(it, (frame.x + frame.w) - (it.r.x + it.r.w), 0.0f);
        break;
    case UIAlignOp::Top:
        for (Item& it : items) moved += moveBy(it, 0.0f, frame.y - it.r.y);
        break;
    case UIAlignOp::VCenter:
        for (Item& it : items)
            moved += moveBy(it, 0.0f, (frame.y + frame.h * 0.5f) - (it.r.y + it.r.h * 0.5f));
        break;
    case UIAlignOp::Bottom:
        for (Item& it : items) moved += moveBy(it, 0.0f, (frame.y + frame.h) - (it.r.y + it.r.h));
        break;
    case UIAlignOp::DistributeH:
    case UIAlignOp::DistributeV:
    {
        // Three or more: the outermost two stay, the rest are spaced so the
        // GAPS between neighbours come out equal. Equal gaps rather than equal
        // centres, because elements of different widths spaced by centre look
        // uneven, and what an eye reads is the space between them.
        if (items.size() < 3) return 0;
        const bool h = op == UIAlignOp::DistributeH;
        std::sort(items.begin(), items.end(), [h](const Item& a, const Item& b)
                  { return h ? a.r.x < b.r.x : a.r.y < b.r.y; });
        float extent = 0.0f;
        for (const Item& it : items) extent += h ? it.r.w : it.r.h;
        const Item& last = items.back();
        const float span = h ? (last.r.x + last.r.w) - items[0].r.x
                             : (last.r.y + last.r.h) - items[0].r.y;
        const float gap = (span - extent) / static_cast<float>(items.size() - 1);
        float at = h ? items[0].r.x : items[0].r.y;
        for (Item& it : items)
        {
            moved += h ? moveBy(it, at - it.r.x, 0.0f) : moveBy(it, 0.0f, at - it.r.y);
            at += (h ? it.r.w : it.r.h) + gap;
        }
        break;
    }
    }
    return moved;
}


// How far each state is in, indexed by UIEffectState: the blended amounts where
// a manager drives them (an element with a Transition), else 0 or 1.
static void stateEffectWeights(const UIWidgetTree& tree, const UIElement& e,
                               const UIElementRenderState& st, float* w)
{
	w[static_cast<int>(UIEffectState::Hovered)]  = st.hoverAmount();
	w[static_cast<int>(UIEffectState::Pressed)]  = st.pressAmount();
	w[static_cast<int>(UIEffectState::Focused)]  =
		st.focusT >= 0.0f ? st.focusT : (st.focused ? 1.0f : 0.0f);
	w[static_cast<int>(UIEffectState::Disabled)] =
		st.disabledT >= 0.0f ? st.disabledT : (uiElementEffectiveEnabled(tree, e) ? 0.0f : 1.0f);
}

UIStateXform uiStateEffectXform(const UIWidgetTree& tree, const UIElement& e,
                                const UIWidgetRect& rect, const UIWidgetCanvas& canvas,
                                const UIElementRenderState& st)
{
	bool any = false;
	for (const UIStateEffect& fx : e.stateEffects) any = any || fx.active();
	if (!any) return {};                        // nearly every element, every frame

	float w[static_cast<int>(UIEffectState::COUNT)];
	stateEffectWeights(tree, e, st, w);
	float scale = 1.0f, ox = 0.0f, oy = 0.0f;
	for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
	{
		const UIStateEffect& fx = e.stateEffects[s];
		scale *= 1.0f + (fx.scale - 1.0f) * w[s];
		ox += fx.offsetX * w[s];
		oy += fx.offsetY * w[s];
	}
	if (scale == 1.0f && ox == 0.0f && oy == 0.0f) return {};

	float eus = 1.0f, evs = 1.0f;
	uiElementUnitScale(tree, e, eus, evs, &canvas);
	const glm::vec2 centre((rect.x + rect.w * 0.5f) * canvas.scaleX,
	                       (rect.y + rect.h * 0.5f) * canvas.scaleY);
	return { scale, centre * (1.0f - scale)
	                + glm::vec2(ox * canvas.scaleX * eus, oy * canvas.scaleY * evs) };
}

bool uiEmitElement(const UIWidgetTree& tree, const UIElement& e, const UIWidgetRect& rect,
                   const UIWidgetCanvas& canvas, const UIElementRenderState& st,
                   const HE::UUID& matId, std::vector<UIRenderObject>& out, UIEmitted* info)
{
	const float sx = canvas.scaleX;
	const float sy = canvas.scaleY;
	// Rect in pixels.
	HE::UIWidgetRect px;
	px.x = rect.x * sx; px.y = rect.y * sy;
	px.w = rect.w * sx; px.h = rect.h * sy;

	// Cut off by a clipping ancestor? An element with nothing left of it
	// is dropped here rather than handed to the backend to scissor
	// away — that covers both an empty clip rect (clippers that do not
	// overlap each other) and a rect that simply misses this element,
	// which is every row of a list that is scrolled out of view.
	HE::UIWidgetRect clip{};
	const bool clipped = HE::uiElementClipRect(tree, e, clip, &canvas);
	if (clipped)
	{
		if (clip.w <= 0.0f || clip.h <= 0.0f) return false;
		if (rect.x + rect.w <= clip.x || rect.x >= clip.x + clip.w ||
		    rect.y + rect.h <= clip.y || rect.y >= clip.y + clip.h) return false;
	}

	// The element draws itself (quads + glyphs) into `out`. The scale
	// handed over turns one of THIS element's units into a pixel, so an
	// embedded widget's factor belongs in it: its rect is already
	// scaled, and a font size that is not would come out 1/factor too
	// big — the one part of an element that is not a rectangle.
	float eus = 1.0f, evs = 1.0f;
	HE::uiElementUnitScale(tree, e, eus, evs, &canvas);
	// ── The drop shadow, emitted BEFORE the element ──────────────────
	// It is the element's own shape once more, in one colour, offset and
	// softened — a quad like any other, which is why "Schicht 0" needs
	// no blur pass and works in every backend.
	//
	// Before render() so it lands UNDER this element's own quads and
	// over everything drawn earlier, which is where a shadow belongs;
	// the vector is appended to, never inserted into.
	//
	// Grown by the blur on every side: the falloff reaches that far past
	// the shape, and a quad cut off at the shape's edge would show the
	// shadow as a hard line. The shader measures the shape against a box
	// inset by exactly that much (see UIRenderObject::blur).
	const size_t emitStart = out.size();
	if (e.shadow && e.hasSurfaceStyle() && e.shadowColor.a > 0.001f)
	{
		const float blurPx = std::max(0.0f, e.shadowBlur * sy * evs);
		UIRenderObject sh;
		// The offset is a length on each axis and takes that axis's
		// factor; the blur is one number and follows the radius.
		sh.position = { px.x + e.shadowOffsetX * sx * eus - blurPx,
		                px.y + e.shadowOffsetY * sy * evs - blurPx };
		sh.size     = { px.w + 2.0f * blurPx, px.h + 2.0f * blurPx };
		sh.color    = e.shadowColor;
		sh.type     = 0;
		sh.cornerRadius = e.cornerRadius * (sy * evs);
		sh.blur     = blurPx;
		out.push_back(std::move(sh));
	}
	const size_t firstQuad = out.size();
	// A material with no path on the element is the one its state effects
	// generated (WidgetManager::resolveElementAssets): light, drawn on a quad
	// of its own OVER the element's — the surface keeps its texture, border,
	// gradient and corners, which a material in its place would all replace.
	const bool fxOverlay = matId != HE::UUID{} && e.material.empty();
	e.render(px, st, fxOverlay ? HE::UUID{} : matId, sy * evs, out);
	if (fxOverlay && out.size() > firstQuad)
	{
		UIRenderObject light;
		light.position        = { px.x, px.y };
		light.size            = { px.w, px.h };
		light.materialAssetId = matId;
		light.cornerRadius    = e.cornerRadius * (sy * evs);   // the outline the light is cut to
		out.push_back(std::move(light));
	}

	// ── The element's state, handed to its material (D5 Schicht 1) ───
	// Stamped onto the quads that actually carry the material, not onto
	// the first quad like the border: the border asks "which quad is the
	// surface", this asks "which quad will a shader read it in", and a
	// widget that draws its material on a second quad still means it.
	//
	// Through hoverAmount()/pressAmount(), never the raw hoverT/pressT:
	// those carry the -1 "nobody is driving this" sentinel, and a
	// negative hover in a shader is a black button.
	if (matId != HE::UUID{} || !e.partMaterials.empty())
	{
		// The same four amounts the state effects blend by, so a focus or a
		// disable that eases on the quad eases in the shader too. Disabled
		// through the ancestors: a button in a disabled form IS disabled.
		float w[static_cast<int>(UIEffectState::COUNT)];
		stateEffectWeights(tree, e, st, w);
		glm::vec4 state(w[0], w[1], w[2], w[3]);
		// A material never sees its quad's alpha (it gets the colour's rgb), so
		// the light of a fading element is faded here: all of it is
		// proportional to the state.
		if (fxOverlay) state *= HE::uiElementEffectiveOpacity(tree, e);
		// …the element's own material, or one of its parts' (a knob's).
		const auto ofThisElement = [&](const HE::UUID& id)
		{
			if (id == HE::UUID{}) return false;
			if (id == matId) return true;
			for (const UIElement::PartMaterial& p : e.partMaterials) if (p.id == id) return true;
			return false;
		};
		for (size_t qi = firstQuad; qi < out.size(); ++qi)
			if (ofThisElement(out[qi].materialAssetId)) out[qi].uiState = state;
	}

	// ── The border, stamped onto the element's SURFACE ────────────────
	// Only the FIRST quad an element emits, and only when it covers the
	// element's whole rect. That is the background — the surface the
	// border belongs to. Stamping every quad would outline a progress
	// bar's fill as well as its track, and a slider's handle as well as
	// its groove; testing the rect is what tells a background apart from
	// a part drawn on top of one, without any widget type knowing that
	// borders exist.
	if ((e.maxCornerRadius() > 0.0f || e.borderWidth > 0.0f || e.gradient ||
	     e.innerShadow) && out.size() > firstQuad)
	{
		UIRenderObject& first = out[firstQuad];
		const bool coversRect =
			first.type == 0 &&
			std::abs(first.position.x - px.x) < 0.5f &&
			std::abs(first.position.y - px.y) < 0.5f &&
			std::abs(first.size.x - px.w)     < 0.5f &&
			std::abs(first.size.y - px.h)     < 0.5f;
		if (coversRect)
		{
			// A length, so it scales with the canvas — and clamped the
			// way the shaders clamp it, so a radius larger than the box
			// is a capsule rather than a mistake.
			// All four take the SAME factor: a radius is a length along
			// the shorter way round its corner, and giving x and y their
			// own scale would turn a circle into an ellipse the shaders
			// cannot draw.
			if (e.maxCornerRadius() > 0.0f)
				first.cornerRadius = e.cornerRadius * (sy * evs);
			if (e.borderWidth > 0.0f)
			{
				// In pixels like every other length here, so a scaled
				// canvas scales the line with the box it outlines.
				first.borderWidth = e.borderWidth * sy * evs;
				first.borderColor = e.borderColor;
			}
			if (e.gradient)
			{
				// The angle is not a length, so it does NOT scale.
				first.gradient         = true;
				first.gradientColor    = e.gradientColor;
				first.gradientAngleDeg = e.gradientAngle;
				first.gradientShape    = e.gradientShape;
			}
			// The inner shadow rides on the surface itself, because it
			// has to be cut off by the surface's own shape — a second
			// quad could not be.
			if (e.innerShadow && e.innerShadowColor.a > 0.001f)
			{
				first.innerShadowBlur  = std::max(0.0f, e.innerShadowBlur)
				                       * sy * evs;
				first.innerShadowColor = e.innerShadowColor;
			}
		}
	}

	// ── State effects without a material ──────────────────────────────
	// The tint leans the element's OWN quads towards a colour (not the
	// shadow: a shadow that turns white on hover is a glow nobody asked
	// for). The scale and shift take everything, shadow included, and the
	// ancestors' with them, so a label moves with its button.
	{
		float w[static_cast<int>(UIEffectState::COUNT)];
		stateEffectWeights(tree, e, st, w);
		// Towards grey first, so the tint keeps its colour. Every colour the
		// quads carry; what a TEXTURE holds is beyond a quad's reach.
		float grey = 0.0f;
		for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
			grey += e.stateEffects[s].desaturate * w[s];
		if (grey = std::min(grey, 1.0f); grey > 0.0f)
			for (size_t i = firstQuad; i < out.size(); ++i)
				for (glm::vec4* c : { &out[i].color, &out[i].borderColor, &out[i].gradientColor })
				{
					const float lum = 0.299f * c->r + 0.587f * c->g + 0.114f * c->b;
					c->r += (lum - c->r) * grey;
					c->g += (lum - c->g) * grey;
					c->b += (lum - c->b) * grey;
				}
		for (int s = 0; s < static_cast<int>(UIEffectState::COUNT); ++s)
		{
			const glm::vec4& tint = e.stateEffects[s].tint;
			const float k = std::clamp(tint.a * w[s], 0.0f, 1.0f);
			if (k <= 0.0f) continue;
			for (size_t i = firstQuad; i < out.size(); ++i)
			{
				out[i].color.r += (tint.r - out[i].color.r) * k;
				out[i].color.g += (tint.g - out[i].color.g) * k;
				out[i].color.b += (tint.b - out[i].color.b) * k;
			}
		}
		const UIStateXform fx =
			uiStateEffectXform(tree, e, rect, canvas, st).then(st.inherited);
		if (!fx.identity())
			for (size_t i = emitStart; i < out.size(); ++i)
			{
				UIRenderObject& o = out[i];
				o.position = o.position * fx.scale + fx.shift;
				o.size    *= fx.scale;
				// Every length on the quad, or a grown box keeps a thin
				// border and a tight corner.
				o.cornerRadius    *= fx.scale;
				o.borderWidth     *= fx.scale;
				o.blur            *= fx.scale;
				o.innerShadowBlur *= fx.scale;
			}
	}

	// Inherited opacity and the disabled dim, applied to whatever the
	// element emitted — same reason as the clip below: a widget type
	// with five quads gets both right without knowing they exist.
	// Multiplied, never assigned: an element's own colours keep their
	// alpha, they are only faded further.
	// …and the thing under the hand is half there. A drag whose source
	// stays solid in its old place reads as a copy, which is the wrong
	// promise for a gesture that is about to move something.
	const float alpha = HE::uiElementEffectiveOpacity(tree, e)
	                  * (st.dragging ? HE::kUIDraggedAlpha : 1.0f);
	const bool  usable = HE::uiElementEffectiveEnabled(tree, e);
	if (alpha < 1.0f || !usable)
	{
		const float dim = usable ? 1.0f : HE::kUIDisabledDim;
		for (size_t i = emitStart; i < out.size(); ++i)
		{
			out[i].color.r *= dim;
			out[i].color.g *= dim;
			out[i].color.b *= dim;
			out[i].color.a *= alpha;
		}
	}
	// A part drawn with a material of the TYPE's making (the radial fill of a
	// ProgressBar) gets its final alpha as state.z: a material is handed the
	// quad colour's rgb and nothing else.
	for (size_t i = emitStart; i < out.size(); ++i)
		if (out[i].materialAssetId != HE::UUID{} && out[i].materialAssetId != matId)
			out[i].uiState.z = out[i].color.a;

	// Every quad the element just emitted inherits the clip. Stamped
	// here rather than passed into render(), so no widget type has to
	// know clipping exists — a type that emits five quads gets it right
	// by construction.
	if (clipped)
	{
		const glm::vec4 r(clip.x * sx, clip.y * sy,
		                  std::max(clip.w * sx, 0.0f), std::max(clip.h * sy, 0.0f));
		for (size_t i = emitStart; i < out.size(); ++i) out[i].clipRect = r;
	}

	// Rotation, folded down the chain: the quads are shifted so the
	// element's own pivot lands where its ancestors' rotations carried
	// it, and then everything turns about that point. Stamped like the
	// clip above, so no widget type has to know rotation exists.
	{
		HE::UIRotation rot;
		if (HE::uiElementRotation(tree, e, rot, &canvas))
		{
			const float shiftX = (rot.dstX - rot.srcX) * sx;
			const float shiftY = (rot.dstY - rot.srcY) * sy;
			const float rad = rot.degrees * 3.14159265358979323846f / 180.0f;
			const glm::vec2 pivot(rot.dstX * sx, rot.dstY * sy);
			for (size_t i = emitStart; i < out.size(); ++i)
			{
				out[i].position.x += shiftX;
				out[i].position.y += shiftY;
				out[i].rotation      = rad;
				out[i].rotationPivot = pivot;
			}
		}
	}

	if (info) { info->px = px; info->eus = eus; info->evs = evs; }
	return true;
}


const UIElement& uiFocusRingTarget(const UIWidgetTree& tree, const UIElement& e)
{
	// A search field is a rounded panel with an icon and an inset text field
	// inside it: the field takes the keyboard, but the thing a person sees is the
	// panel, and a ring around the field is a small rectangle floating inside a
	// pill. The first ancestor marked focusFrame wears the ring instead.
	for (int p = e.parentId; p != 0; )
	{
		const UIElement* anc = tree.find(p);
		if (!anc) break;
		if (anc->focusFrame) return *anc;
		p = anc->parentId;
	}
	return e;
}

void uiEmitRing(const UIWidgetTree& tree, const UIElement& ringOn, const UIWidgetCanvas& canvas,
                const glm::vec4& colour, std::vector<UIRenderObject>& out)
{
	constexpr float kRing = 2.0f;   // pixels
	const float sx = canvas.scaleX, sy = canvas.scaleY;
	const std::size_t ringFirst = out.size();
	const UIWidgetRect rr = uiElementRect(tree, ringOn, &canvas);
	float rus = 1.0f, rvs = 1.0f;
	uiElementUnitScale(tree, ringOn, rus, rvs, &canvas);
	// It follows the element's OWN corners: four hairlines can only draw a
	// square, and around a rounded field that reads as a drawing mistake rather
	// than as focus. No fill and a border — the shaders blend the border over
	// the fill, so a transparent fill leaves the outline.
	//
	// ON the element's edge, not around it. Outside would be the prettier ring
	// and it is the one that disappears: a text field clips its own glyphs to
	// its rect, a list row is clipped by its box, and a ring drawn two pixels
	// beyond the edge is two pixels of clipped-away band.
	UIRenderObject ro;
	ro.position = { rr.x * sx, rr.y * sy };
	ro.size     = { rr.w * sx, rr.h * sy };
	ro.color    = glm::vec4(0.0f);
	ro.cornerRadius = ringOn.maxCornerRadius() > 0.0f
		? ringOn.cornerRadius * (sy * rvs) : glm::vec4(0.0f);
	ro.borderWidth  = kRing;
	ro.borderColor  = colour;
	out.push_back(std::move(ro));
	// Clipped by whatever clips the element the ring is drawn ON — which for a
	// focus frame is NOT the focused element.
	UIWidgetRect rclip{};
	if (uiElementClipRect(tree, ringOn, rclip, &canvas))
	{
		const glm::vec4 r(rclip.x * sx, rclip.y * sy,
		                  std::max(rclip.w * sx, 0.0f), std::max(rclip.h * sy, 0.0f));
		for (std::size_t k = ringFirst; k < out.size(); ++k) out[k].clipRect = r;
	}
}

// ── Wrap in a container / change the type ────────────────────────────────────

// Make `e` sit exactly on `target` (canvas units) as a top-left anchored box.
// The anchor is given up on purpose: inside a container that was just sized to
// fit, "where it was" is the only thing worth keeping.
static void placeElementAt(const UIWidgetTree& tree, UIElement& e, const UIWidgetRect& target,
                           const UIWidgetCanvas* canvas)
{
    uiSetAnchorPreset(e, 0);
    e.pivotX = e.pivotY = 0.0f;
    float us = 1.0f, vs = 1.0f;
    uiElementUnitScale(tree, e, us, vs, canvas);
    if (us <= 0.0f) us = 1.0f;
    if (vs <= 0.0f) vs = 1.0f;
    e.sizeX = target.w / us;
    e.sizeY = target.h / vs;
    const UIWidgetRect now = uiElementRect(tree, e, canvas);
    e.posX += (target.x - now.x) / us;
    e.posY += (target.y - now.y) / vs;
}

int uiWrapElements(UIWidgetTree& tree, const std::vector<int>& ids, UIWidgetType container,
                   const UIWidgetCanvas* canvas)
{
    const std::vector<int> roots = uiSelectionRoots(tree, ids);
    if (roots.empty()) return 0;
    const UIElement* first = tree.find(roots.front());
    if (!first) return 0;
    const int parentId = first->parentId;
    for (int id : roots)
        if (const UIElement* e = tree.find(id); !e || e->parentId != parentId) return 0;
    if (!makeUIElement(container)->acceptsChildren()) return 0;

    // Where everything is now, and in which order it stands among its siblings.
    struct Item { int id; UIWidgetRect r; };
    std::vector<Item> items;
    for (int sib : tree.childrenOf(parentId))
        if (std::find(roots.begin(), roots.end(), sib) != roots.end())
            items.push_back({ sib, uiElementRect(tree, *tree.find(sib), canvas) });
    float x0 = items[0].r.x, y0 = items[0].r.y, x1 = x0 + items[0].r.w, y1 = y0 + items[0].r.h;
    for (const Item& it : items)
    {
        x0 = std::min(x0, it.r.x);          y0 = std::min(y0, it.r.y);
        x1 = std::max(x1, it.r.x + it.r.w); y1 = std::max(y1, it.r.y + it.r.h);
    }
    const UIWidgetRect bounds{ x0, y0, x1 - x0, y1 - y0 };

    const int wrapId = tree.add(container);
    // In the place of the first of them, so a row in a box stays where it was.
    if (!tree.moveElement(wrapId, parentId, items.front().id))
    {
        tree.removeSubtree(wrapId);
        return 0;
    }
    UIElement* wrap = tree.find(wrapId);
    const UIElement* parent = parentId != 0 ? tree.find(parentId) : nullptr;
    if (parent && parent->laysOutChildren())
    {
        // The box places it; all it can say is how much room it wants.
        wrap->sizeX = bounds.w;
        wrap->sizeY = bounds.h;
    }
    else
        placeElementAt(tree, *wrap, bounds, canvas);

    for (const Item& it : items) tree.moveElement(it.id, wrapId, 0);
    // A container that does not place its children leaves each where it was.
    if (!wrap->laysOutChildren())
        for (const Item& it : items)
            placeElementAt(tree, *tree.find(it.id), it.r, canvas);
    return wrapId;
}

bool uiCanChangeElementType(const UIWidgetTree& tree, int id, UIWidgetType type)
{
    const UIElement* e = tree.find(id);
    if (!e || e->type() == type || type == UIWidgetType::WidgetRef
        || e->type() == UIWidgetType::WidgetRef) return false;
    return tree.childrenOf(id).empty() || !makeUIElement(type)->refusesChildren();
}

// ── Move a whole subtree and keep it where it is ─────────────────────────────

bool uiMoveElementKeepingRect(UIWidgetTree& tree, int id, int newParentId, int beforeSiblingId,
                              const UIWidgetCanvas* canvas, const UIWidgetRect* landAt)
{
    if (!tree.canMoveElement(id, newParentId)) return false;
    const UIElement* before = tree.find(id);
    const UIWidgetRect keep = landAt ? *landAt : uiElementRect(tree, *before, canvas);
    if (!tree.moveElement(id, newParentId, beforeSiblingId)) return false;

    UIElement& e = *tree.find(id);
    float us = 1.0f, vs = 1.0f;
    uiElementUnitScale(tree, e, us, vs, canvas);
    if (us <= 0.0f) us = 1.0f;
    if (vs <= 0.0f) vs = 1.0f;
    const UIElement* parent = newParentId != 0 ? tree.find(newParentId) : nullptr;
    const int stretched = e.stretchedAxes();
    if (parent && parent->laysOutChildren())
    {
        if (stretched & UIElement::kAxisX) { e.anchorMaxX = e.anchorMinX; e.sizeX = keep.w / us; }
        if (stretched & UIElement::kAxisY) { e.anchorMaxY = e.anchorMinY; e.sizeY = keep.h / vs; }
        return true;
    }
    // The rect is linear in size and position whatever the anchor: one pass
    // for the size (a stretching anchor's inset moves the width one for one,
    // a point anchor's size IS the width), then one for the position, which
    // the pivot couples to the size.
    UIWidgetRect now = uiElementRect(tree, e, canvas);
    e.sizeX += (keep.w - now.w) / us;
    e.sizeY += (keep.h - now.h) / vs;
    now = uiElementRect(tree, e, canvas);
    e.posX += (keep.x - now.x) / us;
    e.posY += (keep.y - now.y) / vs;
    return true;
}

namespace
{
    // Where a step would land: the new parent and the sibling to stand before.
    bool stepTarget(const UIWidgetTree& tree, int id, UIHierarchyStep step,
                    int& parentOut, int& beforeOut)
    {
        const UIElement* e = tree.find(id);
        if (!e) return false;
        const std::vector<int> sibs = tree.childrenOf(e->parentId);
        const auto it = std::find(sibs.begin(), sibs.end(), id);
        if (it == sibs.end()) return false;
        const std::size_t i = static_cast<std::size_t>(it - sibs.begin());
        switch (step)
        {
        case UIHierarchyStep::Up:
            if (i == 0) return false;
            parentOut = e->parentId; beforeOut = sibs[i - 1];
            return true;
        case UIHierarchyStep::Down:
            if (i + 1 >= sibs.size()) return false;
            parentOut = e->parentId; beforeOut = i + 2 < sibs.size() ? sibs[i + 2] : 0;
            return true;
        case UIHierarchyStep::Out:
        {
            if (e->parentId == 0) return false;
            const UIElement* p = tree.find(e->parentId);
            if (!p) return false;
            const std::vector<int> up = tree.childrenOf(p->parentId);
            const auto pit = std::find(up.begin(), up.end(), p->id);
            parentOut = p->parentId;
            beforeOut = (pit != up.end() && pit + 1 != up.end()) ? *(pit + 1) : 0;
            return true;
        }
        case UIHierarchyStep::In:
            if (i == 0) return false;
            parentOut = sibs[i - 1]; beforeOut = 0;
            return tree.canMoveElement(id, parentOut);
        }
        return false;
    }
}

bool uiCanStepElement(const UIWidgetTree& tree, int id, UIHierarchyStep step)
{
    int parent = 0, before = 0;
    return stepTarget(tree, id, step, parent, before);
}

bool uiStepElement(UIWidgetTree& tree, int id, UIHierarchyStep step, const UIWidgetCanvas* canvas)
{
    int parent = 0, before = 0;
    if (!stepTarget(tree, id, step, parent, before)) return false;
    return uiMoveElementKeepingRect(tree, id, parent, before, canvas);
}

bool uiChangeElementType(UIWidgetTree& tree, int id, UIWidgetType type)
{
    if (!uiCanChangeElementType(tree, id, type)) return false;
    for (auto& slot : tree.elements)
    {
        if (!slot || slot->id != id) continue;
        // Through the file form: everything every element has (place, anchors,
        // material, bindings, effects) comes across with it. What the new type
        // does not know is dropped, which is what changing the type means.
        nlohmann::json o = uiElementToJsonObj(*slot);
        o["type"] = uiWidgetTypeName(type);
        std::unique_ptr<UIElement> fresh;
        try { fresh = uiElementFromJsonObj(o); }
        catch (const nlohmann::json::exception&) { return false; }
        if (!fresh || fresh->type() != type) return false;
        // The type's own properties by NAME and kind: a Text's "Text" is the
        // Button's "Text", whatever each of them calls it in its file form.
        for (const UIPropDesc& was : slot->properties())
            for (const UIPropDesc& now : fresh->properties())
                if (now.name == was.name && now.type == was.type)
                    fresh->setProp(now.name, slot->getProp(was.name));
        // The default name is the type's; one somebody typed stays.
        if (fresh->name == slot->typeName()) fresh->name = fresh->typeName();
        slot = std::move(fresh);
        return true;
    }
    return false;
}

} // namespace HE
