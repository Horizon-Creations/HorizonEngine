#include "VegetationMesh.h"

#include <ParticleGraph/ParticleGraph.h> // kParticleBandLevels
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <random>

namespace HE
{
namespace
{

constexpr float kMinLength = 0.01f;   // m, a shorter stem is not built
constexpr float kMinRadius = 0.0001f; // m, a thinner stem is not built, a thinner tip is a point

// [0, 1). The engine's output is fixed by the standard, that of the std distributions is not.
float random01(std::mt19937& rng) { return static_cast<float>(rng() >> 8) / 16777216.0f; }

// What the stems of one level look like after the budget; level 0 is the trunk.
struct LevelDetail
{
    int  count; // per parent stem
    int  segments;
    int  sides;
    bool pointed;
    int  minSegments;

    int64_t trianglesPerStem() const
    {
        return pointed ? int64_t(sides) * (2 * segments - 1)      // the last ring is one point
                       : int64_t(sides) * 2 * segments + sides - 2; // plus a flat cap
    }
    // One notch coarser; false when there is nothing left to take.
    bool coarsen(bool isTrunk)
    {
        if (segments > minSegments)     --segments;
        else if (sides > 3)             --sides;
        else if (!isTrunk && count > 0) --count;
        else return false;
        return true;
    }
};

// A stem is an arc of constant curvature: it starts along `axis` and turns by `bendAngle`
// towards `bend` (unit, perpendicular to `axis`) over its length.
struct Stem
{
    glm::vec3 base, axis, bend;
    float     length, radius, taper, bendAngle;
    size_t    level;

    glm::vec3 centre(float t) const
    {
        const float a = bendAngle * t;
        if (std::abs(bendAngle) < 1e-3f) return base + axis * (length * t);
        return base + (axis * std::sin(a) + bend * (1.0f - std::cos(a))) * (length / bendAngle);
    }
    glm::vec3 tangent(float t) const
    {
        const float a = bendAngle * t;
        return axis * std::cos(a) + bend * std::sin(a);
    }
    // On the chord between two of the stem's rings: what is drawn, not the ideal arc.
    glm::vec3 drawnCentre(float t, int segments) const
    {
        const float rings = static_cast<float>(segments), ring = std::floor(t * rings);
        return glm::mix(centre(ring / rings), centre((ring + 1.0f) / rings), t * rings - ring);
    }
    float radiusAt(float t) const { return radius * (1.0f - taper * t); }
    // Unit vector away from the centreline, `angle` around it (counter-clockwise seen from the tip).
    glm::vec3 radial(float t, float angle) const
    {
        const glm::vec3 side = glm::cross(axis, bend);
        return side * std::cos(angle) + glm::cross(tangent(t), side) * std::sin(angle);
    }
};

// Counted before anything is built: the ranges of a species allow 64^3 stems.
std::vector<LevelDetail> planDetail(const VegetationSpecies& s)
{
    // A half turn in one piece ends in the plane it starts in: a flat tube.
    const auto minSegments = [](float curve) { return std::abs(curve) > 90.0f ? 2 : 1; };

    std::vector<LevelDetail> levels;
    levels.push_back({ 1, std::max(s.trunkSegments, minSegments(s.trunkCurve)), s.radialSegments,
                       s.trunkRadius * (1.0f - s.trunkTaper) < kMinRadius, minSegments(s.trunkCurve) });
    for (const VegetationBranchLevel& b : s.branches)
        levels.push_back({ b.count, std::max(b.segments, minSegments(b.curve)),
                           std::max(3, (levels.back().sides + 1) / 2), true, minSegments(b.curve) });

    // The level that costs most gives first, so no level is stripped bare for the others.
    while (true)
    {
        int64_t stems = 1, total = 0, most = -1;
        size_t  costliest = 0;
        for (size_t l = 0; l < levels.size(); ++l)
        {
            stems *= levels[l].count;
            const int64_t triangles = stems * levels[l].trianglesPerStem();
            total += triangles;
            if (triangles > most) { most = triangles; costliest = l; }
        }
        if (total <= s.maxWoodTriangles || !levels[costliest].coarsen(costliest == 0)) return levels;
    }
}

// Level by level, a fixed number of random draws per stem: leaving out the deepest level
// leaves the others as they are, and fewer rings only move a branch onto its parent's
// straighter centreline. Another `count` rearranges the level.
std::vector<Stem> growStems(const VegetationSpecies& s, const std::vector<LevelDetail>& levels)
{
    std::vector<Stem> stems;
    if (s.trunkHeight < kMinLength || s.trunkRadius < kMinRadius) return stems;

    std::mt19937 rng(s.seed);
    const auto random = [&rng] { return random01(rng); };

    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const float     heading = glm::two_pi<float>() * random();
    stems.push_back({ glm::vec3(0.0f), up, { std::cos(heading), 0.0f, std::sin(heading) }, s.trunkHeight,
                      s.trunkRadius, s.trunkTaper, glm::radians(s.trunkCurve), 0 });

    size_t firstParent = 0;
    for (size_t l = 1; l < levels.size(); ++l)
    {
        const VegetationBranchLevel& b = s.branches[l - 1];
        const int    count      = levels[l].count;
        const float  bare       = l == 1 && s.kind == VegetationKind::Tree ? 0.35f : 0.15f; // share without branches
        const size_t endParents = stems.size();
        for (size_t p = firstParent; p < endParents; ++p)
        {
            const Stem  parent = stems[p]; // a copy: stems grows below
            const float start  = glm::two_pi<float>() * random();
            const int   rings  = levels[parent.level].segments;
            for (int i = 0; i < count; ++i)
            {
                const float place = (static_cast<float>(i) + random()) / static_cast<float>(count);
                const float turn  = random() - 0.5f;
                const float tilt  = random() - 0.5f;
                const float size  = random();

                const float t       = glm::mix(bare, 0.9f, place);
                const float azimuth = start + 2.3999632f * static_cast<float>(i) + 0.6f * turn; // golden angle
                const float angle   = glm::radians(b.angle * (1.0f + 0.3f * tilt));

                Stem stem;
                const glm::vec3 along = parent.tangent(t), out = parent.radial(t, azimuth);
                stem.axis = along * std::cos(angle) + out * std::sin(angle);
                stem.base = parent.drawnCentre(t, rings);
                // Shorter towards the parent's tip, which rounds the crown.
                stem.length = parent.length * b.length * (1.0f - 0.5f * place) * (0.85f + 0.15f * size);
                stem.radius = 0.5f * parent.radiusAt(t); // inside the parent even at 3 sides
                stem.taper  = 1.0f;
                stem.bendAngle = glm::radians(b.curve);
                const glm::vec3 lift = up - stem.axis * stem.axis.y;
                stem.bend = glm::length(lift) > 1e-3f ? glm::normalize(lift)
                                                      : along * std::sin(angle) - out * std::cos(angle);
                stem.level = l;
                if (stem.length >= kMinLength && stem.radius >= kMinRadius) stems.push_back(stem);
            }
        }
        firstParent = endParents;
    }
    return stems;
}

// A quad that stands on the middle of its lower edge.
struct Card
{
    glm::vec3 base, rise, side; // rise: root to tip, side: edge to edge, perpendicular to it
    glm::vec3 bulge;            // unit, where the foliage around it faces
    size_t    group;            // cards of one group move together
    double    random;           // [0, 1)
};

double fraction(double x) { return x - std::floor(x); }

// The random value of card i. Spread evenly, not drawn: half of six grass cards is three, not
// none or all. The step (sqrt 2) is none of those that place the cards, so the cards that a
// lower density leaves out do not lie on one side.
double cardRandom(float start, int i) { return fraction(start + i * 1.4142135623730951); }

// Card i depends on i alone, not on how many there are: a plant with fewer cards keeps the
// first ones where they were.
std::vector<Card> leafCards(const VegetationSpecies& s, const std::vector<Stem>& stems,
                            const std::vector<LevelDetail>& levels)
{
    size_t first = stems.size(); // of the deepest level that has stems
    while (first > 0 && stems[first - 1].level == stems.back().level) --first;
    const size_t count = stems.size() - first;

    glm::vec3 crown(0.0f);
    for (size_t i = first; i < stems.size(); ++i) crown += stems[i].centre(0.5f) / static_cast<float>(count);

    std::vector<Card> cards;
    cards.reserve(static_cast<size_t>(s.leafCards));
    std::mt19937 rng(s.seed ^ 0x9E3779B9u); // its own sequence: the wood does not depend on the cards
    const float  start = random01(rng);
    for (int i = 0; i < s.leafCards; ++i)
    {
        const float azimuth = glm::two_pi<float>() * random01(rng);
        const float angle   = glm::radians(35.0f + 40.0f * random01(rng));
        const float roll    = glm::pi<float>() * random01(rng);
        const float size    = 0.8f + 0.2f * random01(rng);

        // The R2 sequence spreads any number of cards evenly over the stems and along them.
        const size_t pick = std::min(count - 1, static_cast<size_t>(fraction(i * 0.7548776662466927) * static_cast<double>(count)));
        const Stem&  stem = stems[first + pick];
        const float  t    = glm::mix(0.3f, 1.0f, static_cast<float>(fraction(i * 0.5698402909980532)));

        const glm::vec3 along = stem.tangent(t), out = stem.radial(t, azimuth);
        const glm::vec3 dir = along * std::cos(angle) + out * std::sin(angle);
        const glm::vec3 a = glm::cross(along, out), b = glm::cross(dir, a);

        Card card;
        card.base  = stem.drawnCentre(t, levels[stem.level].segments);
        card.rise  = dir * (s.leafHeight * size);
        card.side  = (a * std::cos(roll) + b * std::sin(roll)) * (s.leafWidth * size);
        const glm::vec3 outwards = card.base + 0.5f * card.rise - crown;
        card.bulge  = glm::length(outwards) > 1e-4f ? glm::normalize(outwards) : glm::vec3(0.0f, 1.0f, 0.0f);
        card.group  = pick;
        card.random = cardRandom(start, i);
        cards.push_back(card);
    }
    return cards;
}

// The plant without a stem. A fern is a rosette of leaning fronds with a common foot, anything
// else a clump of crosses: cards 2k and 2k + 1 share their foot at a right angle.
std::vector<Card> groundCards(const VegetationSpecies& s)
{
    const bool fern = s.kind == VegetationKind::Fern;

    std::vector<Card> cards;
    cards.reserve(static_cast<size_t>(s.leafCards));
    std::mt19937 rng(s.seed);
    const float  start = random01(rng);
    float        yaw   = 0.0f;
    for (int i = 0; i < s.leafCards; ++i)
    {
        const float turn = random01(rng);
        const float tilt = random01(rng);
        const float size = random01(rng);

        Card card;
        card.group = static_cast<size_t>(fern ? i : i / 2);
        const float spiral = 2.3999632f * static_cast<float>(card.group); // golden angle
        float lean, foot;
        if (fern)
        {
            yaw  = spiral + 0.4f * turn;
            lean = glm::radians(35.0f + 25.0f * tilt);
            foot = 0.0f;
        }
        else
        {
            yaw  = i % 2 == 0 ? glm::two_pi<float>() * turn : yaw + glm::half_pi<float>();
            lean = glm::radians(20.0f * (tilt - 0.5f));
            foot = 0.5f * s.leafWidth * std::sqrt(static_cast<float>(card.group));
        }
        const glm::vec3 out(std::cos(yaw), 0.0f, std::sin(yaw));
        card.base   = foot * glm::vec3(std::cos(spiral), 0.0f, std::sin(spiral));
        card.rise   = glm::vec3(out.x * std::sin(lean), std::cos(lean), out.z * std::sin(lean))
                      * (s.leafHeight * (0.75f + 0.25f * size));
        card.side   = glm::vec3(-out.z, 0.0f, out.x) * s.leafWidth;
        card.bulge  = glm::vec3(0.0f, 1.0f, 0.0f);
        card.random = cardRandom(start, i);
        cards.push_back(card);
    }
    return cards;
}

constexpr float kUvMargin = 0.001f; // keeps fract() from wrapping at an edge, as in particleBandUv

float insideCell(float x) { return kUvMargin + (1.0f - 2.0f * kUvMargin) * x; }

void addVertex(StaticMeshAsset& mesh, const glm::vec3& p, const glm::vec3& n, float u, float v)
{
    mesh.vertices.insert(mesh.vertices.end(), { p.x, p.y, p.z });
    mesh.normals.insert(mesh.normals.end(), { n.x, n.y, n.z });
    mesh.uvs.insert(mesh.uvs.end(), { u, v });
}

void addCards(StaticMeshAsset& mesh, const std::vector<Card>& cards)
{
    const auto top = [](const Card& c) { return c.base.y + std::max(c.rise.y, 0.0f) + 0.5f * std::abs(c.side.y); };
    float plantHeight = 0.0f;
    for (size_t v = 1; v < mesh.vertices.size(); v += 3) plantHeight = std::max(plantHeight, mesh.vertices[v]);
    for (const Card& c : cards) plantHeight = std::max(plantHeight, top(c));

    mesh.vertices.reserve(mesh.vertices.size() + cards.size() * 12);
    mesh.normals.reserve(mesh.normals.size() + cards.size() * 12);
    mesh.uvs.reserve(mesh.uvs.size() + cards.size() * 8);
    mesh.indices.reserve(mesh.indices.size() + cards.size() * 6);

    constexpr int levels = static_cast<int>(kParticleBandLevels);
    for (const Card& c : cards)
    {
        const int   random = 1 + static_cast<int>(c.random * kParticleBandLevels); // 0 is the wood
        const int   phase  = static_cast<int>(fraction(c.group * 0.6180339887498949) * kVegetationPhaseLevels);
        const int   height = std::clamp(static_cast<int>(top(c) / plantHeight * kParticleBandLevels), 0, levels - 1);
        const float u = static_cast<float>(random), v = static_cast<float>(phase * levels + height);

        glm::vec3 side = c.side, face = glm::normalize(glm::cross(side, c.rise));
        if (glm::dot(face, c.bulge) < 0.0f) { side = -side; face = -face; }
        // Lit as part of the foliage around it, not as the flat quad it is. The share of the
        // quad's own normal keeps an upright card on the side it is wound for.
        const glm::vec3 normal = glm::normalize(c.bulge + 0.3f * face);

        const uint32_t  first = static_cast<uint32_t>(mesh.vertices.size() / 3);
        const glm::vec3 left = c.base - 0.5f * side, right = c.base + 0.5f * side;
        addVertex(mesh, left, normal, u + insideCell(0.0f), v + insideCell(0.0f));
        addVertex(mesh, right, normal, u + insideCell(1.0f), v + insideCell(0.0f));
        addVertex(mesh, right + c.rise, normal, u + insideCell(1.0f), v + insideCell(1.0f));
        addVertex(mesh, left + c.rise, normal, u + insideCell(0.0f), v + insideCell(1.0f));
        mesh.indices.insert(mesh.indices.end(), { first, first + 1, first + 2, first, first + 2, first + 3 });
    }
}

void addStem(StaticMeshAsset& mesh, const Stem& stem, const LevelDetail& detail)
{
    const auto vertex = [&mesh](const glm::vec3& p, const glm::vec3& n, float u, float v)
    { addVertex(mesh, p, n, insideCell(u), v); };
    const auto triangle = [&mesh](uint32_t a, uint32_t b, uint32_t c)
    { mesh.indices.insert(mesh.indices.end(), { a, b, c }); };

    const uint32_t sides  = static_cast<uint32_t>(detail.sides);
    const uint32_t stride = sides + 1; // the seam vertex exists twice, at u 0 and u 1
    const uint32_t first  = static_cast<uint32_t>(mesh.vertices.size() / 3);
    const int      rings  = detail.pointed ? detail.segments : detail.segments + 1;
    const float    slope  = stem.radius * stem.taper / stem.length; // leans the normals towards the tip
    const float    vEnd   = stem.length / (glm::two_pi<float>() * stem.radius);
    const auto     angleOf = [sides](float j) { return glm::two_pi<float>() * j / static_cast<float>(sides); };
    const auto     normalAt = [&](float t, float angle)
    { return glm::normalize(stem.radial(t, angle) + stem.tangent(t) * slope); };

    for (int r = 0; r < rings; ++r)
    {
        const float     t      = static_cast<float>(r) / static_cast<float>(detail.segments);
        const glm::vec3 centre = stem.centre(t);
        for (uint32_t j = 0; j <= sides; ++j)
        {
            const float angle = angleOf(static_cast<float>(j % sides)); // the seam pair shares its position exactly
            vertex(centre + stem.radial(t, angle) * stem.radiusAt(t), normalAt(t, angle),
                   static_cast<float>(j) / static_cast<float>(sides), t * vEnd);
        }
    }
    for (uint32_t r = 0; r + 1 < static_cast<uint32_t>(rings); ++r)
        for (uint32_t j = 0; j < sides; ++j)
        {
            const uint32_t a = first + r * stride + j, b = a + stride;
            triangle(a, a + 1, b + 1);
            triangle(a, b + 1, b);
        }

    const uint32_t lastRing = first + static_cast<uint32_t>(rings - 1) * stride;
    const uint32_t end      = first + static_cast<uint32_t>(rings) * stride;
    const glm::vec3 tip     = stem.centre(1.0f);
    if (detail.pointed)
    {
        for (uint32_t j = 0; j < sides; ++j) // one tip vertex per side, each with that side's normal
        {
            const float middle = static_cast<float>(j) + 0.5f;
            vertex(tip, normalAt(1.0f, angleOf(middle)), middle / static_cast<float>(sides), vEnd);
            triangle(lastRing + j, lastRing + j + 1, end + j);
        }
        return;
    }
    for (uint32_t j = 0; j < sides; ++j)
    {
        const float angle = angleOf(static_cast<float>(j));
        vertex(tip + stem.radial(1.0f, angle) * stem.radiusAt(1.0f), stem.tangent(1.0f),
               0.5f + 0.5f * std::cos(angle), vEnd + 0.5f + 0.5f * std::sin(angle));
    }
    for (uint32_t j = 1; j + 1 < sides; ++j) triangle(end, end + j, end + j + 1);
}

} // namespace

StaticMeshAsset buildVegetationMesh(const VegetationSpecies& species)
{
    StaticMeshAsset mesh;
    mesh.type = HE::AssetType::StaticMesh;
    mesh.name = species.name;

    const std::vector<LevelDetail> levels = planDetail(species);
    const std::vector<Stem>        stems  = growStems(species, levels);
    for (const Stem& stem : stems) addStem(mesh, stem, levels[stem.level]);
    addCards(mesh, stems.empty() ? groundCards(species) : leafCards(species, stems, levels));
    return mesh;
}

} // namespace HE
