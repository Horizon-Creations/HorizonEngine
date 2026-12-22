#include "doctest.h"
#include <HorizonRendering/ShadowCache.h>
#include <HorizonRendering/ClusterArena.h>
#include <ContentManager/ContentManager.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cstdlib>
#include <vector>

using HE::ShadowPageCache;

namespace {

// A sun straight down over a 64 m square, 1024 texels: one texel = 1/16 m. `ox` moves the cascade by world metres.
ShadowData sun(float ox = 0.0f, float oz = 0.0f)
{
    ShadowData s;
    s.enabled = true;
    s.cascadeCount = 1;
    const glm::mat4 view = glm::lookAt(glm::vec3(ox, 100.0f, oz), glm::vec3(ox, 0.0f, oz), glm::vec3(0.0f, 0.0f, -1.0f));
    s.cascadeViewProj[0] = glm::ortho(-32.0f, 32.0f, -32.0f, 32.0f, 0.05f, 200.0f) * view;
    return s;
}

HE::AABB box(glm::vec3 c, float h)
{
    HE::AABB b; b.min = c - glm::vec3(h); b.max = c + glm::vec3(h); return b;
}

RenderObject caster(uint32_t entity, glm::vec3 at)
{
    RenderObject o;
    o.entityId = entity;
    o.transform = glm::translate(glm::mat4(1.0f), at);
    o.worldBounds = box(at, 0.5f);
    return o;
}

// A world of these objects with no static mesh prefix (meshObjectCount 0): every one is compared every frame.
void track(ShadowPageCache& c, std::vector<RenderObject> objects)
{
    RenderWorld w;
    w.objects = std::move(objects);
    c.trackObjects(w);
}

} // namespace

TEST_CASE("shadow cache: the first frame draws all, a still frame nothing")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); track(c, { caster(1, {}) }); c.finish();
    CHECK(c.cascade(0).full);
    CHECK(c.pagesDrawn() == 64);
    c.begin(sun(), 1024, 1); track(c, { caster(1, {}) }); c.finish();
    CHECK_FALSE(c.cascade(0).render);
    CHECK(c.pagesDrawn() == 0);
    c.begin(sun(), 1024, 2); c.finish();   // a new epoch
    CHECK(c.cascade(0).full);
}

TEST_CASE("shadow cache: a moved caster redraws its old and its new pages only")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); track(c, { caster(1, { -20.0f, 0.0f, 0.0f }) }); c.finish();
    c.begin(sun(), 1024, 1); track(c, { caster(1, { 20.0f, 0.0f, 0.0f }) }); c.finish();
    const ShadowPageCache::Cascade& k = c.cascade(0);
    REQUIRE(k.render);
    CHECK_FALSE(k.full);
    REQUIRE(k.rects.size() == 2);
    // x = -20 m is texel (−20 + 32) * 16 = 192 → page column 1; x = +20 m → texel 832 → page 6. z = 0 is row 512.
    int cols = 0;
    for (const ShadowPageCache::Rect& r : k.rects)
    {
        CHECK(r.x1 - r.x0 == 128);
        CHECK((r.x0 == 128 || r.x0 == 768));
        cols += r.x0;
        CHECK(r.y0 <= 512); CHECK(r.y1 >= 512);
    }
    CHECK(cols == 128 + 768);
    // Gone: its last pages once more.
    c.begin(sun(), 1024, 1); track(c, {}); c.finish();
    REQUIRE(c.cascade(0).rects.size() == 1);
    CHECK(c.cascade(0).rects[0].x0 == 768);
}

TEST_CASE("shadow cache: a caster list that changed shape marks only what came or went")
{
    ShadowPageCache c;
    const RenderObject a = caster(1, { -20.0f, 0.0f, 0.0f }), b = caster(2, { 0.0f, 0.0f, 0.0f }), d = caster(3, { 20.0f, 0.0f, 0.0f });
    c.begin(sun(), 1024, 1); track(c, { a, b, d }); c.finish();
    // The same casters in another order: nothing moved.
    c.begin(sun(), 1024, 1); track(c, { d, a, b }); c.finish();
    CHECK_FALSE(c.cascade(0).render);
    // The one in the middle (x = 0: pages 3 and 4, texels 384 .. 640) goes.
    c.begin(sun(), 1024, 1); track(c, { d, a }); c.finish();
    REQUIRE(c.cascade(0).rects.size() == 1);
    CHECK(c.cascade(0).rects[0].x0 == 384); CHECK(c.cascade(0).rects[0].x1 == 640);
    // It comes back while another one moves: both, and the unchanged ones stay.
    c.begin(sun(), 1024, 1); track(c, { d, caster(1, { -20.0f, 0.0f, 8.0f }), b }); c.finish();
    CHECK(c.cascade(0).rects.size() == 2);   // the middle pages once, the old and the new place of `a` as one rect
    c.begin(sun(), 1024, 1); track(c, { d, caster(1, { -20.0f, 0.0f, 8.0f }), b }); c.finish();
    CHECK_FALSE(c.cascade(0).render);
}

TEST_CASE("shadow cache: of the static prefix only the slots the extractor rebuilt are looked at")
{
    ShadowPageCache c;
    RenderWorld w;
    w.objects = { caster(1, { -20.0f, 0.0f, 0.0f }), caster(2, { 0.0f, 0.0f, 0.0f }) };
    w.meshObjectCount = 2;
    const auto walk = [&](bool allDirty, std::vector<uint32_t> dirty) {
        ++w.walkSerial;
        w.objectsAllDirty = allDirty;
        w.dirtyObjects = std::move(dirty);
        c.begin(sun(), 1024, 1); c.trackObjects(w); c.finish();
    };
    const auto move = [&](size_t slot, uint32_t entity, glm::vec3 at) { w.objects[slot] = caster(entity, at); };
    walk(true, {});
    CHECK(c.cascade(0).full);
    walk(false, {});   // the walk after a full one compares everything once more: nothing changed
    CHECK_FALSE(c.cascade(0).render);
    move(0, 1, { 20.0f, 0.0f, 0.0f });
    walk(false, {});   // not listed, so not looked at
    CHECK_FALSE(c.cascade(0).render);
    walk(false, { 0 });
    CHECK(c.cascade(0).rects.size() == 2);   // old and new place
    // A missed walk: the list cannot be trusted, all are compared.
    move(1, 2, { 0.0f, 0.0f, 20.0f });
    ++w.walkSerial;
    walk(false, {});
    CHECK(c.cascade(0).rects.size() >= 1);
    // Another entity moved into the slot (a destroy and a spawn): the one that went and the one that came.
    move(1, 3, { -20.0f, 0.0f, -20.0f });
    walk(false, { 1 });
    CHECK(c.cascade(0).rects.size() == 2);
    // It stops casting: its pages once more, then nothing.
    w.objects[1].castsShadow = false;
    walk(false, { 1 });
    CHECK(c.cascade(0).rects.size() == 1);
    walk(false, { 1 });
    CHECK_FALSE(c.cascade(0).render);
    // The prefix shrinks: what went is marked.
    w.objects.pop_back(); w.objects.pop_back();
    w.meshObjectCount = 0;
    walk(false, {});
    CHECK(c.cascade(0).rects.size() == 1);   // slot 0, the only one still casting
}

TEST_CASE("shadow cache: a moved cascade keeps its map and draws the uncovered band")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.finish();
    c.begin(sun(1.0f), 1024, 1); c.finish();   // 1 m right = 16 texels: the old map moves 16 texels left
    const ShadowPageCache::Cascade& k = c.cascade(0);
    CHECK_FALSE(k.full);
    CHECK(k.shiftX == -16);
    CHECK(k.shiftY == 0);
    REQUIRE(k.rects.size() == 1);
    CHECK(k.rects[0].x0 == 896); CHECK(k.rects[0].x1 == 1024);
    CHECK(k.rects[0].y0 == 0);   CHECK(k.rects[0].y1 == 1024);
    // Half a texel is no texel-grid move (the extractor's snap is gone): all of it.
    c.begin(sun(1.03125f), 1024, 1); c.finish();
    CHECK(c.cascade(0).full);
}

TEST_CASE("shadow cache: a diagonal move draws the two bands, not their bounding rect")
{
    for (const float ox : { 1.0f, -1.0f })
        for (const float oz : { 1.0f, -1.0f })
        {
            ShadowPageCache c;
            c.begin(sun(), 1024, 1); c.finish();
            c.begin(sun(ox, oz), 1024, 1); c.finish();
            const ShadowPageCache::Cascade& k = c.cascade(0);
            CHECK_FALSE(k.full);
            REQUIRE(k.staticRects.size() == 2);
            CHECK(k.staticPages == 15);   // of 64: a column of 8 and the 7 left of the row
            // Every texel the move uncovered (sampled per page) lies in one of the rects.
            for (int y = 64; y < 1024; y += 128)
                for (int x = 64; x < 1024; x += 128)
                {
                    const bool uncovered = (k.shiftX < 0 ? x >= 1024 + k.shiftX - 64 : x < k.shiftX + 64)
                                        || (k.shiftY < 0 ? y >= 1024 + k.shiftY - 64 : y < k.shiftY + 64);
                    const bool drawn = std::any_of(k.staticRects.begin(), k.staticRects.end(), [&](const ShadowPageCache::Rect& r)
                                                   { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; });
                    CHECK(drawn == uncovered);
                }
        }
}

TEST_CASE("shadow cache: a floating-origin shift alone draws nothing; a caster that moved with it still redraws")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); track(c, { caster(1, { 10.0f, 0.0f, 0.0f }), caster(2, { -10.0f, 0.0f, 0.0f }) }); c.finish();
    // The world moved back by 1000 m: the same cascade and the same casters, 1000 m lower in x.
    const glm::dvec3 o(1000.0, 0.0, 0.0);
    c.begin(sun(-1000.0f), 1024, 1, o);
    track(c, { caster(1, { -990.0f, 0.0f, 0.0f }), caster(2, { -1010.0f, 0.0f, 0.0f }) }); c.finish();
    CHECK_FALSE(c.cascade(0).render);
    CHECK(c.cascade(0).shiftX == 0);
    CHECK_FALSE(c.cameraMoved({ -1000.0f, 5.0f, 0.0f }, { 0.0f, 5.0f, 0.0f }));
    CHECK(c.cameraMoved({ -999.0f, 5.0f, 0.0f }, { 0.0f, 5.0f, 0.0f }));
    // The next shift, and caster 2 walked 2 m in the same frame: its pages, nothing else.
    c.begin(sun(-2000.0f), 1024, 1, glm::dvec3(2000.0, 0.0, 0.0));
    track(c, { caster(1, { -1990.0f, 0.0f, 0.0f }), caster(2, { -2008.0f, 0.0f, 0.0f }) }); c.finish();
    REQUIRE(c.cascade(0).render);
    CHECK_FALSE(c.cascade(0).full);
    CHECK(c.cascade(0).rects.size() == 1);
    // Another shift while caster 2 walks 30 m: its old place is redrawn where it is in this frame's coordinates
    // (-3008), not at last frame's numbers (-2008, 1000 m off).
    c.begin(sun(-3000.0f), 1024, 1, glm::dvec3(3000.0, 0.0, 0.0));
    track(c, { caster(1, { -2990.0f, 0.0f, 0.0f }), caster(2, { -3038.0f, 0.0f, 0.0f }) }); c.finish();
    REQUIRE(c.cascade(0).render);
    const glm::vec4 was = sun(-3000.0f).cascadeViewProj[0] * glm::vec4(-3008.0f, 0.0f, 0.0f, 1.0f);
    const float wx = (was.x / was.w + 1.0f) * 512.0f, wy = (1.0f - was.y / was.w) * 512.0f;
    bool covered = c.cascade(0).full;
    for (const ShadowPageCache::Rect& r : c.cascade(0).rects) covered = covered || (wx >= r.x0 && wx <= r.x1 && wy >= r.y0 && wy <= r.y1);
    CHECK(covered);
    // No shift: exact again (a millimetre is a move).
    c.begin(sun(-3000.0f), 1024, 1, glm::dvec3(3000.0, 0.0, 0.0));
    track(c, { caster(1, { -2990.0f, 0.0f, 0.001f }), caster(2, { -3038.0f, 0.0f, 0.0f }) }); c.finish();
    CHECK(c.cascade(0).render);
}

TEST_CASE("shadow cache: the crop puts every texel where the whole cascade would")
{
    const ShadowData s = sun();
    const ShadowPageCache::Rect r{ 256, 384, 512, 640 };
    const glm::mat4 crop = ShadowPageCache::cropViewProj(s.cascadeViewProj[0], 1024, r);
    for (glm::vec3 p : { glm::vec3(-10.0f, 3.0f, -5.0f), glm::vec3(-12.3f, 0.0f, 1.7f) })
    {
        const glm::vec4 a = s.cascadeViewProj[0] * glm::vec4(p, 1.0f), b = crop * glm::vec4(p, 1.0f);
        // Whole map: texel = (ndc + 1) / 2 * 1024. Crop, drawn into the viewport r: texel = r.x0 + (ndc' + 1) / 2 * width.
        CHECK((a.x + 1.0f) * 512.0f == doctest::Approx(r.x0 + (b.x + 1.0f) * 0.5f * (r.x1 - r.x0)).epsilon(1e-4));
        CHECK((1.0f - a.y) * 512.0f == doctest::Approx(r.y0 + (1.0f - b.y) * 0.5f * (r.y1 - r.y0)).epsilon(1e-4));
        CHECK(a.z == doctest::Approx(b.z));
    }
}

TEST_CASE("shadow cache: a moving caster redraws the final map, not the static one")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.finish();
    c.begin(sun(), 1024, 1);
    c.mark(box({ 0.0f, 0.0f, 0.0f }, 0.5f), /*staticToo=*/false);
    c.mark(box({ -20.0f, 0.0f, 0.0f }, 0.5f));
    c.finish();
    const ShadowPageCache::Cascade& k = c.cascade(0);
    CHECK_FALSE(k.full);
    CHECK_FALSE(k.fullStatic);
    CHECK(k.rects.size() == 2);         // both: the final map holds the static one
    REQUIRE(k.staticRects.size() == 1); // only the static caster's
    CHECK(k.staticRects[0].x0 == 128);
    CHECK(k.staticPages == 2);          // rows 384..640: two pages of one column
}

TEST_CASE("shadow cache: a backend's copies and draws, rows down and rows up")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.finish();
    ShadowPageCache::Move m;
    CHECK_FALSE(c.keptMove(0, false, m));   // not moved
    c.begin(sun(1.0f, 0.0f), 1024, 1);      // 1 m right = 16 texels: the old map moves 16 texels left, from 16 to 0
    c.mark(box({ -20.0f, 0.0f, 0.0f }, 0.5f));
    c.finish();
    REQUIRE(c.keptMove(0, false, m));
    CHECK(m.sx == 16); CHECK(m.dx == 0); CHECK(m.w == 1008);
    CHECK(m.sy == 0); CHECK(m.dy == 0); CHECK(m.h == 1024);
    // 1 m along z moves it by rows; GL's rows run the other way, so the same move reads mirrored there.
    ShadowPageCache r;
    r.begin(sun(), 1024, 1); r.finish();
    r.begin(sun(0.0f, 1.0f), 1024, 1); r.finish();
    const int shy = r.cascade(0).shiftY;
    REQUIRE(std::abs(shy) == 16);
    REQUIRE(r.keptMove(0, false, m));
    CHECK(m.dy - m.sy == shy); CHECK(m.h == 1008); CHECK(std::min(m.sy, m.dy) == 0); CHECK(m.w == 1024);
    REQUIRE(r.keptMove(0, true, m));
    CHECK(m.dy - m.sy == -shy); CHECK(m.h == 1008); CHECK(std::min(m.sy, m.dy) == 0);
    // The static casters draw first, then the final map: the same rect in each row order.
    struct V { int pass; ShadowPageCache::Rect r; bool whole; };
    auto views = [](const ShadowPageCache& cache, bool yUp) {
        std::vector<V> out;
        cache.forEachView(0, yUp, [&](int pass, const ShadowPageCache::Rect& r, bool whole) { out.push_back({ pass, r, whole }); });
        return out;
    };
    const std::vector<V> down = views(c, false), up = views(c, true);
    REQUIRE(down.size() == up.size());
    REQUIRE(down.size() >= 2);
    bool seenFinal = false;
    for (size_t i = 0; i < down.size(); ++i)
    {
        CHECK(down[i].pass == up[i].pass);
        if (down[i].pass == 2) seenFinal = true;
        else CHECK_FALSE(seenFinal);   // pass 1 before pass 2
        CHECK_FALSE(down[i].whole);
        CHECK(up[i].r.y0 == 1024 - down[i].r.y1);
        CHECK(up[i].r.y1 == 1024 - down[i].r.y0);
        CHECK(up[i].r.x0 == down[i].r.x0);
    }
    // A cascade drawn whole: one whole view per pass, and no move.
    c.begin(sun(1.0f, 0.0f), 1024, 2); c.finish();
    const std::vector<V> whole = views(c, false);
    REQUIRE(whole.size() == 2);
    CHECK((whole[0].pass == 1 && whole[0].whole));
    CHECK((whole[1].pass == 2 && whole[1].whole));
    CHECK_FALSE(c.keptMove(0, false, m));
}

TEST_CASE("shadow cache: a whole final map keeps the static map's move")
{
    // Foliage over most of the cascade: the final map is drawn whole, the static map still has to move (the backend
    // shifts it, then copies it into the final map).
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.finish();
    c.begin(sun(1.0f), 1024, 1);
    c.mark(box({ 1.0f, 0.0f, 0.0f }, 28.0f), /*staticToo=*/false);
    c.finish();
    const ShadowPageCache::Cascade& k = c.cascade(0);
    CHECK(k.full);
    CHECK_FALSE(k.fullStatic);
    CHECK(k.shiftX == -16);
    REQUIRE(k.staticRects.size() == 1);   // only the uncovered band
    CHECK(k.staticRects[0].x0 == 896);
}

TEST_CASE("shadow cache: a moved cascade of few triangles is drawn straight into the final map")
{
    ContentManager cm;
    const auto mesh = [&cm](const char* name, size_t tris)
    {
        StaticMeshAsset m;
        m.name = name;
        m.vertices.assign(8 * 3, 0.0f);
        m.indices.assign(tris * 3, 0u);
        return cm.registerStaticMesh(std::move(m));
    };
    const HE::UUID small = mesh("small", 12), big = mesh("big", 600000);   // the gate: half of 1024² texels, 524288

    RenderWorld w;   // a static prefix, walked incrementally like the extractor's
    w.objects = { caster(1, { 0.0f, 0.0f, 0.0f }), caster(2, { 5.0f, 0.0f, 5.0f }) };
    for (RenderObject& o : w.objects) o.meshAssetId = small;
    w.meshObjectCount = 2;
    w.objectsAllDirty = false;
    w.walkSerial = 1;

    ShadowPageCache c;
    std::vector<int> views;   // the pass of each draw, +10 for a rect
    const auto frame = [&](float ox)
    {
        c.begin(sun(ox), 1024, 1); c.trackObjects(w, &cm); c.finish();
        views.clear();
        c.forEachView(0, false, [&](int pass, const ShadowPageCache::Rect&, bool whole) { views.push_back(whole ? pass : pass + 10); });
        ++w.walkSerial;
        w.dirtyObjects.clear();
    };
    const auto change = [&](uint32_t slot, const HE::UUID& id, float y)
    {
        w.objects[slot] = caster(slot + 1, { 5.0f * float(slot), y, 5.0f * float(slot) });
        w.objects[slot].meshAssetId = id;
        w.dirtyObjects.push_back(slot);
    };
    ShadowPageCache::Move m;

    frame(0.0f);
    CHECK(views == std::vector<int>{ 1, 2 });   // the first frame draws both maps
    frame(1.0f);                                // moved by 16 texels: one plain draw, nothing copied
    CHECK(views == std::vector<int>{ 0 });
    CHECK_FALSE(c.keptMove(0, false, m));
    CHECK(c.cascade(0).pages == 64);
    frame(1.0f);                                // held still, nothing changed: the final map stands
    CHECK(views.empty());
    change(1, small, 1.0f);
    frame(1.0f);                                // a change needs the static map the direct draw left behind: once, whole
    CHECK(views == std::vector<int>{ 1, 2 });
    change(1, small, 2.0f);
    frame(1.0f);                                // then rects again
    CHECK(views == std::vector<int>{ 11, 12 });

    change(0, big, 0.0f);                       // the incremental walk keeps the triangle sum: expensive now
    frame(2.0f);
    CHECK_FALSE(c.cascade(0).direct);
    CHECK(c.keptMove(0, false, m));
    change(0, small, 0.0f);
    frame(3.0f);
    CHECK(c.cascade(0).direct);
    change(0, big, 0.0f);                       // expensive while the static map is behind: redrawn before anything is copied
    frame(4.0f);
    CHECK(views == std::vector<int>{ 1, 2 });
    CHECK_FALSE(c.keptMove(0, false, m));

    // GPU foliage that casts counts as expensive, however few the triangles of the objects.
    change(0, small, 0.0f);
    std::vector<FoliageGpuLayer> plants(1);
    plants[0].castsShadow = true;
    plants[0].jobs.resize(1);
    plants[0].jobs[0].castsShadow = true;
    plants[0].jobs[0].bounds = box({ 0.0f, 0.0f, 0.0f }, 1.0f);
    c.begin(sun(5.0f), 1024, 1); c.trackObjects(w, &cm); c.trackFoliage(plants, true); c.finish();
    CHECK_FALSE(c.cascade(0).direct);
}

TEST_CASE("a sun cascade cuts its clusters by its own texels, whatever the light's direction")
{
    // 20 units across at 2048 texels: 102.4 texels per unit, also after the light turns.
    const glm::mat4 proj = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 100.0f);
    CHECK(HE::cascadeTexelsPerUnit(proj, 2048) == doctest::Approx(102.4f));
    const glm::mat4 turned = proj * glm::lookAt(glm::vec3(3.0f, 9.0f, -4.0f), glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(HE::cascadeTexelsPerUnit(turned, 2048) == doctest::Approx(102.4f));
}
