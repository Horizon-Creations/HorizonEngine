// Turns a VegetationSpecies into geometry in the engine's static mesh format.
#pragma once

#include "AutoLod.h"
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
//          floor(Alpha) / kVegetationPhaseLevels = the branch phase in its fraction, 0 .. 15/16:
//          one value for the cards of a branch, of a cross, of a frond. Its whole part is 0 but
//          for the crown cards of the last LOD, see buildVegetationLods.
//          fract(Alpha) = the height of the card's highest point over the plant's, 0 .. 63/64.
//          Times UV.v it is the height within a card that stands on the ground.
StaticMeshAsset buildVegetationMesh(const VegetationSpecies& species);

// The levels behind LOD 0, as AutoLod::build returns them: `lod0` is buildVegetationMesh of
// the same species, `meshes` receives the levels and AutoLod::store writes them into the
// mesh's file. Every level has fewer triangles than the one before, so a small plant gets
// fewer than lodCount - 1.
//
// Same UVs, normals and material as LOD 0. Each level halves the cards; the cards that stay
// keep their place and data and grow to cover for the others. The twigs are not drawn, the
// main branches have fewer rings and sides.
//
// The last level has at most 8 triangles: two cards that cross in the crown and are as big as
// it, on a trunk of three triangles; on the ground one cross, or three fronds of a fern.
//
// A crown card is no picture of the plant. The whole part n of its floor(Alpha) /
// kVegetationPhaseLevels, 0 .. 3, asks the material to repeat the leaf mask n + 1 times each
// way, UV * (n + 1), and to round the crown off in the unrepeated UV. A material that does not
// shows one mask as big as the crown. With so few cards Seed <= density thins in big steps
// (crown: 1/4 leaves one card, 3/4 both).
//
// worldError is geometric (thickness of a branch left out, distance foliage moved), for the
// last level what makes it take over when the plant is about 80 pixels large, or 1.5 times as
// far away as the level above.
AutoLod::Chain buildVegetationLods(const VegetationSpecies& species, const StaticMeshAsset& lod0,
                                   std::vector<StaticMeshAsset>& meshes);

} // namespace HE
