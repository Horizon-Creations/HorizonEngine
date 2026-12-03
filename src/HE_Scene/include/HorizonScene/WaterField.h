#pragma once
#include <Types/UUID.h>
#include <ContentManager/DefaultAssets.h>   // the default water material
#include <Math/Math.h>
#include <Physics/WaterWaves.h>   // the tessellated surface's defaults (TessellationParams)
#include <cstdint>
#include <vector>

struct TerrainComponent;

// ─── Water on a landscape ────────────────────────────────────────────────────
// The one data model the water brush and the lake tool both edit, and the water
// surface (mesh, shore clipping) reads. Pure CPU, no ContentManager and no
// renderer, so "did that circle land where it was asked" is a question a test can
// put to a TerrainComponent on the stack — the same split TerrainPaint keeps.
//
// WHAT IT IS. A raster over the terrain's 0..1 UV range, like the weightmap and
// the foliage mask, with two values per cell:
//
//   coverage   0..255, how much of the cell is water. 255 inside, 0 outside, in
//              between on the shore: a polygon edge writes the exact share of the
//              cell it covers, a brush writes its falloff. Binary consumers (a
//              mesh that needs "water or not") cut at kWet; one that wants a
//              smooth shoreline interpolates the contour between cells.
//   owner      the id of the Body that cell belongs to, 0 = none.
//
// and a short list of BODIES. A body is one water surface: a level (Y, in the
// space of terrainHeightAt, i.e. terrain-local) and, for a lake, the spline it was
// made from. Level is per body, not per cell: a lake is flat by construction, and
// two bodies at different levels simply stand next to each other.
//
// SOURCE. Body::sourceSpline is the EntityIdComponent::id of the closed spline a
// lake was drawn from, so the lake tool can find the body again and reshape it
// under the same id (WaterLake.h: reshape, which keeps what a brush added or took
// away). A body painted with the brush has none: "quellenlos". The two kinds share
// everything else, which is what makes them interoperable — a brush can extend a
// lake, an eraser can notch one, and a lake polygon can be drawn over painted
// water. The field stores the UUID, and Body::polygon, the outline the cells were
// last laid from (the baseline reshape measures the brush share against); nothing
// else about the spline. Prefab instantiation mints fresh entity ids, so a
// duplicated terrain + spline pair has to be re-linked by whoever duplicates it.
//
// IDS ARE STABLE. A body keeps its id for its lifetime, removing one never
// renumbers another, and an id is not handed out again until the counter has
// wrapped the whole uint16 range. Anything that remembers a body (a lake tool, a
// brush stroke) can hold the id across edits and undo.
//
// RESOLUTION. `res` cells per side, its own number (default 256, clamped 1..4096
// like weightRes), NOT the height-field resolution. The height field snaps to
// 2ⁿ+1 and resamples itself (TerrainSculpt::ensureHeights); water must not move
// when that happens, and since the grid lives in UV space it does not. The price:
// a consumer comparing water level against ground height samples the terrain at
// the cell it asks about (terrainHeightAt) instead of reading a vertex.
//
// CHUNKS. The terrain's chunk entities are rebuilt from heights, never saved; the
// water is saved with the terrain and a consumer that builds one surface per
// chunk asks cellRect / chunkCellRect for the cells of its chunk and anyWet to
// skip the empty ones. Edits set Field::dirty and the terrain-local XZ rectangle
// they touched (NOT TerrainComponent::regionDirty — a water edit must not
// regenerate terrain chunks) and bump Field::revision.
//
// SPACE. Everything public takes TERRAIN-LOCAL coordinates, [-sizeX/2, sizeX/2] ×
// [-sizeZ/2, sizeZ/2], like TerrainPaint. A caller with a world position subtracts
// the terrain entity's world position (HE::worldPositionOf), and a caller with a
// spline transforms the SAMPLES of its polyline, not the control points.
namespace HE::water
{
    inline constexpr uint32_t kDefaultRes = 256;
    inline constexpr uint32_t kMaxRes     = 4096;
    // Coverage at or above this counts as water for consumers that need a yes/no.
    inline constexpr uint8_t  kWet        = 128;
    inline constexpr uint16_t kNoBody     = 0;
    // How far above a body's level the ground may stand and still be under its
    // sheet (metres), see Field::shoreOvershoot.
    inline constexpr float    kDefaultShoreOvershoot = 0.05f;
    inline constexpr float    kMaxShoreOvershoot     = 10.0f;
    // Upper bound on Body::polygon. A spline polyline is a few hundred points; a
    // scene file claiming more is damaged or hostile.
    inline constexpr size_t   kMaxPolygonPoints      = 65536;

    // The ground a lake's own digs have moved, all of them together (WaterLake.cpp:
    // "Create Lake", "Dig Again" and every re-dig since), kept so a lake whose
    // outline or transform moves can lift its bed off the old spot before digging
    // a fresh one under the new outline (Thema 174 Schritt 14 for the transform,
    // Thema 188 Schritt 2 for a dragged point, see WaterLake.h). Saved with the
    // body (SceneSerializer, raw floats like sculptHeights), so a lake keeps
    // following after an undo, a save and load, or the end of Play; sanitize()
    // drops a patch that does not fit the height grid it claims.
    struct GroundPatch
    {
        uint32_t res = 0;          // tc.resolution at dig time; a different one now invalidates the patch
        int      x0 = 0, z0 = 0;   // vertex rect the dig actually changed, inclusive
        int      w  = 0, h  = 0;
        std::vector<float> delta; // w·h, row-major: height right after the dig minus right before it
        bool empty() const { return delta.empty(); }
    };
    // True when `p` can be applied to a height grid of res² vertices: measured on
    // that grid, its rect inside it, w·h deltas, every one a number. An empty patch
    // fits nothing (there is nothing to apply).
    bool patchFits(const GroundPatch& p, uint32_t res);

    // ── What the water does to a body in it (Thema 179 Schritt 2) ────────────────
    // Defaults, and the bounds a stored or edited value is held to.
    inline constexpr float kDefaultDensity     = 1000.0f;   // kg/m³, fresh water
    inline constexpr float kMinDensity         = 1.0f;
    inline constexpr float kMaxDensity         = 20000.0f;
    // Jolt's own advice for the two drag coefficients ("about 0.5" and "about 0.01"),
    // the angular one a little higher so a crate settles instead of rocking on.
    inline constexpr float kDefaultLinearDrag  = 0.5f;
    inline constexpr float kDefaultAngularDrag = 0.05f;
    inline constexpr float kMaxDrag            = 10.0f;
    inline constexpr float kMaxFlow            = 50.0f;     // m/s
    // A stream's depth over the ground (Body::streamDepth), and the bounds a stored one is held to.
    inline constexpr float kDefaultStreamDepth = 0.3f;
    inline constexpr float kMinStreamDepth     = 0.05f;
    inline constexpr float kMaxStreamDepth     = 5.0f;
    inline constexpr float kMaxSplash          = 4.0f;

    // The physics of ONE body of water, the settings a designer gives a lake or a
    // river. They live with the body (and are saved with it, only when they differ
    // from these defaults), not on a component of their own: the water has no entity
    // that is saved (WaterSurface keeps generated children), and "which water is this"
    // is exactly what a Body is. The waves a floating body rides are NOT here: they
    // are the material's (Physics/WaterWaves.h), one definition for what you see and
    // what carries the crate.
    struct BodyPhysics
    {
        // false: this water does nothing to bodies (no buoyancy, no drag, no flow). It
        // is still a lake to look at.
        bool      enabled     = true;
        // kg/m³ of the water. A body with more density than this sinks, one with less
        // floats, and the submerged share of a floating one is its density over this.
        float     density     = kDefaultDensity;
        // Jolt's drag coefficients (Body::ApplyBuoyancyImpulse): the linear one is
        // quadratic in the relative speed, the angular one proportional to the share
        // of the body under water.
        float     linearDrag  = kDefaultLinearDrag;
        float     angularDrag = kDefaultAngularDrag;
        // The current: terrain-local XZ (x → glm::vec2::x, z → ::y), m/s. A body is
        // dragged toward it through the same drag; there is no force beyond that.
        glm::vec2 flow{ 0.0f, 0.0f };
        // Strength of the rings a body makes entering this water (0 = none). Read by the
        // ripple step, stored here so the water's settings live in one place.
        float     splash      = 1.0f;

        bool operator==(const BodyPhysics& o) const
        {
            return enabled == o.enabled && density == o.density && linearDrag == o.linearDrag &&
                   angularDrag == o.angularDrag && flow == o.flow && splash == o.splash;
        }
        bool operator!=(const BodyPhysics& o) const { return !(*this == o); }
    };

    // The same settings held to their bounds: a value that is not a number becomes
    // the default, the others are clamped (density 1..20000, drags 0..10, flow
    // ±50 m/s per axis, splash 0..4).
    BodyPhysics clampPhysics(const BodyPhysics& p);

    // ── What this body looks like from BELOW the surface (Thema 185 Schritt 2) ──
    // The post-processing stage reads this when RenderWorld::underwaterCamera says
    // the camera sits in this body — color and visibility while submerged, not the
    // surface material's own look DOWN into the water (Water.hasset's ShallowColor /
    // DeepColor / Turbidity, which never reads scene depth and stays this task's
    // sibling, not its source). The defaults match that material's today, so a lake
    // that never touches this panel still looks continuous crossing the waterline.
    inline constexpr float kDefaultUnderwaterDensity = 0.45f;   // 1/m, Beer-Lambert absorption
    inline constexpr float kMaxUnderwaterDensity     = 5.0f;
    inline constexpr float kDefaultUnderwaterFalloff = 1.0f;    // depth-curve exponent, 1 = plain exponential
    inline constexpr float kMinUnderwaterFalloff     = 0.1f;
    inline constexpr float kMaxUnderwaterFalloff     = 8.0f;

    struct UnderwaterFogParams
    {
        // Tint just under the surface, and the long-submerged tint it ramps toward
        // with the camera's own depth (RenderWorld::underwaterCamera.signedDepth) —
        // never a per-pixel scene distance, so a camera hovering at a fixed depth
        // sees a fixed color no matter what it looks at.
        glm::vec3 shallowColor { 0.045f, 0.20f, 0.22f };
        glm::vec3 deepColor    { 0.004f, 0.028f, 0.052f };
        // Per-metre absorption along the VIEW RAY's segment inside this body (the
        // post pass's own Beer-Lambert fog: 1 - exp(-density * segmentLength)).
        // The same number also drives how fast the tint above ramps shallow→deep —
        // one murkiness, two symptoms, instead of a second knob to keep in sync.
        float density = kDefaultUnderwaterDensity;
        // Exponent reshaping that shallow→deep ramp (>1 lingers near shallowColor
        // before darkening, <1 reaches deepColor sooner). Does not touch the fog.
        float falloff = kDefaultUnderwaterFalloff;

        bool operator==(const UnderwaterFogParams& o) const
        {
            return shallowColor == o.shallowColor && deepColor == o.deepColor &&
                   density == o.density && falloff == o.falloff;
        }
        bool operator!=(const UnderwaterFogParams& o) const { return !(*this == o); }
    };

    // Held to its bounds like clampPhysics: a non-finite colour channel or scalar
    // becomes the default, density clamped 0..kMaxUnderwaterDensity, falloff clamped
    // kMinUnderwaterFalloff..kMaxUnderwaterFalloff. A colour with any non-finite
    // channel falls back to the default colour whole (a half-finite tint reads as
    // intent lost, not as "clamp the channels that still make sense").
    UnderwaterFogParams clampUnderwaterFog(const UnderwaterFogParams& p);

    // ── Light the surface refracts down onto what lies below (Thema 185 Schritt 3) ──
    // The caustic pass (a sibling of the fog pass, run just before it) paints the
    // moving net of bright lines a wavy surface throws on the floor: per pixel it
    // follows the sun's ray from the geometry up to the flat surface plane, bends
    // it by the slope of the engine water's own waves there (Physics/WaterWaves.h —
    // the numbers the surface material and the physics already share, so the net
    // moves with the swell you see from above) plus a fine chop of its own, which
    // is where the net's thin lines come from. Strongest in the shallows, fading out
    // with depth (Thema 205 Schritt 2). A lake that never touches this panel gets a
    // clear net once the camera dives, and 0 intensity turns the pass off entirely
    // (zero cost, no draw).
    inline constexpr float kDefaultCausticsIntensity = 0.55f;
    inline constexpr float kMaxCausticsIntensity     = 4.0f;
    inline constexpr float kDefaultCausticsScale     = 1.0f;    // 1 = the water material's own wavelengths
    inline constexpr float kMinCausticsScale         = 0.1f;
    inline constexpr float kMaxCausticsScale         = 8.0f;
    inline constexpr float kDefaultCausticsSpeed     = 1.0f;    // 1 = the surface's own wave clock
    inline constexpr float kMaxCausticsSpeed         = 4.0f;
    inline constexpr float kDefaultCausticsDepth     = 10.0f;   // m below the surface where it has faded out (Thema 205)
    inline constexpr float kMinCausticsDepth         = 0.5f;
    inline constexpr float kMaxCausticsDepth         = 200.0f;

    struct UnderwaterCausticsParams
    {
        // Brightness of the net (0 = off). Multiplies the sun's colour, so the net is
        // as bright as the sun the scene already has — and gone at night.
        float intensity = kDefaultCausticsIntensity;
        // Size of the net's cells relative to the water material's waves: 2 = twice
        // as fine, 0.5 = twice as wide. Scales the wave phases the pass reads too.
        float scale = kDefaultCausticsScale;
        // Animation speed relative to the surface's wave clock.
        float speed = kDefaultCausticsSpeed;
        // Depth below the surface at which the net is gone. Full strength in the
        // shallows, eased out (smoothstep) over this depth with its lines growing
        // wider and dimmer; pixels deeper than this are not shaded at all. Until
        // Thema 205 this was the 1/e depth of an exponential fade (default 14 m).
        float depth = kDefaultCausticsDepth;

        bool operator==(const UnderwaterCausticsParams& o) const
        {
            return intensity == o.intensity && scale == o.scale && speed == o.speed &&
                   depth == o.depth;
        }
        bool operator!=(const UnderwaterCausticsParams& o) const { return !(*this == o); }
    };

    // Held to its bounds like clampUnderwaterFog: a non-finite value becomes the
    // default, each knob clamped to its kMin..kMax above (intensity and speed 0..max).
    UnderwaterCausticsParams clampUnderwaterCaustics(const UnderwaterCausticsParams& p);

    // How the tessellated surface of ONE body behaves (Physics/WaterWaves.h, the material's
    // "TessWaves" knob): a river wants a fraction of the swell, an open sea the whole of it, and
    // every body fades the waves out toward its coast. Only read while the landscape's
    // Field::tessellation is on.
    struct TessellationParams
    {
        float height     = kDefaultTessHeight;   // x the trains' own amplitude
        float shoreWidth = kDefaultTessShore;    // metres of water over which the waves grow in from the shore

        bool operator==(const TessellationParams& o) const { return height == o.height && shoreWidth == o.shoreWidth; }
        bool operator!=(const TessellationParams& o) const { return !(*this == o); }
    };
    // Held to 0..kMaxTessHeight and kMinTessShore..kMaxTessShore; a non-finite value is the default.
    TessellationParams clampTessellation(const TessellationParams& p);

    // The bed the water brush digs under a body (Thema 206 Schritt 9): its depth
    // follows the distance from the shore, not the brush. The bed sinks by `slope`
    // metres per metre walked in from the shoreline until it is `maxDepth` below
    // the surface, and stays there; `roughness` is a share of the depth that a
    // fixed noise adds or takes away, so the shoreline itself stays clean.
    // Saved with the body only while `enabled`; part of sameContent and Delta.
    inline constexpr float kMaxBedDepth     = 200.0f;
    inline constexpr float kMinBedSlope     = 0.01f;
    inline constexpr float kMaxBedSlope     = 2.0f;
    inline constexpr float kDefaultBedSlope = 0.25f;
    struct BrushBedParams
    {
        bool  enabled   = false;
        float maxDepth  = 1.0f;                 // m below the body's level
        float slope     = kDefaultBedSlope;     // m of depth per m from the shore
        float roughness = 0.0f;                 // 0..1, share of the depth
        // The distance from the shore at which the bed reaches maxDepth.
        float fullDepthDistance() const { return slope > 0.0f ? maxDepth / slope : 0.0f; }
        bool operator==(const BrushBedParams& o) const
        {
            return enabled == o.enabled && maxDepth == o.maxDepth && slope == o.slope && roughness == o.roughness;
        }
        bool operator!=(const BrushBedParams& o) const { return !(*this == o); }
    };
    // Held to its bounds; a non-finite value becomes the default.
    BrushBedParams clampBrushBed(const BrushBedParams& p);

    struct Body
    {
        uint16_t id    = kNoBody;
        float    level = 0.0f;    // terrain-local Y of the surface
        HE::UUID sourceSpline{};  // closed spline a lake came from; zero = brush
        // What the water does to a body in it. Saved with the body when it differs
        // from the defaults, part of sameContent and of Delta.
        BodyPhysics physics{};
        // Policy for physics.flow (Thema 232): true = the water brush derives the
        // current from the ground's slope under this body's wet cells when a stroke
        // ends and writes it into physics.flow; false (default) = physics.flow is the
        // user's own number and the brush never touches it. Saved only when true, part
        // of sameContent and of Delta; an older file has no key and loads as false.
        bool flowAuto = false;
        // A STREAM (Thema 232, redone): the water of a stroke painted down a slope. Its surface is not
        // the flat plane at `level` but the ground itself lifted by `streamDepth`: a smooth skin that
        // runs down the hill with the terrain, so a slope needs no steps. `level` is then only the
        // reference the sheet's entity stands at (the stroke's first level). The height anywhere is
        // streamSurfaceAt (WaterMesh.h); its current is the ground's downhill direction at that point
        // (streamFlowAt). Saved only when true; it moves the sheet, so it is part of bodyEq.
        bool  stream = false;
        float streamDepth = 0.3f;   // m of water over the ground (kMinStreamDepth..kMaxStreamDepth)
        // What this body looks like from below its surface (Thema 185 Schritt 2).
        // Same save/compare rule as physics: only when it differs from the defaults.
        UnderwaterFogParams underwaterFog{};
        // The refracted-light net from below (Thema 185 Schritt 3); same rule.
        UnderwaterCausticsParams underwaterCaustics{};
        // The tessellated surface's strength and coast fade (only with Field::tessellation).
        TessellationParams tessellation{};
        // The bed the water brush last dug under this body (see BrushBedParams).
        BrushBedParams brushBed{};
        // What the brush's digs moved, summed over every dab (height after minus
        // height before, so lowered ground is negative): the way back for the eraser's
        // "Close Bed". Saved with the bed; sanitize drops one that does not fit.
        GroundPatch brushPatch;
        // The outline the lake's cells were last laid from (terrain-local XZ, the
        // polygon of the spline, no closing duplicate). Empty for brush water and
        // for a lake whose spline never reached the field. It is the baseline the
        // brush share is measured against when the lake is reshaped (WaterLake.h):
        // "what the brush added or took away" is whatever the cells say that this
        // outline does not. Saved with the body.
        std::vector<glm::vec2> polygon;
        // Runtime, never serialised, never compared: the fingerprint of the spline
        // (points, closed flag, both world matrices) the field was last brought in
        // line with. 0 = not looked at yet, so the first frame after a load or an
        // undo only records it and reshapes nothing.
        uint64_t syncKey = 0;
        // The lake's own bed (Thema 174 Schritt 14, Thema 188 Schritt 2): `digsBed`
        // is set by a lake dig ("Create Lake" with Dig, "Dig Again") and means the
        // ground follows the outline from then on — lifted by `groundPatch`, dug
        // again with `dugDepth` / `dugBank` under the new outline. The flag, not the
        // patch, says so: a re-dig that happens to move nothing (the outline over
        // ground already below the bed, or off the terrain for a frame) leaves an
        // empty patch and must not end the following. All four are saved with the
        // body; none is part of sameContent (they describe the ground, not the
        // water). Cleared by detach.
        // What moves the bed is the OUTLINE in the landscape's space changing — a
        // dragged point, the spline entity moved, the landscape slid under it —
        // never which of those did it, so there is no transform key any more.
        bool        digsBed = false;
        GroundPatch groundPatch;
        float       dugDepth = 0.0f, dugBank = 0.0f;
        bool     fromSpline() const { return sourceSpline != HE::UUID{}; }
    };

    // A number no other Field of the process has: new with every Field that is made, copied or assigned to. What a cache
    // of things derived from a field keys it by (streamPoolOf). An address does not do: a landscape built where another
    // one stood gets its address, its height buffer's and the same `revision`.
    uint64_t nextFieldIdentity();
    struct FieldIdentity
    {
        uint64_t value = nextFieldIdentity();
        FieldIdentity() = default;
        FieldIdentity(const FieldIdentity&) {}
        FieldIdentity& operator=(const FieldIdentity&) { value = nextFieldIdentity(); return *this; }
    };

    struct Field
    {
        uint32_t res = kDefaultRes;
        // res² each, or both empty (nothing painted yet). cov == 0 ⇔ owner == 0.
        std::vector<uint8_t>  coverage;
        std::vector<uint16_t> owner;
        std::vector<Body>     bodies;          // creation order
        uint16_t              nextBodyId = 1;  // next id to try; see createBody

        // ── Shore clipping (Thema 174 Schritt 5) ─────────────────────────────
        // The surface mesh stops where the ground comes up through the water: a
        // body's sheet only exists where the terrain stands below its level (plus
        // the overshoot) AND the field says "water". It is one setting for the
        // whole landscape and it holds for brushed and lake water alike, because
        // the clip sits in the mesh builder, not in the cells: the cells are the
        // intent (what the user painted or drew), the sheet is what is left of it
        // after the ground has had its say. A hill that is sculpted into a lake
        // later therefore takes the water off its top without touching the field,
        // and digging it away brings the water back.
        //   clipToGround    false = the sheet is the footprint of the cells at
        //                   the body's level, over rising ground too.
        //   shoreOvershoot  metres of ground ABOVE the level that still count as
        //                   under the water. A little margin keeps the sheet's rim
        //                   under the terrain's own surface instead of a hair
        //                   short of it (the terrain mesh is not the height field
        //                   between its vertices once LODs decimate it), so no
        //                   dry-looking line separates the water from the bank.
        //                   Vertical, so on a gentle bank it moves the rim
        //                   further than on a steep one. 0 = exactly where the
        //                   level meets the ground.
        bool  clipToGround   = true;
        float shoreOvershoot = kDefaultShoreOvershoot;
        // The water's waves as real geometry: the engine water material with its
        // "Tessellation" switch on (GPU tessellation displaces the surface along its
        // normal by the swell). A landscape-wide setting like the shore clipping; off by
        // default (it costs GPU time, and Metal draws the surface flat either way).
        bool  tessellation   = false;
        // The material every water sheet of this landscape is drawn with: an ordinary material
        // asset, the engine's Water by default. The surface pass makes its Static Switch
        // variants from it (Tessellation, Flow, Stream — WaterSurface.cpp); a material without
        // those switches draws as it is everywhere. It reads the sheet through the Water
        // Surface material node.
        HE::UUID material = HE::kEngineWaterMaterialId;
        // The particle graphs of a fall's spray (WaterSpray.h: the lip's curtain, the drops at
        // the foot, the mist over it): ordinary particle assets, the engine's by default. The
        // surface pass places one emitter of each and tunes it per fall (ParticleEmitterModifiers);
        // null = none of that kind.
        HE::UUID fallCurtain = HE::kEngineWaterCurtainParticlesId;
        HE::UUID fallDrops   = HE::kEngineWaterDropsParticlesId;
        HE::UUID fallMist    = HE::kEngineWaterMistParticlesId;

        // ── Runtime, never serialised ────────────────────────────────────────
        // An edit that changed cells sets `dirty`, widens the terrain-local XZ
        // rectangle it touched and bumps `revision`. The water surface clears
        // `dirty` once it has rebuilt; `revision` is for caches that would
        // rather compare numbers than watch a flag. A loaded field starts dirty
        // over the whole terrain (the surface is rebuilt, never saved).
        bool     dirty = false;
        // Ticks until WaterSurface tries to load a missing water material again.
        uint32_t materialWait = 0;
        float    dirtyMinX = 0.0f, dirtyMinZ = 0.0f, dirtyMaxX = 0.0f, dirtyMaxZ = 0.0f;
        uint64_t revision = 0;
        // Which field this is, for caches: `revision` alone counts the same in two fields edited the same way.
        FieldIdentity identity;

        bool allocated() const
        {
            const size_t n = static_cast<size_t>(res) * res;
            return n > 0 && coverage.size() == n && owner.size() == n;
        }
        // Nothing to save: no body, no grid, the default resolution.
        bool pristine() const
        {
            return bodies.empty() && coverage.empty() && owner.empty() && res == kDefaultRes &&
                   clipToGround && shoreOvershoot == kDefaultShoreOvershoot && !tessellation &&
                   material == HE::kEngineWaterMaterialId && fallCurtain == HE::kEngineWaterCurtainParticlesId &&
                   fallDrops == HE::kEngineWaterDropsParticlesId && fallMist == HE::kEngineWaterMistParticlesId;
        }

        const Body* findBody(uint16_t id) const;
        Body*       findBody(uint16_t id);
        // The lake drawn from `spline`, or null.
        const Body* findBySource(const HE::UUID& spline) const;

        // A new, empty body. Returns its id, or kNoBody when all 65535 ids are
        // taken. The id counter only moves forward, so a body removed a moment
        // ago does not come back under a new meaning.
        uint16_t createBody(float level, const HE::UUID& sourceSpline = {});

        // Cells with coverage >= kWet owned by `id` (any owner for kNoBody).
        uint32_t wetCells(uint16_t id = kNoBody) const;
    };

    // Same bodies (ids, levels, sources, counter), same cells and same shore
    // clipping settings. An unallocated
    // grid equals an allocated all-zero one of the same resolution; the runtime
    // dirty state is ignored.
    bool sameContent(const Field& a, const Field& b);

    // ── Editing ──────────────────────────────────────────────────────────────
    struct Result
    {
        bool     ok      = false;  // false = the arguments could not be applied
        uint32_t changed = 0;      // cells whose coverage or owner actually moved
    };

    // Allocate the grid (all dry) at tc.water.res, clamped to 1..kMaxRes. No-op
    // when a correctly sized grid exists; a wrongly sized one is dropped. False
    // for a terrain with no area.
    bool ensureGrid(TerrainComponent& tc);

    // Change the resolution, keeping the shape: nearest-cell resample of both
    // rasters, so a body never appears or vanishes by resampling alone (except
    // where the new grid is too coarse to hold a sliver). Clamped like ensureGrid.
    void setResolution(TerrainComponent& tc, uint32_t res);

    // Water gone: grid, bodies and counter back to the default.
    void clearAll(TerrainComponent& tc);

    // Dry up every cell of `id` and keep the body, so the lake tool can reshape it
    // (clearBody, then addPolygon) under the same id and source.
    Result clearBody(TerrainComponent& tc, uint16_t id);

    // Dry up every cell of `id` and forget the body.
    Result removeBody(TerrainComponent& tc, uint16_t id);

    // Move a body's surface. The cells do not change, so the dirty rectangle is
    // the whole terrain. False for an unknown body or a non-finite level.
    bool setLevel(TerrainComponent& tc, uint16_t id, float level);

    // What the water of body `id` does to a body in it (BodyPhysics), held to its
    // bounds (clampPhysics). The surface does not change, so nothing is rebuilt:
    // this bumps Field::revision (the physics reads it to notice) and sets neither
    // `dirty` nor the rectangle, and never touches TerrainComponent::dirty. False
    // for an unknown body.
    bool setPhysics(TerrainComponent& tc, uint16_t id, const BodyPhysics& physics);
    // Body::flowAuto: whether the brush may derive physics.flow from the ground
    // (see the field). False when there is no such body.
    bool setFlowAuto(TerrainComponent& tc, uint16_t id, bool on);
    // Make body `id` a stream of `depth` metres over the ground, or an ordinary flat body again.
    // The sheet changes shape, so the body's cells are marked dirty. False for an unknown body.
    bool setStream(TerrainComponent& tc, uint16_t id, bool on, float depth = kDefaultStreamDepth);

    // What this body looks like from below its surface (UnderwaterFogParams), held to
    // its bounds (clampUnderwaterFog). Same non-effect on the sheet as setPhysics:
    // bumps Field::revision, touches neither `dirty` nor the rectangle nor
    // TerrainComponent::dirty. False for an unknown body.
    bool setUnderwaterFog(TerrainComponent& tc, uint16_t id, const UnderwaterFogParams& fog);

    // The refracted-light net from below (UnderwaterCausticsParams), held to its
    // bounds (clampUnderwaterCaustics). Same non-effect on the sheet as
    // setUnderwaterFog. False for an unknown body.
    bool setUnderwaterCaustics(TerrainComponent& tc, uint16_t id, const UnderwaterCausticsParams& c);
    // The body's tessellation numbers (TessellationParams), held to their bounds. False for an unknown body.
    bool setTessellation(TerrainComponent& tc, uint16_t id, const TessellationParams& t);

    // The brush's bed settings of a body, held to their bounds (clampBrushBed).
    // Moves no sheet (the ground is the brush's to dig, not this call's), so like the
    // settings above it only bumps Field::revision. False for an unknown body.
    bool setBrushBed(TerrainComponent& tc, uint16_t id, const BrushBedParams& bed);

    // Shore clipping on or off and its overshoot (Field::clipToGround,
    // shoreOvershoot), every surface of the landscape rebuilt. The overshoot is
    // clamped to 0..kMaxShoreOvershoot; a non-finite one keeps the old value.
    // Writing the two members directly also works for a surface that exists, but
    // not for a body whose sheet is clipped away completely (it has no entity to
    // notice): this is the call that always reaches it.
    void setShoreClip(TerrainComponent& tc, bool clipToGround, float shoreOvershoot);

    // The GROUND moved: heights were sculpted, generated or the landscape
    // rebuilt. A clipped sheet follows the ground, so the rectangle (terrain-
    // local, `whole` = everything) is marked dirty for the water surface, grown
    // by one terrain cell because the ground is bilinear between its vertices.
    // Does nothing when there is no water or no clipping. Called by TerrainSystem
    // where it regenerates chunks; never sets TerrainComponent::dirty or
    // regionDirty (that direction would loop).
    void noteGroundChanged(TerrainComponent& tc, bool whole,
                           float minX = 0.0f, float minZ = 0.0f, float maxX = 0.0f, float maxZ = 0.0f);

    // For editors of the cells that live in another file (WaterLake.cpp): widen the
    // dirty rectangle by the cell rectangle [x0, x1] × [z0, z1] (inclusive, clamped
    // to the grid) and bump the revision. Nothing when the rectangle is empty or the
    // terrain has no area.
    void markCellsDirty(TerrainComponent& tc, int x0, int z0, int x1, int z1);

    // Forget bodies that own no cell and have no source: what a brush leaves
    // behind when its water is wiped out. A lake keeps its body — its spline can
    // bring the water back. Returns how many were removed.
    uint32_t pruneEmptyBodies(TerrainComponent& tc);

    // ── Circle with falloff ──────────────────────────────────────────────────
    // The weight of a cell is 1 inside `radius` and falls linearly to 0 across
    // `falloff` outside it (TerrainPaint's), measured to the cell CENTRE;
    // a = clamp(strength · weight, 0, 1).
    //
    // addCircle moves coverage toward 255 by a: cov += (255 − cov) · a, rounded.
    // At strength 1 a cell inside the radius is fully wet at once, one in the
    // falloff gets round(255·a) from dry. It paints `body`'s water and takes
    // over only cells that are DRY; a cell another body already owns keeps its
    // owner and just gets wetter. A brush extends what is there, it never
    // steals. False for an unknown body, a terrain with no area, a zero
    // radius + falloff or a non-finite argument.
    //
    // removeCircle lowers coverage by round(255 · a) and clears the owner at 0.
    // The inverse of addCircle: the same circle at the same strength undoes an
    // add onto dry ground byte for byte. `onlyBody` (not kNoBody) restricts it to
    // that body's cells. Bodies left empty and without a source are pruned.
    Result addCircle(TerrainComponent& tc, uint16_t body, float x, float z,
                     float radius, float falloff, float strength = 1.0f);
    Result removeCircle(TerrainComponent& tc, float x, float z,
                        float radius, float falloff, float strength = 1.0f,
                        uint16_t onlyBody = kNoBody);

    // ── Polygon ──────────────────────────────────────────────────────────────
    // A polygon in terrain-local XZ (x → glm::vec2::x, z → ::y). NO duplicate
    // closing vertex: the polyline of a closed spline ends where it began
    // (Curve::polyline), and polygonFromPolyline drops that last point. Even-odd
    // fill, so any winding and concave shapes work, and a self-crossing outline
    // leaves its overlap dry. Fewer than three vertices, a non-finite one, or no
    // area give an empty result; the part outside the terrain is clipped.
    //
    // Edges are anti-aliased: a cell on the boundary gets the share of it the
    // polygon covers (exact across, eight samples along).
    struct Raster
    {
        int x0 = 0, z0 = 0, w = 0, h = 0;   // cell rectangle, in cells
        std::vector<uint8_t> coverage;      // w·h, row-major; empty = nothing
        bool empty() const { return coverage.empty(); }
    };
    Raster rasterizePolygon(const std::vector<glm::vec2>& polygon,
                            float sizeX, float sizeZ, uint32_t res);

    // The lake: every cell the polygon covers becomes `body`'s, coverage rising
    // to the polygon's (max with what was there). The polygon is authoritative,
    // unlike a brush: a cell it covers at kWet or more is taken from whatever
    // body had it; a shore cell it only grazes is left to its owner.
    // False for an unknown body or an empty polygon.
    Result addPolygon(TerrainComponent& tc, uint16_t body, const std::vector<glm::vec2>& polygon);

    // Water out of the polygon: coverage × (1 − polygon coverage), the owner
    // cleared at 0. `onlyBody` as in removeCircle.
    Result removePolygon(TerrainComponent& tc, const std::vector<glm::vec2>& polygon,
                         uint16_t onlyBody = kNoBody);

    // The polygon a closed polyline encloses: the points projected onto XZ after
    // `toTerrainLocal`, and the closing duplicate (last == first) dropped. The
    // transform is the caller's: spline-local → world → terrain-local.
    std::vector<glm::vec2> polygonFromPolyline(const std::vector<glm::vec3>& polyline,
                                               const glm::mat4& toTerrainLocal = glm::mat4(1.0f));

    // ── Reading ──────────────────────────────────────────────────────────────
    // Coverage 0..1 at (x, z), bilinear between cell centres. 0 off the terrain
    // or without a grid.
    float coverageAt(const TerrainComponent& tc, float x, float z);

    // The body whose water the point is in (nearest cell, coverage >= kWet), or
    // kNoBody.
    uint16_t bodyAt(const TerrainComponent& tc, float x, float z);

    // Surface height at (x, z); false when the point is dry.
    bool levelAt(const TerrainComponent& tc, float x, float z, float& level);

    // Cells in a rectangle, inclusive both ends, clamped to the grid.
    struct CellRect
    {
        int x0 = 0, z0 = 0, x1 = -1, z1 = -1;
        bool valid() const { return x1 >= x0 && z1 >= z0; }
    };
    // The cells a terrain-local rectangle touches. Invalid when it misses the
    // grid or the field has none.
    CellRect cellRect(const TerrainComponent& tc, float minX, float minZ, float maxX, float maxZ);
    // The cells of chunk (cx, cz) in a grid of chunksPerSide² chunks, each
    // covering 1/chunksPerSide of the terrain per axis (the TerrainChunkComponent
    // layout). Cells on a chunk border belong to the chunk their centre is in.
    CellRect chunkCellRect(const TerrainComponent& tc, uint32_t chunksPerSide, uint32_t cx, uint32_t cz);
    // Any cell in the rectangle with coverage > 0 (or >= kWet with wetOnly).
    bool anyWater(const TerrainComponent& tc, const CellRect& rect, bool wetOnly = false);
    // Centre of a cell, terrain-local XZ, and its size.
    glm::vec2 cellCenter(const TerrainComponent& tc, int cx, int cz);
    glm::vec2 cellSize(const TerrainComponent& tc);

    // ── Undo ─────────────────────────────────────────────────────────────────
    // The editor's undo is a whole-world snapshot (EditorUndo), and the water is
    // part of that snapshot through the scene serializer, so Ctrl+Z needs nothing
    // from this section. A Delta is the sparse form for a caller that wants "what
    // did this stroke change" without keeping the world: only the cells that
    // moved (with both values) and the body lists.
    struct CellChange
    {
        uint32_t index = 0;                       // z·res + x
        uint16_t ownerBefore = 0, ownerAfter = 0;
        uint8_t  covBefore = 0,   covAfter = 0;
    };
    struct Delta
    {
        uint32_t res = 0;
        std::vector<CellChange> cells;
        std::vector<Body> bodiesBefore, bodiesAfter;
        uint16_t nextIdBefore = 1, nextIdAfter = 1;
        // Same bodies, same id counter before and after.
        bool sameBodies() const;
        bool empty() const { return cells.empty() && sameBodies(); }
    };
    // before → after. False (out untouched) when the resolutions differ: a
    // resample moves every cell and is not a stroke, keep a snapshot for it.
    bool makeDelta(const Field& before, const Field& after, Delta& out);
    // Replay / take back, marking the cells (or, when a body changed, the whole
    // terrain) dirty. False (nothing touched) when the resolution differs or a
    // cell index lies outside the grid.
    bool applyDelta(TerrainComponent& tc, const Delta& d);
    bool revertDelta(TerrainComponent& tc, const Delta& d);

    // ── Persistence (SceneSerializer) ────────────────────────────────────────
    // The cells as a run-length stream: per run a varint count, the owner as 2
    // bytes little-endian, the coverage byte. A mostly dry grid is a handful of
    // bytes, a lake interior a single run. Empty when no cell is wet.
    std::vector<uint8_t> encodeCells(const Field& f);
    // The inverse, into `f` at its current `res`. False (cells left empty) for a
    // stream that is truncated, overruns the grid or does not fill it exactly.
    bool decodeCells(Field& f, const uint8_t* data, size_t size);
    // Make a freshly loaded field safe: resolution clamped, a mis-sized grid
    // dropped, bodies with id 0 / a duplicate id / a non-finite level removed,
    // cells owned by an unknown body dried, cov == 0 ⇔ owner == 0 restored, the
    // id counter moved past every id, and the field marked dirty over `tc`'s
    // whole area. Never leaves a state later code can index out of bounds with.
    void sanitize(TerrainComponent& tc);
}
