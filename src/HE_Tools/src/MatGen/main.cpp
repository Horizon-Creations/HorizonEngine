// mat_gen — generates the engine's built-in MATERIALS as loose .hasset assets,
// written via ContentManager::saveAsset so the byte layout is identical to
// editor-authored materials.
//
// Usage:  mat_gen <output-dir>
//   <output-dir> is the folder the .hasset files are written into (e.g.
//   EditorDeps/EngineContent/Materials). It is used verbatim as the
//   ContentManager content root, and each material is saved under "<Name>.hasset".
//
// The bargain mesh_gen, widget_gen and matfn_gen make: output is deterministic
// (every material gets a stable, well-known UUID), the results are COMMITTED,
// and this is not part of the normal build graph. A material lives in
// EngineContent and not as a mem:// default because only a FILE shows up in the
// Content Browser and the Inspector's material picker, and only a file ships
// with an exported game (docs/water-shader-plan.md §1, §4).
//
// ── The file carries the generated shader, not only the graph ────────────────
// The graph is the source of truth, and the editor regenerates the shader from
// it on every load. The PACKER does not: HpakWriter ships the baked fragment,
// parameter block and approximations that are in the file. A file holding only
// the graph would therefore ship as the plain PBR uber-shader. So every material
// is saved, loaded back through a fresh ContentManager — which runs
// regenerateMaterialFromGraph, the editor's own load path — and saved again.
//
// ── Failing, not warning ─────────────────────────────────────────────────────
// matfn_gen warns and leaves the failure to the test. Here the generator fails
// itself on the mistake the codegen hides best: a Param node past the 16-slot
// budget is baked as a literal (MaterialGraph.cpp, paramSlot), and a Param node
// nothing reads is never emitted at all. Either way a knob vanishes from the
// Inspector without a word, so the exposed set is compared to the list the
// material promises, name for name.
//
// A note on types, the same one matfn_gen makes: the maths nodes are Vec3 in and
// Vec3 out, so a scalar chain runs as a splatted vec3 and a Float pin takes .x.

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/DefaultAssets.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>
#include <MaterialGraph/WeatherMaterialFunctions.h>
#include <MaterialGraph/UIEffectMaterials.h>
#include <Physics/WaterWaves.h>
#include <Types/UUID.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
using namespace HE;

// Well-known UUID base for the built-in materials. `hi` stays far below the
// version-4 bit pattern UUID::generate() enforces and clear of the DefaultAssets
// sentinels, mesh_gen's 0x100, widget_gen's 0x200 and matfn_gen's 0x300 block.
// Not 0x400: landscape_tex_gen owns 0x400..0x41F, and one UUID names ONE asset in
// the ContentManager (Water used to be {0x400, 1} next to T_Landscape_Grass_Albedo).
constexpr uint64_t kMatBaseHi = 0x0000000000000600ULL;
static_assert(kEngineWaterMaterialId.hi == kMatBaseHi + 0 && kEngineWaterMaterialId.lo == 1,
              "Water is entry 0 of the 0x600 block — DefaultAssets.h must agree");
static_assert(kEngineWaterSprayMaterialId.hi == kMatBaseHi + 2 && kEngineWaterSprayMaterialId.lo == 1,
              "WaterSpray is entry 2 of the 0x600 block — DefaultAssets.h must agree");
static_assert(kEngineWaterFoamMaterialId.hi == kMatBaseHi + 3 && kEngineWaterFoamMaterialId.lo == 1,
              "WaterFoam is entry 3 of the 0x600 block — DefaultAssets.h must agree");

constexpr float kColStep = 230.0f;
constexpr float kRowStep = 110.0f;

constexpr float kPi       = 3.14159265f;
constexpr float kTau      = 6.28318531f;
constexpr float kHalfPi   = 1.57079633f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kE        = 2.71828183f;

using T = MatNodeType;

// An output pin: node id + which of its outputs. Every node but Split RGBA has
// one, so a bare node id converts.
struct Pin
{
    int n = 0, p = 0;
    Pin() = default;
    Pin(int node, int pin = 0) : n(node), p(pin) {}
};

// ── The builder ──────────────────────────────────────────────────────────────
// MaterialGraph with shorter names and a canvas position per node — not a
// second graph model. A failed link is remembered rather than ignored: connect()
// refuses an out-of-range pin, and a graph that silently lost a wire still
// generates a shader, just the wrong one.
struct Mb
{
    MaterialGraph g;
    bool ok = true;

    int node(T type, float col, float row)
    {
        return g.addNode(type, col * kColStep, row * kRowStep);
    }

    void link(Pin src, int dst, int dstPin)
    {
        if (!g.connect(src.n, src.p, dst, dstPin))
        {
            std::fprintf(stderr, "  link %d.%d -> %d.%d refused\n", src.n, src.p, dst, dstPin);
            ok = false;
        }
    }

    // A baked literal: a constant of the MATERIAL (a tau, an epsilon, a shape
    // factor), never a knob — a knob is a Param node.
    int k(float v, float col, float row)
    {
        const int id = node(T::ConstFloat, col, row);
        g.findNode(id)->p[0] = v;
        return id;
    }

    int un(T type, Pin a, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        return id;
    }

    int op(T type, Pin a, Pin b, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        link(b, id, 1);
        return id;
    }

    int op3(T type, Pin a, Pin b, Pin c, float col, float row)
    {
        const int id = node(type, col, row);
        link(a, id, 0);
        link(b, id, 1);
        link(c, id, 2);
        return id;
    }

    // Fractal noise on the integer hash (heFbmI): the float hash of the plain Fbm
    // node loses its low bits at large world coordinates and rounds differently
    // per GPU, which a water surface made of nothing BUT noise slopes would show.
    // The integer hash gives the same field on all five backends.
    int fbm(Pin uv, Pin scale, float col, float row)
    {
        const int id = op(T::Fbm, uv, scale, col, row);
        g.findNode(id)->p[0] = 1.0f;
        return id;
    }

    // Balanced sum: a long left-leaning Add chain would make the codegen's
    // recursion (emitNode, one frame per level) as deep as the term count.
    Pin sum(std::vector<Pin> v, float col, float row)
    {
        while (v.size() > 1)
        {
            std::vector<Pin> next;
            for (size_t i = 0; i + 1 < v.size(); i += 2)
                next.push_back(Pin{ op(T::Add, v[i], v[i + 1], col, row + 0.5f * static_cast<float>(i)) });
            if (v.size() & 1) next.push_back(v.back());
            v = next;
            col += 1.0f;
        }
        return v.front();
    }

    // An exposed parameter. Group and tooltip travel with the slot into the
    // material (graphParamGroups / graphParamTooltips) — the Material Editor's
    // panel shows them today, so the meaning of a packed Vec4's components is
    // written down where a user can find it. A Float gets a slider range.
    int param(T type, const char* name, std::initializer_list<float> v,
              const char* group, const char* tip, float row,
              float sliderMin = 0.0f, float sliderMax = 0.0f)
    {
        const int id = node(type, 0, row);
        MatGraphNode& n = *g.findNode(id);
        n.s       = name;
        n.group   = group;
        n.tooltip = tip;
        int i = 0;
        for (float f : v) n.p[i++] = f;
        if (type == T::ParamFloat) { n.p[1] = sliderMin; n.p[2] = sliderMax; }
        return id;
    }

    void comment(const char* text, float col, float row, float cols, float rows)
    {
        MatGraphComment c;
        c.id   = g.nextId++;
        c.text = text;
        c.x = col * kColStep - 20.0f;  c.y = row * kRowStep - 40.0f;
        c.w = cols * kColStep;         c.h = rows * kRowStep;
        g.comments.push_back(c);
    }
};

// How many nodes the longest wire chain passes. The codegen recurses once per
// level (emitNode → inputExpr → emitNode), and the stack frame is big (0x9E08 in
// a Debug MSVC build, docs/water-shader-plan.md and CMakeLists.txt "MSVC
// main-thread stack"), so a graph that grows level by level is worth a number
// in the generator's output.
int longestChain(const MaterialGraph& g)
{
    std::map<int, int> memo;
    std::vector<int> stack;
    // Iterative post-order: a recursive version would hit the very limit it measures.
    int best = 0;
    for (const MatGraphNode& root : g.nodes)
    {
        stack.push_back(root.id);
        while (!stack.empty())
        {
            const int id = stack.back();
            if (memo.count(id)) { stack.pop_back(); continue; }
            int deepest = 0;
            bool ready = true;
            for (const MatGraphLink& l : g.links)
            {
                if (l.dstNode != id) continue;
                auto it = memo.find(l.srcNode);
                if (it == memo.end()) { stack.push_back(l.srcNode); ready = false; }
                else deepest = std::max(deepest, it->second);
            }
            if (!ready) continue;
            memo[id] = deepest + 1;
            stack.pop_back();
        }
        best = std::max(best, memo[root.id]);
    }
    return best;
}

// ── One wave train ───────────────────────────────────────────────────────────
// A directional sine, h = (steep / k) · sin(k · (d·p − speed · t) + warp), whose
// slope is analytic: ∂h/∂p = steep · cos(phase) · d. That is why the Wave
// parameter's w is a STEEPNESS (height over wavelength) and not a height: the
// normal only ever sees the slope, so a long swell and a short ripple of the
// same steepness tilt the surface equally.
//
// A knob drives TWO trains: itself, and a companion that the generator rotates,
// shortens and weakens by fixed ratios. Three sines of one direction each make a
// lattice of equal patches however their phases are warped; a wind sea is a
// SPREAD of directions and lengths, and the companions are the cheapest spread
// that is still driven by the three knobs a user sees. A short wave is slower
// than a long one (deep-water dispersion, c ∝ √λ), so a companion's speed
// follows its length.
//
// The primary's phase is warped by FBM over the wave's own frame, scaled to its
// wavelength, moving with the wave. It bends and breaks the crests. Its own
// slope is left out of the normal on purpose: it varies over a wavelength, the
// sine within one. A companion does not run an FBM of its own (it is the weaker
// half, and the FBM is the dear part): it takes its primary's warp field, which
// bends ITS crests too, in a different direction across the same noise. Without
// that its crests are ruler-straight and cross the primary's as a diamond grid.
//
// Everything is in WORLD units off World Position (x, z), never the mesh UV:
// the engine plane's UVs run 0..1 over the whole scaled plane, so UV waves
// would stretch with it.
//
// ── Bombed (docs/water-shader-plan.md §12) ───────────────────────────────────
// Six sines repeat. However their phases are warped, their crests keep one
// spacing and their sum is a lattice: on a plane a few hundred metres across the
// same patch of glow and the same foam dot come back row after row (§12.1). That
// is tiling, and the cure is the one textures get: texture bombing. The plane is
// cut into hexes (the Bombing Cells node, the grid of the engine's bombing nodes),
// and every train is evaluated once per hex of the pixel — three times — with that
// hex's own direction and phase, the three results blended by the hex weights.
// Inside a hex the waves are as regular as before; no two hexes agree, so the
// lattice never gets a second period to repeat on. The warp field is NOT
// bombed: it is noise, it does not tile, and it is the dear part.
//
// A sum of waves of different phase is an interference pattern: at a seam the
// amplitude is lower or higher than in a hex, depending on the two random phases.
// The gain below (1/√Σw², from the hex-tiling paper) restores the MEAN power of
// that, so a seam is not systematically calmer than a hex, only different.
struct Wave { Pin slopeX, slopeZ, height, steep, dirX, dirZ, speed, warp, length; };

struct Train
{
    float turnDeg;     // companion: added to the knob's direction
    float lengthScale; // companion: × the knob's wavelength
    float steepScale;  // companion: × the knob's steepness
    bool  warp;
};
constexpr Train kPrimary{ 0.0f, 1.0f, 1.0f, true };

// What one Wave knob's hex grid hands its trains: per hex a weight, and a
// direction offset (degrees) and phase offset (radians) for the primary train and
// for the companion — all four in the Variation knob's ranges — plus the gain.
struct Hex
{
    Pin weight[3];
    Pin dirOff[3], dirOffC[3];
    Pin phOff[3],  phOffC[3];
    Pin gain;
};

// max(a, b) out of the library: lerp(a, b, step(a, b)).
Pin maxOf(Mb& m, Pin a, Pin b, float col, float row)
{
    return Pin{ m.op3(T::Lerp, a, b, m.op(T::Step, a, b, col, row), col + 1, row) };
}

// The hex grid of one Wave knob: cells `Variation.x` wavelengths wide (never under
// half a wavelength: a cell smaller than the wave only makes noise), the seam
// sharpness `Variation.w`, offsets in `Variation.y` (phase, 0..1 of a turn) and
// `Variation.z` (direction, ± degrees). `seed` keeps the three knobs' hexes from
// choosing the same numbers. y = z = 0 makes the three hexes identical: the
// unbombed water, the way to switch it off.
Hex hexCells(Mb& m, int waveParam, int variation, Pin px, Pin pz, float seed, float col, float row)
{
    const int vs = m.un(T::SplitRGBA, variation, col, row);
    const Pin cellWaves{ vs, 0 }, phaseSpread{ vs, 1 }, dirSpread{ vs, 2 }, blend{ vs, 3 };
    const int ws  = m.un(T::SplitRGBA, waveParam, col, row + 1);
    const Pin cell = m.op(T::Multiply, maxOf(m, cellWaves, m.k(0.5f, col, row + 2), col + 1, row + 2),
                          Pin{ ws, 2 }, col + 3, row + 1);
    const int hex = m.node(T::BombCells, col + 4, row);
    m.g.findNode(hex)->p[0] = seed;
    m.link(m.op(T::CombineRGBA, px, pz, col + 3, row), hex, 0);
    m.link(cell, hex, 1);
    m.link(blend, hex, 2);
    const int wS = m.un(T::SplitRGBA, Pin{ hex, 0 }, col + 5, row);
    const int aS = m.un(T::SplitRGBA, Pin{ hex, 1 }, col + 5, row + 1);
    const int bS = m.un(T::SplitRGBA, Pin{ hex, 2 }, col + 5, row + 2);
    const int cS = m.un(T::SplitRGBA, Pin{ hex, 3 }, col + 5, row + 3);

    const Pin dirRange   = m.op(T::Multiply, dirSpread, m.k(2.0f, col + 5, row + 4), col + 6, row + 4);
    const Pin phaseRange = m.op(T::Multiply, phaseSpread, m.k(kTau, col + 5, row + 5), col + 6, row + 5);
    const Pin half = m.k(0.5f, col + 6, row + 6);
    Hex h;
    for (int i = 0; i < 3; ++i)
    {
        const float r = row + 7.0f * static_cast<float>(i);
        h.weight[i]  = Pin{ wS, i };
        h.dirOff[i]  = m.op(T::Multiply, m.op(T::Subtract, Pin{ aS, i }, half, col + 7, r), dirRange, col + 8, r);
        h.dirOffC[i] = m.op(T::Multiply, m.op(T::Subtract, Pin{ cS, i }, half, col + 7, r + 1), dirRange, col + 8, r + 1);
        h.phOff[i]   = m.op(T::Multiply, Pin{ bS, i }, phaseRange, col + 8, r + 2);
        h.phOffC[i]  = m.op(T::Multiply, m.un(T::Fract, m.op(T::Add, Pin{ bS, i }, Pin{ cS, i }, col + 7, r + 3), col + 8, r + 3),
                            phaseRange, col + 9, r + 3);
    }
    // Gain: restores the mean power the blend loses where the weights are mixed,
    // by as much as the hexes differ (phase spread, plus direction spread as a
    // fraction of 45°); not at all when they do not.
    const Pin w2 = m.sum({ Pin{ m.op(T::Multiply, h.weight[0], h.weight[0], col + 6, row + 28) },
                           Pin{ m.op(T::Multiply, h.weight[1], h.weight[1], col + 6, row + 29) },
                           Pin{ m.op(T::Multiply, h.weight[2], h.weight[2], col + 6, row + 30) } }, col + 7, row + 28);
    const Pin full = m.op(T::Divide, m.k(1.0f, col + 8, row + 28),
                          m.op(T::Power, w2, m.k(0.5f, col + 8, row + 29), col + 9, row + 28), col + 10, row + 28);
    const Pin differ = m.un(T::Saturate, m.op(T::Add, phaseSpread,
                                               m.op(T::Divide, dirSpread, m.k(45.0f, col + 8, row + 30), col + 9, row + 30),
                                               col + 10, row + 30), col + 11, row + 30);
    h.gain = Pin{ m.op3(T::Lerp, m.k(1.0f, col + 11, row + 28), full, differ, col + 12, row + 28) };
    return h;
}

Wave waveTrain(Mb& m, int param, Pin px, Pin pz, Pin time, const Train& tr, const Pin* fade,
               const Wave* primary, const Hex& hx, float row)
{
    const int s = m.un(T::SplitRGBA, param, 1, row);
    Pin dirDeg{ s, 0 }, speed{ s, 1 }, length{ s, 2 }, steep{ s, 3 };
    const Pin knobSpeed = speed;
    if (tr.turnDeg != 0.0f)     dirDeg = m.op(T::Add, dirDeg, m.k(tr.turnDeg, 1, row + 1), 2, row + 1);
    if (tr.lengthScale != 1.0f)
    {
        length = m.op(T::Multiply, length, m.k(tr.lengthScale, 1, row + 2), 2, row + 2);
        speed  = m.op(T::Multiply, speed, m.k(std::sqrt(tr.lengthScale), 1, row + 3), 2, row + 3);
    }
    if (tr.steepScale != 1.0f)  steep = m.op(T::Multiply, steep, m.k(tr.steepScale, 1, row + 3.5f), 2, row + 3.5f);

    // Direction in degrees → (cos, sin) on the XZ plane. The library has no
    // Cosine node; Sine(x + π/2) is one.
    struct Dir { int sin, cos; };
    auto direction = [&](Pin deg, float r) {
        const int rad = m.op(T::Multiply, deg, m.k(kDegToRad, 1, r + 1), 2, r);
        return Dir{ m.un(T::Sine, rad, 3, r),
                    m.un(T::Sine, m.op(T::Add, rad, m.k(kHalfPi, 2, r + 1), 3, r + 1), 4, r + 1) };
    };
    // The wave's frame for a direction: `along` runs with the wave, `across` along
    // its crest. (Both off the raw knob direction for the warp field below; per hex
    // off that hex's own.)
    auto alongOf = [&](const Dir& d, float r) {
        return m.op(T::Add, m.op(T::Multiply, d.cos, px, 5, r),
                            m.op(T::Multiply, d.sin, pz, 5, r + 0.6f), 6, r);
    };
    const int drift = m.op(T::Multiply, speed, time, 6, row + 2.4f);

    // The primary's frame, unbombed: the warp field and the direction the chop
    // drifts along are both read off it.
    Dir d0{ -1, -1 };
    int warp = -1;
    if (tr.warp)
    {
        d0 = direction(dirDeg, row);
        const int travel0 = m.op(T::Subtract, alongOf(d0, row), drift, 7, row);
        const int across  = m.op(T::Subtract, m.op(T::Multiply, d0.cos, pz, 5, row + 1.2f),
                                              m.op(T::Multiply, d0.sin, px, 5, row + 1.8f), 6, row + 1.2f);
        const int warpUV = m.op(T::CombineRGBA, travel0, across, 8, row + 1);
        const int fbm    = m.fbm(warpUV, m.op(T::Divide, m.k(1.0f, 7, row + 2), length, 8, row + 2), 9, row + 1);
        warp = m.op(T::Multiply, fbm, m.k(2.5f, 9, row + 2), 10, row + 1);
    }
    else if (primary)
        warp = m.op(T::Multiply, primary->warp, m.k(0.9f, 9, row + 2), 10, row + 1);

    // Once per hex of the pixel: this hex's direction, its own phase, the same
    // warp. A companion draws its own pair of numbers (dirOffC / phOffC).
    const int kWave = m.op(T::Divide, m.k(kTau, 7, row + 3), length, 8, row + 3);
    const Pin* dirOff = tr.warp ? hx.dirOff : hx.dirOffC;
    const Pin* phOff  = tr.warp ? hx.phOff  : hx.phOffC;
    Pin tiltX[3], tiltZ[3], sines[3];   // cos(phase)·cos(dir), cos(phase)·sin(dir), sin(phase)
    for (int i = 0; i < 3; ++i)
    {
        const float r = row + 0.3f * static_cast<float>(i);
        const Dir di = direction(m.op(T::Add, dirDeg, dirOff[i], 2, r + 4), r + 4);
        const int travel = m.op(T::Subtract, alongOf(di, r + 4), drift, 7, r + 4);
        int phase = m.op(T::Multiply, kWave, travel, 9, r + 4);
        if (warp >= 0) phase = m.op(T::Add, phase, warp, 11, r + 4);
        phase = m.op(T::Add, phase, phOff[i], 11, r + 4.5f);
        const int sinPh = m.un(T::Sine, phase, 12, r + 4);
        const int cosPh = m.un(T::Sine, m.op(T::Add, phase, m.k(kHalfPi, 11, r + 5), 12, r + 5), 13, r + 5);
        tiltX[i] = m.op(T::Multiply, cosPh, di.cos, 14, r + 4);
        tiltZ[i] = m.op(T::Multiply, cosPh, di.sin, 14, r + 5);
        sines[i] = Pin{ sinPh };
    }
    // Blend by the hex weights, then steepness, the distance fade and the gain.
    auto blend = [&](const Pin* v, float r) {
        return Pin{ m.op(T::Add, m.op(T::Add, m.op(T::Multiply, hx.weight[0], v[0], 15, r),
                                              m.op(T::Multiply, hx.weight[1], v[1], 15, r + 0.4f), 16, r),
                         m.op(T::Multiply, hx.weight[2], v[2], 15, r + 0.8f), 17, r) };
    };
    Pin scale = m.op(T::Multiply, steep, hx.gain, 18, row);
    if (fade) scale = m.op(T::Multiply, scale, *fade, 18, row + 1);
    Wave w;
    w.slopeX = m.op(T::Multiply, blend(tiltX, row), scale, 19, row);
    w.slopeZ = m.op(T::Multiply, blend(tiltZ, row + 1), scale, 19, row + 1);
    // Height, the crest finder for the foam: steepness × the blended sine, without
    // the distance fade (a crest is a crest however far).
    w.height = m.op(T::Multiply, blend(sines, row + 2), m.op(T::Multiply, steep, hx.gain, 18, row + 2), 19, row + 2);
    w.steep  = steep;
    w.dirX   = tr.warp ? Pin{ d0.cos } : Pin{};
    w.dirZ   = tr.warp ? Pin{ d0.sin } : Pin{};
    w.speed  = knobSpeed;
    w.warp   = warp >= 0 ? Pin{ warp } : Pin{};
    w.length = length;
    return w;
}

// Chop strengths relative to `drive` (the summed steepness), see the chop layers in waterMaterial.
constexpr float kChopBase = 0.3f, kChopMid = 0.9f, kChopFine = 0.8f, kChopFiner = 0.55f;

// Shallow water (Thema 206 step 4), defaults of the ShallowWater parameter (step 6).
// The tint depth follows the real shore depth for e above 0 (water shallower than kShoreFadeDepth,
// three metres since Thema 320; it was one) and has fully taken over at e = kShallowTintE (a metre
// and a half); the Opacity floor falls to kShallowOpacity of itself at no depth and is whole again
// from kShallowClearDepth metres.
constexpr float kShallowTintE = 0.5f, kShallowOpacity = 0.25f, kShallowClearDepth = 1.5f;

// The water's own colour from above (Thema 320): the lit body colour times a gain that runs from
// kBodyShallow where the light reaches the floor (trans = 1) to kBodyDeep in deep water, after
// kBodyMute of its saturation is taken out. 1 / 1 / 0 is the old, fully lit teal.
constexpr float kBodyShallow = 0.85f, kBodyDeep = 0.50f, kBodyMute = 0.12f;

// ── Fine ripples ─────────────────────────────────────────────────────────────
// The slope of a drifting FBM height field, by finite differences — the plan's
// "Normal from Height by hand" (§6), three noise reads per layer. Sines alone,
// however many, stay a smooth interference pattern; what makes a water surface
// read as water at a few metres is the short, irregular chop riding on them, and
// it is what breaks a reflection into the broken, glittering stripes of the real
// thing instead of one clean band per crest.
//
// `size` is metres per noise cell, `amp` the slope per unit of noise gradient
// (a Pin: it follows the Waves knobs, so flat waves mean flat water), and the
// field drifts with the wave it is paired with.
struct Grad { Pin x, z; };

Grad rippleLayer(Mb& m, Pin px, Pin pz, Pin time, float size, Pin driftX, Pin driftZ,
                 Pin amp, Pin fade, float col, float row)
{
    // The slope of one fbm layer, from the FBM Noise Gradient node: its value and its exact
    // gradient in one call. This used to be a finite difference of three fbm calls (0.04
    // cells apart), the largest cost of the water's near field at ~12 fbm calls a pixel
    // (docs/perf-water-cost-2026-10-21.md, lever a); the gradient is that difference's
    // limit, so the chop keeps its look. gain: a step of one noise cell is `size` metres,
    // and the old (h(x + 0.04 size) - h(x)) * amp / 0.04 is amp times the noise-space slope.
    const int ox = m.op(T::Add, px, m.op(T::Multiply, driftX, time, col, row), col + 1, row);
    const int oz = m.op(T::Add, pz, m.op(T::Multiply, driftZ, time, col, row + 1), col + 1, row + 1);
    const int uv0 = m.op(T::CombineRGBA, ox, oz, col + 2, row);
    const int inv = m.k(1.0f / size, col + 2, row + 1);
    const int hg  = m.op(T::FbmGrad, uv0, inv, col + 4, row);
    const int gx  = m.op(T::Multiply, Pin{ hg, 1 }, amp, col + 6, row + 2);
    const int gz  = m.op(T::Multiply, Pin{ hg, 2 }, amp, col + 6, row + 3);
    // Past its fade the layer is zero: the If is a real branch (the codegen moves the
    // noise into it), so a pixel beyond the fade skips the fbm instead of scaling it by 0.
    const int on  = m.op(T::Greater, fade, m.k(0.0f, col + 6, row + 4), col + 7, row + 4);
    const int xz  = m.op3(T::Combine3, gx, gz, m.k(0.0f, col + 7, row + 3), col + 7, row + 2);
    const int sel = m.op3(T::If, on, xz, m.k(0.0f, col + 7, row + 5), col + 8, row + 2);
    const int sp  = m.un(T::SplitRGBA, sel, col + 9, row + 2);
    Grad g;
    g.x = Pin{ sp, 0 };
    g.z = Pin{ sp, 1 };
    return g;
}

// ── The underside (Thema 205, Schritt 3) ─────────────────────────────────────
// Seen from below, a water surface is not the top with its normal turned over.
// Light crosses it from the dense side, so Snell's law closes everything past
// ~48.6° from the vertical: inside that cone (Snell's window) the sky shows
// through, outside it the surface is a perfect mirror of the water below (total
// internal reflection). The waves tilt the normal under every pixel, so the
// window's rim crinkles and the sun, seen through it, breaks into moving sparks.
//
// What the renderer gives this branch: the scene BEHIND the surface is already in
// the target (the sky, the bank), so "see-through" is low opacity, not a colour
// of its own; the underwater fog post pass then covers the surface by its
// distance from the camera (it cuts the view ray at the surface plane), which is
// what makes the near surface clear and the far one blue. heLitP cannot light it
// — from below the sun is behind the normal — so the underside switches heLitP
// off (black base, Specular 0, Roughness 1: its sky Fresnel term goes to zero)
// and carries everything in Emissive, with the Sun node for the light coming
// through. The material still reads no scene colour, so what lies above is not
// bent: the refraction shows as the crinkled rim, the sparks and the net.
//
// The blend is SrcAlpha / OneMinusSrcAlpha. Light added where the surface is
// clear would arrive times that small alpha, so Emissive is divided by it (alpha
// has a floor of 0.04: the half-float target holds the quotient easily). No
// knob: every HeParams slot is taken. The net reuses the top side's caustic
// fields (Caustics x = strength, w = fade distance, so 0 turns both off).
struct Under
{
    int below = 0;     // 1 where the camera is under the surface's plane side, else 0
    Pin alpha;         // opacity
    Pin emissive;      // the whole underside colour, already divided by alpha
};

Under undersideTerms(Mb& m, Pin geoN, Pin view, Pin belowDot, Pin waveN, Pin pan1, Pin pan2, Pin invC, Pin nearFade,
                     Pin causStrength, Pin shallow, Pin deep, float col, float row)
{
    constexpr float kEta = 1.333f;     // water → air
    const float c0 = col, r0 = row;

    // Which side: the MESH normal against the view, not the wave normal (a steep
    // wave must not flip a pixel to the other look). `belowDot` is that dot product (times the
    // distance, plus the height the tessellation lifted this fragment by: a crest above the
    // camera is still the TOP of the water, so the camera is compared with the surface's
    // undisplaced plane, see waterMaterial).
    const int below = m.op(T::Less, belowDot, m.k(0.0f, c0, r0 + 0.5f), c0 + 1, r0);

    // The view ray going up, and its cosine against the wave normal on the water side.
    const int up   = m.op(T::Multiply, view, m.k(-1.0f, c0, r0 + 1.5f), c0 + 1, r0 + 1);
    const int cosI = m.un(T::Saturate, m.op(T::DotProduct, waveN, up, c0 + 2, r0 + 1), c0 + 3, r0 + 1);
    // cos of the angle in AIR: k = 1 - eta^2 (1 - cos_i^2), negative = total
    // internal reflection. Clamped before the root so the root never sees a
    // negative number; the epsilon keeps every backend's pow away from pow(0, y).
    const int sin2 = m.un(T::OneMinus, m.op(T::Multiply, cosI, cosI, c0 + 4, r0 + 1), c0 + 5, r0 + 1);
    const int kSn  = m.op(T::Subtract, m.k(1.0f, c0 + 5, r0 + 2),
                          m.op(T::Multiply, sin2, m.k(kEta * kEta, c0 + 5, r0 + 2.5f), c0 + 6, r0 + 2), c0 + 7, r0 + 1);
    const int cosT = m.op(T::Power, m.op(T::Add, m.un(T::Saturate, kSn, c0 + 8, r0 + 1), m.k(1e-6f, c0 + 8, r0 + 2), c0 + 9, r0 + 1),
                          m.k(0.5f, c0 + 9, r0 + 2), c0 + 10, r0 + 1);
    // Schlick on the air-side cosine: 0.02 looking straight up, 1 at the rim and
    // past it, continuous across (cosT runs to 0 at the rim), so the rim is as
    // sharp as the waves make it and no sharper.
    const int fr   = m.op(T::Add, m.k(0.02f, c0 + 11, r0 + 2),
                          m.op(T::Multiply, m.k(0.98f, c0 + 11, r0 + 3),
                               m.op(T::Power, m.un(T::OneMinus, cosT, c0 + 11, r0 + 1), m.k(5.0f, c0 + 11, r0 + 1.5f), c0 + 12, r0 + 1),
                               c0 + 13, r0 + 2), c0 + 14, r0 + 1);
    const int trans = m.un(T::OneMinus, fr, c0 + 15, r0 + 1);

    // The ray on the air side (GLSL refract with N facing the incoming ray):
    // t = (cos_t - eta cos_i) N + eta * up. Only read where trans > 0, where it is unit.
    const int tN = m.op(T::Multiply, waveN,
                        m.op(T::Subtract, cosT, m.op(T::Multiply, cosI, m.k(kEta, c0 + 2, r0 + 3.5f), c0 + 3, r0 + 3), c0 + 4, r0 + 3),
                        c0 + 5, r0 + 3);
    const int tDir = m.op(T::Add, tN, m.op(T::Multiply, up, m.k(kEta, c0 + 2, r0 + 4.5f), c0 + 3, r0 + 4), c0 + 6, r0 + 3);
    const int sun  = m.node(T::Sun, c0, r0 + 6);
    const int toSun = m.un(T::Saturate, m.op(T::DotProduct, tDir, Pin{ sun, 0 }, c0 + 7, r0 + 4), c0 + 8, r0 + 4);
    // The sun through the surface: tight sparks where a facet bends the ray onto the
    // disc, a broad glow around it (the bright patch of the window toward the sun).
    const int spark = m.op(T::Multiply, m.op(T::Power, toSun, m.k(250.0f, c0 + 8, r0 + 5), c0 + 9, r0 + 4),
                           m.k(6.0f, c0 + 9, r0 + 5), c0 + 10, r0 + 4);
    const int glow  = m.op(T::Multiply, m.op(T::Power, toSun, m.k(6.0f, c0 + 8, r0 + 6), c0 + 9, r0 + 6),
                           m.k(0.35f, c0 + 9, r0 + 7), c0 + 10, r0 + 6);
    // The net: the top side's two drifting fields, read 2.5x finer (the top's 2 m
    // cells gave a few long lines, not a net) and cut thinner. Brighter toward the
    // sun, a little everywhere the window lets light in.
    const int fine  = m.op(T::Multiply, invC, m.k(2.5f, c0 + 6, r0 + 9.5f), c0 + 7, r0 + 9);
    const int uf1   = m.fbm(pan1, fine, c0 + 8, r0 + 9.5f);
    const int uf2   = m.fbm(pan2, m.op(T::Multiply, fine, m.k(1.37f, c0 + 7, r0 + 10.5f), c0 + 8, r0 + 10.5f), c0 + 9, r0 + 10);
    const int gap   = m.un(T::Absolute, m.op(T::Subtract, uf1, uf2, c0 + 10, r0 + 9.5f), c0 + 11, r0 + 9.5f);
    const int netL  = m.op(T::Power, m.un(T::Saturate, m.un(T::OneMinus, m.op(T::Multiply, gap, m.k(14.0f, c0 + 8, r0 + 8.5f), c0 + 9, r0 + 8),
                                                            c0 + 10, r0 + 8), c0 + 11, r0 + 8),
                          m.k(3.0f, c0 + 11, r0 + 8.5f), c0 + 12, r0 + 8);
    const int net   = m.op(T::Multiply,
                           m.op(T::Multiply, m.op(T::Multiply, netL, nearFade, c0 + 13, r0 + 8),
                                m.op(T::Multiply, causStrength, m.k(3.0f, c0 + 13, r0 + 7.5f), c0 + 14, r0 + 7.5f), c0 + 14, r0 + 8),
                           m.op(T::Add, m.k(0.6f, c0 + 13, r0 + 9), m.op(T::Multiply, glow, m.k(3.0f, c0 + 12, r0 + 9.5f), c0 + 13, r0 + 9.5f), c0 + 14, r0 + 9),
                           c0 + 15, r0 + 8);
    const int light = m.op(T::Multiply, m.op(T::Multiply, Pin{ sun, 1 }, trans, c0 + 15, r0 + 5),
                           m.sum({ spark, glow, net }, c0 + 14, r0 + 5), c0 + 16, r0 + 5);

    // Past the rim the surface mirrors the water below. Just past it the mirrored
    // ray points steeply down, at the lit floor, so it is brighter; toward grazing
    // it runs level into the water body. The wave normal moves that line, which is
    // what gives the mirror its texture. The floor's net shows in it, dimmer.
    const int mirror0 = m.op3(T::Lerp, shallow, deep, m.k(0.3f, c0 + 13, r0 + 11), c0 + 14, r0 + 11);
    const int steep   = m.op3(T::Smoothstep, m.k(0.1f, c0 + 12, r0 + 12), m.k(0.66f, c0 + 12, r0 + 12.5f), cosI, c0 + 13, r0 + 12);
    const int mirrorB = m.op3(T::Lerp, m.k(0.7f, c0 + 13, r0 + 13), m.k(1.8f, c0 + 13, r0 + 13.5f), steep, c0 + 14, r0 + 12);
    const int mirNet  = m.op(T::Multiply, m.op(T::Multiply, Pin{ sun, 1 }, net, c0 + 14, r0 + 14), m.k(0.5f, c0 + 14, r0 + 14.5f), c0 + 15, r0 + 14);
    const int mirror  = m.op(T::Add, m.op(T::Multiply, mirror0, mirrorB, c0 + 15, r0 + 12), mirNet, c0 + 16, r0 + 12);
    const int alpha  = m.op(T::Add, m.op(T::Multiply, fr, m.k(0.96f, c0 + 15, r0 + 2.5f), c0 + 16, r0 + 2), m.k(0.04f, c0 + 16, r0 + 3), c0 + 17, r0 + 2);
    const int emis   = m.op(T::Divide, m.op(T::Add, m.op(T::Multiply, mirror, fr, c0 + 16, r0 + 11), light, c0 + 17, r0 + 6),
                            alpha, c0 + 18, r0 + 4);
    m.comment("Underside: Snell's window, total internal reflection, the sun through the surface", c0, r0, 19, 12);
    return { below, Pin{ alpha }, Pin{ emis } };
}

// ── Water ────────────────────────────────────────────────────────────────────
// Lit, Translucent, Surface. The renderer's lighting (heLitP) does the sky
// reflection, the sun glint and the screen-space reflection from the wave
// normal and the roughness; the graph supplies the water around it.
//
// What it cannot have yet: the material pass reads neither the depth nor the
// colour of the scene behind the surface (docs/water-shader-plan.md §2, §6). Until
// it does, every term that would need them falls back to something that still
// earns its knob:
//   * depth tint and turbidity — Beer–Lambert through an ASSUMED depth
//     (Turbidity.y) along the view ray: shallow colour looking straight down,
//     deep colour toward the horizon, opacity rising with it;
//   * refraction — bends that view ray by the wave normal, so the waves move the
//     shallow/deep tint and the caustics drawn "below" the surface; the scene
//     behind is not distorted;
//   * shore foam — foam on the wave CRESTS, broken up by moving noise;
//   * caustics — a moving pattern in the water's own tint (it brightens the
//     body where light would be focused), faded with camera distance (where it
//     would only alias) and with the water's own transmittance.
//
// Realism, in the order it was missing (docs/water-shader-plan.md §11): a body
// colour dark enough to let the reflection carry the picture (real water is
// mostly mirror), waves that are a SPREAD of directions and lengths rather than
// three parallel sines, short chop on top, patches of calmer and rougher water,
// roughness that opens up with distance (what the pixels can no longer resolve
// is exactly what a rougher surface averages), lighter water in the thin crests
// where light shines through, and foam that is a thin broken lace rather than a
// white blob. A caustic net drawn ON the surface and white blobs were the two
// things that read as a cartoon at first sight, so both are quiet by default.
//
// Tiling, then (docs/water-shader-plan.md §12): a sum of sines is periodic, and on
// a surface a few hundred metres across the same bright patch and the same foam dot
// came back row after row. The wave trains are therefore bombed on a hex grid
// (waveTrain, hexCells; the Variation knob). Sixteen parameters, every HeParams
// slot is taken.
//
// Assumes a roughly horizontal surface: the wave slope is subtracted from the
// mesh normal in world XZ.
// (Not called `water`: `using namespace HE` above also brings in HE::water, the
// namespace of Physics/WaterWaves.h, and the two would be ambiguous.)
Mb waterMaterial()
{
    Mb m;

    // Params, column 0, in the order the Inspector should read them.
    const int shallow = m.param(T::ParamColor, "ShallowColor", { 0.045f, 0.20f, 0.22f }, "Color",
        "Water colour where the view ray through the water is short (looking straight down).", 0);
    const int deep = m.param(T::ParamColor, "DeepColor", { 0.004f, 0.028f, 0.052f }, "Color",
        "Water colour where the view ray through the water is long (toward the horizon).", 1);
    const int turb = m.param(T::ParamVec4, "Turbidity", { 0.45f, 4.0f, 0.6f, 0.7f }, "Color",
        "x = absorption per metre (higher = murkier, the deep colour arrives sooner). "
        "y = water depth in metres the tint assumes (no scene depth is read yet; in the last three metres "
        "before a landscape's shore the real depth takes over, so shallows are clear). "
        "z = shore width: the water fades in over this many metres of depth at the water's "
        "edge (0 = a hard edge, up to 1). w = shore foam: the lace along the water's edge "
        "(0 = none, 1 = strong). Needs the water mesh of a landscape; a plane has no shore.", 2);
    // The three knobs start from the trains in Physics/WaterWaves.h, the same ones
    // the water physics follows (WaterQuery), so retuning the water here retunes
    // the surface a crate floats on with it.
    constexpr HE::water::WaveTrain wa = HE::water::kWaveA, wb = HE::water::kWaveB, wc = HE::water::kWaveC;
    const int waveA = m.param(T::ParamVec4, "WaveA", { wa.directionDeg, wa.speed, wa.length, wa.steepness }, "Waves",
        "Swell. x = direction (degrees, 0 = +X, 90 = +Z), y = speed (m/s), "
        "z = wavelength (m), w = steepness (0 = flat, ~0.3 = choppy). Drives a second, "
        "shorter train at a turned angle.", 3);
    const int waveB = m.param(T::ParamVec4, "WaveB", { wb.directionDeg, wb.speed, wb.length, wb.steepness }, "Waves",
        "Second wave train. x = direction (degrees), y = speed (m/s), "
        "z = wavelength (m), w = steepness. Drives a second train at a turned angle.", 4);
    const int waveC = m.param(T::ParamVec4, "WaveC", { wc.directionDeg, wc.speed, wc.length, wc.steepness }, "Waves",
        "Fine ripples. x = direction (degrees), y = speed (m/s), "
        "z = wavelength (m), w = steepness. Also sets the strength of the chop on top.", 5);
    // The tessellated surface's two numbers (a landscape's water body sets them; only read while the
    // "Tessellation" Static Switch is on): the waves' height as a multiple of the trains' own
    // amplitude, and the metres of water over which they grow in from the coast.
    const int tessWaves = m.param(T::ParamVec4, "TessWaves",
        { HE::water::kDefaultTessHeight, HE::water::kDefaultTessShore, 0.0f, 0.0f }, "Tessellation",
        "Only with the Tessellation switch on. x = wave height as a multiple of the waves' own "
        "amplitude (0 = flat, 0.6 = the default, a river wants less, an open sea more). "
        "y = metres of water over which the waves grow in from the coast (0.1 .. 3): the surface "
        "is flat at the waterline whatever the height is.", 14);
    // The four plain floats share one slot (Thema 206 step 6): each used only .x of a whole
    // Vec4 slot, and all sixteen were taken. Slider ranges of the old floats, for the tooltip:
    // FresnelPower 1..10, the other three 0..1.
    const int surf = m.param(T::ParamVec4, "Surface", { 5.0f, 0.8f, 0.08f, 0.3f }, "Surface",
        "x = Fresnel exponent (1..10): how quickly the surface turns reflective toward grazing "
        "angles (5 = physical water). "
        "y = reflection (0..1): how strongly sky and scene reflection cover the water, scales the "
        "Fresnel lift of the opacity and the specular F0. "
        "z = roughness (0..1): low = sharp reflections and a tight sun glint, distant water is "
        "made rougher on top of this. "
        "w = dielectric specular (0..1): 0.5 = F0 0.04, multiplied by reflection, ~0.3 gives "
        "water's F0 0.02.", 6);
    // Shallow water (Thema 206 step 4): the tint and the Opacity floor follow the real shore
    // depth in the last kShoreFadeDepth metres before a landscape's shore (Thema 320: three, was one).
    const int shallowW = m.param(T::ParamVec4, "ShallowWater", { kShallowClearDepth, kShallowTintE, kShallowOpacity, 0.0f }, "Surface",
        "Shore shallows (need the water mesh of a landscape; a plane has no shore, no effect). "
        "x = clear depth (m, 0..3): from this much water on the opacity floor is whole, "
        "shallower water lets the ground show through more. "
        "y = tint start (0..1, shore closeness: 0 = three metres of water or more, 1 = none): "
        "where the depth tint has fully taken over the real depth, 0.5 = a metre and a half; "
        "further out it blends to the assumed depth (Turbidity.y). "
        "z = opacity floor (0..1): the share of Opacity left at no depth at all. "
        "w = reserved, no effect yet.", 7);
    // The current (Thema 232 step 3). x, y only move with the Flow Static Switch on (a body with a
    // current, set by the Landscape tool or water.setFlow); z, w are read in EVERY permutation (Schritt
    // 16: the renderer sets them per frame and per surface, waterCameraKnob in RenderExtractor.cpp) —
    // z = the mesh's own deepest water (m, WaterSurfaceComponent::deepest, -1 = unknown), w = 1 when z
    // is known: a camera further below a fragment's plane than that is not in this water (even when the
    // camera is wet elsewhere in the same body — a tall stream's foot pool and its cliff curtain far
    // overhead are the same body, Schritt 15) and sees the top side, not the underside.
    const int flowKnob = m.param(T::ParamVec4, "Flow", { 0.0f, 0.0f, 0.0f, 0.0f }, "Flow",
        "Only with the Flow switch on (a water body with a current, set by the Landscape tool or "
        "water.setFlow). x, y = the current's X and Z in world axes (m/s): the ripples, the foam lace "
        "and the caustics are carried along it. z = the body's deepest water (m), w = 1 when z is "
        "known (both set by the engine per body; a waterfall band says 0): a camera further below the "
        "surface than that is not in this water and sees the top side, not the underside.", 21);
    const int sfs = m.un(T::SplitRGBA, surf, 1, 20);
    const Pin fresPow{ sfs, 0 }, refl{ sfs, 1 }, rough{ sfs, 2 }, spec{ sfs, 3 };
    const int shs = m.un(T::SplitRGBA, shallowW, 1, 22);
    const Pin clearDepth{ shs, 0 }, tintStart{ shs, 1 }, opacFloor{ shs, 2 };
    const int opac = m.param(T::ParamFloat, "Opacity", { 0.5f }, "Surface",
        "Opacity looking straight down into clear water. Depth tint, Fresnel and foam raise it. "
        "In the last metres before a landscape's shore it falls toward a quarter of itself as the "
        "water gets shallower, so the ground shows through.",
        10, 0.0f, 1.0f);
    const int refr = m.param(T::ParamFloat, "Refraction", { 0.3f }, "Surface",
        "How much the waves bend the view into the water: moves the depth tint and the caustics "
        "with the waves (the scene behind is not distorted yet).", 11, 0.0f, 1.0f);
    const int foamCol = m.param(T::ParamColor, "FoamColor", { 0.82f, 0.88f, 0.90f }, "Foam",
        "Foam colour.", 12);
    const int foam = m.param(T::ParamVec4, "Foam", { 0.06f, 0.5f, 0.7f, 0.3f }, "Foam",
        "x = coverage (share of the wave crests that foam, 0 = none), y = strength (0..1), "
        "z = noise size (m), w = drift speed (m/s).", 13);
    const int caus = m.param(T::ParamVec4, "Caustics", { 0.2f, 2.0f, 0.2f, 18.0f }, "Caustics",
        "x = strength (0 = off), y = pattern size (m), z = speed, "
        "w = camera distance (m) at which the pattern has faded out.", 14);
    const int vari = m.param(T::ParamVec4, "Variation", { 3.5f, 1.0f, 22.0f, 2.5f }, "Waves",
        "Breaks the repeat of the waves (texture bombing): the water is cut into hexes and every "
        "wave train runs once per hex with its own direction and phase, the hexes blend. "
        "x = hex size in wavelengths, y = phase offset between hexes (0..1 of a wavelength), "
        "z = direction offset between hexes (degrees, +/-), w = seam sharpness (1 = broad blends, "
        "8 = sharp). y = 0 and z = 0 switch it off.", 15);

    // Inputs, column 1 below the wave rows.
    const int wp   = m.node(T::WorldPos, 0, 16);
    const int wps  = m.un(T::SplitRGBA, wp, 1, 16);
    const Pin px{ wps, 0 }, pz{ wps, 2 };
    const int time = m.node(T::Time, 0, 17);
    const int geoN = m.node(T::NormalWS, 0, 18);      // the mesh normal; n.x also carries the shore (see "Soft shore")
    const int gs   = m.un(T::SplitRGBA, geoN, 1, 18);
    const int view = m.node(T::ViewDir, 0, 19);
    const int dist = m.node(T::CameraDistance, 0, 20);

    // Fine waves lose their slope with distance: past a point a wavelength is
    // under a pixel and the sine only flickers (there are no mips to filter it).
    const int fadeB = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(60.0f, 17, 21), m.k(220.0f, 17, 21.5f), dist, 18, 21), 19, 21);
    const int fadeC = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(25.0f, 17, 22), m.k(110.0f, 17, 22.5f), dist, 18, 22), 19, 22);
    const int fadeR = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(14.0f, 17, 23), m.k(70.0f, 17, 23.5f), dist, 18, 23), 19, 23);
    // The two finest chop layers (below) are a few centimetres to a decimetre per noise
    // octave, so they go under a pixel much sooner than the coarse chop: each gets its
    // own, shorter fade. The footprint of a pixel at 25° grazing is ~2.4x its width, which
    // is why 0.17 m cells are gone by ~14 m and 0.4 m cells by ~40 m.
    const int fadeF = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(7.0f, 17, 24), m.k(40.0f, 17, 24.5f), dist, 18, 24), 19, 24);
    const int fadeG = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(3.0f, 17, 25), m.k(14.0f, 17, 25.5f), dist, 18, 25), 19, 25);
    const Pin fB{ fadeB }, fC{ fadeC }, fR{ fadeR }, fF{ fadeF }, fG{ fadeG };

    // The current: the chop (the water's normal detail), the caustics and the foam lace are all
    // noise looked up at the world XZ, so carrying them along a flow is looking them up at
    // (position - flow * time): the pattern then moves WITH the flow, on top of the drift each layer
    // already has. A Static Switch ("Flow"), off by default and off for every body without a
    // current: off, the offset is the constant 0 and px/pz are what they were (a still lake is
    // pixel for pixel the old water); on, one Combine3 and two Adds are the whole cost, and the
    // pattern is NOT looked up twice (a two-phase flow map would double the noise, the water's
    // dearest pass). The wave trains and the tessellated swell are left alone on purpose: they
    // travel by their own direction and speed, and the CPU (water physics, underwater effect)
    // evaluates exactly those.
    const int flowS    = m.un(T::SplitRGBA, flowKnob, 1, 21);
    const int flowBack = m.op(T::Multiply, time, m.k(-1.0f, 2, 21), 3, 21);
    const int flowOff3 = m.op3(T::Combine3, m.op(T::Multiply, Pin{ flowS, 0 }, flowBack, 4, 21),
                               m.op(T::Multiply, Pin{ flowS, 1 }, flowBack, 4, 22), m.k(0.0f, 4, 23), 5, 21);
    const int flowSw   = m.node(T::StaticSwitch, 6, 21);
    {
        MatGraphNode& fw = *m.g.findNode(flowSw);
        fw.s    = "Flow";
        fw.p[0] = 0.0f;   // off: the zero below
    }
    m.link(flowOff3, flowSw, 0);
    m.link(m.k(0.0f, 5, 22), flowSw, 1);
    const int flowSp = m.un(T::SplitRGBA, flowSw, 7, 21);
    const int fpx    = m.op(T::Add, px, Pin{ flowSp, 0 }, 8, 21);
    const int fpz    = m.op(T::Add, pz, Pin{ flowSp, 1 }, 8, 22);
    const Pin cpx{ fpx }, cpz{ fpz };      // the current's lookup position
    m.comment("Flow: the pattern's lookup position, carried along the current (Static Switch)", 1, 21, 8, 3);

    // -- Stream (Static Switch "Stream", only meaningful with Flow on; Thema 232, redone) ----------------
    // A stream is a sheet draped on a hillside: its current is not one number but the ground's downhill
    // direction at every pixel, so the mesh carries the ground's slope per vertex in its UV (world axes,
    // dimensionless; WaterMesh.cpp). From it:
    //   * the current: -slope / |slope| at kStreamMaxSpeed * smoothstep(still, fall, |slope|), the same
    //     numbers the physics uses (Physics/WaterWaves.h);
    //   * the lean: the slope is added to the chop's slope sum, so the sheet is lit as the tilted surface it
    //     is (the mesh normal stays +Y, the material's wave normal is the mesh normal minus its tilt);
    //   * a two-phase flow map: a pattern looked up at (position - flow * time) shears without bound as
    //     soon as the flow differs from place to place, so each layer is looked up twice, one half period
    //     apart, at an offset that restarts every period, and the two are cross-faded (the weights are 0
    //     where their offset restarts);
    //   * streaks: stretched noise along the current, drawn as foam, so the water is SEEN to run.
    // Off, none of it is in the shader: the Flow variant is the flow variant it was.
    constexpr float kStreamPeriod   = 1.4f;     // s: one flow-map phase
    constexpr float kStreamStreakW  = 0.18f;    // m: width of a fine streak
    constexpr float kStreamStreakL  = 2.2f;     // m: length of a fine streak
    constexpr float kStreamBandW    = 0.7f;     // m: width of a broad band of white water
    constexpr float kStreamBandL    = 5.0f;     // m: its length along the current
    constexpr float kStreamStreakAmt = 0.45f;
    constexpr float kStreamCols = 100.0f;
    float srow = 120.0f;
    auto S = [&]() { return srow += 0.5f; };
    auto mul = [&](Pin a, Pin b) { return Pin{ m.op(T::Multiply, a, b, kStreamCols, S()) }; };
    auto add = [&](Pin a, Pin b) { return Pin{ m.op(T::Add, a, b, kStreamCols, S()) }; };
    auto sub = [&](Pin a, Pin b) { return Pin{ m.op(T::Subtract, a, b, kStreamCols, S()) }; };
    auto kc  = [&](float v)      { return Pin{ m.k(v, kStreamCols - 1.0f, S()) }; };
    auto streamSwitch = [&](Pin on, Pin off) {
        const int n = m.node(T::StaticSwitch, kStreamCols + 2.0f, S());
        MatGraphNode& sw = *m.g.findNode(n);
        sw.s    = "Stream";
        sw.p[0] = 0.0f;
        m.link(on, n, 0);
        m.link(off, n, 1);
        return Pin{ n };
    };
    // The sheet's data through the Water Surface node (its Slope on a stream sheet; Shore and Depth below).
    const int waterData = m.node(T::WaterSurfaceData, kStreamCols - 2.0f, S());
    const int slSp  = m.un(T::SplitRGBA, Pin{ waterData, 2 }, kStreamCols - 1.0f, S());
    const Pin slX{ slSp, 0 }, slZ{ slSp, 1 };
    const Pin slMag  = Pin{ m.op(T::Power, add(mul(slX, slX), mul(slZ, slZ)), kc(0.5f), kStreamCols, S()) };
    const Pin slSafe = add(slMag, kc(1.0e-4f));
    const Pin spd    = mul(Pin{ m.op3(T::Smoothstep, kc(HE::water::kStreamStillSlope), kc(HE::water::kStreamFallSlope), slMag,
                                      kStreamCols, S()) }, kc(HE::water::kStreamMaxSpeed));
    // The unit direction downhill and the current (m/s) along it, in world axes.
    const Pin invSl = Pin{ m.op(T::Divide, kc(-1.0f), slSafe, kStreamCols, S()) };
    const Pin dirX = mul(slX, invSl);
    const Pin dirZ = mul(slZ, invSl);
    const Pin fvX  = mul(dirX, spd), fvZ = mul(dirZ, spd);
    // The two phases (0..1, half a period apart), their cross-fade weights and the lookup positions.
    const Pin tPh   = mul(Pin{ time }, kc(1.0f / kStreamPeriod));
    const Pin ph0   = Pin{ m.un(T::Fract, tPh, kStreamCols, S()) };
    const Pin ph1   = Pin{ m.un(T::Fract, add(tPh, kc(0.5f)), kStreamCols, S()) };
    const Pin w0    = Pin{ m.un(T::OneMinus, Pin{ m.un(T::Absolute, sub(mul(ph0, kc(2.0f)), kc(1.0f)), kStreamCols, S()) }, kStreamCols, S()) };
    const Pin w1    = Pin{ m.un(T::OneMinus, w0, kStreamCols, S()) };
    const Pin back0 = mul(ph0, kc(-kStreamPeriod)), back1 = mul(ph1, kc(-kStreamPeriod));
    const Pin p0x = add(px, mul(fvX, back0)), p0z = add(pz, mul(fvZ, back0));
    const Pin p1x = add(px, mul(fvX, back1)), p1z = add(pz, mul(fvZ, back1));
    m.comment("Stream: slope from the mesh UV, two-phase flow map, streaks (Static Switch)", kStreamCols - 3.0f, 119.0f, 8, 3);
    // Turning of the current: how fast its direction changes per metre of water, from the screen derivatives of the unit
    // direction and of the world position (rad/m, a bend or two currents meeting). Weighted by speed (a standing water has
    // no direction). The surface answers it: choppier water and foam where the current bends.
    // OFF (gain 0) for now: the direction is interpolated linearly over the mesh's triangles, so its screen derivative
    // is constant per triangle and jumps at every edge — the stream showed its triangles as light and dark facets.
    // The term stays wired for when the mesh hands the turning over as a smooth per-vertex value.
    constexpr float kStreamTurnGain = 0.0f;
    const int dirVec  = m.op3(T::Combine3, dirX, dirZ, kc(0.0f), kStreamCols, S());
    const int dDirX   = m.un(T::Ddx, Pin{ dirVec }, kStreamCols, S());
    const int dDirY   = m.un(T::Ddy, Pin{ dirVec }, kStreamCols, S());
    const int dPosX   = m.un(T::Ddx, Pin{ wp }, kStreamCols, S());
    const int dPosY   = m.un(T::Ddy, Pin{ wp }, kStreamCols, S());
    auto len3 = [&](int v) { return Pin{ m.op(T::Power, Pin{ m.op(T::DotProduct, Pin{ v }, Pin{ v }, kStreamCols, S()) }, kc(0.5f), kStreamCols, S()) }; };
    const Pin turnPerM = Pin{ m.op(T::Divide, add(len3(dDirX), len3(dDirY)), add(add(len3(dPosX), len3(dPosY)), kc(1.0e-4f)), kStreamCols, S()) };
    const Pin turbulence = Pin{ m.un(T::Saturate, mul(mul(turnPerM, kc(kStreamTurnGain)), Pin{ m.un(T::Saturate, spd, kStreamCols, S()) }), kStreamCols, S()) };


    // Gusts: slow large patches where the sea is rougher and where it is calmer.
    // Without them the same texture repeats evenly to the horizon. The same field
    // also trades weight between each wave and its companion: where the primary
    // dominates the companion fades and the other way round, so the two sets only
    // cross at equal strength along the patch borders, instead of everywhere —
    // two sets of equal waves crossing at a fixed angle are a diamond lattice.
    const int gustUV = m.op(T::CombineRGBA,
                            m.op(T::Add, px, m.op(T::Multiply, time, m.k(0.35f, 34, 27), 35, 27), 36, 27),
                            m.op(T::Add, pz, m.op(T::Multiply, time, m.k(0.2f, 34, 28), 35, 28), 36, 28), 37, 27);
    const int gustN  = m.fbm(gustUV, m.k(1.0f / 22.0f, 37, 28), 38, 27);
    const int gustS  = m.op3(T::Smoothstep, m.k(0.28f, 38, 31), m.k(0.68f, 38, 32), gustN, 39, 29);
    const int gust   = m.op3(T::Lerp, m.k(0.55f, 38, 29), m.k(1.45f, 38, 30), gustS, 40, 29);
    const int wPrim  = m.op3(T::Lerp, m.k(0.55f, 38, 33), m.k(1.35f, 38, 34), gustS, 40, 31);
    const int wComp  = m.op3(T::Lerp, m.k(1.35f, 38, 35), m.k(0.55f, 38, 36), gustS, 40, 33);
    m.comment("Gusts", 34, 26, 7, 12);

    // Waves: a primary and a companion per knob, four rows each. The slope each
    // train hands on is its own steepness × the gust weight × the distance fade.
    const Pin wA1 = wPrim, wA2 = wComp;
    const Pin wB1 = m.op(T::Multiply, wPrim, fB, 41, 30), wB2 = m.op(T::Multiply, wComp, fB, 41, 31);
    const Pin wC1 = m.op(T::Multiply, wPrim, fC, 41, 32), wC2 = m.op(T::Multiply, wComp, fC, 41, 33);
    constexpr Train kCompanionA{  38.0f, 0.58f, 0.55f, false };
    constexpr Train kCompanionB{ -33.0f, 0.64f, 0.55f, false };
    constexpr Train kCompanionC{  47.0f, 0.71f, 0.60f, false };
    // One hex grid per knob (own cell size from its wavelength, own seed), shared by
    // the knob's train and its companion.
    const Hex hexA = hexCells(m, waveA, vari, px, pz, 3.0f, 50, 0);
    const Hex hexB = hexCells(m, waveB, vari, px, pz, 17.0f, 50, 34);
    const Hex hexC = hexCells(m, waveC, vari, px, pz, 41.0f, 50, 68);
    m.comment("Bombing: one hex grid per wave knob", 50, 0, 14, 100);
    const Wave a  = waveTrain(m, waveA, px, pz, time, kPrimary,    &wA1, nullptr, hexA, 26);
    const Wave a2 = waveTrain(m, waveA, px, pz, time, kCompanionA, &wA2, &a,      hexA, 30);
    const Wave b  = waveTrain(m, waveB, px, pz, time, kPrimary,    &wB1, nullptr, hexB, 34);
    const Wave b2 = waveTrain(m, waveB, px, pz, time, kCompanionB, &wB2, &b,      hexB, 38);
    const Wave c  = waveTrain(m, waveC, px, pz, time, kPrimary,    &wC1, nullptr, hexC, 42);
    const Wave c2 = waveTrain(m, waveC, px, pz, time, kCompanionC, &wC2, &c,      hexC, 46);
    m.comment("Wave A (swell) and its companion", 1, 26, 15, 8);
    m.comment("Wave B and its companion", 1, 34, 15, 8);
    m.comment("Wave C (ripples) and its companion", 1, 42, 15, 8);

    // Chop: four layers of drifting noise slope, from 2.6 m down to 0.17 m per noise
    // cell. Reference 29 (open sea from above) is not a few waves with some noise on top:
    // it is short, irregular wavelets at EVERY scale from a metre to a hand's width, each
    // lit only on its flank, with calm glassy patches between. Two layers left the near
    // field a smooth dark sheet with sparse glints; the finer layers fill the gap down to
    // what a pixel can still resolve (each fades out sooner, see fadeF / fadeG), and they
    // ride different directions and speeds so the pattern does not crawl as one. Strength
    // follows the sum of the three steepnesses, so flat waves (w = 0) mean flat water.
    const int sA = m.un(T::SplitRGBA, waveA, 17, 26);
    const int sB = m.un(T::SplitRGBA, waveB, 17, 27);
    const int sC = m.un(T::SplitRGBA, waveC, 17, 28);
    const Pin drive = m.sum({ Pin{ sA, 3 }, Pin{ sB, 3 }, Pin{ sC, 3 } }, 18, 26);
    const int ampBase0 = m.op(T::Multiply, drive, m.k(kChopBase, 20, 26), 21, 26);
    const int ampBase = m.op(T::Multiply, ampBase0, streamSwitch(add(kc(1.0f), mul(turbulence, kc(0.4f))), kc(1.0f)), 21.5f, 26);
    const int amp1    = m.op(T::Multiply, ampBase, fR, 22, 26);
    const int amp2    = m.op(T::Multiply, m.op(T::Multiply, ampBase, m.k(kChopMid, 22, 27), 22, 27), fR, 23, 27);
    const int amp3    = m.op(T::Multiply, m.op(T::Multiply, ampBase, m.k(kChopFine, 22, 28), 22, 28), fF, 23, 28);
    const int amp4    = m.op(T::Multiply, m.op(T::Multiply, ampBase, m.k(kChopFiner, 22, 29), 22, 29), fG, 23, 29);
    auto drift = [&](const Wave& w, float speed, float col, float row) {
        return std::pair<Pin, Pin>{
            m.op(T::Multiply, w.dirX, m.op(T::Multiply, w.speed, m.k(speed, col, row), col + 1, row), col + 2, row),
            m.op(T::Multiply, w.dirZ, m.op(T::Multiply, w.speed, m.k(speed, col, row + 1), col + 1, row + 1), col + 2, row + 1) };
    };
    const auto d1 = drift(b, 0.55f, 24, 29), d2 = drift(c, 0.9f, 24, 36);
    const auto d3 = drift(b, -0.8f, 24, 43), d4 = drift(c, -1.3f, 24, 50);
    // Each layer is the single lookup (the flow variant's, a still body's with the switch off) or, for a stream, two
    // lookups half a period apart cross-faded (see Stream above).
    auto chop = [&](float size, std::pair<Pin, Pin> d, int amp, Pin fade, float col, float row) {
        const Grad one = rippleLayer(m, cpx, cpz, time, size, d.first, d.second, Pin{ amp }, fade, col, row);
        const Grad ga  = rippleLayer(m, p0x, p0z, time, size, d.first, d.second, Pin{ amp }, fade, col + 10.0f, row);
        const Grad gb  = rippleLayer(m, p1x, p1z, time, size, d.first, d.second, Pin{ amp }, fade, col + 20.0f, row);
        Grad g;
        g.x = streamSwitch(add(mul(ga.x, w0), mul(gb.x, w1)), one.x);
        g.z = streamSwitch(add(mul(ga.z, w0), mul(gb.z, w1)), one.z);
        return g;
    };
    const Grad r1 = chop(2.6f,  d1, amp1, fR, 24, 31);
    const Grad r2 = chop(0.9f,  d2, amp2, fR, 24, 38);
    const Grad r3 = chop(0.4f,  d3, amp3, fF, 24, 45);
    const Grad r4 = chop(0.17f, d4, amp4, fG, 24, 52);
    m.comment("Chop (noise slope, finite differences)", 24, 29, 8, 14);

    const Pin slopesX[] = { a.slopeX, a2.slopeX, b.slopeX, b2.slopeX, c.slopeX, c2.slopeX, r1.x, r2.x, r3.x, r4.x };
    const Pin slopesZ[] = { a.slopeZ, a2.slopeZ, b.slopeZ, b2.slopeZ, c.slopeZ, c2.slopeZ, r1.z, r2.z, r3.z, r4.z };
    // The rings the water physics raised where a body went into or out of the surface
    // (the Water Ripple node, which reads the lighting block the engine fills). Their
    // slope is one more term of the SAME sum, so it leans the one normalised wave normal
    // below and everything downstream (Fresnel, refraction, caustics, the sun glint) sees it;
    // it is added AFTER the gust, because a ring is not a patch of rougher water, and fades
    // with distance for the reason the chop does (a ring is a few decimetres long, under a
    // pixel at the horizon). With no ring in the scene the node returns zeros and the terms
    // add nothing. No parameter: all sixteen HeParams slots are taken.
    const int ring   = m.node(T::WaterRipple, 44, 31);        // position unwired = the fragment's world XZ
    const int fadeRg = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(30.0f, 44, 33), m.k(120.0f, 44, 33.5f), dist, 45, 33), 46, 33);
    const int rs     = m.un(T::SplitRGBA, Pin{ ring, 1 }, 45, 31);
    const int ringX  = m.op(T::Multiply, Pin{ rs, 0 }, fadeRg, 46, 31);
    const int ringZ  = m.op(T::Multiply, Pin{ rs, 1 }, fadeRg, 46, 32);
    // A stream's lean (the ground's slope, from the mesh UV) is one more term: 0 for every other water.
    const Pin leanX = streamSwitch(slX, kc(0.0f)), leanZ = streamSwitch(slZ, kc(0.0f));
    const int sx    = m.op(T::Add, m.op(T::Add, m.op(T::Multiply, m.sum(std::vector<Pin>(std::begin(slopesX), std::end(slopesX)), 41, 26), gust, 44, 26),
                                        ringX, 45, 26), leanX, 45.5f, 26);
    const int sz    = m.op(T::Add, m.op(T::Add, m.op(T::Multiply, m.sum(std::vector<Pin>(std::begin(slopesZ), std::end(slopesZ)), 41, 28), gust, 44, 28),
                                        ringZ, 45, 28), leanZ, 45.5f, 28);
    const int tilt  = m.node(T::Combine3, 45, 27);
    // The mesh normal's x tilt is the shore proximity, not a slope: it goes into the
    // tilt too, so subtracting the tilt leaves the wave slope alone (0 off a landscape).
    // A landscape rotated about Y moves that tilt out of x and into z (and back), so
    // both components get the same treatment — whatever the rotation did to it, it is
    // still exactly (gs.x, gs.z) and subtracting that cancels it regardless of heading.
    m.link(m.op(T::Add, sx, Pin{ gs, 0 }, 45, 25), tilt, 0);
    m.link(m.op(T::Add, sz, Pin{ gs, 2 }, 45, 29), tilt, 2);
    const int waveN = m.un(T::Normalize3, m.op(T::Subtract, geoN, tilt, 46, 27), 47, 27);

    // Fresnel off the WAVE normal with an exposed exponent. The Fresnel node
    // bakes its power and reads the mesh normal, so it would see neither.
    const int ndv  = m.un(T::Saturate, m.op(T::DotProduct, waveN, view, 21, 2), 22, 2);
    const int fres = m.op(T::Power, m.un(T::OneMinus, ndv, 23, 2), fresPow, 24, 2);
    m.comment("Fresnel", 21, 2, 4, 1.6f);

    // Crest finder for the foam: the wind waves' summed height (B, its companion
    // and C) normalised by their summed steepness, −1 (trough) .. 1 (every train
    // at its crest), then 0..1. Whitecaps sit on the steep short waves, not on the
    // long swell, and a threshold on THREE sines leaves crest-shaped streaks where
    // a threshold on all six left round spots.
    const Pin sumH = m.sum({ b.height, b2.height, c.height }, 17, 17);
    const Pin sumS = m.sum({ b.steep, b2.steep, c.steep }, 17, 19);
    const int crest = m.op(T::Add, m.op(T::Multiply, m.op(T::Divide, sumH, sumS, 21, 17), m.k(0.5f, 21, 18), 22, 17),
                           m.k(0.5f, 22, 18), 23, 17);

    // The water's depth under this pixel, as far as the mesh knows it (see "Soft shore"
    // below): e = 1 at the waterline falling to 0 at kShoreFadeDepth metres of water, read
    // from the normal's x tilt. Nothing deeper than that is visible here; on a plane (and in
    // open water) e = 0, the depth is the full fade depth and everything built on it is neutral.
    // Read as the tilt's magnitude in the XZ plane, not x alone: a landscape rotated about Y
    // moves the baked tilt between x and z (zeroing a raw x/y read at 90°) but leaves
    // sqrt(x^2+z^2) exactly where it was, since the local normal only ever had one horizontal
    // component to begin with. A non-uniform X/Z-vs-Y scale on the landscape also scales this
    // read by sx/sy, since mat3(uModel) is what every backend's vertex stage puts the normal
    // through (MaterialShaderLibrary.cpp) — the shader itself still can't see that scale to
    // undo it, so the mesh bakes the inverse ratio in instead (SurfaceOptions::shoreTiltScale,
    // WaterMesh.h/WaterSurface.cpp's shoreTiltScaleOf), and the two cancel.
    const Pin shoreE{ waterData, 0 };   // the Water Surface node decodes it (MaterialGraph.cpp)
    const Pin shoreD{ waterData, 1 };

    // Water body: transmittance exp(-absorption · depth / cos) along the view ray,
    // with the ray bent toward the wave normal by Refraction.
    const int ts    = m.un(T::SplitRGBA, turb, 16, 5);
    const int refrN = m.un(T::Normalize3, m.op3(T::Lerp, geoN, waveN, refr, 21, 5), 22, 5);
    const int ndvR  = m.un(T::Saturate, m.op(T::DotProduct, refrN, view, 23, 5), 24, 5);
    // The depth the tint assumes is Turbidity.y (a guess, no scene depth is read), until the
    // mesh knows better: in the last metre and a half of water before the shore the real depth
    // takes over, so shallow water is as clear as it is shallow (the ground and the shallow
    // colour come through) and thickens to the assumed depth over the metre and a half before.
    // The blend is a smoothstep of e, which is 0 at kShoreFadeDepth: no step where the shore range
    // begins,
    // and in open water (e = 0) this is Turbidity.y itself.
    // tintStart is a user knob (0..1, see ShallowWater param above): a branchless
    // max(tintStart, eps) before it feeds Smoothstep as the non-zero edge — equal
    // Smoothstep edges (tintStart <= 0) are undefined behaviour. A true max rather
    // than an unconditional epsilon add (like shoreW below) so any value already
    // above eps, including the default, passes through unchanged.
    const int epsTint = m.k(0.001f, 13, 3.5f);
    const int tintOk  = m.op(T::Greater, tintStart, epsTint, 13, 4);
    const int tintStartC = m.op3(T::If, tintOk, tintStart, epsTint, 14, 4);
    const int tintMix = m.op3(T::Smoothstep, m.k(0.0f, 14, 5), tintStartC, shoreE, 15, 5);
    const int tintD   = m.op3(T::Lerp, Pin{ ts, 1 }, shoreD, tintMix, 17, 5);
    const int path  = m.op(T::Divide, tintD, m.op(T::Add, ndvR, m.k(0.05f, 24, 6), 25, 5), 26, 5);
    const int dens  = m.op(T::Multiply, m.op(T::Multiply, Pin{ ts, 0 }, path, 27, 5), m.k(-1.0f, 27, 6), 28, 5);
    const int trans = m.op(T::Power, m.k(kE, 28, 6), dens, 29, 5);
    const int body0 = m.op3(T::Lerp, shallow, deep, m.un(T::OneMinus, trans, 30, 6), 31, 5);
    // Thin crests let light through: the shallow colour comes back along the
    // SWELL's crests (the green-blue glow of a wave's top). Read off the long
    // swell alone: the sum of all six trains peaks where they happen to line up,
    // which is a lattice of separate spots, not a wave.
    const Pin swellH = m.sum({ a.height, a2.height }, 31, 8);
    const Pin swellS = m.sum({ a.steep, a2.steep }, 31, 9);
    const int swellCrest = m.op(T::Add, m.op(T::Multiply, m.op(T::Divide, swellH, swellS, 32, 8), m.k(0.5f, 32, 9), 33, 8),
                                m.k(0.5f, 33, 9), 34, 8);
    const int glow  = m.op3(T::Smoothstep, m.k(0.65f, 31, 6), m.k(1.0f, 31, 7), swellCrest, 35, 8);
    // Calm and rough patches differ a little in brightness too (the gust field).
    const int patch = m.op(T::Add, m.k(0.88f, 33, 10), m.op(T::Multiply, gust, m.k(0.12f, 33, 11), 34, 10), 35, 10);
    const int body  = m.op(T::Multiply,
                           m.op(T::Add, body0, m.op(T::Multiply, m.op(T::Multiply, shallow, glow, 36, 6), m.k(0.1f, 36, 7), 37, 6), 38, 6),
                           patch, 39, 6);
    m.comment("Water body (depth tint)", 16, 5, 20, 3);

    // Caustics: two FBM fields drifting apart; where they agree, a bright line.
    // Applied as a brightening of the body (light focused through the surface),
    // soft and wide: a thin white line on the surface is what a cartoon draws.
    const int cs    = m.un(T::SplitRGBA, caus, 16, 9);
    const int ns    = m.un(T::SplitRGBA, waveN, 21, 9);
    const int shift = m.op(T::Multiply, refr, Pin{ cs, 1 }, 22, 10);
    const int cx    = m.op(T::Add, cpx, m.op(T::Multiply, Pin{ ns, 0 }, shift, 23, 9), 24, 9);
    const int cz    = m.op(T::Add, cpz, m.op(T::Multiply, Pin{ ns, 2 }, shift, 23, 10), 24, 10);
    const int cuv   = m.op(T::CombineRGBA, cx, cz, 25, 9);
    const int invC  = m.op(T::Divide, m.k(1.0f, 24, 11), Pin{ cs, 1 }, 25, 11);
    const int pan1  = m.op3(T::Panner, cuv, Pin{ cs, 2 },
                            m.op(T::Multiply, Pin{ cs, 2 }, m.k(0.4f, 25, 12), 26, 12), 26, 9);
    const int pan2  = m.op3(T::Panner, cuv,
                            m.op(T::Multiply, Pin{ cs, 2 }, m.k(-0.6f, 25, 13), 26, 13),
                            m.op(T::Multiply, Pin{ cs, 2 }, m.k(0.8f, 25, 14), 26, 14), 27, 10);
    const int f1    = m.fbm(pan1, invC, 28, 9);
    const int f2    = m.fbm(pan2, m.op(T::Multiply, invC, m.k(1.37f, 27, 12), 28, 11), 29, 10);
    const int gap   = m.un(T::Absolute, m.op(T::Subtract, f1, f2, 30, 9), 31, 9);
    const int web   = m.op(T::Power,
                           m.un(T::Saturate, m.un(T::OneMinus, m.op(T::Multiply, gap, m.k(3.5f, 31, 10), 32, 9), 33, 9), 34, 9),
                           m.k(3.0f, 34, 10), 35, 9);
    const int near  = m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(0.0f, 33, 12), Pin{ cs, 3 }, dist, 34, 12), 35, 12);
    const int caust = m.op(T::Multiply, m.op(T::Multiply, m.op(T::Multiply, web, Pin{ cs, 0 }, 36, 9), trans, 37, 9),
                           near, 38, 9);
    const int lit   = m.op(T::Multiply, body, m.op(T::Add, m.k(1.0f, 38, 10), m.op(T::Multiply, caust, m.k(3.0f, 38, 11), 39, 10), 40, 10), 41, 8);
    m.comment("Caustics", 16, 9, 26, 6);

    // Foam: whitecaps on the highest crests, broken into lace by two scales of
    // drifting noise (a coarse one that decides WHERE, a fine one that decides
    // how it frays), and see-through at its edges.
    const int fs      = m.un(T::SplitRGBA, foam, 16, 16);
    const int thresh  = m.op(T::Subtract, m.k(0.97f, 21, 16), m.op(T::Multiply, Pin{ fs, 0 }, m.k(0.9f, 21, 17), 22, 16), 23, 16);
    const int band    = m.op3(T::Smoothstep, thresh, m.op(T::Add, thresh, m.k(0.15f, 21, 18.5f), 22, 18), crest, 25, 17);
    const int fuv     = m.op3(T::Panner, m.op(T::CombineRGBA, cpx, cpz, 21, 19), Pin{ fs, 3 },
                              m.op(T::Multiply, Pin{ fs, 3 }, m.k(0.5f, 21, 20), 22, 20), 23, 19);
    const int fuv2    = m.op3(T::Panner, m.op(T::CombineRGBA, cpx, cpz, 21, 21), m.op(T::Multiply, Pin{ fs, 3 }, m.k(-0.7f, 21, 22), 22, 22),
                              m.op(T::Multiply, Pin{ fs, 3 }, m.k(0.4f, 21, 23), 22, 23), 23, 21);
    const int invF    = m.op(T::Divide, m.k(1.0f, 23, 20), Pin{ fs, 2 }, 24, 20);
    const int n1      = m.fbm(fuv, invF, 24, 19);
    const int n2      = m.fbm(fuv2, m.op(T::Multiply, invF, m.k(3.1f, 24, 22), 25, 22), 25, 21);
    const int lace    = m.op(T::Add, m.op(T::Multiply, n1, m.k(0.6f, 26, 19), 27, 19),
                             m.op(T::Multiply, n2, m.k(0.4f, 26, 21), 27, 21), 28, 20);
    const int breakup = m.op3(T::Smoothstep, m.k(0.36f, 28, 21), m.k(0.74f, 28, 22), lace, 29, 20);
    const int waveFoam = m.op(T::Multiply, m.op(T::Multiply, band, breakup, 30, 18), Pin{ fs, 1 }, 31, 18);
    // The crest of a strong ring is white too: the Water Ripple node's foam, broken up by the
    // same lace (half of it stays solid so a ring does not turn into dots) and faded with
    // distance like its slope. Zero without a ring, so the sum is the wave foam alone.
    const int ringFoam = m.op(T::Multiply, m.op(T::Multiply, Pin{ ring, 2 }, fadeRg, 31, 19),
                              m.op(T::Add, m.k(0.5f, 31, 20), m.op(T::Multiply, breakup, m.k(0.5f, 31, 21), 32, 20), 33, 20), 34, 19);
    // A stream's streaks: noise stretched along the current (fine across it, long along it), looked up in the two
    // flow-map phases and cross-faded; foam where it is high, in proportion to how fast the water runs and fading
    // with distance like the coarse chop.
    // The streaks are looked up in THREE fixed frames (0, 60 and 120 degrees) and blended by how well each lies
    // along the current (|cos|^8): a frame turned with the current itself would project the world position on a
    // direction that changes from place to place, and 30 m from the origin a degree of turn shifts the pattern by
    // half a streak — the surface then shows contour lines instead of running water. In a fixed frame the pattern
    // only moves, along its own axis, by the share of the current that runs that way (two-phase, like the chop).
    // Two scales in one: broad soft bands of white water with the fine streaks in them.
    auto frameNoise = [&](float ax, float az, Pin phase) {
        const Pin alongK  = add(mul(Pin{ px }, kc(ax)), mul(Pin{ pz }, kc(az)));
        const Pin acrossK = sub(mul(Pin{ pz }, kc(ax)), mul(Pin{ px }, kc(az)));
        const Pin cK      = add(mul(dirX, kc(ax)), mul(dirZ, kc(az)));       // the current's share along this axis
        const Pin alongI  = sub(alongK, mul(mul(cK, spd), mul(phase, kc(kStreamPeriod))));
        const int suv = m.op(T::CombineRGBA, mul(acrossK, kc(1.0f / kStreamStreakW)), mul(alongI, kc(1.0f / kStreamStreakL)),
                             kStreamCols, S());
        const int buv = m.op(T::CombineRGBA, mul(acrossK, kc(1.0f / kStreamBandW)), mul(alongI, kc(1.0f / kStreamBandL)),
                             kStreamCols, S());
        const Pin fine  = Pin{ m.fbm(Pin{ suv }, kc(1.0f), kStreamCols, S()) };
        const Pin broad = Pin{ m.fbm(Pin{ buv }, kc(1.0f), kStreamCols, S()) };
        return add(mul(broad, kc(0.6f)), mul(fine, kc(0.4f)));
    };
    const float kAx[3] = { 1.0f, 0.5f, -0.5f };
    const float kAz[3] = { 0.0f, 0.8660254f, 0.8660254f };
    Pin frameW[3];
    for (int k = 0; k < 3; ++k)
    {
        const Pin c  = add(mul(dirX, kc(kAx[k])), mul(dirZ, kc(kAz[k])));
        const Pin c2 = mul(c, c);
        frameW[k] = mul(mul(c2, c2), mul(c2, c2));   // |cos|^8: one frame carries a place, a narrow cross-fade between
    }
    const Pin wSum = add(add(add(frameW[0], frameW[1]), frameW[2]), kc(1.0e-4f));
    auto streakNoise = [&](Pin phase) {
        const Pin n0 = mul(frameNoise(kAx[0], kAz[0], phase), frameW[0]);
        const Pin n1 = mul(frameNoise(kAx[1], kAz[1], phase), frameW[1]);
        const Pin n2 = mul(frameNoise(kAx[2], kAz[2], phase), frameW[2]);
        return Pin{ m.op(T::Divide, add(add(n0, n1), n2), wSum, kStreamCols, S()) };
    };
    const Pin streakN  = add(mul(streakNoise(ph0), w0), mul(streakNoise(ph1), w1));
    // Aeration: fast water and water that turns takes in air and goes white — the streaks' threshold drops, more
    // of the surface is foam (the rapids of the reference photos), while slow water keeps thin lines.
    const Pin aerSpd   = Pin{ m.op3(T::Smoothstep, kc(1.0f), kc(2.6f), spd, kStreamCols, S()) };
    // (Speed only: the turning is a screen derivative of the interpolated direction, constant per triangle, and as a
    // threshold it would draw the mesh's triangles as white patches.)
    const Pin aer      = aerSpd;
    const Pin streakLo = sub(kc(0.54f), mul(aer, kc(0.18f)));
    const Pin streakHi = sub(kc(0.86f), mul(aer, kc(0.14f)));
    const Pin streakLn = Pin{ m.op3(T::Smoothstep, streakLo, streakHi, streakN, kStreamCols, S()) };
    const Pin streakAmt = mul(mul(streakLn, Pin{ m.un(T::Saturate, mul(spd, kc(0.8f)), kStreamCols, S()) }),
                              mul(Pin{ fC }, add(kc(kStreamStreakAmt), mul(aer, kc(0.55f)))));
    // Very fast water (a fall, a chute) is white: the streaks cover far more of it, as in the photos of waterfalls.
    // ... and flecks of foam where the current bends, in the same noise (so it moves with the water).
    const Pin turnFoam = mul(mul(Pin{ m.op3(T::Smoothstep, kc(0.42f), kc(0.68f), streakN, kStreamCols, S()) }, turbulence), mul(Pin{ fC }, kc(0.3f)));
    const Pin streakFoam = streamSwitch(add(streakAmt, turnFoam), kc(0.0f));
    const int foamAmt = m.un(T::Saturate, m.op(T::Add, m.op(T::Add, waveFoam, ringFoam, 35, 18), streakFoam, 35.5f, 18), 36, 18);
    m.comment("Foam", 16, 16, 16, 8);

    // Soft shore (docs/water-realistic-baseline-2026-10-20.md, Thema 206 Schritt 2). The
    // material pass has no scene depth, so the water mesh brings the water's depth along:
    // each vertex of a landscape's sheet tilts its normal in x by kShoreNormalGain · e
    // (WaterMesh.cpp), e = 1 at the waterline falling to 0 at kShoreFadeDepth metres of
    // water. Read back here (shoreE above) as e = |n.xz| / n.y / gain, depth = (1 − e) ·
    // kShoreFadeDepth — the magnitude, not n.x alone, because a landscape rotated about Y
    // moves the tilt between x and z (Thema 206 Schritt 8). A plane (or any mesh without the
    // channel) has n.x = n.z = 0: e = 0, the depth is the full fade depth, and every term
    // below is exactly neutral (ramp 1, foam 0, the gate shut), so open water is bit for bit
    // what it was.
    //   * alpha ramp: smoothstep over the width, so the edge fades out instead of cutting;
    //   * the ramp's own edge is wobbled by the foam lace, so the line of the water is
    //     organic, not the contour of a lattice cell;
    //   * foam fringe: a lace band over the part of the ramp where it is half there.
    const int shoreW  = m.op(T::Add, m.un(T::Saturate, Pin{ ts, 2 }, 47, 15), m.k(0.001f, 47, 16), 48, 15);      // never 0
    const int shoreGate = m.op(T::Step, m.k(1e-4f, 51, 15), shoreE, 52, 15);                                      // 0 on open water
    const int wobble  = m.op(T::Multiply, m.op(T::Multiply, m.op(T::Subtract, lace, m.k(0.5f, 49, 17), 50, 17), shoreW, 51, 17), m.k(0.6f, 51, 18), 52, 17);
    const int shoreF  = m.op(T::Divide, m.op(T::Add, shoreD, wobble, 53, 12), shoreW, 54, 12);                    // depth in widths
    const int rampS   = m.op3(T::Smoothstep, m.k(0.0f, 53, 14), m.k(1.0f, 53, 14.5f), shoreF, 55, 12);
    const int ramp    = m.op3(T::Lerp, m.k(1.0f, 55, 14), rampS, shoreGate, 56, 12);
    const int fringe  = m.op(T::Multiply,
                             m.op3(T::Smoothstep, m.k(0.04f, 53, 16), m.k(0.14f, 53, 16.5f), shoreF, 55, 16),
                             m.un(T::OneMinus, m.op3(T::Smoothstep, m.k(0.14f, 53, 18), m.k(0.5f, 53, 18.5f), shoreF, 55, 18), 56, 18), 57, 16);
    const int shoreFoam = m.op(T::Multiply, m.op(T::Multiply, fringe, Pin{ ts, 3 }, 58, 16),
                               m.op(T::Add, m.k(0.35f, 57, 19), m.op(T::Multiply, breakup, m.k(0.65f, 57, 20), 58, 19), 59, 19), 60, 16);
    const int foamAll = m.un(T::Saturate, m.op(T::Add, foamAmt, shoreFoam, 61, 16), 62, 16);
    m.comment("Soft shore", 47, 12, 16, 9);

    // Output tail. Far water is rougher: what a pixel can no longer resolve is
    // what a rougher surface averages, and it keeps the horizon from turning into
    // a mirror strip of single-pixel glints.
    const int farRough = m.op(T::Multiply, m.op3(T::Smoothstep, m.k(10.0f, 41, 1), m.k(160.0f, 41, 1.5f), dist, 42, 1),
                              m.k(0.25f, 42, 1.5f), 43, 1);
    const int foamTint = m.op(T::Multiply, foamCol, m.op(T::Add, m.k(0.55f, 42, 8), m.op(T::Multiply, lace, m.k(0.7f, 42, 9), 43, 8), 44, 8), 45, 8);
    // The water's own (diffuse) colour is a faint scatter, not a paint: the colour of water is
    // mostly what it reflects and lets through, so the body colour goes in dim and a little
    // grey (kBodyMute toward its luma: no saturated light blue), lighter where the light still
    // gets through to the floor (trans -> 1: the shallows) and darker where it does not
    // (trans -> 0: deep water). Emissive stays 0, so at night it is dark like the rest of the
    // scene. Foam keeps its own colour (foamTint), and the underside branch below is untouched.
    const int lumaW   = m.node(T::ConstColor, 44, 6);
    const int onesC   = m.node(T::ConstColor, 44, 7);
    {
        MatGraphNode& lw = *m.g.findNode(lumaW);
        lw.p[0] = 0.299f; lw.p[1] = 0.587f; lw.p[2] = 0.114f;
        MatGraphNode& on = *m.g.findNode(onesC);
        on.p[0] = on.p[1] = on.p[2] = 1.0f;
    }
    const int litGray = m.op(T::Multiply, onesC, m.op(T::DotProduct, lit, lumaW, 45, 6), 46, 6);
    const int litMute = m.op3(T::Lerp, lit, litGray, m.k(kBodyMute, 45, 7), 47, 6);
    const int bodyGain = m.op3(T::Lerp, m.k(kBodyDeep, 45, 8), m.k(kBodyShallow, 45, 9), trans, 47, 8);
    const int bodyDim = m.op(T::Multiply, litMute, bodyGain, 48, 6);
    const int base   = m.op3(T::Lerp, bodyDim, foamTint, foamAll, 49, 7);
    // Opacity is what clear water still covers looking straight down. Water that is only
    // centimetres deep covers far less: the floor falls toward kShallowOpacity of itself as
    // the depth goes to 0, from full at kShallowClearDepth metres (a smoothstep, 1 at e = 0
    // where shoreD is kShoreFadeDepth, so neutral outside the shore range).
    // clearDepth is a user knob too: same branchless max(., eps) clamp as tintStart above.
    const int epsClear = m.k(0.001f, 36, 1.5f);
    const int clearOk  = m.op(T::Greater, clearDepth, epsClear, 36, 2);
    const int clearDepthC = m.op3(T::If, clearOk, clearDepth, epsClear, 37, 2);
    const int clearMix = m.op3(T::Smoothstep, m.k(0.0f, 37, 3), clearDepthC, shoreD, 38, 3);
    const int opacEff  = m.op(T::Multiply, opac, m.op3(T::Lerp, opacFloor, m.k(1.0f, 38, 2.5f), clearMix, 39, 2), 40, 2.5f);
    const int bodyA  = m.op3(T::Lerp, opacEff, m.k(1.0f, 39, 3), m.un(T::OneMinus, trans, 39, 4), 40, 3);
    const int alpha1 = m.op3(T::Lerp, bodyA, m.k(1.0f, 40, 4.5f), m.op(T::Multiply, refl, fres, 40, 2), 41, 3);
    const int alpha0 = m.op3(T::Lerp, alpha1, m.k(1.0f, 41, 4.5f), m.op(T::Multiply, foamAmt, m.k(0.85f, 41, 5), 42, 5), 43, 3);
    // The shore: the water (and the wave foam on it) fades in over the width, the
    // shore's own foam comes on top of the ramp and is opaque where it is thick.
    const int alpha  = m.op3(T::Lerp, m.op(T::Multiply, alpha0, ramp, 44, 3.5f), m.k(1.0f, 44, 4.5f),
                             m.op(T::Multiply, shoreFoam, m.k(0.85f, 44, 5), 45, 5), 46, 3);
    const int specO  = m.op(T::Multiply, spec, refl, 41, 0);
    const int roughO = m.op3(T::Lerp, m.op(T::Add, rough, farRough, 44, 2), m.k(0.6f, 43, 2), foamAll, 45, 2);

    // Tessellation, as a switch. The three wave trains again as GEOMETRY: each knob's plain
    // sine (amplitude steepness * length / 2 pi, HE::water::sampleWaves' formula and nothing
    // else: no hex bombing, warp, gust or companions) pushed out along the mesh normal by the
    // tessellation stages, scaled by kTessHeightScale and by the shore factor (the mesh's
    // baked shore proximity: no displacement at the waterline). Because it is exactly the
    // CPU's formula, the underwater post effect and the water physics can follow the very
    // surface that is drawn (HE::water::tessellatedHeight). The Static Switch "Tessellation"
    // gates the Displacement pin: off (the default) the pin is as good as unconnected and the
    // material draws as it always did; on, the water is tessellated (OpenGL, Vulkan, D3D11,
    // D3D12: Metal draws it flat). The chop layers stay a normal-only detail: finer than the mesh.
    auto plainHeight = [&](int knob, float row) {
        const int ks = m.un(T::SplitRGBA, knob, 81, row);
        const Pin dirDeg{ ks, 0 }, spd{ ks, 1 }, len{ ks, 2 }, stp{ ks, 3 };
        const int rad  = m.op(T::Multiply, dirDeg, m.k(kDegToRad, 82, row), 83, row);
        const int dSin = m.un(T::Sine, rad, 84, row);
        const int dCos = m.un(T::Sine, m.op(T::Add, rad, m.k(kHalfPi, 83, row + 1), 84, row + 1), 85, row + 1);
        const int along = m.op(T::Add, m.op(T::Multiply, dCos, px, 86, row), m.op(T::Multiply, dSin, pz, 86, row + 1), 87, row);
        const int kWv   = m.op(T::Divide, m.k(kTau, 82, row + 2), len, 83, row + 2);
        const int ph    = m.op(T::Multiply, kWv, m.op(T::Subtract, along, m.op(T::Multiply, spd, time, 87, row + 1), 88, row), 89, row);
        const int amp   = m.op(T::Divide, stp, kWv, 84, row + 2);          // steepness / k = steepness * length / 2 pi
        return m.op(T::Multiply, amp, m.un(T::Sine, ph, 90, row), 91, row);
    };
    const Pin rawSum = m.sum({ Pin{ plainHeight(waveA, 40) }, Pin{ plainHeight(waveB, 44) }, Pin{ plainHeight(waveC, 48) } }, 92, 40);
    // The shore factor: smoothstep(0, 1, depth / shoreWidth), depth = (1 - shoreE) * 3 m, shoreWidth
    // = the knob's y held to 0.1 .. 3 m (the range the mesh knows).
    const int tessS = m.un(T::SplitRGBA, tessWaves, 92, 42);
    const int tessShoreW = m.op(T::Add, m.k(HE::water::kMinTessShore, 92, 46),
                            m.op(T::Multiply, m.un(T::Saturate, m.op(T::Divide, m.op(T::Subtract, Pin{ tessS, 1 }, m.k(HE::water::kMinTessShore, 92, 47), 93, 47),
                                                                      m.k(HE::water::kMaxTessShore - HE::water::kMinTessShore, 93, 48), 94, 47), 95, 47),
                                 m.k(HE::water::kMaxTessShore - HE::water::kMinTessShore, 94, 48), 96, 47), 97, 47);
    const int tessDepth = m.op(T::Multiply, m.un(T::OneMinus, shoreE, 93, 44), m.k(HE::water::kShoreFadeDepth, 93, 45), 94, 44);
    const int tessOpen = m.un(T::Saturate, m.op(T::Divide, tessDepth, tessShoreW, 95, 44), 96, 44);
    const int tessSmooth = m.op(T::Multiply, m.op(T::Multiply, tessOpen, tessOpen, 97, 44),
                                 m.op(T::Subtract, m.k(3.0f, 97, 45), m.op(T::Multiply, m.k(2.0f, 97, 46), tessOpen, 98, 46), 98, 45), 99, 44);
    const Pin dispSum = m.op(T::Multiply, m.op(T::Multiply, rawSum, tessSmooth, 95, 40), Pin{ tessS, 0 }, 96, 40);
    const int tessSwitch = m.node(T::StaticSwitch, 85, 40);
    {
        MatGraphNode& sw = *m.g.findNode(tessSwitch);
        sw.s    = "Tessellation";
        sw.p[0] = 0.0f;   // off: the pin below is unconnected for the codegen
    }
    m.link(dispSum, tessSwitch, 0);
    m.comment("Tessellation: real waves, off by default (Static Switch)", 80, 38, 7, 9);

    // What the tessellation lifted this fragment by (0 with the switch off): the side test below
    // needs it, because a crest above the camera is the top of the water, not its underside.
    const int liftSwitch = m.node(T::StaticSwitch, 85, 41);
    {
        MatGraphNode& ls = *m.g.findNode(liftSwitch);
        ls.s    = "Tessellation";
        ls.p[0] = 0.0f;
    }
    m.link(dispSum, liftSwitch, 0);
    m.link(m.k(0.0f, 84, 41), liftSwitch, 1);
    const int belowDot = m.op(T::Add, m.op(T::Multiply, m.op(T::DotProduct, geoN, view, 66, 60), dist, 67, 60),
                              m.op(T::Multiply, Pin{ gs, 1 }, liftSwitch, 67, 61), 68, 60);
    const Under under = undersideTerms(m, geoN, view, Pin{ belowDot }, waveN, pan1, pan2, invC, near, Pin{ cs, 0 }, shallow, deep, 66, 0);

    // Every output picks the top or the underside. If is mix(top, under, 0 or 1),
    // so from above it is the old expression exactly — as long as nothing on the
    // underside can turn into NaN or Inf, which undersideTerms keeps to.
    //
    // `under.below` is a PLANE test: the camera under the plane of this fragment. That is everyone
    // under the water, but also a camera beside a stream on a hillside, which is under the plane of
    // every pool above it without being in any of them: each such pool drew as the underside's opaque
    // teal mirror, the blocky corner of the hill close-up (Thema 232 Schritt 13). A tall stream has the
    // same failure the other way round: a camera wet ankle-deep in the foot pool is genuinely IN that
    // body, but its cliff curtain can reach many metres overhead — every fragment of it is still "under
    // the camera's plane" there too (Schritt 15). Flow.z/w close both: z is the mesh's own deepest water
    // (metres), w = 1 when set (both per surface, per frame, RenderExtractor.cpp waterCameraKnob): a
    // camera deeper below the plane than that, plus a margin, is not in this water and gets the top
    // look, which from below at a grazing angle is the sky's Fresnel, the way the pools under the
    // camera look. Over the margin the underside fades out first, so nothing pops. Only with the Flow
    // switch on: the still water is the old water, and a camera that can be in the body (the diver) is
    // never past its depth, so it sees exactly what it saw.
    constexpr float kUndersideMargin = 0.25f;     // m: the depth is read at the lattice's corners
    const int camDepth = m.op(T::Multiply, belowDot, m.k(-1.0f, 70, 8), 71, 8);
    const int reachD   = m.op(T::Add, Pin{ flowS, 2 }, m.k(kUndersideMargin, 70, 9), 71, 9);
    const int depthSet = m.op(T::Greater, Pin{ flowS, 3 }, m.k(0.5f, 70, 10), 71, 10);
    const int notIn    = m.op(T::And, depthSet, m.op(T::Greater, camDepth, reachD, 72, 8), 73, 8);
    const int belowIn  = m.op(T::And, under.below, m.un(T::Not, notIn, 74, 8), 75, 8);
    const int fadeOut  = m.un(T::OneMinus, m.op3(T::Smoothstep, Pin{ flowS, 2 }, reachD, camDepth, 72, 9), 73, 9);
    const int keepU    = m.op3(T::If, depthSet, fadeOut, m.k(1.0f, 73, 10), 74, 10);
    // The test reads the Flow knob in EVERY variant (z = the water's depth the camera can be in, w = 1 when that is set): the
    // renderer sets it per frame (RenderExtractor.cpp): a camera that is not in THIS body of water gets z = -10, so it never
    // sees the underside of a pool above it (the teal slab over a hillside); the camera IN the body gets z = the mesh's own
    // deepest water (or unlimited when that is unknown) — bounded, so a tall stream's curtain far over the camera's actual
    // depth still reads as "not reachable" (Schritt 15). A mesh nobody set it for (w = 0: a plane, another material user)
    // keeps the plain plane test.
    m.comment("From below: only a camera that is in this water (Flow.z/w)", 70, 8, 7, 4);
    const int below  = belowIn;
    const int baseO  = m.op3(T::If, below, m.k(0.0f, 76, 0), base, 77, 0);
    const int specO2 = m.op3(T::If, below, m.k(0.0f, 76, 1), specO, 77, 1);
    const int roughO2 = m.op3(T::If, below, m.k(1.0f, 76, 2), roughO, 77, 2);
    // From below, the underside only shows once the camera is really under the surface: a camera a few
    // centimetres under it (wading, a fly camera on the sand in a puddle) sees THROUGH the sheet instead of
    // a teal ceiling over the whole sky. belowDot is the camera's height over this fragment's plane, so
    // -belowDot is how deep the camera is; the underside fades in over the first metre.
    const int camDepthU = m.op3(T::Smoothstep, m.k(0.0f, 75, 3), m.k(1.0f, 75, 3.5f),
                                m.op(T::Multiply, belowDot, m.k(-1.0f, 75, 4), 76, 4), 76, 3);
    // Times the fade toward "not in this water" above.
    const int alphaU = m.op(T::Multiply, under.alpha, camDepthU, 76, 3.5f);
    const int alphaUSw = m.op(T::Multiply, alphaU, keepU, 75, 3.7f);
    const int alphaO = m.op3(T::If, below, alphaUSw, alpha, 77, 3);
    const int emisO  = m.op3(T::If, below, under.emissive, m.k(0.0f, 76, 4), 77, 4);
    const int normO  = m.op3(T::If, below, m.op(T::Multiply, waveN, m.k(-1.0f, 75, 5), 76, 5), waveN, 77, 5);
    m.comment("Top or underside", 76, 0, 2, 6);

    const int out = m.node(T::Output, 79, 2);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f;                                                  // lit
    o.p[1] = static_cast<float>(MatBlendMode::Translucent);
    o.p[3] = static_cast<float>(MatDomain::Surface);
    m.link(baseO,   out, kMatOutputBaseColorPin);
    m.link(specO2,  out, kMatOutputSpecularPin);
    m.link(roughO2, out, kMatOutputRoughnessPin);
    m.link(emisO,   out, kMatOutputEmissivePin);
    m.link(alphaO,  out, kMatOutputOpacityPin);
    m.link(normO,   out, kMatOutputNormalPin);
    // The displacement reaches about 0.16 m at the default knobs and 3.4x that in a storm
    // (HE::water::windTrain); the clamp is the culling bounds' margin, so it sits above that.
    // Factor 8 at 40 m, none from 160 m: the mesh cells are about a metre, a wave at least 1.6 m.
    o.tess.maxFactor       = 8.0f;
    o.tess.fadeNear        = 40.0f;
    o.tess.fadeFar         = 160.0f;
    o.tess.maxDisplacement = 1.2f;
    m.link(tessSwitch, out, kMatOutputDisplacementPin);
    return m;
}

// The parameters a material promises, in no particular order — the codegen
// numbers slots by first use, not by canvas position.
const std::set<std::string> kWaterParams = {
    "ShallowColor", "DeepColor", "Turbidity", "WaveA", "WaveB", "WaveC", "Surface",
    "ShallowWater", "Opacity", "Refraction", "FoamColor", "Foam",
    "Caustics", "Variation", "Flow",
};   // (TessWaves exists only in the Tessellation permutation; Flow is in every one: the renderer sets its z/w per frame, the underside)

// ── Displacement demo (Thema 207) ────────────────────────────────────────────
// The example for the Output node's Displacement pin: a quilted surface whose
// cushions GPU tessellation pushes out along the normal (D3D11, D3D12, Vulkan,
// OpenGL; Metal and Software draw it flat, the pattern still in the colour).
//
//     height = |sin(pi N u) · sin(pi N v)| · Height,   N = kDemoCells
//
// Plain sine maths and no noise on purpose: value noise hashes a lattice point
// differently on two GPU compilers (docs/material-graph-tessellation-backends-
// 2026-10-18.md, the D3D12/Vulkan band), and as a height that is a crack. The
// height is ZERO on every cell border, and the borders include u, v = 0 and 1,
// where a mesh's UVs jump: the duplicated vertices of a UV sphere's seam and
// poles and of a cube's face edges all stay where they are, so nothing tears.
// N is a baked constant and not a knob for the same reason: a fractional cell
// count would put a cushion's flank on the seam.
//
// The colour reads the same cushion value, so the grooves are dark where the
// surface stays down and the shape shows on a backend that cannot move it.
constexpr float kDemoCells = 4.0f;

Mb displacementDemoMaterial()
{
    Mb m;
    const int height = m.param(T::ParamFloat, "Height", { 0.15f }, "Displacement",
                               "How far a cushion's top rises along the surface normal, in metres. "
                               "0.5 is the Output node's Max Displacement: more is clamped.", 0,
                               0.0f, 0.5f);
    const int top    = m.param(T::ParamColor, "TopColor", { 0.78f, 0.60f, 0.42f }, "Surface",
                               "Colour of the cushion tops.", 1);
    const int groove = m.param(T::ParamColor, "GrooveColor", { 0.16f, 0.10f, 0.07f }, "Surface",
                               "Colour of the grooves between the cushions.", 2);

    const int uv    = m.node(T::UV, 1, 4);
    const int split = m.un(T::SplitRGBA, uv, 2, 4);
    const int cells = m.k(kPi * kDemoCells, 2, 5.5f);
    const int su    = m.un(T::Sine, m.op(T::Multiply, Pin{ split, 0 }, cells, 3, 4), 4, 4);
    const int sv    = m.un(T::Sine, m.op(T::Multiply, Pin{ split, 1 }, cells, 3, 5), 4, 5);
    const int quilt = m.un(T::Absolute, m.op(T::Multiply, su, sv, 5, 4.5f), 6, 4.5f);
    m.comment("Cushions: zero on every cell border", 1, 4, 6, 2.5f);

    const int disp  = m.op(T::Multiply, quilt, height, 7, 3);
    const int base  = m.op3(T::Lerp, groove, top, quilt, 7, 1);
    // Two constants made in one argument list would take their ids in the order the
    // compiler happens to evaluate it (Clang first-first, MSVC and GCC last-first), so
    // the .hasset would differ per platform: name them in order.
    const int roughB  = m.k(0.5f, 6, 7);
    const int roughA  = m.k(0.85f, 6, 6);
    const int rough = m.op3(T::Lerp, roughA, roughB, quilt, 7, 6);

    const int out = m.node(T::Output, 9, 3);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f;                                                  // lit
    o.p[1] = static_cast<float>(MatBlendMode::Opaque);
    o.p[3] = static_cast<float>(MatDomain::Surface);
    // Full factor up to 8 m, none from 40 m on; the clamp is the Height slider's top.
    o.tess.maxFactor       = 16.0f;
    o.tess.fadeNear        = 8.0f;
    o.tess.fadeFar         = 40.0f;
    o.tess.maxDisplacement = 0.5f;
    m.link(base,  out, kMatOutputBaseColorPin);
    m.link(rough, out, kMatOutputRoughnessPin);
    m.link(disp,  out, kMatOutputDisplacementPin);
    return m;
}

const std::set<std::string> kDisplacementDemoParams = { "Height", "TopColor", "GrooveColor" };

// ── SeasonLeaves (Thema 330): the example for the season and weather functions ──
// A leaf colour that follows the year with nothing but two function calls: MF_Season
// tints it (white in summer, so summer is LeafColor itself) and thins it out toward
// winter, MF_WeatherSnow lays the Weather panel's Snow Cover on what faces up. No node
// here knows what a season is. The plant materials of the vegetation generator start
// from this wiring.
//
// The leaf fall is a mask of holes that open as Leaf Density drops. Sines and not a
// noise, for the reason the displacement demo gives: one field on every GPU compiler.
constexpr float kLeafCells = 6.0f;

Mb seasonLeavesMaterial()
{
    Mb m;
    const int leaf     = m.param(T::ParamColor, "LeafColor", { 0.20f, 0.42f, 0.12f }, "Surface",
                                 "The leaves' colour in summer. The other seasons tint it.", 0);
    const int strength = m.param(T::ParamFloat, "SeasonTint", { 1.0f }, "Seasons",
                                 "How strongly the season colours the leaves: 0 keeps the summer colour all year.", 1,
                                 0.0f, 1.0f);
    const int winter   = m.param(T::ParamFloat, "WinterLeaves", { 0.0f }, "Seasons",
                                 "How much of the foliage is left in deep winter: 0 is bare, 1 evergreen.", 2,
                                 0.0f, 1.0f);

    const int season = m.node(T::FunctionCall, 2, 1);
    m.g.findNode(season)->s = kSeasonFunctionPath;
    m.link(strength, season, 0);   // Tint Strength
    m.link(winter,   season, 1);   // Winter Leaves
    const Pin tint{ season, 8 }, density{ season, 9 };
    const int tinted = m.op(T::Multiply, leaf, tint, 4, 0);

    // Snow where the surface faces up: MF_WeatherSnow wants the slope, 1 − normal.y.
    const int normal = m.node(T::NormalWS, 1, 4);
    const int nSplit = m.un(T::SplitRGBA, normal, 2, 4);
    const int slope  = m.un(T::OneMinus, Pin{ nSplit, 1 }, 3, 4);
    const int snowFn = m.node(T::FunctionCall, 4, 4);
    m.g.findNode(snowFn)->s = kWeatherSnowFunctionPath;
    m.link(slope, snowFn, 0);      // Slope; Max Slope and Height Bias keep their defaults
    const int snowCol = m.node(T::ConstColor, 4, 2);
    for (int i = 0; i < 3; ++i) m.g.findNode(snowCol)->p[i] = 0.90f;
    const int base   = m.op3(T::Lerp, tinted, snowCol, Pin{ snowFn, 0 }, 6, 1);
    m.comment("Season tint, then the weather's snow on top", 2, 0, 5, 5);

    // Leaf fall: a hole opens where the cushion value is above the density.
    const int uv    = m.node(T::UV, 1, 7);
    const int split = m.un(T::SplitRGBA, uv, 2, 7);
    const int cells = m.k(kPi * kLeafCells, 2, 8.5f);
    const int su    = m.un(T::Sine, m.op(T::Multiply, Pin{ split, 0 }, cells, 3, 7), 4, 7);
    const int sv    = m.un(T::Sine, m.op(T::Multiply, Pin{ split, 1 }, cells, 3, 8), 4, 8);
    const int quilt = m.un(T::Absolute, m.op(T::Multiply, su, sv, 5, 7.5f), 6, 7.5f);
    // Squeezed into 0.01..0.99 so density 1 keeps every pixel and density 0 none.
    const int kScale = m.k(0.98f, 6, 8.5f);
    const int kBias  = m.k(0.01f, 7, 8.5f);
    const int edge   = m.op(T::Add, m.op(T::Multiply, quilt, kScale, 7, 7.5f), kBias, 8, 7.5f);
    const int mask   = m.op(T::Step, edge, density, 9, 7);
    m.comment("Leaf fall: holes open as Leaf Density drops", 1, 7, 9, 2.5f);

    const int rough = m.k(0.7f, 9, 3);
    const int out = m.node(T::Output, 11, 3);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f;                                                  // lit
    o.p[1] = static_cast<float>(MatBlendMode::Masked);
    o.p[3] = static_cast<float>(MatDomain::Surface);
    m.link(base,  out, kMatOutputBaseColorPin);
    m.link(rough, out, kMatOutputRoughnessPin);
    m.link(mask,  out, kMatOutputOpacityPin);
    return m;
}

const std::set<std::string> kSeasonLeavesParams = { "LeafColor", "SeasonTint", "WinterLeaves" };

// ── Water spray (Thema 232) ──────────────────────────────────────────────────
// The particles of a waterfall's curtain, the drops thrown at its foot and the mist
// over it (WaterSurface.cpp's spray emitters). Drawn as a particle BAND (RenderWorld.h,
// kParticleBandLevels): one quad per particle in world space, a Streak stretched along
// the drop's velocity, a Puff turned by its own angle, so the shape is this graph's and
// the same on every backend. The band's UV carries the particle:
//
//     q      = fract(uv)                          the quad's own UV
//     fade   = floor(uv.y) / 64                   alpha over life
//     seed   = floor(uv.x) / 64                   fixed per particle
//     core   = saturate(1 - |2 q - 1|^2)          a soft disk
//     clumps = smoothstep(0, 0.35, 0.85 core + 0.75 fbm(q * (1.8, 1.0) + seed * (7.3, 3.1) - (0, 0.6 t)) - 0.65)
//     opacity = saturate(clumps * sqrt(core) * fade * (0.8 + 0.4 seed))
//
// The fbm moves with the seed, so no two drops are the same blob and a streak frays
// along its length instead of being a capsule; the slow time term lets it boil. Lit,
// with a little self light so a curtain seen against the sun is not a grey sheet.
Mb waterSprayMaterial()
{
    Mb m;
    const int pd    = m.node(T::ParticleData, 0, 0);
    const int quad  = m.un(T::SplitRGBA, Pin{ pd, 0 }, 1, 0);
    const Pin fu{ quad, 0 }, fv{ quad, 1 };
    const Pin fade{ pd, 1 }, seed{ pd, 2 };
    m.comment("The particle: its quad, fade over life, seed (Particle node)", 0, 0, 5, 4.5f);

    const int two   = m.k(2.0f, 5, 0);
    const int one   = m.k(1.0f, 5, 1);
    const int pxm   = m.op(T::Multiply, fu, two, 6, 0);
    const int px    = m.op(T::Subtract, pxm, one, 7, 0);
    const int pym   = m.op(T::Multiply, fv, two, 6, 1);
    const int py    = m.op(T::Subtract, pym, one, 7, 1);
    const int px2   = m.op(T::Multiply, px, px, 8, 0);
    const int py2   = m.op(T::Multiply, py, py, 8, 1);
    const int r2    = m.op(T::Add, px2, py2, 9, 0);
    const int inv   = m.un(T::OneMinus, r2, 10, 0);
    const int core  = m.un(T::Saturate, inv, 11, 0);
    m.comment("A soft disk on the quad", 5, 0, 7, 2.5f);

    const int time  = m.node(T::Time, 5, 6);
    const int ku    = m.k(1.8f, 5, 3);
    const int kv    = m.k(1.0f, 5, 4);
    const int ksu   = m.k(7.3f, 5, 5);
    const int ksv   = m.k(3.1f, 6, 5);
    const int kt    = m.k(0.6f, 6, 6);
    const int uS    = m.op(T::Multiply, fu, ku, 6, 3);
    const int sU    = m.op(T::Multiply, seed, ksu, 7, 5);
    const int nu    = m.op(T::Add, uS, sU, 8, 3);
    const int vS    = m.op(T::Multiply, fv, kv, 6, 4);
    const int sV    = m.op(T::Multiply, seed, ksv, 7, 6);
    const int tS    = m.op(T::Multiply, time, kt, 7, 7);
    const int nv0   = m.op(T::Add, vS, sV, 8, 4);
    const int nv    = m.op(T::Subtract, nv0, tS, 9, 4);
    const int nuv   = m.op(T::CombineRGBA, nu, nv, 10, 3);
    const int nscale = m.k(3.0f, 10, 4);
    const int noise = m.fbm(nuv, nscale, 11, 3);
    m.comment("Breakup: noise on the quad, moved by the seed", 5, 3, 7, 4.5f);

    const int k09   = m.k(0.85f, 12, 1);
    const int k06   = m.k(0.75f, 12, 3);
    const int k055  = m.k(0.65f, 13, 2);
    const int coreS = m.op(T::Multiply, core, k09, 13, 0);
    const int noiseS = m.op(T::Multiply, noise, k06, 13, 3);
    const int dsum  = m.op(T::Add, coreS, noiseS, 14, 1);
    const int d     = m.op(T::Subtract, dsum, k055, 15, 1);
    const int e0    = m.k(0.0f, 15, 2);
    const int e1    = m.k(0.35f, 15, 3);
    const int clumps = m.op3(T::Smoothstep, e0, e1, d, 16, 1);
    const int half  = m.k(0.5f, 16, 0);
    const int soft  = m.op(T::Power, core, half, 17, 0);
    const int shape = m.op(T::Multiply, clumps, soft, 18, 1);
    // Each particle a little its own strength (0.8..1.2 by its seed): enough that a sheet is not a flat board,
    // little enough that it does not break into stripes.
    const int kv0   = m.k(0.8f, 17, 3);
    const int kv1   = m.k(0.4f, 17, 4);
    const int vary  = m.op(T::Add, kv0, m.op(T::Multiply, seed, kv1, 18, 4), 19, 3);
    const int faded = m.op(T::Multiply, shape, fade, 19, 1);
    const int alpha = m.un(T::Saturate, m.op(T::Multiply, faded, vary, 20, 1), 21, 1);
    m.comment("Clumps x fade over life", 12, 0, 8, 4);

    const int base  = m.node(T::ConstColor, 18, 3);
    m.g.findNode(base)->p[0] = 0.86f;
    m.g.findNode(base)->p[1] = 0.91f;
    m.g.findNode(base)->p[2] = 0.95f;
    const int kGlow = m.k(0.12f, 18, 4);
    const int glow  = m.op(T::Multiply, base, kGlow, 19, 4);
    const int rough = m.k(0.35f, 19, 5);

    const int out = m.node(T::Output, 23, 2);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f;                                                  // lit
    o.p[1] = static_cast<float>(MatBlendMode::Translucent);
    o.p[3] = static_cast<float>(MatDomain::Surface);
    o.sortPriority = 1;                                             // lies on the water: drawn after it
    m.link(base,  out, kMatOutputBaseColorPin);
    m.link(rough, out, kMatOutputRoughnessPin);
    m.link(glow,  out, kMatOutputEmissivePin);
    m.link(alpha, out, kMatOutputOpacityPin);
    return m;
}

const std::set<std::string> kWaterSprayParams = {};

// ── Water foam around obstacles (Thema 232) ──────────────────────────────────
// The foam a WaterObstacleComponent gathers where the water runs past it: a band around the obstacle's footprint
// (HE::water::obstacleFoam, rebuilt each frame). What the band carries:
//
//     s        = fract(uv.x)             0 at the obstacle .. 1 at the foam's outer edge
//     strength = floor(uv.x) / 16        foam setting x current
//     facing   = 2 uv.y - 1              1 = the face the water runs into, -1 = straight downstream
//     flow     = n.xz / n.y / 0.25       the way the water runs here (along the face close in) x its share of speed
//
// and what it draws, as a rock in a river does:
//     pillow  = smoothstep(0.15, 0.9, facing) * (1 - s)^0.7       piled white water against the upstream face
//     eddy    = smoothstep(0.3, 0.95, -facing) * (1 - s)          the calm right behind it
//     body    = (1 - s)^1.2 * (1 - 0.75 eddy)                     the collar round the sides
//     streaks = smoothstep(0.5, 0.78, fbm(2.4 across, 0.45 along - 2 t |flow|))   along the LOCAL flow
//     lace    = 0.65 fbm(1.3 p) + 0.35 fbm(3.7 p + 7),  p = world.xz - 1.2 t flow
//     opacity = saturate(1.15 strength (pillow smoothstep(0.2, 0.55, lace) + body smoothstep(0.5, 0.8, lace)
//                                       + smoothstep(0, 0.3, s) (1 - s)^0.5 streaks (0.35 + 0.65 (1 - facing^2))))
Mb waterFoamMaterial()
{
    Mb m;
    auto K = [&](float v, float col, float row) { return m.k(v, col, row); };
    // The band.
    const int band  = m.node(T::FoamBandData, 0, 0);
    const Pin s{ band, 0 }, strength{ band, 1 }, facing{ band, 2 };
    const int oneMs = m.un(T::OneMinus, s, 5, 1);
    m.comment("The band: ring, strength, facing, flow (Foam Band node)", 0, 0, 6, 4);

    // The flow here, its speed share and unit direction.
    const int flowS = m.un(T::SplitRGBA, Pin{ band, 3 }, 1, 5);
    const Pin fx{ flowS, 0 }, fz{ flowS, 1 };
    const int zero  = K(0.0f, 3, 7);
    const int flow3 = m.op3(T::Combine3, fx, zero, fz, 4, 5);
    const int fdot  = m.op(T::DotProduct, flow3, flow3, 5, 5);
    const int kEps  = K(1.0e-6f, 5, 6);
    const int fsq   = m.op(T::Add, fdot, kEps, 6, 5);
    const int half  = K(0.5f, 6, 6);
    const int fspd  = m.op(T::Power, fsq, half, 7, 5);
    const int dirX  = m.op(T::Divide, fx, fspd, 8, 5);
    const int dirZ  = m.op(T::Divide, fz, fspd, 8, 6);
    m.comment("The flow here: speed share and direction", 0, 5, 9, 3);

    // World position, the lace (carried with the flow) and the streaks (in the flow's own frame).
    const int wp    = m.node(T::WorldPos, 0, 9);
    const int swp   = m.un(T::SplitRGBA, wp, 1, 9);
    const int time  = m.node(T::Time, 0, 10);
    const int kBack = K(-1.2f, 1, 11);
    const int tBack = m.op(T::Multiply, time, kBack, 2, 11);
    const int offX  = m.op(T::Multiply, fx, tBack, 3, 10);
    const int offZ  = m.op(T::Multiply, fz, tBack, 3, 11);
    const int px    = m.op(T::Add, Pin{ swp, 0 }, offX, 4, 10);
    const int pz    = m.op(T::Add, Pin{ swp, 2 }, offZ, 4, 11);
    const int puv   = m.op(T::CombineRGBA, px, pz, 5, 10);
    const int scBig = K(1.3f, 5, 11);
    const int nBig  = m.fbm(puv, scBig, 6, 10);
    const int off7  = K(7.0f, 5, 12);
    const int puv2  = m.op(T::Add, puv, off7, 6, 12);
    const int scFine = K(3.7f, 6, 13);
    const int nFine = m.fbm(puv2, scFine, 7, 12);
    const int k065  = K(0.65f, 7, 10);
    const int k035  = K(0.35f, 8, 13);
    const int bigS  = m.op(T::Multiply, nBig, k065, 8, 10);
    const int fineS = m.op(T::Multiply, nFine, k035, 9, 12);
    const int lace  = m.op(T::Add, bigS, fineS, 10, 11);
    // along = p . dir, across = p . (-dirZ, dirX)
    const int aX    = m.op(T::Multiply, Pin{ swp, 0 }, dirX, 4, 14);
    const int aZ    = m.op(T::Multiply, Pin{ swp, 2 }, dirZ, 4, 15);
    const int along = m.op(T::Add, aX, aZ, 5, 14);
    const int cX    = m.op(T::Multiply, Pin{ swp, 2 }, dirX, 4, 16);
    const int cZ    = m.op(T::Multiply, Pin{ swp, 0 }, dirZ, 4, 17);
    const int across = m.op(T::Subtract, cX, cZ, 5, 16);
    const int kAc   = K(2.4f, 5, 18);
    const int kAl   = K(0.45f, 5, 19);
    const int acS   = m.op(T::Multiply, across, kAc, 6, 16);
    const int alS   = m.op(T::Multiply, along, kAl, 6, 14);
    const int kRun  = K(2.0f, 6, 18);
    const int tSpd  = m.op(T::Multiply, time, fspd, 7, 17);
    const int run   = m.op(T::Multiply, tSpd, kRun, 8, 17);
    const int alT   = m.op(T::Subtract, alS, run, 9, 15);
    const int stUV  = m.op(T::CombineRGBA, acS, alT, 10, 15);
    const int kOne  = K(1.0f, 10, 17);
    const int stN   = m.fbm(stUV, kOne, 11, 15);
    const int e05   = K(0.5f, 11, 16);
    const int e078  = K(0.78f, 11, 17);
    const int streaks = m.op3(T::Smoothstep, e05, e078, stN, 12, 15);
    m.comment("Lace with the flow; streaks along the local flow (bending round the obstacle)", 0, 9, 13, 11);

    // Pillow, eddy, body.
    const int p015  = K(0.15f, 12, 1);
    const int p09   = K(0.9f, 12, 2);
    const int pillowF = m.op3(T::Smoothstep, p015, p09, facing, 13, 1);
    const int k07   = K(0.7f, 12, 3);
    const int edgeSoft = m.op(T::Power, oneMs, k07, 13, 3);
    const int pillow = m.op(T::Multiply, pillowF, edgeSoft, 14, 2);
    const int kNeg  = K(-1.0f, 13, 5);
    const int negF  = m.op(T::Multiply, facing, kNeg, 14, 5);
    const int e03   = K(0.3f, 14, 6);
    const int e095  = K(0.95f, 14, 7);
    const int eddyF = m.op3(T::Smoothstep, e03, e095, negF, 15, 5);
    const int eddy  = m.op(T::Multiply, eddyF, oneMs, 16, 5);
    const int k12   = K(1.2f, 12, 8);
    const int edge  = m.op(T::Power, oneMs, k12, 13, 8);
    const int k075  = K(0.75f, 15, 8);
    const int eddyS = m.op(T::Multiply, eddy, k075, 16, 8);
    const int calm  = m.un(T::OneMinus, eddyS, 17, 8);
    const int body  = m.op(T::Multiply, edge, calm, 18, 8);
    m.comment("Pillow upstream, eddy behind, collar round", 12, 0, 7, 9);

    // The three parts and their lace.
    const int l02   = K(0.2f, 19, 1);
    const int l055  = K(0.55f, 19, 2);
    const int lP    = m.op3(T::Smoothstep, l02, l055, lace, 20, 1);
    const int partP = m.op(T::Multiply, pillow, lP, 21, 1);
    const int l05   = K(0.5f, 19, 4);
    const int l08   = K(0.8f, 19, 5);
    const int lB    = m.op3(T::Smoothstep, l05, l08, lace, 20, 4);
    const int partB = m.op(T::Multiply, body, lB, 21, 4);
    const int fsq2  = m.op(T::Multiply, facing, facing, 19, 7);
    const int sideW = m.un(T::OneMinus, fsq2, 20, 7);
    const int k065s = K(0.65f, 20, 8);
    const int k035s = K(0.35f, 20, 9);
    const int sideM = m.op(T::Multiply, sideW, k065s, 21, 8);
    const int sideS = m.op(T::Add, k035s, sideM, 22, 8);
    const int k05e  = K(0.5f, 19, 10);
    const int stOut = m.op(T::Power, oneMs, k05e, 20, 10);
    const int st0   = K(0.0f, 19, 11);
    const int st03  = K(0.3f, 19, 12);
    const int stIn  = m.op3(T::Smoothstep, st0, st03, s, 20, 11);      // off the rock's face: no rings round it
    const int stEdge = m.op(T::Multiply, stOut, stIn, 21, 11);
    const int stE   = m.op(T::Multiply, streaks, stEdge, 21, 10);
    const int partS = m.op(T::Multiply, stE, sideS, 22, 10);
    const int sum1  = m.op(T::Add, partP, partB, 23, 2);
    const int sum   = m.op(T::Add, sum1, partS, 24, 4);
    const int k115  = K(1.15f, 23, 6);
    const int sumS  = m.op(T::Multiply, sum, strength, 25, 4);
    const int sumK  = m.op(T::Multiply, sumS, k115, 26, 5);
    const int alpha = m.un(T::Saturate, sumK, 27, 5);
    m.comment("Pillow + collar + streaks, x strength", 19, 0, 9, 11);

    const int base  = m.node(T::ConstColor, 25, 7);
    m.g.findNode(base)->p[0] = 0.92f;
    m.g.findNode(base)->p[1] = 0.95f;
    m.g.findNode(base)->p[2] = 0.97f;
    const int kGlow = K(0.06f, 25, 8);
    const int glow  = m.op(T::Multiply, base, kGlow, 26, 8);
    const int rough = K(0.6f, 26, 9);

    const int out = m.node(T::Output, 29, 4);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f;                                                  // lit
    o.p[1] = static_cast<float>(MatBlendMode::Translucent);
    o.p[3] = static_cast<float>(MatDomain::Surface);
    o.sortPriority = 1;                                             // lies on the water: drawn after it
    m.link(base,  out, kMatOutputBaseColorPin);
    m.link(rough, out, kMatOutputRoughnessPin);
    m.link(glow,  out, kMatOutputEmissivePin);
    m.link(alpha, out, kMatOutputOpacityPin);
    return m;
}

const std::set<std::string> kWaterFoamParams = {};

// A cap on the longest wire chain, well inside what the editor's own stack
// holds on every platform (CMakeLists.txt "MSVC main-thread stack"). A graph
// that creeps past it fails here, not in a Debug test on another OS.
constexpr int kMaxChain = 90;

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: mat_gen <output-dir>\n");
        return 2;
    }
    const std::string outDir = argv[1];
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    // ORDER IS IDENTITY: the index picks the UUID, and a scene that already uses
    // one of these stores that UUID. Append, never reorder.
    struct Entry { const char* name; Mb mb; const std::set<std::string>* params; bool doubleSided; };
    std::vector<Entry> entries;
    entries.push_back({ "Water", waterMaterial(), &kWaterParams, true });
    entries.push_back({ "DisplacementDemo", displacementDemoMaterial(), &kDisplacementDemoParams, false });
    entries.push_back({ "WaterSpray", waterSprayMaterial(), &kWaterSprayParams, true });
    entries.push_back({ "WaterFoam", waterFoamMaterial(), &kWaterFoamParams, true });

    // SeasonLeaves calls engine material functions. The check below compiles them from the
    // builders; the load in pass 2 reads the files matfn_gen wrote next to the output folder
    // (<EngineContent>/MaterialFunctions), so matfn_gen runs before mat_gen.
    const std::string engineRoot = std::filesystem::path(outDir).parent_path().string();

    // The ready-made UI materials (UI_Sheen …). Their graphs are built in
    // HE_Core (UIEffectMaterials.h) because the tests compile against the same
    // builders; here they only get a file and the same checks as the rest.
    // Sized up front: the entries keep a pointer into it.
    std::vector<std::set<std::string>> uiParams(static_cast<size_t>(UIEffectMaterial::COUNT));
    for (size_t i = 0; i < uiParams.size(); ++i)
    {
        const auto kind = static_cast<UIEffectMaterial>(i);
        for (const std::string& n : uiEffectMaterialParams(kind)) uiParams[i].insert(n);
        Mb mb;
        mb.g = buildUIEffectMaterial(kind);
        entries.push_back({ uiEffectMaterialName(kind), std::move(mb), &uiParams[i], false });
    }
    // After the UI materials: they took entries 4..14 on release/0.8.0 first, so SeasonLeaves is 15.
    entries.push_back({ "SeasonLeaves", seasonLeavesMaterial(), &kSeasonLeavesParams, true });

    int ok = 0, index = 0;
    for (Entry& e : entries)
    {
        const std::string file = std::string(e.name) + ".hasset";
        bool good = e.mb.ok;

        // Check the graph BEFORE writing anything: the exposed set must be the
        // promised one exactly, inside the slot budget, and texture-free (an
        // engine material must not depend on a file the project may not have).
        const MatShaderGen gen = generateFragment(e.mb.g, weatherFunctionLoader());
        if (gen.glsl.find("missing function") != std::string::npos)
            { std::fprintf(stderr, "  %s: calls a function the loader does not know\n", e.name); good = false; }
        std::set<std::string> got;
        for (const MatParamSlot& s : gen.params) got.insert(s.name);
        for (const std::string& n : *e.params)
            if (!got.count(n)) { std::fprintf(stderr, "  %s: parameter '%s' is not exposed\n", e.name, n.c_str()); good = false; }
        for (const std::string& n : got)
            if (!e.params->count(n)) { std::fprintf(stderr, "  %s: unexpected parameter '%s'\n", e.name, n.c_str()); good = false; }
        if (static_cast<int>(gen.params.size()) > kMatMaxParams)
            { std::fprintf(stderr, "  %s: %zu parameters, budget is %d\n", e.name, gen.params.size(), kMatMaxParams); good = false; }
        if (!gen.textures.empty())
            { std::fprintf(stderr, "  %s: samples %zu texture(s); engine materials must not\n", e.name, gen.textures.size()); good = false; }
        if (gen.glsl.empty()) { std::fprintf(stderr, "  %s: codegen produced no shader\n", e.name); good = false; }
        const int chain = longestChain(e.mb.g);
        if (chain > kMaxChain)
            { std::fprintf(stderr, "  %s: longest wire chain is %d nodes, cap is %d\n", e.name, chain, kMaxChain); good = false; }
        if (!good) { std::fprintf(stderr, "  FAILED %s — nothing written\n", e.name); ++index; continue; }

        MaterialAsset a;
        a.type          = HE::AssetType::Material;
        a.name          = e.name;
        a.path          = file;
        a.id            = HE::UUID{ kMatBaseHi + static_cast<uint64_t>(index), 0x0000000000000001ULL };
        a.nodeGraphJson = materialGraphToJson(e.mb.g);
        // Not read by any backend today (every draw is two-sided), but it is
        // the truth about a water plane seen from below.
        a.doubleSided   = e.doubleSided;

        // Pass 1 writes the graph; pass 2 writes what the editor's load path
        // makes of it (see the header: the packer ships the baked fields).
        bool written = false;
        {
            ContentManager cm(outDir);
            written = cm.saveAsset(a);
        }
        if (written)
        {
            ContentManager cm(outDir);
            cm.setEngineContentRoot(engineRoot);
            const HE::UUID id = cm.loadAsset(file);
            MaterialAsset* m = cm.getMaterialMutable(id);
            written = m && id == a.id && m->graphParamNames.size() == gen.params.size()
                   && !m->customShaderFragGlsl.empty() && cm.saveAsset(*m);
        }

        if (written)
        {
            std::printf("  %-8s %3zu nodes  chain %2d  %2zu params  blend %u  slots:",
                        e.name, e.mb.g.nodes.size(), chain, gen.params.size(), unsigned(gen.blendMode));
            for (const MatParamSlot& s : gen.params) std::printf(" %s", s.name.c_str());
            std::printf("\n");
            ++ok;
        }
        else
            std::fprintf(stderr, "  FAILED to write %s\n", file.c_str());
        ++index;
    }

    std::printf("mat_gen: wrote %d/%zu materials to %s\n", ok, entries.size(), outDir.c_str());
    return ok == static_cast<int>(entries.size()) ? 0 : 1;
}
