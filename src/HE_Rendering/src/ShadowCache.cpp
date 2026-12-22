#include "HorizonRendering/ShadowCache.h"
#include <ContentManager/ContentManager.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <glm/gtc/matrix_transform.hpp>

namespace HE {
namespace {

// A word at a time (xor, odd multiply, xor-shift: each step is a bijection of h, so one changed word always changes the
// result), the word count known at compile time so the loads inline. Byte-wise FNV-1a over a 200-byte object, with a
// runtime-sized copy per field, was most of the 24 ms a frame that 100k casters cost on D3D12 (scene d, step 20).
template <class T> uint64_t mixv(uint64_t h, const T& v)
{
    const auto step = [&h](uint64_t w) { h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; };
    const unsigned char* b = reinterpret_cast<const unsigned char*>(&v);
    size_t i = 0;
    for (; i + 8 <= sizeof(T); i += 8) { uint64_t w; std::memcpy(&w, b + i, 8); step(w); }
    if constexpr (sizeof(T) % 8 != 0) { uint64_t w = 0; std::memcpy(&w, b + i, sizeof(T) % 8); step(w); }
    return h;
}

// The same cascade but moved: everything but the projected origin agrees (light direction, extent, depth anchor).
bool sameBasis(const glm::mat4& a, const glm::mat4& b)
{
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
        {
            if (c == 3 && r < 2) continue;
            const float x = a[c][r], y = b[c][r];
            if (std::fabs(x - y) > 1e-5f * std::max(1.0f, std::max(std::fabs(x), std::fabs(y)))) return false;
        }
    return true;
}

ShadowPageCache::Rect toPages(int res, float x0, float y0, float x1, float y1)
{
    const int P = ShadowPageCache::kPage;
    ShadowPageCache::Rect r;
    r.x0 = std::clamp(static_cast<int>(std::floor(x0 / P)) * P, 0, res);
    r.y0 = std::clamp(static_cast<int>(std::floor(y0 / P)) * P, 0, res);
    r.x1 = std::clamp(static_cast<int>(std::ceil(x1 / P)) * P, 0, res);
    r.y1 = std::clamp(static_cast<int>(std::ceil(y1 / P)) * P, 0, res);
    return r;
}

bool overlaps(const ShadowPageCache::Rect& a, const ShadowPageCache::Rect& b)
{
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

// A caster whose triangles are not known: it alone puts the scene over finish()'s cost gate (the sums are 64-bit).
constexpr uint32_t kUnknownTris = ~0u;

// All of a caster but where it is (pos, box), which a floating-origin shift moves.
uint64_t casterHash(const RenderObject& o)
{
    uint64_t h = 1469598103934665603ull;
    h = mixv(h, o.transform[0]); h = mixv(h, o.transform[1]); h = mixv(h, o.transform[2]);
    h = mixv(h, o.meshAssetId); h = mixv(h, o.materialAssetId); h = mixv(h, o.lod); h = mixv(h, o.maskedShadow);
    h = mixv(h, o.instanceBlock);
    for (const RenderSection& s : o.sections) { h = mixv(h, s.indexOffset); h = mixv(h, s.indexCount); h = mixv(h, s.materialAssetId); }
    return h;
}

} // namespace

void ShadowPageCache::begin(const ShadowData& shadow, int res, uint64_t epoch, const glm::dvec3& origin)
{
    // A floating-origin shift: last frame's position p is p - shift now, so last frame's maps are VP * T(shift).
    m_shift = glm::vec3(origin - m_origin);
    m_origin = origin;
    if (m_shift != glm::vec3(0.0f))
        for (glm::mat4& vp : m_vp) vp = vp * glm::translate(glm::mat4(1.0f), m_shift);
    const int n = std::clamp(shadow.enabled ? shadow.cascadeCount : 0, 0, ShadowData::kMaxCascades);
    const bool fresh = !m_valid || n != m_count || res != m_res || epoch != m_epoch;
    m_count = n; m_res = res; m_epoch = epoch; m_valid = n > 0;
    m_gate = false;
    for (int c = 0; c < n; ++c)
    {
        Cascade& o = m_out[c];
        o = Cascade{};
        const glm::mat4& vp = shadow.cascadeViewProj[c];
        if (fresh || !sameBasis(vp, m_vp[c])) o.full = true;
        else
        {
            // The texel grid is world-anchored (cascadeTexelSnapOffset), so the origin moved by whole texels.
            const float half = 0.5f * static_cast<float>(res);
            const float fx = (vp[3][0] - m_vp[c][3][0]) * half, fy = -(vp[3][1] - m_vp[c][3][1]) * half;
            o.shiftX = static_cast<int>(std::lround(fx));
            o.shiftY = static_cast<int>(std::lround(fy));
            if (std::fabs(fx - o.shiftX) > 0.05f || std::fabs(fy - o.shiftY) > 0.05f
                || std::abs(o.shiftX) >= res || std::abs(o.shiftY) >= res)
                o.full = true;
            else
            {
                // What the move uncovered: a column band, and a row band beside it (where the two overlapped, markRect
                // would merge them into their bounding rect, the whole map: every diagonal move drew everything).
                Rect col;
                if (o.shiftX > 0) col = toPages(res, 0.0f, 0.0f, float(o.shiftX), float(res));
                if (o.shiftX < 0) col = toPages(res, float(res + o.shiftX), 0.0f, float(res), float(res));
                markRect(c, col, true);
                const float x0 = static_cast<float>(o.shiftX > 0 ? col.x1 : 0), x1 = static_cast<float>(o.shiftX < 0 ? col.x0 : res);
                if (o.shiftY > 0) markRect(c, toPages(res, x0, 0.0f, x1, float(o.shiftY)), true);
                if (o.shiftY < 0) markRect(c, toPages(res, x0, float(res + o.shiftY), x1, float(res)), true);
            }
        }
        if (o.full) { o.fullStatic = true; o.shiftX = o.shiftY = 0; }
        m_vp[c] = vp;
    }
    for (int c = n; c < ShadowData::kMaxCascades; ++c) m_out[c] = Cascade{};
}

void ShadowPageCache::markRect(int c, Rect r, bool staticToo)
{
    Cascade& o = m_out[c];
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return;
    // Overlapping rects become one (no texel drawn twice).
    auto add = [](std::vector<Rect>& list, Rect q)
    {
        for (size_t i = 0; i < list.size();)
            if (overlaps(list[i], q))
            {
                const Rect e = list[i];
                q = { std::min(q.x0, e.x0), std::min(q.y0, e.y0), std::max(q.x1, e.x1), std::max(q.y1, e.y1) };
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                i = 0;
            }
            else ++i;
        list.push_back(q);
    };
    if (!o.full) add(o.rects, r);
    if (staticToo && !o.fullStatic) add(o.staticRects, r);
}

void ShadowPageCache::mark(const AABB& box, bool staticToo)
{
    if (!m_valid) return;
    const float res = static_cast<float>(m_res);
    for (int c = 0; c < m_count; ++c)
    {
        if (m_out[c].full && (m_out[c].fullStatic || !staticToo)) continue;
        if (!box.isValid()) { m_out[c].full = true; m_out[c].fullStatic |= staticToo; continue; }
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (int k = 0; k < 8; ++k)
        {
            const glm::vec3 p((k & 1) ? box.max.x : box.min.x, (k & 2) ? box.max.y : box.min.y, (k & 4) ? box.max.z : box.min.z);
            const glm::vec4 q = m_vp[c] * glm::vec4(p, 1.0f);   // orthographic: w = 1
            const float tx = (q.x + 1.0f) * 0.5f * res, ty = (1.0f - q.y) * 0.5f * res;
            x0 = std::min(x0, tx); x1 = std::max(x1, tx); y0 = std::min(y0, ty); y1 = std::max(y1, ty);
        }
        if (x1 < 0.0f || y1 < 0.0f || x0 > res || y0 > res) continue;
        markRect(c, toPages(m_res, x0 - 1.0f, y0 - 1.0f, x1 + 1.0f, y1 + 1.0f), staticToo);   // a texel for the raster's rounding
    }
}

uint32_t ShadowPageCache::trianglesOf(const RenderObject& o)
{
    if (!m_content || o.isCluster()) return kUnknownTris;
    TriCount& e = m_triCounts[std::hash<HE::UUID>{}(o.meshAssetId) & 63u];
    if (!e.tris || e.id != o.meshAssetId)
    {
        const StaticMeshAsset* m = m_content->getStaticMesh(o.meshAssetId);
        e = { o.meshAssetId, m && !m->indices.empty() ? static_cast<uint32_t>(m->indices.size() / 3) : kUnknownTris };
    }
    return e.tris;
}

void ShadowPageCache::trackObjects(const RenderWorld& world, const ContentManager* content)
{
    m_content = content;
    m_gate = content != nullptr;
    std::fill(std::begin(m_triCounts), std::end(m_triCounts), TriCount{});
    // A map of 100k casters rebuilt every frame (a node each) cost 20+ ms on D3D12 (scene d, step 20), comparing all of
    // them in flat lists still 3-5 ms (step 28). The extractor says which slots of the static prefix it rebuilt
    // (dirtyObjects): only those are looked at, as long as no walk was missed, nothing was shifted and the casters stay
    // the same ones. The frame after a walk that rebuilt everything compares all once more: the backends set
    // maskedShadow on the rebuilt objects after this has run.
    const std::vector<RenderObject>& objects = world.objects;
    const size_t n = std::min<size_t>(world.meshObjectCount, objects.size());
    const bool partial = n == m_slot.size() && !world.objectsAllDirty && !m_recheck && world.walkSerial - m_walk <= 1
                      && m_shift == glm::vec3(0.0f);
    m_walk    = world.walkSerial;
    m_recheck = world.objectsAllDirty;

    uint32_t lastEntity = ~0u, ordinal = 0;
    uint64_t tris = 0;   // of the casters taken
    auto take = [&](const RenderObject& o)   // o's place in m_objectsNow, -1 when it casts nothing
    {
        ordinal = o.entityId == lastEntity ? ordinal + 1 : 0;
        lastEntity = o.entityId;
        if (!o.castsShadow) return -1;
        const uint32_t t = trianglesOf(o);
        tris += t;
        m_objectsNow.push_back(Tracked{ (uint64_t(o.entityId) << 32) | ordinal, casterHash(o), glm::vec3(o.transform[3]), o.worldBounds, t });
        return static_cast<int>(m_objectsNow.size()) - 1;
    };
    if (!partial || !trackDirty(world))
    {
        m_objectsNow.clear();
        m_slot.resize(n);
        tris = 0;
        for (size_t i = 0; i < n; ++i) m_slot[i] = take(objects[i]);
        m_prefixTris = tris;
        compareList(m_prefix);
    }
    m_objectsNow.clear();
    lastEntity = ~0u;
    tris = 0;
    for (size_t i = n; i < objects.size(); ++i) take(objects[i]);
    m_tailTris = tris;
    compareList(m_tail);
    m_content = nullptr;
}

bool ShadowPageCache::trackDirty(const RenderWorld& world)
{
    for (const uint32_t s : world.dirtyObjects)
    {
        const RenderObject& o = world.objects[s];
        const int32_t i = m_slot[s];
        if (o.castsShadow != (i >= 0)) return false;
        if (i < 0) continue;
        Tracked& was = m_prefix[static_cast<size_t>(i)];
        if (static_cast<uint32_t>(was.key >> 32) != o.entityId) return false;   // another entity moved into the slot
        Tracked now{ was.key, casterHash(o), glm::vec3(o.transform[3]), o.worldBounds, was.tris };
        if (was.hash == now.hash && samePlace(was, now)) continue;
        now.tris = trianglesOf(o);   // another mesh or level; a mesh that became resident changes the bounds
        m_prefixTris += now.tris;
        m_prefixTris -= was.tris;
        markWas(was.box); mark(now.box); was = now;
    }
    return true;
}

// The extractor lists the same entities in the same order frame after frame: that is compared pairwise; a list that
// changed shape (something came, went) is compared by key, both sorted. `was` ends up in list order and both keep their
// storage.
void ShadowPageCache::compareList(std::vector<Tracked>& was)
{
    std::vector<Tracked>& now = m_objectsNow;
    bool aligned = now.size() == was.size();
    for (size_t i = 0; aligned && i < now.size(); ++i) aligned = now[i].key == was[i].key;
    if (aligned)
    {
        for (size_t i = 0; i < now.size(); ++i)
            if (was[i].hash != now[i].hash || !samePlace(was[i], now[i])) { markWas(was[i].box); mark(now[i].box); }
    }
    else
    {
        // The hash is part of the order: an entry with the same key and another hash is one gone and one new (both marked).
        const auto order = [](const Tracked& a, const Tracked& b) { return a.key != b.key ? a.key < b.key : a.hash < b.hash; };
        m_sorted = now;
        std::sort(m_sorted.begin(), m_sorted.end(), order);
        std::sort(was.begin(), was.end(), order);   // last frame's list is dropped below, its order is not needed
        size_t a = 0, b = 0;
        while (a < was.size() || b < m_sorted.size())
        {
            if (b == m_sorted.size() || (a < was.size() && order(was[a], m_sorted[b]))) markWas(was[a++].box);
            else if (a == was.size() || order(m_sorted[b], was[a])) mark(m_sorted[b++].box);
            else
            {
                if (!samePlace(was[a], m_sorted[b])) { markWas(was[a].box); mark(m_sorted[b].box); }
                ++a; ++b;
            }
        }
    }
    was.swap(now);
}

bool ShadowPageCache::samePlace(const Tracked& was, const Tracked& now) const
{
    if (m_shift == glm::vec3(0.0f))
        return was.pos == now.pos && was.box.min == now.box.min && was.box.max == now.box.max;
    // Shifted: the same place up to the rounding of p - shift (and of the matrices the shift made the walk rebuild).
    const float tol = 1e-6f * (glm::length(now.pos) + glm::length(m_shift)) + 1e-5f;
    const auto same = [&](const glm::vec3& a, const glm::vec3& b) {
        const glm::vec3 d = glm::abs(a - m_shift - b);
        return d.x <= tol && d.y <= tol && d.z <= tol;
    };
    return same(was.pos, now.pos) && same(was.box.min, now.box.min) && same(was.box.max, now.box.max);
}

bool ShadowPageCache::cameraMoved(const glm::vec3& now, const glm::vec3& last) const
{
    if (m_shift == glm::vec3(0.0f)) return now != last;
    const glm::vec3 d = glm::abs(last - m_shift - now);
    const float tol = 1e-6f * (glm::length(now) + glm::length(m_shift)) + 1e-5f;
    return d.x > tol || d.y > tol || d.z > tol;
}

void ShadowPageCache::markWas(const AABB& box, bool staticToo)
{
    if (m_shift == glm::vec3(0.0f) || !box.isValid()) { mark(box, staticToo); return; }
    AABB b = box;
    b.min -= m_shift; b.max -= m_shift;
    mark(b, staticToo);
}

void ShadowPageCache::trackFoliage(const std::vector<FoliageGpuLayer>& layers, bool cameraMoved, bool staticToo)
{
    std::unordered_map<uint64_t, Entry> now;
    for (size_t li = 0; li < layers.size(); ++li)
    {
        const FoliageGpuLayer& L = layers[li];
        if (!L.castsShadow) continue;
        uint64_t lh = 1469598103934665603ull;
        lh = mixv(lh, L.parent); lh = mixv(lh, L.levels); lh = mixv(lh, L.store.get());
        for (int k = 0; k < L.levels && k < FoliageGpuLayer::kLevels; ++k) { lh = mixv(lh, L.mesh[k]); lh = mixv(lh, L.material[k]); }
        for (const FoliageGpuJob& j : L.jobs)
        {
            if (!j.castsShadow) continue;
            m_gate = false;   // GPU foliage counts as expensive
            uint64_t h = lh;
            h = mixv(h, j.count); h = mixv(h, j.level); h = mixv(h, j.levelMask); h = mixv(h, j.keep);
            const uint64_t key = mixv(mixv(1469598103934665603ull, li), j.first);
            now[key] = Entry{ h, j.bounds };
            if (cameraMoved && j.level < 0) { mark(j.bounds, staticToo); continue; }   // its plants pick their levels on the GPU
            const auto it = m_jobs.find(key);
            if (it == m_jobs.end()) mark(j.bounds, staticToo);
            else if (it->second.hash != h) { markWas(it->second.box, staticToo); mark(j.bounds, staticToo); }
        }
    }
    for (const auto& [k, e] : m_jobs)
        if (!now.count(k)) markWas(e.box, staticToo);
    m_jobs.swap(now);
}

void ShadowPageCache::finish()
{
    const int64_t area = int64_t(m_res) * m_res;
    // Few rects (more become their bounding rect), and one that covers most of the map is the whole map (one clear, one cull).
    auto settle = [area](std::vector<Rect>& list, bool& full) -> uint32_t
    {
        if (!full && list.size() > static_cast<size_t>(kMaxRects))
        {
            Rect b = list[0];
            for (const Rect& r : list) b = { std::min(b.x0, r.x0), std::min(b.y0, r.y0), std::max(b.x1, r.x1), std::max(b.y1, r.y1) };
            list.assign(1, b);
        }
        int64_t covered = 0;
        for (const Rect& r : list) covered += int64_t(r.x1 - r.x0) * (r.y1 - r.y0);
        if (!full && covered * 10 >= area * 6) full = true;
        if (full) { list.clear(); covered = area; }
        return static_cast<uint32_t>(covered / (int64_t(kPage) * kPage));
    };
    // The cost gate. A moved cascade costs copies of nearly the whole static and final map (through the scratch layer),
    // drawing the casters costs their triangles. With few of them a moved cascade is drawn straight into the final map,
    // as without the cache; its static map is rebuilt when something needs it again. RTX 4070, 2048² (step 28): 0.8M
    // caster triangles lose 0.2-0.4 ms to the copies, 2.7M break even, 8M win 1.5 ms. GPU foliage counts as expensive.
    // shortcut: all casters of the world are counted, not those in the cascade: a big world with few casters nearby
    // keeps paying the copies; count per cascade if such a scene shows up.
    const bool cheap = m_gate && m_prefixTris + m_tailTris < static_cast<uint64_t>(area / 2);
    for (int c = 0; c < m_count; ++c)
    {
        Cascade& o = m_out[c];
        const bool moved = o.shiftX != 0 || o.shiftY != 0;   // never on a cascade that is full already (begin)
        o.direct = cheap && moved;
        if (o.direct || (m_staleStatic[c] && (moved || o.full || !o.rects.empty())))
        {
            o.full = o.fullStatic = true;
            o.shiftX = o.shiftY = 0;
        }
        if (o.fullStatic) m_staleStatic[c] = o.direct;
        o.staticPages = settle(o.staticRects, o.fullStatic);
        if (o.fullStatic) o.full = true;
        o.pages  = settle(o.rects, o.full);
        o.render = o.full || !o.rects.empty();
        if (o.direct) o.staticPages = 0;
    }
}

uint32_t ShadowPageCache::pagesDrawn() const
{
    uint32_t n = 0;
    for (int c = 0; c < m_count; ++c) n += m_out[c].pages;
    return n;
}

bool ShadowPageCache::keptMove(int c, bool yUp, Move& m) const
{
    const Cascade& k = m_out[static_cast<size_t>(c)];
    if (k.fullStatic || (k.shiftX == 0 && k.shiftY == 0)) return false;
    const int shx = k.shiftX, shy = yUp ? -k.shiftY : k.shiftY;
    m.sx = std::max(0, -shx); m.sy = std::max(0, -shy);
    m.w  = m_res - std::abs(shx); m.h = m_res - std::abs(shy);
    m.dx = m.sx + shx; m.dy = m.sy + shy;
    return true;
}

glm::mat4 ShadowPageCache::cropViewProj(const glm::mat4& vp, int res, const Rect& r)
{
    // NDC of the rect (y up): x in [a, b], y in [c, d]; scale and move that range onto [-1, 1].
    const float s = 2.0f / static_cast<float>(res);
    const float a = -1.0f + r.x0 * s, b = -1.0f + r.x1 * s;
    const float d = 1.0f - r.y0 * s, c = 1.0f - r.y1 * s;
    glm::mat4 m(1.0f);
    m[0][0] = 2.0f / (b - a); m[3][0] = -(a + b) / (b - a);
    m[1][1] = 2.0f / (d - c); m[3][1] = -(c + d) / (d - c);
    return m * vp;
}

} // namespace HE
