// Season material function — see SeasonMaterialFunctions.h.
#include <MaterialGraph/SeasonMaterialFunctions.h>

#include "MatFnBuilder.h"

namespace HE
{
namespace
{
using T = MatNodeType;
using P = MatPinType;

using MatFnBuild::Fn;

// Season node pins.
constexpr int kPinSeason = 0, kPinA = 1, kPinB = 2, kPinBlend = 3, kPinSpring = 4, kPinWinter = 7;

// What each season does to an albedo. Summer is white: the function changes nothing then.
constexpr float kSeasonTint[4][3] = {
    { 0.92f, 1.00f, 0.85f },   // spring: fresh, slightly yellow-green
    { 1.00f, 1.00f, 1.00f },   // summer
    { 1.00f, 0.74f, 0.45f },   // autumn: orange-brown
    { 0.80f, 0.78f, 0.72f } }; // winter: pale and dry
} // namespace

MaterialGraph buildSeasonFunction()
{
    Fn f;
    const int strength     = f.in("Tint Strength", P::Float, 1.0f);
    const int winterLeaves = f.in("Winter Leaves", P::Float, 0.0f);

    const int season = f.node(T::Season, 1, 0.0f);
    static const char* const kWeightName[4] = { "Spring", "Summer", "Autumn", "Winter" };

    f.link(season, kPinSeason, f.out("Season",   P::Float, 6, 0.0f), 0);
    f.link(season, kPinA,      f.out("Season A", P::Float, 6, 1.0f), 0);
    f.link(season, kPinB,      f.out("Season B", P::Float, 6, 2.0f), 0);
    f.link(season, kPinBlend,  f.out("Blend",    P::Float, 6, 3.0f), 0);
    for (int i = 0; i < 4; ++i)
        f.link(season, kPinSpring + i, f.out(kWeightName[i], P::Float, 6, 4.0f + static_cast<float>(i)), 0);

    // Tint = the four colours by their weights, then pulled toward white by Tint Strength.
    int sum = -1;
    for (int i = 0; i < 4; ++i)
    {
        const float row = 8.0f + static_cast<float>(i);
        const int col = f.node(T::ConstColor, 1, row);
        for (int k = 0; k < 3; ++k) f.g.findNode(col)->p[k] = kSeasonTint[i][k];
        const int part = f.node(T::Multiply, 2, row);
        f.link(col, 0, part, 0);
        f.link(season, kPinSpring + i, part, 1);
        if (sum < 0) { sum = part; continue; }
        const int add = f.node(T::Add, 3, row);
        f.link(sum, 0, add, 0);
        f.link(part, 0, add, 1);
        sum = add;
    }
    const int tint = f.node(T::Lerp, 4, 8.0f);
    f.link(f.k(1.0f, 3, 8.0f), 0, tint, 0);
    f.link(sum, 0, tint, 1);
    f.link(strength, 0, tint, 2);
    f.link(tint, 0, f.out("Season Tint", P::Vec3, 6, 8.0f), 0);

    // Leaf Density = 1 − Winter × (1 − Winter Leaves).
    const int bare = f.node(T::OneMinus, 2, 12.0f);
    f.link(winterLeaves, 0, bare, 0);
    const int lost = f.node(T::Multiply, 3, 12.0f);
    f.link(season, kPinWinter, lost, 0);
    f.link(bare, 0, lost, 1);
    const int density = f.node(T::OneMinus, 4, 12.0f);
    f.link(lost, 0, density, 0);
    f.link(density, 0, f.out("Leaf Density", P::Float, 6, 9.0f), 0);
    return f.g;
}
} // namespace HE
