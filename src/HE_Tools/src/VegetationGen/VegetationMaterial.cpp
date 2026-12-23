#include "VegetationMaterial.h"

#include "MaterialBuilder.h"
#include "VegetationMesh.h" // kVegetationPhaseLevels

#include <algorithm>
#include <cassert>

namespace HE
{
namespace
{

using namespace MatBuild;

// Constants are named one by one: made inside an argument list they would take their ids in
// the order the compiler evaluates it, and the file would differ per platform.

// 2x - 1. The 1 is a Vector2: a UV has no third component, and a dot product must not get one.
int centred(Mb& m, Pin x, float col, float row)
{
    const int two = m.k(2.0f, col, row + 0.7f), one = m.node(T::ConstVec2, col + 1, row + 0.7f);
    m.g.findNode(one)->p[0] = m.g.findNode(one)->p[1] = 1.0f;
    const int twice = m.op(T::Multiply, x, two, col, row);
    return m.op(T::Subtract, twice, one, col + 1, row);
}

// The leaf shapes return how far a point is outside the leaf: below 1 is leaf.

// Leaves in pairs along a middle rib, as ellipses in a grid that leans towards the tip. x is 0
// on the rib and 1 at the card's edge; the result is along^2 + across^2 + more^2.
struct Pinnate { float pairs, lean, narrow; };

int pinnate(Mb& m, const Pinnate& s, Pin x, Pin v, Pin across, Pin more, float col, float row)
{
    const int pairs = m.k(s.pairs, col, row + 0.7f), lean = m.k(s.lean, col, row + 1.7f);
    const int narrow = m.k(s.narrow, col + 4, row + 1.7f);
    const int up    = m.op(T::Multiply, v, pairs, col, row);
    const int back  = m.op(T::Multiply, x, lean, col, row + 1);
    const int leaf  = m.un(T::Fract, m.op(T::Subtract, up, back, col + 1, row), col + 2, row);
    const int along = m.op(T::Multiply, centred(m, leaf, col + 3, row), narrow, col + 5, row);
    const int d     = m.op(T::Combine3, along, across, col + 6, row);
    if (more.n) m.link(more, d, 2);
    return m.op(T::DotProduct, d, d, col + 7, row);
}

// Four pairs of leaves, widest near their middle.
int twig(Mb& m, Pin x, Pin v, Pin more, float col, float row)
{
    const int widest = m.k(0.45f, col, row + 3.2f), narrow = m.k(1.9f, col + 1, row + 3.2f);
    const int off    = m.op(T::Subtract, x, widest, col, row + 2.5f);
    const int across = m.op(T::Multiply, off, narrow, col + 1, row + 2.5f);
    return pinnate(m, { 4.0f, 1.3f, 1.05f }, x, v, across, more, col, row);
}

// Twelve pairs that start on the rib and get shorter towards the tip.
int frond(Mb& m, Pin x, Pin v, Pin more, float col, float row)
{
    const int foot   = m.k(1.05f, col, row + 3.2f), tip = m.k(3.7f, col, row + 3.9f);
    const int v2     = m.op(T::Multiply, v, v, col, row + 2.5f);
    const int narrow = m.op3(T::Lerp, foot, tip, v2, col + 1, row + 2.5f);
    const int across = m.op(T::Multiply, x, narrow, col + 2, row + 2.5f);
    return pinnate(m, { 12.0f, 2.0f, 0.97f }, x, v, across, more, col, row);
}

// Seven bent blades side by side, each with its own height.
int blades(Mb& m, Pin u, Pin v, float col, float row)
{
    const int count  = m.k(7.0f, col, row + 0.7f), bend = m.k(0.8f, col + 1, row + 2.2f);
    const int golden = m.k(0.618034f, col + 5, row + 2.2f);
    const int tall   = m.k(1.0f, col + 6, row + 2.2f), low = m.k(2.2f, col + 6, row + 2.9f);
    const int v2     = m.op(T::Multiply, v, v, col, row + 1.5f);
    const int lean   = m.op(T::Multiply, v2, bend, col + 1, row + 1.5f);
    const int row7   = m.op(T::Multiply, u, count, col, row);
    const int place  = m.op(T::Add, row7, lean, col + 2, row);
    const int inside = m.un(T::Fract, place, col + 3, row);
    const int blade  = m.op(T::Subtract, place, inside, col + 4, row + 1.5f);
    const int random = m.un(T::Fract, m.op(T::Multiply, blade, golden, col + 5, row + 1.5f), col + 6, row + 1.5f);
    const int height = m.op3(T::Lerp, tall, low, random, col + 7, row + 1.5f);
    const int taper  = m.op(T::Multiply, v2, height, col + 8, row + 1.5f);
    const int across = m.un(T::Absolute, centred(m, inside, col + 4, row), col + 6, row);
    return m.op(T::Add, across, taper, col + 9, row);
}

struct Rgb { float r, g, b; };

Rgb leafColor(VegetationKind kind)
{
    switch (kind)
    {
        case VegetationKind::Bush:  return { 0.075f, 0.17f, 0.04f };
        case VegetationKind::Grass: return { 0.13f, 0.23f, 0.05f };
        case VegetationKind::Fern:  return { 0.07f, 0.18f, 0.035f };
        default:                    return { 0.085f, 0.19f, 0.04f };
    }
}

} // namespace

MaterialAsset buildVegetationMaterial(const VegetationSpecies& species, const StaticMeshAsset& lod0)
{
    const bool wood = !lod0.uvs.empty() && lod0.uvs[0] < 1.0f; // it comes first, with Seed 0
    const bool fern = species.kind == VegetationKind::Fern;
    const Rgb  green = leafColor(species.kind);
    float height = 0.0f;
    for (size_t y = 1; y < lod0.vertices.size(); y += 3) height = std::max(height, lod0.vertices[y]);

    Mb m;
    const int leafCol = m.param(T::ParamColor, "LeafColor", { green.r, green.g, green.b }, "Surface",
                                "The leaves' colour. Every card is a little lighter or darker.", 0);
    const int bark = wood ? m.param(T::ParamColor, "BarkColor", { 0.12f, 0.08f, 0.05f }, "Surface",
                                    "The colour of trunk and branches.", 1) : 0;
    const int translucency = m.param(T::ParamFloat, "Translucency", { 0.35f }, "Surface",
                                     "How much sunlight comes through a leaf that is lit from behind.", 2, 0.0f, 1.0f);
    const int wind = m.param(T::ParamFloat, "Wind", { 1.0f }, "Wind",
                             "How far the plant moves in the scene's wind. 0 stands still.", 3, 0.0f, 3.0f);

    const int particle = m.node(T::ParticleData, 0, 6);
    const Pin quad{ particle, 0 }, alpha{ particle, 1 }, seed{ particle, 2 };
    const int isCard = wood ? m.un(T::Greater, seed, 1, 5) : 0; // B is not connected: 0
    const auto cardsOnly = [&](Pin card, Pin onWood, float col, float row) -> Pin
    {
        if (!wood) return card;
        const int id = m.op(T::If, isCard, card, col, row);
        if (onWood.n) m.link(onWood, id, 2);
        return id;
    };

    // ── Leaf shape ──
    Pin cell = quad, corners;
    if (wood)
    {
        // A crown card repeats the leaves n + 1 times, n is the whole part of Alpha / 16.
        const int per  = m.k(1.0f / static_cast<float>(kVegetationPhaseLevels), 1, 7.7f), one = m.k(1.0f, 4, 7.7f);
        const int turn = m.op(T::Multiply, alpha, per, 1, 7);
        const int n    = m.op(T::Subtract, turn, m.un(T::Fract, turn, 2, 7), 3, 7);
        const int many = m.op(T::Multiply, quad, m.op(T::Add, n, one, 4, 7), 5, 6);
        cell = m.un(T::Fract, many, 6, 6);
        // r^2 of the whole card, squared again below: takes the corners and leaves the middle.
        const int r    = centred(m, quad, 3, 9);
        const int some = m.k(0.85f, 6, 9.7f);
        corners = m.op(T::Multiply, m.op(T::DotProduct, r, r, 5, 9), some, 6, 9);
    }
    const int split = m.un(T::SplitRGBA, cell, 7, 6);
    const Pin u{ split, 0 }, v{ split, 1 };
    int outside = 0;
    if (fern || wood)
    {
        const int x = m.un(T::Absolute, centred(m, u, 8, 6), 10, 6);
        outside = fern ? frond(m, x, v, corners, 11, 6) : twig(m, x, v, corners, 11, 6);
    }
    else
        outside = blades(m, u, v, 8, 6);
    const int whole = wood ? m.k(1.0f, 20, 7.7f) : 0;
    // 1.5 puts the leaf's edge, 1, on the cutoff, 0.5. Blades end earlier: a gap down to the root.
    const int edge  = m.k(wood || fern ? 1.5f : 1.35f, 18, 7.7f);
    const Pin mask  = cardsOnly(m.op(T::Subtract, edge, outside, 19, 6), whole, 21, 6);
    m.comment("Leaf shape", 1, 6, 21, 4.5f);

    // ── Colour, and the sun through a leaf lit from behind ──
    const int dark   = m.k(0.75f, 2, 0.7f), light = m.k(1.25f, 2, 1.4f);
    const int shade  = m.op3(T::Lerp, dark, light, seed, 3, 0.5f);
    const int leaf   = m.op(T::Multiply, leafCol, shade, 4, 0);
    const Pin base   = cardsOnly(leaf, bark, 9, 0);
    const int normal = m.node(T::NormalWS, 2, 2.5f), sun = m.node(T::Sun, 2, 3.5f);
    const int behind = m.node(T::Subtract, 4, 2.5f); // 0 - N.L
    m.link(m.op(T::DotProduct, normal, sun, 3, 2.5f), behind, 1);
    const int share  = m.op(T::Multiply, m.un(T::Saturate, behind, 5, 2.5f), translucency, 6, 2.5f);
    const int through = m.op(T::Multiply, Pin{ sun, 1 }, share, 7, 2.5f);
    const Pin glow   = cardsOnly(m.op(T::Multiply, leaf, through, 8, 2.5f), {}, 9, 2.5f);
    m.comment("Leaf colour, and the sun through it", 2, 0, 8, 4.5f);

    // ── Wind: the plant leans and sways, each card flutters about its root ──
    const int bend   = m.k(height, 1, 13.4f);
    const int lean   = m.k(height * (wood ? 0.03f : 0.12f), 1, 12.7f); // m at the top in calm wind
    const int sway   = m.un(T::WindSway, lean, 2, 12.0f);
    m.link(bend, sway, 2);
    m.link(wind, sway, 3);

    const int speed  = m.k(7.0f, 1, 15.2f);
    const int turns  = m.k(6.2831853f / static_cast<float>(kVegetationPhaseLevels), 1, 16.7f);
    const int along  = m.node(T::ConstColor, 1, 18.2f); // so two plants do not flutter as one
    m.g.findNode(along)->p[0] = 1.3f;
    m.g.findNode(along)->p[2] = 1.7f;
    const int tick   = m.op(T::Multiply, m.node(T::Time, 0, 14.5f), speed, 1, 14.5f);
    const int branch = m.op(T::Multiply, alpha, turns, 1, 16);
    const int place  = m.op(T::DotProduct, m.node(T::WorldPos, 0, 17.5f), along, 1, 17.5f);
    const int phase  = m.op(T::Add, m.op(T::Add, tick, branch, 2, 15), place, 3, 15);
    const int reach  = m.k(0.06f * species.leafHeight, 4, 16.7f);
    const int most   = m.op(T::Multiply, wind, reach, 4, 16);
    const Pin up     = wood ? Pin{ m.un(T::SplitRGBA, quad, 4, 17.5f), 1 } : v; // 0 at the card's root
    const int swing  = m.op(T::Multiply, m.op(T::Multiply, m.un(T::Sine, phase, 4, 15), most, 5, 15), up, 6, 15);
    const int breeze = m.node(T::Wind, 6, 16);
    const Pin flutter = cardsOnly(m.op(T::Multiply, Pin{ breeze, 2 }, swing, 7, 15), {}, 8, 15);
    const int offset = m.op(T::Add, sway, flutter, 9, 12);
    m.comment("Wind", 0, 12, 10, 7.5f);

    const int rough = m.k(0.75f, 22, 4);
    const int out   = m.node(T::Output, 24, 3);
    MatGraphNode& o = *m.g.findNode(out);
    o.p[0] = 1.0f; // lit
    o.p[1] = static_cast<float>(MatBlendMode::Masked);
    o.p[2] = 0.5f; // cutoff
    o.p[3] = static_cast<float>(MatDomain::Surface);
    m.link(base, out, kMatOutputBaseColorPin);
    m.link(rough, out, kMatOutputRoughnessPin);
    m.link(glow, out, kMatOutputEmissivePin);
    m.link(mask, out, kMatOutputOpacityPin);
    m.link(offset, out, kMatOutputWPOPin);
    assert(m.ok && "VegetationMaterial: a wire was refused");

    MaterialAsset a;
    a.type          = AssetType::Material;
    a.name          = species.name;
    a.nodeGraphJson = materialGraphToJson(m.g);
    a.blendMode     = static_cast<uint8_t>(MatBlendMode::Masked);
    a.doubleSided   = true;
    return a;
}

} // namespace HE
