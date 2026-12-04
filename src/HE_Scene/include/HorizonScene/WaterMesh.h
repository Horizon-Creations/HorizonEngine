#pragma once
#include <ContentManager/Assets.h>
#include <HorizonScene/WaterField.h>
#include <Physics/WaterWaves.h>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

struct TerrainComponent;

// ─── The water surface as geometry ───────────────────────────────────────────
// Pure CPU, no ContentManager, no renderer, no entity: a TerrainComponent on the
// stack in, a StaticMeshAsset out, which is what lets a test ask "is the area of
// the mesh the area of the lake" without a window. WaterSurface.h is the part that
// puts the result into a world.
//
// FROM THE FIELD TO A MESH, in four steps (all per BODY: a body is one surface at
// one level, and its mesh is one draw):
//
//   1. LATTICE.  The field stores coverage per CELL; a contour wants values at the
//      CORNERS between cells. buildLattice averages the four cells around each
//      corner (a cell outside the terrain counts as its nearest edge cell, so water
//      reaches the terrain's border) and keeps only the body's own coverage. For an
//      edge that runs along the grid this puts the contour exactly where the
//      polygon's edge was: a cell half covered by an axis-aligned edge yields a
//      crossing in the middle of that cell.
//   2. CONTOURS. Marching squares at kContourIso over the lattice, with the crossing placed
//      by linear interpolation along each lattice edge. Every crossing belongs to
//      exactly one lattice edge, so the segments of neighbouring cells meet bit for
//      bit and every contour closes. Direction is fixed: water on the left, so an
//      outer boundary runs counter-clockwise (positive signedArea, XZ with x right
//      and z up) and the boundary of an island, a hole, clockwise. Ambiguous cells
//      (two opposite corners wet) are decided by the mean of the four corners.
//   3. POLYGONS. Each hole goes to the smallest outer boundary that contains it.
//   4. TRIANGLES. Ear clipping with hole bridging (`triangulate`), so a concave
//      shore, an island and two separate bays need nothing special. The mesh
//      therefore has about one triangle per contour vertex, not one per cell.
//
// SHORE CLIPPING (Thema 174 Schritt 5). With `clipToGround` the sheet exists only
// where the terrain stands below the body's level. The seam is step 1: next to the
// coverage the lattice carries a second array `g`, the depth of the water above the
// ground at each corner (level + overshoot − ground height, metres; ≥ 0 = the ground
// is under the sheet), and step 2 cuts BOTH: a corner is inside when its coverage is
// at the iso value AND its depth is not negative. Where an edge of the lattice runs
// from inside to outside the crossing sits at whichever of the two limits is met
// first, each placed by linear interpolation — on a planar bank the contour is
// exactly where the water meets the ground, on a curved one it is the chord across
// the lattice cell (the shore is only as fine as the water grid: a larger landscape
// wants a higher Field::res). Steps 3 and
// 4 do not know about the ground at all: a bank, an island the ground raises out of
// a lake and a pool in a hollow are contours, outer boundaries and holes, like any
// other. The same cells give the same sheet whether a brush or a lake tool drew them.
//
// SPACE. Contours are terrain-local XZ like every public WaterField function, in
// double so a long straight shore stays collinear to the last bit. The mesh is in
// the space of the entity that carries it: vertices relative to `SurfaceMesh::center`
// (the middle of the body's box), y = 0, so the entity sits at (center.x, level,
// center.y) under the terrain.
namespace HE::water
{
    // The coverage at which the shore runs: exactly half. A straight edge that lies
    // on the grid gives corner values of exactly 127.5, so the contour then passes
    // through them and the polygon's edge is where it was drawn (kWet, 128, is the
    // "is this CELL water" cut and a different question).
    inline constexpr double kContourIso = 127.5;

    // The ground's say in the sheet (`Lattice::g`), per body.
    struct ShoreClip
    {
        bool  enabled  = false;
        float level    = 0.0f;                      // the body's level
        float overshoot = kDefaultShoreOvershoot;   // metres of ground above it that still count as under water
        // A stream (Body::stream, > 0 = its depth in m): the sheet is the ground lifted by that much, so the
        // ground never clips it (`enabled` and `level` are not read) and the lattice's `g` only carries how
        // deep the water looks at the corner, for the soft edge (kStreamVisualDepth).
        float streamDepth = 0.0f;
        // JOINING (Thema 232): the body this lattice is for (0 = none, the plain footprint). A body reaches ONE cell into
        // the water of a neighbour it is to be joined with, so the two soft shores cross-fade instead of leaving a
        // seam between them (each sheet thins out at its own border): a stream into a lake or another stream, two flat
        // bodies of one level (kJoinLevelTolerance). Exactly one of a pair reaches (see joinReaches), so the strip is
        // one sheet that fades out while the neighbour's fades in.
        uint16_t joinBody = 0;
    };
    // Two flat bodies are one water, to be joined, when their levels differ by no more than this (m).
    inline constexpr float kJoinLevelTolerance = 0.05f;
    // Whether `me` reaches into `other`'s cells: a stream reaches into a flat body, never the other way round; of
    // two streams, or of two flat bodies of one level (kJoinLevelTolerance), the lower id reaches.
    bool joinReaches(const Body& me, const Body& other);

    // FLAT NEIGHBOURS AT ONE LEVEL ARE ONE SHEET. Two bodies the brush painted separately, side by side at the
    // same level (kJoinLevelTolerance), are one water to look at: drawn as two sheets they would each thin out at
    // the border they share and leave a seam, drawn overlapping they would double. So the lowest id of such a
    // group draws ALL of it as one mesh (buildLattice for the group's bodies) and the others draw nothing.
    // Streams are never grouped (they lie on the ground and join the water they run into, see ShoreClip::joinBody).
    // Returns, for every body that is NOT the lead of its group, its lead's id; bodies that stand alone or lead
    // a group are absent. Bodies touch when a wet cell of one has a wet cell of the other next to it.
    std::unordered_map<uint16_t, uint16_t> flatGroupLeads(const TerrainComponent& tc);

    // ── Streams (Body::stream) ───────────────────────────────────────────────────
    // A stream is what the water brush paints down a slope: one smooth sheet that runs down the hill
    // WITH the ground, `streamDepth` metres over it and thinning to nothing at its edge, no steps and no
    // falls. The ground is read per vertex (terrainHeightAt), so the sheet follows a sculpt; between two
    // vertices it is a straight line, which is why the mesh is cut down to the terrain's own grid size
    // (buildSurface). The current is read at every point, not one number per body, and runs along the
    // stream's own line, down it (streamLineSlopeAt): a stream that meanders runs along its own bends.
    //
    // The slope at which water starts to run, and where it runs at full speed: Physics/WaterWaves.h
    // kStreamStillSlope .. kStreamFallSlope (candidates from docs/water-flow-2026-11-09.md section 5, kept
    // by the eye on the hill witness), at most kStreamMaxSpeed; between them a smoothstep.
    // The water sits this far over the ground at its edge, so the film never z-fights the terrain.
    inline constexpr float kStreamLift       = 0.02f;
    // How deep the material is told the water is in the middle of a stream (m, the soft shore reads it
    // as e): a stream is a few decimetres of water over the ground, but a few decimetres of the shore's
    // own ramp would draw it as a film nobody sees. The look, not the geometry.
    inline constexpr float kStreamVisualDepth = 1.4f;
    // The current and the lean of a stream are read off the ground over this many metres (the central
    // difference's half width): wider than the channel's banks, so the cross slope of the channel cancels and
    // the water runs ALONG the channel, not into it.
    inline constexpr float kStreamGradientStep = 2.5f;
    // Where a stream reaches into a neighbour's first cell (ShoreClip::joinBody), it lies this far under that
    // neighbour's own surface there (its level if flat, streamSurfaceAt if the neighbour is a stream too), so the
    // two sheets never draw over one another, whatever either one's own depth is.
    inline constexpr float kStreamJoinSink = 0.03f;

    // A key of every body's id, kind and level (streamDepth for a stream): what a stream's mesh depends on besides
    // the ground and its own cells (the surface of the water it runs into, a neighbour stream's included).
    uint64_t streamJoinKeyOf(const Field& field);

    // A stream lies in the channel the brush dug (Body::brushPatch records what every dab lowered), and the channel is FILLED: the
    // water stands up to just under the ground as it was before the dig, so a basin the stroke dug is full to its rim with a
    // waterline at the top, not a film on its floor. kStreamFreeboard is the dry strip left under the old ground.
    inline constexpr float kStreamFreeboard = 0.05f;
    // How far the brush has lowered the ground at terrain-local (x, z), >= 0 (every body's patch, bilinear between the height
    // grid's vertices).
    float brushDugAt(const TerrainComponent& tc, float x, float z);
    // The water's thickness over the ground the dug channel adds: brushDugAt - kStreamFreeboard, >= 0.
    float streamFillAt(const TerrainComponent& tc, float x, float z);

    // POOLS. Where the ground inside a stream's footprint is a hollow (a basin, a trough between two bumps, the flat foot
    // of a slope closed by higher ground), water does not lie on it as a film: it fills the hollow up to where it spills,
    // the lowest point of the hollow's rim within the painted water (a priority flood over the body's cells, seeded from
    // its edge). A stream painted over a basin is therefore a flat lake in the basin with its waterline at the rim, and runs
    // on as a film where it spills over; on a plain slope there is no hollow and nothing changes. `depth` is per water cell
    // of `box`: the flood level minus the ground (>= 0). Cached per landscape, body, water revision and ground version.
    //
    // The same cache holds the stream's slope along its own line (streamLineSlopeAt), cut from the same box.
    struct StreamPool
    {
        CellRect box;
        int w = 0, h = 0;
        std::vector<float> depth;
        std::vector<glm::vec2> line;   // per cell of `box`: the slope along the stream's line, see streamLineSlopeAt
        std::vector<uint8_t>   wet;    // per cell of `box`: 1 where `line` has a value (the body's wet cell)
    };
    std::shared_ptr<const StreamPool> streamPoolOf(const TerrainComponent& tc, uint16_t body);
    // The pool's depth at terrain-local (x, z), bilinear between cell centres; 0 off the pool.
    float streamPoolAt(const StreamPool& pool, const TerrainComponent& tc, float x, float z);

    // How far (m) the stream's own line is read around a cell: its direction from the shape of the water's cells within this
    // reach, its fall from the ground's mean slope there. Several channel widths, so a bend and the bumps of the ground
    // within a stretch do not decide one cell's current.
    inline constexpr float kStreamLineReach = 6.0f;
    // ... or this many half-widths of the water, whichever is more: a wide river's line is only seen from a window wider than it.
    inline constexpr float kStreamLineWidths = 2.5f;
    // A pool deeper than this is still water: no current, no lean, no spray from it.
    inline constexpr float kStreamPoolStill = 0.1f;

    // |grad h| of the ground at terrain-local (x, z): central differences `step` metres apart (0 =
    // the terrain's own vertex spacing). The slope, m/m, in terrain-local axes (x, z).
    glm::vec2 groundGradient(const TerrainComponent& tc, float x, float z, float step = 0.0f);
    // The slope of the ground as a stream feels it at (x, z): the direction water would run over it, never uphill. A central
    // difference spanning an edge (the lip of a drop, the rim of a channel) can point UP the edge on its far side; the
    // steepest way DOWN over a small circle (kStreamGradientStep / 2) cannot. Returned like a gradient (pointing uphill, its
    // length the steepest descent in m/m), so slopeToFlow and the mesh's UV read it unchanged.
    glm::vec2 streamSlopeAt(const TerrainComponent& tc, float x, float z);
    // The slope of the ground a stream's water feels at (x, z) ALONG THE STREAM'S OWN LINE, returned like streamSlopeAt
    // (pointing uphill, its length the descent in m/m). streamSlopeAt reads the ground at the point alone: in a bend that
    // is the hillside's own fall, across the channel and bump by bump, and a stream dug on a gentle slope runs in the
    // wrong direction or stands where it should run along its channel. This one takes the direction of the line from the
    // shape of the stream's wet cells around the point (their principal axis, kStreamLineReach) and the fall from the
    // ground's mean gradient over those cells projected on it: the water runs the way the painted line goes DOWN, at the
    // pace of the line's overall descent. Where the cells do not form a line (a wide pond-like patch) it is the mean
    // gradient over them. `pool` is the stream's streamPoolOf; without it, or off its cells, it is streamSlopeAt.
    glm::vec2 streamLineSlopeAt(const TerrainComponent& tc, const StreamPool* pool, float x, float z);
    // The current for a ground gradient: downhill, at kStreamMaxSpeed * smoothstep(still, fall, |g|).
    glm::vec2 slopeToFlow(const glm::vec2& gradient);
    // Terrain-local Y of the stream's surface at (x, z) with no edge thinning: the ground + the film's depth, or the filled
    // channel's depth where the brush dug (streamFillAt) when that is more.
    float streamSurfaceAt(const TerrainComponent& tc, const Body& body, float x, float z);
    // The stream's current at (x, z), m/s in terrain-local axes (x, z).
    glm::vec2 streamFlowAt(const TerrainComponent& tc, float x, float z);   // over kStreamGradientStep

    using Ring = std::vector<glm::dvec2>;

    // Shoelace area. > 0 when the ring runs counter-clockwise in (x, z) with z up
    // — the orientation of an outer boundary here; < 0 for a hole.
    double signedArea(const Ring& ring);

    // ── Triangulation ────────────────────────────────────────────────────────
    // rings[0] is the outer boundary, rings[1..] are holes inside it (disjoint
    // from each other and from the outer ring; touching is tolerated). No closing
    // duplicate vertex, any winding. The result is a list of triangles as indices
    // into the rings laid end to end (ring 0 first), each triangle counter-
    // clockwise in (x, z) — which is a downward normal; flip when you want +Y.
    //
    // For a simple polygon of n vertices with h holes the triangles cover it
    // exactly: n + 2h − 2 of them, areas summing to the polygon's area, none
    // overlapping. Degenerate input (fewer than three vertices, a non-finite
    // coordinate) gives an empty list; a self-intersecting ring gives *a*
    // triangulation without the exactness guarantee.
    std::vector<uint32_t> triangulate(const std::vector<Ring>& rings);

    // ── Lattice and contours ─────────────────────────────────────────────────
    // Coverage 0..255 at the corners of the cells: corner (i, j) is the lower
    // corner of cell (i, j), at terrain-local (−size/2 + i·cellW, −size/2 + j·cellH).
    // Covers the body's cell box plus a margin of dry corners all round, so every
    // contour closes inside it; the margin corners outside the terrain are 0.
    struct Lattice
    {
        int x0 = 0, z0 = 0;                  // global index of the first corner (may be −1)
        int w = 0, h = 0;                    // corner count per axis
        std::vector<float> v;                // w·h, row-major, 0..255
        // The ground (empty = no clipping): w·h, row-major, METRES of water above
        // the ground at the corner, level + overshoot − terrainHeightAt. A corner
        // only counts as water when this is ≥ 0. Filled where it can matter (a
        // corner with water next to it); everywhere else a large positive value.
        // A non-finite ground height reads as far above the water.
        std::vector<float> g;
        // A stream (ShoreClip::streamDepth): the ground's height at the corners that can matter, the same
        // size as `v`, 0 where nobody looked. In the hash, because the sheet is made of it.
        std::vector<float> groundY;
        bool  clipped() const { return !g.empty(); }
        float groundAt(int i, int j) const { return g[static_cast<size_t>(j) * w + i]; }
        double originX = 0.0, originZ = 0.0; // position of corner (0, 0)
        double cellW = 1.0, cellH = 1.0;
        double minX = 0.0, maxX = 0.0, minZ = 0.0, maxZ = 0.0;   // the terrain
        float at(int i, int j) const { return v[static_cast<size_t>(j) * w + i]; }
        glm::dvec2 position(int i, int j) const
        {
            return { originX + (x0 + i) * cellW, originZ + (z0 + j) * cellH };
        }
        bool empty() const { return v.empty(); }
    };

    // The cells of the body (coverage > 0, owner == body), as one box. Invalid when
    // the body has none.
    CellRect bodyCells(const TerrainComponent& tc, uint16_t body);
    // Every body's box in one pass over the grid, in the order of Field::bodies;
    // an entry is invalid for a body with no water.
    std::vector<CellRect> allBodyCells(const TerrainComponent& tc);

    // False when the field has no grid, the box is invalid or the terrain has no
    // area. `clip` enabled fills `Lattice::g` from the terrain's height field
    // (terrainHeightAt; the terrain is only read, never changed).
    bool buildLattice(const TerrainComponent& tc, uint16_t body, const CellRect& cells, Lattice& out,
                      const ShoreClip& clip = {});
    // The same lattice for the UNION of several bodies' cells, as if they were one
    // body: the footprint of a stroke that stepped down a slope (WaterBrush.h,
    // Params::cascade), whose channel is dug from the stream's outline, not from
    // each step's. `clip` applies one level to all of them, so it is only ever
    // meaningful off (an unclipped footprint) here.
    bool buildLattice(const TerrainComponent& tc, const std::vector<uint16_t>& bodies, const CellRect& cells,
                      Lattice& out, const ShoreClip& clip = {});

    struct Contour
    {
        Ring   points;                       // terrain-local XZ, clamped to the terrain
        double area = 0.0;                   // signed; > 0 outer boundary, < 0 hole
        bool   hole() const { return area < 0.0; }
    };
    // Closed contours at `iso` (and, on a clipped lattice, at depth 0 of `g`), in a
    // deterministic order (by where they start on the lattice). Loops smaller than a fiftieth of a cell are dropped; consecutive
    // duplicates and collinear points are merged. A convex corner of a grid-aligned
    // shape is cut diagonally across its cell (half a cell of area) — the price of
    // a lattice contour, invisible on a shore that is not a rectangle.
    std::vector<Contour> extractContours(const Lattice& lattice, double iso = kContourIso);

    // Whether terrain-local (x, z) is on the water side of the contours
    // extractContours draws through the lattice cell it lies in — the sheet's own
    // rule, cell by cell (coverage at `iso` and, clipped, the ground), with a point
    // on the outline counting as inside. What the water brush's dig asks before it
    // lowers a vertex (Thema 188), so the pit never reaches past the water. Differs
    // from the finished mesh only where the mesh simplifies (a thousandth of a cell)
    // or drops a loop smaller than a fiftieth of a cell. False off the lattice.
    bool insideSheet(const Lattice& lattice, double x, double z, double iso = kContourIso);

    // The shoreline as marching squares cuts it, raw: one segment per piece of
    // contour in each lattice cell (two in a saddle), by the same cell rule as
    // extractContours and insideSheet, with no closing, merging or simplifying.
    // So a lattice built over only part of a body still gives every piece of shore
    // inside it (extractContours drops a contour the lattice's edge cuts open).
    // Each segment lies within its own cell. What the water brush's bank measures
    // its distance to the water from (Thema 188 Schritt 4).
    struct ShoreSegment { glm::dvec2 a, b; };
    std::vector<ShoreSegment> shoreSegments(const Lattice& lattice, double iso = kContourIso);

    // An outer boundary with the islands inside it.
    struct Polygon
    {
        Ring outer;
        std::vector<Ring> holes;
    };
    std::vector<Polygon> groupContours(const std::vector<Contour>& contours);

    // ── The mesh ─────────────────────────────────────────────────────────────
    // SOFT SHORE. The sheet ends where the ground comes up through it, so the visible
    // shoreline is the terrain's facets cutting a flat sheet: constant alpha, a hard
    // edge, a zigzag on a gentle beach. Only alpha can soften that, and alpha needs the
    // water's depth per pixel, which the material pass does not have. With `shoreFade`
    // the mesh brings it: each vertex's normal tilts by shoreProximityAt (x = gain · e,
    // y = 1), and the triangles near the shore are split (edge midpoints, error driven,
    // never finer than half a cell) until the interpolated e matches the lattice's.
    struct SurfaceOptions
    {
        // World XZ of the terrain's local origin. UVs are WORLD coordinates, so
        // two bodies (and two terrains) side by side tile one texture seamlessly:
        // uv = (terrain-local xz + uvOrigin) / uvMetersPerTile.
        glm::vec2 uvOrigin{ 0.0f, 0.0f };
        float     uvMetersPerTile = 1.0f;
        // Shore clipping against the ground. Off here, on in the field
        // (Field::clipToGround): WaterSurface passes the field's settings, a caller
        // that wants only the footprint of the cells gets exactly that.
        bool      clipToGround = false;
        float     shoreOvershoot = kDefaultShoreOvershoot;
        ShoreClip clipFor(float level) const { return { clipToGround, level, shoreOvershoot, streamDepth, joinBody }; }
        // The body this mesh is for, to join it with its neighbours (ShoreClip::joinBody); 0 = no joining.
        uint16_t  joinBody = 0;
        // Stream (Body::stream): > 0 builds the sheet as the ground lifted by this many metres, with a
        // slope-and-flow per vertex in the UV (see buildSurface). `streamTurn` carries the landscape's turn
        // for that vector: the world x and z of its local x axis, then of its local z axis (the scale is
        // shoreTiltScale). 0 = the flat sheet at the body's level.
        float     streamDepth = 0.0f;
        glm::vec4 streamTurn{ 1.0f, 0.0f, 0.0f, 1.0f };
        // A stream runs into other water (a lake it ends in) over one cell of THEIR cells and lies just under
        // that water's surface there, so the two sheets are one. `streamBody` is the stream's own id and
        // `streamJoinKey` a key of the other bodies' levels (streamJoinKeyOf), part of the hash.
        uint16_t  streamBody = 0;
        uint64_t  streamJoinKey = 0;
        // Soft shore (Thema 206 Schritt 2): every vertex carries how shallow the water
        // is under it (`shoreProximityAt`, in the normal's x tilt, Physics/WaterWaves.h
        // kShoreNormalGain), and the sheet is refined near the shore until that
        // interpolates faithfully. Needs the ground (clipToGround), else it does nothing.
        // Off = the plain contour triangulation, normal +Y everywhere, bit for bit.
        bool      shoreFade = false;
        // Pre-compensation for the landscape's own non-uniform X/Z-vs-Y world scale
        // (Thema 206 Schritt 8): the material reads e back off the WORLD normal
        // (mat3(uModel) * n, normalized), which scales the baked tilt by sx/sy before the
        // shader ever sees it — the shader has no uniform to undo that with. The caller
        // (WaterSurface.cpp) sets this to the landscape's own sy/sx so the BAKED tilt
        // already cancels it: default 1 keeps every mesh without a scaled landscape (and
        // every existing test) byte for bit what it was.
        float     shoreTiltScale = 1.0f;
    };

    // Not `Surface`: that is WaterQuery.h's answer for a point, in the same
    // namespace. Two different classes of one name are an ODR violation the
    // linker does not report — it keeps ONE of the implicit constructors and
    // destructors for the whole DLL, so in a Debug build (nothing inlined) a
    // query's small Surface on the stack was built and destroyed as this mesh
    // ("Run-Time Check Failure #2 - Stack around the variable 's' was corrupted").
    struct SurfaceMesh
    {
        StaticMeshAsset mesh;                // SoA, normal +Y everywhere, y = 0
        glm::vec2 center{ 0.0f, 0.0f };      // terrain-local XZ the vertices are relative to
        float     level = 0.0f;              // the body's level when built
        CellRect  cells;                     // the body's cell box when built
        uint32_t  contours = 0;              // closed contours found (outer boundaries + holes)
        uint32_t  polygons = 0;              // outer boundaries
        uint32_t  triangles = 0;
        uint32_t  shoreVertices = 0;         // vertices with a shore proximity above 0 (soft shore)
        // The deepest water under the sheet (m): the most a camera can be below the surface and still be
        // IN this body (the water material's underside, Thema 232 Schritt 13). Read at the lattice's water
        // corners; -1 = unknown (no ground: an unclipped lattice). A waterfall band says 0.
        float     deepest = -1.0f;
        uint64_t  hash = 0;                  // of everything the mesh was built from
        bool empty() const { return mesh.indices.empty(); }
    };

    // How near the water's edge a point of the sheet is, 0..1: 1 at the waterline and
    // inland of it, falling to 0 at kShoreFadeDepth (Physics/WaterWaves.h) metres of
    // water over the ground; 0 on an unclipped lattice and wherever the ground was
    // never sampled (open water). Bilinear in the lattice cells' ground depth — over
    // the DRAWN sheet, i.e. `overshoot` is taken off the lattice's depth.
    float shoreProximityAt(const Lattice& lattice, double x, double z, float overshoot);

    // Hash of the lattice (ground included) and the options: equal hash, same mesh. Lets the caller
    // skip a rebuild when an edit near a body did not change it.
    uint64_t surfaceHash(const Lattice& lattice, float level, const SurfaceOptions& opt);

    // Lattice → contours → polygons → triangles → mesh. `surface.empty()` when the
    // body has no wet area (even though the call succeeded). False for an unknown
    // body or a field without a grid.
    bool buildSurface(const TerrainComponent& tc, uint16_t body, const SurfaceOptions& opt, SurfaceMesh& out);
    // The same from a lattice the caller already has (and the box and level it came with).
    bool buildSurface(const TerrainComponent& tc, const Lattice& lattice, const CellRect& cells,
                      float level, const SurfaceOptions& opt, SurfaceMesh& out);
}
