// The season material function — what lets a MATERIAL follow the scene's season.
//
// The Sky entity carries one cyclic season value (Details panel ▸ Seasons; 0 spring, 1 summer,
// 2 autumn, 3 winter, fractions blend toward the next). It travels to the shader in the lighting
// block (heLight.weather2.y) and a material reads it through the Season node. MF_Season wraps
// that node into what a surface, a leaf or a blade of grass wants from it:
//
//   MF_Season   In:  Tint Strength   0 = no tint, 1 = the built-in season colours
//                    Winter Leaves   0..1, how much foliage is left in deep winter
//               Out: Season          the cyclic value 0..4
//                    Season A        the season it comes from, 0..3 (a texture array's block)
//                    Season B        the season it goes to, 0..3 (winter goes to spring)
//                    Blend           0..1 from A to B
//                    Spring, Summer, Autumn, Winter
//                                    one weight per season, they sum to 1 — for a material that
//                                    mixes its own four values
//                    Season Tint     a colour to multiply an albedo with; white in summer
//                    Leaf Density    1, falling to Winter Leaves in winter (an opacity threshold)
//
// Summer is the identity: white tint, full density, so a material that calls the function looks
// in summer as it did before. Like every engine function it is FLAT (no nested calls), every
// input declares a default, and it is a generated asset (matfn_gen) — the builder here is the
// single source.
#pragma once

#include <MaterialGraph/MaterialGraph.h>
#include <Types/Defines.h>
#include <Types/UUID.h>

namespace HE
{
// Content-relative path a calling graph stores in its FunctionCall node.
inline constexpr char kSeasonFunctionPath[] = "Engine/MaterialFunctions/Season/MF_Season.hasset";
// Fixed UUID in landscape_tex_gen's 0x400 block: the first id after its layer variants (0x430..0x498).
inline constexpr UUID kSeasonFunctionId = { 0x0000000000000499ULL, 0x0000000000000001ULL };

HE_API MaterialGraph buildSeasonFunction();
} // namespace HE
