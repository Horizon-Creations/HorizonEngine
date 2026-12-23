// Turns a VegetationSpecies into geometry in the engine's static mesh format.
#pragma once

#include "VegetationSpecies.h"

#include <ContentManager/Assets.h>

namespace HE
{

// Steps of the branch phase in a card's UV, see below.
inline constexpr int kVegetationPhaseLevels = 16;

// The whole plant at LOD 0 as one index range for one material: the wood, then the cards. It
// grows from the origin along +Y, in metres. The caller gives the asset its path, id and material.
//
// Wood: trunk and branches, tapered tubes, closed at the tip and open at the base (a branch
// starts inside its parent). None for a species without a trunk (grass, fern). A species that
// asks for more than maxWoodTriangles gets fewer rings, then fewer sides, then fewer branches
// until it fits.
//
// Cards: exactly leafCards quads of two triangles, to be drawn alpha-tested and from both
// sides. On the branches of the deepest level (on the trunk when there are none), or on the
// ground: crossed pairs, for a fern leaning fronds around one foot. Their normals are those of
// the foliage around them, not of the quad.
//
// The same species always gives the same bytes on one platform; across compilers sin and
// cos may differ in the last bit.
//
// UVs. A mesh has one UV set and no vertex colour, so a card carries its data in the whole
// part of its UV, the same on all four corners, packed the way the engine's particle bands do
// it: the material reads it with the Particle node (UV, Alpha, Seed).
//   wood   Seed = 0. u runs once around the stem, v along it in units of the stem's base
//          circumference, so bark tiles square. Alpha means nothing here.
//   cards  UV = 0..1 over the quad, v 0 at the root and 1 at the tip.
//          Seed = the card's random value, 1/64 .. 1. Keeping the cards with Seed <= density
//          keeps all at density 1 and none at 0.
//          floor(Alpha) / kVegetationPhaseLevels = the branch phase, 0 .. 15/16: one value for
//          the cards of a branch, of a cross, of a frond.
//          fract(Alpha) = the height of the card's highest point over the plant's, 0 .. 63/64.
//          Times UV.v it is the height within a card that stands on the ground.
StaticMeshAsset buildVegetationMesh(const VegetationSpecies& species);

} // namespace HE
