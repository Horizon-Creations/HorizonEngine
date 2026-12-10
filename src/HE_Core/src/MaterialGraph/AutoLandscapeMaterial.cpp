// Auto landscape material — see AutoLandscapeMaterial.h for what it does and why
// it is a plain graph. This file is only the wiring.
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <Trails/TrailClipmap.h>
#include <MaterialGraph/ProceduralSurfaceFunctions.h>
#include <MaterialGraph/WeatherMaterialFunctions.h>
#include <MaterialGraph/RvtSplit.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>

namespace HE
{
namespace
{
using T = MatNodeType;

// Thin builder: MaterialGraph with column bookkeeping, so the generated asset
// opens readable in the material editor instead of stacked on the origin.
struct Wire
{
    MaterialGraph& g;
    int row[12] = {};

    int node(T type, int col)
    {
        return g.addNode(type, 260.0f * static_cast<float>(col), 110.0f * static_cast<float>(row[col]++));
    }
    int constF(float v, int col)
    {
        const int n = node(T::ConstFloat, col);
        g.findNode(n)->p[0] = v;
        return n;
    }
    int param(const char* name, float def, float lo, float hi, const char* group, const char* tip)
    {
        const int n = node(T::ParamFloat, 0);
        MatGraphNode* p = g.findNode(n);
        p->s = name;
        p->p[0] = def; p->p[1] = lo; p->p[2] = hi;
        p->group = group;
        p->tooltip = tip;
        return n;
    }
    // op(type, col, {src...}) — input k ← pin 0 of src[k] (or {node, pin} pairs).
    struct Src { int node; int pin = 0; };
    int op(T type, int col, std::initializer_list<Src> in)
    {
        const int n = node(type, col);
        int k = 0;
        for (const Src& s : in) g.connect(s.node, s.pin, n, k++);
        return n;
    }
    // smoothstep(e0, e0 + width, x)
    int ramp(int e0, int width, Src x, int col)
    {
        const int e1 = op(T::Add, col, { { e0 }, { width } });
        return op(T::Smoothstep, col, { { e0 }, { e1 }, x });
    }
};

struct LayerReads { int albedo = 0, normal = 0, mask = 0, height = 0; };

// The three fat arrays of the mix material, in the heTexP0..2 order of the graph.
const char* const kMixArrays[3] = { kAutoLandscapeMixAlbedoArray, kAutoLandscapeMixNormalArray, kAutoLandscapeMixMaskArray };
} // namespace

AutoLandscapeGraph buildAutoLandscapeGraph(AutoLandscapeView view, AutoLandscapeGroupId groupId, bool mixed,
                                           bool displacement, bool seasons)
{
    const AutoLandscapeGroup& group = autoLandscapeGroup(groupId);
    // Season blocks (Thema 330 step 5): not in the mix material, whose fat arrays hold one block per group role.
    const bool seasonal = seasons && !mixed && autoLandscapeHasSeasons(autoLandscapeSeasonLayout(groupId));
    const AutoLandscapeSeasonLayout seasonLayout = autoLandscapeSeasonLayout(groupId);
    AutoLandscapeGraph r;
    Wire w{ r.graph };

    // ── Parameters (column 0) ────────────────────────────────────────────────
    const int pGroundTile = w.param(kAutoLandscapeParamGroundTile, 2.0f, 0.25f, 16.0f, "Tiling",
        "Metres one Grass / Dirt texture covers (world space).");
    const int pRockTile   = w.param(kAutoLandscapeParamRockTile, 8.0f, 0.25f, 32.0f, "Tiling",
        "Metres one Rock / Snow texture covers (world space).");
    // The other two rock sizes (group.rockBySize): a larger tile reads as larger blocks, a smaller one as
    // smaller stones. Boulder Slope is where the large rock takes over from the medium one.
    int pBoulderTile = -1, pPebbleTile = -1, pBoulderSlope = -1;
    if (group.rockBySize)
    {
        pBoulderTile = w.param(kAutoLandscapeParamBoulderTile, 24.0f, 0.25f, 64.0f, "Tiling",
            "Metres one large rock texture (the steep faces) covers (world space).");
        pPebbleTile = w.param(kAutoLandscapeParamPebbleTile, 3.0f, 0.1f, 16.0f, "Tiling",
            "Metres one small rock texture (stones on gentle slopes) covers (world space).");
        pBoulderSlope = w.param(kAutoLandscapeParamBoulderSlope, group.boulderSlope, 0.0f, 1.0f, "Rock",
            "Slope (1 - normal.y) where the large rock takes over from the medium rock; the small rock gives way "
            "to the medium one halfway between Rock Slope and this. 0.40 ~ 53 degrees.");
    }
    const int pCell       = w.param(kAutoLandscapeParamBombCell, 0.5f, 0.1f, 2.0f, "Tiling",
        "Texture bombing: spacing of the random hexes, in texture repeats. Smaller = more variation, more seams.");
    const int pRockSlope  = w.param(kAutoLandscapeParamRockSlope, group.rockSlope, 0.0f, 1.0f, "Rock",
        "Slope (1 - normal.y) where rock starts. 0.12 ~ 28 degrees, 0.29 ~ 45 degrees.");
    const int pRockBlend  = w.param(kAutoLandscapeParamRockBlend, 0.12f, 0.01f, 0.5f, "Rock",
        "Slope range over which ground turns into rock.");
    const int pHeight     = w.param(kAutoLandscapeParamHeightBlend, 1.0f, 0.0f, 4.0f, "Rock",
        "How much the layers' height maps bend every transition (0 = plain smooth blends).");
    const int pDirtAmt    = w.param(kAutoLandscapeParamDirtAmount, group.dirtAmount, 0.0f, 1.0f, "Ground",
        "Share of the flat ground covered by dirt patches instead of grass.");
    const int pDirtSize   = w.param(kAutoLandscapeParamDirtSize, 24.0f, 1.0f, 200.0f, "Ground",
        "Size of the dirt patches, metres.");
    const int pSnowH      = w.param(kAutoLandscapeParamSnowHeight, group.snowHeight, -500.0f, 3000.0f, "Snow",
        "World height (Y, metres) where snow starts.");
    const int pSnowBlend  = w.param(kAutoLandscapeParamSnowBlend, 6.0f, 0.1f, 100.0f, "Snow",
        "Height range over which the snow cover closes, metres.");
    const int pSnowSlope  = w.param(kAutoLandscapeParamSnowMaxSlope, 0.45f, 0.0f, 1.0f, "Snow",
        "Steepest slope that holds snow; steeper faces stay rock.");
    const int pPudAmt     = w.param(kAutoLandscapeParamPuddleAmount, 0.5f, 0.0f, 1.0f, "Puddles",
        "Water level in the puddle noise field when the weather's Puddles slider is at 1 (the slider scales it): "
        "0.32 = scattered puddles (~1/5 of the flat ground), ~0.5 = half.");
    const int pPudSlope   = w.param(kAutoLandscapeParamPuddleMaxSlope, 0.08f, 0.002f, 0.4f, "Puddles",
        "Slope (1 - normal.y) where automatic standing water has faded out completely; it starts to thin "
        "out from a fifth of that, and the damp ground beside a puddle fades out at twice it. "
        "0.08 ~ 23 degrees. Painted puddles ignore it.");
    // Last of the float parameters: it came later, and the ones before it keep their slots.
    const int pBreakup    = w.param(kAutoLandscapeParamSlopeBreakup, 1.0f, 0.0f, 2.0f, "Rock",
        "How far noise moves the slope that picks the rock size (small / medium / large), so the sizes change in "
        "irregular patches instead of along slope lines (0 = slope lines).");
    // The procedural snow / sand (MF_ProceduralSnow / MF_ProceduralSand). The defaults are the
    // functions' own, the colours the references': see where they are wired below.
    const int pSnowColor = w.node(T::ParamColor, 0);
    {
        MatGraphNode* c = r.graph.findNode(pSnowColor);
        c->s = kAutoLandscapeParamSnowColor;
        c->p[0] = 0.82f; c->p[1] = 0.85f; c->p[2] = 0.90f;
        c->group = "Snow";
        c->tooltip = "Colour of the procedural snow (linear).";
    }
    const int pSnowLook = w.node(T::ParamVec4, 0);
    {
        MatGraphNode* c = r.graph.findNode(pSnowLook);
        c->s = kAutoLandscapeParamSnowLook;
        c->p[0] = 0.5f; c->p[1] = 0.5f; c->p[2] = 0.35f; c->p[3] = 0.5f;
        c->group = "Snow";
        c->tooltip = "Procedural snow, x..w: Grain (0..1, how coarse the crystals read), Drift (0..1, wind-blown "
                     "ridges), Glitter (0..1, sparkle in the sun), Softness (0..1, how deep and rounded the surface is).";
    }
    int pSandLook = -1;
    if (group.proceduralSand || mixed)
    {
        pSandLook = w.node(T::ParamVec4, 0);
        MatGraphNode* c = r.graph.findNode(pSandLook);
        c->s = kAutoLandscapeParamSandLook;
        c->p[0] = 0.03f; c->p[1] = 0.5f; c->p[2] = 0.3f; c->p[3] = 0.3f;
        c->group = "Sand";
        c->tooltip = "Procedural sand, x..w: Grain Size (metres), Ripple (0..1, how pronounced the wind ripples "
                     "are), Ripple Size (metres from crest to crest), Glitter (0..1).";
    }

    // ── Coordinates and slope (column 1) ─────────────────────────────────────
    const int wpos   = w.node(T::WorldPos, 1);
    const int wsplit = w.op(T::SplitRGBA, 1, { { wpos } });
    const int zero   = w.constF(0.0f, 1);
    const int one    = w.constF(1.0f, 1);
    const int xz     = w.op(T::CombineRGBA, 1, { { wsplit, 0 }, { wsplit, 2 }, { zero }, { zero } });
    const int uvGround = w.op(T::Divide, 1, { { xz }, { pGroundTile } });
    const int uvRock   = w.op(T::Divide, 1, { { xz }, { pRockTile } });
    const int nrm    = w.node(T::NormalWS, 1);
    const int nsplit = w.op(T::SplitRGBA, 1, { { nrm } });
    r.slope = w.op(T::Subtract, 1, { { one }, { nsplit, 1 } });
    // The slope the ROCK SIZES read (not where rock starts: that edge, the belt, snow and puddles keep the true
    // slope, as the GI colour and the mesh rules assume): slope x (1 + (fbm - 0.5) x Slope Breakup).
    const int halfC = w.constF(0.5f, 1);
    auto worldFbm = [&](float metres) {
        const int n = w.op(T::Fbm, 1, { { xz }, { w.constF(1.0f / metres, 1) } });
        r.graph.findNode(n)->p[0] = 1.0f;   // integer hash, as the dirt patches (same number on every driver)
        return n;
    };
    const int slopeWob = w.op(T::Multiply, 1, { { w.op(T::Subtract, 1, { { worldFbm(18.0f) }, { halfC } }) }, { pBreakup } });
    const int rockSlopeIn = w.op(T::Multiply, 1, { { r.slope }, { w.op(T::Add, 1, { { one }, { slopeWob } }) } });
    // Which variant of Grass / Dirt a place shows: patches of two world noises (variant 1 where the first is
    // high, variant 2 over both where the second is), not a draw per hex. A hex of its own variant reads as a
    // hexagon on the ground (docs/landscape-rock-by-slope-2026-11-04.md); inside a patch the hexes only differ
    // by offset and turn. Two noises, because on one the middle variant is only the contour between the others.
    struct Patches { int t1, t2, can[3]; };
    Patches patches;
    {
        const int n1 = worldFbm(16.0f), n2 = worldFbm(23.0f), wd = w.constF(0.1f, 1), eps = w.constF(0.01f, 1);
        const int e1 = w.constF(0.45f, 1), e2 = w.constF(0.5f, 1);
        patches.t1 = w.ramp(e1, wd, { n1 }, 1);
        patches.t2 = w.ramp(e2, wd, { n2 }, 1);
        auto below = [&](int n, int e) { return w.op(T::Less, 1, { { n }, { w.op(T::Add, 1, { { w.op(T::Add, 1, { { e }, { wd } }) }, { eps } }) } }); };
        auto above = [&](int n, int e) { return w.op(T::Greater, 1, { { n }, { w.op(T::Subtract, 1, { { e }, { eps } }) } }); };
        patches.can[0] = w.op(T::And, 1, { { below(n1, e1) }, { below(n2, e2) } });
        patches.can[1] = w.op(T::And, 1, { { above(n1, e1) }, { below(n2, e2) } });
        patches.can[2] = above(n2, e2);
    }
    // The weather, read once: Wetness (pin 0) and Snow Cover (pin 3) drive the procedural surfaces.
    const int weather = w.node(T::Weather, 1);

    // ── Texture reads (column 2): albedo / normal / mask per layer ──────────
    // A bombed layer reads all three maps on ONE hex grid: same uv node, same
    // Cell node, same rotation/sharpness/seed → codegen emits the grid once.
    //
    // Groups = the four painted layers: the arrays hold 4 * V + 1 slices (V variants per layer,
    // then WetGround), V = depth / 4 in the shader. Each hex of a bombed read draws its own
    // variant; a 5-slice array (V = 1) reads exactly the slices it always did.
    // The mix material reads 16 slices (group * 4 + role): the Groups pin is 16, so V = depth / 16.
    // With seasons the arrays hold seasonLayout.blocks blocks of V slices (V = depth / blocks).
    const int groups = w.constF(static_cast<float>(mixed ? kAutoLandscapeMixDepth
                                                         : (seasonal ? seasonLayout.blocks : kAutoLandscapeRoleCount)), 2);
    // MF_Season, read once: Season A (pin 1) and Season B (pin 2) are 0..3, Blend (pin 3) goes from A to B.
    // Which of the two a place shows: B where Blend is above a world noise (patches of 9 m, spread over 0..1), else A.
    // ONE read per variant, no second set of taps and no branch: a fade spreads the next season over the ground in
    // patches (like leaves falling or snow melting) instead of cross-fading two photographs, and outside a fade
    // (Blend 0) every place reads A. Summer therefore costs the slice arithmetic and nothing else.
    int seasonCall = -1, seasonPick = -1;
    if (seasonal)
    {
        seasonCall = w.node(T::FunctionCall, 2);
        r.graph.findNode(seasonCall)->s = kSeasonFunctionPath;
        const int n  = w.op(T::Saturate, 2, { { w.op(T::Multiply, 2, { { w.op(T::Subtract, 2, { { worldFbm(9.0f) }, { w.constF(0.3f, 2) } }) },
                                                                     { w.constF(2.5f, 2) } }) } });
        const int nc = w.op(T::Add, 2, { { w.op(T::Multiply, 2, { { n }, { w.constF(0.998f, 2) } }) }, { w.constF(0.001f, 2) } });
        seasonPick = w.op(T::Greater, 2, { { seasonCall, 3 }, { nc } });   // 0 at Blend 0, 1 at Blend 1
    }
    // The season colour of a tinted role: the four tints by MF_Season's weights (pins 4..7, they sum to 1).
    int seasonTint = -1;
    if (seasonal)
        for (int k = 0; k < kAutoLandscapeSeasonCount; ++k)
        {
            const int c = w.node(T::ConstColor, 2);
            for (int ch = 0; ch < 3; ++ch) r.graph.findNode(c)->p[ch] = kAutoLandscapeSeasonTint[k][ch];
            const int part = w.op(T::Multiply, 2, { { c }, { seasonCall, 4 + k } });
            seasonTint = seasonTint < 0 ? part : w.op(T::Add, 2, { { seasonTint }, { part } });
        }
    // Which two groups a fragment mixes, and A's weight in the pair (mix material only).
    int pick = -1, pickMix = -1, four = -1;   // pick: pins 0 (A), 1 (B), 2 (Mix)
    if (mixed)
    {
        pick    = w.node(T::LandscapeGroupPick, 2);
        pickMix = pick;
        four    = w.constF(static_cast<float>(kAutoLandscapeRoleCount), 2);
    }
    const char* const* arrays = mixed ? kMixArrays : group.arrayPaths;
    // One bombed read of role `L` at array slice `slice` (a node): the role's constant in a group's
    // own material, role + 4 * group in the mix material.
    // `variant` >= 0 pins all three maps (and the unbombed debug read) to that variant of the role instead
    // of letting every hex draw its own: one rock size per read (see the Rock block below).
    // Rock is read on hexes twice as large (a whole repeat each): half a repeat cuts a rock's blocks and
    // cracks apart, and nothing of its structure is left to see. Set around the rock reads below.
    int cellPin = pCell;
    auto layerAt = [&](int slice, int uv, int seed, int variant = -1) {
        LayerReads lr;
        const int variantC = variant >= 0 ? w.constF(static_cast<float>(variant), 2) : -1;
        auto read = [&](T plain, T bombed, const char* path) {
            const int p = w.node(plain, 2);
            r.graph.findNode(p)->s = path;
            r.graph.connect(uv, 0, p, 0);
            r.graph.connect(slice, 0, p, 1);
            r.graph.connect(groups, 0, p, 2); // the unbombed debug read shows variant 0 of the layer
            if (variantC >= 0) r.graph.connect(variantC, 0, p, 3);
            if (seed < 0) return p;
            const int b = w.node(bombed, 2);
            MatGraphNode* bn = r.graph.findNode(b);
            bn->s = path;
            bn->p[2] = static_cast<float>(seed);
            r.graph.connect(uv, 0, b, 0);
            r.graph.connect(slice, 0, b, 1);
            r.graph.connect(cellPin, 0, b, 2);
            r.graph.connect(groups, 0, b, 3);
            if (variantC >= 0) r.graph.connect(variantC, 0, b, 4);
            // Level: these normal maps do not average to straight up (the rock slices lean by up to 0.15), and a
            // turned hex turns that lean with it, so every hex was lit differently: light and dark hexagons on a slope.
            if (bombed == T::NormalMapArrayBombSample) r.graph.connect(groups, 0, b, 5);   // any wire switches it on
            // Compile-time choice: the untaken read is never emitted.
            const int sw = w.op(T::StaticSwitch, 2, { { b }, { p } });
            r.graph.findNode(sw)->s = kAutoLandscapeSwitchBombing;
            r.graph.findNode(sw)->p[0] = 1.0f;
            return sw;
        };
        lr.albedo = read(T::TextureArraySample,   T::TextureArrayBombSample,   arrays[0]);
        lr.normal = read(T::NormalMapArraySample, T::NormalMapArrayBombSample, arrays[1]);
        lr.mask   = read(T::TextureArraySample,   T::TextureArrayBombSample,   arrays[2]);
        lr.height = w.op(T::SplitRGBA, 2, { { lr.mask } }); // pin 2 = B = height
        return lr;
    };
    auto layer = [&](AutoLandscapeLayer L, int uv, int seed, int variant = -1) {
        // WetGround (the Water layer's pebbles) is the arrays' last slice: after the season blocks, at block `blocks`
        // (V = depth / blocks), not at 4 * V, which is a season block. It has no seasons, and the layout's tables
        // stop at the four roles.
        if (seasonal && static_cast<int>(L) >= kAutoLandscapeRoleCount)
            return layerAt(w.constF(static_cast<float>(seasonLayout.blocks), 2), uv, seed, variant);
        const int role = w.constF(static_cast<float>(static_cast<int>(L)), 2);
        if (seasonal && autoLandscapeRoleHasSeasons(seasonLayout, static_cast<int>(L)))
        {
            // The block of season s (0..3): block[0] + steps at 0.5, 1.5, 2.5, so a whole number s needs no table.
            const int* b = seasonLayout.block[static_cast<int>(L)];
            auto blockOf = [&](int pin) {
                int sum = w.constF(static_cast<float>(b[0]), 2);
                for (int k = 1; k < kAutoLandscapeSeasonCount; ++k)
                {
                    if (b[k] == b[k - 1]) continue;
                    const int st = w.op(T::Step, 2, { { w.constF(static_cast<float>(k) - 0.5f, 2) }, { seasonCall, pin } });
                    sum = w.op(T::Add, 2, { { sum }, { w.op(T::Multiply, 2, { { st }, { w.constF(static_cast<float>(b[k] - b[k - 1]), 2) } }) } });
                }
                return sum;
            };
            const int slice = w.op(T::Lerp, 2, { { blockOf(1) }, { blockOf(2) }, { seasonPick } });
            return layerAt(slice, uv, seed, variant);
        }
        if (seasonal && seasonLayout.tint[static_cast<int>(L)])
        {
            LayerReads lr = layerAt(role, uv, seed, variant);
            lr.albedo = w.op(T::Multiply, 2, { { lr.albedo }, { seasonTint } });
            return lr;
        }
        if (!mixed) return layerAt(role, uv, seed, variant);
        // Two groups' slices on the same hex grid, blended by A's weight: only the slice differs, so
        // the grid is emitted once and the extra cost is the second set of taps and a lerp.
        auto sliceOf = [&](int groupPin) {
            return w.op(T::Add, 2, { { role }, { w.op(T::Multiply, 2, { { pick, groupPin }, { four } }) } });
        };
        const LayerReads a = layerAt(sliceOf(0), uv, seed, variant), b = layerAt(sliceOf(1), uv, seed, variant);
        LayerReads lr;
        lr.albedo = w.op(T::Lerp, 2, { { b.albedo }, { a.albedo }, { pickMix, 2 } });
        lr.normal = w.op(T::Lerp, 2, { { b.normal }, { a.normal }, { pickMix, 2 } });
        lr.mask   = w.op(T::Lerp, 2, { { b.mask },   { a.mask },   { pickMix, 2 } });
        lr.height = w.op(T::SplitRGBA, 2, { { lr.mask } });
        return lr;
    };
    // One blend stage over the three channels.
    struct Surface { int albedo, normal, mask; };
    auto blend = [&](const Surface& a, const LayerReads& b, int t, int col) {
        return Surface{ w.op(T::Lerp, col, { { a.albedo }, { b.albedo }, { t } }),
                        w.op(T::Lerp, col, { { a.normal }, { b.normal }, { t } }),
                        w.op(T::Lerp, col, { { a.mask },   { b.mask },   { t } }) };
    };
    // A read behind an If: see "Layer gates" below for what the conditions are.
    const bool gated = view == AutoLandscapeView::Lit || view == AutoLandscapeView::Normal
                    || view == AutoLandscapeView::Surface || view == AutoLandscapeView::BaseColor;
    auto gate = [&](LayerReads& lr, int cond, int col) {
        if (!gated) return;
        const int zeroC = w.node(T::ConstColor, col);
        { MatGraphNode* c = r.graph.findNode(zeroC); c->p[0] = c->p[1] = c->p[2] = 0.0f; }
        lr.albedo = w.op(T::If, col, { { cond }, { lr.albedo }, { zeroC } });
        lr.normal = w.op(T::If, col, { { cond }, { lr.normal }, { zeroC } });
        lr.mask   = w.op(T::If, col, { { cond }, { lr.mask },   { zeroC } });
        lr.height = w.op(T::SplitRGBA, col, { { lr.mask } });
    };
    // The three variants of a role, each read only inside its patches (`gate`; `also` >= 0 is a condition
    // the whole role sits behind, folded into each read's own If instead of an If around three).
    struct Variants { LayerReads v[3]; };
    auto byPatch = [&](Variants vs, int also, int col) {
        for (int k = 0; k < 3; ++k)
            gate(vs.v[k], also < 0 ? patches.can[k] : w.op(T::And, col, { { also }, { patches.can[k] } }), col);
        const Surface a = blend({ vs.v[0].albedo, vs.v[0].normal, vs.v[0].mask }, vs.v[1], patches.t1, col);
        const Surface b = blend(a, vs.v[2], patches.t2, col);
        LayerReads lr;
        lr.albedo = b.albedo; lr.normal = b.normal; lr.mask = b.mask;
        lr.height = w.op(T::SplitRGBA, col, { { lr.mask } });
        return lr;
    };
    // A surface the procedural functions make, as the three channel sets the blends take: albedo and
    // normal through a Reroute (a node with ONE output pin, which `blend` and the layer mix wire by
    // node id), the mask as (AO, roughness, height) — the arrays' mask layout, so the height blends
    // read it exactly like a texture's B channel.
    auto surfaceOf = [&](int call, int col) {
        LayerReads lr;
        lr.albedo = w.op(T::Reroute, col, { { call, kSurfaceOutAlbedo } });
        lr.normal = w.op(T::Reroute, col, { { call, kSurfaceOutNormal } });
        lr.mask   = w.op(T::Combine3, col, { { call, kSurfaceOutAO }, { call, kSurfaceOutRoughness },
                                             { call, kSurfaceOutHeight } });
        lr.height = w.op(T::SplitRGBA, col, { { lr.mask } }); // pin 2 = B = height
        return lr;
    };
    auto callFunction = [&](const char* path, int col) {
        const int call = w.node(T::FunctionCall, col);
        r.graph.findNode(call)->s = path;
        return call;
    };
    // ── Trails (Thema 328 step 5b): the depth and slope of whatever pressed the snow or sand ──────
    // TrailClipmap's texture (kTrailTexturePath, the fourth graph texture): a 128 m window around
    // the camera, world-aligned and wrapping, so the uv is simply xz / 128 and the sampler repeats.
    // Decoding mirrors TrailClipmap.h: depth = max((128/255 - R) * 255/127, 0), slope = (G|B - 128/255) * (255 / 127 * 8), and
    // only a texel whose alpha is about one half is trusted: a missing texture (a white or black
    // stand-in) must never read as a deep print. Beyond kTrailFadeStart metres the window no longer
    // belongs to this place (it wraps), so the trail fades out before it ends.
    int trailDepth, trailSlope, trailHeap;
    {
        const int invWindow = w.constF(1.0f / 128.0f, 2);
        const int uvTrail   = w.op(T::Multiply, 2, { { xz }, { invWindow } });
        const int tex       = w.op(T::TextureSample, 2, { { uvTrail } });
        r.graph.findNode(tex)->s = kTrailTexturePath;
        const int rgb  = w.op(T::SplitRGBA, 2, { { tex } });
        const int lo   = w.constF(0.45f, 2);
        const int hi   = w.constF(0.55f, 2);
        const int stepLo = w.op(T::Step, 2, { { lo }, { tex, 1 } });
        const int stepHi = w.op(T::Step, 2, { { hi }, { tex, 1 } });
        const int below  = w.op(T::OneMinus, 2, { { stepHi } });
        const int valid  = w.op(T::Multiply, 2, { { stepLo }, { below } });
        const int dist   = w.node(T::CameraDistance, 2);
        const int fadeS  = w.constF(kTrailFadeStart, 2);
        const int fadeE  = w.constF(kTrailFadeEnd, 2);
        const int far    = w.op(T::Smoothstep, 2, { { fadeS }, { fadeE }, { dist } });
        const int near   = w.op(T::OneMinus, 2, { { far } });
        const int gate   = w.op(T::Multiply, 2, { { valid }, { near } });
        // R is the field's signed value: 128 untouched, below a pit, above a heap. A pit is the Disturbance
        // (compacted, darker); a heap only shows in the slope below (it lights as a ridge).
        const int mid    = w.constF(128.0f / 255.0f, 2);
        const int unitK  = w.constF(255.0f / 127.0f, 2);
        const int pit0   = w.op(T::Subtract, 2, { { mid }, { rgb, 0 } });
        const int pit1   = w.op(T::Multiply, 2, { { pit0 }, { unitK } });
        const int depth  = w.op(T::Saturate, 2, { { pit1 } });
        trailDepth       = w.op(T::Multiply, 2, { { depth }, { gate } });
        const int heap0  = w.op(T::Subtract, 2, { { rgb, 0 }, { mid } });
        const int heap1  = w.op(T::Multiply, 2, { { heap0 }, { unitK } });
        const int heapS  = w.op(T::Saturate, 2, { { heap1 } });
        trailHeap        = w.op(T::Multiply, 2, { { heapS }, { gate } });
        const int slopeK = w.constF(255.0f / 127.0f * TrailClipmap::kSlopeRange, 2);
        const int gx0    = w.op(T::Subtract, 2, { { rgb, 1 }, { mid } });
        const int gx1    = w.op(T::Multiply, 2, { { gx0 }, { slopeK } });
        const int gx     = w.op(T::Multiply, 2, { { gx1 }, { gate } });
        const int gz0    = w.op(T::Subtract, 2, { { rgb, 2 }, { mid } });
        const int gz1    = w.op(T::Multiply, 2, { { gz0 }, { slopeK } });
        const int gz     = w.op(T::Multiply, 2, { { gz1 }, { gate } });
        const int zeroC  = w.constF(0.0f, 2);
        trailSlope       = w.op(T::Combine3, 2, { { gx }, { gz }, { zeroC } });
    }

    // Role 0, the ground: the group's own texture, or in the Desert the procedural sand. Its colour
    // started as the mean of the human's reference (coast_sand_01, 4k diffuse: sRGB 129/114/91) and is now
    // pulled toward the red of the Desert's own Hardpan and Sandstone textures (127/85/51 .. 154/115/82), so
    // dunes and rock no longer differ as hard; the grain,
    // the ripples and the glitter keep the function's defaults. The weather's wetness darkens it
    // (the generic wet response of the lit shader comes on top, sand just darkens more).
    LayerReads grass;
    // The sand as a surface (Desert's role 0, and the Desert's share of the mix material).
    auto makeSand = [&]() {
        const int sand = callFunction(kProceduralSandFunctionPath, 2);
        const int sandColor = w.node(T::ConstColor, 2);
        {
            MatGraphNode* c = r.graph.findNode(sandColor);
            // linear 0.275 / 0.158 / 0.078 = sRGB ~142/110/80, between the old 129/114/91 and the textures' red; about the old luminance.
            c->p[0] = 0.275f; c->p[1] = 0.158f; c->p[2] = 0.078f;
        }
        const int look = w.op(T::SplitRGBA, 2, { { pSandLook } });
        r.graph.connect(xz, 0, sand, kSandInPosition);
        r.graph.connect(sandColor, 0, sand, kSandInColor);
        r.graph.connect(look, 0, sand, kSandInGrainSize);
        r.graph.connect(look, 1, sand, kSandInRipple);
        r.graph.connect(look, 2, sand, kSandInRippleSize);
        r.graph.connect(look, 3, sand, kSandInGlitter);
        r.graph.connect(weather, 0, sand, kSandInWetness);
        r.graph.connect(trailDepth, 0, sand, kSandInDisturbance);
        r.graph.connect(trailSlope, 0, sand, kSandInDisturbanceSlope);
        r.graph.connect(trailHeap, 0, sand, kSandInDisturbanceHeap);
        return surfaceOf(sand, 2);
    };
    // RVT 2.0 (Thema 335 step 4): the Lit material is two programs, cut at an RVT Write / RVT Read pair. Everything that
    // changes rarely (the layer blend of the groups, texture bombing, the slope blend, the painted layers) feeds the Write
    // node and is painted into the pages; snow, the procedural sand's ripples, puddles and trails run live after the Read
    // node and so never repaint a page. The displacement variant keeps the whole graph in one program: the domain stage
    // cannot read a pool and needs the blended relief height, which a Read does not give back.
    const bool rvt = view == AutoLandscapeView::Lit && !displacement;
    // The sand as the page keeps it: the dry colour, the terrain normal and a fixed roughness. The ripples, the grain, the
    // weather and the trails are the live part's (sandLive below).
    auto plainSand = [&]() {
        LayerReads lr;
        lr.albedo = w.node(T::ConstColor, 2);
        {
            MatGraphNode* c = r.graph.findNode(lr.albedo);
            c->p[0] = 0.221f; c->p[1] = 0.168f; c->p[2] = 0.104f;
        }
        lr.normal = nrm;
        lr.mask   = w.op(T::Combine3, 2, { { one }, { w.constF(0.85f, 2) }, { w.constF(0.5f, 2) } });
        lr.height = w.op(T::SplitRGBA, 2, { { lr.mask } });
        return lr;
    };
    LayerReads sandLive;
    if (mixed)
    {
        // Role 0 of a mix: each of the two groups' ground is its array slice, or the procedural sand
        // where that group is the Desert, then the pair blends by A's weight. Both are always
        // evaluated (no branch): the Desert's sand costs every fragment of a mixed terrain.
        // (RVT: the page holds the plain sand colour, the procedural sand is the live part's.)
        if (rvt) sandLive = makeSand();
        const LayerReads sand  = rvt ? plainSand() : makeSand();
        // Per side (A, B): the group's slice, or the sand where that group is the Desert.
        const int role0 = w.constF(0.0f, 2);
        auto sideOf = [&](int groupPin) {
            const int slice = w.op(T::Add, 2, { { role0 }, { w.op(T::Multiply, 2, { { pick, groupPin }, { four } }) } });
            const LayerReads rd = byPatch({ { layerAt(slice, uvGround, 11, 0), layerAt(slice, uvGround, 11, 1),
                                              layerAt(slice, uvGround, 11, 2) } }, -1, 2);
            const int isDesert = w.op(T::Greater, 2, { { pick, groupPin }, { w.constF(2.5f, 2) } });
            LayerReads o;
            o.albedo = w.op(T::Lerp, 2, { { rd.albedo }, { sand.albedo }, { isDesert } });
            o.normal = w.op(T::Lerp, 2, { { rd.normal }, { sand.normal }, { isDesert } });
            o.mask   = w.op(T::Lerp, 2, { { rd.mask },   { sand.mask },   { isDesert } });
            return o;
        };
        const LayerReads ga = sideOf(0), gb = sideOf(1);
        grass.albedo = w.op(T::Lerp, 2, { { gb.albedo }, { ga.albedo }, { pickMix, 2 } });
        grass.normal = w.op(T::Lerp, 2, { { gb.normal }, { ga.normal }, { pickMix, 2 } });
        grass.mask   = w.op(T::Lerp, 2, { { gb.mask },   { ga.mask },   { pickMix, 2 } });
        grass.height = w.op(T::SplitRGBA, 2, { { grass.mask } });
    }
    else if (group.proceduralSand)
    {
        if (rvt) sandLive = makeSand();
        grass = rvt ? plainSand() : makeSand();
    }
    else
    {
        grass = byPatch({ { layer(AutoLandscapeLayer::Grass, uvGround, 11, 0), layer(AutoLandscapeLayer::Grass, uvGround, 11, 1),
                            layer(AutoLandscapeLayer::Grass, uvGround, 11, 2) } }, -1, 2);
        // Seasons: fallen leaves on the ground (Forest). The leaf texture is a slice the arrays already hold; it covers the
        // ground in world-noise patches as autumn comes (about half of it at autumn's peak), stays through half of winter (the
        // winter tint darkens it) and is gone by spring. Read only where it shows (an If, outside the variant gates).
        if (seasonal && seasonLayout.leafRole >= 0)
        {
            const int amount = w.op(T::Add, 2, { { seasonCall, 6 }, { w.op(T::Multiply, 2, { { seasonCall, 7 }, { halfC } }) } });
            // n = saturate((fbm - 0.3) * 2.5) * 0.8 + 0.15 keeps every edge above 0, so summer (amount 0) reads no leaf.
            const int n      = w.op(T::Add, 2, { { w.op(T::Multiply, 2, {
                                   { w.op(T::Saturate, 2, { { w.op(T::Multiply, 2, { { w.op(T::Subtract, 2, { { worldFbm(5.0f) }, { w.constF(0.3f, 2) } }) },
                                                                                    { w.constF(2.5f, 2) } }) } }) },
                                   { w.constF(0.8f, 2) } }) }, { w.constF(0.15f, 2) } });
            // cover = smoothstep(n - 0.1, n + 0.1, amount * 0.65): none in summer, about half the floor in patches at
            // autumn's peak, so the earth stays visible between the leaves.
            const int a12    = w.op(T::Multiply, 2, { { amount }, { w.constF(0.65f, 2) } });
            const int cover  = w.op(T::Smoothstep, 2, { { w.op(T::Subtract, 2, { { n }, { w.constF(0.1f, 2) } }) },
                                                        { w.op(T::Add, 2, { { n }, { w.constF(0.1f, 2) } }) }, { a12 } });
            LayerReads leaves = layerAt(w.constF(static_cast<float>(seasonLayout.leafRole), 2), uvGround, 13, seasonLayout.leafVariant);
            leaves.albedo = w.op(T::Multiply, 2, { { leaves.albedo }, { seasonTint } });
            gate(leaves, w.op(T::Greater, 2, { { cover }, { w.constF(0.0f, 2) } }), 2);
            const Surface s = blend({ grass.albedo, grass.normal, grass.mask }, leaves, cover, 2);
            grass.albedo = s.albedo; grass.normal = s.normal; grass.mask = s.mask;
            grass.height = w.op(T::SplitRGBA, 2, { { grass.mask } });
        }
    }
    // Dirt's variants are put together at its gate (the Ground block).
    const Variants dirtV{ { layer(AutoLandscapeLayer::Dirt, uvGround, 23, 0), layer(AutoLandscapeLayer::Dirt, uvGround, 23, 1),
                            layer(AutoLandscapeLayer::Dirt, uvGround, 23, 2) } };
    LayerReads       dirt;
    // Rock: one texture, or (group.rockBySize) three by size. The sizes are the role's first three
    // variants — 0 medium (the rock this material always had, "Rock Tile Size"), 1 large, 2 small — each
    // pinned to its variant and tiled on its own: the same photograph covers more ground per repeat at
    // a larger tile, so its blocks read larger. They are blended by slope in the Rock block. On a
    // 1-variant array the three read the same slice: one rock at three tilings. In the mix material the
    // arrays hold V variants of every group's role (slice (group * 4 + role) * V + variant).
    LayerReads       rock, rockMedium, rockLarge, rockSmall;
    cellPin = w.op(T::Multiply, 2, { { pCell }, { w.constF(2.0f, 2) } });
    if (!group.rockBySize)
        rock = layer(AutoLandscapeLayer::Rock, uvRock, 37);
    else
    {
        rockMedium = layer(AutoLandscapeLayer::Rock, uvRock, 37, kAutoLandscapeRockVariantMedium);
        rockLarge  = layer(AutoLandscapeLayer::Rock, w.op(T::Divide, 1, { { xz }, { pBoulderTile } }), 41,
                           kAutoLandscapeRockVariantLarge);
        rockSmall  = layer(AutoLandscapeLayer::Rock, w.op(T::Divide, 1, { { xz }, { pPebbleTile } }), 43,
                           kAutoLandscapeRockVariantSmall);
    }
    cellPin = pCell;
    // Path (Thema 329, step 3): a paint-only layer, weight 0 until painted, gated below. It has no texture of its
    // own: a graph reads at most kMatMaxGraphTextures (4) textures and the three arrays plus the trail texture
    // take all four. So it is Dirt's variant 0, read on its own hex seed, its colour pulled half way to the
    // group's worn-path tone (AutoLandscapeGroup::pathTone; the mix material uses Mountains' tone, as it uses
    // Mountains' tuned parameters): a path is compacted, more even ground of the same soil. Normal and mask (AO,
    // roughness, height) are Dirt's own: every read of `layer` must be used, an unused one is an orphan the RVT
    // split would leave in the live program.
    LayerReads path = layer(AutoLandscapeLayer::Dirt, uvGround, 61, 0);
    {
        const int tone = w.node(T::ConstColor, 2);
        MatGraphNode* c = r.graph.findNode(tone);
        c->p[0] = group.pathTone[0]; c->p[1] = group.pathTone[1]; c->p[2] = group.pathTone[2];
        path.albedo = w.op(T::Lerp, 2, { { path.albedo }, { tone }, { w.constF(kAutoLandscapePathToneShare, 2) } });
    }
    // Water (Thema 329, step 4): the river-bed pebbles the Water tool paints along the shore and bed of its
    // water, and a layer the human can paint by hand. Paint-only like Path. No texture of its own either: a
    // group's material reads the arrays' WetGround slice, the one slice nothing else reads (a group's pebble
    // photograph is packed into that slice). The mix material's fat arrays have no WetGround slice (16 slices:
    // group * 4 + role), so there it reads the small rock (stones on gentle slopes) of the two groups instead.
    // Pinned to variant 0 like every bombed read (a variant drawn per hex was the hexagons on the ground); the
    // WetGround slice has one variant anyway (slice 4 * V).
    LayerReads pebbles = mixed ? layer(AutoLandscapeLayer::Rock, uvGround, 53, kAutoLandscapeRockVariantSmall)
                               : layer(AutoLandscapeLayer::WetGround, uvGround, 53, 0);
    // Snow is MF_ProceduralSnow, in every group: noise in world space has no tile and no hex seam to
    // hide, and nothing to read. Cover is the weather's Snow Cover slider, Melt its wetness (rain
    // melts it); it takes no gate (see below). The Weather node, not MF_WeatherSnow's Cover output,
    // because that call takes the snow's own height bias as an input further down.
    LayerReads snow;
    {
        const int call = callFunction(kProceduralSnowFunctionPath, 2);
        const int look = w.op(T::SplitRGBA, 2, { { pSnowLook } });
        r.graph.connect(xz, 0, call, kSnowInPosition);
        r.graph.connect(weather, 3, call, kSnowInCover);
        r.graph.connect(pSnowColor, 0, call, kSnowInColor);
        r.graph.connect(look, 0, call, kSnowInGrain);
        r.graph.connect(look, 1, call, kSnowInDrift);
        r.graph.connect(look, 2, call, kSnowInGlitter);
        r.graph.connect(look, 3, call, kSnowInSoftness);
        r.graph.connect(weather, 0, call, kSnowInMelt);
        r.graph.connect(trailDepth, 0, call, kSnowInDisturbance);
        r.graph.connect(trailSlope, 0, call, kSnowInDisturbanceSlope);
        r.graph.connect(trailHeap, 0, call, kSnowInDisturbanceHeap);
        snow = surfaceOf(call, 2);
    }
    // Slice 4 of the arrays (WetGround) is the Water layer's pebbles (above), not the puddles':
    // puddles are an overlay on the ground below, not a layer of their own.

    // (hA − hB) × Height Blend × scale — the height bias of a transition.
    auto heightBias = [&](int hA, int pinA, int hB, int pinB, int scale, int col) {
        const int d = w.op(T::Subtract, col, { { hA, pinA }, { hB, pinB } });
        const int m = w.op(T::Multiply, col, { { d }, { pHeight } });
        return w.op(T::Multiply, col, { { m }, { scale } });
    };

    // ── Painted weights (column 6, read here: the layer gates below need them) ─
    // The landscape's painted weightmap, read through the engine's own Landscape Layer
    // Blend node fed unit vectors: input k = (1,0,0) / (0,1,0) / (0,0,1) makes channel
    // x / y / z of the blended result BE layer k's weight. Two nodes carry the five
    // painted layers; a texel that sums to nothing falls back to input 0 = (0,0,0) =
    // "no paint", i.e. fully automatic. (What the weights do: column 6 below.)
    const int none = w.node(T::ConstColor, 6);
    { MatGraphNode* c = r.graph.findNode(none); c->p[0] = c->p[1] = c->p[2] = 0.0f; }
    auto unit = [&](int axis) {
        const int n = w.node(T::ConstColor, 6);
        MatGraphNode* c = r.graph.findNode(n);
        c->p[0] = c->p[1] = c->p[2] = 0.0f;
        c->p[axis] = 1.0f;
        return n;
    };
    const int ux = unit(0), uy = unit(1), uz = unit(2);
    // One source per layer, in kAutoLandscapePaintLayerNames order.
    auto layerBlend = [&](std::initializer_list<int> perLayer, int col) {
        const int n = w.node(T::LandscapeLayerBlend, col);
        r.graph.findNode(n)->s = group.paintLayerNames;
        int pin = 0;
        for (int src : perLayer) r.graph.connect(src, 0, n, pin++);
        return n;
    };
    //                                     Auto  Grass Dirt  Rock  Snow  Puddles Path  Water
    const int wA = layerBlend({ none, ux, uy, uz, none, none, none, none }, 6);  // (grass, dirt, rock)
    const int wB = layerBlend({ none, none, none, none, ux, uy, uz, none }, 6);  // (snow, puddles, path)
    const int wC = layerBlend({ none, none, none, none, none, none, none, ux }, 6); // (water, -, -)
    const int wASplit = w.op(T::SplitRGBA, 6, { { wA } });
    const int wBSplit = w.op(T::SplitRGBA, 6, { { wB } });
    const int wCSplit = w.op(T::SplitRGBA, 6, { { wC } });
    const int mG = wASplit, mD = wASplit, mR = wASplit, mS = wBSplit, mP = wBSplit, mPath = wBSplit, mWater = wCSplit;

    // ── Layer gates: read a layer only where it can have weight ──────────────
    // Each of Dirt, Rock and Snow sits behind an If whose condition is an UPPER
    // bound of its automatic weight: the ramp's input with the height bias at its
    // largest (|hA - hB| <= 1, so the bias is at most Height Blend x scale, the
    // same product in the same order as heightBias), or a painted weight. Where the
    // condition fails the weight is exactly 0 whatever the layer's texels hold, so
    // reading zeros instead changes no pixel; the If is a real branch, so the 9
    // bombed taps of the layer (albedo, normal, mask x 3 hexes) are not run there.
    // Grass has no gate of its own (it is the ground everything else lies on); its variants and Dirt's
    // are each read only inside their noise patches (byPatch). The mask views
    // are not gated: they are the automatic masks alone and read no weightmap. Snow has no gate
    // either: it is a function call, which the code generator never moves into a branch (a
    // function body is not branch-pure), so an If around it would only be a mix().
    auto possible = [&](Wire::Src x, int biasMax, int e0, int paint, int paintPin, int col) {
        const int upper = w.op(T::Add, col, { x, { biasMax } });
        const int can   = w.op(T::Greater, col, { { upper }, { e0 } });
        const int drawn = w.op(T::Greater, col, { { paint, paintPin }, { zero } });
        return w.op(T::Or, col, { { can }, { drawn } });
    };
    // Path and Water have no automatic rule: they are read only where they are painted.
    gate(path,    w.op(T::Greater, 6, { { mPath, 2 },  { zero } }), 6);
    gate(pebbles, w.op(T::Greater, 6, { { mWater, 0 }, { zero } }), 6);

    // ── Ground: grass, dirt patches, dirt belt below the rock (column 3) ─────
    const int invDirt  = w.op(T::Divide, 3, { { one }, { pDirtSize } });
    const int dirtFbm  = w.op(T::Fbm, 3, { { xz }, { invDirt } });
    // Integer hash: the float heHash21 differs per driver at world-space lattice
    // indices (blocky patches on D3D12/Vulkan, Thema 158 Schritt 7/8).
    r.graph.findNode(dirtFbm)->p[0] = 1.0f;
    const int tenth    = w.constF(0.1f, 3);
    // fBm sits around 0.5 (range ~0.1..0.85): edge = 0.75 − 0.5 × amount.
    const int half     = w.constF(0.5f, 3);
    const int amtHalf  = w.op(T::Multiply, 3, { { pDirtAmt }, { half } });
    const int edgeBase = w.constF(0.75f, 3);
    const int dirtE0   = w.op(T::Subtract, 3, { { edgeBase }, { amtHalf } });
    const int beltE0   = w.op(T::Subtract, 3, { { pRockSlope }, { pRockBlend } });
    {
        // Dirt: the noise patches (bias scale 0.1), the belt below the rock (no bias), or paint.
        const int noiseCan = possible({ dirtFbm }, w.op(T::Multiply, 3, { { pHeight }, { tenth } }), dirtE0, mD, 1, 3);
        const int beltCan  = w.op(T::Greater, 3, { { r.slope }, { beltE0 } });
        const int dirtCan  = w.op(T::Or, 3, { { noiseCan }, { beltCan } });
        dirt = byPatch(dirtV, gated ? dirtCan : -1, 3);
    }
    const int dirtT    = w.op(T::Add, 3, { { dirtFbm }, { heightBias(dirt.height, 2, grass.height, 2, tenth, 3) } });
    const int dirtW    = w.constF(0.06f, 3);
    const int dirtNoise = w.ramp(dirtE0, dirtW, { dirtT }, 3);
    const int dirtBelt = w.ramp(beltE0, pRockBlend, { r.slope }, 3);
    const int dirtSum  = w.op(T::Add, 3, { { dirtNoise }, { dirtBelt } });
    r.dirtMask = w.op(T::Saturate, 3, { { dirtSum } });
    const Surface ground = blend({ grass.albedo, grass.normal, grass.mask }, dirt, r.dirtMask, 3);
    const int groundSplit = w.op(T::SplitRGBA, 3, { { ground.mask } });

    // ── Rock on the slopes (column 4) ────────────────────────────────────────
    const int rockCan = possible({ r.slope }, w.op(T::Multiply, 4, { { pHeight }, { pRockBlend } }), pRockSlope, mR, 2, 4);
    if (!group.rockBySize)
        gate(rock, rockCan, 4);
    else
    {
        // Small stones on gentle rock slopes, medium rock between, large rock on steep faces: two slope
        // ramps, small -> medium halfway between Rock Slope and Boulder Slope, medium -> large at Boulder
        // Slope, both over Rock Blend. Each size's read sits behind an If on an upper bound of its own
        // weight: its ramp's range widened by the largest height bias plus 0.01 (a float rounding margin;
        // a read that is not needed costs nothing but time), and only where rock can show at all (rockCan,
        // which includes paint). The size is a property of the slope, so painted rock gets it the same way.
        const int half2    = w.constF(0.5f, 4);
        const int eps0     = w.constF(0.01f, 4);
        const int midSum   = w.op(T::Add, 4, { { pRockSlope }, { pBoulderSlope } });
        const int midSlope = w.op(T::Multiply, 4, { { midSum }, { half2 } });
        // Which size shows is not a slope line: two noises move it (the slow factor above and a finer offset),
        // and the two rocks' height maps bend the edge like every other transition (heightBias, at half the
        // strength: the gates below widen by it, and a wide band reads all three sizes).
        const int sizeWob  = w.op(T::Multiply, 4, { { w.op(T::Subtract, 4, { { worldFbm(7.0f) }, { halfC } }) },
                                                    { w.op(T::Multiply, 4, { { pBreakup }, { w.constF(0.3f, 4) } }) } });
        const int sizeIn   = w.op(T::Add, 4, { { rockSlopeIn }, { sizeWob } });
        const int sizeBias = w.op(T::Multiply, 4, { { pRockBlend }, { half2 } });
        const int biasMax  = w.op(T::Multiply, 4, { { pHeight }, { sizeBias } });
        const int eps      = w.op(T::Add, 4, { { eps0 }, { biasMax } });   // the gates' margin: rounding + the largest bias
        // Small stones: until the medium ramp has closed.
        const int midEnd   = w.op(T::Add, 4, { { w.op(T::Add, 4, { { midSlope }, { pRockBlend } }) }, { eps } });
        const int smallCan = w.op(T::And, 4, { { rockCan }, { w.op(T::Less, 4, { { sizeIn }, { midEnd } }) } });
        // Medium: from where the medium ramp opens until the large one has closed.
        const int midBeg   = w.op(T::Subtract, 4, { { midSlope }, { eps } });
        const int bigEnd   = w.op(T::Add, 4, { { w.op(T::Add, 4, { { pBoulderSlope }, { pRockBlend } }) }, { eps } });
        const int mediumCan = w.op(T::And, 4, { { rockCan },
            { w.op(T::And, 4, { { w.op(T::Greater, 4, { { sizeIn }, { midBeg } }) },
                                { w.op(T::Less, 4, { { sizeIn }, { bigEnd } }) } }) } });
        // Large: from where the large ramp opens.
        const int bigBeg   = w.op(T::Subtract, 4, { { pBoulderSlope }, { eps } });
        const int largeCan = w.op(T::And, 4, { { rockCan }, { w.op(T::Greater, 4, { { sizeIn }, { bigBeg } }) } });
        gate(rockSmall,  smallCan,  4);
        gate(rockMedium, mediumCan, 4);
        gate(rockLarge,  largeCan,  4);
        const int tMid = w.ramp(midSlope, pRockBlend, { w.op(T::Add, 4, { { sizeIn },
                             { heightBias(rockMedium.height, 2, rockSmall.height, 2, sizeBias, 4) } }) }, 4);
        const Surface sm = blend({ rockSmall.albedo, rockSmall.normal, rockSmall.mask }, rockMedium, tMid, 4);
        const int smSplit = w.op(T::SplitRGBA, 4, { { sm.mask } });
        const int tBig = w.ramp(pBoulderSlope, pRockBlend, { w.op(T::Add, 4, { { sizeIn },
                             { heightBias(rockLarge.height, 2, smSplit, 2, sizeBias, 4) } }) }, 4);
        const Surface sl = blend(sm, rockLarge, tBig, 4);
        rock.albedo = sl.albedo;
        rock.normal = sl.normal;
        rock.mask   = sl.mask;
        rock.height = w.op(T::SplitRGBA, 4, { { rock.mask } }); // pin 2 = B = height
    }
    const int rockT = w.op(T::Add, 4, { { r.slope },
                                        { heightBias(rock.height, 2, groundSplit, 2, pRockBlend, 4) } });
    r.rockMask = w.ramp(pRockSlope, pRockBlend, { rockT }, 4);
    const Surface s1 = blend(ground, rock, r.rockMask, 4);
    // The height the snow's transition is biased against: the ground's blended relief (the arrays' mask B). The live
    // part of the RVT material cannot see it (a Read gives back colour, normal, roughness and AO), so there the ground
    // counts as the middle of the relief range and only the snow's own height bends the edge.
    const int s1Split = rvt ? w.constF(0.5f, 4) : w.op(T::SplitRGBA, 4, { { s1.mask } });
    const int s1SplitPin = rvt ? 0 : 2;

    // ── Snow above a height, not on cliffs (column 5) ────────────────────────
    const int snowT  = w.op(T::Add, 5, { { wsplit, 1 },
                                         { heightBias(snow.height, 2, s1Split, s1SplitPin, pSnowBlend, 5) } });
    const int snowHi = w.ramp(pSnowH, pSnowBlend, { snowT }, 5);
    const int cliffW = w.constF(0.1f, 5);
    const int cliff  = w.ramp(pSnowSlope, cliffW, { r.slope }, 5);
    const int holds  = w.op(T::OneMinus, 5, { { cliff } });
    r.snowMask = w.op(T::Multiply, 5, { { snowHi }, { holds } });
    // The weather's snow on top of the height snow: MF_WeatherSnow turns the Weather
    // details panel's Snow Cover slider into a coverage by slope (cliffs stay bare) and by
    // the layers' height maps (snow settles in the snow texture's high texels first). The
    // two add as probabilities, a + b - a*b, so neither can push the other past 1.
    // r.snowMask stays the HEIGHT snow alone — the mask views and the witness read it, and
    // they must not depend on the scene's weather. The snow surface's Height output feeds its
    // bias (snowT) and is the one output of MF_ProceduralSnow that reads no weather input.
    const int snowCall = w.node(T::FunctionCall, 5);
    r.graph.findNode(snowCall)->s = kWeatherSnowFunctionPath;
    r.graph.connect(r.slope, 0, snowCall, 0);                       // Slope
    r.graph.connect(pSnowSlope, 0, snowCall, 1);                    // Max Slope
    r.graph.connect(heightBias(snow.height, 2, s1Split, s1SplitPin, one, 5), 0, snowCall, 2);  // Height Bias
    const int weatherSnow = snowCall;                               // pin 0 = Snow
    const int snowBoth = w.op(T::Multiply, 5, { { r.snowMask }, { weatherSnow, 0 } });
    const int snowSum  = w.op(T::Add, 5, { { r.snowMask }, { weatherSnow, 0 } });
    const int snowAny  = w.op(T::Subtract, 5, { { snowSum }, { snowBoth } });
    // RVT: the page holds the ground without snow (the live part lays it over the Read); the auto-surface entries of the
    // painted blend below are then the ground itself.
    const Surface s2 = rvt ? s1 : blend(s1, snow, snowAny, 5);

    // ── Painted layers (column 6) ────────────────────────────────────────────
    // Everything above is the AUTOMATIC distribution (s2). The landscape's painted
    // weightmap sits on top of it: layer 0 "Auto" is what an unpainted terrain reads
    // (the engine's 1x1 (1,0,0,0) default), so a fresh landscape looks exactly as
    // before, and painting Grass / Dirt / Rock / Snow / Puddles / Path / Water moves weight
    // from Auto to that layer — painting Auto again hands the spot back to the automatic
    // rules. Path and Water have no automatic rule of their own (Thema 329): weight 0 until
    // painted. The weights of a texel sum to 1, so the final surface is
    //     Auto x s2 + Grass x grass + Dirt x dirt + Rock x rock + Snow x snow + Path x path + Water x pebbles
    // and Puddles is not a surface but the strength of the water overlay below.
    //
    // The weights are read through the engine's own Landscape Layer Blend node, fed
    // unit vectors: input k = (1,0,0) / (0,1,0) / (0,0,1) makes channel x / y / z of
    // the blended result BE layer k's weight. Three nodes carry the seven painted
    // layers (Path rides wB's third slot, Water is alone in wC); a texel that sums to
    // nothing falls back to input 0 = (0,0,0) = "no paint", i.e. fully automatic.
    const int sumGD    = w.op(T::Add, 6, { { mG, 0 }, { mD, 1 } });
    const int sumRS    = w.op(T::Add, 6, { { mR, 2 }, { mS, 0 } });
    const int sumPathW = w.op(T::Add, 6, { { mPath, 2 }, { mWater, 0 } });
    const int sumAll   = w.op(T::Add, 6, { { w.op(T::Add, 6, { { sumGD }, { sumRS } }) }, { sumPathW } });
    // How much of the AUTOMATIC PUDDLES survives painted ground. A puddle is a thin
    // wet/glossy film, and a film left at half strength over ground the user has painted
    // over reads as a leftover sheen, not as "half painted". So it dies three times as fast
    // as the surface under it is replaced: a third of the way painted over, the automatic
    // puddle is gone. (The surface itself keeps the plain weights, see the blends below.)
    const int three     = w.constF(3.0f, 6);
    const int groundHit = w.op(T::Saturate, 6, { { w.op(T::Multiply, 6, { { sumAll }, { three } }) } });
    const int puddleKeep = w.op(T::OneMinus, 6, { { groundHit } });

    // The surface the painted weights make of it: one blend per channel set. The
    // Puddles input is s2 again — puddles change what lies on the ground, not the
    // ground, so their share keeps the automatic surface underneath.
    // (RVT: the painted Snow layer's entry is the ground too; its share lies as snow over the Read, live.)
    const LayerReads snowEntry = rvt ? LayerReads{ s2.albedo, s2.normal, s2.mask, s2.mask } : snow;
    const int mixAlbedo = layerBlend({ s2.albedo, grass.albedo, dirt.albedo, rock.albedo,
                                       snowEntry.albedo, s2.albedo, path.albedo, pebbles.albedo }, 6);
    const int mixNormal = layerBlend({ s2.normal, grass.normal, dirt.normal, rock.normal,
                                       snowEntry.normal, s2.normal, path.normal, pebbles.normal }, 6);
    const int mixMask   = layerBlend({ s2.mask, grass.mask, dirt.mask, rock.mask,
                                       snowEntry.mask, s2.mask, path.mask, pebbles.mask }, 6);
    Surface s3{ mixAlbedo, mixNormal, mixMask };
    if (rvt)
    {
        // ── RVT Write: the baked base (column 9) ─────────────────────────────
        // Colour, normal, roughness and AO of the blended ground. The weights, the arrays, the bombing and the slope are
        // all upstream of this node: they are what a page is painted from (matSplitRvt cuts one page per pin). Height
        // and Mask stay unconnected: a Read does not give them back.
        const int baseN  = w.op(T::Normalize3, 9, { { mixNormal } });
        const int baseM  = w.op(T::SplitRGBA, 9, { { mixMask } });
        r.rvtWrite = w.node(T::RvtWrite, 9);
        r.graph.findNode(r.rvtWrite)->s = kAutoLandscapeRvtName;
        r.graph.connect(mixAlbedo, 0, r.rvtWrite, kRvtWriteBaseColorPin);
        r.graph.connect(baseN,     0, r.rvtWrite, kRvtWriteNormalPin);
        r.graph.connect(baseM,     1, r.rvtWrite, kRvtWriteRoughnessPin);
        r.graph.connect(baseM,     0, r.rvtWrite, kRvtWriteAOPin);

        // ── RVT Read and everything after it, live (column 10) ───────────────
        r.rvtRead = w.node(T::RvtRead, 10);
        r.graph.findNode(r.rvtRead)->s = kAutoLandscapeRvtName;
        const int mid = w.constF(0.5f, 10);
        s3.albedo = w.op(T::Reroute, 10, { { r.rvtRead, kRvtReadBaseColorPin } });
        s3.normal = w.op(T::Reroute, 10, { { r.rvtRead, kRvtReadNormalPin } });
        s3.mask   = w.op(T::Combine3, 10, { { r.rvtRead, kRvtReadAOPin }, { r.rvtRead, kRvtReadRoughnessPin }, { mid } });
        // The ground's shares as the painted weights give them (the same two Layer Blend nodes the page reads):
        // what the paint leaves to the automatic rules.
        const int sumGDR   = w.op(T::Add, 10, { { w.op(T::Add, 10, { { mG, 0 }, { mD, 1 } }) }, { mR, 2 } });
        const int sumGDRS  = w.op(T::Add, 10, { { sumGDR }, { mS, 0 } });
        const int paintedS = w.op(T::Saturate, 10, { { w.op(T::Add, 10, { { sumGDRS }, { sumPathW } }) } });
        const int autoShare = w.op(T::OneMinus, 10, { { paintedS } });
        if (sandLive.albedo)
        {
            // The sand's ripples over the baked plain sand, by the sand's share of the ground: painted grass plus what
            // the automatic rules leave to role 0 (neither dirt patches nor rock), recomputed from the slope and the
            // dirt noise alone. The page blends by the layers' heights as well, so a thin band at the transitions can differ.
            const int dirtNoiseL = w.ramp(dirtE0, dirtW, { dirtFbm }, 10);
            const int dirtL      = w.op(T::Saturate, 10, { { w.op(T::Add, 10, { { dirtNoiseL }, { dirtBelt } }) } });
            const int rockL      = w.ramp(pRockSlope, pRockBlend, { r.slope }, 10);
            const int groundL    = w.op(T::Multiply, 10, { { w.op(T::OneMinus, 10, { { dirtL } }) },
                                                           { w.op(T::OneMinus, 10, { { rockL } }) } });
            int share = w.op(T::Saturate, 10, { { w.op(T::Add, 10, { { mG, 0 },
                                                                      { w.op(T::Multiply, 10, { { autoShare }, { groundL } }) } }) } });
            if (mixed)
            {
                const int limit  = w.constF(2.5f, 10);
                const int desA   = w.op(T::Greater, 10, { { pick, 0 }, { limit } });
                const int desB   = w.op(T::Greater, 10, { { pick, 1 }, { limit } });
                const int desert = w.op(T::Lerp, 10, { { desB }, { desA }, { pickMix, 2 } });
                share = w.op(T::Multiply, 10, { { share }, { desert } });
            }
            s3 = blend(s3, sandLive, share, 10);
        }
        // Snow over it: the height and slope snow (r.snowMask is its automatic part), the weather's, and the painted
        // Snow layer's share.
        const int snowF = w.op(T::Saturate, 10, { { w.op(T::Add, 10, { { mS, 0 },
                                                  { w.op(T::Multiply, 10, { { autoShare }, { snowAny } }) } }) } });
        s3 = blend(s3, snow, snowF, 10);
    }

    // ── Puddles: flat ground in the minima of a noise field (column 7) ───────
    // Water thins out over a WIDE slope band (a fifth of the limit up to the limit),
    // not over a hair of it: with the band at 0.5..1 x the limit a puddle ended on a
    // hard line wherever the ground tilted past it and read as cut off at every bank.
    // That is only the AUTOMATIC water; a painted puddle ignores the slope.
    const int fifth    = w.constF(0.2f, 7);
    const int fadeFrom = w.op(T::Multiply, 7, { { pPudSlope }, { fifth } });
    const int steep    = w.op(T::Smoothstep, 7, { { fadeFrom }, { pPudSlope }, { r.slope } });
    const int noSnow   = w.op(T::OneMinus, 7, { { r.snowMask } });
    const int flat     = w.op(T::OneMinus, 7, { { steep } });
    r.flatMask = w.op(T::Multiply, 7, { { flat }, { noSnow } });
    // The water level AND the hollow size come from the WEATHER: MF_WeatherPuddles turns the Weather details
    // panel's Puddles slider (0..1) into a fraction of "Puddle Amount", the level at
    // slider 1; "Size" is the panel's Puddle Size in metres. Slider 0 = no hollow reaches the surface = no automatic puddles at all.
    const int puddleCall = w.node(T::FunctionCall, 7);
    r.graph.findNode(puddleCall)->s = kWeatherPuddlesFunctionPath;
    r.graph.connect(pPudAmt, 0, puddleCall, 0);                      // Max Water Level
    // A second field, decorrelated from the dirt patches by an offset.
    const int offs   = w.node(T::ConstVec2, 7);
    r.graph.findNode(offs)->p[0] = 173.1f;
    r.graph.findNode(offs)->p[1] = 419.7f;
    const int xzOff  = w.op(T::Add, 7, { { xz }, { offs } });
    // Hollow size in metres from the weather (MF_WeatherPuddles "Size", the panel's Puddle Size).
    const int invPud = w.op(T::Divide, 7, { { one }, { puddleCall, 3 } });
    const int basin  = w.op(T::Fbm, 7, { { xzOff }, { invPud } });
    r.graph.findNode(basin)->p[0] = 1.0f; // integer hash, see dirtFbm
    const int depth  = w.op(T::Subtract, 7, { { puddleCall, 0 }, { basin } });  // > 0 inside a hollow
    // Wet rim: from 0.06 below the water line up to it. The damp film is NOT cut at the
    // water's own slope limit: the ground beside a puddle stays damp up the bank, and it
    // fades over a band wider than the water's ("Puddle Max Slope" x 0.2 up to
    // x 2). It is the same hollow-shaped patch, so its edge follows the noise, and the
    // step from dark water to dry ground is a dark -> damp -> dry gradient, not one line.
    const int rimW   = w.constF(0.06f, 7);
    const int negRim = w.constF(-0.06f, 7);
    const int rim    = w.ramp(negRim, rimW, { depth }, 7);
    const int twoL      = w.op(T::Multiply, 7, { { pPudSlope }, { w.constF(2.0f, 7) } });
    const int dampSteep = w.op(T::Smoothstep, 7, { { fadeFrom }, { twoL }, { r.slope } });
    const int dampHolds = w.op(T::OneMinus, 7, { { dampSteep } });
    r.wetMask = w.op(T::Multiply, 7, { { w.op(T::Multiply, 7, { { rim }, { dampHolds } }) }, { noSnow } });
    // Water fills the low texels of the ground below first (its height map, the
    // blended B channel of everything under the puddle). The AUTOMATIC surface s2
    // is used here, not the painted mix: the masks stay a pure function of the
    // terrain, so the mask views (and the witness) need no weightmap.
    // (RVT: the live part has no ground relief to bias the water level with; the term is at most +-0.02 and drops.)
    int s2Split = -1, midH = -1, hBias2 = -1;
    if (!rvt)
    {
        s2Split = w.op(T::SplitRGBA, 7, { { s2.mask } });
        midH    = w.constF(0.5f, 7);
    }
    const int k004   = w.constF(0.04f, 7);
    if (!rvt)
    {
        const int hOff   = w.op(T::Subtract, 7, { { s2Split, 2 }, { midH } });
        const int hBias  = w.op(T::Multiply, 7, { { hOff }, { pHeight } });
        hBias2 = w.op(T::Multiply, 7, { { hBias }, { k004 } });
    }
    // The slope does not multiply the water away (that cut every puddle along a slope
    // contour, a clean arc wherever a hollow ran into a bank). It LOWERS THE WATER LEVEL
    // instead: the tilted ground holds less, so a puddle shrinks towards the deepest part
    // of its hollow and ends on the noise's own contour, and at "Puddle Max Slope" the
    // level has dropped by (level + 0.2), below every hollow, which is none left. Water
    // against a wall of a bank can still end on a straight line, but then it is the bank.
    const int shiftK = w.op(T::Add, 7, { { puddleCall, 0 }, { w.constF(0.2f, 7) } });
    const int shift  = w.op(T::Multiply, 7, { { steep }, { shiftK } });
    const int depthW = w.op(T::Subtract, 7, { { depth }, { shift } });
    const int waterT = rvt ? depthW : w.op(T::Subtract, 7, { { depthW }, { hBias2 } });
    const int water  = w.ramp(zero, k004, { waterT }, 7);
    r.waterMask = w.op(T::Multiply, 7, { { water }, { noSnow } });

    // The strength the overlay is applied with: the automatic puddle where the
    // terrain is left to the automatic rules, plus whatever was painted (a painted
    // puddle is water whatever the slope). Unpainted: puddleKeep = 1, mP = 0 → the
    // automatic masks unchanged.
    // Weather snow lies over a puddle like it lies over everything else: it takes the
    // automatic water and its wet rim with it.
    const int notSnowed     = w.op(T::OneMinus, 7, { { weatherSnow, 0 } });
    const int keepAuto      = w.op(T::Multiply, 7, { { puddleKeep }, { notSnowed } });
    const int wetAutoPart   = w.op(T::Multiply, 7, { { r.wetMask },   { keepAuto } });
    const int waterAutoPart = w.op(T::Multiply, 7, { { r.waterMask }, { keepAuto } });
    const int wetF   = w.op(T::Saturate, 7, { { w.op(T::Add, 7, { { wetAutoPart },   { mP, 1 } }) } });
    const int waterF = w.op(T::Saturate, 7, { { w.op(T::Add, 7, { { waterAutoPart }, { mP, 1 } }) } });

    // ── Puddles as an overlay on the ground below (column 8) ─────────────────
    // No layer of its own: wet soil is the same soil, darker and smoother.
    //   wet rim  albedo x 0.6, roughness x 0.5; normal, AO and the texture untouched
    //   water    albedo x 0.35 of the DRY ground, roughness 0.05, a LEVEL normal (straight up):
    //            standing water is horizontal whatever the bank under it does, and the
    //            tilted terrain normal made a sliver of water at a slope's foot mirror the
    //            sky like a tilted pane
    const int wetDark = w.constF(0.6f, 8);
    const int wetA    = w.op(T::Multiply, 8, { { s3.albedo }, { wetDark } });
    const int albedoW = w.op(T::Lerp, 8, { { s3.albedo }, { wetA }, { wetF } });
    const int dark    = w.constF(0.35f, 8);
    const int darkA   = w.op(T::Multiply, 8, { { s3.albedo }, { dark } });
    const int albedo  = w.op(T::Lerp, 8, { { albedoW }, { darkA }, { waterF } });
    const int upN = w.node(T::ConstColor, 8);
    {
        MatGraphNode* c = r.graph.findNode(upN);
        c->p[0] = 0.0f; c->p[1] = 1.0f; c->p[2] = 0.0f;
    }
    const int nWater  = w.op(T::Lerp, 8, { { s3.normal }, { upN }, { waterF } });
    const int normal  = w.op(T::Normalize3, 8, { { nWater } });
    const int mSplit  = w.op(T::SplitRGBA, 8, { { s3.mask } });
    const int wetRgh  = w.constF(0.5f, 8);
    const int roughW  = w.op(T::Multiply, 8, { { mSplit, 1 }, { wetRgh } });
    const int roughD  = w.op(T::Lerp, 8, { { mSplit, 1 }, { roughW }, { wetF } });
    const int glossy  = w.constF(0.05f, 8);
    const int rough   = w.op(T::Lerp, 8, { { roughD }, { glossy }, { waterF } });

    // ── Output (column 9) ────────────────────────────────────────────────────
    r.output = w.node(T::Output, 9);
    if (view == AutoLandscapeView::Lit)
    {
        r.graph.connect(albedo, 0, r.output, kMatOutputBaseColorPin);
        r.graph.connect(rough, 0, r.output, kMatOutputRoughnessPin);
        r.graph.connect(normal, 0, r.output, kMatOutputNormalPin);
        r.graph.connect(mSplit, 0, r.output, kMatOutputAOPin);
        const int metal = w.constF(0.0f, 8);
        r.graph.connect(metal, 0, r.output, kMatOutputMetallicPin);
        if (displacement)
        {
            // The relief of the blended texture, in metres, along the surface normal. The domain stage
            // reads the arrays at mip 0 (no derivatives there), like every texture node in it.
            const int mid    = w.constF(0.5f, 8);
            const int metres = w.constF(kAutoLandscapeDisplacementMetres, 8);
            const int rel    = w.op(T::Subtract, 8, { { mSplit, 2 }, { mid } });
            const int disp   = w.op(T::Multiply, 8, { { rel }, { metres } });
            r.graph.connect(disp, 0, r.output, kMatOutputDisplacementPin);
            MatTessSettings tess;
            tess.maxFactor       = 8.0f;
            tess.fadeNear        = 15.0f;
            tess.fadeFar         = 90.0f;
            tess.maxDisplacement = kAutoLandscapeDisplacementMetres * 0.5f;
            r.graph.findNode(r.output)->tess = tess;
        }
    }
    else if (view == AutoLandscapeView::BaseColor)
    {
        r.graph.findNode(r.output)->p[0] = 0.0f; // unlit: the frame IS the albedo
        r.graph.connect(albedo, 0, r.output, kMatOutputBaseColorPin);
    }
    else if (view == AutoLandscapeView::Normal || view == AutoLandscapeView::Surface)
    {
        r.graph.findNode(r.output)->p[0] = 0.0f; // unlit: the frame IS the lighting inputs
        int dbg = 0;
        if (view == AutoLandscapeView::Normal)
        {
            const int m = w.op(T::Multiply, 8, { { normal }, { half } });
            dbg = w.op(T::Add, 8, { { m }, { half } });
        }
        else
            dbg = w.op(T::Combine3, 8, { { mSplit, 0 }, { rough }, { zero } });
        r.graph.connect(dbg, 0, r.output, kMatOutputBaseColorPin);
    }
    else
    {
        r.graph.findNode(r.output)->p[0] = 0.0f; // unlit: the frame IS the masks
        const bool rsw = view == AutoLandscapeView::MasksRockSnowWater;
        const int dbg = w.op(T::Combine3, 8, { { rsw ? r.rockMask : r.dirtMask },
                                               { rsw ? r.snowMask : r.wetMask },
                                               { rsw ? r.waterMask : r.flatMask } });
        r.graph.connect(dbg, 0, r.output, kMatOutputBaseColorPin);
    }
    return r;
}
} // namespace HE
