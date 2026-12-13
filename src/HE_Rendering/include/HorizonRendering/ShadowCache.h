#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>
#include "../HE_RENDERING_API.h"
#include "RenderWorld.h"
#include <Math/AABB.h>
#include <glm/glm.hpp>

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
        int               shiftX = 0, shiftY = 0;   // move both kept maps by this many texels first (new = old + shift)
        std::vector<Rect> rects, staticRects;
        uint32_t          pages = 0, staticPages = 0;   // pages drawn (counters)
    };

    void begin(const ShadowData& shadow, int res, uint64_t epoch);
    // The shadow casters among `objects`, keyed by entity and order within it: one that appeared, went or drew
    // differently is marked at its old and its new bounds.
    void trackObjects(const std::vector<RenderObject>& objects);
    // The GPU foliage's jobs (moving casters): one that appeared, went or changed is marked; with `cameraMoved` also every
    // straddler (its plants' levels follow the camera).
    void trackFoliage(const std::vector<FoliageGpuLayer>& layers, bool cameraMoved);
    // `staticToo`: a static caster's box (both maps), else a moving caster's (the final map only).
    void mark(const AABB& box, bool staticToo = true);
    void finish();
    void reset() { *this = ShadowPageCache{}; }

    int            cascades() const { return m_count; }
    const Cascade& cascade(int c) const { return m_out[static_cast<size_t>(c)]; }
    uint32_t       pagesDrawn() const;

    // `vp` (GL clip, orthographic) narrowed to `r`: drawn into the viewport `r` it puts every texel where `vp` would.
    static glm::mat4 cropViewProj(const glm::mat4& vp, int res, const Rect& r);

private:
    struct Entry { uint64_t hash = 0; AABB box; };
    void markRect(int c, Rect r, bool staticToo);

    int      m_count = 0, m_res = 0;
    uint64_t m_epoch = 0;
    bool     m_valid = false;
    Cascade  m_out[ShadowData::kMaxCascades];
    glm::mat4 m_vp[ShadowData::kMaxCascades] = {};
    std::unordered_map<uint64_t, Entry> m_objects, m_jobs;
};

} // namespace HE
