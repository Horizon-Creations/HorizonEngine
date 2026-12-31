#include "MaterialGraph/MaterialGraph.h"
#include <ParticleGraph/ParticleGraph.h>    // kParticleBandLevels: the Particle node's decode
#include <Physics/WaterWaves.h>             // the Water Surface and Foam Band nodes' decode
#include "MaterialGraph/RvtLookup.h"
#include "MaterialGraph/RvtSplit.h"
#include <cstdint>

#include <GraphCommon/GraphJson.h>
#include <GraphCommon/GraphModel.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace HE
{
namespace
{
using F = MatPinType;

// ── The standard node library ──────────────────────────────────────────────────
const std::vector<MatNodeDesc>& registry()
{
    static const std::vector<MatNodeDesc> kReg = {
        // Surface-output pins, ordered like Unreal's material output so the
        // muscle memory carries over. ANY change to this order needs a bump of
        // kMatGraphVersion + a remap in materialGraphFromJson: links are stored
        // by pin INDEX, so a reorder silently rewires every saved material.
        { MatNodeType::Output, "Output", "Material",
          { { "Base Color", F::Vec3, 0.8f },   // 0
            { "Metallic", F::Float, 0.0f },    // 1
            { "Specular", F::Float, 0.5f },    // 2 — dielectric F0 = 0.08 * this (0.5 → 0.04)
            { "Roughness", F::Float, 0.5f },   // 3
            { "Emissive", F::Vec3, 0.0f },     // 4
            { "Opacity", F::Float, 1.0f },     // 5 — meaning depends on the blend mode
            { "Normal", F::Vec3, 0.0f },       // 6 — WORLD-space; unconnected = vNormal
            { "Ambient Occlusion", F::Float, 1.0f }, // 7 — scales the ambient term only
            { "World Position Offset", F::Vec3, 0.0f },  // 8 — vertex stage
            { "Displacement", F::Float, 0.0f } },         // 9 — tessellation (domain) stage
          {}, 3 }, // p[0] = lit, p[1] = blend mode, p[2] = mask cutoff, p[3] = domain
        { MatNodeType::ConstFloat, "Float", "Constant",
          {}, { { "Value", F::Float, 0 } }, 1 },
        { MatNodeType::ConstColor, "Color", "Constant",
          {}, { { "RGB", F::Vec3, 0 } }, 3 },
        { MatNodeType::VertexColor, "Vertex Color", "Input",
          {}, { { "RGB", F::Vec3, 0 } }, 0 },
        { MatNodeType::NormalWS, "Normal (WS)", "Input",
          {}, { { "N", F::Vec3, 0 } }, 0 },
        // p[0..1] = tiling (how often the texture repeats over the 0..1 range),
        // p[2..3] = offset. Defaults 1/0 → the raw mesh UV, as before.
        { MatNodeType::UV, "UV", "Input",
          {}, { { "UV", F::Vec2, 0 } }, 4 },
        { MatNodeType::Time, "Time", "Input",
          {}, { { "Seconds", F::Float, 0 } }, 0 },
        { MatNodeType::TextureSample, "Texture Sample", "Texture",
          { { "UV", F::Vec2, 0 } }, { { "RGB", F::Vec3, 0 }, { "A", F::Float, 0 } }, 0 },
        { MatNodeType::Add, "Add", "Math",
          { { "A", F::Vec3, 0 }, { "B", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Multiply, "Multiply", "Math",
          { { "A", F::Vec3, 1 }, { "B", F::Vec3, 1 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Lerp, "Lerp", "Math",
          { { "A", F::Vec3, 0 }, { "B", F::Vec3, 1 }, { "T", F::Float, 0.5f } },
          { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::OneMinus, "One Minus", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Power, "Power", "Math",
          { { "Base", F::Float, 1 }, { "Exp", F::Float, 2 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Saturate, "Saturate", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::DotProduct, "Dot", "Math",
          { { "A", F::Vec3, 0 }, { "B", F::Vec3, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Sine, "Sine", "Math",
          { { "X", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Fresnel, "Fresnel", "Shading",
          {}, { { "F", F::Float, 0 } }, 1 }, // p[0] = power
        { MatNodeType::Combine3, "Combine XYZ", "Channels",
          { { "X", F::Float, 0 }, { "Y", F::Float, 0 }, { "Z", F::Float, 0 } },
          { { "RGB", F::Vec3, 0 } }, 0 },

        { MatNodeType::WorldPos, "World Position", "Input",
          {}, { { "XYZ", F::Vec3, 0 } }, 0 },
        { MatNodeType::ViewDir, "View Direction", "Input",
          {}, { { "V", F::Vec3, 0 } }, 0 },
        { MatNodeType::ParamFloat, "Param (Float)", "Parameter",
          {}, { { "Value", F::Float, 0 } }, 1 },
        { MatNodeType::ParamColor, "Param (Color)", "Parameter",
          {}, { { "RGB", F::Vec3, 0 } }, 3 },
        { MatNodeType::Subtract, "Subtract", "Math",
          { { "A", F::Vec3, 0 }, { "B", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Divide, "Divide", "Math",
          { { "A", F::Vec3, 1 }, { "B", F::Vec3, 1 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Absolute, "Abs", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Fract, "Fract", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Ddx, "DDX", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Ddy, "DDY", "Math",
          { { "X", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::WaterSurfaceData, "Water Surface", "Input",
          {}, { { "Shore", F::Float, 0 }, { "Depth", F::Float, 0 }, { "Slope", F::Vec2, 0 } }, 0 },
        { MatNodeType::ParticleData, "Particle", "Input",
          {}, { { "Quad UV", F::Vec2, 0 }, { "Alpha", F::Float, 0 }, { "Seed", F::Float, 0 } }, 0 },
        { MatNodeType::FoamBandData, "Foam Band", "Input",
          {}, { { "Ring", F::Float, 0 }, { "Strength", F::Float, 0 }, { "Facing", F::Float, 0 },
                { "Flow", F::Vec2, 0 } }, 0 },
        { MatNodeType::Smoothstep, "Smoothstep", "Math",
          { { "Edge0", F::Float, 0 }, { "Edge1", F::Float, 1 }, { "X", F::Float, 0 } },
          { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Step, "Step", "Math",
          { { "Edge", F::Float, 0.5f }, { "X", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Normalize3, "Normalize", "Math",
          { { "V", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Panner, "Panner", "Texture",
          { { "UV", F::Vec2, 0 }, { "SpeedX", F::Float, 0.1f }, { "SpeedY", F::Float, 0 } },
          { { "UV", F::Vec2, 0 } }, 0 },
        { MatNodeType::ValueNoise, "Noise", "Procedural",
          { { "UV", F::Vec2, 0 }, { "Scale", F::Float, 8 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Fbm, "FBM Noise", "Procedural",
          { { "UV", F::Vec2, 0 }, { "Scale", F::Float, 8 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Checker, "Checker", "Procedural",
          { { "UV", F::Vec2, 0 }, { "Scale", F::Float, 8 } }, { { "Out", F::Float, 0 } }, 0 },

        // ── v3 ──
        { MatNodeType::SplitRGBA, "Split RGBA", "Channels",
          { { "RGBA", F::Vec4, 0 } },
          { { "R", F::Float, 0 }, { "G", F::Float, 0 }, { "B", F::Float, 0 }, { "A", F::Float, 0 } }, 0 },
        { MatNodeType::CombineRGBA, "Combine RGBA", "Channels",
          { { "R", F::Float, 0 }, { "G", F::Float, 0 }, { "B", F::Float, 0 }, { "A", F::Float, 1 } },
          { { "RGBA", F::Vec4, 0 } }, 0 },
        { MatNodeType::FnInput, "Function Input", "Function",
          {}, { { "Value", F::Vec3, 0 } }, 1 }, // s = name, p[0] = type; output type is dynamic
        { MatNodeType::FnOutput, "Function Output", "Function",
          { { "Value", F::Vec3, 0 } }, {}, 1 }, // s = name, p[0] = type; input type is dynamic
        { MatNodeType::FunctionCall, "Material Function", "Function",
          {}, {}, 0 }, // pins resolved from the referenced graph (matFunctionPins)

        // ── v4 inputs ──
        { MatNodeType::ConstVec2, "Vector2", "Constant",
          {}, { { "XY", F::Vec2, 0 } }, 2 },
        { MatNodeType::ConstVec4, "Vector4", "Constant",
          {}, { { "XYZW", F::Vec4, 0 } }, 4 },
        { MatNodeType::CameraPos, "Camera Position", "Input",
          {}, { { "XYZ", F::Vec3, 0 } }, 0 },
        { MatNodeType::CameraDistance, "Camera Distance", "Input",
          {}, { { "Dist", F::Float, 0 } }, 0 },
        { MatNodeType::ScreenPos, "Screen Position", "Input",
          {}, { { "XY", F::Vec2, 0 } }, 0 },
        { MatNodeType::Weather, "Weather", "Input",
          {}, { { "Wetness", F::Float, 0 }, { "Snow Amount", F::Float, 0 },
                { "Puddles", F::Float, 0 }, { "Snow Cover", F::Float, 0 },
                { "Puddle Size", F::Float, 0 } }, 0 },
        { MatNodeType::Season, "Season", "Input",
          {}, { { "Season", F::Float, 0 }, { "A", F::Float, 0 }, { "B", F::Float, 0 }, { "Blend", F::Float, 0 },
                { "Spring", F::Float, 0 }, { "Summer", F::Float, 0 }, { "Autumn", F::Float, 0 },
                { "Winter", F::Float, 0 } }, 0 },

        // ── v11: the widget under the pixel (D5 Schicht 1) ──
        { MatNodeType::ElementSize, "Element Size", "UI",
          {}, { { "Size", F::Vec2, 0 }, { "Width", F::Float, 0 }, { "Height", F::Float, 0 } }, 0 },
        { MatNodeType::ElementUV, "Element UV", "UI",
          {}, { { "UV", F::Vec2, 0 } }, 0 },
        // Radius/Inset are AUTHORED (this is the shape you want, not the one the
        // element has) — Border Distance below is the element's own outline.
        { MatNodeType::RoundedRectSDF, "Rounded Rect SDF", "UI",
          { { "Radius", F::Float, 8.0f }, { "Inset", F::Float, 0.0f } },
          { { "Distance", F::Float, 0 }, { "Mask", F::Float, 0 } }, 0 },
        { MatNodeType::BorderDistance, "Border Distance", "UI",
          {}, { { "Distance", F::Float, 0 } }, 0 },
        { MatNodeType::ElementState, "Element State", "UI",
          {}, { { "Hovered", F::Float, 0 }, { "Pressed", F::Float, 0 },
                { "Focused", F::Float, 0 }, { "Disabled", F::Float, 0 } }, 0 },
        // Radius in PIXELS, the same unit the rest of this category speaks. It is
        // a blur radius and not a mip level: what a designer means by "blur by 12"
        // must not change when the window is bigger.
        { MatNodeType::Backdrop, "Backdrop", "UI",
          { { "Radius", F::Float, 8.0f } }, { { "Color", F::Vec3, 0 } }, 0 },

        // ── v12: foliage wind ──
        // "Landscape", beside Landscape Layer Blend: the palette already has
        // that group, and grass is what these are for.
        { MatNodeType::Wind, "Wind", "Landscape",
          {}, { { "Direction", F::Vec3, 0 }, { "Strength", F::Float, 0 },
                { "Vector", F::Vec3, 0 } }, 0 },
        { MatNodeType::WindSway, "Wind Sway", "Landscape",
          { { "Amount", F::Float, 0.1f }, { "Frequency", F::Float, 0.8f },
            { "Bend Height", F::Float, 1.0f }, { "Mask", F::Float, 1.0f } },
          { { "Offset", F::Vec3, 0 } }, 0 },

        // ── v5: baked constants, parameter types, logic ──
        { MatNodeType::ConstBool, "Bool", "Constant",
          {}, { { "Out", F::Float, 0 } }, 1 }, // p[0] = 0/1
        { MatNodeType::ParamVec2, "Param (Vector2)", "Parameter",
          {}, { { "XY", F::Vec2, 0 } }, 2 },
        { MatNodeType::ParamVec4, "Param (Vector4)", "Parameter",
          {}, { { "XYZW", F::Vec4, 0 } }, 4 },
        { MatNodeType::ParamBool, "Param (Bool)", "Parameter",
          {}, { { "Out", F::Float, 0 } }, 1 }, // p[0] = 0/1
        { MatNodeType::If, "If", "Logic",
          { { "Cond", F::Float, 0 }, { "True", F::Vec3, 1 }, { "False", F::Vec3, 0 } },
          { { "Out", F::Vec3, 0 } }, 0 },
        { MatNodeType::Greater, "Greater (A>B)", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Less, "Less (A<B)", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::GreaterEqual, "Greater or Equal", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::LessEqual, "Less or Equal", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Equal, "Equal", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::NotEqual, "Not Equal", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::And, "And", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Or, "Or", "Logic",
          { { "A", F::Float, 0 }, { "B", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },
        { MatNodeType::Not, "Not", "Logic",
          { { "X", F::Float, 0 } }, { { "Out", F::Float, 0 } }, 0 },

        // ── v6: procedural texture ──
        // No input pins → always samples the mesh UV, so it "just works": drop it in,
        // set Scale, wire RGB into a Multiply to mottle a colour.
        { MatNodeType::NoiseTexture, "Noise Texture", "Procedural",
          {}, { { "RGB", F::Vec3, 0 }, { "Value", F::Float, 0 } }, 1 }, // p[0] = Scale

        // ── v7: editor ergonomics ──
        // Vec4 pass-through preserves every channel through the coercion rules
        // (float→vec4 splat / vec3→vec4 alpha-1 round-trip cleanly back down).
        { MatNodeType::Reroute, "Reroute", "Misc",
          { { "", F::Vec4, 0 } }, { { "", F::Vec4, 0 } }, 0 },

        // ── v8: compile-time permutations ──
        // The UNTAKEN branch is culled at codegen time (never emitted), unlike the
        // runtime If node. s = switch name, p[0] = default; instances may override.
        { MatNodeType::StaticSwitch, "Static Switch", "Logic",
          { { "True", F::Vec3, 1 }, { "False", F::Vec3, 0 } }, { { "Out", F::Vec3, 0 } }, 1 },

        // ── v9: surface features ──
        { MatNodeType::NormalMapSample, "Normal Map", "Texture",
          { { "UV", F::Vec2, 0 } }, { { "N", F::Vec3, 0 } }, 1 }, // p[0] = strength, s = texture
        // Layer inputs are DYNAMIC (one per name in `s`) — see matLandscapeLayerPins;
        // the registry entry only carries the single output + param count.
        { MatNodeType::LandscapeLayerBlend, "Landscape Layer Blend", "Landscape",
          {}, { { "Blended", F::Vec3, 0 } }, 0 },

        // ── v13: texture arrays — s = the array texture, Slice picks the layer ──
        // "Groups" (appended, Thema 180 Schritt 3): 0 / unwired = the array is read slice for
        // slice as always; N > 0 = it holds N groups of V variants each (depth = N * V + extra),
        // "Slice" names the group and the node reads that group's variant 0. "Variant" (appended,
        // Thema 329 Schritt 5): wired next to Groups it names the variant to read instead of 0
        // (clamped into 0..V-1, so a 1-variant array still reads the group's only slice).
        { MatNodeType::TextureArraySample, "Texture Array Sample", "Texture",
          { { "UV", F::Vec2, 0 }, { "Slice", F::Float, 0 }, { "Groups", F::Float, 0 }, { "Variant", F::Float, 0 } },
          { { "RGB", F::Vec3, 0 }, { "A", F::Float, 0 } }, 0 },
        { MatNodeType::NormalMapArraySample, "Normal Map Array", "Texture",
          { { "UV", F::Vec2, 0 }, { "Slice", F::Float, 0 }, { "Groups", F::Float, 0 }, { "Variant", F::Float, 0 } },
          { { "N", F::Vec3, 0 } }, 1 }, // p[0] = strength

        // ── v14: texture bombing — p = Rotation, Sharpness, Seed (+ Strength);
        // Cell = hex spacing in texture repeats (kMatBombDefaultCell unwired) ──
        { MatNodeType::TextureBombSample, "Texture Bombing", "Texture",
          { { "UV", F::Vec2, 0 }, { "Cell", F::Float, kMatBombDefaultCell } },
          { { "RGB", F::Vec3, 0 }, { "A", F::Float, 0 } }, 3 },
        { MatNodeType::NormalMapBombSample, "Normal Map Bombing", "Texture",
          { { "UV", F::Vec2, 0 }, { "Cell", F::Float, kMatBombDefaultCell } },
          { { "N", F::Vec3, 0 } }, 4 },
        // "Groups" (appended, Thema 180 Schritt 3): wired with N > 0, each of the three hexes
        // draws its own variant 0..V-1 of group "Slice" from its cell's hash (V = depth / N);
        // unwired = one slice for all three, as before. "Variant" (appended, Thema 329 Schritt 5):
        // wired next to Groups, all three hexes read that one variant instead of drawing their own.
        { MatNodeType::TextureArrayBombSample, "Texture Array Bombing", "Texture",
          { { "UV", F::Vec2, 0 }, { "Slice", F::Float, 0 }, { "Cell", F::Float, kMatBombDefaultCell },
            { "Groups", F::Float, 0 }, { "Variant", F::Float, 0 } },
          { { "RGB", F::Vec3, 0 }, { "A", F::Float, 0 } }, 3 },
        // "Level" (appended, normal node only): wired, each hex's normal loses the map's own mean (its
        // smallest mip level). A map that leans is otherwise lit differently in every turned hex. Needs a
        // texture with a full mip chain: on a single level the mean is the texel and the normal comes out flat.
        { MatNodeType::NormalMapArrayBombSample, "Normal Map Array Bombing", "Texture",
          { { "UV", F::Vec2, 0 }, { "Slice", F::Float, 0 }, { "Cell", F::Float, kMatBombDefaultCell },
            { "Groups", F::Float, 0 }, { "Variant", F::Float, 0 }, { "Level", F::Float, 0 } },
          { { "N", F::Vec3, 0 } }, 4 },

        // ── v15: the hex grid as data, no texture — p[0] = Seed ──
        { MatNodeType::BombCells, "Bombing Cells", "Procedural",
          { { "UV", F::Vec2, 0 }, { "Cell", F::Float, 8.0f }, { "Blend", F::Float, kMatBombDefaultSharpness } },
          { { "Weights", F::Vec3, 0 }, { "Random A", F::Vec3, 0 }, { "Random B", F::Vec3, 0 },
            { "Random C", F::Vec3, 0 } }, 1 },

        // ── v16: the rings on the water, read from the lighting block ──
        { MatNodeType::WaterRipple, "Water Ripple", "Input",
          { { "Position", F::Vec2, 0 } },
          { { "Height", F::Float, 0 }, { "Slope", F::Vec2, 0 }, { "Foam", F::Float, 0 } }, 0 },

        // ── v17: the sun, read from the lighting block ──
        { MatNodeType::Sun, "Sun", "Input",
          {}, { { "Direction", F::Vec3, 0 }, { "Color", F::Vec3, 0 } }, 0 },

        // ── v18: FBM and its gradient in one evaluation ──
        { MatNodeType::FbmGrad, "FBM Noise Gradient", "Procedural",
          { { "UV", F::Vec2, 0 }, { "Scale", F::Float, 8 } },
          { { "Value", F::Float, 0 }, { "dX", F::Float, 0 }, { "dY", F::Float, 0 } }, 0 },

        // ── v19: the landscape's foliage set — metadata only, no pins, s = asset UUID ──
        { MatNodeType::LandscapeFoliage, "Landscape Foliage", "Landscape", {}, {}, 0 },

        // ── v20: mixed texture groups — the two strongest groups of the painted shares ──
        { MatNodeType::LandscapeGroupPick, "Landscape Group Pick", "Landscape", {},
          { { "A", F::Float, 0 }, { "B", F::Float, 0 }, { "Mix", F::Float, 0 } }, 0 },

        // ── v21: the Runtime Virtual Texture read (RvtLookup.h) ──
        { MatNodeType::RvtSample, "RVT Sample", "Landscape",
          { { "Volume A", F::Vec4, 0 }, { "Volume B", F::Vec4, 0 } },
          { { "Base Color", F::Vec3, 0 }, { "Normal", F::Vec3, 0 }, { "AO", F::Float, 0 }, { "Roughness", F::Float, 0 },
            { "Valid", F::Float, 0 } }, 0 },

        // ── v22: RVT 2.0 — the Write/Read pair (RvtSplit.h). Pin ORDER is on disk: never reorder. ──
        { MatNodeType::RvtWrite, "RVT Write", "Landscape",
          { { "Base Color", F::Vec3, 0.5f }, { "Normal", F::Vec3, 0 }, { "Roughness", F::Float, 0.5f }, { "AO", F::Float, 1 },
            { "Specular", F::Float, 0.5f }, { "Height", F::Float, 0 }, { "Mask", F::Float, 0 } },
          {}, 2 },
        { MatNodeType::RvtRead, "RVT Read", "Landscape", {},
          { { "Base Color", F::Vec3, 0 }, { "Normal", F::Vec3, 0 }, { "Roughness", F::Float, 0 }, { "AO", F::Float, 0 },
            { "Valid", F::Float, 0 } }, 0 },

        // ── v23: the engine's material quality, 0 Low .. 2 High (Thema 336) ──
        { MatNodeType::QualityLevel, "Quality Level", "Input",
          {}, { { "Level", F::Float, 0 } }, 0 },
    };
    return kReg;
}

std::string fmtF(float v)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    return buf;
}

const char* typeName(MatPinType t)
{
    switch (t)
    {
        case F::Float: return "float";
        case F::Vec2:  return "vec2";
        case F::Vec3:  return "vec3";
        case F::Vec4:  return "vec4";
    }
    return "float";
}

MatPinType pinTypeFromParam(float p)
{
    switch (static_cast<int>(p))
    {
        case 0: return F::Float;
        case 1: return F::Vec2;
        case 3: return F::Vec4;
        default: return F::Vec3;
    }
}

// Coerce an expression of type `from` to `to`. Float splats up; vec3→vec4 appends
// alpha 1 (color semantics); other narrowing/widening truncates / zero-extends.
std::string coerce(const std::string& expr, MatPinType from, MatPinType to)
{
    if (from == to) return expr;
    if (from == F::Float) return std::string(typeName(to)) + "(" + expr + ")";
    if (to == F::Float)   return "(" + expr + ").x";
    if (from == F::Vec2 && to == F::Vec3) return "vec3(" + expr + ", 0.0)";
    if (from == F::Vec2 && to == F::Vec4) return "vec4(" + expr + ", 0.0, 1.0)";
    if (from == F::Vec3 && to == F::Vec2) return "(" + expr + ").xy";
    if (from == F::Vec3 && to == F::Vec4) return "vec4(" + expr + ", 1.0)";
    if (from == F::Vec4 && to == F::Vec2) return "(" + expr + ").xy";
    /* Vec4 → Vec3 */     return "(" + expr + ").xyz";
}

std::string defaultExpr(const MatPinDesc& pin)
{
    switch (pin.type)
    {
        case F::Float: return fmtF(pin.def);
        case F::Vec2:  return "vec2(" + fmtF(pin.def) + ")";
        case F::Vec3:  return "vec3(" + fmtF(pin.def) + ")";
        case F::Vec4:  return "vec4(vec3(" + fmtF(pin.def) + "), 1.0)";
    }
    return "0.0";
}
} // namespace

const std::vector<MatNodeDesc>& matNodeRegistry() { return registry(); }

const MatNodeDesc& matNodeDesc(MatNodeType type)
{
    // Indexed once from the registry (a function-local static, so it never changes).
    // The FIRST entry of a type wins, exactly as the old front-to-back scan did.
    static const std::array<const MatNodeDesc*, 256> kByType = [] {
        std::array<const MatNodeDesc*, 256> t{};
        for (const auto& d : registry())
            if (!t[static_cast<uint8_t>(d.type)]) t[static_cast<uint8_t>(d.type)] = &d;
        return t;
    }();
    const MatNodeDesc* d = kByType[static_cast<uint8_t>(type)];
    return d ? *d : registry().front();
}

const MatNodeDesc* matNodeDescByName(const std::string& name)
{
    // The names are string literals, so the views stay valid. First entry wins, as
    // in the registry order (emplace keeps the existing key).
    static const std::unordered_map<std::string_view, const MatNodeDesc*> kByName = [] {
        std::unordered_map<std::string_view, const MatNodeDesc*> m;
        m.reserve(registry().size());
        for (const auto& d : registry()) m.emplace(d.name, &d);
        return m;
    }();
    const auto it = kByName.find(name);
    return it != kByName.end() ? it->second : nullptr;
}

// The graph's Output node: the first one in node order (a well-formed graph has one).
static const MatGraphNode* firstOutputNode(const MaterialGraph& g)
{
    for (const MatGraphNode& n : g.nodes)
        if (n.type == MatNodeType::Output) return &n;
    return nullptr;
}

void matOutputPins(int blendMode, std::vector<MatPinDesc>& pins, std::vector<int>& regIndex)
{
    const auto& reg = matNodeDesc(MatNodeType::Output).inputs;
    pins.clear(); regIndex.clear();
    for (int i = 0; i < (int)reg.size(); ++i)
    {
        if (i == kMatOutputOpacityPin) // the opacity slot is blend-mode dependent
        {
            if (blendMode == (int)MatBlendMode::Masked)
                pins.push_back({ "OpacityMask", F::Float, 1.0f });
            else if (blendMode == (int)MatBlendMode::Translucent)
                pins.push_back({ "Opacity", F::Float, 1.0f });
            else
                continue; // Opaque: hidden (alpha is forced to 1)
        }
        else
            pins.push_back(reg[i]);
        regIndex.push_back(i);
    }
}

std::vector<std::string> matLandscapeLayerNames(const std::string& s)
{
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        // Trim — a name is a UI label AND the paint-tool key, so stray spaces
        // would make two layers that look identical compare unequal.
        size_t b = cur.find_first_not_of(" \t\r");
        size_t e = cur.find_last_not_of(" \t\r");
        if (b != std::string::npos && (int)out.size() < kMatMaxLandscapeLayers)
            out.push_back(cur.substr(b, e - b + 1));
        cur.clear();
    };
    for (char ch : s) { if (ch == '\n') flush(); else cur.push_back(ch); }
    flush();
    if (out.empty()) out.push_back("Layer 1");
    return out;
}

std::string matFoliageSetIdToString(const HE::UUID& id)
{
    if (id == HE::UUID{}) return {};
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(id.hi), static_cast<unsigned long long>(id.lo));
    return buf;
}

HE::UUID matFoliageSetIdFromString(const std::string& s)
{
    if (s.size() != 32) return {};
    uint64_t part[2] = { 0, 0 };
    for (size_t i = 0; i < 32; ++i)
    {
        const char ch = s[i];
        uint64_t v;
        if (ch >= '0' && ch <= '9')      v = static_cast<uint64_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') v = static_cast<uint64_t>(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') v = static_cast<uint64_t>(ch - 'A' + 10);
        else return {};
        part[i / 16] = (part[i / 16] << 4) | v;
    }
    return { part[0], part[1] };
}

// A material function's interface pins, in PIN ORDER. The order is the FnInput /
// FnOutput nodes sorted by node id — i.e. creation order — because there is no
// other authored ordering on a canvas, and links are stored by pin INDEX, so the
// order must be stable for a given saved graph. Every place that resolves a
// function's interface (matFunctionPins for the editor/pin metadata, the FnInput
// case that maps a pin back onto the caller's argument, and the FunctionCall case
// that inlines the k-th FnOutput) MUST use this one ordering or a call would wire
// its arguments to the wrong parameters.
static std::vector<const MatGraphNode*> fnInterfaceNodes(const MaterialGraph& g, MatNodeType kind)
{
    std::vector<const MatGraphNode*> out;
    for (const auto& n : g.nodes)
        if (n.type == kind) out.push_back(&n);
    std::sort(out.begin(), out.end(),
              [](const MatGraphNode* a, const MatGraphNode* b){ return a->id < b->id; });
    return out;
}

void matFunctionPins(const MaterialGraph& fnGraph,
                     std::vector<MatPinDesc>& inputs, std::vector<MatPinDesc>& outputs)
{
    inputs.clear(); outputs.clear();
    const std::vector<const MatGraphNode*> ins  = fnInterfaceNodes(fnGraph, MatNodeType::FnInput);
    const std::vector<const MatGraphNode*> outs = fnInterfaceNodes(fnGraph, MatNodeType::FnOutput);
    for (const auto* n : ins)
        inputs.push_back({ n->s.c_str(), pinTypeFromParam(n->p[0]),
                           n->p[2] >= 0.5f ? n->p[1] : kMatFnInputLegacyDefault });
    for (const auto* n : outs)
        outputs.push_back({ n->s.c_str(), pinTypeFromParam(n->p[0]), 0.0f });
}

int MaterialGraph::addNode(MatNodeType type, float x, float y)
{
    MatGraphNode n;
    n.type = type;
    n.x = x; n.y = y;
    if (type == MatNodeType::UV)         { n.p[0] = n.p[1] = 1.0f; }          // tiling 1, offset 0
    if (type == MatNodeType::Output)     n.p[0] = 1.0f;                       // lit
    if (type == MatNodeType::ConstColor) { n.p[0] = n.p[1] = n.p[2] = 0.8f; }
    if (type == MatNodeType::ConstFloat) n.p[0] = 1.0f;
    if (type == MatNodeType::Fresnel)    n.p[0] = 3.0f;
    if (type == MatNodeType::ParamFloat) { n.p[0] = 1.0f; n.s = "MyParam"; }
    if (type == MatNodeType::ParamColor) { n.p[0] = n.p[1] = n.p[2] = 0.8f; n.s = "MyColor"; }
    if (type == MatNodeType::FnInput)    { n.p[0] = 2.0f; n.s = "In";  } // vec3
    if (type == MatNodeType::FnOutput)   { n.p[0] = 2.0f; n.s = "Out"; }
    // v5: baked constants + more parameter types
    if (type == MatNodeType::ConstBool)  n.p[0] = 1.0f;
    if (type == MatNodeType::ParamVec2)  { n.p[0] = n.p[1] = 0.0f; n.s = "MyVec2"; }
    if (type == MatNodeType::ParamVec4)  { n.p[0] = n.p[1] = n.p[2] = n.p[3] = 0.0f; n.s = "MyVec4"; }
    if (type == MatNodeType::ParamBool)  { n.p[0] = 1.0f; n.s = "MyBool"; }
    // v6: procedural texture
    if (type == MatNodeType::NoiseTexture) n.p[0] = 6.0f;                     // Scale
    // v8: compile-time switch
    if (type == MatNodeType::StaticSwitch) { n.p[0] = 1.0f; n.s = "MySwitch"; }
    // v9: normal map strength; Output mask cutoff (p[1] blend mode stays 0 = Opaque)
    if (type == MatNodeType::NormalMapSample) n.p[0] = 1.0f;
    if (type == MatNodeType::NormalMapArraySample) n.p[0] = 1.0f;
    // v14: full random rotation, the hex-tiling paper's blend exponent, seed 0.
    if (matNodeIsBombing(type)) { n.p[0] = 1.0f; n.p[1] = kMatBombDefaultSharpness; n.p[2] = 0.0f; }
    if (type == MatNodeType::NormalMapBombSample || type == MatNodeType::NormalMapArrayBombSample)
        n.p[3] = 1.0f;
    // v22: a fresh RVT Write/Read pair names the same virtual texture out of the box.
    if (type == MatNodeType::RvtWrite || type == MatNodeType::RvtRead) n.s = "RVT";
    // v10: a fresh layer-blend node starts with two named layers.
    if (type == MatNodeType::LandscapeLayerBlend) n.s = "Layer 1\nLayer 2";
    if (type == MatNodeType::Output) n.p[2] = 0.5f;
    return HE::graph::appendNode(nodes, nextId, std::move(n));
}

const MatGraphNode* MaterialGraph::findNode(int id) const
{ return HE::graph::findNodeById(nodes, id); }
MatGraphNode* MaterialGraph::findNode(int id)
{ return HE::graph::findNodeById(nodes, id); }

bool MaterialGraph::connect(int srcNode, int srcPin, int dstNode, int dstPin)
{
    if (srcNode == dstNode) return false;
    const MatGraphNode* s = findNode(srcNode);
    const MatGraphNode* d = findNode(dstNode);
    if (!s || !d) return false;
    // Pin-range checks use the static registry; FunctionCall pins are dynamic, so accept
    // any index for them (the editor creates links only on real pins; codegen falls back
    // to defaults for out-of-range indices).
    if (s->type != MatNodeType::FunctionCall)
    {
        const MatNodeDesc& sd = matNodeDesc(s->type);
        if (srcPin < 0 || srcPin >= (int)sd.outputs.size()) return false;
    }
    if (d->type == MatNodeType::LandscapeLayerBlend)
    {
        // Dynamic inputs: one per name in `s`, so validate against that count.
        if (dstPin < 0 || dstPin >= (int)matLandscapeLayerNames(d->s).size()) return false;
    }
    else if (d->type != MatNodeType::FunctionCall)
    {
        const MatNodeDesc& dd = matNodeDesc(d->type);
        if (dstPin < 0 || dstPin >= (int)dd.inputs.size()) return false;
    }
    disconnectInput(dstNode, dstPin); // an input pin holds at most one link
    links.push_back({ srcNode, srcPin, dstNode, dstPin });
    return true;
}

void MaterialGraph::disconnectInput(int dstNode, int dstPin)
{ HE::graph::disconnectInput(links, dstNode, dstPin); }

void MaterialGraph::removeNode(int id)
{
    const MatGraphNode* n = findNode(id);
    if (!n || n->type == MatNodeType::Output) return; // fixed sink
    HE::graph::removeNodeAndLinks(nodes, links, id);
}

MaterialGraph MaterialGraph::makeDefault()
{
    MaterialGraph g;
    const int out = g.addNode(MatNodeType::Output, 380, 120);
    const int col = g.addNode(MatNodeType::ConstColor, 80, 120);
    g.connect(col, 0, out, 0);
    return g;
}

MaterialGraph MaterialGraph::makeDefaultFunction()
{
    MaterialGraph g;
    const int in  = g.addNode(MatNodeType::FnInput, 80, 120);
    const int out = g.addNode(MatNodeType::FnOutput, 380, 120);
    g.connect(in, 0, out, 0);
    return g;
}

// ── Codegen ────────────────────────────────────────────────────────────────────
namespace
{
struct Scope; // fwd

struct EmitCtx
{
    std::string body;
    std::unordered_map<std::string, std::string> outVar; // scopeKey:node:pin → expr
    // A position in two parts (Thema 357). World Position is "heRel + heOrg": the position relative to a point near
    // the camera, and that point. Their float SUM is rounded to a millimetre 8 km from the world origin, which a tiled
    // texture or a noise lattice next to the camera shows as grain. So a pin that carries a position keeps the two
    // apart: outVar holds the small part, outOrg (same key, absent = no such part) an expression for the large one.
    // The nodes that only move a position along (split, combine, +, -, x and / by a plain number, functions) hand
    // both on; the texture and noise nodes, Fract, Checker and Sine take the large part's whole cells (tiles,
    // squares, periods) and its fraction separately (inputParts); every other node reads the sum, as it always
    // did (inputExpr).
    std::unordered_map<std::string, std::string> outOrg;
    std::vector<std::string> orgOut;                     // the node being emitted: its pins' large parts, set LAST
    bool usesWorldParts = false;                         // heRel / heOrg and the two varyings they come from
    std::unordered_set<std::string> emitting;            // cycle guard (scoped)
    bool usesTexture = false;                            // legacy default sampler (heTex0)
    const std::map<std::string, bool>* switchOv = nullptr;    // instance permutation values
    std::vector<std::pair<std::string, bool>> switches;       // switches reached (effective)
    bool usesNoise   = false;                            // 2D value-noise/fbm helpers (UV-space)
    bool usesNoise3  = false;                            // 3D value-noise/fbm helpers (world-space)
    bool usesNoiseI  = false;                            // 2D fbm on the integer hash (Fbm p[0] = 1)
    bool usesNoiseIGrad = false;                         // the same fbm with its gradient (FbmGrad)
    bool usesNormalPerturb = false;                      // hePerturbNormal (screen-space TBN)
    bool usesNormalPerturbD = false;                     // the same frame from gradients taken ahead of a branch
    bool usesBack = false;                               // heBack (the surface is seen from behind) and heFaced
    // Texture bombing: the heBombGrid helper, and the grids already emitted —
    // key = scope + uv expression + grid params, value = the grid's variable
    // prefix. One layer's Albedo/Normal/Mask reads reuse ONE grid this way.
    bool usesBombGrid = false;
    bool usesBombCells = false;                          // heBombCells (Bombing Cells, no texture)
    bool usesBombGridV = false;                          // heBombGridV (array bombing with a Groups pin)
    bool usesWaterRipple = false;                        // heWaterRipple (Water Ripple, reads heLight)
    std::unordered_map<std::string, std::string> bombGrids;
    // Landscape layer blending: the fragment declares heLandscapeWeights and the
    // material advertises its layer names (order = weightmap channel order).
    bool usesLandscapeWeights = false;
    bool usesRvt = false;                                // heRvtSample + the four pool/table bindings (RvtLookup.h)
    std::vector<std::string> layerNames;
    // UI element inputs (D5 Schicht 1): the HeUI block, and the rounded-box SDF
    // helper the two distance nodes share.
    bool usesUI       = false;
    bool usesUISdf    = false;
    bool usesBackdrop = false;
    // The domain, known BEFORE the first node is emitted (the Output node carries
    // it). Backdrop is the one node whose emitted TEXT differs by domain: a
    // sampler that only the UI pass ever binds must not appear in a mesh shader.
    bool uiDomain     = false;
    int  varCounter  = 0;
    std::vector<MatParamSlot> params;                    // exposed parameters, slot order
    std::vector<std::string>  textures;                  // project textures, slot order (max 4)
    std::vector<bool>         textureIsArray;            // parallel: slot is a sampler2DArray
    const MatFunctionLoader*  loader = nullptr;
    std::vector<std::string>  fnStack;                   // inline stack (recursion guard)
    // Real branching for If (fragment, root scope only; see computeBranchGuards). A
    // node needed only under one side of an If's condition runs inside
    // `if (cond >= 0.5) {...} else {...}` instead of always: mix() used to compute
    // both sides for every pixel. guardOf maps a node id to "<cond src>:<pin>+" or
    // "...-" (absent = always needed). Guarded variables are declared ahead of
    // their block, so a later block under the same condition can still read them.
    struct GuardBlock { std::string cond, hoist, yes, no; };
    std::unordered_map<int, std::string>       guardOf;
    std::unordered_set<std::string>            branchConds;   // cond keys some node is guarded by
    std::vector<std::string>                   blockOrder;
    std::unordered_map<std::string, GuardBlock> blocks;       // pending, by cond key
    std::unordered_map<std::string, std::string> condExprs;   // cond key → its expression, once emitted
    std::unordered_set<std::string>            pendingVars;   // If results assigned in a pending block
    std::unordered_set<std::string>            pendingGuarded; // guarded nodes declared and assigned by a pending block
};

// One inline instance of a graph. The root scope is the material graph; each
// FunctionCall opens a child scope whose FnInput nodes resolve against the call
// node's inputs in the PARENT scope.
struct Scope
{
    const MaterialGraph* g        = nullptr;
    std::string          key;                // unique per inline instance
    const Scope*         parent   = nullptr;
    const MatGraphNode*  callNode = nullptr; // the FunctionCall node in the parent scope
};

// The Displacement body is emitted in scope "ds" (a function it calls inlines as
// "ds/<id>"), and it runs in the tessellation DOMAIN stage: after the vertices,
// before rasterisation. There are no screen derivatives and no pixel there, so the
// nodes that need one read mip 0 or hand back a neutral value instead of failing
// to compile (the same courtesy Water Ripple extends to the WPO scope "vs").
bool dsStage(const Scope& sc) { return sc.key == "ds" || sc.key.rfind("ds/", 0) == 0; }
// The texture-read bias argument: HE_TEX_BIAS (the upscaler's mip bias, kLightingPreamble; 0 where nothing defines it)
// in the fragment stage of a surface material only — a vertex (WPO "vs") or domain stage has no implicit LOD to bias,
// and a UI material is drawn at the window's own size.
std::string texBias(const EmitCtx& c, const Scope& sc)
{
    const bool vertex = sc.key == "vs" || sc.key.rfind("vs/", 0) == 0;
    return (c.uiDomain || vertex || dsStage(sc)) ? std::string() : std::string(", HE_TEX_BIAS");
}
// The same bias for an explicit-gradient read (textureGrad): the gradients scaled by 2^bias.
std::string texGradScale(const EmitCtx& c, const Scope& sc)
{
    return texBias(c, sc).empty() ? std::string() : std::string(" * exp2(HE_TEX_BIAS)");
}

// ── Real branching for If ────────────────────────────────────────────────────
// A node may move into an If's branch only when its text is plain arithmetic:
// no texture read and no screen derivative (implicit-LOD sampling, dFdx, the
// normal-perturb helper), which are undefined in non-uniform control flow, and no
// node whose emitted text other nodes share by name (bomb grids, functions).
bool branchPure(MatNodeType t)
{
    switch (t)
    {
        case MatNodeType::ConstFloat: case MatNodeType::ConstColor: case MatNodeType::ConstVec2:
        case MatNodeType::ConstVec4: case MatNodeType::ConstBool: case MatNodeType::VertexColor:
        case MatNodeType::NormalWS: case MatNodeType::UV: case MatNodeType::Time: case MatNodeType::Fresnel:
        case MatNodeType::WorldPos: case MatNodeType::ViewDir: case MatNodeType::CameraPos:
        case MatNodeType::CameraDistance: case MatNodeType::ParamFloat: case MatNodeType::ParamColor:
        case MatNodeType::ParamVec2: case MatNodeType::ParamVec4: case MatNodeType::ParamBool:
        case MatNodeType::Sun: case MatNodeType::Weather: case MatNodeType::Season: case MatNodeType::Wind:
        case MatNodeType::Add: case MatNodeType::Multiply: case MatNodeType::Lerp: case MatNodeType::OneMinus:
        case MatNodeType::Power: case MatNodeType::Saturate: case MatNodeType::DotProduct: case MatNodeType::Sine:
        case MatNodeType::Combine3: case MatNodeType::Subtract: case MatNodeType::Divide: case MatNodeType::Absolute:
        case MatNodeType::Fract: case MatNodeType::Smoothstep: case MatNodeType::Step: case MatNodeType::Normalize3:
        case MatNodeType::SplitRGBA: case MatNodeType::CombineRGBA: case MatNodeType::If:
        case MatNodeType::Greater: case MatNodeType::Less: case MatNodeType::GreaterEqual:
        case MatNodeType::LessEqual: case MatNodeType::Equal: case MatNodeType::NotEqual:
        case MatNodeType::And: case MatNodeType::Or: case MatNodeType::Not:
        case MatNodeType::FbmGrad: case MatNodeType::Panner: case MatNodeType::ValueNoise: case MatNodeType::Fbm:
        case MatNodeType::Checker: case MatNodeType::StaticSwitch: case MatNodeType::Reroute:
        case MatNodeType::LandscapeGroupPick:   // textureLod only: defined in non-uniform flow
        case MatNodeType::WaterSurfaceData: case MatNodeType::ParticleData: case MatNodeType::FoamBandData:
        case MatNodeType::QualityLevel:         // one uniform read
            return true;
        // The bombed reads sample with textureGrad from gradients taken ahead of the
        // branch (the grid's dx/dy, and dFdx(vWorldPos) for the normal frame), so only
        // their taps move into it; see emitBombNode.
        case MatNodeType::TextureBombSample: case MatNodeType::TextureArrayBombSample:
        case MatNodeType::NormalMapBombSample: case MatNodeType::NormalMapArrayBombSample:
            return true;
        default:
            return false;
    }
}

// The integer-hash Fbm (p[0] = 1) takes its pixel footprint from dFdx / dFdy: a screen derivative.
bool branchPure(const MatGraphNode& n)
{
    return branchPure(n.type) && !(n.type == MatNodeType::Fbm && n.p[0] > 0.5f);
}

bool isBombRead(MatNodeType t)
{
    return t == MatNodeType::TextureBombSample || t == MatNodeType::TextureArrayBombSample
        || t == MatNodeType::NormalMapBombSample || t == MatNodeType::NormalMapArrayBombSample;
}

// Which nodes of the root graph are needed under one side of an If only. A node's
// guard is the one every consumer agrees on: an unguarded If hands its yes pin
// "<cond>+" and its no pin "<cond>-", any other consumer hands on its own guard,
// and the Output node, an impure node or a disagreement means "always". An If
// that is itself guarded stays a mix() (one level of branching).
void computeBranchGuards(EmitCtx& c, const MaterialGraph& g)
{
    // Only consumers on a path to the Output count: a node left over in the graph (an
    // editor stray, a builder's discarded split) is never emitted and must not pin its
    // inputs outside every branch.
    std::unordered_set<int> live;
    {
        std::vector<int> todo;
        for (const MatGraphNode& n : g.nodes)
            if (n.type == MatNodeType::Output) todo.push_back(n.id);
        while (!todo.empty())
        {
            const int id = todo.back();
            todo.pop_back();
            if (!live.insert(id).second) continue;
            for (const MatGraphLink& l : g.links)
                if (l.dstNode == id) todo.push_back(l.srcNode);
        }
    }
    std::unordered_map<int, std::vector<const MatGraphLink*>> consumers;
    for (const MatGraphLink& l : g.links)
        if (live.count(l.dstNode)) consumers[l.srcNode].push_back(&l);
    auto condKeyOf = [&](int ifNode) -> std::string {
        for (const MatGraphLink& l : g.links)
            if (l.dstNode == ifNode && l.dstPin == 0)
                return std::to_string(l.srcNode) + ":" + std::to_string(l.srcPin);
        return {};
    };
    std::unordered_map<int, std::string> memo;
    std::unordered_set<int> visiting;
    std::function<std::string(int)> guardOf = [&](int id) -> std::string {
        if (auto it = memo.find(id); it != memo.end()) return it->second;
        const MatGraphNode* n = g.findNode(id);
        if (!n || !branchPure(*n) || visiting.count(id)) return {};
        // A node that reads an impure node (an implicit-LOD texture read, a function)
        // stays out too: were its only use inside a branch, the driver may sink that read
        // into the branch with it (measured on macOS OpenGL: the plain-read permutation
        // of the auto landscape moved up to 31/255 on branch-edge pixels).
        // A Static Switch reads only its taken input (resolved as emitFlowNode does).
        int onlyPin = -1;
        if (n->type == MatNodeType::StaticSwitch)
        {
            bool on = n->p[0] > 0.5f;
            const std::string swName = n->s.empty() ? ("switch_" + std::to_string(n->id)) : n->s;
            if (c.switchOv)
                if (auto it = c.switchOv->find(swName); it != c.switchOv->end()) on = it->second;
            onlyPin = on ? 0 : 1;
        }
        for (const MatGraphLink& l : g.links)
            if (l.dstNode == id && (onlyPin < 0 || l.dstPin == onlyPin))
                if (const MatGraphNode* src = g.findNode(l.srcNode); src && !branchPure(*src))
                    return memo[id] = std::string{};
        visiting.insert(id);
        std::string common;
        bool first = true;
        if (auto it = consumers.find(id); it != consumers.end())
            for (const MatGraphLink* l : it->second)
            {
                const MatGraphNode* m = g.findNode(l->dstNode);
                std::string e;
                if (m && !isBombRead(m->type))   // a bombed read's inputs feed its prelude: always
                {
                    const std::string gm = guardOf(m->id);
                    if (gm.empty() && m->type == MatNodeType::If && (l->dstPin == 1 || l->dstPin == 2))
                    {
                        const std::string ck = condKeyOf(m->id);
                        if (!ck.empty()) e = ck + (l->dstPin == 1 ? "+" : "-");
                    }
                    else
                        e = gm;
                }
                if (first) { common = e; first = false; }
                else if (common != e) common.clear();
                if (common.empty()) break;
            }
        visiting.erase(id);
        memo[id] = common;
        return common;
    };
    // A constant, parameter or input is no reason to branch (its text is a literal
    // or a uniform read); it may still move along with the work that is.
    auto isLeaf = [](MatNodeType t) {
        return matNodeDesc(t).inputs.empty();
    };
    for (const MatGraphNode& n : g.nodes)
    {
        const std::string s = guardOf(n.id);
        if (s.empty()) continue;
        c.guardOf[n.id] = s;
        if (!isLeaf(n.type)) c.branchConds.insert(s.substr(0, s.size() - 1));
    }
}

// True if `text` names a variable whose value a pending block has not assigned yet.
bool refsPending(const std::unordered_set<std::string>& pending, const std::string& text)
{
    if (pending.empty()) return false;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] != 'n' || (i > 0 && (std::isalnum(static_cast<unsigned char>(text[i - 1])) || text[i - 1] == '_')))
            continue;
        size_t j = i + 1;
        while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j]))) ++j;
        if (j > i + 1 && (j == text.size() || !(std::isalnum(static_cast<unsigned char>(text[j])) || text[j] == '_'))
            && pending.count(text.substr(i, j - i)))
            return true;
    }
    return false;
}

void flushGuards(EmitCtx& c)
{
    for (const std::string& key : c.blockOrder)
    {
        const EmitCtx::GuardBlock& b = c.blocks[key];
        c.body += b.hoist;
        c.body += "    if (" + b.cond + " >= 0.5) {\n" + b.yes + "    } else {\n" + b.no + "    }\n";
    }
    c.blockOrder.clear();
    c.blocks.clear();
    c.pendingVars.clear();
    c.pendingGuarded.clear();
}

EmitCtx::GuardBlock& guardBlock(EmitCtx& c, const std::string& condKey, const std::string& condExpr)
{
    auto it = c.blocks.find(condKey);
    if (it != c.blocks.end()) return it->second;
    c.blockOrder.push_back(condKey);
    EmitCtx::GuardBlock& b = c.blocks[condKey];
    b.cond = condExpr;
    return b;
}

// The cond key an If branches on, or empty when it stays a mix(): outside the
// fragment's root scope, guarded itself, unwired condition, or nothing to move.
std::string branchCondKey(const EmitCtx& c, const Scope& sc, const MatGraphNode& n)
{
    if (!sc.key.empty() || c.guardOf.count(n.id)) return {};
    for (const MatGraphLink& l : sc.g->links)
        if (l.dstNode == n.id && l.dstPin == 0)
        {
            std::string k = std::to_string(l.srcNode) + ":" + std::to_string(l.srcPin);
            return c.branchConds.count(k) ? k : std::string{};
        }
    return {};
}

// Separates the part of a declaration that must run ahead of any branch (a bombed
// read's grid, slices and screen gradients) from the part that may move into one (its
// taps). Written only for a guarded node: by emitBombNode, and at the very front by an
// integer-hash noise, whose coordinate temporaries move into the branch with it.
constexpr char kBranchSplit = '\x01';

// Write one node's declaration: into the body, or, for a guarded node, declared
// ahead of its block (zero-initialised: FXC warns on a maybe-unset variable) and
// assigned inside it.
void placeDecl(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v, const std::string& decl)
{
    if (c.guardOf.empty())
    {
        c.body += "    " + decl + "\n";
        return;
    }
    std::string pre, post = decl;
    const size_t cut = decl.find(kBranchSplit);
    if (cut != std::string::npos)
    {
        pre  = decl.substr(0, cut);
        post = decl.substr(cut + 1);
    }
    if (refsPending(c.pendingVars, decl)) flushGuards(c);   // also a function body reading an If's result
    // A declaration that stays in the body (several statements, a function scope) may read a guarded node that
    // its block has not declared yet (a noise's frequency under an If, Thema 357): the block goes first.
    const auto plain = [&c](const std::string& text) {
        if (refsPending(c.pendingGuarded, text)) flushGuards(c);
        c.body += "    " + text + "\n";
    };
    if (!pre.empty()) plain(pre);
    const auto g = sc.key.empty() ? c.guardOf.find(n.id) : c.guardOf.end();
    // The statement that declares the node's own variable: "<type> v = ...;". Everything
    // else in `post` is a temporary of the block.
    const std::string own = " " + v + " = ";
    const size_t at = post.find(own);
    size_t typeAt = at == std::string::npos ? std::string::npos : post.rfind(' ', at - 1);
    typeAt = typeAt == std::string::npos ? 0 : typeAt + 1;
    const bool single = post.find(';') == post.size() - 1;
    if (g == c.guardOf.end() || at == std::string::npos || post.back() != ';' || (cut == std::string::npos && !single))
    {
        plain(post);
        return;
    }
    const std::string type = post.substr(typeAt, at - typeAt);
    const std::string& key = g->second;
    const std::string condKey = key.substr(0, key.size() - 1);
    const auto ce = c.condExprs.find(condKey);
    if (ce == c.condExprs.end())   // reached before its If (another path): stay plain
    {
        plain(post);
        return;
    }
    EmitCtx::GuardBlock& b = guardBlock(c, condKey, ce->second);
    b.hoist += "    " + type + " " + v + " = " + type + "(0.0);\n";
    c.pendingGuarded.insert(v);
    (key.back() == '+' ? b.yes : b.no) += "        " + post.substr(0, typeAt) + v + post.substr(at + v.size() + 1) + "\n";
}

std::string inputExpr(EmitCtx& c, const Scope& sc, const MatGraphNode& node,
                      int pinIdx, MatPinType wantType);
bool        hasInput(const Scope& sc, const MatGraphNode& node, int pinIdx);
std::string uvInput(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx);
// An input as its two parts (EmitCtx::outOrg): `org` is empty when the input carries no large part.
struct Parts { std::string lo, org; };
Parts       inputParts(EmitCtx& c, const Scope& sc, const MatGraphNode& node, int pinIdx, MatPinType wantType);
Parts       uvParts(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx);
std::string preciseUv(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx);
const std::string* orgOf(const EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pin);
// The vertex and the domain stage have no pixel: no screen derivative, and no heRel / heOrg.
bool        noPixelStage(const Scope& sc);

// Allocate (or find) the HeParams slot for a named parameter. `kind` drives how many
// of the vec4's components carry the default value (rest stay 0) AND the typed widget
// shown outside the canvas. Same name reuses the slot so repeated Param nodes share
// one uniform.
//
// Returns -1 when the graph is OVER the kMatMaxParams budget; the caller then bakes
// the node's authored default as a literal instead. This check has to happen HERE,
// before emission: the layout used to be clamped only after the shader text was
// built, so an over-budget graph emitted heParams.v[16] (and up) against a
// `vec4 v[16]` array — an out-of-bounds read in the generated shader.
int paramSlot(EmitCtx& c, const MatGraphNode& n, MatParamKind kind)
{
    const std::string name = n.s.empty() ? ("param_" + std::to_string(n.id)) : n.s;
    for (size_t i = 0; i < c.params.size(); ++i)
        if (c.params[i].name == name)
            return (int)i;
    if ((int)c.params.size() >= kMatMaxParams) return -1;
    const int keep = matParamKindComponents(kind);
    MatParamSlot slot;
    slot.name = name;
    slot.kind = kind;
    slot.isColor = (kind == MatParamKind::Color);
    for (int i = 0; i < 4; ++i) slot.value[i] = (i < keep) ? n.p[i] : 0.0f;
    // Metadata for typed editors: group/tooltip from the node; ParamFloat carries a
    // slider range in p[1]/p[2] (min < max → slider UI instead of a free drag).
    slot.group   = n.group;
    slot.tooltip = n.tooltip;
    if (kind == MatParamKind::Float) { slot.minV = n.p[1]; slot.maxV = n.p[2]; }
    c.params.push_back(std::move(slot));
    return (int)c.params.size() - 1;
}

// Resolve the sampler name a texture-reading node should use. A node with no
// picked texture (empty s) samples the material's legacy/mesh texture (heTex0).
// A picked project texture gets its own slot heTexP{k} (deduplicated by path,
// capped at kMatMaxGraphTextures); extras fall back to heTex0.
// Shared by Texture Sample and Normal Map Sample — they must allocate out of the
// SAME slot table, or two nodes sampling the same file would claim two bindings.
//
// `array` = the node samples a texture ARRAY (Texture Array Sample / Normal Map
// Array): its slot is declared sampler2DArray. A slot is keyed by path AND kind —
// one file read as 2D by one node and as an array by another is two slots, never
// one slot declared with the wrong type. An array node that lands on heTex0 (no
// texture picked, or over budget) gets the plain 2D mesh texture, so the caller
// must check *gotArray before building a 3-component coordinate.
std::string textureSampler(EmitCtx& c, const MatGraphNode& n, bool array = false,
                           bool* gotArray = nullptr)
{
    if (gotArray) *gotArray = false;
    if (n.s.empty()) { c.usesTexture = true; return "heTex0"; }
    int slot = -1;
    for (size_t i = 0; i < c.textures.size(); ++i)
        if (c.textures[i] == n.s && c.textureIsArray[i] == array) { slot = (int)i; break; }
    if (slot < 0 && (int)c.textures.size() < kMatMaxGraphTextures)
    {
        slot = (int)c.textures.size();
        c.textures.push_back(n.s);
        c.textureIsArray.push_back(array);
    }
    if (slot < 0) { c.usesTexture = true; return "heTex0"; } // over budget → default
    if (gotArray) *gotArray = array;
    return "heTexP" + std::to_string(slot);
}

// The texel-space coordinate for a sampler2DArray read: the slice rounded to the
// nearest layer and clamped into the array. Done HERE rather than left to the
// hardware: half-way rounding differs between APIs, and an out-of-range layer is
// undefined in MSL — this way all five backends read the same layer.
std::string arrayCoord(const std::string& sampler, const std::string& uv, const std::string& slice)
{
    return "vec3(" + uv + ", clamp(floor(" + slice + " + 0.5), 0.0, float(textureSize("
         + sampler + ", 0).z - 1)))";
}

// The hex grid of a bombing node (MatNodeType::TextureBombSample): the three
// bombed uvs <g>t0..2, their rotations <g>r0..2, the blend weights <g>w and the
// screen gradients <g>dx/<g>dy of the UNBOMBED uv. Returns the variable prefix
// <g>; the declaration is appended to `decl` only when this grid is new in the
// scope, so call it AFTER the node's inputs are emitted (an input may itself be a
// bombing node that declares the grid first).
//
// `variants` = the heBombGridV form: the same grid plus <g>s, the variant numbers
// (the low 8 bits of each hex's hash) of the three hexes. Its own cache key, so a
// plain read and a variant read of one layer never share a grid.
//
// `uvIn` may be a position in two parts (EmitCtx::outOrg): the hexes the large part covers go to the hash
// (heBombOrg), the grid is laid over what is left, and the taps get the fraction of what was taken off. `uvOut`
// is the uv the grid was laid over, for the normal frame (the same gradients as the whole).
std::string bombGrid(EmitCtx& c, const Scope& sc, const Parts& uvIn, const std::string& cell,
                     const MatGraphNode& n, std::string& decl, std::string& uvOut, bool variants = false)
{
    const bool split = !uvIn.org.empty();
    const std::string uvKey = split ? uvIn.lo + "+" + uvIn.org : uvIn.lo;
    const float rot   = std::clamp(n.p[0], 0.0f, 1.0f);
    const float sharp = n.p[1] > 0.0f ? std::min(n.p[1], 32.0f) : kMatBombDefaultSharpness;
    const long  seedI = std::lround(std::clamp(n.p[2], -2.0e9f, 2.0e9f));
    const std::string seed = std::to_string(static_cast<uint32_t>(seedI)) + "u";
    (variants ? c.usesBombGridV : c.usesBombGrid) = true;
    std::string key = sc.key;
    key += '|'; key += uvKey;
    key += '|'; key += cell;
    key += '|'; key += fmtF(rot);
    key += '|'; key += fmtF(sharp);
    key += '|'; key += seed;
    if (variants) key += "|V";
    if (auto it = c.bombGrids.find(key); it != c.bombGrids.end())
    {
        uvOut = split ? it->second + "u" : uvIn.lo;
        return it->second;
    }
    const std::string g = "n" + std::to_string(++c.varCounter) + "_g";
    const std::string uv = split ? g + "u" : uvIn.lo;
    if (split)
        decl += "ivec2 " + g + "k; vec2 " + g + "q; vec2 " + g + "u = " + uvIn.lo + " + heBombOrg(" + uvIn.org + ", "
              + cell + ", " + g + "k, " + g + "q); ";
    decl += "vec2 " + g + "t0, " + g + "t1, " + g + "t2; mat2 " + g + "r0, " + g + "r1, " + g
          + "r2; vec3 " + g + "w; ";
    if (variants) decl += "uvec3 " + g + "s; ";
    decl += std::string(variants ? "heBombGridV(" : "heBombGrid(") + uv + ", " + cell + ", " + fmtF(rot) + ", "
          + fmtF(sharp) + ", " + seed + ", " + g + "t0, " + g + "t1, " + g + "t2, " + g + "r0, " + g + "r1, "
          + g + "r2, " + g + "w" + (variants ? ", " + g + "s" : std::string()) + ", "
          + (split ? g + "k" : std::string("ivec2(0)")) + "); "
          + (split ? g + "t0 += " + g + "q; " + g + "t1 += " + g + "q; " + g + "t2 += " + g + "q; " : std::string())
          // Domain stage: no derivatives, and zero gradients make textureGrad read mip 0. Elsewhere the gradients
          // carry the upscaler's mip bias as a scale (a bias of b is gradients x 2^b; x 1 exactly at 0).
          + (dsStage(sc) ? "vec2 " + g + "dx = vec2(0.0); vec2 " + g + "dy = vec2(0.0); "
                         : "vec2 " + g + "dx = dFdx(" + uv + ")" + texGradScale(c, sc) + "; vec2 " + g + "dy = dFdy(" + uv
                           + ")" + texGradScale(c, sc) + "; ");
    c.bombGrids.emplace(key, g);
    uvOut = uv;
    return g;
}

// The number of variants per group of an array read with a Groups pin: the array's
// depth divided by the group count, in integers, so every backend divides the same.
// A Groups value of 0 (or less) is one variant, i.e. the slice read as it always was.
std::string variantCount(const std::string& sampler, const std::string& groups)
{
    return "int(floor(" + groups + " + 0.5)) > 0 ? max(textureSize(" + sampler + ", 0).z / int(floor(" + groups
         + " + 0.5)), 1) : 1";
}

// emitNode's node switch, split by family into functions that are never
// inlined. MSVC gives a function ONE stack frame for the temporaries of all
// its cases: the single switch held ~27 KB per recursion level in a Release
// build, and emitNode recurses once per graph level (emitNode -> inputExpr ->
// emitNode), so the 151-node auto landscape graph needed 0.9 MB of stack and
// overflowed the editor's 1 MB main thread on Windows (Thema 158, Schritt 7).
// Split, only the frame of the family being emitted sits on the stack per
// level. Cases are moved verbatim: the emitted text is byte-identical.
// Each returns false for a node type it does not own.
#if defined(_MSC_VER)
#define HE_MG_NOINLINE __declspec(noinline)
#else
#define HE_MG_NOINLINE __attribute__((noinline))
#endif

std::string emitNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pin);

// Inputs, constants, parameters: no recursion.
HE_MG_NOINLINE bool emitLeafNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                 std::string& decl, std::vector<std::string>& pinExpr)
{
    (void)sc;
    switch (n.type)
    {
        case MatNodeType::ConstFloat:
            decl = "float " + v + " = " + fmtF(n.p[0]) + ";"; break;
        case MatNodeType::ConstColor:
            decl = "vec3 " + v + " = vec3(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ", " + fmtF(n.p[2]) + ");"; break;
        case MatNodeType::VertexColor:
            decl = "vec3 " + v + " = vColor;"; break;
        case MatNodeType::NormalWS:
            decl = "vec3 " + v + " = normalize(vNormal);"; break;
        case MatNodeType::UV:
            // Tiling/offset baked in as literals — the whole point is that a
            // texture can repeat over a surface instead of stretching once.
            // Identity params emit the bare varying so old graphs stay byte-equal.
            if (n.p[0] == 1.0f && n.p[1] == 1.0f && n.p[2] == 0.0f && n.p[3] == 0.0f)
                decl = "vec2 " + v + " = vUV;";
            else
                decl = "vec2 " + v + " = vUV * vec2(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1])
                     + ") + vec2(" + fmtF(n.p[2]) + ", " + fmtF(n.p[3]) + ");";
            break;
        case MatNodeType::Time:
            decl = "float " + v + " = heLight.sunDir.w;"; break;
        case MatNodeType::QualityLevel:
            // counts.y = material quality + 1, 0 = nobody filled it (previews, UI, a
            // backend not taught yet) → High, the full quality every material had before.
            decl = "float " + v + " = heLight.counts.y > 0.5 ? heLight.counts.y - 1.0 : 2.0;"; break;
        case MatNodeType::Fresnel:
        {
            // Of the side that is seen (heBack): the back of a leaf is no grazing view. A vertex stage has no side.
            const bool faced = !noPixelStage(sc) && !c.uiDomain;
            c.usesBack |= faced;
            decl = "float " + v + " = pow(1.0 - max(dot(" + (faced ? "heFaced(normalize(vNormal), heBack)" : "normalize(vNormal)")
                 + ", normalize(heLight.camPos.xyz - vWorldPos)), 0.0), "
                 + fmtF(std::max(n.p[0], 0.01f)) + ");"; break;
        }

        case MatNodeType::WorldPos:
            // The ABSOLUTE position: the render world's positions are relative to the floating origin, and what a graph does with
            // this (tiling, noise, a snow line) has to stay where it is on the ground when that origin is rebased.
            if (noPixelStage(sc)) { decl = "vec3 " + v + " = vWorldPos + heLight.worldOrigin.xyz;"; break; }
            // The same position in two parts, see EmitCtx::outOrg.
            c.usesWorldParts = true;
            decl = "vec3 " + v + " = heRel;";
            c.orgOut = { "heOrg" };
            break;
        case MatNodeType::ViewDir:
            decl = "vec3 " + v + " = normalize(heLight.camPos.xyz - vWorldPos);"; break;
        case MatNodeType::ParamFloat:
        {
            // Over budget (slot < 0) → bake the authored default; see paramSlot.
            const int slot = paramSlot(c, n, MatParamKind::Float);
            decl = "float " + v + " = "
                 + (slot < 0 ? fmtF(n.p[0]) : "heParams.v[" + std::to_string(slot) + "].x")
                 + "; // param: " + (n.s.empty() ? "?" : n.s);
            break;
        }
        case MatNodeType::ParamColor:
        {
            const int slot = paramSlot(c, n, MatParamKind::Color);
            decl = "vec3 " + v + " = "
                 + (slot < 0 ? "vec3(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ", " + fmtF(n.p[2]) + ")"
                             : "heParams.v[" + std::to_string(slot) + "].xyz")
                 + "; // param: " + (n.s.empty() ? "?" : n.s);
            break;
        }
        case MatNodeType::NoiseTexture:
        {
            // Self-contained procedural texture: 3D fbm over WORLD-SPACE position, no input
            // pins. World position (not UV) so it works on ANY mesh — a cube with no UVs
            // has vUV = 0 everywhere, which would collapse UV noise to a single value.
            // Output as grayscale RGB (multiply against a colour → mottling) and raw Value.
            c.usesNoise3 = true;
            const float scale = n.p[0] > 0.01f ? n.p[0] : 0.01f;
            decl = "float " + v + " = heFbm3((vWorldPos + heLight.worldOrigin.xyz) * " + fmtF(scale) + ");";
            pinExpr = { "vec3(" + v + ")", v };
            break;
        }

        // ── v4 inputs ──
        case MatNodeType::ConstVec2:
            decl = "vec2 " + v + " = vec2(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ");"; break;
        case MatNodeType::ConstVec4:
            decl = "vec4 " + v + " = vec4(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ", "
                 + fmtF(n.p[2]) + ", " + fmtF(n.p[3]) + ");"; break;
        case MatNodeType::CameraPos:
            decl = "vec3 " + v + " = heLight.camPos.xyz;"; break;
        case MatNodeType::CameraDistance:
            decl = "float " + v + " = length(heLight.camPos.xyz - vWorldPos);"; break;
        case MatNodeType::ScreenPos:
            decl = dsStage(sc) ? "vec2 " + v + " = vec2(0.0); // Screen Position: no pixel in the domain stage"
                               : "vec2 " + v + " = gl_FragCoord.xy;";
            break;
        case MatNodeType::Weather:
            // heLight.weather: x wetness, y snow amount (the generic response), z puddles,
            // w snow cover (set per scene in the Weather details panel).
            decl = "vec4 " + v + " = clamp(heLight.weather, 0.0, 1.0);";
            // Puddle Size is metres, not 0..1, and a zero-filled block (previews, UI) must not
            // divide a noise scale by zero: the node hands out at least half a metre.
            pinExpr = { v + ".x", v + ".y", v + ".z", v + ".w", "max(heLight.weather2.x, 0.5)" };
            break;
        case MatNodeType::Season:
        {
            // heLight.weather2.y is the season + 1; 0 is a block nobody filled (previews, UI) and
            // reads as summer. mod() folds whatever arrives into [0, 4), so 4.2 is early spring.
            // The weights are one tent per season around the year: 1 at its own number, 0 a whole
            // season away, and the two neighbours of any value sum to 1.
            const std::string w = v + "w";
            decl = "float " + v + " = heLight.weather2.y > 0.0 ? mod(heLight.weather2.y - 1.0, 4.0) : 1.0; "
                   "vec4 " + w + " = abs(vec4(" + v + ") - vec4(0.0, 1.0, 2.0, 3.0)); "
                 + w + " = max(vec4(0.0), vec4(1.0) - min(" + w + ", vec4(4.0) - " + w + "));";
            pinExpr = { v, "floor(" + v + ")", "mod(floor(" + v + ") + 1.0, 4.0)", "fract(" + v + ")",
                        w + ".x", w + ".y", w + ".z", w + ".w" };
            break;
        }

        // ── v11: the widget under the pixel (D5 Schicht 1) ──
        // All of these read heUI, which is a uniform block in a UI material and a
        // compile-time constant everywhere else — so there is one node text, not
        // one per domain, and nothing to fold.
        case MatNodeType::ElementSize:
            c.usesUI = true;
            decl = "vec2 " + v + " = heUI.rect.xy;";
            pinExpr = { v, v + ".x", v + ".y" };
            break;
        case MatNodeType::ElementUV:
            // The element's own 0..1, deliberately NOT the UV node: that one bakes
            // tiling/offset, and a tiled element UV is no longer the element's.
            decl = "vec2 " + v + " = vUV;"; break;
        case MatNodeType::BorderDistance:
            c.usesUI = true; c.usesUISdf = true;
            // Negated: the SDF is negative inside, and "how far am I from the edge"
            // is a number that grows as you walk inwards.
            decl = "float " + v + " = -heUIBoxSDF((vUV - 0.5) * heUI.rect.xy, "
                   "heUI.rect.xy * 0.5, heUI.radius);";
            break;
        case MatNodeType::ElementState:
            c.usesUI = true;
            decl = "vec4 " + v + " = heUI.state;";
            pinExpr = { v + ".x", v + ".y", v + ".z", v + ".w" };
            break;

        // ── v5: baked constants, parameter types, logic ──
        case MatNodeType::ConstBool:
            decl = "float " + v + " = " + (n.p[0] > 0.5f ? "1.0" : "0.0") + ";"; break;
        case MatNodeType::ParamVec2:
        {
            const int slot = paramSlot(c, n, MatParamKind::Vec2);
            decl = "vec2 " + v + " = "
                 + (slot < 0 ? "vec2(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ")"
                             : "heParams.v[" + std::to_string(slot) + "].xy")
                 + "; // param: " + (n.s.empty() ? "?" : n.s);
            break;
        }
        case MatNodeType::ParamVec4:
        {
            const int slot = paramSlot(c, n, MatParamKind::Vec4);
            decl = "vec4 " + v + " = "
                 + (slot < 0 ? "vec4(" + fmtF(n.p[0]) + ", " + fmtF(n.p[1]) + ", "
                                       + fmtF(n.p[2]) + ", " + fmtF(n.p[3]) + ")"
                             : "heParams.v[" + std::to_string(slot) + "]")
                 + "; // param: " + (n.s.empty() ? "?" : n.s);
            break;
        }
        case MatNodeType::ParamBool:
        {
            const int slot = paramSlot(c, n, MatParamKind::Bool);
            // Threshold so a bool param reads cleanly as 0.0/1.0 even if set to e.g. 0.7.
            // Over budget the threshold is applied at bake time (same as ConstBool).
            decl = "float " + v + " = "
                 + (slot < 0 ? std::string(n.p[0] > 0.5f ? "1.0" : "0.0")
                             : "step(0.5, heParams.v[" + std::to_string(slot) + "].x)")
                 + "; // param: " + (n.s.empty() ? "?" : n.s);
            break;
        }

        case MatNodeType::Wind:
            // Both stages declare the lighting prefix these channels live in
            // (the fragment preamble and the WPO vertex declarations), so the
            // text is the same.
            decl = "vec3 " + v + " = vec3(heLight.sunColor.w, 0.0, heLight.ambient.w);"
                 + " float " + v + "_s = heLight.camPos.w;";
            pinExpr = { v, v + "_s", "(" + v + " * " + v + "_s)" };
            break;

        case MatNodeType::Sun:
            // The same prefix channels Time (sunDir.w) already reads, so both stages
            // have them. Unit by construction (dominantDirectionalLight).
            decl = "vec3 " + v + " = heLight.sunDir.xyz; vec3 " + v + "_c = heLight.sunColor.rgb;";
            pinExpr = { v, v + "_c" };
            break;

        case MatNodeType::Output:
            decl = ""; break; // handled by generateFragment
        default: return false;
    }
    return true;
}

// Texture reads.
HE_MG_NOINLINE bool emitTextureNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                    std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::TextureSample:
        {
            const std::string sampler = textureSampler(c, n);
            const Parts up = inputParts(c, sc, n, 0, F::Vec2);
            std::string uv = up.org.empty() ? up.lo : "(" + up.lo + " + fract(" + up.org + "))";   // see preciseUv
            // A widget's UV runs top-down (v = 0 is the element's top edge, like
            // every UI coordinate), a texture asset stores its rows bottom-up
            // (TextureImporter flips on load). Sampled as is, every picture in a
            // UI material stood on its head; the UI domain reads the picture the
            // way an Image element shows it. Surface materials keep mesh UVs.
            if (c.uiDomain) uv = "vec2((" + uv + ").x, 1.0 - (" + uv + ").y)";
            decl = dsStage(sc) // no derivatives → mip 0
                ? "vec4 " + v + " = textureLod(" + sampler + ", " + uv + ", 0.0);"
                : "vec4 " + v + " = texture(" + sampler + ", " + uv + texBias(c, sc) + ");";
            pinExpr = { v + ".xyz", v + ".w" };
            break;
        }
        case MatNodeType::NormalMapSample:
        {
            if (dsStage(sc)) // the frame needs screen derivatives: the plain normal
            {
                decl = "vec3 " + v + " = normalize(vNormal); // Normal Map: fragment stage only";
                break;
            }
            // Tangent-space normal map → world space WITHOUT vertex tangents: build the
            // cotangent frame from screen-space derivatives of position+UV (Mikkelsen).
            // Same slot machinery as Texture Sample (empty s → the mesh texture).
            const std::string sampler = textureSampler(c, n);
            c.usesNormalPerturb = true;
            const float strength = n.p[0] > 0.0f ? n.p[0] : 1.0f;
            decl = "vec2 " + v + "_uv = " + preciseUv(c, sc, n, 0) + ";"
                 + " vec3 " + v + "_t = texture(" + sampler + ", " + v + "_uv" + texBias(c, sc) + ").xyz * 2.0 - 1.0;"
                 + " " + v + "_t.xy *= " + fmtF(strength) + ";"
                 + " vec3 " + v + " = hePerturbNormal(normalize(vNormal), normalize(" + v
                 // vWorldLo, not vWorldPos: the frame is built from the position's screen derivatives, and those
                 // of a position rounded to millimetres (far from the world origin) are noise next to the camera.
                 + "_t), vWorldLo, " + v + "_uv);";
            break;
        }
        case MatNodeType::TextureArraySample:
        case MatNodeType::NormalMapArraySample:
        {
            if (n.type == MatNodeType::NormalMapArraySample && dsStage(sc))
            {
                decl = "vec3 " + v + " = normalize(vNormal); // Normal Map: fragment stage only";
                break;
            }
            bool isArr = false;
            const std::string sampler = textureSampler(c, n, /*array=*/true, &isArr);
            const std::string uv      = preciseUv(c, sc, n, 0);
            decl = "vec2 " + v + "_uv = " + uv + ";";
            const std::string sliceExpr = isArr ? inputExpr(c, sc, n, 1, F::Float) : std::string();
            std::string coord = isArr
                ? arrayCoord(sampler, v + "_uv", sliceExpr)
                : v + "_uv"; // heTex0 fallback: a plain 2D read, the slice has no meaning
            if (isArr && hasInput(sc, n, 2))
            {
                // Groups wired: "Slice" names a group, this read takes the group's variant 0
                // (slice = group * V). Without bombing there is no per-hex choice to make, and one
                // variant per pixel would be a hard seam, so the debug mode shows variant 0.
                const std::string depth = "float(textureSize(" + sampler + ", 0).z - 1)";
                decl += " int " + v + "_V = " + variantCount(sampler, inputExpr(c, sc, n, 2, F::Float)) + ";";
                // Variant wired: the group's variant `Variant` (0..V-1) instead of its variant 0.
                const std::string pick = hasInput(sc, n, 3)
                    ? " + float(clamp(int(floor(" + inputExpr(c, sc, n, 3, F::Float) + " + 0.5)), 0, " + v + "_V - 1))"
                    : std::string();
                coord = "vec3(" + v + "_uv, min(clamp(floor(" + sliceExpr
                      + " + 0.5), 0.0, " + depth + ") * float(" + v + "_V)" + pick + ", " + depth + "))";
            }
            if (n.type == MatNodeType::TextureArraySample)
            {
                decl += dsStage(sc)
                    ? " vec4 " + v + " = textureLod(" + sampler + ", " + coord + ", 0.0);"
                    : " vec4 " + v + " = texture(" + sampler + ", " + coord + texBias(c, sc) + ");";
                pinExpr = { v + ".xyz", v + ".w" };
            }
            else
            {
                // The Normal Map node's frame, fed from one layer of the array.
                c.usesNormalPerturb = true;
                const float strength = n.p[0] > 0.0f ? n.p[0] : 1.0f;
                decl += " vec3 " + v + "_t = texture(" + sampler + ", " + coord + texBias(c, sc) + ").xyz * 2.0 - 1.0;"
                      + " " + v + "_t.xy *= " + fmtF(strength) + ";"
                      + " vec3 " + v + " = hePerturbNormal(normalize(vNormal), normalize(" + v
                      + "_t), vWorldLo, " + v + "_uv);";
            }
            break;
        }
        default: return false;
    }
    return true;
}

// Texture bombing.
HE_MG_NOINLINE bool emitBombNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                 std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::TextureBombSample:
        case MatNodeType::NormalMapBombSample:
        case MatNodeType::TextureArrayBombSample:
        case MatNodeType::NormalMapArrayBombSample:
        {
            const bool wantArray = n.type == MatNodeType::TextureArrayBombSample
                                || n.type == MatNodeType::NormalMapArrayBombSample;
            const bool normal = n.type == MatNodeType::NormalMapBombSample
                             || n.type == MatNodeType::NormalMapArrayBombSample;
            if (normal && dsStage(sc)) // like Normal Map: the frame needs derivatives
            {
                decl = "vec3 " + v + " = normalize(vNormal); // Normal Map: fragment stage only";
                break;
            }
            bool isArr = false;
            const std::string sampler = textureSampler(c, n, wantArray, &isArr);
            // The uv EXPRESSION (not a per-node copy) keys the grid, so two nodes
            // fed from the same UV pin find each other's grid.
            const Parts uvIn = uvParts(c, sc, n, 0);
            std::string uv;   // what the grid was laid over (bombGrid)
            if (isArr) // the layer, rounded + clamped as in arrayCoord, once for all three taps
                decl = "float " + v + "_l = clamp(floor(" + inputExpr(c, sc, n, 1, F::Float)
                     + " + 0.5), 0.0, float(textureSize(" + sampler + ", 0).z - 1)); ";
            const std::string cell = inputExpr(c, sc, n, wantArray ? 2 : 1, F::Float);
            // Groups wired (array nodes only): the layer above is the GROUP and every hex draws
            // its own variant of it from its cell's hash, so a seam between two variants is
            // the grid's soft hex blend and no texture read is added.
            const bool variants = isArr && hasInput(sc, n, 3);
            std::string sliceDecl; // the three variant slices; only the V > 1 branch below runs them
            if (variants)
            {
                decl += "int " + v + "_V = " + variantCount(sampler, inputExpr(c, sc, n, 3, F::Float)) + "; ";
            }
            const std::string g = bombGrid(c, sc, uvIn, cell, n, decl, uv, variants);
            if (variants)
            {
                // slice = group * V + variant, the variant from the hash's 8 free low bits in
                // integers (no float rounding that could differ per API), clamped into the array.
                // Variant wired: no draw, every hex reads the named variant (clamped into 0..V-1).
                const bool fixedVariant = hasInput(sc, n, 4);
                const std::string fixedPick = fixedVariant
                    ? "clamp(int(floor(" + inputExpr(c, sc, n, 4, F::Float) + " + 0.5)), 0, " + v + "_V - 1)"
                    : std::string();
                for (int k = 0; k < 3; ++k)
                {
                    const std::string i = std::to_string(k);
                    const std::string pick = fixedVariant
                        ? fixedPick
                        : "int(((" + g + "s." + std::string(1, "xyz"[k]) + " & 255u) * uint(" + v + "_V)) >> 8u)";
                    sliceDecl += "int " + v + "_s" + i + " = clamp(int(" + v + "_l) * " + v + "_V + " + pick
                              + ", 0, textureSize(" + sampler + ", 0).z - 1); ";
                }
            }
            // Guarded (inside an If's branch, see computeBranchGuards): everything so far
            // runs ahead of the branch, only the taps below move into it. The normal frame's
            // position gradients are taken here too, in uniform control flow.
            const bool guarded = sc.key.empty() && c.guardOf.count(n.id);
            if (guarded)
            {
                if (normal)
                    decl += "vec3 " + v + "_dp1 = dFdx(vWorldLo); vec3 " + v + "_dp2 = dFdy(vWorldLo); ";
                decl += kBranchSplit;
            }
            // One hex's read: its bombed uv, the unbombed gradients turned with it. `variant` reads
            // the slice the hash picked, otherwise the layer itself.
            auto tap = [&](int k, bool variant) {
                const std::string i = std::to_string(k);
                const std::string coord = !isArr ? g + "t" + i
                    : variant ? "vec3(" + g + "t" + i + ", float(" + v + "_s" + i + "))"
                              : "vec3(" + g + "t" + i + ", " + v + "_l)";
                return "textureGrad(" + sampler + ", " + coord + ", " + g + "r" + i + " * " + g
                     + "dx, " + g + "r" + i + " * " + g + "dy)";
            };
            // V = 1 (the 5-slice cache arrays: one variant per layer) can only ever pick variant 0, i.e.
            // slice = layer. That is a branch on a value that is the same for the whole draw, taken
            // around the reads, so the plain taps run exactly as they did before the Groups pin.
            // Folding it into the slice maths instead does not help: the slice then depends on the hash
            // and costs about 1.4 ms of GPU time on Metal (5.2 MP) even though it always selects
            // slice = layer (docs/landscape-performance-regression-bombgridv-fix-2026-10-22.md).
            if (!normal)
            {
                auto blend = [&](bool variant) {
                    return g + "w.x * " + tap(0, variant) + " + " + g + "w.y * " + tap(1, variant) + " + " + g
                         + "w.z * " + tap(2, variant) + ";";
                };
                if (variants)
                    decl += "vec4 " + v + "; if (" + v + "_V == 1) { " + v + " = " + blend(false) + " } else { "
                          + sliceDecl + v + " = " + blend(true) + " }";
                else
                    decl += "vec4 " + v + " = " + blend(false);
                pinExpr = { v + ".xyz", v + ".w" };
            }
            else
            {
                // Each hex's tangent-space normal is turned BACK by its rotation
                // (transpose = inverse), so a slope lit from the left stays lit from
                // the left in every hex; then the Normal Map node's frame.
                c.usesNormalPerturb = true;
                const float strength = n.p[3] > 0.0f ? n.p[3] : 1.0f;
                const bool level = isArr && hasInput(sc, n, 5);
                auto reads = [&](bool variant) {
                    std::string r;
                    for (int k = 0; k < 3; ++k)
                    {
                        const std::string t = v + "_" + std::to_string(k), i = std::to_string(k);
                        r += (variants ? "" : "vec3 ") + t + " = " + tap(k, variant) + ".xyz * 2.0 - 1.0; ";
                        if (level)   // the slice's mean: an lod past the last level reads the last one
                            r += t + ".xy -= textureLod(" + sampler + ", vec3(" + g + "t" + i + ", "
                               + (variant ? "float(" + v + "_s" + i + ")" : v + "_l") + "), 32.0).xy * 2.0 - 1.0; ";
                        r += t
                           + ".xy = transpose(" + g + "r" + std::to_string(k) + ") * " + t + ".xy; ";
                    }
                    return r;
                };
                if (variants)
                    decl += "vec3 " + v + "_0, " + v + "_1, " + v + "_2; if (" + v + "_V == 1) { " + reads(false)
                          + "} else { " + sliceDecl + reads(true) + "} ";
                else
                    decl += reads(false);
                decl += "vec3 " + v + "_t = " + g + "w.x * " + v + "_0 + " + g + "w.y * " + v + "_1 + "
                      + g + "w.z * " + v + "_2; " + v + "_t.xy *= " + fmtF(strength) + ";";
                if (guarded)
                {
                    c.usesNormalPerturbD = true;
                    decl += " vec3 " + v + " = hePerturbNormalD(normalize(vNormal), normalize(" + v + "_t), "
                          + v + "_dp1, " + v + "_dp2, " + g + "dx, " + g + "dy);";
                }
                else
                    decl += " vec3 " + v + " = hePerturbNormal(normalize(vNormal), normalize(" + v
                          + "_t), vWorldLo, " + uv + ");";
            }
            break;
        }
        case MatNodeType::BombCells:
        {
            // The same hex grid as the texture nodes, but the three taps come out as
            // numbers: weights plus three random numbers per hex. Blend is a PIN (a
            // material parameter can tune it); the seed is baked like the nodes' above.
            const Parts uvIn = uvParts(c, sc, n, 0);
            const std::string cell = inputExpr(c, sc, n, 1, F::Float);
            const std::string sharp = inputExpr(c, sc, n, 2, F::Float);
            const long seedI = std::lround(std::clamp(n.p[0], -2.0e9f, 2.0e9f));
            const std::string seed = std::to_string(static_cast<uint32_t>(seedI)) + "u";
            c.usesBombCells = true;
            // A position in two parts: the hexes its large part covers go to the hash, as in bombGrid.
            const bool split = !uvIn.org.empty();
            const std::string uv = split ? v + "u" : uvIn.lo;
            decl = (split ? "ivec2 " + v + "k; vec2 " + v + "q; vec2 " + v + "u = " + uvIn.lo + " + heBombOrg("
                            + uvIn.org + ", " + cell + ", " + v + "k, " + v + "q); " : std::string())
                 + "vec3 " + v + "w, " + v + "a, " + v + "b, " + v + "c; heBombCells(" + uv + ", " + cell
                 + ", " + sharp + ", " + seed + ", " + v + "w, " + v + "a, " + v + "b, " + v + "c, "
                 + (split ? v + "k" : std::string("ivec2(0)")) + ");";
            pinExpr = { v + "w", v + "a", v + "b", v + "c" };
            break;
        }
        default: return false;
    }
    return true;
}

// Landscape layer blend.
HE_MG_NOINLINE bool emitLayerBlendNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                       std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::LandscapeLayerBlend:
        {
            // One input per named layer, weighted by the landscape's painted
            // weightmap: channel k = layer k. Sampled at the RAW vUV, which spans
            // the whole terrain — per-layer detail tiling belongs on each layer's
            // own UV node, not here, or the weights would tile with the detail.
            //
            // The weights are normalised, so a half-painted texel does not darken.
            // An UNPAINTED terrain binds the 1x1 (1,0,0,0) default weightmap, which
            // resolves to layer 0 at full strength rather than to black or to the
            // average of every layer.
            const std::vector<std::string> names = matLandscapeLayerNames(n.s);
            c.usesLandscapeWeights = true;
            if (c.layerNames.empty()) c.layerNames = names;

            // Layers 0..3 are the weightmap's first RGBA page, 4..7 its second, 8..11 its third.
            static const char* kChan[kMatMaxLandscapeLayers] =
                { "_w.x",  "_w.y",  "_w.z",  "_w.w",  "_w2.x", "_w2.y", "_w2.z", "_w2.w",
                  "_w3.x", "_w3.y", "_w3.z", "_w3.w" };
            std::string sum, wsum;
            for (size_t i = 0; i < names.size(); ++i)
            {
                const std::string w = v + kChan[i];
                sum  += (i ? " + " : "") + inputExpr(c, sc, n, (int)i, F::Vec3) + " * " + w;
                wsum += (i ? " + " : "") + w;
            }
            // A texel whose weights sum to nothing falls back to LAYER 0 rather
            // than to black. That is the same answer the 1x1 (1,0,0,0) default
            // weightmap gives an unpainted terrain, and it is what keeps a
            // painted landscape readable when a layer is REMOVED from the
            // material: everything painted with the dropped layer used to divide
            // its zero sum by the 1e-4 floor and come out as a black hole.
            const std::string layer0 = names.empty()
                ? std::string("vec3(0.0)") : inputExpr(c, sc, n, 0, F::Vec3);
            // Up to three weightmap shapes share the one binding (TerrainPaint::
            // buildWeightTexture): a square map = layers 0..3 only, exactly
            // what every landscape had before there were eight layers, sampled
            // exactly as before; a 2:1 map = layers 0..3 in the left half and
            // 4..7 in the right; a 3:1 map = the same in thirds, 8..11 in the
            // last. Told apart by the texture's own size (the page count N is
            // width / height), so the MATERIAL needs to know nothing about the
            // terrain it lands on and no backend needs a second sampler, binding
            // or uniform. Every blend is page-aware, also one with four layers
            // or fewer: on a 2:1 or 3:1 map the plain full-width sample would
            // smear the pages together, and a blend of eight layers must not
            // read a 3:1 map as two halves.
            //
            // With N = 2 every divide below is by a power of two, i.e. exactly
            // the multiplies by 0.5 and the + 0.5 the two-page read always made.
            //
            // In the paged case each page is read at mip 0 with U clamped half a
            // texel inside it: bilinear filtering at a page's edge (and any
            // runtime mip of the atlas — GL and Metal build one) would bleed
            // the other pages' weights in. All samples are taken up front and
            // only SELECTED by the size test, so no implicit-derivative sample
            // sits in control flow.
            const bool page2 = names.size() > 4;
            const bool page3 = names.size() > 8;
            const std::string ts = v + "_ts", wu = v + "_wu", wsz = v + "_wsz", wuv = v + "_wuv", np = v + "_np";
            // The weights are read through a SMOOTHED coordinate: the fractional texel
            // position goes through smoothstep before the bilinear fetch, so the weight
            // field is C1 across texel borders instead of piecewise linear. Plain
            // bilinear over a coarse map turns a round brush stamp into a polygon —
            // the diamond/octagon edge of a painted patch — and the creases of the
            // linear ramps show as straight facets. At the texel centres and at 0.5 the
            // result equals the plain fetch; only the shape between them changes. The
            // coordinate is clamped to the page's texel centres, which is what the
            // clamp sampler did to the plain uv anyway.
            // One declaration line, in dependency order: the size probe and page test
            // first, then the smoothed coordinate, then BOTH page fetches (so the
            // implicit-derivative one stays outside any branch), then the sum. The
            // statements are not reordered or split for readability: the emitted text
            // is baked into the shipped .hasset files and keys the pipeline caches.
            decl = "vec2 " + ts + " = vec2(textureSize(heLandscapeWeights, 0));"
                 + " float " + np + " = max(floor(" + ts + ".x / max(" + ts + ".y, 1.0) + 0.5), 1.0);"
                 + " bool " + v + "_p2 = " + np + " > 1.5;"
                 + " vec2 " + wsz + " = vec2(" + ts + ".x / " + np + ", " + ts + ".y);"
                 + " vec2 " + v + "_wt = vUV * " + wsz + " - 0.5;"
                 + " vec2 " + v + "_wi = floor(" + v + "_wt);"
                 + " vec2 " + v + "_wq = " + v + "_wt - " + v + "_wi;"
                 + " vec2 " + wuv + " = clamp((" + v + "_wi + 0.5 + " + v + "_wq * " + v + "_wq * (3.0 - 2.0 * " + v + "_wq)) / " + wsz
                 + ", 0.5 / " + wsz + ", 1.0 - 0.5 / " + wsz + ");"
                 + " float " + wu + " = clamp(" + wuv + ".x / " + np + ", 0.5 / " + ts + ".x, 1.0 / " + np + " - 0.5 / " + ts + ".x);"
                 + " vec4 " + v + "_wf = texture(heLandscapeWeights, " + wuv + ");"
                 + " vec4 " + v + "_wl = textureLod(heLandscapeWeights, vec2(" + wu + ", " + wuv + ".y), 0.0);"
                 + " vec4 " + v + "_w = " + v + "_p2 ? " + v + "_wl : " + v + "_wf;";
            if (page2)
                decl += " vec4 " + v + "_wr = textureLod(heLandscapeWeights, vec2(" + wu + " + 1.0 / " + np + ", " + wuv + ".y), 0.0);"
                      + " vec4 " + v + "_w2 = " + v + "_p2 ? " + v + "_wr : vec4(0.0);";
            if (page3)
                decl += " vec4 " + v + "_wr3 = textureLod(heLandscapeWeights, vec2(" + wu + " + 2.0 / " + np + ", " + wuv + ".y), 0.0);"
                      + " vec4 " + v + "_w3 = " + np + " > 2.5 ? " + v + "_wr3 : vec4(0.0);";
            decl += " float " + v + "_s = " + wsum + ";"
                 + " vec3 " + v + " = " + v + "_s > 1e-4 ? (" + sum + ") / " + v + "_s : "
                 + layer0 + ";";
            break;
        }
        case MatNodeType::RvtSample:
        {
            if (dsStage(sc)) // heRvtSample needs derivatives and its bindings are not declared here: "nothing to show"
            {
                // The same values heRvtSample starts from (RvtLookup.h), valid = 0.
                decl = "vec3 " + v + "_b = vec3(0.5); vec3 " + v + "_n = vec3(0.0, 1.0, 0.0); float " + v + "_ao = 1.0; float " + v
                     + "_r = 0.8; float " + v + "_ok = 0.0; vec3 " + v + " = " + v + "_b; // RVT Sample: fragment stage only";
                pinExpr = { v + "_b", v + "_n", v + "_ao", v + "_r", v + "_ok" };
                break;
            }
            c.usesRvt = true;
            const std::string va = inputExpr(c, sc, n, 0, F::Vec4), vb = inputExpr(c, sc, n, 1, F::Vec4);
            decl = "vec3 " + v + "_b; vec3 " + v + "_n; float " + v + "_ao; float " + v + "_r; float " + v + "_ok; "
                 + "heRvtSample(vWorldPos.xz, " + va + ", " + vb + ", " + v + "_b, " + v + "_n, " + v + "_ao, " + v + "_r, " + v + "_ok); "
                 + "vec3 " + v + " = " + v + "_b;";
            pinExpr = { v + "_b", v + "_n", v + "_ao", v + "_r", v + "_ok" };
            break;
        }
        case MatNodeType::RvtWrite:
            // A sink: the page shaders are cut from the pins that feed it (RvtSplit.h), the live
            // shader never evaluates it. Reached only through a function graph or a stray link.
            decl = "float " + v + " = 0.0;";
            break;
        case MatNodeType::RvtRead:
        {
            // The same lookup as RvtSample. Its two volume vectors are parameters the engine fills,
            // named after the RVT so two Read nodes of one RVT share the slots.
            c.usesRvt = true;
            MatGraphNode pa; pa.id = n.id; pa.s = matRvtVolumeParamName(n.s, 'A');
            MatGraphNode pb; pb.id = n.id; pb.s = matRvtVolumeParamName(n.s, 'B');
            pa.group = pb.group = "RVT";
            const int sa = paramSlot(c, pa, MatParamKind::Vec4), sb = paramSlot(c, pb, MatParamKind::Vec4);
            const std::string va = sa < 0 ? std::string("vec4(0.0)") : "heParams.v[" + std::to_string(sa) + "]";
            const std::string vb = sb < 0 ? std::string("vec4(0.0)") : "heParams.v[" + std::to_string(sb) + "]";
            decl = "vec3 " + v + "_b; vec3 " + v + "_n; float " + v + "_ao; float " + v + "_r; float " + v + "_ok; "
                 + "heRvtSample(vWorldPos.xz, " + va + ", " + vb + ", " + v + "_b, " + v + "_n, " + v + "_ao, " + v + "_r, " + v + "_ok); "
                 + "vec3 " + v + " = " + v + "_b;";
            pinExpr = { v + "_b", v + "_n", v + "_r", v + "_ao", v + "_ok" };
            break;
        }
        case MatNodeType::LandscapeGroupPick:
        {
            c.usesLandscapeWeights = true;
            // The third page of the weightmap, read the way the layer blend reads its pages
            // (same smoothed coordinate, mip 0, clamped half a texel inside the page). A map
            // without a third page (the 1x1 default, 1:1 or 2:1) means group 0 alone.
            const std::string ts = v + "_ts", np = v + "_np", wsz = v + "_wsz", wuv = v + "_wuv", wu = v + "_wu",
                              sh = v + "_sh", ia = v + "_ia", sa = v + "_sa", ib = v + "_ib", sb = v + "_sb",
                              rest = v + "_r", ix = v + "_ix";
            decl = "vec2 " + ts + " = vec2(textureSize(heLandscapeWeights, 0));"
                 + " float " + np + " = max(floor(" + ts + ".x / max(" + ts + ".y, 1.0) + 0.5), 1.0);"
                 + " vec2 " + wsz + " = vec2(" + ts + ".x / " + np + ", " + ts + ".y);"
                 + " vec2 " + v + "_wt = vUV * " + wsz + " - 0.5;"
                 + " vec2 " + v + "_wi = floor(" + v + "_wt);"
                 + " vec2 " + v + "_wq = " + v + "_wt - " + v + "_wi;"
                 + " vec2 " + wuv + " = clamp((" + v + "_wi + 0.5 + " + v + "_wq * " + v + "_wq * (3.0 - 2.0 * " + v + "_wq)) / " + wsz
                 + ", 0.5 / " + wsz + ", 1.0 - 0.5 / " + wsz + ");"
                 + " float " + wu + " = clamp(" + wuv + ".x / " + np + ", 0.5 / " + ts + ".x, 1.0 / " + np + " - 0.5 / " + ts + ".x);"
                 + " vec4 " + sh + " = " + np + " > 2.5 ? textureLod(heLandscapeWeights, vec2(" + wu + " + 2.0 / " + np + ", " + wuv
                 + ".y), 0.0) : vec4(1.0, 0.0, 0.0, 0.0);"
                 + " vec4 " + ix + " = vec4(0.0, 1.0, 2.0, 3.0);"
                 + " float " + ia + " = 0.0; float " + sa + " = " + sh + ".x;"
                 + " float " + v + "_c1 = float(" + sh + ".y > " + sa + "); " + ia + " = mix(" + ia + ", 1.0, " + v + "_c1); " + sa + " = max(" + sa + ", " + sh + ".y);"
                 + " float " + v + "_c2 = float(" + sh + ".z > " + sa + "); " + ia + " = mix(" + ia + ", 2.0, " + v + "_c2); " + sa + " = max(" + sa + ", " + sh + ".z);"
                 + " float " + v + "_c3 = float(" + sh + ".w > " + sa + "); " + ia + " = mix(" + ia + ", 3.0, " + v + "_c3); " + sa + " = max(" + sa + ", " + sh + ".w);"
                 + " vec4 " + rest + " = " + sh + " * (vec4(1.0) - step(abs(" + ix + " - vec4(" + ia + ")), vec4(0.5)));"
                 + " float " + ib + " = 0.0; float " + sb + " = " + rest + ".x;"
                 + " float " + v + "_d1 = float(" + rest + ".y > " + sb + "); " + ib + " = mix(" + ib + ", 1.0, " + v + "_d1); " + sb + " = max(" + sb + ", " + rest + ".y);"
                 + " float " + v + "_d2 = float(" + rest + ".z > " + sb + "); " + ib + " = mix(" + ib + ", 2.0, " + v + "_d2); " + sb + " = max(" + sb + ", " + rest + ".z);"
                 + " float " + v + "_d3 = float(" + rest + ".w > " + sb + "); " + ib + " = mix(" + ib + ", 3.0, " + v + "_d3); " + sb + " = max(" + sb + ", " + rest + ".w);"
                 + " bool " + v + "_none = " + sa + " + " + sb + " < 1e-5;"
                 + " vec3 " + v + " = vec3(" + v + "_none ? 0.0 : " + ia + ", " + ib + ", " + v + "_none ? 1.0 : " + sa + " / (" + sa + " + " + sb + "));";
            pinExpr = { v + ".x", v + ".y", v + ".z" };
            break;
        }
        default: return false;
    }
    return true;
}

// Inputs 0 and 1 of a two-operand Vec3 node. Pin 1 is emitted FIRST: the emission
// order is the order of the statements and of the variable numbering (see the note
// in emitMathNode), and the shipped .hasset files were baked that way.
struct Vec3Operands { std::string a, b; };
Vec3Operands vec3Operands(EmitCtx& c, const Scope& sc, const MatGraphNode& n)
{
    Vec3Operands ops;
    ops.b = inputExpr(c, sc, n, 1, F::Vec3);
    ops.a = inputExpr(c, sc, n, 0, F::Vec3);
    return ops;
}

// Arithmetic.
HE_MG_NOINLINE bool emitMathNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                 std::string& decl, std::vector<std::string>& pinExpr)
{
    (void)pinExpr;
    switch (n.type)
    {
        // A node with several inputs emits the nodes behind them as a side effect of
        // inputExpr, so the ORDER of the calls is the order of the statements (and of
        // the numbering and the parameter slots). Operands of one expression are
        // unsequenced: MSVC and GCC run the last operand first, Clang the first. The
        // locals below fix it to last-textual-first — the order the shipped
        // .hasset files were baked in — so the shader no longer depends on the compiler.
        // Add, Subtract, and Multiply / Divide by a plain number move a position along: its two parts
        // (EmitCtx::outOrg) go through separately. Anything else below reads the sum.
        case MatNodeType::Add:
        {
            const Parts b = inputParts(c, sc, n, 1, F::Vec3), a = inputParts(c, sc, n, 0, F::Vec3);
            decl = "vec3 " + v + " = " + a.lo + " + " + b.lo + ";";
            if (!a.org.empty() && !b.org.empty()) c.orgOut = { "(" + a.org + " + " + b.org + ")" };
            else if (!a.org.empty() || !b.org.empty()) c.orgOut = { a.org.empty() ? b.org : a.org };
            break;
        }
        case MatNodeType::Multiply:
        {
            const Parts b = inputParts(c, sc, n, 1, F::Vec3), a = inputParts(c, sc, n, 0, F::Vec3);
            if (a.org.empty() != b.org.empty())
            {
                decl = "vec3 " + v + " = " + a.lo + " * " + b.lo + ";";
                c.orgOut = { a.org.empty() ? "(" + a.lo + " * " + b.org + ")" : "(" + a.org + " * " + b.lo + ")" };
                break;
            }
            const std::string bs = b.org.empty() ? b.lo : "(" + b.lo + " + " + b.org + ")";
            const std::string as = a.org.empty() ? a.lo : "(" + a.lo + " + " + a.org + ")";
            decl = "vec3 " + v + " = " + as + " * " + bs + ";"; break;
        }
        case MatNodeType::Lerp:
        {
            const std::string t = inputExpr(c, sc, n, 2, F::Float), b = inputExpr(c, sc, n, 1, F::Vec3),
                              a = inputExpr(c, sc, n, 0, F::Vec3);
            decl = "vec3 " + v + " = mix(" + a + ", " + b + ", " + t + ");"; break;
        }
        case MatNodeType::OneMinus:
            decl = "vec3 " + v + " = vec3(1.0) - " + inputExpr(c, sc, n, 0, F::Vec3) + ";"; break;
        case MatNodeType::Power:
        {
            const std::string e = inputExpr(c, sc, n, 1, F::Float), b = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = pow(max(" + b + ", 0.0), " + e + ");"; break;
        }
        case MatNodeType::Saturate:
            decl = "vec3 " + v + " = clamp(" + inputExpr(c, sc, n, 0, F::Vec3) + ", 0.0, 1.0);"; break;
        case MatNodeType::DotProduct:
        {
            const auto [a, b] = vec3Operands(c, sc, n);
            decl = "float " + v + " = dot(" + a + ", " + b + ");"; break;
        }
        case MatNodeType::Sine:
        {
            // A position in two parts: whole periods of the large part do not change a sine, so only its rest is
            // added to the small part, which keeps its bits. Without a large part the text is what it always was.
            // shortcut: the large part is one float, exact to 2^-24 of it; a wave of 20 radians a metre 45 km out
            // sits up to 0.06 radians off (the same for every pixel). Carry the large part split if that ever shows.
            const Parts x = inputParts(c, sc, n, 0, F::Float);
            decl = x.org.empty() ? "float " + v + " = sin(" + x.lo + ");"
                                 : "float " + v + " = sin(" + x.lo + " + mod(" + x.org + ", 6.283185307));";
            break;
        }
        case MatNodeType::Combine3:
        {
            const Parts z = inputParts(c, sc, n, 2, F::Float), y = inputParts(c, sc, n, 1, F::Float),
                        x = inputParts(c, sc, n, 0, F::Float);
            decl = "vec3 " + v + " = vec3(" + x.lo + ", " + y.lo + ", " + z.lo + ");";
            if (!x.org.empty() || !y.org.empty() || !z.org.empty())
            {
                const auto o = [](const Parts& p) { return p.org.empty() ? std::string("0.0") : p.org; };
                c.orgOut = { "vec3(" + o(x) + ", " + o(y) + ", " + o(z) + ")" };
            }
            break;
        }
        case MatNodeType::Subtract:
        {
            const Parts b = inputParts(c, sc, n, 1, F::Vec3), a = inputParts(c, sc, n, 0, F::Vec3);
            decl = "vec3 " + v + " = " + a.lo + " - " + b.lo + ";";
            if (!a.org.empty() && !b.org.empty()) c.orgOut = { "(" + a.org + " - " + b.org + ")" };
            else if (!a.org.empty()) c.orgOut = { a.org };
            else if (!b.org.empty()) c.orgOut = { "(-" + b.org + ")" };
            break;
        }
        case MatNodeType::Divide:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Vec3);
            const Parts a = inputParts(c, sc, n, 0, F::Vec3);
            decl = "vec3 " + v + " = " + a.lo + " / max(" + b + ", vec3(1e-5));";
            if (!a.org.empty()) c.orgOut = { "(" + a.org + " / max(" + b + ", vec3(1e-5)))" };
            break;
        }
        case MatNodeType::Absolute:
            decl = "vec3 " + v + " = abs(" + inputExpr(c, sc, n, 0, F::Vec3) + ");"; break;
        case MatNodeType::Fract:
        {
            // A position in two parts: the large part's whole numbers fall away, see preciseUv.
            const Parts x = inputParts(c, sc, n, 0, F::Vec3);
            decl = x.org.empty() ? "vec3 " + v + " = fract(" + x.lo + ");"
                                 : "vec3 " + v + " = fract(" + x.lo + " + fract(" + x.org + "));";
            break;
        }
        case MatNodeType::Ddx:
            decl = dsStage(sc) ? "vec3 " + v + " = vec3(0.0);"
                               : "vec3 " + v + " = dFdx(" + inputExpr(c, sc, n, 0, F::Vec3) + ");"; break;
        case MatNodeType::Ddy:
            decl = dsStage(sc) ? "vec3 " + v + " = vec3(0.0);"
                               : "vec3 " + v + " = dFdy(" + inputExpr(c, sc, n, 0, F::Vec3) + ");"; break;
        // The generated surfaces' data (see the enum). One decode each, here and nowhere else; the
        // constants are the ones the meshes are written with (Physics/WaterWaves.h, ParticleGraph.h).
        case MatNodeType::WaterSurfaceData:
        {
            // Shore e from the normal's tilt: |n.xz| / n.y / gain (the magnitude, so a landscape turned about Y
            // keeps it); the slope as the stream sheet's UV carries it.
            const std::string nn = v + "_n";
            decl = "vec3 " + nn + " = normalize(vNormal);\n"
                   "    float " + v + " = clamp(length(" + nn + ".xz) / max(" + nn + ".y, 1e-4) / "
                   + fmtF(HE::water::kShoreNormalGain) + ", 0.0, 1.0);";
            pinExpr = { v, "((1.0 - " + v + ") * " + fmtF(HE::water::kShoreFadeDepth) + ")", "vUV" };
            break;
        }
        case MatNodeType::ParticleData:
        {
            // floor(uv.y) / levels = alpha, floor(uv.x) / levels = seed, fract(uv) = the quad.
            const std::string q = v + "_q";
            decl = "vec2 " + q + " = fract(vUV);\n"
                   "    vec2 " + v + " = (vUV - " + q + ") / " + fmtF(HE::kParticleBandLevels) + ";";
            pinExpr = { q, v + ".y", v + ".x" };
            break;
        }
        case MatNodeType::FoamBandData:
        {
            // fract(u) = ring, floor(u) / levels = strength, 2 v - 1 = facing, the normal's lean / gain = flow.
            const std::string nn = v + "_n", r = v + "_r";
            decl = "vec3 " + nn + " = normalize(vNormal);\n"
                   "    float " + r + " = fract(vUV.x);\n"
                   "    vec2 " + v + " = " + nn + ".xz / max(" + nn + ".y, 1e-4) / "
                   + fmtF(HE::water::kObstacleFoamFlowGain) + ";";
            pinExpr = { r, "((vUV.x - " + r + ") / " + fmtF(HE::water::kObstacleFoamLevels) + ")",
                        "(vUV.y * 2.0 - 1.0)", v };
            break;
        }
        case MatNodeType::Smoothstep:
        {
            const std::string x = inputExpr(c, sc, n, 2, F::Float), e1 = inputExpr(c, sc, n, 1, F::Float),
                              e0 = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = smoothstep(" + e0 + ", " + e1 + ", " + x + ");"; break;
        }
        case MatNodeType::Step:
        {
            const std::string x = inputExpr(c, sc, n, 1, F::Float), e = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = step(" + e + ", " + x + ");"; break;
        }
        case MatNodeType::Normalize3:
            decl = "vec3 " + v + " = normalize(" + inputExpr(c, sc, n, 0, F::Vec3) + ");"; break;
        default: return false;
    }
    return true;
}

// Logic and vector packing.
HE_MG_NOINLINE bool emitLogicNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                  std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        // ── v3 ──
        // Split and Combine hand a position's two parts on (EmitCtx::outOrg).
        case MatNodeType::SplitRGBA:
        {
            const Parts in = inputParts(c, sc, n, 0, F::Vec4);
            decl = "vec4 " + v + " = " + in.lo + ";";
            pinExpr = { v + ".x", v + ".y", v + ".z", v + ".w" };
            if (!in.org.empty())
                c.orgOut = { in.org + ".x", in.org + ".y", in.org + ".z", in.org + ".w" };
            break;
        }
        // Sequenced last-textual-first, see emitMathNode.
        case MatNodeType::CombineRGBA:
        {
            const Parts w = inputParts(c, sc, n, 3, F::Float), z = inputParts(c, sc, n, 2, F::Float),
                        y = inputParts(c, sc, n, 1, F::Float), x = inputParts(c, sc, n, 0, F::Float);
            decl = "vec4 " + v + " = vec4(" + x.lo + ", " + y.lo + ", " + z.lo + ", " + w.lo + ");";
            if (!x.org.empty() || !y.org.empty() || !z.org.empty() || !w.org.empty())
            {
                const auto o = [](const Parts& p) { return p.org.empty() ? std::string("0.0") : p.org; };
                c.orgOut = { "vec4(" + o(x) + ", " + o(y) + ", " + o(z) + ", " + o(w) + ")" };
            }
            break;
        }
        case MatNodeType::If:
        {
            // The text names pin 2, 1, 0 in that order, so last-first is pin 0, 1, 2.
            const std::string cond = inputExpr(c, sc, n, 0, F::Float);
            // Branching: the condition is known before either side is emitted, so the
            // sides' guarded nodes land in its block (placeDecl).
            if (const std::string ck = branchCondKey(c, sc, n); !ck.empty())
            {
                if (refsPending(c.pendingVars, cond)) flushGuards(c);
                c.condExprs.emplace(ck, cond);
                const std::string yes = inputExpr(c, sc, n, 1, F::Vec3), no = inputExpr(c, sc, n, 2, F::Vec3);
                if (refsPending(c.pendingVars, yes) || refsPending(c.pendingVars, no)) flushGuards(c);
                EmitCtx::GuardBlock& b = guardBlock(c, ck, c.condExprs[ck]);
                b.hoist += "    vec3 " + v + " = vec3(0.0);\n";
                b.yes   += "        " + v + " = " + yes + ";\n";
                b.no    += "        " + v + " = " + no + ";\n";
                c.pendingVars.insert(v);
                break;
            }
            const std::string yes = inputExpr(c, sc, n, 1, F::Vec3), no = inputExpr(c, sc, n, 2, F::Vec3);
            decl = "vec3 " + v + " = mix(" + no + ", " + yes + ", step(0.5, " + cond + "));"; break;
        }
        case MatNodeType::Greater:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " > " + b + ");"; break;
        }
        case MatNodeType::Less:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " < " + b + ");"; break;
        }
        case MatNodeType::GreaterEqual:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " >= " + b + ");"; break;
        }
        case MatNodeType::LessEqual:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " <= " + b + ");"; break;
        }
        case MatNodeType::Equal:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(abs(" + a + " - " + b + ") < 1e-4);"; break;
        }
        case MatNodeType::NotEqual:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(abs(" + a + " - " + b + ") >= 1e-4);"; break;
        }
        case MatNodeType::And:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " > 0.5 && " + b + " > 0.5);"; break;
        }
        case MatNodeType::Or:
        {
            const std::string b = inputExpr(c, sc, n, 1, F::Float), a = inputExpr(c, sc, n, 0, F::Float);
            decl = "float " + v + " = float(" + a + " > 0.5 || " + b + " > 0.5);"; break;
        }
        case MatNodeType::Not:
            decl = "float " + v + " = float(" + inputExpr(c, sc, n, 0, F::Float) + " <= 0.5);"; break;
        default: return false;
    }
    return true;
}

// The coordinate of an integer-hash noise, "vec2 <v>_p = ...; ", and in `cell` the whole cells to add to its
// lattice index. A position in two parts gives the large part's whole cells to the hash and only its fraction to
// the coordinate, so the lattice is where it is in the world and the coordinate keeps its bits.
// shortcut: the large part times the frequency is one float product, exact to 2^-24 of it; a noise of 20 cells a
// metre 45 km out lands 0.06 cells off (the same for every pixel). Split the product if that ever shows.
std::string latticeCoord(const std::string& v, const Parts& uv, const std::string& freq, std::string& cell)
{
    if (uv.org.empty())
    {
        cell = "ivec2(0)";
        return "vec2 " + v + "_p = " + uv.lo + " * " + freq + "; ";
    }
    cell = "ivec2(" + v + "_k)";
    return "vec2 " + v + "_o = " + uv.org + " * " + freq + "; vec2 " + v + "_k = floor(" + v + "_o); vec2 " + v
         + "_p = " + uv.lo + " * " + freq + " + (" + v + "_o - " + v + "_k); ";
}

// For a guarded node (computeBranchGuards) the mark that lets placeDecl move a declaration of several statements
// into the branch whole; nothing otherwise. Without it a noise under an If ran for every pixel, ahead of the branch.
std::string guardedWhole(const EmitCtx& c, const Scope& sc, const MatGraphNode& n)
{
    return sc.key.empty() && c.guardOf.count(n.id) ? std::string(1, kBranchSplit) : std::string();
}

// Uv animation and procedural patterns.
HE_MG_NOINLINE bool emitPatternNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                    std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::FbmGrad:
        {
            c.usesNoiseI = c.usesNoiseIGrad = true;
            const std::string freq = inputExpr(c, sc, n, 1, F::Float);
            const Parts uv = uvParts(c, sc, n, 0);
            if (uv.org.empty())
                decl = "vec3 " + v + " = heFbmIGrad(" + uv.lo + " * " + freq + ", ivec2(0));";
            else
            {
                std::string cell;
                decl = guardedWhole(c, sc, n) + latticeCoord(v, uv, freq, cell) + "vec3 " + v + " = heFbmIGrad(" + v + "_p, " + cell + ");";
            }
            pinExpr = { v + ".x", v + ".y", v + ".z" };
            break;
        }
        case MatNodeType::Panner:
        {
            const std::string sy = inputExpr(c, sc, n, 2, F::Float), sx = inputExpr(c, sc, n, 1, F::Float);
            const Parts uv = inputParts(c, sc, n, 0, F::Vec2);
            decl = "vec2 " + v + " = " + uv.lo + " + vec2(" + sx + ", " + sy + ") * heLight.sunDir.w;";
            if (!uv.org.empty()) c.orgOut = { uv.org };
            break;
        }
        case MatNodeType::ValueNoise:
        {
            c.usesNoise = true;
            const std::string freq = inputExpr(c, sc, n, 1, F::Float), uv = uvInput(c, sc, n, 0);
            decl = "float " + v + " = heValueNoise(" + uv + " * " + freq + ");"; break;
        }
        case MatNodeType::Fbm:
        {
            // p[0] = 1 → the integer-hash fbm (see heFbmI); 0 keeps the old text.
            const bool robust = n.p[0] > 0.5f;
            (robust ? c.usesNoiseI : c.usesNoise) = true;
            const std::string freq = inputExpr(c, sc, n, 1, F::Float);
            if (!robust) { decl = "float " + v + " = heFbm(" + uvInput(c, sc, n, 0) + " * " + freq + ");"; break; }
            // The footprint of one pixel in noise cells, along its SHORT side: an octave finer than that is
            // a different random value per pixel (a thresholded field, the auto landscape's puddles, drew as
            // grain from a distance). The short side, so ground seen at a flat angle keeps its streaks.
            // No pixel in the vertex and domain stages: unfiltered there.
            const std::string p = v + "_p";
            std::string cell;
            decl = guardedWhole(c, sc, n) + latticeCoord(v, uvParts(c, sc, n, 0), freq, cell) + "float " + v + " = heFbmI(" + p + ", " + cell + ", "
                 + (noPixelStage(sc) ? std::string("0.0") : "min(length(dFdx(" + p + ")), length(dFdy(" + p + ")))") + ");";
            break;
        }
        case MatNodeType::Checker:
        {
            const Parts uvp = uvParts(c, sc, n, 0);
            const std::string sc2 = inputExpr(c, sc, n, 1, F::Float);
            if (uvp.org.empty())
            {
                const std::string& uv = uvp.lo;
                decl = "float " + v + " = mod(floor(" + uv + ".x * " + sc2 + ") + floor("
                     + uv + ".y * " + sc2 + "), 2.0);"; break;
            }
            // A position in two parts: the large part's whole squares are counted on their own and only its
            // fraction of a square is added to the small part, which keeps its bits. One statement on purpose:
            // several would need guardedWhole to stay inside an If (the n499 bug of f826141ea).
            // shortcut: the large part times the scale is one float product, see latticeCoord.
            const std::string o = "(" + uvp.org + " * " + sc2 + ")";   // the large part in squares
            decl = "float " + v + " = mod(floor(" + uvp.lo + ".x * " + sc2 + " + fract(" + o + ".x)) + floor("
                 + uvp.lo + ".y * " + sc2 + " + fract(" + o + ".y)) + floor(" + o + ".x) + floor(" + o + ".y), 2.0);";
            break;
        }
        default: return false;
    }
    return true;
}

// Switches, reroutes and function inlining.
HE_MG_NOINLINE bool emitFlowNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                 std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::StaticSwitch:
        {
            // COMPILE-TIME branch: resolve the value now (override map beats the node
            // default; the FIRST resolution wins for repeated names so one switch can
            // gate several spots consistently), then emit ONLY the taken input. The
            // untaken branch is never visited — dead nodes cost nothing in the shader.
            const std::string swName = n.s.empty() ? ("switch_" + std::to_string(n.id)) : n.s;
            bool on = n.p[0] > 0.5f;
            if (c.switchOv)
                if (auto it = c.switchOv->find(swName); it != c.switchOv->end()) on = it->second;
            bool seen = false;
            for (const auto& sw : c.switches)
                if (sw.first == swName) { on = sw.second; seen = true; break; }
            if (!seen) c.switches.push_back({ swName, on });
            // (A switch, a reroute and a function's pins hand a position's two parts on, EmitCtx::outOrg.)
            const Parts in = inputParts(c, sc, n, on ? 0 : 1, F::Vec3);
            decl = "vec3 " + v + " = " + in.lo + ";";
            if (!in.org.empty()) c.orgOut = { in.org };
            break;
        }
        case MatNodeType::Reroute:
        {
            // Editor-only routing pin: emit a plain pass-through so downstream coercion
            // sees exactly what was fed in (memoized like any node, so no duplication).
            const Parts in = inputParts(c, sc, n, 0, F::Vec4);
            decl = "vec4 " + v + " = " + in.lo + ";";
            if (!in.org.empty()) c.orgOut = { in.org };
            break;
        }
        case MatNodeType::FnInput:
        {
            // Inside a function scope: resolve to the matching call-node input in the
            // parent scope. At root (editing a function standalone) → typed default.
            const MatPinType t = pinTypeFromParam(n.p[0]);
            if (sc.parent && sc.callNode)
            {
                const std::vector<const MatGraphNode*> ins =
                    fnInterfaceNodes(*sc.g, MatNodeType::FnInput);
                int idx = 0;
                for (size_t i = 0; i < ins.size(); ++i) if (ins[i]->id == n.id) idx = (int)i;
                const Parts src = inputParts(c, *sc.parent, *sc.callNode, idx, t);
                decl = std::string(typeName(t)) + " " + v + " = " + src.lo + ";";
                if (!src.org.empty()) c.orgOut = { src.org };
            }
            else
                decl = std::string(typeName(t)) + " " + v + " = " + std::string(typeName(t)) + "(0.5);";
            break;
        }
        case MatNodeType::FnOutput:
        {
            const MatPinType t = pinTypeFromParam(n.p[0]);
            const Parts in = inputParts(c, sc, n, 0, t);
            decl = std::string(typeName(t)) + " " + v + " = " + in.lo + ";";
            if (!in.org.empty()) c.orgOut = { in.org };
            break;
        }
        case MatNodeType::FunctionCall:
        {
            // Inline the referenced function graph: pin k = its k-th FnOutput.
            const MaterialGraph* fn = (c.loader && *c.loader) ? (*c.loader)(n.s) : nullptr;
            const bool recursing = std::find(c.fnStack.begin(), c.fnStack.end(), n.s) != c.fnStack.end();
            if (!fn || recursing)
            {
                decl = "vec3 " + v + " = vec3(1.0, 0.0, 1.0); // "
                     + std::string(recursing ? "recursive" : "missing") + " function: " + n.s;
                break;
            }
            const std::vector<const MatGraphNode*> outs =
                fnInterfaceNodes(*fn, MatNodeType::FnOutput);
            if (outs.empty())
            {
                decl = "vec3 " + v + " = vec3(1.0, 0.0, 1.0); // function has no output: " + n.s;
                break;
            }
            c.fnStack.push_back(n.s);
            Scope child;
            child.g = fn;
            child.key = sc.key + "/" + std::to_string(n.id);
            child.parent = &sc;
            child.callNode = &n;
            pinExpr.resize(outs.size());
            std::vector<std::string> orgs(outs.size());
            bool anyOrg = false;
            for (size_t k = 0; k < outs.size(); ++k)
            {
                pinExpr[k] = emitNode(c, child, *outs[k], 0);
                if (const std::string* o = orgOf(c, child, *outs[k], 0)) { orgs[k] = *o; anyOrg = true; }
            }
            if (anyOrg) c.orgOut = std::move(orgs);
            c.fnStack.pop_back();
            decl = ""; // outputs are the inlined FnOutput vars — no own declaration
            break;
        }
        default: return false;
    }
    return true;
}

// Widget shapes.
HE_MG_NOINLINE bool emitUiNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                               std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::RoundedRectSDF:
        {
            c.usesUI = true; c.usesUISdf = true;
            const std::string rad = inputExpr(c, sc, n, 0, F::Float);
            const std::string ins = inputExpr(c, sc, n, 1, F::Float);
            decl = "float " + v + " = heUIBoxSDF((vUV - 0.5) * heUI.rect.xy, "
                   "max(heUI.rect.xy * 0.5 - vec2(" + ins + "), vec2(0.0)), vec4(" + rad + "));";
            // Mask is the same distance turned into coverage over ONE pixel, which
            // is the only reason anyone asks a UI SDF for a number at all.
            pinExpr = { v, "clamp(0.5 - " + v + ", 0.0, 1.0)" };
            break;
        }
        case MatNodeType::Backdrop:
        {
            const std::string rad = inputExpr(c, sc, n, 0, F::Float);
            if (c.uiDomain)
            {
                c.usesUI = true; c.usesBackdrop = true;
                decl = "vec3 " + v + " = heBackdropBlur(" + rad + ");";
            }
            else
                // A mesh has no UI pass under it. Black is the answer that says so;
                // the alternative — declaring a sampler nothing ever binds — is a
                // pipeline that fails validation on a graph the author never
                // intended for a widget.
                decl = "vec3 " + v + " = vec3(0.0) * " + rad + "; // Backdrop: UI domain only";
            break;
        }
        default: return false;
    }
    return true;
}

// Wind sway.
HE_MG_NOINLINE bool emitWindSwayNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                     std::string& decl, std::vector<std::string>& pinExpr)
{
    (void)pinExpr;
    switch (n.type)
    {
        case MatNodeType::WindSway:
        {
            // The WPO body is emitted in scope "vs"; a function called from it
            // inlines as "vs/<id>". Only there is the object-space `pos` of the
            // vertex template in reach.
            const bool vertex = sc.key == "vs" || sc.key.rfind("vs/", 0) == 0;
            // The vertex stage carries its own copy of the noise helpers
            // (kWpoNoise); asking for the fragment's would only add dead text.
            if (!vertex) c.usesNoise = true;
            const std::string amount = inputExpr(c, sc, n, 0, F::Float);
            const std::string freq   = inputExpr(c, sc, n, 1, F::Float);
            const std::string bend   = inputExpr(c, sc, n, 2, F::Float);
            const std::string mask   = inputExpr(c, sc, n, 3, F::Float);
            // Lean: always downwind, breathing between 0.55 and 1 of full so the
            // plant never snaps back upright. Phase from a coarse noise over
            // world XZ, so neighbours do not move in lockstep. Gust: a broader
            // noise field scrolled downwind, faster in stronger wind.
            decl = "vec3 " + v + "_d = vec3(heLight.sunColor.w, 0.0, heLight.ambient.w);"
                 + " float " + v + "_s = heLight.camPos.w;"
                 + " float " + v + "_t = heLight.sunDir.w;"
                 + " float " + v + "_ph = heValueNoise(vWorldPos.xz * 0.35) * 6.2831853;"
                 + " float " + v + "_g = heValueNoise(vWorldPos.xz * 0.08 - " + v + "_d.xz * ("
                 + v + "_t * (0.4 + 0.3 * " + v + "_s)));"
                 + " float " + v + "_b = (0.55 + 0.45 * sin(" + v + "_t * " + freq
                 + " * 6.2831853 + " + v + "_ph)) * (0.35 + 0.65 * " + v + "_g);";
            if (vertex)
                decl += " float " + v + "_hb = " + bend + ";"
                      + " float " + v + "_h = " + v + "_hb > 0.0 ? clamp(pos.y / " + v
                      + "_hb, 0.0, 1.0) : 1.0; " + v + "_h *= " + v + "_h;";
            else
                decl += " float " + v + "_h = 1.0;"; // no object position in the fragment
            decl += " vec3 " + v + " = " + v + "_d * (" + v + "_s * " + amount + " * " + mask
                  + " * " + v + "_b * " + v + "_h);";
            break;
        }
        default: return false;
    }
    return true;
}

// Water rings.
HE_MG_NOINLINE bool emitWaterNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, const std::string& v,
                                  std::string& decl, std::vector<std::string>& pinExpr)
{
    switch (n.type)
    {
        case MatNodeType::WaterRipple:
        {
            // Same stage test as Wind Sway: the WPO body is emitted in scope "vs" (a
            // function it calls inlines as "vs/<id>"). The vertex stage declares no ripple
            // helper and the rings only lean a normal and whiten a crest, so it gets zeros.
            const bool vertex = sc.key == "vs" || sc.key.rfind("vs/", 0) == 0;
            if (vertex)
                decl = "float " + v + "_h = 0.0; vec2 " + v + "_g = vec2(0.0); float " + v + "_f = 0.0;";
            else
            {
                // Unconnected, the point is where the fragment is: the rings live in the world.
                const std::string pos = hasInput(sc, n, 0) ? inputExpr(c, sc, n, 0, F::Vec2)
                                                           : std::string("vWorldPos.xz");
                c.usesWaterRipple = true;
                decl = "float " + v + "_h; vec2 " + v + "_g; float " + v + "_f; heWaterRipple(" + pos + ", "
                     + v + "_h, " + v + "_g, " + v + "_f);";
            }
            pinExpr = { v + "_h", v + "_g", v + "_f" };
            break;
        }
        default: return false;
    }
    return true;
}

// Emit one node (memoized per scope); returns the expression for output pin `pin`.
std::string emitNode(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pin)
{
    // "<scope>:<node>" keys the cycle guard; the memo key (outVar) adds ":<pin>".
    std::string memoKey = sc.key;
    memoKey += ':';
    memoKey += std::to_string(n.id);
    const size_t nodeKeyLen = memoKey.size();
    memoKey += ':';
    memoKey += std::to_string(pin);
    if (auto it = c.outVar.find(memoKey); it != c.outVar.end()) return it->second;
    const std::string cycleKey = memoKey.substr(0, nodeKeyLen);
    if (c.emitting.count(cycleKey))
        return "vec3(1.0, 0.0, 1.0)"; // cycle → magenta
    c.emitting.insert(cycleKey);

    const MatNodeDesc& d = matNodeDesc(n.type);
    const std::string v = "n" + std::to_string(++c.varCounter);
    std::string decl;
    // Per-pin result expressions; default = the single variable for every pin.
    std::vector<std::string> pinExpr;

    // The first family that owns n.type fills decl / pinExpr. A type none owns
    // declares nothing and every pin reads the variable, as before the split.
    (void)(emitLeafNode(c, sc, n, v, decl, pinExpr)
        || emitTextureNode(c, sc, n, v, decl, pinExpr)
        || emitBombNode(c, sc, n, v, decl, pinExpr)
        || emitLayerBlendNode(c, sc, n, v, decl, pinExpr)
        || emitMathNode(c, sc, n, v, decl, pinExpr)
        || emitLogicNode(c, sc, n, v, decl, pinExpr)
        || emitPatternNode(c, sc, n, v, decl, pinExpr)
        || emitFlowNode(c, sc, n, v, decl, pinExpr)
        || emitUiNode(c, sc, n, v, decl, pinExpr)
        || emitWindSwayNode(c, sc, n, v, decl, pinExpr)
        || emitWaterNode(c, sc, n, v, decl, pinExpr));
    // This node's large parts (set after its inputs were emitted, so no input's are left in here).
    const std::vector<std::string> org = std::move(c.orgOut);
    c.orgOut.clear();

    if (!decl.empty())
        placeDecl(c, sc, n, v, decl);
    c.emitting.erase(cycleKey);

    // Register per-pin expressions (default: the single var for every output pin).
    const size_t pinCount = std::max<size_t>(d.outputs.size(), pinExpr.size());
    std::string pinKey = cycleKey;
    for (size_t i = 0; i < std::max<size_t>(pinCount, 1); ++i)
    {
        const std::string expr = i < pinExpr.size() && !pinExpr[i].empty() ? pinExpr[i] : v;
        pinKey.resize(nodeKeyLen);
        pinKey += ':';
        pinKey += std::to_string(i);
        c.outVar[pinKey] = expr;
        if (i < org.size() && !org[i].empty()) c.outOrg[pinKey] = org[i];
    }
    return c.outVar[memoKey];
}

// The large part of output pin `pin` of `n` (emitted already), or null.
const std::string* orgOf(const EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pin)
{
    const auto it = c.outOrg.find(sc.key + ':' + std::to_string(n.id) + ':' + std::to_string(pin));
    return it == c.outOrg.end() ? nullptr : &it->second;
}

// coerce() for a large part: what a wider type adds is 0, so that lo + org stays the coerced sum.
std::string coerceOrg(const std::string& expr, MatPinType from, MatPinType to)
{
    if (from == F::Vec2 && to == F::Vec4) return "vec4(" + expr + ", 0.0, 0.0)";
    if (from == F::Vec3 && to == F::Vec4) return "vec4(" + expr + ", 0.0)";
    return coerce(expr, from, to);
}

bool noPixelStage(const Scope& sc)
{
    return dsStage(sc) || sc.key == "vs" || sc.key.rfind("vs/", 0) == 0;
}

// Type of output pin `pin` of node `n` (dynamic for FunctionCall/FnInput).
MatPinType outputPinType(EmitCtx& c, const MatGraphNode& n, int pin)
{
    if (n.type == MatNodeType::FnInput) return pinTypeFromParam(n.p[0]);
    if (n.type == MatNodeType::FunctionCall)
    {
        const MaterialGraph* fn = (c.loader && *c.loader) ? (*c.loader)(n.s) : nullptr;
        if (fn)
        {
            std::vector<MatPinDesc> ins, outs;
            matFunctionPins(*fn, ins, outs);
            if (pin >= 0 && pin < (int)outs.size()) return outs[pin].type;
        }
        return F::Vec3;
    }
    const MatNodeDesc& d = matNodeDesc(n.type);
    if (pin >= 0 && pin < (int)d.outputs.size()) return d.outputs[pin].type;
    return F::Vec3;
}

std::string inputExpr(EmitCtx& c, const Scope& sc, const MatGraphNode& node,
                      int pinIdx, MatPinType wantType)
{
    for (const MatGraphLink& l : sc.g->links)
    {
        if (l.dstNode != node.id || l.dstPin != pinIdx) continue;
        const MatGraphNode* src = sc.g->findNode(l.srcNode);
        if (!src) break;
        std::string expr = emitNode(c, sc, *src, l.srcPin);
        // A position in two parts: whoever asks here wants the position.
        if (const std::string* org = orgOf(c, sc, *src, l.srcPin)) expr = "(" + expr + " + " + *org + ")";
        return coerce(expr, outputPinType(c, *src, l.srcPin), wantType);
    }
    // Unconnected: the static pin default. A FunctionCall has no static pins — they
    // come from the function it names, so its defaults do too: the k-th FnInput's
    // authored number (p[1], flagged by p[2]). Without that, a shipped effect
    // dropped into a graph blurs by 0.5 px and looks broken until every pin is
    // wired, which is the opposite of what a library is for.
    if (node.type == MatNodeType::FunctionCall)
    {
        const MaterialGraph* fn = (c.loader && *c.loader) ? (*c.loader)(node.s) : nullptr;
        if (fn)
        {
            const std::vector<const MatGraphNode*> ins = fnInterfaceNodes(*fn, MatNodeType::FnInput);
            if (pinIdx >= 0 && pinIdx < (int)ins.size() && ins[pinIdx]->p[2] >= 0.5f)
                return coerce(fmtF(ins[pinIdx]->p[1]), F::Float, wantType);
        }
        return coerce(fmtF(kMatFnInputLegacyDefault), F::Float, wantType);
    }
    const MatNodeDesc& d = matNodeDesc(node.type);
    if (pinIdx >= 0 && pinIdx < (int)d.inputs.size())
    {
        const MatPinDesc& pin = d.inputs[pinIdx];
        return coerce(defaultExpr(pin), pin.type, wantType);
    }
    return coerce("0.0", F::Float, wantType);
}

// True if input pin `pinIdx` of `node` is wired to a source in this scope's graph.
// Whether `pinIdx` of `node` ends at a real node once Static Switches are resolved the way
// codegen resolves them (the instance's override beats the node default, only the TAKEN input
// counts): a switch whose taken input is unconnected is the same as no link at all. The
// Displacement pin asks this, so a material can offer tessellation as a switch — off, the
// pin is as good as unconnected and nothing is tessellated, byte for byte.
bool connectedThroughSwitches(const EmitCtx& c, const MaterialGraph& g, int nodeId, int pinIdx, int depth = 0)
{
    const MatGraphLink* link = nullptr;
    for (const MatGraphLink& l : g.links)
        if (l.dstNode == nodeId && l.dstPin == pinIdx) { link = &l; break; }
    if (!link) return false;
    const MatGraphNode* src = g.findNode(link->srcNode);
    if (src && src->type == MatNodeType::StaticSwitch && depth < 16)
    {
        bool on = src->p[0] > 0.5f;
        const std::string swName = src->s.empty() ? ("switch_" + std::to_string(src->id)) : src->s;
        if (c.switchOv)
            if (auto it = c.switchOv->find(swName); it != c.switchOv->end()) on = it->second;
        return connectedThroughSwitches(c, g, src->id, on ? 0 : 1, depth + 1);
    }
    return true;
}

bool hasInput(const Scope& sc, const MatGraphNode& node, int pinIdx)
{
    for (const MatGraphLink& l : sc.g->links)
        if (l.dstNode == node.id && l.dstPin == pinIdx) return true;
    return false;
}

// Does a function graph (or one it calls) read the mesh's normal? Any node counts, connected or not.
bool functionReadsNormal(const EmitCtx& c, const std::string& path, int depth = 0)
{
    const MaterialGraph* fn = c.loader && *c.loader && depth < 8 ? (*c.loader)(path) : nullptr;
    return fn && std::any_of(fn->nodes.begin(), fn->nodes.end(), [&](const MatGraphNode& n) {
        return (matRvtNodeGroundReads(n.type) & kRvtReadsNormal)
            || (n.type == MatNodeType::FunctionCall && functionReadsNormal(c, n.s, depth + 1)); });
}

// Is the shading normal cut from the mesh's own (unconnected, a normal map, Normal WS), so that it belongs to the FRONT and has to
// be turned on a back face? A normal made of anything else is a world direction the author chose (an impostor card lit like
// the round crown it stands for) and stays. So does that of a translucent graph which reads the view direction for it: the
// water picks its side itself.
bool normalFollowsMesh(const EmitCtx& c, const MaterialGraph& g, const MatGraphNode& out, bool translucent)
{
    for (const MatGraphLink& l : g.links)
    {
        if (l.dstNode != out.id || l.dstPin != kMatOutputNormalPin) continue;
        bool mesh = false, view = false;
        for (int id : matGraphDependencies(g, l.srcNode))
            if (const MatGraphNode* n = g.findNode(id))
            {
                mesh |= (matRvtNodeGroundReads(n->type) & kRvtReadsNormal) || (n->type == MatNodeType::FunctionCall && functionReadsNormal(c, n->s));
                view |= n->type == MatNodeType::ViewDir;
            }
        return mesh && !(translucent && view);
    }
    return true;
}

// A UV input that falls back to the MESH UV (vUV) when unconnected, instead of the
// numeric pin default (which was vec2(0) → constant noise = uniform, "just dark").
// This is what makes procedural nodes vary across the surface out of the box.
std::string uvInput(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx)
{
    return hasInput(sc, n, pinIdx) ? inputExpr(c, sc, n, pinIdx, F::Vec2) : std::string("vUV");
}

Parts inputParts(EmitCtx& c, const Scope& sc, const MatGraphNode& node, int pinIdx, MatPinType wantType)
{
    for (const MatGraphLink& l : sc.g->links)
    {
        if (l.dstNode != node.id || l.dstPin != pinIdx) continue;
        const MatGraphNode* src = sc.g->findNode(l.srcNode);
        if (!src) break;
        const std::string lo = emitNode(c, sc, *src, l.srcPin);
        const MatPinType from = outputPinType(c, *src, l.srcPin);
        Parts p{ coerce(lo, from, wantType), {} };
        if (const std::string* org = orgOf(c, sc, *src, l.srcPin)) p.org = coerceOrg(*org, from, wantType);
        return p;
    }
    return { inputExpr(c, sc, node, pinIdx, wantType), {} };   // unconnected: the pin's default
}

Parts uvParts(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx)
{
    return hasInput(sc, n, pinIdx) ? inputParts(c, sc, n, pinIdx, F::Vec2) : Parts{ "vUV", {} };
}

// A texture's uv from a position in two parts: a repeat does not care for the large part's whole tiles, and
// without them the small part keeps its bits. The same for every pixel of a draw, so the gradients are the small part's.
std::string preciseUv(EmitCtx& c, const Scope& sc, const MatGraphNode& n, int pinIdx)
{
    const Parts p = uvParts(c, sc, n, pinIdx);
    return p.org.empty() ? p.lo : "(" + p.lo + " + fract(" + p.org + "))";
}

// The declaration block of a generated stage: texture samplers, the parameter
// block, the UI inputs and the helpers the emitted nodes asked for. The fragment
// and the displacement (domain) stage both take theirs from here, so a helper is
// written once. `domainStage` leaves out what only a fragment can have: the
// derivative-based normal frame and the UI pass's backdrop (the nodes that would
// call them emit neutral values in scope "ds", see dsStage).
std::string emitDeclarations(const EmitCtx& c, bool uiDomain, bool domainStage, uint32_t& arrayMask)
{
    std::string src;
    src.reserve(4096); // the block grows by dozens of appends; none measured above 4 KB
    if (c.usesTexture)
        src += "layout(set = 0, binding = 2) uniform sampler2D heTex0;\n"; // legacy/mesh texture
    if (c.usesLandscapeWeights)
        // Binding 14 — the first free slot after the shared preamble's shadow/GI
        // pins (see MaterialShaderLibrary's MSL binding map). Bound per DRAW from
        // the terrain chunk's parent landscape, not per material. On D3D its
        // sampler is pinned to s0, the register heAO leaves dead (texelFetch);
        // the SM 5.0 budget has no other room (MaterialShaderLibrary, HLSL pins).
        src += "layout(set = 0, binding = 14) uniform sampler2D heLandscapeWeights;\n";
    // The Runtime Virtual Texture read: its table and pool arrays, and the one function that reads them. The function
    // needs derivatives, so the displacement (domain) stage, which has none, never gets it.
    if (c.usesRvt && !domainStage)
    {
        src += kRvtDeclarationsGLSL;
        src += kRvtNormalGLSL;
        src += kRvtLookupGLSL;
    }
    // Project textures (binding 4 + slot). An array slot keeps the SAME binding and
    // register as a 2D one — only the declared type differs — so no backend's pin
    // table, descriptor layout or root signature changes for it.
    arrayMask = 0;
    for (size_t i = 0; i < c.textures.size(); ++i)
    {
        if (c.textureIsArray[i]) arrayMask |= 1u << i;
        src += "layout(set = 0, binding = " + std::to_string(4 + i) + ") uniform "
             + (c.textureIsArray[i] ? "sampler2DArray" : "sampler2D")
             + " heTexP" + std::to_string(i) + ";\n";
    }
    if (!c.params.empty())
        src += "layout(std140, set = 0, binding = 3) uniform HeParams { vec4 v["
             + std::to_string(kMatMaxParams) + "]; } heParams;\n";
    // ── The element under the pixel (D5 Schicht 1) ───────────────────────────
    // Binding 8, the first slot free of the shared preamble's pins, filled PER
    // QUAD by the UI pass: rect = {w, h, x, y} in pixels, radius = the four
    // corners in CSS order, state = {hover, press, focus, disabled}.
    //
    // Outside a UI material the very same name is a CONSTANT, not a second
    // binding. That is what keeps the deferred G-buffer variant (whose pin table
    // already spends fragment buffer 3 on HeResolve) out of this entirely, and
    // it means an Element node in a Surface graph is a defined answer — a 1x1
    // element with no radius and no state — rather than a compile error.
    if (c.usesUI)
        src += uiDomain
            ? "layout(std140, set = 0, binding = 8) uniform HeUI {\n"
              "    vec4 rect;   // xy = element size in px, zw = its top-left on screen\n"
              "    vec4 radius; // corner radii in px, CSS order (TL, TR, BR, BL)\n"
              "    vec4 state;  // hovered, pressed, focused, disabled (0..1)\n"
              "    vec4 screen; // xy = viewport in px, z = 1 when the backdrop is flipped\n"
              "} heUI;\n"
            : "struct HeUIBlock { vec4 rect; vec4 radius; vec4 state; vec4 screen; };\n"
              "const HeUIBlock heUI = HeUIBlock(vec4(1.0, 1.0, 0.0, 0.0), vec4(0.0), vec4(0.0),"
              " vec4(1.0, 1.0, 0.0, 0.0));\n";
    // Rounded box, per-quadrant radius — the same shape (and the same CSS corner
    // order) the built-in UI shaders draw, so an SDF a graph computes and the
    // edge the engine antialiases agree on where the element ends.
    if (c.usesUISdf)
        src +=
            "float heUIBoxSDF(vec2 p, vec2 b, vec4 r) {\n"
            "    float rad = (p.x >= 0.0) ? ((p.y >= 0.0) ? r.z : r.y)\n"
            "                             : ((p.y >= 0.0) ? r.w : r.x);\n"
            "    rad = clamp(rad, 0.0, min(b.x, b.y));\n"
            "    vec2 q = abs(p) - b + rad;\n"
            "    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - rad;\n"
            "}\n";
    // ── What is behind the element (D5 Schicht 1, Backdrop) ──────────────────
    // Binding 9 → the snapshot the UI pass takes of its own target immediately
    // before this quad, WITH its mip chain. The blur is one level of that chain
    // plus a nine-tap ring on top: a wide blur then costs the same nine samples
    // as a narrow one, which is the only way "blur by 60 px" is affordable at all.
    //
    // The place to read is derived from the ELEMENT (rect + vUV), never from
    // gl_FragCoord: that one's origin is bottom-left in GLSL and top-left in MSL,
    // so a shared shader text would sample the screen mirrored on one of the two
    // backends. GL flips instead through heUI.screen.z, because ITS snapshot is a
    // framebuffer copy and thus upside down as a texture.
    if (c.usesBackdrop && !domainStage)
        src +=
            "layout(set = 0, binding = 9) uniform sampler2D heBackdrop;\n"
            "vec3 heBd(vec2 uv, float lod) {\n"
            "    return textureLod(heBackdrop, clamp(uv, vec2(0.0), vec2(1.0)), lod).rgb;\n"
            "}\n"
            "vec3 heBackdropBlur(float radius) {\n"
            "    vec2 vp = max(heUI.screen.xy, vec2(1.0));\n"
            "    vec2 uv = (heUI.rect.zw + vUV * heUI.rect.xy) / vp;\n"
            "    uv.y = mix(uv.y, 1.0 - uv.y, heUI.screen.z);\n"
            "    float r   = max(radius, 0.0);\n"
            "    float lod = log2(max(r, 1.0));\n"
            "    vec2  s   = (r * 0.6) / vp;\n"
            "    vec2  d   = s * 0.70710678;\n"
            "    vec3  c   = heBd(uv, lod) * 0.28;\n"
            "    c += heBd(uv + vec2( s.x, 0.0), lod) * 0.09;\n"
            "    c += heBd(uv + vec2(-s.x, 0.0), lod) * 0.09;\n"
            "    c += heBd(uv + vec2(0.0,  s.y), lod) * 0.09;\n"
            "    c += heBd(uv + vec2(0.0, -s.y), lod) * 0.09;\n"
            "    c += heBd(uv + vec2( d.x,  d.y), lod) * 0.09;\n"
            "    c += heBd(uv + vec2(-d.x, -d.y), lod) * 0.09;\n"
            "    c += heBd(uv + vec2( d.x, -d.y), lod) * 0.09;\n"
            "    c += heBd(uv + vec2(-d.x,  d.y), lod) * 0.09;\n"
            "    return c;\n"
            "}\n";
    // Material quality for the noise helpers below (Thema 336): Low drops two octaves
    // and Medium one, High — and any pass that never fills the lane, previews and UI
    // among them — keeps the four every fbm always had. heLight.counts.y is the
    // material quality + 1 (0 = not filled), written by HE::FillMaterialWind. The
    // helpers branch on this UNIFORM, and keep their original fixed-4 loop for the
    // full-quality path so its code and its cost are what they were before.
    if (c.usesNoise || c.usesNoise3 || c.usesNoiseI || c.usesNoiseIGrad)
        src += "int heQualityOct() { float q = heLight.counts.y;"
               " return q < 0.5 ? 4 : 1 + int(q + 0.5); }\n";
    if (c.usesNoise)
        src +=
            "float heHash21(vec2 p) { p = fract(p * vec2(123.34, 456.21));"
            " p += dot(p, p + 45.32); return fract(p.x * p.y); }\n"
            "float heValueNoise(vec2 p) { vec2 i = floor(p); vec2 f = fract(p);"
            " vec2 u = f * f * (3.0 - 2.0 * f);"
            " float a = heHash21(i); float b = heHash21(i + vec2(1.0, 0.0));"
            " float cc = heHash21(i + vec2(0.0, 1.0)); float d = heHash21(i + vec2(1.0, 1.0));"
            " return mix(mix(a, b, u.x), mix(cc, d, u.x), u.y); }\n"
            "float heFbm(vec2 p) { float v = 0.0; float a = 0.5; int n = heQualityOct();"
            " if (n < 4) { for (int i = 0; i < n; i++) { v += a * heValueNoise(p); p *= 2.0; a *= 0.5; } return v; }"
            " for (int i = 0; i < 4; i++) { v += a * heValueNoise(p); p *= 2.0; a *= 0.5; }"
            " return v; }\n";
    if (c.usesNoise3)
        src +=
            "float heHash31(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32);"
            " return fract((p.x + p.y) * p.z); }\n"
            "float heValueNoise3(vec3 p) { vec3 i = floor(p); vec3 f = fract(p);"
            " vec3 u = f * f * (3.0 - 2.0 * f);"
            " float n000 = heHash31(i); float n100 = heHash31(i + vec3(1.0, 0.0, 0.0));"
            " float n010 = heHash31(i + vec3(0.0, 1.0, 0.0)); float n110 = heHash31(i + vec3(1.0, 1.0, 0.0));"
            " float n001 = heHash31(i + vec3(0.0, 0.0, 1.0)); float n101 = heHash31(i + vec3(1.0, 0.0, 1.0));"
            " float n011 = heHash31(i + vec3(0.0, 1.0, 1.0)); float n111 = heHash31(i + vec3(1.0, 1.0, 1.0));"
            " float x00 = mix(n000, n100, u.x); float x10 = mix(n010, n110, u.x);"
            " float x01 = mix(n001, n101, u.x); float x11 = mix(n011, n111, u.x);"
            " return mix(mix(x00, x10, u.y), mix(x01, x11, u.y), u.z); }\n"
            "float heFbm3(vec3 p) { float v = 0.0; float a = 0.5; int n = heQualityOct();"
            " if (n < 4) { for (int i = 0; i < n; i++) { v += a * heValueNoise3(p); p *= 2.0; a *= 0.5; } return v; }"
            " for (int i = 0; i < 4; i++) { v += a * heValueNoise3(p); p *= 2.0; a *= 0.5; }"
            " return v; }\n";
    if (c.usesNoiseI)
        // heHash21 multiplies the lattice index by ~456 before its fract(): at an
        // index of a few hundred (world-space fbm, high octave) only ~6 fraction
        // bits are left, so any FMA contraction or reordering in a driver picks a
        // different value per cell. D3D12/Vulkan drew blocky, grid-aligned puddle
        // and dirt outlines against D3D11/GL that way (Thema 158 Schritt 7). This
        // variant hashes the integer cell (pcg2d, Jarzynski & Olano 2020) like
        // heBombHash: float → int → uint, exact 24-bit → float. Opt-in per node
        // so existing noise materials keep their look.
        src +=
            "float heHashI2(ivec2 i) { uvec2 v = uvec2(i) * 1664525u + 1013904223u;"
            " v.x += v.y * 1664525u; v.y += v.x * 1664525u; v ^= v >> 16u;"
            " v.x += v.y * 1664525u; v.y += v.x * 1664525u; v ^= v >> 16u;"
            " return float(v.x >> 8u) * (1.0 / 16777216.0); }\n"
            // ib: whole cells to add to the lattice index, the large part of a position that came in two
            // (EmitCtx::outOrg); every octave doubles it with p.
            "float heValueNoiseI(vec2 p, ivec2 ib) { vec2 fl = floor(p); ivec2 i = ivec2(fl) + ib; vec2 f = p - fl;"
            " vec2 u = f * f * (3.0 - 2.0 * f);"
            " float a = heHashI2(i); float b = heHashI2(i + ivec2(1, 0));"
            " float cc = heHashI2(i + ivec2(0, 1)); float d = heHashI2(i + ivec2(1, 1));"
            " return mix(mix(a, b, u.x), mix(cc, d, u.x), u.y); }\n"
            // fp: the pixel's footprint in cells of the first octave. An octave fades to its mean (0.5) between
            // a quarter and half a cell per pixel; at fp = 0 every mix() returns the noise itself. Below High
            // quality only heQualityOct() octaves run (the full-quality loop stays a separate, unchanged one).
            "float heFbmI(vec2 p, ivec2 ib, float fp) { float v = 0.0; float a = 0.5; int n = heQualityOct();"
            " if (n < 4) { for (int k = 0; k < n; k++) { v += a * mix(heValueNoiseI(p, ib), 0.5, smoothstep(0.25, 0.5, fp));"
            " p *= 2.0; ib *= 2; fp *= 2.0; a *= 0.5; } return v; }"
            " for (int k = 0; k < 4; k++) { v += a * mix(heValueNoiseI(p, ib), 0.5, smoothstep(0.25, 0.5, fp));"
            " p *= 2.0; ib *= 2; fp *= 2.0; a *= 0.5; }"
            " return v; }\n";
    if (c.usesNoiseIGrad)
        // heFbmI and its gradient from the same corner hashes: the value noise is
        // mix(mix(a,b,u.x), mix(c,d,u.x), u.y) with u = f²(3 − 2f), so its derivative
        // needs only u' = 6f(1 − f); each octave doubles p, so its gradient counts twice
        // as much as its value. Value is bit-for-bit heFbmI's (same operations in the
        // same order); dX/dY are the exact derivative the engine water used to take by
        // finite differences with two more fbm calls.
        src +=
            "vec3 heValueNoiseIGrad(vec2 p, ivec2 ib) { vec2 fl = floor(p); ivec2 i = ivec2(fl) + ib; vec2 f = p - fl;"
            " vec2 u = f * f * (3.0 - 2.0 * f); vec2 du = 6.0 * f * (1.0 - f);"
            " float a = heHashI2(i); float b = heHashI2(i + ivec2(1, 0));"
            " float cc = heHashI2(i + ivec2(0, 1)); float d = heHashI2(i + ivec2(1, 1));"
            " float val = mix(mix(a, b, u.x), mix(cc, d, u.x), u.y);"
            " return vec3(val, du.x * ((b - a) + (a - b - cc + d) * u.y), du.y * ((cc - a) + (a - b - cc + d) * u.x)); }\n"
            "vec3 heFbmIGrad(vec2 p, ivec2 ib) { vec3 v = vec3(0.0); float a = 0.5; float s = 1.0; int oct = heQualityOct();"
            " if (oct < 4) { for (int k = 0; k < oct; k++) { vec3 n = heValueNoiseIGrad(p, ib);"
            " v += vec3(a * n.x, a * s * n.y, a * s * n.z); p *= 2.0; ib *= 2; a *= 0.5; s *= 2.0; } return v; }"
            " for (int k = 0; k < 4; k++) { vec3 n = heValueNoiseIGrad(p, ib);"
            " v += vec3(a * n.x, a * s * n.y, a * s * n.z); p *= 2.0; ib *= 2; a *= 0.5; s *= 2.0; }"
            " return v; }\n";
    if (c.usesNormalPerturb && !domainStage)
        // The cotangent frame (Schüler) comes out multiplied by the SIGN of the
        // screen basis: dFdy runs up the screen on OpenGL and down it on D3D,
        // Vulkan and Metal, which mirrored every normal map there (measured,
        // Thema 158 Schritt 4: corr(height slope, N) −0.93 on GL, +0.93 on
        // D3D11/D3D12/Vulkan). dot(cross(dp1, dp2), N) carries exactly that sign
        // and nothing of the UVs, so multiplying by it makes T = ∂p/∂u on every
        // backend (and on back faces) while mirrored UVs still mirror the frame.
        // GL front faces have sign +1 and keep their exact result.
        src +=
            "vec3 hePerturbNormal(vec3 N, vec3 mapN, vec3 pos, vec2 uv) {\n"
            "    vec3 dp1 = dFdx(pos); vec3 dp2 = dFdy(pos);\n"
            "    vec2 duv1 = dFdx(uv); vec2 duv2 = dFdy(uv);\n"
            "    vec3 dp2perp = cross(dp2, N); vec3 dp1perp = cross(N, dp1);\n"
            "    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;\n"
            "    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;\n"
            "    float invmax = inversesqrt(max(dot(T, T), dot(B, B)));\n"
            "    invmax *= dot(cross(dp1, dp2), N) < 0.0 ? -1.0 : 1.0;\n"
            "    return normalize(mat3(T * invmax, B * invmax, N) * mapN); }\n";
    if (c.usesBack && !domainStage)
        // A normal already on the far side of the mesh's own was turned by the graph itself: not twice.
        src += "vec3 heFaced(vec3 n, bool back) { return back && dot(n, vNormal) > 0.0 ? -n : n; }\n";
    if (c.usesNormalPerturbD && !domainStage)
        // The same frame from gradients the caller took in uniform control flow, for a
        // bombed normal read inside an If's branch (screen derivatives are undefined there).
        src +=
            "vec3 hePerturbNormalD(vec3 N, vec3 mapN, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2) {\n"
            "    vec3 dp2perp = cross(dp2, N); vec3 dp1perp = cross(N, dp1);\n"
            "    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;\n"
            "    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;\n"
            "    float invmax = inversesqrt(max(dot(T, T), dot(B, B)));\n"
            "    invmax *= dot(cross(dp1, dp2), N) < 0.0 ? -1.0 : 1.0;\n"
            "    return normalize(mat3(T * invmax, B * invmax, N) * mapN); }\n";
    if (c.usesBombGrid || c.usesBombGridV || c.usesBombCells)
        // The hash both bombing helpers draw their numbers from. A graph that uses
        // only the texture nodes gets exactly the text it always had.
        src +=
            "uvec3 heBombHash(ivec2 cell, uint seed) {\n"
            "    uvec3 v = uvec3(uvec2(cell), seed) * 1664525u + 1013904223u;\n"
            "    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;\n"
            "    v ^= v >> 16u;\n"
            "    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;\n"
            "    return v; }\n"
            // The large part `o` of a uv that came in two parts (EmitCtx::outOrg), for the hex grids below: `k` is the
            // hex it lies in (added to every cell before the hash, their last argument `ko`), the result is what is left
            // of it (the grid is laid over the small part plus this), and `q` the fraction of what was taken off, which
            // the taps get back: a repeating texture does not see the whole tiles.
            "vec2 heBombOrg(vec2 o, float cell, out ivec2 k, out vec2 q) {\n"
            "    float size = max(cell, 0.001);\n"
            "    vec2 st = o / size;\n"
            "    vec2 kf = floor(vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y));\n"
            "    vec2 cen = vec2(kf.x + 0.5 * kf.y, 0.8660254 * kf.y) * size;\n"
            "    k = ivec2(kf); q = fract(cen);\n"
            "    return o - cen; }\n";
    if (c.usesBombCells)
        // Bombing Cells: the hex grid of heBombGrid below without the texture. The
        // three hexes under the pixel come out in the SAME order as heBombGrid's
        // taps (t0 ↔ w.x, ...), each with the three 24-bit numbers of its own
        // heBombHash as [0,1) floats (exact, like the offsets there). `sharp`
        // is clamped here, the pin may be wired to anything.
        src +=
            "void heBombCells(vec2 uv, float cell, float sharp, uint seed, out vec3 w, out vec3 ra,\n"
            "                 out vec3 rb, out vec3 rc, ivec2 ko) {\n"
            "    float size = max(cell, 0.001);\n"
            "    vec2 st = uv / size;\n"
            "    vec2 sk = vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);\n"
            "    vec2 bf = floor(sk); vec2 f = sk - bf; float fz = 1.0 - f.x - f.y;\n"
            "    float s = step(0.0, -fz); float s2 = 2.0 * s - 1.0;\n"
            "    ivec2 b = ivec2(bf) + ko; int si = int(s);\n"
            "    uvec3 h0 = heBombHash(b + ivec2(si, si), seed);\n"
            "    uvec3 h1 = heBombHash(b + ivec2(si, 1 - si), seed);\n"
            "    uvec3 h2 = heBombHash(b + ivec2(1 - si, si), seed);\n"
            "    ra = vec3(uvec3(h0.x >> 8u, h1.x >> 8u, h2.x >> 8u)) * (1.0 / 16777216.0);\n"
            "    rb = vec3(uvec3(h0.y >> 8u, h1.y >> 8u, h2.y >> 8u)) * (1.0 / 16777216.0);\n"
            "    rc = vec3(uvec3(h0.z >> 8u, h1.z >> 8u, h2.z >> 8u)) * (1.0 / 16777216.0);\n"
            "    w = pow(max(vec3(-fz * s2, s - f.y * s2, s - f.x * s2), vec3(0.0)), vec3(clamp(sharp, 1.0, 32.0)));\n"
            "    w /= w.x + w.y + w.z; }\n";
    if (c.usesBombGrid)
        // Texture bombing as hex tiling (Mikkelsen, JCGT 2022): skew the uv into a
        // triangle grid, the three corners of the triangle under the pixel are the
        // centres of the three hexes that blend here. Every hex gets an offset and
        // a rotation about its centre from an INTEGER hash (pcg3d) of its index —
        // a fract(sin()) hash is not the same number on every GPU, and a different
        // offset is a different texel, which a backend image comparison would see.
        // The cell index goes float → int → uint (a negative float straight to
        // uint is undefined), and the 24-bit → float conversions are exact.
        // `cell` = distance between neighbouring hex centres in uv units (texture
        // repeats); the paper's fixed uv * 2√3 is cell = 0.2887.
        src +=
            "void heBombTap(vec2 uv, float size, ivec2 cell, float rot, uint seed, out vec2 t, out mat2 r, ivec2 ko) {\n"
            "    uvec3 h = heBombHash(cell + ko, seed);\n"
            "    vec2 off = vec2(h.xy >> 8u) * (1.0 / 16777216.0);\n"
            "    float a = (float(h.z >> 8u) * (2.0 / 16777216.0) - 1.0) * 3.14159265 * rot;\n"
            "    float cs = cos(a); float sn = sin(a);\n"
            "    r = mat2(cs, sn, -sn, cs);\n"
            "    vec2 cen = vec2(float(cell.x) + 0.5 * float(cell.y), 0.8660254 * float(cell.y)) * size;\n"
            "    t = r * (uv - cen) + cen + off; }\n"
            "void heBombGrid(vec2 uv, float cell, float rot, float sharp, uint seed, out vec2 t0,\n"
            "                out vec2 t1, out vec2 t2, out mat2 r0, out mat2 r1, out mat2 r2, out vec3 w, ivec2 ko) {\n"
            "    float size = max(cell, 0.001);\n"
            "    vec2 st = uv / size;\n"
            "    vec2 sk = vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);\n"
            "    vec2 bf = floor(sk); vec2 f = sk - bf; float fz = 1.0 - f.x - f.y;\n"
            "    float s = step(0.0, -fz); float s2 = 2.0 * s - 1.0;\n"
            "    ivec2 b = ivec2(bf); int si = int(s);\n"
            "    heBombTap(uv, size, b + ivec2(si, si), rot, seed, t0, r0, ko);\n"
            "    heBombTap(uv, size, b + ivec2(si, 1 - si), rot, seed, t1, r1, ko);\n"
            "    heBombTap(uv, size, b + ivec2(1 - si, si), rot, seed, t2, r2, ko);\n"
            "    w = pow(max(vec3(-fz * s2, s - f.y * s2, s - f.x * s2), vec3(0.0)), vec3(sharp));\n"
            "    w /= w.x + w.y + w.z; }\n";
    if (c.usesBombGridV)
        // heBombGrid with the variant of each hex returned beside its tap: the low 8 bits of
        // the hex's first hash word, which the offset (h.xy >> 8) and the rotation (h.z >> 8)
        // never read. Same cell, same hash, same order of the three taps as heBombGrid above,
        // so the variant belongs to exactly the hex whose texel it picks. Emitted only when a
        // node has its Groups pin wired: graphs without keep their text.
        src +=
            "void heBombTapV(vec2 uv, float size, ivec2 cell, float rot, uint seed, out vec2 t, out mat2 r,\n"
            "                out uint sel, ivec2 ko) {\n"
            "    uvec3 h = heBombHash(cell + ko, seed);\n"
            "    vec2 off = vec2(h.xy >> 8u) * (1.0 / 16777216.0);\n"
            "    float a = (float(h.z >> 8u) * (2.0 / 16777216.0) - 1.0) * 3.14159265 * rot;\n"
            "    float cs = cos(a); float sn = sin(a);\n"
            "    r = mat2(cs, sn, -sn, cs);\n"
            "    vec2 cen = vec2(float(cell.x) + 0.5 * float(cell.y), 0.8660254 * float(cell.y)) * size;\n"
            "    t = r * (uv - cen) + cen + off;\n"
            "    sel = h.x & 255u; }\n"
            "void heBombGridV(vec2 uv, float cell, float rot, float sharp, uint seed, out vec2 t0,\n"
            "                 out vec2 t1, out vec2 t2, out mat2 r0, out mat2 r1, out mat2 r2, out vec3 w,\n"
            "                 out uvec3 sel, ivec2 ko) {\n"
            "    float size = max(cell, 0.001);\n"
            "    vec2 st = uv / size;\n"
            "    vec2 sk = vec2(st.x - 0.57735027 * st.y, 1.15470054 * st.y);\n"
            "    vec2 bf = floor(sk); vec2 f = sk - bf; float fz = 1.0 - f.x - f.y;\n"
            "    float s = step(0.0, -fz); float s2 = 2.0 * s - 1.0;\n"
            "    ivec2 b = ivec2(bf); int si = int(s);\n"
            "    heBombTapV(uv, size, b + ivec2(si, si), rot, seed, t0, r0, sel.x, ko);\n"
            "    heBombTapV(uv, size, b + ivec2(si, 1 - si), rot, seed, t1, r1, sel.y, ko);\n"
            "    heBombTapV(uv, size, b + ivec2(1 - si, si), rot, seed, t2, r2, sel.z, ko);\n"
            "    w = pow(max(vec3(-fz * s2, s - f.y * s2, s - f.x * s2), vec3(0.0)), vec3(sharp));\n"
            "    w /= w.x + w.y + w.z; }\n";
    if (c.usesWaterRipple)
        // Water Ripple: the rings of heLight.waterRipples (A: xy centre, z start radius, w
        // strength; B: x age; the head: y ring speed, z decay time). One ring is a wave packet
        // riding its front, r0 + speed * age: a cosine of one wavelength (it grows with the
        // splash, 0.3 to 1.2 m) under a gaussian that widens with age, fading with age
        // (exp(-age / decay)) and with the spread of the ring (the energy of a circle is
        // shared out over a longer rim). h is that height; g is its analytic gradient, so a
        // normal that leans with g and the height agree. The factor 0.5 is the lean of a
        // full-strength ring whatever its wavelength (the height is 0.5 / k). f is the
        // packet's envelope at the crest, thin, for strong young rings only (the crown of a
        // splash, gone within half a second). Nothing here reads a derivative or a texture,
        // so the loop may leave early; with no ring (count 0) the loop never runs and the
        // three results are 0.
        src += R"HE(void heWaterRipple(vec2 p, out float h, out vec2 g, out float f) {
    h = 0.0; g = vec2(0.0); f = 0.0;
    int n = int(heLight.waterRipples.x + 0.5);
    float speed = heLight.waterRipples.y;
    float decay = max(heLight.waterRipples.z, 0.05);
    for (int i = 0; i < 16; i++) {
        if (i >= n) break;
        vec4 ra = heLight.waterRippleA[i];
        vec4 rb = heLight.waterRippleB[i];
        vec2 dv = p - ra.xy;
        float d = length(dv);
        float r0 = max(ra.z, 0.05);
        float lam = clamp(r0, 0.3, 1.2);
        float k = 6.2831853 / lam;
        float front = r0 + speed * rb.x;
        float w = lam * (0.7 + 0.35 * rb.x);
        float u = d - front;
        float q = u / w;
        float env = ra.w * exp(-rb.x / decay) * inversesqrt(max(front / r0, 1.0));
        float pk = exp(-q * q);
        float ph = k * u;
        float sn = sin(ph);
        float cs = cos(ph);
        h += (0.5 / k) * env * pk * cs;
        g += (0.5 * env * pk * (-sn - 2.0 * u / (w * w * k) * cs)) * dv / max(d, 0.001);
        f += 0.7 * smoothstep(0.45, 1.0, env) * exp(-(u * u) / (0.1 * lam * lam));
    }
    f = clamp(f, 0.0, 1.0);
}
)HE";
    return src;
}
} // namespace

MatShaderGen generateFragment(const MaterialGraph& graphIn, const MatFunctionLoader& loaderIn,
                              const std::map<std::string, bool>* switchOverrides)
{
    // RVT off (the global switch, or a backend without virtual textures): the RVT Write is skipped and the RVT Read is replaced by
    // the expressions that feed the Write, in this graph and in every function graph it calls. From here on the generator sees the
    // graph a material without the pair would be, so the shader is the same one (matRvtEnabled in RvtSplit.h).
    const bool rvtInline = !matRvtEnabled();
    MaterialGraph inlined;
    std::map<std::string, MaterialGraph> inlinedFns; // node-based: pointers stay valid while the loader hands them out
    MatFunctionLoader inlineLoader;
    if (rvtInline)
    {
        inlined = matInlineRvt(graphIn);
        if (loaderIn)
            inlineLoader = [&](const std::string& path) -> const MaterialGraph* {
                const MaterialGraph* fn = loaderIn(path);
                if (!fn) return nullptr;
                auto it = inlinedFns.find(path);
                if (it == inlinedFns.end()) it = inlinedFns.emplace(path, matInlineRvt(*fn)).first;
                return &it->second;
            };
    }
    const MaterialGraph&     graph  = rvtInline ? inlined : graphIn;
    const MatFunctionLoader& loader = rvtInline ? inlineLoader : loaderIn;
    const MatGraphNode* out = firstOutputNode(graph);

    const std::string headerCommon =
        "#version 450\n"
        "// GENERATED by the material node graph — do not edit by hand.\n"
        // The upscaler's mip bias on texture reads (texBias): kLightingPreamble, injected above this, defines it.
        "#ifndef HE_TEX_BIAS\n#define HE_TEX_BIAS 0.0\n#endif\n"
        "layout(location = 0) in vec3 vNormal;\n"
        "layout(location = 1) in vec3 vColor;\n"
        "layout(location = 2) in vec2 vUV;\n"
        "layout(location = 3) in vec3 vWorldPos;\n"
        // The two parts of vWorldPos (MaterialShaderLibrary's assembleVertex writes them; World Position reads them,
        // EmitCtx::outOrg). In EVERY graph's text, used or not: D3D links the stages by register, and a pixel shader
        // that reads SV_Position has to list every varying the vertex stage writes before it.
        "layout(location = 4) in vec3 vWorldLo;\n"
        "layout(location = 5) flat in vec3 vWorldHi;\n";
    const std::string header = headerCommon + "layout(location = 0) out vec4 oColor;\n";
    // Deferred variant: three MRT outputs instead of the lit colour — the SAME
    // graph body feeds both, only the emit tail differs (see the plan's §2).
    const std::string headerGB = headerCommon +
        "layout(location = 0) out vec4 oGB0;\n"   // rgb = BaseColor, a = Metallic
        "layout(location = 1) out vec4 oGB1;\n"   // rg = oct normal, b = Roughness, a = Specular
        "layout(location = 2) out vec4 oGB2;\n"   // rgb = Emissive (HDR), a = Material-AO
        // NDC depth for the tile-memory resolve (Metal single-pass P6, which can
        // framebuffer-fetch colour attachments but not the depth buffer). GL
        // binds only 3 draw buffers → the write is dropped there; the two-pass
        // Metal fallback stores it unused (R32F, DontCare).
        "layout(location = 3) out vec4 oGB3;\n";

    MatShaderGen gen;
    // The foliage set is a property of the graph, not of any pin: a Landscape Foliage
    // node has no outputs, so the demand-driven emit below never reaches it. Scan the
    // top-level nodes (lowest id wins), before the no-Output early return too.
    {
        const MatGraphNode* best = nullptr;
        for (const MatGraphNode& n : graph.nodes)
            if (n.type == MatNodeType::LandscapeFoliage && (!best || n.id < best->id)
                && matFoliageSetIdFromString(n.s) != HE::UUID{})
                best = &n;
        if (best) gen.foliageSetId = matFoliageSetIdFromString(best->s);
    }
    if (!out)
    {
        gen.glsl = header + "void main() { oColor = vec4(1.0, 0.0, 1.0, 1.0); } // no Output node\n";
        gen.glslGBuffer = headerGB +
            "void main() { oGB0 = vec4(1.0, 0.0, 1.0, 0.0);"
            " oGB1 = vec4(0.5, 0.5, 1.0, 0.5); oGB2 = vec4(0.0);"
            " oGB3 = vec4(gl_FragCoord.z, 0.0, 0.0, 0.0); } // no Output node\n";
        return gen;
    }

    EmitCtx c;
    c.loader   = &loader;
    c.switchOv = switchOverrides;
    Scope root;
    root.g = &graph;
    // An If whose sides are plain arithmetic computes only the side it takes (the
    // water's underside and top differ in most of their nodes).
    computeBranchGuards(c, graph);
    // Read the domain HERE and not with its siblings below: emitting a node is
    // what needs it (Backdrop), and that happens in the inputExpr calls that
    // follow. Same expression as `uiDomain` further down, which stays the one
    // the tail reads.
    c.uiDomain = static_cast<int>(out->p[3]) == static_cast<int>(MatDomain::UserInterface);

    // ── Blend mode (Output p[1]) decides what pin 4 means and where alpha comes from. ──
    const int   blendMode = std::clamp(static_cast<int>(out->p[1]), 0, 2);
    const float cutoff    = out->p[2] > 0.0f ? out->p[2] : 0.5f; // mask threshold
    std::string opacity   = "1.0";                                // Opaque/Masked → solid
    std::string mask;
    if (blendMode == (int)MatBlendMode::Masked)
    {
        // Evaluate the mask and discard BEFORE BaseColor/Metallic/.../Normal: a masked
        // fragment that fails the cutoff must not pay for the rest of the graph's
        // texture samples (a normal map's screen-space tangent frame, metallic/
        // roughness/AO/emissive reads) only to be thrown away. The mask usually reuses
        // the base-colour texture's alpha (see PbrMaterialImport::buildGraph), so this
        // does not add a sample — it only moves the ones the mask depends on ahead of
        // the ones it doesn't (Thema 331 step 8: foliage cutout overdraw).
        mask = inputExpr(c, root, *out, kMatOutputOpacityPin, F::Float);
        // The mask may resolve to a variable a pending If-branch block has not
        // assigned yet (computeBranchGuards can guard the Opacity pin same as any
        // other); flush it before the discard statement below reads that variable.
        if (refsPending(c.pendingVars, mask)) flushGuards(c);
        c.body += "    if (" + mask + " < " + fmtF(cutoff) + ") discard;\n";
    }

    const std::string base    = inputExpr(c, root, *out, kMatOutputBaseColorPin, F::Vec3);
    const std::string met     = inputExpr(c, root, *out, kMatOutputMetallicPin,  F::Float);
    const std::string spec    = inputExpr(c, root, *out, kMatOutputSpecularPin,  F::Float);
    const std::string rough   = inputExpr(c, root, *out, kMatOutputRoughnessPin, F::Float);
    const std::string emis    = inputExpr(c, root, *out, kMatOutputEmissivePin,  F::Vec3);
    const std::string ao      = inputExpr(c, root, *out, kMatOutputAOPin,        F::Float);
    // The domain (Output p[3]) decides what this material may compute at all. A
    // UI material is unlit whatever the Lit toggle says: there is no lighting
    // where it is drawn, so "lit" there means shaded by a stand-in sun and
    // fogged against a world position that is really a pixel coordinate.
    // A value that names no domain is the Surface one: falling back to the
    // default a graph was written with beats clamping UP into a domain that
    // changes what the material may compute.
    const bool uiDomain = static_cast<int>(out->p[3]) == static_cast<int>(MatDomain::UserInterface);
    const int  domain   = uiDomain ? static_cast<int>(MatDomain::UserInterface)
                                   : static_cast<int>(MatDomain::Surface);
    const bool lit = !uiDomain && out->p[0] > 0.5f;

    if (blendMode == (int)MatBlendMode::Translucent)
        opacity = inputExpr(c, root, *out, kMatOutputOpacityPin, F::Float);

    // ── Surface normal (pin 5): unconnected → the interpolated vertex normal. ──
    std::string normalExpr = hasInput(root, *out, kMatOutputNormalPin)
        ? "normalize(" + inputExpr(c, root, *out, kMatOutputNormalPin, F::Vec3) + ")"
        : "normalize(vNormal)";
    if (!uiDomain && normalFollowsMesh(c, graph, *out, blendMode == (int)MatBlendMode::Translucent))
    {
        c.usesBack = true;
        normalExpr = "heFaced(" + normalExpr + ", heBack)";   // one statement below: maskedDepthFragment copies it
    }

    // Every guarded node has been reached by now; its blocks go in ahead of the tail.
    flushGuards(c);

    // ── World Position Offset (pin 6) → a VERTEX-stage body, emitted into a separate
    // scope ("vs") so its statements never share variables with the fragment body. The
    // same varying NAMES are readable in the vertex template, so the text is reusable. ──
    if (hasInput(root, *out, kMatOutputWPOPin))
    {
        Scope vs;
        vs.g   = &graph;
        vs.key = "vs";
        const size_t mark = c.body.size();
        const std::string wpoExpr = inputExpr(c, vs, *out, kMatOutputWPOPin, F::Vec3);
        gen.vertexBody = c.body.substr(mark)
                       + "    vec3 heWpo = " + wpoExpr + ";\n";
        c.body.resize(mark); // the WPO statements belong to the vertex stage only
    }

    // ── Displacement (pin 9) → the tessellation DOMAIN stage, scope "ds" (see
    // dsStage). Emitted with the fragment's context, so a texture or parameter it
    // reads takes the fragment's slot: both stages read one binding table. A UI
    // material ignores the pin, a widget quad is never tessellated. Unconnected,
    // nothing here touches `c`, so every other output stays byte-identical. ──
    std::string dispStatements;
    if (!uiDomain && connectedThroughSwitches(c, graph, out->id, kMatOutputDisplacementPin))
    {
        Scope ds;
        ds.g   = &graph;
        ds.key = "ds";
        const size_t mark = c.body.size();
        const std::string dispExpr = inputExpr(c, ds, *out, kMatOutputDisplacementPin, F::Float);
        dispStatements = c.body.substr(mark) + "    float heDisp = " + dispExpr + ";\n";
        c.body.resize(mark); // the displacement statements belong to the domain stage only
    }

    // RVT on: this shader is the part after the Read node, so the parameters, switches and textures that only the pages
    // (everything before a Write node) read are not in its text. They are the material's own all the same: the instance panel
    // lists the parameters and an instance overrides them, the page driver reads them, and what a material names as its
    // textures is how the GI and the asset scan find its arrays. They get their slots after the live ones and the text never
    // indexes them. (The consumer the page driver draws is cut from the live part alone, so it binds none of the arrays.)
    if (!rvtInline && !uiDomain)
        for (const MatGraphNode& wn : graph.nodes)
        {
            if (wn.type != MatNodeType::RvtWrite) continue;
            for (const MatGraphLink& wl : graph.links)
            {
                if (wl.dstNode != wn.id) continue;
                for (int id : matGraphDependencies(graph, wl.srcNode))
                {
                    const MatGraphNode* dn = graph.findNode(id);
                    if (!dn) continue;
                    switch (dn->type)
                    {
                        case MatNodeType::ParamFloat: paramSlot(c, *dn, MatParamKind::Float); break;
                        case MatNodeType::ParamColor: paramSlot(c, *dn, MatParamKind::Color); break;
                        case MatNodeType::ParamVec2:  paramSlot(c, *dn, MatParamKind::Vec2);  break;
                        case MatNodeType::ParamVec4:  paramSlot(c, *dn, MatParamKind::Vec4);  break;
                        case MatNodeType::ParamBool:  paramSlot(c, *dn, MatParamKind::Bool);  break;
                        case MatNodeType::StaticSwitch:
                        {
                            const std::string swName = dn->s.empty() ? ("switch_" + std::to_string(dn->id)) : dn->s;
                            bool on = dn->p[0] > 0.5f;
                            if (c.switchOv)
                                if (auto it = c.switchOv->find(swName); it != c.switchOv->end()) on = it->second;
                            bool seen = false;
                            for (const auto& sw : c.switches) seen = seen || sw.first == swName;
                            if (!seen) c.switches.push_back({ swName, on });
                            break;
                        }
                        default:
                            if (matNodeSamplesTexture(dn->type))
                                textureSampler(c, *dn, dn->type == MatNodeType::TextureArraySample
                                                    || dn->type == MatNodeType::NormalMapArraySample
                                                    || dn->type == MatNodeType::TextureArrayBombSample
                                                    || dn->type == MatNodeType::NormalMapArrayBombSample);
                            break;
                    }
                }
            }
        }

    uint32_t arrayMask = 0;
    std::string src = emitDeclarations(c, uiDomain, /*domainStage=*/false, arrayMask);
    if (!dispStatements.empty())
    {
        // The settings ride along as the first line (matSplitDisplacement), so the
        // asset needs one field for all of it and a changed setting is new text.
        const MatTessSettings t = matSanitizeTess(out->tess);
        uint32_t dsArrayMask = 0; // same slots, same mask as the fragment's
        gen.displacementBody = "// heTess " + fmtF(t.maxFactor) + " " + fmtF(t.fadeNear) + " "
                             + fmtF(t.fadeFar) + " " + fmtF(t.maxDisplacement) + "\n"
                             + emitDeclarations(c, /*uiDomain=*/false, /*domainStage=*/true, dsArrayMask)
                             + "// heDispBody\n" + dispStatements;
    }
    src += "void main() {\n";
    if (c.usesWorldParts)
        // World Position in two parts (EmitCtx::outOrg). heOrgS is a point near the camera that every pixel of the frame
        // agrees on and that moves only every 256 m; vWorldLo + (vWorldHi - heOrgS) is the position relative to it, with
        // the bits a millimetre needs (the difference of the two large numbers first: it is exact). heOrg is the rest.
        src += "    vec3 heOrgS = floor(heLight.camPos.xyz / 256.0 + 0.5) * 256.0;\n"
               "    vec3 heRel = vWorldLo + (vWorldHi - heOrgS);\n"
               "    vec3 heOrg = heOrgS + heLight.worldOrigin.xyz;\n";
    if (c.usesBack)
        // Seen from behind? Not gl_FrontFacing: meshes have no guaranteed winding (nothing culls), a mirrored transform flips it.
        // The mesh's normal has to look away from the camera AND lie on the far side of the triangle (heSide is the triangle's
        // normal up to its sign, which cancels). The first alone also holds at the outline of a closed smooth mesh, which stays
        // as it is. Up here, ahead of every discard and branch, because it takes derivatives.
        // shortcut: no turn under an orthographic camera (clip w is 1 everywhere): its position is not where the view comes
        // from and may lie behind the picture; upgrade when the shaders get the view axis for V as well.
        src += "    vec3 heToCam = heLight.camPos.xyz - vWorldPos;\n"
               "    vec3 heSide = cross(dFdx(vWorldLo), dFdy(vWorldLo));\n"
               "    bool heBack = abs(gl_FragCoord.w - 1.0) > 1e-5 && dot(vNormal, heToCam) < 0.0\n"
               "        && dot(vNormal, heSide) * dot(heSide, heToCam) < 0.0;\n";
    src += c.body;
    // Masked: the "< cutoff → discard" statement is already in c.body (emitted
    // ahead of BaseColor/Metallic/.../Normal, above) — hard-edged holes, opaque pass.
    src += "    vec3 heN = " + normalExpr + ";\n";

    // The declarations + body + masked-discard + heN prologue is IDENTICAL for
    // both variants; only the emit tail below differs. Snapshot it here so the
    // G-buffer variant can never drift from the forward one.
    const std::string common = std::move(src);

    // The array mask goes right under #version (matGlslTextureArrayMask reads it
    // there), and only when there IS an array slot: every other graph keeps its
    // exact old text.
    const std::string kVersionLine = "#version 450\n";
    auto withArrayMask = [&](const std::string& h) {
        if (!arrayMask) return h;
        return kVersionLine + "// heTexArrays " + std::to_string(arrayMask) + "\n"
             + h.substr(kVersionLine.size());
    };

    src = withArrayMask(header) + common;
    if (lit && blendMode == (int)MatBlendMode::Translucent)
        // The GI-reflection trace belongs to the opaque surface behind a translucent
        // fragment (see heSkipGIReflTrace in the lighting preamble).
        src += "    heSkipGIReflTrace = true;\n";
    if (lit)
        // Aerial perspective wraps the WHOLE lit colour (emissive included), the
        // same place the built-in scene shaders apply it — without it a distant
        // graph material stayed saturated while everything around it faded into
        // the horizon. UNLIT output is deliberately left alone: there "unlit"
        // means "my colour, verbatim".
        // Translucent surfaces are drawn AFTER the volumetric-fog Apply pass (which fogs
        // the opaque scene + sky), so they read the froxel volume themselves:
        // heApplyFogT. It is heApplyFog (the analytic fog) wherever no volume is bound.
        src += std::string("    oColor = vec4(")
             + (blendMode == (int)MatBlendMode::Translucent ? "heApplyFogT" : "heApplyFog")
             + "(heLitP(" + base + ", heN, " + met + ", " + rough
             + ", vWorldPos, " + spec + ", " + ao + ") + "
             + emis + ", vWorldPos), " + opacity + ");\n";
    else
        src += "    oColor = vec4(" + base + " + " + emis + ", " + opacity + ");\n";
    src += "}\n";

    // ── Deferred G-buffer tail: the SAME expression variables, written to MRT
    // instead of being lit (heOctEncode comes from the injected lighting
    // preamble, exactly like heLitP in the forward tail). Unlit materials write
    // base+emis as pure emissive with metallic=1 / specular=0 / black base, so
    // the resolve's heLitP contributes nothing and the colour passes through.
    // A UI material is never deferred — it is drawn in screen space after the
    // G-buffer has long been resolved — so it gets no G-buffer variant at all
    // rather than one that writes nonsense into the scene's normals.
    std::string gb = uiDomain ? std::string() : withArrayMask(headerGB) + common;
    if (uiDomain) { /* no G-buffer tail */ }
    else if (lit)
        gb += "    oGB0 = vec4(" + base + ", " + met + ");\n"
              "    oGB1 = vec4(heOctEncode(normalize(heN)) * 0.5 + 0.5, " + rough + ", " + spec + ");\n"
              "    oGB2 = vec4(" + emis + ", " + ao + ");\n";
    else
        gb += "    oGB0 = vec4(0.0, 0.0, 0.0, 1.0);\n"
              "    oGB1 = vec4(heOctEncode(normalize(heN)) * 0.5 + 0.5, 1.0, 0.0);\n"
              "    oGB2 = vec4(" + base + " + " + emis + ", 1.0);\n";
    if (!uiDomain)
    {
        gb += "    oGB3 = vec4(gl_FragCoord.z, 0.0, 0.0, 0.0);\n";
        gb += "}\n";
    }

    // No clamp here any more: the kMatMaxParams budget is enforced in paramSlot(),
    // BEFORE emission, so an over-budget node bakes its default instead of indexing
    // past the UBO array. Clamping afterwards (what this used to do) shrank the
    // uploaded layout but left the already-emitted heParams.v[16+] reads in the
    // shader — an out-of-bounds index. c.params can no longer exceed kMatMaxParams.
    gen.glsl        = std::move(src);
    gen.glslGBuffer = std::move(gb);
    gen.params   = std::move(c.params);
    gen.textures = std::move(c.textures);
    gen.textureArrayMask = arrayMask;
    gen.switches  = std::move(c.switches);
    gen.blendMode = static_cast<uint8_t>(blendMode);
    gen.domain    = static_cast<uint8_t>(domain);
    gen.sortPriority = static_cast<int8_t>(std::clamp(out->sortPriority, static_cast<int>(kMatMinSortPriority),
                                                      static_cast<int>(kMatMaxSortPriority)));
    gen.layerNames = std::move(c.layerNames);
    return gen;
}

uint32_t matGlslTextureArrayMask(const std::string& glsl)
{
    // Exactly where generateFragment puts it: the second line.
    static const std::string kTag = "#version 450\n// heTexArrays ";
    if (glsl.compare(0, kTag.size(), kTag) != 0) return 0;
    uint32_t mask = 0;
    for (size_t i = kTag.size(); i < glsl.size() && glsl[i] >= '0' && glsl[i] <= '9'; ++i)
        mask = mask * 10 + static_cast<uint32_t>(glsl[i] - '0');
    return mask & ((1u << kMatMaxGraphTextures) - 1);
}

MatTessSettings matSanitizeTess(const MatTessSettings& t)
{
    const MatTessSettings def;
    auto finite = [](float v, float d) { return std::isfinite(v) ? v : d; };
    MatTessSettings s;
    s.maxFactor       = std::clamp(finite(t.maxFactor, def.maxFactor), 1.0f, kMatTessMaxFactor);
    s.fadeNear        = std::max(finite(t.fadeNear, def.fadeNear), 0.0f);
    s.fadeFar         = std::max(finite(t.fadeFar, def.fadeFar), s.fadeNear + 0.01f);
    s.maxDisplacement = std::max(finite(t.maxDisplacement, def.maxDisplacement), 0.0f);
    return s;
}

bool matSplitDisplacement(const std::string& disp, MatTessSettings& tess,
                          std::string& declarations, std::string& statements)
{
    static const std::string kHead = "// heTess ";
    static const std::string kBody = "// heDispBody\n";
    if (disp.compare(0, kHead.size(), kHead) != 0) return false;
    const size_t eol = disp.find('\n');
    const size_t body = disp.find(kBody);
    if (eol == std::string::npos || body == std::string::npos || body < eol) return false;
    const std::string line = disp.substr(kHead.size(), eol - kHead.size());
    float v[4];
    const char* p = line.c_str();
    for (float& f : v)
    {
        char* end = nullptr;
        f = std::strtof(p, &end);
        if (end == p) return false;
        p = end;
    }
    MatTessSettings t;
    t.maxFactor = v[0]; t.fadeNear = v[1]; t.fadeFar = v[2]; t.maxDisplacement = v[3];
    tess         = matSanitizeTess(t);
    declarations = disp.substr(eol + 1, body - eol - 1);
    statements   = disp.substr(body + kBody.size());
    return statements.find("heDisp") != std::string::npos;
}

bool matGlslUsesTime(const std::string& glsl)
{
    return glsl.find("heLight.sunDir.w") != std::string::npos;
}

const char* matDomainName(MatDomain d)
{
    return d == MatDomain::UserInterface ? "User Interface" : "Surface";
}

std::string generateFragmentGlsl(const MaterialGraph& graph)
{
    return generateFragment(graph, {}).glsl;
}

// ── JSON ───────────────────────────────────────────────────────────────────────
// The item writers/readers come first; the document ones are assembled from
// them, so the per-item form collaboration sends (CollabDocSync) and the on-disk
// form cannot drift apart.
namespace
{
nlohmann::json matNodeToJsonObj(const MatGraphNode& n)
{
    nlohmann::json jn = { { "id", n.id }, { "type", matNodeDesc(n.type).name },
                          { "p", { n.p[0], n.p[1], n.p[2], n.p[3] } },
                          { "x", n.x }, { "y", n.y } };
    if (!n.s.empty())       jn["s"]  = n.s;
    if (!n.group.empty())   jn["g"]  = n.group;   // param metadata (optional keys)
    if (!n.tooltip.empty()) jn["tt"] = n.tooltip;
    // Tessellation settings (Output node): only when they differ from the defaults,
    // so every graph saved before them keeps its exact JSON.
    if (n.type == MatNodeType::Output && n.tess != MatTessSettings{})
        jn["tess"] = { { "max", n.tess.maxFactor }, { "near", n.tess.fadeNear },
                       { "far", n.tess.fadeFar }, { "maxDisp", n.tess.maxDisplacement } };
    // The translucent sort priority (Output node): only when set, for the same reason.
    if (n.type == MatNodeType::Output && n.sortPriority != 0)
        jn["sortPriority"] = n.sortPriority;
    return jn;
}

// False = unknown node type (removed from the standard library), which the
// document loader skips and the delta layer ignores.
bool matNodeFromJsonObj(const nlohmann::json& jn, MatGraphNode& n)
{
    const MatNodeDesc* d = matNodeDescByName(jn.value("type", ""));
    if (!d) return false;
    n.id   = jn.value("id", 0);
    n.type = d->type;
    if (auto p = jn.find("p"); p != jn.end() && p->is_array())
        for (size_t i = 0; i < 4 && i < p->size(); ++i) n.p[i] = (*p)[i].get<float>();
    n.s       = jn.value("s", std::string());
    n.group   = jn.value("g", std::string());
    n.tooltip = jn.value("tt", std::string());
    if (auto t = jn.find("tess"); t != jn.end() && t->is_object())
    {
        const MatTessSettings def;
        auto num = [&](const char* k, float d) {
            const auto it = t->find(k);
            return (it != t->end() && it->is_number()) ? it->get<float>() : d;
        };
        n.tess.maxFactor       = num("max", def.maxFactor);
        n.tess.fadeNear        = num("near", def.fadeNear);
        n.tess.fadeFar         = num("far", def.fadeFar);
        n.tess.maxDisplacement = num("maxDisp", def.maxDisplacement);
    }
    if (auto sp = jn.find("sortPriority"); sp != jn.end() && sp->is_number())
        n.sortPriority = std::clamp(sp->get<int>(), static_cast<int>(kMatMinSortPriority), static_cast<int>(kMatMaxSortPriority));
    n.x = jn.value("x", 0.0f);
    n.y = jn.value("y", 0.0f);
    // Migration: UV gained tiling params (p[0..1]) after these graphs were
    // authored, where p was all-zero. Zero tiling would collapse every UV to
    // the offset — read a legacy node as the identity it used to be.
    if (n.type == MatNodeType::UV && n.p[0] == 0.0f && n.p[1] == 0.0f)
    { n.p[0] = 1.0f; n.p[1] = 1.0f; }
    return true;
}

nlohmann::json matCommentToJsonObj(const MatGraphComment& cm)
{
    return { { "id", cm.id }, { "t", cm.text }, { "x", cm.x }, { "y", cm.y },
             { "w", cm.w }, { "h", cm.h } };
}

void matCommentFromJsonObj(const nlohmann::json& jc, MatGraphComment& cm)
{
    cm.id   = jc.value("id", 0);
    cm.text = jc.value("t", std::string());
    cm.x = jc.value("x", 0.0f); cm.y = jc.value("y", 0.0f);
    cm.w = jc.value("w", 260.0f); cm.h = jc.value("h", 180.0f);
}
} // namespace

std::string materialGraphToJson(const MaterialGraph& graph)
{
    nlohmann::json j;
    j["version"] = kMatGraphVersion;
    j["nextId"]  = graph.nextId;
    // Each key is looked up once, and only when there is something to put in it: an
    // empty list leaves its key out of the document (it is not written as []).
    if (!graph.nodes.empty())
    {
        nlohmann::json& jnodes = j["nodes"];
        for (const auto& n : graph.nodes)
            jnodes.push_back(matNodeToJsonObj(n));
    }
    if (!graph.links.empty())
    {
        nlohmann::json& jlinks = j["links"];
        for (const auto& l : graph.links) // OBJECT link form — see GraphJson.h
            jlinks.push_back(HE::graph::linkToObject(l.srcNode, l.srcPin, l.dstNode, l.dstPin));
    }
    // Editor-only comment boxes. Older parsers ignore the extra key (forward-compatible);
    // absent key → no comments (backward-compatible).
    if (!graph.comments.empty())
    {
        nlohmann::json& jcomments = j["comments"];
        for (const auto& cm : graph.comments)
            jcomments.push_back(matCommentToJsonObj(cm));
    }
    return j.dump();
}

// ── Item-level JSON, public (collaboration addresses single items) ──────────
std::string matNodeToJson(const MatGraphNode& n)       { return matNodeToJsonObj(n).dump(); }
std::string matCommentToJson(const MatGraphComment& c) { return matCommentToJsonObj(c).dump(); }

bool matNodeFromJson(const std::string& json, MatGraphNode& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    MatGraphNode n;
    if (!matNodeFromJsonObj(j, n)) return false;
    out = n;
    return true;
}

bool matCommentFromJson(const std::string& json, MatGraphComment& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    matCommentFromJsonObj(j, out);
    return true;
}

bool materialGraphFromJson(const std::string& json, MaterialGraph& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    MaterialGraph g;
    g.nextId = j.value("nextId", 1);
    for (const auto& jn : j.value("nodes", nlohmann::json::array()))
    {
        MatGraphNode n;
        if (!matNodeFromJsonObj(jn, n)) continue;   // unknown node type
        g.nodes.push_back(n);
        HE::graph::bumpNextId(g.nextId, n.id);
    }
    // v1 → v2: Specular was inserted at Output pin 2 and Ambient Occlusion at
    // pin 7, shifting everything after them. Links are stored by pin INDEX, so
    // a v1 graph read as-is would rewire Roughness→Specular, Emissive→Roughness,
    // and so on. Remap the Output node's INPUT pins on the way in.
    const int fileVersion = j.value("version", 1);
    const bool remapOutput = fileVersion < 2;
    std::vector<int> outputNodeIds;
    if (remapOutput)
        for (const auto& n : g.nodes)
            if (n.type == MatNodeType::Output) outputNodeIds.push_back(n.id);
    auto isOutputNode = [&](int id) {
        return std::find(outputNodeIds.begin(), outputNodeIds.end(), id) != outputNodeIds.end();
    };
    // old index → new index (old: base, metal, rough, emis, opacity, normal, wpo)
    static const int kV1ToV2[7] = {
        kMatOutputBaseColorPin, kMatOutputMetallicPin, kMatOutputRoughnessPin,
        kMatOutputEmissivePin,  kMatOutputOpacityPin,  kMatOutputNormalPin,
        kMatOutputWPOPin };

    for (const auto& jl : j.value("links", nlohmann::json::array()))
    {
        MatGraphLink l;
        HE::graph::linkFromObject(jl, l.srcNode, l.srcPin, l.dstNode, l.dstPin);
        if (remapOutput && isOutputNode(l.dstNode) &&
            l.dstPin >= 0 && l.dstPin < 7)
            l.dstPin = kV1ToV2[l.dstPin];
        g.links.push_back(l);
    }
    for (const auto& jc : j.value("comments", nlohmann::json::array()))
    {
        MatGraphComment cm;
        matCommentFromJsonObj(jc, cm);
        HE::graph::bumpNextId(g.nextId, cm.id);
        g.comments.push_back(std::move(cm));
    }
    out = std::move(g);
    return true;
}

// ─── matGraphApproxSurface (see the header for the contract) ─────────────────
namespace
{
const MatGraphLink* approxFindLink(const MaterialGraph& g, int dstNode, int dstPin)
{
    for (const MatGraphLink& l : g.links)
        if (l.dstNode == dstNode && l.dstPin == dstPin) return &l;
    return nullptr;
}

bool approxFoldNode(const MaterialGraph& g, int nodeId, int depth, float out[4],
                    const std::map<std::string, bool>* sw);

// Analytic means of the procedural generators (MaterialShaderLibrary's noise
// helpers). Folding them to their average instead of failing is what keeps the
// ubiquitous `Colour × Noise` mottling chain from collapsing the WHOLE pin to
// white: heHash21/heHash31 are uniform on [0,1) → mean 0.5, and heFbm/heFbm3
// sum four octaves with amplitudes 0.5+0.25+0.125+0.0625 = 0.9375, so their
// mean is 0.9375 × 0.5. Checker emits 0 or 1 in equal measure.
constexpr float kApproxNoiseMean   = 0.5f;
constexpr float kApproxFbmMean     = 0.46875f;
constexpr float kApproxCheckerMean = 0.5f;

// a / b; a divisor too close to zero folds to 0 instead of Inf/NaN.
float approxSafeDivide(float a, float b) { return std::abs(b) > 1e-8f ? a / b : 0.0f; }

// Fold one INPUT pin: linked → fold the source node, unconnected → the pin's
// registry default (splat — the same coercion codegen applies to scalars).
bool approxFoldInput(const MaterialGraph& g, const MatGraphNode& node, int pin,
                     int depth, float out[4], const std::map<std::string, bool>* sw)
{
    if (const MatGraphLink* l = approxFindLink(g, node.id, pin))
        return approxFoldNode(g, l->srcNode, depth, out, sw);
    const MatNodeDesc& d = matNodeDesc(node.type);
    const float def = (pin >= 0 && pin < (int)d.inputs.size()) ? d.inputs[pin].def : 0.0f;
    out[0] = out[1] = out[2] = out[3] = def;
    return true;
}

// Fold a Landscape Layer Blend's layer inputs, ONE colour each (index = weightmap
// channel). `foldedMask` bit k = layer k folded; an UNCONNECTED layer is not
// authored at all and never counts, so it stays out of both the mask and any
// average built from these.
int approxFoldLayers(const MaterialGraph& g, const MatGraphNode& n, int depth,
                     float layers[kMatMaxLandscapeLayers][4], uint32_t& foldedMask,
                     const std::map<std::string, bool>* sw)
{
    const std::vector<std::string> names = matLandscapeLayerNames(n.s);
    const int count = std::min((int)names.size(), kMatMaxLandscapeLayers);
    foldedMask = 0;
    for (int i = 0; i < count; ++i)
    {
        for (int k = 0; k < 4; ++k) layers[i][k] = 0.0f;
        if (!approxFindLink(g, n.id, i)) continue;  // unconnected → not authored
        if (approxFoldInput(g, n, i, depth + 1, layers[i], sw))
            foldedMask |= (1u << i);
    }
    return count;
}

// The shader weights the layers by the terrain's painted weightmap — per-texel
// data no CPU fold can see — so the flat average over the AUTHORED layers is the
// honest per-instance answer. All-unfoldable → false (the caller keeps its
// default). Consumers that DO know the paint (giInstanceSurface, via the
// terrain's average weights) re-blend MatApproxSurface::layerColor instead.
bool approxFoldLayerBlend(const MaterialGraph& g, const MatGraphNode& n, int depth,
                          float out[4], const std::map<std::string, bool>* sw)
{
    float layers[kMatMaxLandscapeLayers][4];
    uint32_t mask = 0;
    const int count = approxFoldLayers(g, n, depth, layers, mask, sw);
    float acc[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    int   folded = 0;
    for (int i = 0; i < count; ++i)
    {
        if (!(mask & (1u << i))) continue;
        for (int k = 0; k < 4; ++k) acc[k] += layers[i][k];
        ++folded;
    }
    if (folded == 0) return false;
    for (int k = 0; k < 4; ++k) out[k] = acc[k] / static_cast<float>(folded);
    return true;
}

bool approxFoldNode(const MaterialGraph& g, int nodeId, int depth, float out[4],
                    const std::map<std::string, bool>* sw)
{
    if (depth > 32) return false; // cycle/degenerate guard
    const MatGraphNode* n = g.findNode(nodeId);
    if (!n) return false;
    float a[4], b[4], t[4];
    switch (n->type)
    {
    case MatNodeType::ConstFloat:
    case MatNodeType::ConstBool:
    case MatNodeType::ParamFloat:  // Param values fold from the node DEFAULT —
    case MatNodeType::ParamBool:   // live values go through MatApproxSurface::*Param
        out[0] = out[1] = out[2] = out[3] = n->p[0];
        return true;
    case MatNodeType::ConstColor:
    case MatNodeType::ParamColor:
        out[0] = n->p[0]; out[1] = n->p[1]; out[2] = n->p[2]; out[3] = 1.0f;
        return true;
    case MatNodeType::ConstVec2:
    case MatNodeType::ParamVec2:
        out[0] = n->p[0]; out[1] = n->p[1]; out[2] = 0.0f; out[3] = 0.0f;
        return true;
    case MatNodeType::ConstVec4:
    case MatNodeType::ParamVec4:
        for (int k = 0; k < 4; ++k) out[k] = n->p[k];
        return true;
    case MatNodeType::Reroute:
        return approxFoldInput(g, *n, 0, depth + 1, out, sw);
    case MatNodeType::StaticSwitch:
    {
        // Same resolution as codegen: the override map beats the node default,
        // and only the TAKEN input folds (pin 0 = True, 1 = False) — a switch
        // instance's reflected colour follows its permutation.
        const std::string swName = n->s.empty()
            ? ("switch_" + std::to_string(n->id)) : n->s;
        bool on = n->p[0] > 0.5f;
        if (sw)
            if (auto it = sw->find(swName); it != sw->end()) on = it->second;
        return approxFoldInput(g, *n, on ? 0 : 1, depth + 1, out, sw);
    }
    case MatNodeType::OneMinus:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw)) return false;
        for (int k = 0; k < 4; ++k) out[k] = 1.0f - a[k];
        return true;
    case MatNodeType::Saturate:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw)) return false;
        for (int k = 0; k < 4; ++k) out[k] = std::clamp(a[k], 0.0f, 1.0f);
        return true;
    case MatNodeType::Add:
    case MatNodeType::Subtract:
    case MatNodeType::Multiply:
    case MatNodeType::Divide:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw)) return false;
        for (int k = 0; k < 4; ++k)
            out[k] = n->type == MatNodeType::Add      ? a[k] + b[k]
                   : n->type == MatNodeType::Subtract ? a[k] - b[k]
                   : n->type == MatNodeType::Multiply ? a[k] * b[k]
                   : approxSafeDivide(a[k], b[k]);
        return true;
    case MatNodeType::Lerp:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw) ||
            !approxFoldInput(g, *n, 2, depth + 1, t, sw)) return false;
        for (int k = 0; k < 4; ++k) out[k] = a[k] + (b[k] - a[k]) * t[0];
        return true;
    case MatNodeType::Absolute:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw)) return false;
        for (int k = 0; k < 4; ++k) out[k] = std::abs(a[k]);
        return true;
    case MatNodeType::Fract:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw)) return false;
        for (int k = 0; k < 4; ++k) out[k] = a[k] - std::floor(a[k]);
        return true;
    // Scalar-result nodes: codegen coerces their inputs to float (component .x)
    // and the single result splats on the way out — the fold mirrors both.
    case MatNodeType::Power:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw)) return false;
        out[0] = out[1] = out[2] = out[3] = std::pow(std::max(a[0], 0.0f), b[0]);
        return true;
    case MatNodeType::Sine:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw)) return false;
        out[0] = out[1] = out[2] = out[3] = std::sin(a[0]);
        return true;
    case MatNodeType::Step:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw)) return false;
        out[0] = out[1] = out[2] = out[3] = (b[0] < a[0]) ? 0.0f : 1.0f;
        return true;
    case MatNodeType::Smoothstep:
    {
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw) ||
            !approxFoldInput(g, *n, 2, depth + 1, t, sw)) return false;
        const float den = b[0] - a[0];
        const float x   = std::abs(den) > 1e-8f
            ? std::clamp((t[0] - a[0]) / den, 0.0f, 1.0f) : 0.0f;
        out[0] = out[1] = out[2] = out[3] = x * x * (3.0f - 2.0f * x);
        return true;
    }
    case MatNodeType::Combine3:
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw) ||
            !approxFoldInput(g, *n, 2, depth + 1, t, sw)) return false;
        out[0] = a[0]; out[1] = b[0]; out[2] = t[0]; out[3] = 1.0f;
        return true;
    case MatNodeType::CombineRGBA:
    {
        float w[4];
        if (!approxFoldInput(g, *n, 0, depth + 1, a, sw) ||
            !approxFoldInput(g, *n, 1, depth + 1, b, sw) ||
            !approxFoldInput(g, *n, 2, depth + 1, t, sw) ||
            !approxFoldInput(g, *n, 3, depth + 1, w, sw)) return false;
        out[0] = a[0]; out[1] = b[0]; out[2] = t[0]; out[3] = w[0];
        return true;
    }
    // Procedural generators: their analytic mean (see the k*Mean constants).
    // Noise Texture's two pins (vec3(v) and v) are the same scalar, so the
    // splat is right for whichever pin the consumer read.
    case MatNodeType::ValueNoise:
        out[0] = out[1] = out[2] = out[3] = kApproxNoiseMean;
        return true;
    case MatNodeType::Fbm:
    case MatNodeType::NoiseTexture:
        out[0] = out[1] = out[2] = out[3] = kApproxFbmMean;
        return true;
    // No splat fits all three pins (a value and two slopes of mean 0): not folded.
    case MatNodeType::FbmGrad:
        return false;
    case MatNodeType::Checker:
        out[0] = out[1] = out[2] = out[3] = kApproxCheckerMean;
        return true;
    case MatNodeType::LandscapeLayerBlend:
        return approxFoldLayerBlend(g, *n, depth, out, sw);
    default:
        return false; // textures, per-fragment inputs … cannot fold
    }
}

// Real source of an Output input pin (nullptr = unconnected): Reroutes are
// skipped, StaticSwitches follow their TAKEN input — so a Param behind a
// switch still resolves to a live slot for the winning permutation.
const MatGraphNode* approxSource(const MaterialGraph& g, int dstNode, int dstPin,
                                 const std::map<std::string, bool>* sw)
{
    for (int guard = 0; guard < 32; ++guard)
    {
        const MatGraphLink* l = approxFindLink(g, dstNode, dstPin);
        if (!l) return nullptr;
        const MatGraphNode* n = g.findNode(l->srcNode);
        if (!n) return nullptr;
        if (n->type == MatNodeType::Reroute) { dstNode = n->id; dstPin = 0; continue; }
        if (n->type == MatNodeType::StaticSwitch)
        {
            const std::string swName = n->s.empty()
                ? ("switch_" + std::to_string(n->id)) : n->s;
            bool on = n->p[0] > 0.5f;
            if (sw)
                if (auto it = sw->find(swName); it != sw->end()) on = it->second;
            dstNode = n->id; dstPin = on ? 0 : 1;
            continue;
        }
        return n;
    }
    return nullptr;
}
} // namespace

// ── The same pins with their TEXTURE kept (MatGiTexture.h) ───────────────────
namespace
{
// value = sample * mul + add; without a texture `add` alone. A scalar sits in all four lanes.
struct TexFold
{
    const MatGraphNode* tex = nullptr;
    MatGiTexture        t;                              // uv, channel, slice, meanOnly
    float mul[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    float add[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    std::string param;                                  // a colour parameter multiplied on, by name
    void scale(const float k[4]) { for (int i = 0; i < 4; ++i) { mul[i] *= k[i]; add[i] *= k[i]; } }
    void shift(const float k[4], float sign) { for (int i = 0; i < 4; ++i) add[i] += k[i] * sign; }
};

// The texture's UV as scale + offset on the mesh UV. An unwired Texture Sample UV is 0 (one texel, as the
// shader reads it); the array and bombing nodes fall back to the mesh UV.
void texFoldUv(const MaterialGraph& g, const MatGraphNode& n, int depth, MatGiTexture& t,
               const std::map<std::string, bool>* sw)
{
    const MatGraphLink* l = approxFindLink(g, n.id, 0);
    if (!l)
    {
        if (n.type == MatNodeType::TextureSample) t.uv[0] = t.uv[1] = 0.0f;
        return;
    }
    float s[4] = { 1.0f, 1.0f, 0.0f, 0.0f };   // what the chain so far does to its input
    for (int guard = 0; l && guard < 32; ++guard)
    {
        const MatGraphNode* u = g.findNode(l->srcNode);
        if (!u) break;
        float k[4];
        if (u->type == MatNodeType::UV)
        {
            t.uv[0] = u->p[0] * s[0]; t.uv[1] = u->p[1] * s[1];
            t.uv[2] = u->p[2] * s[0] + s[2]; t.uv[3] = u->p[3] * s[1] + s[3];
            return;
        }
        if (u->type == MatNodeType::Reroute || u->type == MatNodeType::Panner) // a scrolling texture: where it starts
        {
            l = approxFindLink(g, u->id, 0);
            continue;
        }
        if (u->type == MatNodeType::Multiply || u->type == MatNodeType::Add)
        {
            const bool aConst = approxFoldInput(g, *u, 0, depth + 1, k, sw);
            if (!aConst && !approxFoldInput(g, *u, 1, depth + 1, k, sw)) break;
            if (u->type == MatNodeType::Add) { s[2] += k[0] * s[0]; s[3] += k[1] * s[1]; }
            else                             { s[0] *= k[0]; s[1] *= k[1]; }
            l = approxFindLink(g, u->id, aConst ? 1 : 0);
            continue;
        }
        if (approxFoldNode(g, u->id, depth + 1, k, sw)) // a constant UV: one texel
        {
            t.uv[0] = t.uv[1] = 0.0f;
            t.uv[2] = k[0] * s[0] + s[2]; t.uv[3] = k[1] * s[1] + s[3];
            return;
        }
        break;
    }
    t.meanOnly = 1; // world position, screen position ...: nothing a hit's mesh UV can answer
}

bool texFoldNode(const MaterialGraph& g, int nodeId, int srcPin, int depth, TexFold& out,
                 const std::map<std::string, bool>* sw);

bool texFoldInput(const MaterialGraph& g, const MatGraphNode& n, int pin, int depth, TexFold& out,
                  const std::map<std::string, bool>* sw)
{
    if (const MatGraphLink* l = approxFindLink(g, n.id, pin))
        return texFoldNode(g, l->srcNode, l->srcPin, depth, out, sw);
    return approxFoldInput(g, n, pin, depth, out.add, sw); // the pin's default
}

// One lane of a colour on all four, as a Float pin or Split RGBA takes it.
void texFoldLane(TexFold& f, int lane)
{
    if (f.tex && f.t.channel == 0) f.t.channel = static_cast<uint8_t>(lane + 1);
    const float m = f.mul[lane], a = f.add[lane];
    for (int i = 0; i < 4; ++i) { f.mul[i] = m; f.add[i] = a; }
}

bool texFoldNode(const MaterialGraph& g, int nodeId, int srcPin, int depth, TexFold& out,
                 const std::map<std::string, bool>* sw)
{
    if (depth > 32) return false;
    const MatGraphNode* n = g.findNode(nodeId);
    if (!n) return false;
    if (approxFoldNode(g, nodeId, depth, out.add, sw)) return true;   // no texture in there

    TexFold a, b, t;
    switch (n->type)
    {
    case MatNodeType::TextureSample:
    case MatNodeType::TextureBombSample:
    case MatNodeType::TextureArraySample:
    case MatNodeType::TextureArrayBombSample:
        out.tex = n;
        out.t.channel = srcPin == 1 ? 4 : 0;
        texFoldUv(g, *n, depth, out.t, sw);
        if (n->type == MatNodeType::TextureArraySample || n->type == MatNodeType::TextureArrayBombSample)
        {
            float s[4];
            if (approxFoldInput(g, *n, 1, depth + 1, s, sw)) out.t.slice = static_cast<uint8_t>(std::clamp(s[0] + 0.5f, 0.0f, 255.0f));
        }
        return true;
    case MatNodeType::VertexColor: // the object's tint, which the consumer multiplies on anyway
        for (float& v : out.add) v = 1.0f;
        return true;
    case MatNodeType::Reroute:
    case MatNodeType::Saturate:    // a texture is in 0..1 already
    case MatNodeType::Absolute:
    case MatNodeType::Power:       // contrast is lost, the picture stays
        return texFoldInput(g, *n, 0, depth + 1, out, sw);
    case MatNodeType::StaticSwitch:
    {
        const auto it = sw ? sw->find(n->s.empty() ? "switch_" + std::to_string(n->id) : n->s) : std::map<std::string, bool>::const_iterator{};
        const bool on = sw && it != sw->end() ? it->second : n->p[0] > 0.5f;
        return texFoldInput(g, *n, on ? 0 : 1, depth + 1, out, sw);
    }
    case MatNodeType::OneMinus:
    {
        if (!texFoldInput(g, *n, 0, depth + 1, out, sw)) return false;
        const float neg[4] = { -1.0f, -1.0f, -1.0f, -1.0f }, one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        out.scale(neg);
        out.shift(one, 1.0f);
        return true;
    }
    case MatNodeType::SplitRGBA:
        if (!texFoldInput(g, *n, 0, depth + 1, out, sw)) return false;
        texFoldLane(out, std::clamp(srcPin, 0, 3));
        return true;
    case MatNodeType::Combine3:
    case MatNodeType::CombineRGBA:
        // Split and put back together is the common case: the colour behind the first lane.
        if (!texFoldInput(g, *n, 0, depth + 1, a, sw) || !texFoldInput(g, *n, 1, depth + 1, b, sw) || !a.tex) return false;
        out = a;
        if (b.tex == a.tex && a.t.channel == 1 && b.t.channel == 2) out.t.channel = 0;
        return true;
    case MatNodeType::LandscapeLayerBlend: // which layer lies there is the terrain's to know: the first one with a texture
        for (int i = 0; i < kMatMaxLandscapeLayers; ++i)
            if (approxFindLink(g, n->id, i) && texFoldInput(g, *n, i, depth + 1, a, sw) && a.tex) { out = a; return true; }
        return false;
    case MatNodeType::If: // (condition, then, else)
        if (texFoldInput(g, *n, 1, depth + 1, a, sw) && a.tex) { out = a; return true; }
        return texFoldInput(g, *n, 2, depth + 1, out, sw);
    case MatNodeType::Add:
    case MatNodeType::Subtract:
    case MatNodeType::Multiply:
    case MatNodeType::Divide:
    {
        const bool fa = texFoldInput(g, *n, 0, depth + 1, a, sw), fb = texFoldInput(g, *n, 1, depth + 1, b, sw);
        // A tint parameter stays live instead of being baked in at its default.
        auto tint = [&](TexFold& f, int pin) -> bool
        {
            const MatGraphNode* p = n->type == MatNodeType::Multiply && f.param.empty() ? approxSource(g, n->id, pin, sw) : nullptr;
            if (!p || (p->type != MatNodeType::ParamColor && p->type != MatNodeType::ParamVec4)) return false;
            if (f.add[0] != 0.0f || f.add[1] != 0.0f || f.add[2] != 0.0f) return false;
            f.param = p->s;
            return true;
        };
        const bool ta = fa && a.tex, tb = fb && b.tex;
        if (!ta && !tb) return false;
        // Two textures: the colour beats the scalar (an AO or dirt mask), else the first.
        const bool takeB = tb && (!ta || (a.t.channel != 0 && b.t.channel == 0));
        out = takeB ? b : a;
        const TexFold& other  = takeB ? a : b;
        const bool     otherC = takeB ? fa && !ta : fb && !tb;
        if (!otherC) return true;                       // unknown or a second texture: left out
        if (n->type == MatNodeType::Multiply)      { if (!tint(out, takeB ? 0 : 1)) out.scale(other.add); }
        else if (n->type == MatNodeType::Add)      out.shift(other.add, 1.0f);
        else if (n->type == MatNodeType::Subtract)
        {
            const float neg[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
            if (takeB) { out.scale(neg); out.shift(other.add, 1.0f); }
            else       out.shift(other.add, -1.0f);
        }
        else if (!takeB)                                // constant / texture is no `texture * k`
        {
            float inv[4];
            for (int k = 0; k < 4; ++k) inv[k] = approxSafeDivide(1.0f, other.add[k]);
            out.scale(inv);
        }
        return true;
    }
    case MatNodeType::Lerp:
    {
        const bool fa = texFoldInput(g, *n, 0, depth + 1, a, sw), fb = texFoldInput(g, *n, 1, depth + 1, b, sw),
                   ft = texFoldInput(g, *n, 2, depth + 1, t, sw);
        const bool ta = fa && a.tex, tb = fb && b.tex;
        if (!ta && !tb)
        {
            if (!fa || !fb || !ft || !t.tex) return false;
            // Two colours, the texture picks between them: linear in the texture again.
            texFoldLane(t, 0);
            out = t;
            for (int k = 0; k < 4; ++k)
            {
                const float d = b.add[k] - a.add[k];
                out.mul[k] = t.mul[k] * d;
                out.add[k] = a.add[k] + t.add[k] * d;
            }
            return true;
        }
        const bool  known = ft && !t.tex;
        const float w     = known ? t.add[0] : 0.0f;    // unknown blend: the first input
        const bool  takeB = tb && (!ta || w > 0.5f);
        out = takeB ? b : a;
        if ((ta && tb) || !known || !(takeB ? fa : fb)) return true;
        const float mine = takeB ? w : 1.0f - w, k[4] = { mine, mine, mine, mine };
        out.scale(k);
        out.shift(takeB ? a.add : b.add, 1.0f - mine);
        return true;
    }
    default:
        return false;
    }
}
} // namespace

MatApproxSurface matGraphApproxSurface(const MaterialGraph& g,
                                       const std::map<std::string, bool>* switchOverrides)
{
    MatApproxSurface out;
    const MatGraphNode* output = firstOutputNode(g);
    if (!output) return out;

    auto foldPin = [&](int pin, float rgb[3], std::string& param)
    {
        // Directly Param-driven (rgb-carrying kinds only — a Float param splat
        // cannot be reconstructed from a slot's raw .rgb) → live lookup.
        if (const MatGraphNode* src = approxSource(g, output->id, pin, switchOverrides);
            src && (src->type == MatNodeType::ParamColor ||
                    src->type == MatNodeType::ParamVec4))
            param = src->s;
        const MatGraphLink* l = approxFindLink(g, output->id, pin);
        float v[4];
        if (l && approxFoldNode(g, l->srcNode, 0, v, switchOverrides))
        {
            rgb[0] = v[0]; rgb[1] = v[1]; rgb[2] = v[2];
        }
        else if (!l)
        {
            const float def = matNodeDesc(MatNodeType::Output).inputs[pin].def;
            rgb[0] = rgb[1] = rgb[2] = def;
        }
        // linked but unfoldable → keep the caller-visible defaults (white/black)
    };
    foldPin(kMatOutputBaseColorPin, out.baseColor, out.baseColorParam);
    foldPin(kMatOutputEmissivePin,  out.emissive,  out.emissiveParam);
    // BaseColor straight off a Landscape Layer Blend: keep the layers SEPARATE
    // as well, so a consumer holding a specific terrain's painted weights can
    // reproduce that terrain's colour instead of the layer average above. A
    // layer that will not fold takes the average as its stand-in — the blend
    // then stays in the material's own colour range rather than jumping white.
    if (const MatGraphNode* src = approxSource(g, output->id, kMatOutputBaseColorPin,
                                               switchOverrides);
        src && src->type == MatNodeType::LandscapeLayerBlend)
    {
        float layers[kMatMaxLandscapeLayers][4];
        uint32_t mask = 0;
        out.layerCount = approxFoldLayers(g, *src, 0, layers, mask, switchOverrides);
        for (int i = 0; i < out.layerCount; ++i)
            for (int k = 0; k < 3; ++k)
                out.layerColor[i][k] = (mask & (1u << i)) ? layers[i][k] : out.baseColor[k];
        if (mask == 0) out.layerCount = 0; // nothing folded → no usable split
    }
    // Scalar pins (metallic/roughness) — constants only: the GI bounce loop
    // needs a per-instance mirror-ness, a fold-time snapshot is good enough.
    auto foldScalar = [&](int pin, float& v, bool& folds)
    {
        const MatGraphLink* l = approxFindLink(g, output->id, pin);
        float f[4];
        if (l && approxFoldNode(g, l->srcNode, 0, f, switchOverrides)) v = f[0];
        else if (!l) v = matNodeDesc(MatNodeType::Output).inputs[pin].def;
        else folds = false; // linked but unfoldable → keep the caller-visible defaults (0 / 0.5)
    };
    foldScalar(kMatOutputMetallicPin,  out.metallic,  out.metallicFolds);
    foldScalar(kMatOutputRoughnessPin, out.roughness, out.roughnessFolds);

    auto floatParam = [&](int pin)
    {
        const MatGraphNode* src = approxSource(g, output->id, pin, switchOverrides);
        return src && src->type == MatNodeType::ParamFloat ? src->s : std::string{};
    };
    out.metallicParam  = floatParam(kMatOutputMetallicPin);
    out.roughnessParam = floatParam(kMatOutputRoughnessPin);

    auto foldTex = [&](int pin, MatGiPin slot)
    {
        const MatGraphLink* l = approxFindLink(g, output->id, pin);
        TexFold f;
        if (!l || !texFoldNode(g, l->srcNode, l->srcPin, 0, f, switchOverrides) || !f.tex) return;
        if (slot == kMatGiMask) texFoldLane(f, 0);      // a Float pin
        MatGiTexture& t = out.tex[slot];
        t      = f.t;
        t.slot = f.tex->s.empty() ? MatGiTexture::kMesh : 0;
        for (int k = 0; k < 3; ++k) { t.mul[k] = f.mul[k]; t.add[k] = f.add[k]; }
        out.texPath[slot]  = f.tex->s;
        out.texParam[slot] = f.param;
    };
    foldTex(kMatOutputBaseColorPin, kMatGiBase);
    foldTex(kMatOutputEmissivePin,  kMatGiEmissive);
    if (static_cast<int>(output->p[1]) == static_cast<int>(MatBlendMode::Masked))
    {
        foldTex(kMatOutputOpacityPin, kMatGiMask);
        if (out.tex[kMatGiMask].used()) out.maskCutoff = output->p[2] > 0.0f ? output->p[2] : 0.5f;
    }
    return out;
}

bool matGiSurfaceOf(const MatApproxSurface& ap, const std::vector<std::string>& graphTexturePaths,
                    const std::vector<std::string>& graphParamNames, MatGiSurface& out)
{
    auto indexOf = [](const std::vector<std::string>& v, const std::string& s) -> int32_t
    {
        const auto it = std::find(v.begin(), v.end(), s);
        return it == v.end() ? -1 : static_cast<int32_t>(it - v.begin());
    };
    out = {};
    bool any = false;
    for (int i = 0; i < kMatGiPinCount; ++i)
    {
        MatGiTexture& t = out.tex[i];
        t = ap.tex[i];
        if (t.used() && t.slot != MatGiTexture::kMesh) t.slot = indexOf(graphTexturePaths, ap.texPath[i]);
        if (!ap.texParam[i].empty()) t.paramSlot = indexOf(graphParamNames, ap.texParam[i]);
        any = any || t.used();
    }
    if (out.tex[kMatGiMask].used()) out.maskCutoff = ap.maskCutoff;
    auto source = [&](const std::string& param, bool folds)
    {
        const int32_t slot = param.empty() ? -1 : indexOf(graphParamNames, param);
        return slot >= 0 ? slot : folds ? MatGiSurface::kFolded : MatGiSurface::kPlain;
    };
    out.metallicSlot  = source(ap.metallicParam,  ap.metallicFolds);
    out.roughnessSlot = source(ap.roughnessParam, ap.roughnessFolds);
    return any || out.metallicSlot != MatGiSurface::kFolded || out.roughnessSlot != MatGiSurface::kFolded;
}
} // namespace HE
