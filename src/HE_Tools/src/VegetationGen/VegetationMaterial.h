// The one material a VegetationSpecies is drawn with, on every level of detail.
#pragma once

#include "VegetationSpecies.h"

#include <ContentManager/Assets.h>

namespace HE
{

// A lit, alpha-tested, double-sided node-graph material without textures. `lod0` is
// buildVegetationMesh of the same species: the material reads the card data that is packed in
// its UVs (VegetationMesh.h) and bends the plant over its height.
//
//   leaf shape    from the card's own UV: pairs of leaves on a twig, the frond of a fern, blades
//                 of grass. The far crown cards show it repeated and rounded off. The mask runs
//                 smoothly through the Output node's cutoff, so the cutoff sets how full it is.
//   LeafColor     the leaves' colour; every card is a little lighter or darker by its random value
//   BarkColor     the wood's; only for a mesh that has wood
//   Translucency  share of the sun that comes through a leaf lit from behind. It knows no shadow.
//   Wind          strength of Wind Sway for the plant and of the flutter of each card
//
// The asset holds the graph, not the shader. ContentManager generates that on load
// (regenerateMaterialFromGraph), and the packer ships only what is in the file: to write one,
// save it, load it and save it again, as mat_gen does. The caller gives it its path and id.
MaterialAsset buildVegetationMaterial(const VegetationSpecies& species, const StaticMeshAsset& lod0);

} // namespace HE
