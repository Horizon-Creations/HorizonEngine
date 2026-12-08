#include "doctest.h"
#include "EditorUndo.h"
#include <HorizonScene/WaterBrush.h>
#include <HorizonScene/WaterField.h>
#include <HorizonScene/WaterMesh.h>
#include <HorizonScene/WaterSurface.h>
#include <HorizonScene/TerrainSculpt.h>
#include <HorizonScene/TerrainPaint.h>
#include <HorizonScene/TerrainMeshGenerator.h>
#include <HorizonScene/TerrainSystem.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/WaterSurfaceComponent.h>
#include <ContentManager/ContentManager.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace water = HE::water;
namespace brush = HE::water::brush;
namespace sculpt = TerrainSculpt;

// The water brush's strokes (WaterBrush.h): which body a stroke paints into, at
// which level, what an eraser does, what digging does to the ground, and that the
// whole stroke goes through the editor's undo and the scene file. The cursor, the
// pacing and the undo step belong to the Landscape tool; its own test is in
// test_terrain_tools_ui.cpp.
//
// Terrain 64 × 64 m at 65 vertices (a vertex on every whole metre) and a 64-cell
// water grid (a cell is 1 m), so a brush of radius 4 covers whole cells.

namespace
{
    TerrainComponent makeLand(float heightAt0 = 10.0f, float slopeX = 0.0f)
    {
        TerrainComponent tc;
        tc.sizeX = tc.sizeZ = 64.0f;
        tc.resolution = 65;
        tc.dirty = false;                 // a landscape that has been built
        tc.water.res = 64;
        tc.sculptHeights.resize(65u * 65u);
        for (uint32_t z = 0; z < 65; ++z)
            for (uint32_t x = 0; x < 65; ++x)
                tc.sculptHeights[static_cast<size_t>(z) * 65 + x] =
                    heightAt0 + slopeX * (-32.0f + static_cast<float>(x));
        return tc;
    }

    brush::Params params()
    {
        brush::Params p;
        p.radius = 4.0f; p.falloff = 2.0f; p.amount = 1.0f;
        p.levelFromGround = true; p.levelOffset = 0.3f;
        return p;
    }

    // A drag from `a` to `b` in `steps` dabs, the way the tool does it: begin at
    // the first point, then a dab there and one per step. Returns the stroke as it
    // stood before end() reset it (its body, level, dab count).
    brush::Stroke drag(TerrainComponent& tc, glm::vec2 a, glm::vec2 b, const brush::Params& p, int steps = 8)
    {
        brush::Stroke s;
        brush::begin(s, tc, a.x, a.y, p);
        for (int i = 0; i <= steps; ++i)
        {
            const glm::vec2 q = glm::mix(a, b, static_cast<float>(i) / static_cast<float>(steps));
            brush::dab(s, tc, q.x, q.y, p);
        }
        const brush::Stroke done = s;
        brush::end(s, tc);
        return done;
    }

    // No bodies and no grid: nothing the scene file would have to say. (pristine()
    // also wants the default resolution, which these tests do not use.)
    bool noWater(const TerrainComponent& tc) { return tc.water.bodies.empty() && tc.water.coverage.empty(); }

    bool sameBits(const std::vector<float>& a, const std::vector<float>& b)
    {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    }

    // A lake the way the lake tool will make it: a body with a source spline and a polygon.
    uint16_t addLake(TerrainComponent& tc, float level, float x0, float z0, float x1, float z1)
    {
        const uint16_t b = tc.water.createBody(level, HE::UUID::generate());
        REQUIRE(water::addPolygon(tc, b, { { x0, z0 }, { x1, z0 }, { x1, z1 }, { x0, z1 } }).ok);
        return b;
    }
}

TEST_CASE("Water brush: a stroke on dry ground starts a body at the ground under the first point plus the offset")
{
    TerrainComponent tc = makeLand(10.0f, 0.1f);          // rising to the east: 7.8 at x = -22, 12.2 at x = 22
    const float groundAtStart = terrainHeightAt(tc, -20.0f, 0.0f);

    const brush::Params p = params();
    const brush::Target t = brush::targetAt(tc, -20.0f, 0.0f, p);
    CHECK_FALSE(t.continues);
    CHECK(t.body == water::kNoBody);
    CHECK(t.level == doctest::Approx(groundAtStart + 0.3f));

    brush::Stroke s;
    brush::begin(s, tc, -20.0f, 0.0f, p);
    REQUIRE(s.active);
    CHECK(s.created);
    CHECK_FALSE(s.erase);
    CHECK(s.level == doctest::Approx(groundAtStart + 0.3f));
    REQUIRE(tc.water.bodies.size() == 1);
    CHECK(tc.water.bodies[0].id == s.body);
    CHECK_FALSE(tc.water.bodies[0].fromSpline());            // brush water has no source
    CHECK(tc.water.wetCells() == 0u);                        // begin() paints nothing

    // Dragging uphill: the level stays where the first point put it.
    for (int i = 0; i <= 10; ++i)
        CHECK(brush::dab(s, tc, -20.0f + 4.0f * static_cast<float>(i), 0.0f, p).ok);
    brush::end(s, tc);

    REQUIRE(tc.water.bodies.size() == 1);
    CHECK(tc.water.bodies[0].level == doctest::Approx(groundAtStart + 0.3f));
    CHECK(water::bodyAt(tc, -20.0f, 0.0f) == tc.water.bodies[0].id);
    CHECK(water::bodyAt(tc, 20.0f, 0.0f) == tc.water.bodies[0].id);
    CHECK(water::bodyAt(tc, 0.0f, 20.0f) == water::kNoBody);
    CHECK(water::bodyAt(tc, 30.0f, 30.0f) == water::kNoBody);
    CHECK(tc.water.dirty);
    CHECK(tc.water.revision > 0u);
    // The model's own flags: a water stroke must not make the terrain rebuild its chunks.
    CHECK_FALSE(tc.dirty);
    CHECK_FALSE(tc.regionDirty);
}

TEST_CASE("Water brush: without 'from ground' the level is the number in the panel")
{
    TerrainComponent tc = makeLand(10.0f, 0.1f);
    brush::Params p = params();
    p.levelFromGround = false;
    p.level = 7.25f;
    p.levelOffset = 99.0f;                                    // ignored

    const brush::Stroke s = drag(tc, { -10.0f, 0.0f }, { 10.0f, 0.0f }, p);
    REQUIRE(tc.water.bodies.size() == 1);
    CHECK(tc.water.bodies[0].level == 7.25f);
    CHECK(s.level == 7.25f);
    CHECK(s.dabs == 9u);
}

TEST_CASE("Water brush: pressed on water, the stroke continues that body at its own level")
{
    TerrainComponent tc = makeLand();
    const uint16_t lake = addLake(tc, 5.0f, -20.0f, -10.0f, 0.0f, 10.0f);
    const water::Body before = *tc.water.findBody(lake);
    REQUIRE(water::bodyAt(tc, -10.0f, 0.0f) == lake);

    brush::Params p = params();
    p.levelOffset = 3.0f;                                     // would be 13 for a new body
    brush::Stroke s;
    brush::begin(s, tc, -2.0f, 0.0f, p);                      // on the lake's east bank, still wet
    REQUIRE(s.active);
    CHECK_FALSE(s.created);
    CHECK(s.body == lake);
    CHECK(s.level == 5.0f);
    CHECK(brush::targetAt(tc, -2.0f, 0.0f, p).continues);
    for (int i = 0; i <= 6; ++i) brush::dab(s, tc, -2.0f + 4.0f * static_cast<float>(i), 0.0f, p);
    brush::end(s, tc);

    // One body, same id, level and source; the lake grew east by the stroke.
    REQUIRE(tc.water.bodies.size() == 1);
    CHECK(tc.water.bodies[0].id == lake);
    CHECK(tc.water.bodies[0].level == before.level);
    CHECK(tc.water.bodies[0].sourceSpline == before.sourceSpline);
    CHECK(water::bodyAt(tc, 14.0f, 0.0f) == lake);
    CHECK(water::bodyAt(tc, 14.0f, 20.0f) == water::kNoBody);
}

TEST_CASE("Water brush: a stroke on dry ground next to a lake is a body of its own and takes none of the lake")
{
    TerrainComponent tc = makeLand();
    const uint16_t lake = addLake(tc, 5.0f, -20.0f, -10.0f, 0.0f, 10.0f);
    const std::vector<uint16_t> ownerBefore = tc.water.owner;

    brush::Params p = params();
    brush::Stroke s;
    brush::begin(s, tc, 12.0f, 0.0f, p);
    REQUIRE(s.created);
    CHECK(s.body != lake);
    // Drag west, over the lake: its cells keep their owner, the stroke only adds
    // where the ground was dry.
    for (int i = 0; i <= 8; ++i) brush::dab(s, tc, 12.0f - 4.0f * static_cast<float>(i), 0.0f, p);
    const uint16_t pond = s.body;
    brush::end(s, tc);

    REQUIRE(tc.water.bodies.size() == 2);
    CHECK(water::bodyAt(tc, 12.0f, 0.0f) == pond);
    CHECK(water::bodyAt(tc, -10.0f, 0.0f) == lake);
    const size_t i = static_cast<size_t>(32 + 0) * 64 + (32 - 10);       // a lake cell, owned by it before and after
    CHECK(ownerBefore[i] == lake);
    CHECK(tc.water.owner[i] == lake);
}

TEST_CASE("Water brush: the eraser takes water out of every body under it and creates none")
{
    TerrainComponent tc = makeLand();
    const uint16_t lake = addLake(tc, 5.0f, -20.0f, -10.0f, 0.0f, 10.0f);
    brush::Params paint = params();
    const brush::Stroke made = drag(tc, { 6.0f, 0.0f }, { 14.0f, 0.0f }, paint);
    REQUIRE(tc.water.bodies.size() == 2);
    const uint16_t pond = made.body;
    const uint32_t lakeCells = tc.water.wetCells(lake);

    brush::Params erase = params();
    erase.erase = true;
    erase.radius = 10.0f; erase.falloff = 4.0f;
    brush::Stroke s;
    brush::begin(s, tc, -4.0f, 0.0f, erase);
    REQUIRE(s.active);
    CHECK(s.erase);
    CHECK(s.body == water::kNoBody);
    CHECK_FALSE(s.created);
    CHECK(tc.water.bodies.size() == 2);                       // begin() made nothing
    for (int i = 0; i <= 20; ++i) brush::dab(s, tc, -4.0f + static_cast<float>(i), 0.0f, erase);
    brush::end(s, tc);

    // A path along z = 0 from x = -4 to 16 (radius 10 + falloff 4) dries the pond
    // completely and cuts a notch in the lake's east end.
    CHECK(water::bodyAt(tc, 10.0f, 0.0f) == water::kNoBody);
    CHECK(tc.water.findBody(pond) == nullptr);                // a brush body left empty is forgotten
    REQUIRE(tc.water.findBody(lake) != nullptr);              // a lake keeps its body: its spline can bring it back
    CHECK(tc.water.wetCells(lake) < lakeCells);
    CHECK(tc.water.wetCells(lake) > 0u);
    CHECK(water::bodyAt(tc, -19.0f, 0.0f) == lake);           // the far end, past the brush, is untouched
    CHECK(tc.water.bodies.size() == 1);
}

TEST_CASE("Water brush: erasing where there is no water leaves the landscape exactly as it was")
{
    TerrainComponent tc = makeLand();
    REQUIRE(noWater(tc));
    brush::Params erase = params();
    erase.erase = true;
    drag(tc, { -10.0f, 0.0f }, { 10.0f, 0.0f }, erase);
    CHECK(noWater(tc));                                       // no all-dry grid allocated, nothing to save
    CHECK_FALSE(tc.water.dirty);

    // Paint, then erase it all: the grid is handed back too.
    brush::Params paint = params();
    drag(tc, { -4.0f, 0.0f }, { 4.0f, 0.0f }, paint);
    REQUIRE(tc.water.wetCells() > 0u);
    erase.radius = 40.0f;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, erase, 1);
    CHECK(tc.water.wetCells() == 0u);
    CHECK(noWater(tc));
}

TEST_CASE("Water brush: a press that lands nowhere leaves nothing behind")
{
    TerrainComponent tc = makeLand();
    brush::Params p = params();
    brush::Stroke s;
    brush::begin(s, tc, 500.0f, 500.0f, p);                    // far off the 64 m landscape
    REQUIRE(s.active);
    const brush::Dab d = brush::dab(s, tc, 500.0f, 500.0f, p);
    CHECK(d.cells == 0u);
    brush::end(s, tc);
    CHECK_FALSE(s.active);
    CHECK(noWater(tc));
}

TEST_CASE("Water brush: the pacing is the amount, painted cells start dry and cross the shoreline over several dabs")
{
    TerrainComponent tc = makeLand();
    brush::Params p = params();
    p.amount = 0.3f;
    brush::Stroke s;
    brush::begin(s, tc, 0.0f, 0.0f, p);
    brush::dab(s, tc, 0.0f, 0.0f, p);
    const size_t centre = 32u * 64u + 32u;
    CHECK(tc.water.coverage[centre] == static_cast<uint8_t>(std::lround(255.0f * 0.3f)));   // 77: below kWet
    CHECK(water::bodyAt(tc, 0.5f, 0.5f) == water::kNoBody);
    brush::dab(s, tc, 0.0f, 0.0f, p);
    brush::dab(s, tc, 0.0f, 0.0f, p);
    CHECK(tc.water.coverage[centre] >= water::kWet);
    CHECK(water::bodyAt(tc, 0.5f, 0.5f) == s.body);
    brush::end(s, tc);
    CHECK_FALSE(s.active);
    CHECK(tc.water.bodies.size() == 1);
}

// ── Digging ──────────────────────────────────────────────────────────────────

TEST_CASE("Water brush dig: the ground under the water goes down to the bed, a deeper pit stays, nothing rises "
          "(Thema 206 Schritt 9: the bed is a function of the shore, see digBed in WaterBrush.cpp)")
{
    TerrainComponent tc = makeLand(10.0f);                    // flat at 10
    const size_t pitIdx = 32u * 65u + 33u;                    // (x = 1, z = 0), inside the radius
    tc.sculptHeights[pitIdx] = 4.0f;                          // already deeper than the bed
    const std::vector<float> before = tc.sculptHeights;

    brush::Params p = params();
    p.dig = true;
    p.digDepth = 2.0f;
    p.bedSlope = water::kMaxBedSlope;                         // steep: the bed is at full depth a metre in
    brush::Stroke s;
    brush::begin(s, tc, 0.0f, 0.0f, p);
    REQUIRE(s.active);
    CHECK(s.level == doctest::Approx(10.3f));
    const brush::Dab d = brush::dab(s, tc, 0.0f, 0.0f, p);
    brush::end(s, tc);

    CHECK(d.ground > 0u);
    REQUIRE(tc.water.bodies.size() == 1);
    const float floorY = tc.water.bodies[0].level - 2.0f;     // the bed: 2 m under the stroke's level (10.3)
    CHECK(tc.water.bodies[0].level == doctest::Approx(10.3f));
    auto h = [&](int ix, int iz) { return tc.sculptHeights[static_cast<size_t>(32 + iz) * 65 + (32 + ix)]; };
    CHECK(h(0, 0) == doctest::Approx(floorY).epsilon(1e-5));
    CHECK(h(2, 0) == doctest::Approx(floorY).epsilon(1e-5));
    CHECK(h(1, 0) == 4.0f);                                   // the existing pit stays
    CHECK(h(7, 0) == 10.0f);                                  // beyond radius + falloff
    CHECK(h(0, 7) == 10.0f);

    // Never raises: every vertex is at or below where it was.
    for (size_t i = 0; i < before.size(); ++i) CHECK(tc.sculptHeights[i] <= before[i]);

    // The body keeps the settings it was dug with.
    const water::BrushBedParams& bed = tc.water.bodies[0].brushBed;
    CHECK(bed.enabled);
    CHECK(bed.maxDepth == 2.0f);
    CHECK(bed.slope == water::kMaxBedSlope);

    // The terrain rebuilds only what moved: a rectangle around the water, not everything.
    CHECK(tc.regionDirty);
    CHECK_FALSE(tc.dirty);
    CHECK(tc.dirtyMinX <= -3.0f);
    CHECK(tc.dirtyMaxX >= 3.0f);
    CHECK(tc.dirtyMaxX < 12.0f);
}

TEST_CASE("lowerToFloor wetLevel: capped at the level below half weight, eased to the floor above it, "
          "NaN (the default, omitted here) reproduces the old, uncapped dig bit for bit")
{
    // radius 2, falloff 4: half weight (a single dab's own coverage-wet boundary,
    // WaterField::kWet at 255/2) lands exactly on the grid at 4 m, and 3 m (weight
    // 0.75) shows the eased zone between it and the radius, not just the two ends.
    TerrainComponent tc = makeLand(10.0f);
    REQUIRE(sculpt::lowerToFloor(tc, 0.0f, 0.0f, 2.0f, 4.0f, 6.0f, 1.0f, 10.0f).ok);
    auto h = [&](int x) { return tc.sculptHeights[32u * 65u + static_cast<size_t>(32 + x)]; };
    CHECK(h(0) == 6.0f);                                      // weight 1: exactly the floor
    CHECK(h(2) == 6.0f);                                      // weight 1, on the radius: exactly the floor
    // weight 0.75: the raw ceiling eases to 8 (halfway from the level to the
    // floor); the old blend alone would only reach 7 (further, since it blends
    // all the way toward the floor) — the ceiling wins (max, digging is
    // lowering, so the LESS-dug of the two is kept), landing on 8 exactly, not
    // blended a second time.
    CHECK(h(3) == 8.0f);
    CHECK(h(3) > 6.0f);
    CHECK(h(3) < 10.0f);
    CHECK(h(4) == 10.0f);                                     // weight exactly 0.5: target is the level (10), already there — untouched
    CHECK(h(5) == 10.0f);                                     // weight 0.25, below half: capped at the level, untouched
    CHECK(h(6) == 10.0f);                                     // beyond radius + falloff: untouched either way

    // wetLevel omitted (NaN): the old, uncapped dig, bit for bit.
    TerrainComponent old = makeLand(10.0f);
    REQUIRE(sculpt::lowerToFloor(old, 0.0f, 0.0f, 2.0f, 4.0f, 6.0f, 1.0f).ok);
    auto ho = [&](int x) { return old.sculptHeights[32u * 65u + static_cast<size_t>(32 + x)]; };
    CHECK(ho(4) == doctest::Approx(10.0f + 0.5f * (6.0f - 10.0f)).epsilon(1e-5));   // the old formula did dig here
    CHECK(ho(4) < h(4));
    CHECK(ho(5) < h(5));

    // An infinity (not NaN) is bad input, not "disabled": ok = false, nothing moves.
    TerrainComponent bad = makeLand(10.0f);
    const std::vector<float> badBefore = bad.sculptHeights;
    CHECK_FALSE(sculpt::lowerToFloor(bad, 0.0f, 0.0f, 2.0f, 4.0f, 6.0f, 1.0f,
                                     std::numeric_limits<float>::infinity()).ok);
    CHECK(bad.sculptHeights == badBefore);
}

TEST_CASE("lowerToFloor wetLevel: on ground ABOVE the level, the edge of a single dab's own wet reach "
          "still lands exactly ON the level — blending the ceiling a second time (like a first attempt "
          "at this fix did) would leave it short instead, 'water stops too early' on a slope")
{
    // Ground one metre above the level (10): a gentle upward slope under the
    // stroke, the ground the dab's own falloff ring digs INTO, not out of.
    // radius 2, falloff 4, floor 8 (depth 2 under the level): at 4 m (weight
    // exactly 0.5, the circle's own coverage-wet boundary) blending the capped
    // ceiling a SECOND time (h = was + f*(wetLevel - was), the shape a first
    // attempt at this fix used) gives 11 + 0.5*(10 - 11) = 10.5 — ABOVE the
    // level, the water the SAME dab just painted there would not reach the
    // ground. Taking the raw ceiling instead (not re-blended), maxed against the
    // plain old blend toward the floor (11 + 0.5*(8 - 11) = 9.5, already at or
    // past the level here) and never raised past the original height: min(11,
    // max(9.5, 10)) = 10 — the level, exactly, in one dab.
    TerrainComponent tc = makeLand(11.0f);
    REQUIRE(sculpt::lowerToFloor(tc, 0.0f, 0.0f, 2.0f, 4.0f, 8.0f, 1.0f, 10.0f).ok);
    auto h = [&](int x) { return tc.sculptHeights[32u * 65u + static_cast<size_t>(32 + x)]; };
    CHECK(h(4) == 10.0f);
    CHECK(h(0) == 8.0f);        // weight 1: exactly the floor regardless of the old height
}

TEST_CASE("Water brush dig: after a stroke, nothing is dug below the water's level where the water itself "
          "is not wet there (Thema 174 Schritt 13: the dry-ring half of the bug WaterLake.cpp's outward bank "
          "had, fixed the same way — capped at the level outside a single dab's own wet reach)")
{
    TerrainComponent tc = makeLand(10.0f);
    const std::vector<float> before = tc.sculptHeights;
    brush::Params p = params();           // radius 4, falloff 2, levelOffset 0.3
    p.dig = true;
    p.digDepth = 2.0f;
    const brush::Stroke s = drag(tc, { -6.0f, 0.0f }, { 6.0f, 0.0f }, p, 10);
    REQUIRE(s.body != water::kNoBody);
    REQUIRE(tc.water.bodies.size() == 1);

    // Flat ground with a positive levelOffset sits below the water's own level
    // EVERYWHERE, dug or not (that offset is the whole point — see WaterBrush.h),
    // so "below the level" is not the test; "actually dug" is. Every vertex this
    // stroke lowered at all must be wet, the same invariant the lake fix checks.
    //
    // "Wet" is what the water MESH itself would say: the lattice corner at this
    // position (the bilinear average of its four cells, water::coverageAt) at or
    // past water::kContourIso / 255 — the exact threshold WaterMesh.cpp's marching
    // squares uses, NOT water::bodyAt (the coarser "which single cell contains
    // this point" query, off by up to half a cell from the nearest lattice
    // corner, which a point right at a dab's edge can cross).
    const uint32_t res = tc.resolution;
    uint32_t dug = 0, dugButDry = 0;
    for (uint32_t zi = 0; zi < res; ++zi)
        for (uint32_t xi = 0; xi < res; ++xi)
        {
            const size_t i = static_cast<size_t>(zi) * res + xi;
            if (tc.sculptHeights[i] == before[i]) continue;    // untouched: nothing to check here
            ++dug;
            const float wx = -32.0f + static_cast<float>(xi), wz = -32.0f + static_cast<float>(zi);
            if (water::coverageAt(tc, wx, wz) < 0.5f)
            {
                ++dugButDry;
                MESSAGE("dry but dug: (" << wx << "," << wz << ") lowered by "
                        << (before[i] - tc.sculptHeights[i]) << " to " << tc.sculptHeights[i]);
            }
        }
    CHECK(dug > 0u);              // the stroke actually dug something
    CHECK(dugButDry == 0u);       // and none of it is dry
}

namespace
{
    // Thema 188: the pit a digging stroke leaves against the sheet the water mesh
    // actually builds from it (water::buildSurface with the field's own shore
    // clipping, the mesh WaterSurface draws). A terrain vertex the stroke lowered
    // that no triangle of the sheet covers is ground dug away with no water over it
    // — the dry crater at the rim.
    struct PitVsSheet
    {
        uint32_t dug = 0;            // vertices the stroke lowered
        uint32_t dugDry = 0;         // ... that the sheet does not cover, and below the water's reach (a pit)
        float    dryDepth = 0.0f;    // the deepest of those, metres below the old ground
        // Schritt 4: lowered, not covered, but at or above where the shore clipping
        // would put water on them (level + overshoot): the bank, dry land.
        uint32_t bank = 0;
        float    bankLowest = 1e30f; // metres above the level, the lowest bank vertex
        // The wall where the pit ends: of every vertex the sheet does not cover
        // next to one it does (4-neighbours), how far it stands above the level.
        float    shoreRise = 0.0f;
        glm::vec2 shoreRiseAt{ 0.0f };   // where
        // The steepest the ground got off the water: the largest height step
        // between two neighbouring vertices the sheet does not cover, one of them lowered.
        float    bankSteep = 0.0f;
        uint32_t triangles = 0;
        // The other way round, reported, not required: water over ground the
        // stroke left where it was (shallow water at the rim, the level offset).
        uint32_t wetUndug = 0;
        float    widestShelf = 0.0f; // metres from such a vertex to the nearest lowered one, at most
    };

    // The sheet the field's own settings build for `body`, the mesh WaterSurface draws.
    water::SurfaceMesh sheetOf(const TerrainComponent& tc, uint16_t body)
    {
        water::SurfaceOptions opt;
        opt.clipToGround   = tc.water.clipToGround;
        opt.shoreOvershoot = tc.water.shoreOvershoot;
        water::SurfaceMesh sheet;
        REQUIRE(water::buildSurface(tc, body, opt, sheet));
        return sheet;
    }

    // Whether a triangle of the sheet covers terrain-local (x, z), the outline
    // counting as covered within `tol` metres.
    bool sheetCovers(const water::SurfaceMesh& sheet, float x, float z, float tol)
    {
        const std::vector<float>&    v  = sheet.mesh.vertices;
        const std::vector<uint32_t>& ix = sheet.mesh.indices;
        const float px = x - sheet.center.x, pz = z - sheet.center.y;
        // Signed distance of the point from an edge's line.
        auto side = [&](float x0, float z0, float x1, float z1)
        {
            const float len = std::sqrt((x1 - x0) * (x1 - x0) + (z1 - z0) * (z1 - z0));
            return len > 0.0f ? ((x1 - x0) * (pz - z0) - (z1 - z0) * (px - x0)) / len : 0.0f;
        };
        for (size_t t = 0; t + 2 < ix.size(); t += 3)
        {
            const float ax = v[ix[t] * 3], az = v[ix[t] * 3 + 2];
            const float bx = v[ix[t + 1] * 3], bz = v[ix[t + 1] * 3 + 2];
            const float cx = v[ix[t + 2] * 3], cz = v[ix[t + 2] * 3 + 2];
            // The ear clipper leaves zero-area triangles and slivers in the mesh
            // (water-shore-soft doc); the tolerance below is measured from the
            // edges' infinite lines, so on a sliver it would "cover" every point on
            // the line's extension. With a tolerance, anything thinner than a
            // centimetre covers nothing; without one the plain test stands.
            if (tol > 0.0f)
            {
                const float area2 = std::abs((bx - ax) * (cz - az) - (bz - az) * (cx - ax));
                const float longest = std::max({ std::hypot(bx - ax, bz - az), std::hypot(cx - bx, cz - bz), std::hypot(ax - cx, az - cz) });
                if (area2 < 0.01f * longest) continue;
            }
            const float d1 = side(ax, az, bx, bz), d2 = side(bx, bz, cx, cz), d3 = side(cx, cz, ax, az);
            if ((d1 >= -tol && d2 >= -tol && d3 >= -tol) || (d1 <= tol && d2 <= tol && d3 <= tol)) return true;
        }
        return false;
    }

    PitVsSheet pitVsSheet(const TerrainComponent& tc, const std::vector<float>& before, uint16_t body)
    {
        const water::Body* b = tc.water.findBody(body);
        REQUIRE(b != nullptr);
        const float level = b->level;
        const float reach = level + (tc.water.clipToGround ? tc.water.shoreOvershoot : 0.0f);
        PitVsSheet r;
        const water::SurfaceMesh sheet = sheetOf(tc, body);
        r.triangles = sheet.triangles;
        // On the outline counts as under it, within what the mesh's own
        // simplification moves it (a thousandth of a cell, 4 mm here).
        auto covered = [&](float x, float z) { return sheetCovers(sheet, x, z, 0.005f); };
        const uint32_t res = tc.resolution;
        const float stepX = tc.sizeX / static_cast<float>(res - 1), stepZ = tc.sizeZ / static_cast<float>(res - 1);
        std::vector<glm::vec2> dugAt, wetUndugAt;
        for (uint32_t zi = 0; zi < res; ++zi)
            for (uint32_t xi = 0; xi < res; ++xi)
            {
                const size_t i = static_cast<size_t>(zi) * res + xi;
                const float x = -tc.sizeX * 0.5f + static_cast<float>(xi) * stepX;
                const float z = -tc.sizeZ * 0.5f + static_cast<float>(zi) * stepZ;
                if (!(tc.sculptHeights[i] < before[i]))
                {
                    if (sheetCovers(sheet, x, z, 0.0f)) wetUndugAt.push_back({ x, z });
                    continue;
                }
                ++r.dug;
                dugAt.push_back({ x, z });
                if (covered(x, z)) continue;
                if (tc.sculptHeights[i] >= reach)
                {
                    ++r.bank;
                    r.bankLowest = std::min(r.bankLowest, tc.sculptHeights[i] - level);
                    continue;
                }
                ++r.dugDry;
                r.dryDepth = std::max(r.dryDepth, before[i] - tc.sculptHeights[i]);
            }
        // The shore's wall and the bank's steepness, over the vertex grid.
        std::vector<uint8_t> under(static_cast<size_t>(res) * res, 0);
        for (uint32_t zi = 0; zi < res; ++zi)
            for (uint32_t xi = 0; xi < res; ++xi)
                under[static_cast<size_t>(zi) * res + xi] =
                    covered(-tc.sizeX * 0.5f + static_cast<float>(xi) * stepX, -tc.sizeZ * 0.5f + static_cast<float>(zi) * stepZ) ? 1 : 0;
        for (uint32_t zi = 0; zi < res; ++zi)
            for (uint32_t xi = 0; xi < res; ++xi)
            {
                const size_t i = static_cast<size_t>(zi) * res + xi;
                if (under[i]) continue;
                const size_t nb[4] = { xi > 0 ? i - 1 : i, xi + 1 < res ? i + 1 : i,
                                       zi > 0 ? i - res : i, zi + 1 < res ? i + res : i };
                for (const size_t n : nb)
                {
                    if (n == i) continue;
                    if (under[n])
                    {
                        if (tc.sculptHeights[i] - level > r.shoreRise)
                        {
                            r.shoreRise = tc.sculptHeights[i] - level;
                            r.shoreRiseAt = { -tc.sizeX * 0.5f + static_cast<float>(xi) * stepX,
                                              -tc.sizeZ * 0.5f + static_cast<float>(zi) * stepZ };
                        }
                    }
                    else if (tc.sculptHeights[i] < before[i] || tc.sculptHeights[n] < before[n])
                        r.bankSteep = std::max(r.bankSteep, std::abs(tc.sculptHeights[i] - tc.sculptHeights[n]));
                }
            }
        r.wetUndug = static_cast<uint32_t>(wetUndugAt.size());
        if (!dugAt.empty())
            for (const glm::vec2& w : wetUndugAt)
            {
                float best = 1e30f;
                for (const glm::vec2& d : dugAt) best = std::min(best, glm::dot(w - d, w - d));
                r.widestShelf = std::max(r.widestShelf, std::sqrt(best));
            }
        return r;
    }

    // A landscape at the proportions of the editor's default (a vertex every
    // metre, a water cell four vertices wide: 1 km at 1025 and 256), small enough
    // for a test.
    TerrainComponent makeWideLand(float heightAt0, float slopeX)
    {
        TerrainComponent tc;
        tc.sizeX = tc.sizeZ = 128.0f;
        tc.resolution = 129;
        tc.dirty = false;
        tc.water.res = 32;
        tc.sculptHeights.resize(129u * 129u);
        for (uint32_t z = 0; z < 129; ++z)
            for (uint32_t x = 0; x < 129; ++x)
                tc.sculptHeights[static_cast<size_t>(z) * 129 + x] =
                    heightAt0 + slopeX * (-64.0f + static_cast<float>(x));
        return tc;
    }
}

TEST_CASE("Water brush dig (Thema 188): the pit is never wider than the sheet — every lowered vertex is under "
          "the water the mesh builds, at the editor's own pacing, on flat and rising ground, fast and slow")
{
    // bed: the stroke dwells long enough on its middle line to reach the floor there.
    struct Case { const char* name; float slopeX; float amount; float step; bool bed; };
    // amount = Brush Strength · dt, the Landscape tool's pacing (TerrainTools.cpp):
    // the default strength 5 at 60 and 144 fps, a gentle 0.5 at 60 fps, and one
    // full-strength dab per step (the witness's and the older tests' pacing).
    const Case cases[] = {
        { "flat, strength 5 @ 60 fps, slow drag",   0.0f,  5.0f / 60.0f,  0.25f, true  },
        { "flat, strength 5 @ 60 fps, fast drag",   0.0f,  5.0f / 60.0f,  1.5f,  false },
        { "flat, strength 5 @ 144 fps",             0.0f,  5.0f / 144.0f, 0.5f,  false },
        { "flat, strength 0.5 @ 60 fps",            0.0f,  0.5f / 60.0f,  0.25f, false },
        { "uphill, strength 5 @ 60 fps",            0.08f, 5.0f / 60.0f,  0.5f,  true  },
        { "uphill, strength 0.5 @ 60 fps",          0.08f, 0.5f / 60.0f,  0.25f, false },
        { "flat, full-strength dabs",               0.0f,  1.0f,          4.0f,  true  },
        { "uphill, full-strength dabs",             0.08f, 1.0f,          4.0f,  true  },
    };
    for (const Case& c : cases)
    {
        CAPTURE(std::string(c.name));
        TerrainComponent tc = makeWideLand(10.0f, c.slopeX);
        const std::vector<float> before = tc.sculptHeights;
        brush::Params p;
        p.radius = 10.0f; p.falloff = 5.0f;              // the editor's defaults
        p.amount = c.amount;
        p.levelFromGround = true; p.levelOffset = 0.3f;
        p.dig = true; p.digDepth = 1.0f;
        const int steps = static_cast<int>(std::lround(48.0f / c.step));
        const brush::Stroke s = drag(tc, { -30.0f, 0.0f }, { 18.0f, 0.0f }, p, steps);
        REQUIRE(s.body != water::kNoBody);
        const PitVsSheet r = pitVsSheet(tc, before, s.body);

        // Not by digging less: the stroke digs, reaches its bed where it dwelt,
        // and on rising ground still cuts what stood above the water's level.
        const float floorY = s.level - p.digDepth;
        float deepest = 1e9f;
        uint32_t cutAboveLevel = 0;
        for (size_t i = 0; i < before.size(); ++i)
        {
            if (!(tc.sculptHeights[i] < before[i])) continue;
            deepest = std::min(deepest, tc.sculptHeights[i]);
            if (before[i] > s.level) ++cutAboveLevel;
        }
        MESSAGE(std::string(c.name) << ": dug " << r.dug << " vertices, " << r.dugDry << " of them dry (deepest "
                << r.dryDepth << " m), bed " << (deepest - floorY) << " m above the floor, "
                << cutAboveLevel << " cut down from above the level, sheet " << r.triangles << " triangles; "
                << r.wetUndug << " vertices under water but not dug, at most " << r.widestShelf
                << " m from the pit; bank " << r.bank << " vertices (lowest " << r.bankLowest
                << " m above the level), shore wall " << r.shoreRise << " m at (" << r.shoreRiseAt.x << "," << r.shoreRiseAt.y << "), steepest step " << r.bankSteep << " m");
        CHECK(r.dugDry == 0u);
        CHECK(r.dug > 100u);   // a gentle brush paints (and digs) a narrower stroke, not none
        if (c.bed) CHECK(deepest <= floorY + 0.05f);   // paced: within a few cm of it, not on it
        if (c.slopeX > 0.0f)
        {
            CHECK(cutAboveLevel > 50u);
            // Schritt 4: no wall. Without the bank the ground next to the water
            // stood up to 4 m above it here, the step from the pit's edge to it as
            // high; now the first vertex off the water is within a metre of the
            // shoreline, on a slope that starts at the water's reach.
            CHECK(r.bank > 50u);
            CHECK(r.shoreRise < 0.8f);
            CHECK(r.bankSteep < 1.5f);
        }
        else
            CHECK(r.bank == 0u);   // flat ground under the level: nothing stands above the water to shape
    }

    // A caller that hands the brush a negative falloff: the dig clamps it to 0 and
    // walks the radius, and so must the check after it.
    TerrainComponent tc = makeWideLand(10.0f, 0.08f);
    const std::vector<float> before = tc.sculptHeights;
    brush::Params p;
    p.radius = 10.0f; p.falloff = -5.0f; p.amount = 1.0f;
    p.levelFromGround = true; p.levelOffset = 0.3f;
    p.dig = true; p.digDepth = 1.0f;
    const brush::Stroke s = drag(tc, { -30.0f, 0.0f }, { 18.0f, 0.0f }, p, 12);
    REQUIRE(s.body != water::kNoBody);
    const PitVsSheet r = pitVsSheet(tc, before, s.body);
    CHECK(r.dug > 100u);
    CHECK(r.dugDry == 0u);
    CHECK(r.shoreRise < 0.8f);
}

TEST_CASE("Water brush dig (Thema 188 Schritt 4): the bank is a function of the shore — a dab held at one "
          "spot on rising ground shapes it once, never digs it lower, and no step is left where it meets the "
          "old ground")
{
    TerrainComponent tc = makeWideLand(10.0f, 0.08f);
    const std::vector<float> before = tc.sculptHeights;
    brush::Params p;
    p.radius = 10.0f; p.falloff = 5.0f; p.amount = 1.0f;
    p.levelFromGround = false; p.level = 10.0f;      // the ground crosses the level at x = 0
    p.dig = true; p.digDepth = 1.0f;
    brush::Stroke s;
    brush::begin(s, tc, 20.0f, 0.0f, p);              // 1.6 m above the level under the brush, 2.8 m at its rim
    REQUIRE(s.active);
    std::vector<float> after10, after30;
    uint32_t bankAtFirst = 0;
    for (int i = 0; i < 30; ++i)
    {
        const brush::Dab d = brush::dab(s, tc, 20.0f, 0.0f, p);
        if (i == 0) bankAtFirst = d.bank;
        if (i == 25) after10 = tc.sculptHeights;
    }
    after30 = tc.sculptHeights;
    const uint16_t body = s.body;
    brush::end(s, tc);
    CHECK(bankAtFirst > 50u);

    // Off the water nothing moves once the water has stopped growing (the cells at
    // the brush's edge approach full coverage over ~24 dabs, and the shore with
    // them): the bank does not creep outward or downward with every frame the
    // button is held.
    const water::SurfaceMesh sheet = sheetOf(tc, body);
    const uint32_t res = tc.resolution;
    uint32_t movedOffWater = 0;
    for (uint32_t zi = 0; zi < res; ++zi)
        for (uint32_t xi = 0; xi < res; ++xi)
        {
            const size_t i = static_cast<size_t>(zi) * res + xi;
            if (after30[i] == after10[i]) continue;
            if (!sheetCovers(sheet, -64.0f + static_cast<float>(xi), -64.0f + static_cast<float>(zi), 0.005f))
                ++movedOffWater;
        }
    CHECK(movedOffWater == 0u);

    const PitVsSheet r = pitVsSheet(tc, before, body);
    MESSAGE("held dab: dug " << r.dug << ", dry " << r.dugDry << ", bank " << r.bank << " (lowest "
            << r.bankLowest << " m above the level), shore wall " << r.shoreRise << " m, steepest " << r.bankSteep << " m");
    CHECK(r.dugDry == 0u);
    CHECK(r.bank > 50u);
    CHECK(r.shoreRise < 0.8f);
    CHECK(r.bankSteep < 1.5f);
    // Never raised, and nothing beyond the circle plus one reach of bank moved.
    for (uint32_t zi = 0; zi < res; ++zi)
        for (uint32_t xi = 0; xi < res; ++xi)
        {
            const size_t i = static_cast<size_t>(zi) * res + xi;
            CHECK(tc.sculptHeights[i] <= before[i]);
            const float dx = -64.0f + static_cast<float>(xi) - 20.0f, dz = -64.0f + static_cast<float>(zi);
            if (std::sqrt(dx * dx + dz * dz) > 2.0f * (p.radius + p.falloff) + 1.5f)
                CHECK(tc.sculptHeights[i] == before[i]);
        }
}

TEST_CASE("insideSheet (Thema 188): the point test the dig asks says what the mesh covers, saddles and shore "
          "clipping included, up to the outline")
{
    // Hills and hollows under a fixed level, so the shore clipping cuts the sheet
    // on every side, and paced strokes, so the coverage is ragged at the rim.
    TerrainComponent tc = makeLand(10.0f);
    for (uint32_t z = 0; z < 65; ++z)
        for (uint32_t x = 0; x < 65; ++x)
            tc.sculptHeights[static_cast<size_t>(z) * 65 + x] =
                10.0f + 1.5f * std::sin(static_cast<float>(x) / 4.0f) * std::cos(static_cast<float>(z) / 3.0f);
    brush::Params p = params();
    p.levelFromGround = false; p.level = 10.4f;
    p.amount = 0.15f; p.radius = 5.0f; p.falloff = 4.0f;
    brush::Stroke s;
    brush::begin(s, tc, -20.0f, -14.0f, p);
    const uint16_t body = s.body;
    for (int i = 0; i <= 120; ++i)
    {
        const float t = static_cast<float>(i) / 120.0f;
        brush::dab(s, tc, -20.0f + 40.0f * t, -14.0f + 24.0f * t + 6.0f * std::sin(t * 9.0f), p);
    }
    brush::end(s, tc);
    REQUIRE(tc.water.findBody(body));

    const water::SurfaceMesh sheet = sheetOf(tc, body);
    water::Lattice lattice;
    REQUIRE(water::buildLattice(tc, body, water::bodyCells(tc, body), lattice,
                                { tc.water.clipToGround, p.level, tc.water.shoreOvershoot }));
    std::vector<water::Contour> outline = water::extractContours(lattice);
    auto nearOutline = [&](float x, float z)
    {
        const glm::dvec2 q(x, z);
        for (const water::Contour& c : outline)
            for (size_t i = 0, j = c.points.size() - 1; i < c.points.size(); j = i++)
            {
                const glm::dvec2 a = c.points[j], ab = c.points[i] - a;
                const double t = std::clamp(glm::dot(q - a, ab) / std::max(1e-12, glm::dot(ab, ab)), 0.0, 1.0);
                if (glm::length(q - (a + ab * t)) <= 0.01) return true;
            }
        return false;
    };

    uint32_t in = 0, out = 0, disagree = 0;
    for (float z = -31.9f; z < 32.0f; z += 0.37f)
        for (float x = -31.9f; x < 32.0f; x += 0.37f)
        {
            const bool asked = water::insideSheet(lattice, x, z);
            const bool drawn = sheetCovers(sheet, x, z, 0.0f);
            (asked ? in : out)++;
            if (asked != drawn && !nearOutline(x, z))
            {
                ++disagree;
                MESSAGE("insideSheet " << asked << " but the mesh " << drawn << " at (" << x << ", " << z << ")");
            }
        }
    CHECK(disagree == 0u);
    CHECK(in > 500u);                       // a sheet with some area, and land around it
    CHECK(out > 500u);
    CHECK(outline.size() >= 2u);            // the hills cut it into more than one shore
    CHECK_FALSE(water::insideSheet(lattice, 1.0e6, 0.0));
}

TEST_CASE("Water brush dig: a dab repeated at one spot converges on the bed instead of digging without end")
{
    TerrainComponent tc = makeLand(10.0f);
    brush::Params p = params();
    p.dig = true;
    p.digDepth = 1.5f;
    p.bedSlope = water::kMaxBedSlope;                // full depth a metre in, so the middle reaches it
    p.amount = 0.4f;
    brush::Stroke s;
    brush::begin(s, tc, 0.0f, 0.0f, p);
    float last = 1.0e9f;
    for (int i = 0; i < 40; ++i)
    {
        brush::dab(s, tc, 0.0f, 0.0f, p);
        const float c = tc.sculptHeights[32u * 65u + 32u];
        CHECK(c <= last);
        CHECK(c >= 10.3f - 1.5f - 1e-4f);
        last = c;
    }
    CHECK(last == doctest::Approx(10.3f - 1.5f).epsilon(1e-4));
    brush::end(s, tc);
}

TEST_CASE("Water brush dig: the eraser never digs, and a brush with dig off leaves the ground alone")
{
    TerrainComponent tc = makeLand(10.0f);
    const std::vector<float> before = tc.sculptHeights;

    brush::Params off = params();
    off.dig = false;
    drag(tc, { -8.0f, 0.0f }, { 8.0f, 0.0f }, off);
    CHECK(sameBits(tc.sculptHeights, before));
    CHECK_FALSE(tc.regionDirty);

    brush::Params erase = params();
    erase.erase = true;
    erase.dig = true;                                         // a stale checkbox must not dig under an eraser
    erase.digDepth = 3.0f;
    drag(tc, { -8.0f, 0.0f }, { 8.0f, 0.0f }, erase);
    CHECK(sameBits(tc.sculptHeights, before));
}

TEST_CASE("Water brush dig: a landscape that never had baked heights is baked, not flattened")
{
    TerrainComponent tc;
    tc.sizeX = tc.sizeZ = 64.0f;
    tc.resolution = 65;
    tc.heightScale = 6.0f;
    tc.seed = 11;
    tc.dirty = false;
    tc.water.res = 64;
    REQUIRE(tc.sculptHeights.empty());
    const float far0 = terrainHeightAt(tc, 24.0f, 24.0f);

    brush::Params p = params();
    p.dig = true;
    p.digDepth = 1.0f;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 1);
    CHECK(tc.sculptHeights.size() == 65u * 65u);
    CHECK(terrainHeightAt(tc, 24.0f, 24.0f) == doctest::Approx(far0).epsilon(1e-4));      // out of reach: the noise shape stays
}

// ── The sheet ────────────────────────────────────────────────────────────────

TEST_CASE("Water brush: a stroke shows up as a water sheet over the painted spot, without rebuilding the landscape")
{
    HorizonWorld world;
    ContentManager cm{ "." };
    const Entity e = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(e);
    TerrainComponent land = makeLand(0.0f);
    land.dirty = true;                                        // the first update builds the chunks
    world.registry().emplace<TerrainComponent>(e, land);
    TerrainSystem::updateTerrains(world, cm);
    auto& tc = world.registry().get<TerrainComponent>(e);
    REQUIRE_FALSE(tc.dirty);
    CHECK(world.registry().view<WaterSurfaceComponent>().size() == 0u);

    brush::Params p = params();
    p.levelOffset = 1.0f;                                     // one metre under water at the press
    // Ground is flat at 0 and the level 1.0: the whole painted disc is under the sheet.
    const brush::Stroke s = drag(tc, { 0.0f, 0.0f }, { 4.0f, 0.0f }, p, 4);
    TerrainSystem::updateTerrains(world, cm);

    CHECK_FALSE(tc.dirty);                                    // chunks untouched
    auto view = world.registry().view<WaterSurfaceComponent, TransformComponent>();
    int sheets = 0;
    for (auto [we, ws, wt] : view.each())
    {
        ++sheets;
        CHECK(ws.body == s.body);
        CHECK(wt.position.y == doctest::Approx(1.0f));
        const StaticMeshAsset* mesh = cm.getStaticMesh(ws.meshId);
        REQUIRE(mesh);
        float lo = 1e9f, hi = -1e9f;
        for (size_t i = 0; i + 2 < mesh->vertices.size(); i += 3)
        {
            const float x = mesh->vertices[i] + wt.position.x;
            lo = std::min(lo, x); hi = std::max(hi, x);
        }
        // Brush centres 0..4, radius 4 + falloff 2: the sheet spans about -5 to 9 in x.
        CHECK(lo >= -6.5f);
        CHECK(lo <= -3.0f);
        CHECK(hi >= 7.0f);
        CHECK(hi <= 10.5f);
    }
    CHECK(sheets == 1);
}

// ── Undo and the file ────────────────────────────────────────────────────────

namespace
{
    struct UndoRig
    {
        HorizonWorld world;
        EditorUndo   undo;
        UndoRig() { undo.setWorld(&world); }

        void makeLandscape(TerrainComponent tc)
        {
            const Entity e = world.createEntity("Landscape");
            world.registry().emplace<TransformComponent>(e);
            world.registry().emplace<TerrainComponent>(e, std::move(tc));
        }
        TerrainComponent& landscape()
        {
            auto view = world.registry().view<TerrainComponent>();
            REQUIRE(view.size() == 1u);
            return world.registry().get<TerrainComponent>(*view.begin());
        }
    };
}

TEST_CASE("Water brush undo: a stroke is one step, undo dries the landscape, redo paints it back exactly")
{
    UndoRig rig;
    rig.makeLandscape(makeLand(10.0f, 0.05f));
    const water::Field untouched = rig.landscape().water;

    brush::Params p = params();
    rig.undo.snapshotNow("Paint Water");                       // the tool's protocol: one snapshot, then the stroke
    drag(rig.landscape(), { -12.0f, -6.0f }, { 12.0f, 8.0f }, p, 12);
    const water::Field painted = rig.landscape().water;
    REQUIRE(painted.wetCells() > 0u);
    REQUIRE_FALSE(water::sameContent(painted, untouched));
    CHECK(rig.undo.undoDepth() == 1u);

    REQUIRE(rig.undo.undo());
    CHECK(water::sameContent(rig.landscape().water, untouched));
    CHECK(noWater(rig.landscape()));
    CHECK(rig.undo.redoDepth() == 1u);

    REQUIRE(rig.undo.redo());
    CHECK(water::sameContent(rig.landscape().water, painted));
    CHECK(rig.landscape().water.bodies[0].level == painted.bodies[0].level);
}

TEST_CASE("Water brush undo: a digging stroke gives back the water AND the ground, bit for bit")
{
    UndoRig rig;
    rig.makeLandscape(makeLand(10.0f, 0.05f));
    const std::vector<float> groundBefore = rig.landscape().sculptHeights;

    brush::Params p = params();
    p.dig = true;
    p.digDepth = 2.0f;
    rig.undo.snapshotNow("Paint Water");
    drag(rig.landscape(), { -10.0f, 0.0f }, { 10.0f, 0.0f }, p);
    const std::vector<float> groundDug = rig.landscape().sculptHeights;
    const water::Field painted = rig.landscape().water;
    REQUIRE_FALSE(sameBits(groundDug, groundBefore));

    REQUIRE(rig.undo.undo());
    CHECK(sameBits(rig.landscape().sculptHeights, groundBefore));
    CHECK(noWater(rig.landscape()));
    REQUIRE(rig.undo.redo());
    CHECK(sameBits(rig.landscape().sculptHeights, groundDug));
    CHECK(water::sameContent(rig.landscape().water, painted));
}

TEST_CASE("Water brush: a painted landscape saves and loads with its water, and a stroke can go on after the load")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(e);
    world.registry().emplace<TerrainComponent>(e, makeLand(10.0f, 0.05f));
    auto& tc = world.registry().get<TerrainComponent>(e);
    brush::Params p = params();
    drag(tc, { -12.0f, -6.0f }, { 12.0f, 8.0f }, p, 12);
    const water::Field painted = tc.water;
    const float level = painted.bodies[0].level;
    REQUIRE(painted.wetCells() > 0u);

    SceneSerializer ser;
    std::vector<uint8_t> blob;
    REQUIRE(ser.saveToMemory(world, blob));
    HorizonWorld loaded;
    REQUIRE(ser.loadFromMemory(loaded, blob));
    auto view = loaded.registry().view<TerrainComponent>();
    REQUIRE(view.size() == 1u);
    TerrainComponent& lt = loaded.registry().get<TerrainComponent>(*view.begin());
    CHECK(water::sameContent(lt.water, painted));
    CHECK(lt.water.bodies[0].level == level);
    CHECK_FALSE(lt.water.bodies[0].fromSpline());
    CHECK(lt.water.dirty);                                     // the sheet is rebuilt from the cells, never saved

    // Pressed on the loaded water, the brush continues the body that came back.
    const brush::Target t = brush::targetAt(lt, 0.0f, 1.0f, p);
    CHECK(t.continues);
    CHECK(t.body == painted.bodies[0].id);
    CHECK(t.level == level);
    brush::Stroke s;
    brush::begin(s, lt, 0.0f, 1.0f, p);
    CHECK_FALSE(s.created);
    brush::end(s, lt);
}

// ── The bed follows the shore (Thema 206 Schritt 9) ──────────────────────────

namespace
{
    // A round pond painted from its middle with the bed settings given: the
    // landscape, the finished stroke and the height along +X from the middle.
    struct Pond
    {
        TerrainComponent tc;
        brush::Stroke    stroke;
        float            level = 0.0f;
        float            shoreX = 0.0f;   // where the cells' contour crosses +X (coverage 0.5)
        float heightAt(int xi) const { return tc.sculptHeights[32u * 65u + static_cast<size_t>(32 + xi)]; }
    };

    Pond paintPond(float radius, float maxDepth, float slope, float roughness, int dabs = 8)
    {
        Pond pond;
        pond.tc = makeLand(10.0f);
        brush::Params p = params();
        p.radius = radius; p.falloff = 2.0f;
        p.dig = true; p.digDepth = maxDepth; p.bedSlope = slope; p.bedRoughness = roughness;
        pond.stroke = drag(pond.tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, dabs);
        pond.level = pond.stroke.level;
        // The shore on the +X axis: the first metre where the coverage is below the contour.
        float prev = water::coverageAt(pond.tc, 0.0f, 0.0f);
        for (int xi = 1; xi < 31; ++xi)
        {
            const float c = water::coverageAt(pond.tc, static_cast<float>(xi), 0.0f);
            if (c < 0.5f)
            {
                pond.shoreX = static_cast<float>(xi - 1) + (prev - 0.5f) / std::max(1e-6f, prev - c);
                break;
            }
            prev = c;
        }
        return pond;
    }
}

TEST_CASE("Water brush bed: depth grows by Slope per metre from the shore and stops at Max Depth")
{
    const float maxDepth = 2.0f, slope = 0.2f;                // full depth 10 m in
    const Pond pond = paintPond(14.0f, maxDepth, slope, 0.0f);
    REQUIRE(pond.shoreX > 10.0f);
    // The bed is lowered, never raised: where the target is above the ground
    // (the first metres, the ground stands 0.3 m under the level) the ground stays.
    for (int xi = 0; xi <= static_cast<int>(pond.shoreX) - 1; ++xi)
    {
        const float d = pond.shoreX - static_cast<float>(xi);
        const float want = std::min(10.0f, pond.level - std::min(maxDepth, slope * d));
        CAPTURE(xi); CAPTURE(d);
        CHECK(pond.heightAt(xi) == doctest::Approx(want).epsilon(0.0).scale(1.0).epsilon(0.3 / 10.0));
        CHECK(pond.heightAt(xi) >= pond.level - maxDepth - 1e-3f);   // never deeper than Max Depth
    }
    // Deepest in the middle (≥ 10 m from the shore), and monotone towards it.
    CHECK(pond.heightAt(0) == doctest::Approx(pond.level - maxDepth).epsilon(1e-3));
    for (int xi = 1; xi < static_cast<int>(pond.shoreX) - 1; ++xi)
        CHECK(pond.heightAt(xi - 1) <= pond.heightAt(xi) + 1e-4f);
    // The same spot with a gentler slope is shallower, with a steeper one deeper.
    const Pond gentle = paintPond(14.0f, maxDepth, 0.1f, 0.0f);
    const Pond steep  = paintPond(14.0f, maxDepth, 0.4f, 0.0f);
    const int probe = static_cast<int>(pond.shoreX) - 5;
    CHECK(gentle.heightAt(probe) > pond.heightAt(probe));
    CHECK(steep.heightAt(probe) < pond.heightAt(probe));
}

TEST_CASE("Water brush bed: moving the shore outward by painting on deepens the ground behind it, "
          "up to Max Depth")
{
    TerrainComponent tc = makeLand(10.0f);
    brush::Params p = params();
    p.radius = 4.0f; p.falloff = 2.0f;
    p.dig = true; p.digDepth = 2.0f; p.bedSlope = 0.2f;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 8);
    const float small = tc.sculptHeights[32u * 65u + 32u];
    CHECK(small > 10.3f - 2.0f + 0.5f);                       // a small pond: still far from full depth in the middle

    // A second stroke pressed on that water widens it to 14 m: the shore is now
    // far from the middle, so the middle is dug on down to Max Depth.
    p.radius = 14.0f;
    const brush::Stroke s2 = drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 8);
    CHECK_FALSE(s2.created);
    CHECK(tc.water.bodies.size() == 1);
    CHECK(tc.sculptHeights[32u * 65u + 32u] == doctest::Approx(10.3f - 2.0f).epsilon(1e-3));
    CHECK(tc.sculptHeights[32u * 65u + 32u] < small);
}

TEST_CASE("Water brush bed: Bed Roughness varies the floor, deterministically, within its share of the depth")
{
    const Pond smooth = paintPond(14.0f, 2.0f, 0.4f, 0.0f);
    const Pond rough  = paintPond(14.0f, 2.0f, 0.4f, 0.5f);
    const Pond again  = paintPond(14.0f, 2.0f, 0.4f, 0.5f);
    CHECK(sameBits(rough.tc.sculptHeights, again.tc.sculptHeights));          // no random state

    // The floor of the smooth pond is flat at Max Depth; the rough one is not.
    auto spread = [](const Pond& p)
    {
        float lo = 1e9f, hi = -1e9f;
        for (int z = -3; z <= 3; ++z)
            for (int x = -3; x <= 3; ++x)
            {
                const float h = p.tc.sculptHeights[static_cast<size_t>(32 + z) * 65 + static_cast<size_t>(32 + x)];
                lo = std::min(lo, h); hi = std::max(hi, h);
            }
        return hi - lo;
    };
    CHECK(spread(smooth) < 1e-3f);
    CHECK(spread(rough) > 0.1f);

    // A share of the depth: no vertex is more than roughness · Max Depth off the
    // smooth bed, the shore keeps its line, and nothing is raised above the ground.
    float worst = 0.0f;
    for (size_t i = 0; i < rough.tc.sculptHeights.size(); ++i)
    {
        worst = std::max(worst, std::abs(rough.tc.sculptHeights[i] - smooth.tc.sculptHeights[i]));
        CHECK(rough.tc.sculptHeights[i] <= 10.0f);
    }
    CHECK(worst <= 0.5f * 2.0f + 1e-3f);
    CHECK(worst > 0.1f);
    CHECK(rough.tc.water.bodies[0].brushBed.roughness == 0.5f);
}

TEST_CASE("Water brush bed: the settings live on the body, save and load with the scene, an older scene has none")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(e);
    world.registry().emplace<TerrainComponent>(e, makeLand(10.0f));
    auto& tc = world.registry().get<TerrainComponent>(e);
    brush::Params p = params();
    p.dig = true; p.digDepth = 3.5f; p.bedSlope = 0.35f; p.bedRoughness = 0.25f;
    drag(tc, { 0.0f, 0.0f }, { 6.0f, 0.0f }, p, 6);
    const water::Field painted = tc.water;
    const water::BrushBedParams bed = painted.bodies[0].brushBed;
    CHECK(bed.enabled);
    CHECK(bed.maxDepth == 3.5f);
    CHECK(bed.slope == 0.35f);
    CHECK(bed.roughness == 0.25f);

    SceneSerializer ser;
    std::vector<uint8_t> blob;
    REQUIRE(ser.saveToMemory(world, blob));
    HorizonWorld loaded;
    REQUIRE(ser.loadFromMemory(loaded, blob));
    auto view = loaded.registry().view<TerrainComponent>();
    REQUIRE(view.size() == 1u);
    const TerrainComponent& lt = loaded.registry().get<TerrainComponent>(*view.begin());
    CHECK(lt.water.bodies[0].brushBed == bed);
    CHECK(water::sameContent(lt.water, painted));

    // The bed is part of the content a collaborator compares.
    water::Field other = painted;
    other.bodies[0].brushBed.slope = 0.5f;
    CHECK_FALSE(water::sameContent(other, painted));

    // A scene from before it (and a body with no dig) has no `brushBed` key and
    // loads as the defaults; the file of an undug body is byte for byte as before.
    TerrainComponent plain = makeLand(10.0f);
    drag(plain, { 0.0f, 0.0f }, { 6.0f, 0.0f }, params(), 6);
    CHECK(plain.water.bodies[0].brushBed == water::BrushBedParams{});
    HorizonWorld oldWorld;
    const Entity oe = oldWorld.createEntity("Landscape");
    oldWorld.registry().emplace<TransformComponent>(oe);
    oldWorld.registry().emplace<TerrainComponent>(oe, plain);
    std::vector<uint8_t> oldBlob;
    REQUIRE(ser.saveToMemory(oldWorld, oldBlob));
    CHECK(std::search(oldBlob.begin(), oldBlob.end(), std::begin("brushBed"), std::end("brushBed") - 1) == oldBlob.end());
    HorizonWorld oldLoaded;
    REQUIRE(ser.loadFromMemory(oldLoaded, oldBlob));
    auto ov = oldLoaded.registry().view<TerrainComponent>();
    CHECK(oldLoaded.registry().get<TerrainComponent>(*ov.begin()).water.bodies[0].brushBed == water::BrushBedParams{});

    // Out-of-bounds values are held to them.
    water::BrushBedParams wild;
    wild.maxDepth = std::nanf(""); wild.slope = 99.0f; wild.roughness = -3.0f;
    const water::BrushBedParams held = water::clampBrushBed(wild);
    CHECK(held.maxDepth == water::BrushBedParams{}.maxDepth);
    CHECK(held.slope == water::kMaxBedSlope);
    CHECK(held.roughness == 0.0f);
}

// ── Close Bed on Erase ───────────────────────────────────────────────────────

namespace
{
    // A dug pond, then an erase stroke over all of it with closeBed as given.
    TerrainComponent digThenErase(bool closeBed, std::vector<float>& original)
    {
        TerrainComponent tc = makeLand(10.0f);
        original = tc.sculptHeights;
        brush::Params p = params();
        p.radius = 8.0f; p.falloff = 2.0f;
        p.dig = true; p.digDepth = 2.0f; p.bedSlope = 0.5f;
        drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 8);
        brush::Params e = p;
        e.erase = true; e.dig = false; e.closeBed = closeBed; e.radius = 14.0f; e.falloff = 4.0f;
        drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, e, 12);
        return tc;
    }
}

TEST_CASE("Water brush Close Bed: erasing the water closes the pit the brush dug, with the box off it stays open")
{
    std::vector<float> original;
    const TerrainComponent opened = [&]
    {
        TerrainComponent tc = makeLand(10.0f);
        brush::Params p = params();
        p.radius = 8.0f; p.falloff = 2.0f; p.dig = true; p.digDepth = 2.0f; p.bedSlope = 0.5f;
        drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 8);
        return tc;
    }();
    REQUIRE(opened.water.bodies.size() == 1);
    CHECK_FALSE(opened.water.bodies[0].brushPatch.empty());
    CHECK(opened.sculptHeights[32u * 65u + 32u] < 8.5f);               // the bed is open

    const TerrainComponent closed = digThenErase(true, original);
    CHECK(closed.water.wetCells() == 0u);
    float worst = 0.0f;
    for (size_t i = 0; i < original.size(); ++i)
    {
        CHECK(closed.sculptHeights[i] <= original[i] + 1e-4f);         // closing never overshoots the old ground
        worst = std::max(worst, original[i] - closed.sculptHeights[i]);
    }
    CHECK(worst < 0.05f);                                              // back to the old ground

    std::vector<float> original2;
    const TerrainComponent left = digThenErase(false, original2);
    CHECK(left.water.wetCells() == 0u);
    CHECK(left.sculptHeights[32u * 65u + 32u] < 8.5f);                 // still a hole, as before this option
    CHECK(left.sculptHeights[32u * 65u + 32u] == opened.sculptHeights[32u * 65u + 32u]);
}

TEST_CASE("Water brush Close Bed: ground still under remaining water keeps its bed, and the patch saves and loads")
{
    TerrainComponent tc = makeLand(10.0f);
    brush::Params p = params();
    p.radius = 8.0f; p.falloff = 2.0f; p.dig = true; p.digDepth = 2.0f; p.bedSlope = 0.5f;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 8);
    const float middle = tc.sculptHeights[32u * 65u + 32u];
    brush::Params e = p;
    e.erase = true; e.dig = false; e.closeBed = true; e.radius = 3.0f; e.falloff = 1.0f;
    drag(tc, { 20.0f, 0.0f }, { 20.0f, 0.0f }, e, 4);                  // far from the water: nothing happens
    CHECK(tc.sculptHeights[32u * 65u + 32u] == middle);

    HorizonWorld world;
    const Entity en = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(en);
    world.registry().emplace<TerrainComponent>(en, tc);
    SceneSerializer ser;
    std::vector<uint8_t> blob;
    REQUIRE(ser.saveToMemory(world, blob));
    HorizonWorld loaded;
    REQUIRE(ser.loadFromMemory(loaded, blob));
    auto view = loaded.registry().view<TerrainComponent>();
    REQUIRE(view.size() == 1u);
    TerrainComponent& lt = loaded.registry().get<TerrainComponent>(*view.begin());
    CHECK(water::sameContent(lt.water, tc.water));
    CHECK(lt.water.bodies[0].brushPatch.delta == tc.water.bodies[0].brushPatch.delta);

    // The loaded patch still closes the bed.
    e.radius = 14.0f; e.falloff = 4.0f;
    drag(lt, { 0.0f, 0.0f }, { 0.0f, 0.0f }, e, 12);
    CHECK(lt.sculptHeights[32u * 65u + 32u] > 9.9f);
}

// ── Flow From Slope (Thema 232 Schritt 2) ───────────────────────────────────

TEST_CASE("Water brush: a stroke on a ramp gives the body a current downhill, a bowl or level ground none")
{
    brush::Params p = params();
    p.autoFlow = true;

    SUBCASE("ramp rising toward +X: the water runs toward -X")
    {
        TerrainComponent tc = makeLand(10.0f, 0.2f);
        const brush::Stroke s = drag(tc, { -6.0f, 0.0f }, { 6.0f, 0.0f }, p, 8);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->flowAuto);
        CHECK(b->physics.flow.x < -0.3f);
        CHECK(std::fabs(b->physics.flow.y) < 0.01f);
        CHECK(glm::length(b->physics.flow) <= brush::kFlowMaxSpeed + 1e-4f);
        // The same number the pure function gives.
        CHECK(b->physics.flow == brush::slopeFlow(tc, s.body));
    }
    SUBCASE("ramp rising toward -Z: the water runs toward +Z")
    {
        TerrainComponent tc = makeLand(10.0f, 0.0f);
        for (uint32_t z = 0; z < 65; ++z)
            for (uint32_t x = 0; x < 65; ++x)
                tc.sculptHeights[static_cast<size_t>(z) * 65 + x] = 10.0f - 0.5f * (-32.0f + static_cast<float>(z));
        const brush::Stroke s = drag(tc, { 0.0f, -6.0f }, { 0.0f, 6.0f }, p, 8);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->physics.flow.y > 1.0f);
        CHECK(std::fabs(b->physics.flow.x) < 0.01f);
    }
    SUBCASE("a steep slope runs at the top speed")
    {
        TerrainComponent tc = makeLand(10.0f, 1.0f);
        const brush::Stroke s = drag(tc, { 0.0f, 0.0f }, { 4.0f, 0.0f }, p, 4);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->physics.flow.x == doctest::Approx(-brush::kFlowMaxSpeed));
    }
    SUBCASE("level ground: still water")
    {
        TerrainComponent tc = makeLand(10.0f, 0.0f);
        const brush::Stroke s = drag(tc, { -6.0f, 0.0f }, { 6.0f, 0.0f }, p, 8);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->flowAuto);
        CHECK(b->physics.flow == glm::vec2(0.0f, 0.0f));
    }
    SUBCASE("a gentle slope below the still threshold: still water")
    {
        TerrainComponent tc = makeLand(10.0f, 0.02f);
        const brush::Stroke s = drag(tc, { -6.0f, 0.0f }, { 6.0f, 0.0f }, p, 8);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->physics.flow == glm::vec2(0.0f, 0.0f));
    }
    SUBCASE("a symmetric bowl averages out: the pond stands")
    {
        TerrainComponent tc = makeLand(10.0f, 0.0f);
        for (uint32_t z = 0; z < 65; ++z)
            for (uint32_t x = 0; x < 65; ++x)
            {
                const float dx = -32.0f + static_cast<float>(x), dz = -32.0f + static_cast<float>(z);
                tc.sculptHeights[static_cast<size_t>(z) * 65 + x] = 10.0f + 0.05f * (dx * dx + dz * dz);
            }
        brush::Params big = p;
        big.radius = 8.0f;
        const brush::Stroke s = drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, big, 6);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(glm::length(b->physics.flow) < 0.05f);
    }
}

TEST_CASE("Water brush: without flowAuto a hand-set current survives painting")
{
    TerrainComponent tc = makeLand(10.0f, 0.5f);
    brush::Params p = params();                         // autoFlow is off by default
    CHECK_FALSE(p.autoFlow);

    brush::Stroke s;
    brush::begin(s, tc, 0.0f, 0.0f, p);
    const uint16_t id = s.body;
    REQUIRE(id != water::kNoBody);
    brush::dab(s, tc, 0.0f, 0.0f, p);
    brush::end(s, tc);
    REQUIRE(tc.water.findBody(id) != nullptr);
    CHECK_FALSE(tc.water.findBody(id)->flowAuto);
    CHECK(tc.water.findBody(id)->physics.flow == glm::vec2(0.0f, 0.0f));   // nothing derived

    water::BodyPhysics ph = tc.water.findBody(id)->physics;
    ph.flow = { 1.5f, -2.0f };
    REQUIRE(water::setPhysics(tc, id, ph));

    // Paint more into the same body, on a slope that would say something else.
    drag(tc, { 2.0f, 0.0f }, { 8.0f, 0.0f }, p, 6);
    REQUIRE(tc.water.findBody(id) != nullptr);
    CHECK(tc.water.findBody(id)->physics.flow == glm::vec2(1.5f, -2.0f));

    // Turn the policy on: the next stroke into it derives the current from the ground.
    REQUIRE(water::setFlowAuto(tc, id, true));
    drag(tc, { 2.0f, 0.0f }, { 8.0f, 0.0f }, p, 6);    // autoFlow stays off: the body's own flag decides
    CHECK(tc.water.findBody(id)->physics.flow.x < -1.0f);
    CHECK(tc.water.findBody(id)->physics.flow.x == doctest::Approx(brush::slopeFlow(tc, id).x));

    // And off again: the number stays where the last stroke left it.
    const glm::vec2 kept = tc.water.findBody(id)->physics.flow;
    REQUIRE(water::setFlowAuto(tc, id, false));
    drag(tc, { 2.0f, 0.0f }, { 8.0f, 0.0f }, p, 6);
    CHECK(tc.water.findBody(id)->physics.flow == kept);
    CHECK_FALSE(water::setFlowAuto(tc, 999, true));
}

TEST_CASE("Water brush: an erasing stroke never touches a current")
{
    TerrainComponent tc = makeLand(10.0f, 0.3f);
    brush::Params p = params();
    p.autoFlow = true;
    const brush::Stroke s = drag(tc, { -4.0f, 0.0f }, { 4.0f, 0.0f }, p, 8);
    const glm::vec2 before = tc.water.findBody(s.body)->physics.flow;
    REQUIRE(before.x < 0.0f);
    brush::Params e = p;
    e.erase = true;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, e, 2);
    REQUIRE(tc.water.findBody(s.body) != nullptr);
    CHECK(tc.water.findBody(s.body)->physics.flow == before);
}

// ── Follow Slope: streams (Thema 232, redone) ────────────────────────────────

namespace
{
    brush::Params followParams()
    {
        brush::Params p = params();
        p.radius = 1.0f; p.falloff = 1.0f;
        p.followSlope = true;
        return p;
    }

    // 45 degrees rising toward +X (30 m at x = 20), 0.5 m water cells.
    TerrainComponent rampLand()
    {
        TerrainComponent tc = makeLand(10.0f, /*slopeX*/ 1.0f);
        tc.water.res = 128;
        return tc;
    }
}

TEST_CASE("Water brush streams: a stroke down a slope is ONE stream body that lies on the ground")
{
    TerrainComponent tc = rampLand();
    const brush::Params p = followParams();
    const brush::Stroke s = drag(tc, { 20.0f, 0.0f }, { -20.0f, 0.0f }, p, 80);
    REQUIRE(s.bodies.size() == 1u);                       // no terraces, no steps
    const water::Body* b = tc.water.findBody(s.body);
    REQUIRE(b != nullptr);
    CHECK(b->stream);
    CHECK(b->flowAuto);
    CHECK(b->streamDepth == doctest::Approx(brush::lipDepth(p)));
    CHECK(tc.water.wetCells(s.body) > 100u);

    // The surface is the ground lifted by the depth, wherever the stream is.
    for (float x : { 15.0f, 5.0f, -5.0f, -15.0f })
    {
        CAPTURE(x);
        // The film's depth, or the filled channel's when the stream dug it deeper (dug 1.25 x the depth, less the freeboard).
        const float over = water::streamSurfaceAt(tc, *b, x, 0.0f) - terrainHeightAt(tc, x, 0.0f);
        CHECK(over >= brush::lipDepth(p) - 1e-4f);
        CHECK(over <= brush::lipDepth(p) * brush::kStreamChannelFactor + 1e-3f);
    }
}

TEST_CASE("Water brush streams: the current at every point is the way the ground falls")
{
    TerrainComponent tc = rampLand();                     // rising toward +X: the water runs toward -X
    const glm::vec2 f = water::streamFlowAt(tc, 3.0f, 2.0f);
    CHECK(f.x < -1.0f);
    CHECK(std::abs(f.y) < 1e-3f);
    CHECK(glm::length(f) == doctest::Approx(HE::water::kStreamMaxSpeed).epsilon(1e-3));   // 45 degrees is past the fall slope
    TerrainComponent level = makeLand(10.0f, 0.0f);
    CHECK(glm::length(water::streamFlowAt(level, 3.0f, 2.0f)) == doctest::Approx(0.0f));
    CHECK(glm::length(water::slopeToFlow({ 0.01f, 0.0f })) == doctest::Approx(0.0f));    // under the still slope
    CHECK(glm::length(water::slopeToFlow({ 100.0f, 0.0f })) == doctest::Approx(HE::water::kStreamMaxSpeed));
}

TEST_CASE("Water brush streams: a stroke on dry ground is a stream wherever it is, on level ground it stands still")
{
    {
        TerrainComponent tc = makeLand(10.0f, 0.0f);          // level
        const brush::Stroke s = drag(tc, { -20.0f, 0.0f }, { 20.0f, 0.0f }, followParams(), 40);
        REQUIRE(s.bodies.size() == 1u);
        const water::Body* b = tc.water.findBody(s.body);
        REQUIRE(b != nullptr);
        CHECK(b->stream);
        CHECK(glm::length(water::streamFlowAt(tc, 0.0f, 0.0f)) == doctest::Approx(0.0f));
    }
    {
        TerrainComponent tc = makeLand(10.0f, 0.1f);          // a gentle slope runs, slowly
        const brush::Stroke s = drag(tc, { 20.0f, 0.0f }, { -20.0f, 0.0f }, followParams(), 40);
        REQUIRE(s.bodies.size() == 1u);
        CHECK(tc.water.findBody(s.body)->stream);
        const float speed = glm::length(water::streamFlowAt(tc, 0.0f, 0.0f));
        CHECK(speed > 0.0f);
        CHECK(speed < HE::water::kStreamMaxSpeed);
    }
    {
        TerrainComponent tc = rampLand();                     // painting UPHILL is a stream just the same
        const brush::Stroke s = drag(tc, { -20.0f, 0.0f }, { 20.0f, 0.0f }, followParams(), 40);
        CHECK(tc.water.findBody(s.body)->stream);
    }
}

TEST_CASE("Water brush streams: off, the same drag is one flat body, as before")
{
    TerrainComponent tc = rampLand();
    brush::Params p = followParams();
    p.followSlope = false;
    const brush::Stroke s = drag(tc, { 20.0f, 0.0f }, { -20.0f, 0.0f }, p, 80);
    REQUIRE(s.bodies.size() == 1u);
    CHECK_FALSE(tc.water.findBody(s.body)->stream);
}

TEST_CASE("Water brush streams: a stream that reaches flat ground runs on over it as the same body, no seam")
{
    TerrainComponent tc = makeLand(10.0f, 0.0f);
    tc.water.res = 128;
    // Rising toward +X up to x = 0, then flat: a stroke from x = 12 down to x = -20 runs the slope, then the flat.
    for (uint32_t z = 0; z < 65; ++z)
        for (uint32_t x = 0; x < 65; ++x)
        {
            const float wx = -32.0f + static_cast<float>(x);
            tc.sculptHeights[static_cast<size_t>(z) * 65 + x] = 10.0f + std::max(0.0f, wx);
        }
    const brush::Params p = followParams();
    const brush::Stroke s = drag(tc, { 12.0f, 0.0f }, { -20.0f, 0.0f }, p, 100);
    REQUIRE(s.bodies.size() == 1u);
    const water::Body* b = tc.water.findBody(s.body);
    REQUIRE(b != nullptr);
    CHECK(b->stream);
    // The water is wet on both the slope (x > 0) and the level (x < 0) stretch.
    int wetSlope = 0, wetFlat = 0;
    for (int zi = 0; zi < 128; ++zi)
        for (int xi = 0; xi < 128; ++xi)
        {
            const size_t i = static_cast<size_t>(zi) * 128 + xi;
            if (tc.water.owner[i] != s.body || tc.water.coverage[i] < water::kWet) continue;
            (-32.0f + xi * 0.5f > 0.0f ? wetSlope : wetFlat)++;
        }
    CHECK(wetSlope > 20);
    CHECK(wetFlat > 20);
    // It runs on the slope and stands on the flat.
    CHECK(glm::length(water::streamFlowAt(tc, 6.0f, 0.0f)) > 0.5f);
    CHECK(glm::length(water::streamFlowAt(tc, -12.0f, 0.0f)) == doctest::Approx(0.0f));
}

TEST_CASE("Water brush streams: an erasing stroke never makes a stream, and a stroke that starts in a lake paints a stream beside it")
{
    TerrainComponent tc = rampLand();
    const uint16_t lake = addLake(tc, 25.0f, 0.0f, -10.0f, 10.0f, 10.0f);
    brush::Params p = followParams();
    const brush::Stroke s = drag(tc, { 5.0f, 0.0f }, { -20.0f, 0.0f }, p, 50);     // starts on the lake, runs on down the ramp
    REQUIRE(s.created);                                   // a stream of its own
    CHECK(s.body != lake);
    CHECK(tc.water.findBody(s.body)->stream);
    CHECK_FALSE(tc.water.findBody(lake)->stream);         // the lake is left as it is
    const size_t n = tc.water.bodies.size();
    brush::Params er = followParams();
    er.erase = true;
    drag(tc, { 5.0f, 0.0f }, { -10.0f, 0.0f }, er, 30);
    CHECK(tc.water.bodies.size() <= n);
}

TEST_CASE("Water brush streams + Dig Bed: the channel is dug under the stream and the stream lies in it")
{
    TerrainComponent tc = rampLand();
    brush::Params p = followParams();
    p.dig = true; p.digDepth = 0.6f; p.bedSlope = 0.25f;
    const std::vector<float> before = tc.sculptHeights;
    const brush::Stroke s = drag(tc, { 18.0f, 0.0f }, { -18.0f, 0.0f }, p, 90);
    REQUIRE(s.bodies.size() == 1u);
    const water::Body* b = tc.water.findBody(s.body);
    REQUIRE(b != nullptr);
    REQUIRE(b->stream);
    float deepest = 0.0f;
    uint32_t moved = 0;
    for (size_t i = 0; i < before.size(); ++i)
        if (tc.sculptHeights[i] != before[i]) { ++moved; deepest = std::max(deepest, before[i] - tc.sculptHeights[i]); }
    CHECK(moved > 50u);
    CHECK(deepest > 0.2f);
    CHECK(deepest <= 0.6f + 0.05f);
    // The water is lifted from the DUG ground: it lies in the channel.
    CHECK(water::streamSurfaceAt(tc, *b, 0.0f, 0.0f) >= terrainHeightAt(tc, 0.0f, 0.0f) + b->streamDepth - 1e-4f);
}

// ── A river with bends (Thema 232 Schritt 17) ────────────────────────────────

namespace
{
    constexpr int kRiverDabs = 160;

    // A stream painted along line(i), i = 0..kRiverDabs, and what its current does along that line: for every sample
    // where the line really descends over the next stretch (the ground at line(i - 12) minus at line(i + 12), more than
    // `minDrop` m) the water must run along the line the way it goes down, which is with the painted direction for a
    // positive drop and against it for a negative one. Returns how many samples had such a stretch, and fills `worst`
    // with the smallest agreement (the cosine between the current and the line's downhill direction) among them.
    template <class Line>
    int riverAgreement(TerrainComponent& tc, const brush::Params& p, const Line& line, float minDrop, float& worst, float& slowest)
    {
        tc.water.res = 128;
        brush::Stroke s;
        brush::begin(s, tc, line(0).x, line(0).y, p);
        for (int i = 0; i <= kRiverDabs; ++i) brush::dab(s, tc, line(i).x, line(i).y, p);
        const uint16_t id = s.body;
        brush::end(s, tc);
        const auto pool = water::streamPoolOf(tc, id);
        int checked = 0;
        worst = 1.0f; slowest = 1e9f;
        for (int i = 12; i <= kRiverDabs - 12; i += 3)
        {
            const glm::vec2 here = line(i), way = glm::normalize(line(i + 3) - line(i - 3));
            const float drop = terrainHeightAt(tc, line(i - 12).x, line(i - 12).y) - terrainHeightAt(tc, line(i + 12).x, line(i + 12).y);
            if (!(std::fabs(drop) > minDrop)) continue;
            const glm::vec2 f = water::slopeToFlow(water::streamLineSlopeAt(tc, pool.get(), here.x, here.y));
            const float speed = glm::length(f);
            ++checked;
            slowest = std::min(slowest, speed);
            worst = std::min(worst, speed > 0.0f ? glm::dot(f / speed, way) * (drop > 0.0f ? 1.0f : -1.0f) : -1.0f);
        }
        return checked;
    }

    // From +X (high) to -X (low), once through three bends: the line is never level for long, and always descends.
    glm::vec2 riverS(int i)
    {
        const float u = static_cast<float>(i) / kRiverDabs;
        return { 24.0f - 48.0f * u, 10.0f * std::sin(u * 6.2831853f * 1.5f) };
    }
    // The production brush's own defaults (Params{}: radius 10 m, falloff 5 m — a 30 m-wide river), Follow Slope on.
    brush::Params defaultWidthFollowParams()
    {
        brush::Params p;
        p.followSlope = true;
        p.levelFromGround = true; p.levelOffset = 0.3f;
        return p;
    }
    void bumpGround(TerrainComponent& tc, float amount)
    {
        for (uint32_t z = 0; z < 65; ++z)
            for (uint32_t x = 0; x < 65; ++x)
                tc.sculptHeights[static_cast<size_t>(z) * 65 + x] += amount * std::sin(1.7f * static_cast<float>(x)) * std::cos(2.3f * static_cast<float>(z));
    }
}

TEST_CASE("Water brush streams: a river with bends runs down its own line, at every bend, not down the hillside")
{
    SUBCASE("smooth hillside")
    {
        TerrainComponent tc = makeLand(10.0f, 0.3f);
        float worst = 0.0f, slowest = 0.0f;
        CHECK(riverAgreement(tc, followParams(), riverS, 1.0f, worst, slowest) >= 15);
        CHECK(worst > 0.9f);          // along the line wherever the line descends, round the bends too
        CHECK(slowest > 0.1f);        // and never standing
    }
    SUBCASE("rough ground: the bumps of the ground do not turn the current")
    {
        TerrainComponent tc = makeLand(10.0f, 0.3f);
        bumpGround(tc, 0.15f);
        float worst = 0.0f, slowest = 0.0f;
        CHECK(riverAgreement(tc, followParams(), riverS, 1.0f, worst, slowest) >= 15);
        CHECK(worst > 0.9f);
        CHECK(slowest > 0.1f);
    }
    // 30 m of water over bends that swing 10 m to either side is no ribbon: the strokes of neighbouring bends run into
    // one sheet, and the cells have no line of their own to read. The current then runs down the ground, straight down
    // the hillside (-X), up to 63 degrees off the painted line at the bends (cos 0.456). This subcase used to demand the
    // line (worst > 0.85) and passed only because streamPoolOf handed it the NARROW river's pool of the subcase before
    // (same address, same buffer, same revision: Hive step 1827). What holds, and is asserted: never uphill, never still.
    SUBCASE("the production brush's own default width (30 m) over 10 m bends is one sheet: it runs down the hillside")
    {
        TerrainComponent tc = makeLand(10.0f, 0.3f);
        float worst = 0.0f, slowest = 0.0f;
        CHECK(riverAgreement(tc, defaultWidthFollowParams(), riverS, 1.0f, worst, slowest) >= 10);
        CHECK(worst > 0.4f);          // along the line as far as the hillside is (cos 63 deg = 0.45), never against it
        CHECK(worst < 0.6f);          // and NOT round the bends: this is the hillside's direction, said out loud
        CHECK(slowest > 0.1f);
        REQUIRE_FALSE(tc.water.bodies.empty());
        const auto pool = water::streamPoolOf(tc, tc.water.bodies.front().id);
        float downhill = 1.0f;
        for (int i = 12; i <= kRiverDabs - 12; i += 3)
        {
            const glm::vec2 f = water::slopeToFlow(water::streamLineSlopeAt(tc, pool.get(), riverS(i).x, riverS(i).y));
            if (glm::length(f) > 0.0f) downhill = std::min(downhill, glm::dot(glm::normalize(f), glm::vec2(-1.0f, 0.0f)));
        }
        CHECK(downhill > 0.95f);
    }
}

// A river of the production brush's default width whose bends are WIDER than the river (40 m to either side of a
// 30 m river, on a 256 m landscape): here the water is a ribbon, and the question of Hive step 17 is asked at the
// width the tool really paints with.
TEST_CASE("Water brush streams: a 30 m river round bends wider than itself")
{
    TerrainComponent tc;
    tc.sizeX = tc.sizeZ = 256.0f;
    tc.resolution = 129;
    tc.dirty = false;
    tc.sculptHeights.resize(129u * 129u);
    for (uint32_t z = 0; z < 129; ++z)
        for (uint32_t x = 0; x < 129; ++x)
            tc.sculptHeights[static_cast<size_t>(z) * 129 + x] = 60.0f + 0.3f * (-128.0f + 2.0f * static_cast<float>(x));
    const auto wide = [](int i) {
        const float u = static_cast<float>(i) / kRiverDabs;
        return glm::vec2(100.0f - 200.0f * u, 40.0f * std::sin(u * 6.2831853f));
    };
    float worst = 0.0f, slowest = 0.0f;
    const int checked = riverAgreement(tc, defaultWidthFollowParams(), wide, 1.0f, worst, slowest);
    MESSAGE("30 m river, 40 m bends: " << checked << " samples, worst agreement with the line " << worst << ", slowest " << slowest << " m/s");
    CHECK(checked >= 10);
    CHECK(worst > 0.9f);          // along the line round every bend (0.62 = straight down the hillside, with the fixed 6 m window)
    CHECK(slowest > 0.1f);
}

// (The two landscapes below once had to be alive at the same time: streamPoolOf keyed its cache by the landscape's
// address and a second landscape in the first one's stack slot read the first one's pool. It keys by the field's
// identity now, Hive step 1827; test_water_stream has the case.)
TEST_CASE("Water brush streams: a river with bends still runs on a gentle overall slope, near kStreamStillSlope")
{
    TerrainComponent land08 = makeLand(10.0f, 0.08f);
    TerrainComponent land12 = makeLand(10.0f, 0.12f);
    float worst08 = 0.0f, slowest08 = 0.0f, worst12 = 0.0f, slowest12 = 0.0f;
    const int checked08 = riverAgreement(land08, followParams(), riverS, 0.3f, worst08, slowest08);
    const int checked12 = riverAgreement(land12, followParams(), riverS, 0.4f, worst12, slowest12);
    SUBCASE("0.08 m/m: the line's own slope at the bends is only just over kStreamStillSlope")
    {
        CHECK(checked08 >= 15);
        CHECK(worst08 > 0.9f);         // along the line, same as at the steep slope
        CHECK(slowest08 > 0.0f);       // and running, not clamped still, this close to the threshold
    }
    SUBCASE("0.12 m/m: gentle, but clearly above kStreamStillSlope at every bend")
    {
        CHECK(checked12 >= 15);
        CHECK(worst12 > 0.9f);
        CHECK(slowest12 > 0.01f);
    }
}

TEST_CASE("Water brush streams: without the stream's cells the current is the ground's own, as before")
{
    TerrainComponent tc = rampLand();
    for (const glm::vec2 q : { glm::vec2(3.0f, 2.0f), glm::vec2(-8.0f, 5.0f) })
        CHECK(water::streamLineSlopeAt(tc, nullptr, q.x, q.y) == water::streamSlopeAt(tc, q.x, q.y));
    // A straight stream down the fall line: the same current as the ground's.
    const brush::Stroke s = drag(tc, { 18.0f, 0.0f }, { -18.0f, 0.0f }, followParams(), 90);
    const auto pool = water::streamPoolOf(tc, s.body);
    const glm::vec2 g = water::streamLineSlopeAt(tc, pool.get(), 0.0f, 0.0f);
    CHECK(g.x == doctest::Approx(1.0f).epsilon(0.05));     // 45 degrees rising toward +X
    CHECK(std::fabs(g.y) < 0.05f);
}

// ── Pebbles: the water brush also paints the material's Water layer (Thema 329 step 4) ──

namespace
{
    constexpr int kWaterLayer = 7;   // AutoLandscapePaintLayer::Water; the brush gets it from the material's names

    // The kTerrainMaxLayers weights of the weightmap texel under terrain-local (x, z).
    std::vector<uint8_t> weightsAt(const TerrainComponent& tc, float x, float z)
    {
        std::vector<uint8_t> w(kTerrainMaxLayers, 0);
        const uint32_t wr = tc.weightRes;
        const uint32_t tx = std::min<uint32_t>(wr - 1, static_cast<uint32_t>((x / tc.sizeX + 0.5f) * static_cast<float>(wr)));
        const uint32_t tz = std::min<uint32_t>(wr - 1, static_cast<uint32_t>((z / tc.sizeZ + 0.5f) * static_cast<float>(wr)));
        REQUIRE(TerrainPaint::texelWeights(tc, tx, tz, w.data()));
        return w;
    }
    int sumOf(const std::vector<uint8_t>& w) { int s = 0; for (uint8_t b : w) s += b; return s; }
}

TEST_CASE("Water brush pebbles: off by default, the weightmap is never allocated by a plain water stroke")
{
    TerrainComponent tc = makeLand(10.0f);
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, params(), 6);
    CHECK(tc.layerWeights.empty());
    CHECK(tc.layerWeights3.empty());
    // A pebble layer outside the weight range is as good as off.
    brush::Params p = params();
    p.pebbleLayer = kTerrainMaxLayers;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 6);
    CHECK(tc.layerWeights.empty());
}

TEST_CASE("Water brush pebbles: the Water layer lands under the brush and its bank, nowhere else, and every texel stays at 255")
{
    TerrainComponent tc = makeLand(10.0f);
    brush::Params p = params();
    p.pebbleLayer = kWaterLayer;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 6);

    REQUIRE(TerrainPaint::usesSecondPage(tc));                  // channel 7 is on the second page
    CHECK(weightsAt(tc, 0.0f, 0.0f)[kWaterLayer] == 255);       // the middle: all pebbles
    CHECK(weightsAt(tc, 5.0f, 0.0f)[kWaterLayer] == 255);       // inside radius + falloff
    const int bank = weightsAt(tc, 8.0f, 0.0f)[kWaterLayer];    // past it (6 m), the bank (+3 m) fades out
    CHECK(bank > 0);
    CHECK(bank < 255);
    CHECK(weightsAt(tc, 12.0f, 0.0f)[kWaterLayer] == 0);
    CHECK(weightsAt(tc, 0.0f, -20.0f)[kWaterLayer] == 0);
    for (float x : { 0.0f, 5.0f, 8.0f, 12.0f })
        CHECK(sumOf(weightsAt(tc, x, 0.0f)) == 255);
}

TEST_CASE("Water brush pebbles: they take weight from the painted ground, and only the pebbles go when erased")
{
    TerrainComponent tc = makeLand(10.0f);
    TerrainPaint::ensureWeightmap(tc);
    REQUIRE(TerrainPaint::fillLayer(tc, 2));                    // the whole landscape painted Dirt (layer 2)

    brush::Params p = params();
    p.pebbleLayer = kWaterLayer;
    p.amount = 0.3f;                                            // a partial pebble cover: two dabs ~ 0.51
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 1);             // two dabs at one spot
    const std::vector<uint8_t> mixed = weightsAt(tc, 0.0f, 0.0f);
    CHECK(mixed[kWaterLayer] > 100);
    CHECK(mixed[kWaterLayer] < 155);
    CHECK(mixed[2] > 100);                                      // the dirt gave up what the pebbles took
    CHECK(sumOf(mixed) == 255);
    const std::vector<uint8_t> farBefore = weightsAt(tc, 20.0f, 0.0f);

    brush::Params e = p;
    e.erase = true;
    e.amount = 1.0f;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, e, 2);
    const std::vector<uint8_t> after = weightsAt(tc, 0.0f, 0.0f);
    CHECK(after[kWaterLayer] == 0);
    CHECK(after[2] == mixed[2]);                                // the dirt is untouched: erase is not "paint Auto"
    CHECK(after[0] == mixed[0] + mixed[kWaterLayer]);           // the pebbles went back to Auto
    CHECK(sumOf(after) == 255);
    CHECK(weightsAt(tc, 20.0f, 0.0f) == farBefore);
}

TEST_CASE("Water brush pebbles: the eraser clears them even where the water is already gone, and a pebble-less eraser leaves them")
{
    TerrainComponent tc = makeLand(10.0f);
    brush::Params p = params();
    p.pebbleLayer = kWaterLayer;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 6);
    REQUIRE(weightsAt(tc, 0.0f, 0.0f)[kWaterLayer] == 255);

    brush::Params plain = params();
    plain.erase = true;                                          // pebbles off in the tool
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, plain, 6);
    CHECK(weightsAt(tc, 0.0f, 0.0f)[kWaterLayer] == 255);        // water gone, pebbles stay

    brush::Params e = plain;
    e.pebbleLayer = kWaterLayer;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, e, 6);              // no water left to dry at all
    CHECK(weightsAt(tc, 0.0f, 0.0f)[kWaterLayer] == 0);
    CHECK(weightsAt(tc, 0.0f, 0.0f)[0] == 255);
}

TEST_CASE("Water brush pebbles: they feed the active mix group's share like a hand-painted stroke")
{
    TerrainComponent tc = makeLand(10.0f);
    TerrainPaint::ensureWeightmap(tc);
    REQUIRE(TerrainPaint::enableGroupMix(tc, 0));                // every texel starts in group 0; shares on layers 8..11
    brush::Params p = params();
    p.pebbleLayer = kWaterLayer;
    p.pebbleGroup = 1;
    drag(tc, { 0.0f, 0.0f }, { 0.0f, 0.0f }, p, 6);
    float shares[TerrainPaint::kGroupCount] = {};
    const uint32_t mid = tc.weightRes / 2;
    REQUIRE(TerrainPaint::groupShares(tc, mid, mid, shares));
    CHECK(shares[1] == doctest::Approx(1.0f));
    CHECK(weightsAt(tc, 0.0f, 0.0f)[kWaterLayer] == 255);
}

TEST_CASE("Water brush pebbles: the weights save and load with the scene")
{
    HorizonWorld world;
    const Entity e = world.createEntity("Landscape");
    world.registry().emplace<TransformComponent>(e);
    world.registry().emplace<TerrainComponent>(e, makeLand(10.0f));
    auto& tc = world.registry().get<TerrainComponent>(e);
    brush::Params p = params();
    p.pebbleLayer = kWaterLayer;
    drag(tc, { -6.0f, 0.0f }, { 6.0f, 0.0f }, p, 8);
    REQUIRE(TerrainPaint::usesSecondPage(tc));

    SceneSerializer ser;
    std::vector<uint8_t> blob;
    REQUIRE(ser.saveToMemory(world, blob));
    HorizonWorld loaded;
    REQUIRE(ser.loadFromMemory(loaded, blob));
    auto view = loaded.registry().view<TerrainComponent>();
    REQUIRE(view.size() == 1u);
    const TerrainComponent& lt = loaded.registry().get<TerrainComponent>(*view.begin());
    CHECK(lt.layerWeights  == tc.layerWeights);
    CHECK(lt.layerWeights2 == tc.layerWeights2);
    CHECK(lt.layerWeights3 == tc.layerWeights3);
    CHECK(weightsAt(lt, 0.0f, 0.0f)[kWaterLayer] == 255);
}
