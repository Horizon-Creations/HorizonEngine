#include "doctest.h"
#include <HorizonRendering/ShadowCache.h>
#include <HorizonRendering/ClusterArena.h>
#include <glm/gtc/matrix_transform.hpp>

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

} // namespace

TEST_CASE("shadow cache: the first frame draws all, a still frame nothing")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.trackObjects({ caster(1, {}) }); c.finish();
    CHECK(c.cascade(0).full);
    CHECK(c.pagesDrawn() == 64);
    c.begin(sun(), 1024, 1); c.trackObjects({ caster(1, {}) }); c.finish();
    CHECK_FALSE(c.cascade(0).render);
    CHECK(c.pagesDrawn() == 0);
    c.begin(sun(), 1024, 2); c.finish();   // a new epoch
    CHECK(c.cascade(0).full);
}

TEST_CASE("shadow cache: a moved caster redraws its old and its new pages only")
{
    ShadowPageCache c;
    c.begin(sun(), 1024, 1); c.trackObjects({ caster(1, { -20.0f, 0.0f, 0.0f }) }); c.finish();
    c.begin(sun(), 1024, 1); c.trackObjects({ caster(1, { 20.0f, 0.0f, 0.0f }) }); c.finish();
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
    c.begin(sun(), 1024, 1); c.trackObjects({}); c.finish();
    REQUIRE(c.cascade(0).rects.size() == 1);
    CHECK(c.cascade(0).rects[0].x0 == 768);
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

TEST_CASE("a sun cascade cuts its clusters by its own texels, whatever the light's direction")
{
    // 20 units across at 2048 texels: 102.4 texels per unit, also after the light turns.
    const glm::mat4 proj = glm::ortho(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 100.0f);
    CHECK(HE::cascadeTexelsPerUnit(proj, 2048) == doctest::Approx(102.4f));
    const glm::mat4 turned = proj * glm::lookAt(glm::vec3(3.0f, 9.0f, -4.0f), glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(HE::cascadeTexelsPerUnit(turned, 2048) == doctest::Approx(102.4f));
}
