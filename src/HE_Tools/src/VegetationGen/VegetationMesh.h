// Turns a VegetationSpecies into geometry in the engine's static mesh format.
#pragma once

#include "VegetationSpecies.h"

#include <ContentManager/Assets.h>

namespace HE
{

// Trunk and branches: tapered tubes, closed at the tip and open at the base (a branch starts
// inside its parent), that grow from the origin along +Y, in metres. The caller gives the asset its path, id and material. Empty for a species without a
// trunk (grass, fern).
//
// The same species always gives the same bytes on one platform; across compilers sin and
// cos may differ in the last bit. A species that asks for more than maxWoodTriangles gets
// fewer rings, then fewer sides, then fewer branches until it fits.
//
// UVs: u runs once around the stem (0..1), v along it in units of the stem's base
// circumference, so bark tiles square and v exceeds 1.
StaticMeshAsset buildVegetationWood(const VegetationSpecies& species);

} // namespace HE
