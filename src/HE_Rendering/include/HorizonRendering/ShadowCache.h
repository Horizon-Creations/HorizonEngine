#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>
#include "../HE_RENDERING_API.h"
#include "RenderWorld.h"
#include <Math/AABB.h>
#include <glm/glm.hpp>

class ContentManager;

namespace HE {

// Cached sun cascades (gpu-driven step 15): what of each cascade has to be drawn again this frame. The cascades stay
// where the extractor fits them (texel-snapped, depth anchored along the light), so between two frames a cascade's map
// is the old one moved by whole texels; only what moved into it and what changed under it is drawn again. The rest of
// the map is kept. Measured on Präsi: every cascade drawn each frame costs 39 ms GPU, a kept one nothing.
//
// Two maps per cascade: the static one (meshes, the landscape: what changes rarely) and the final one, the static map with
// the moving casters (foliage, whose levels follow the camera, and skinned meshes) drawn over it. A rect of the final map
// is the static map's rect copied, then the moving casters drawn into it; so a moving camera redraws foliage, not meshes.
//
// One frame: begin() (the cascades and an epoch: a new epoch redraws all of them), then the changes (trackObjects,
// trackFoliage, mark for every box drawn differently than last frame, at its old and its new place), then finish().
// A rect is in texels of the cascade's map, x right, y down (the order of the rows in the texture), [x0, x1) x [y0, y1),
// rounded out to whole pages.
class HE_RENDERING_API ShadowPageCache
{
public:
    static constexpr int kPage     = 128;
    static constexpr int kMaxRects = 4;   // per cascade; more are merged into their bounding rect
    struct Rect { int x0 = 0, y0 = 0, x1 = 0, y1 = 0; };
    struct Cascade
    {
        bool              render = false;      // anything to draw
        bool              full   = false;      // the whole final map (rects unused)
        bool              fullStatic = false;  // the whole static map (staticRects unused); implies full
        bool              direct = false;      // everything straight into the final map, the static map left alone (finish)
        int               shiftX = 0, shiftY = 0;   // move both kept maps by this many texels first (new = old + shift)
        std::vector<Rect> rects, staticRects;
        uint32_t          pages = 0, staticPages = 0;   // pages drawn (counters)
    };

    // `origin`: the world's floating origin (RenderWorld::worldOrigin). When it moved since the last frame, everything kept
    // is rebased by the difference (the cascades are anchored in absolute coordinates, RenderExtractor), so a shift alone
    // draws nothing again.
    void begin(const ShadowData& shadow, int res, uint64_t epoch, const glm::dvec3& origin = glm::dvec3(0.0));
    // The camera moved since the last frame (`last`: where it was, in last frame's coordinates), a floating-origin shift
    // not counted. The backends redraw the moving casters that follow the camera (the landscape's levels, foliage) on it.
    bool cameraMoved(const glm::vec3& now, const glm::vec3& last) const;
    // The shadow casters among the world's objects, keyed by entity and order within it: one that appeared, went or
    // drew differently is marked at its old and its new bounds. Of the static mesh prefix (objects[0, meshObjectCount))
    // only the slots the extractor rebuilt (dirtyObjects) are looked at while its casters stay the same ones: looking at
    // all of them cost more than drawing them where the shadow pass is cheap (100k casters: 3-5 ms of CPU a frame).
    // `content`: where the casters' triangle counts come from, for finish()'s cost gate; without it (or for a mesh it
    // cannot resolve) a caster counts as too expensive to draw without the cache.
    void trackObjects(const RenderWorld& world, const ContentManager* content = nullptr);
    // The GPU foliage's jobs (moving casters): one that appeared, went or changed is marked; with `cameraMoved` also every
    // straddler (its plants' levels follow the camera).
    // staticToo: the backend draws the plants into the static map as well (D3D12: its meshes all go there), not only into the
    // final map's own pass (Metal, Vulkan).
    void trackFoliage(const std::vector<FoliageGpuLayer>& layers, bool cameraMoved, bool staticToo = false);
    // `staticToo`: a static caster's box (both maps), else a moving caster's (the final map only).
    void mark(const AABB& box, bool staticToo = true);
    // A box from LAST frame (where something was): moved into this frame's coordinates first (a floating-origin shift).
    void markWas(const AABB& box, bool staticToo = true);
    void finish();
    void reset() { *this = ShadowPageCache{}; }

    int            cascades() const { return m_count; }
    const Cascade& cascade(int c) const { return m_out[static_cast<size_t>(c)]; }
    uint32_t       pagesDrawn() const;

    // How a backend carries a cascade's frame out, in the rows of its own target: `yUp` = the rows run up from the bottom
    // (GL), else down from the top like Rect (D3D, Vulkan, Metal).
    // The kept maps follow their cascade by whole texels: copy [sx, sx + w) x [sy, sy + h) to [dx, dx + w) x [dy, dy + h)
    // (through a scratch layer, a copy cannot overlap itself) in the static map, and in the final map unless it is drawn whole.
    // False: nothing moves (no shift, or the whole static map is drawn again).
    struct Move { int sx = 0, sy = 0, dx = 0, dy = 0, w = 0, h = 0; };
    bool keptMove(int c, bool yUp, Move& m) const;
    // The draws of cascade c this frame: pass 1 (the static casters into the static map), then pass 2 (the static rect copied
    // into the final map, the moving casters drawn over it); `whole`: the entire layer, else one rect to scissor to.
    // A direct cascade is one pass 0: cleared, all casters into the final map, as a backend draws without the cache.
    // `f(pass, rect, whole)` per draw, pass 1 before pass 2 (a callback, not a list: it runs every frame).
    template <class F> void forEachView(int c, bool yUp, F&& f) const
    {
        const Cascade& k = m_out[static_cast<size_t>(c)];
        const Rect all{ 0, 0, m_res, m_res };
        auto rows = [&](const Rect& r) { return yUp ? Rect{ r.x0, m_res - r.y1, r.x1, m_res - r.y0 } : r; };
        if (k.direct) { f(0, all, true); return; }
        if (k.fullStatic) f(1, all, true);
        else for (const Rect& r : k.staticRects) f(1, rows(r), false);
        if (k.full) f(2, all, true);
        else for (const Rect& r : k.rects) f(2, rows(r), false);
    }

    // `vp` (GL clip, orthographic) narrowed to `r`: drawn into the viewport `r` it puts every texel where `vp` would.
    static glm::mat4 cropViewProj(const glm::mat4& vp, int res, const Rect& r);

private:
    struct Entry { uint64_t hash = 0; AABB box; };
    // key: entity and the object's ordinal within it; hash: all but where it is (pos, box), which a shift moves.
    struct Tracked { uint64_t key = 0, hash = 0; glm::vec3 pos{ 0.0f }; AABB box; uint32_t tris = 0; };
    struct TriCount { HE::UUID id; uint32_t tris = 0; };
    uint32_t trianglesOf(const RenderObject& o);
    bool samePlace(const Tracked& was, const Tracked& now) const;
    bool trackDirty(const RenderWorld& world);   // false: the prefix's casters changed shape, compare it as a list
    void compareList(std::vector<Tracked>& was);  // marks m_objectsNow against `was`, which then holds it
    void markRect(int c, Rect r, bool staticToo);

    int      m_count = 0, m_res = 0;
    uint64_t m_epoch = 0;
    bool     m_valid = false;
    glm::dvec3 m_origin{ 0.0 };
    glm::vec3  m_shift{ 0.0f };   // this frame's origin minus the last one's
    Cascade  m_out[ShadowData::kMaxCascades];
    glm::mat4 m_vp[ShadowData::kMaxCascades] = {};
    // Last frame's casters in list order, the static prefix and everything after it; all kept between frames, no allocation.
    std::vector<Tracked> m_prefix, m_tail, m_objectsNow, m_sorted;
    std::vector<int32_t> m_slot;          // per prefix slot: its caster's index in m_prefix, -1 = casts none
    uint64_t             m_walk    = 0;   // the extractor walk m_prefix was last brought up to
    bool                 m_recheck = false;   // that walk rebuilt everything: compare all of it once more (see trackObjects)
    std::unordered_map<uint64_t, Entry> m_jobs;
    // The cost gate (finish): triangles of the static casters, whether it may apply this frame (counts given, no GPU
    // foliage casts), and per cascade whether its static map was left behind by a direct draw.
    const ContentManager* m_content = nullptr;   // during trackObjects only
    TriCount m_triCounts[64];                    // a few meshes repeat: cleared each trackObjects
    uint64_t m_prefixTris = 0, m_tailTris = 0;
    bool     m_gate = false;
    bool     m_staleStatic[ShadowData::kMaxCascades] = {};
};

} // namespace HE
