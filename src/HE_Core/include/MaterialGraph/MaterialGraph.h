// Material node graph — the authoring model behind a Material (M3, Unreal-style).
//
// The graph is the SOURCE OF TRUTH stored in the MaterialAsset; generateFragment()
// turns it into the canonical-GLSL fragment (the same customShaderFragGlsl the whole
// M0–M2 pipeline consumes: cross-compiled per backend, cached per hash, standard-lit via
// the heLit() preamble) plus the exposed-parameter layout (a std140 HeParams UBO the
// engine uploads per material — parameter edits never recompile the shader). Shaders are
// NOT a user-facing asset type — users only ever edit graphs; the engine generates and
// applies the shaders.
//
// Material FUNCTIONS are reusable sub-graphs stored as their own assets
// (MaterialFunctionAsset): a graph whose interface is its Function Input / Function
// Output nodes. A material references one via a FunctionCall node (s = content-relative
// asset path); codegen INLINES the function body (recursion-guarded), so functions cost
// nothing at runtime.
//
// Deliberately UI-free (lives in HE_Core): the editor's node canvas renders/edits this
// model, tests exercise codegen headlessly.
#pragma once

#include <MaterialGraph/MatGiTexture.h>
#include <MaterialGraph/MaterialParamLimits.h>   // kMatMaxParams, kMatParamFloats, kMatParamBytes
#include <Types/Defines.h> // HE_API — HorizonCore.dll uses explicit exports on Windows
#include <Types/UUID.h>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace HE
{
// Pin value types. Coercion rules in codegen: Float promotes to vectors by splat;
// vec3→vec4 appends alpha 1; vecN→vecM otherwise truncates / zero-extends.
enum class MatPinType : uint8_t { Float, Vec2, Vec3, Vec4 };

// The standard node library. Order is serialized by NAME (not enum value), so the enum
// may be reordered/extended freely.
enum class MatNodeType : uint8_t
{
    Output,        // material output: BaseColor, Metallic, Roughness, Emissive, Opacity; p[0] = lit
    ConstFloat,    // p[0] = value
    ConstColor,    // p[0..2] = rgb
    VertexColor,   // vColor (the material's baseColor tint fed through the vertex)
    NormalWS,      // normalized world-space normal
    UV,            // mesh UV (vUV)
    Time,          // engine time in seconds (heLight.sunDir.w)
    TextureSample, // texture slot 0 sampled at UV input → RGB + A
    Add, Multiply, Lerp, OneMinus, Power, Saturate, DotProduct, Sine,
    Fresnel,       // pow(1 - max(dot(N, V), 0), p[0]) with the TRUE per-pixel view direction
    Combine3,      // (x, y, z) → vec3

    WorldPos,      // world-space fragment position (vWorldPos)
    ViewDir,       // normalize(camera - worldPos)
    ParamFloat,    // named exposed parameter (s = name, p[0] = value) → HeParams uniform
    ParamColor,    // named exposed parameter (s = name, p[0..2] = rgb) → HeParams uniform
    Subtract, Divide, Absolute, Fract, Smoothstep, Step, Normalize3,
    Panner,        // UV + vec2(SpeedX, SpeedY) * time
    ValueNoise,    // value noise (UV, Scale) → float
    Fbm,           // 4-octave fractal noise (UV, Scale) → float
    Checker,       // checkerboard (UV, Scale) → float

    // ── v3: channels + functions ──
    SplitRGBA,     // vec4 → R, G, B, A
    CombineRGBA,   // (R, G, B, A) → vec4
    FnInput,       // function-graph interface: s = name, p[0] = type (0=Float 1=Vec2 2=Vec3 3=Vec4),
                   // p[1] = the value an UNCONNECTED caller pin takes, p[2] = 1 when that
                   // default is authored. The flag is what keeps the number optional: a
                   // graph written before defaults existed has p[1] = p[2] = 0 and must
                   // keep the old blanket 0.5, not silently start reading 0.
                   // One number, splatted across a vector input — a shipped effect wants
                   // "blur by 12 px" to mean something without a wire, not a per-component
                   // literal editor on an interface row.
    FnOutput,      // function-graph interface: s = name, p[0] = type; one input pin
    FunctionCall,  // s = content-relative path of the MaterialFunction asset; pins from its graph

    // ── v4: more inputs ──
    ConstVec2,      // p[0..1]
    ConstVec4,      // p[0..3]
    CameraPos,      // heLight.camPos.xyz
    CameraDistance, // length(camPos - worldPos)
    ScreenPos,      // gl_FragCoord.xy (raw pixels)
    Weather,        // the scene's WEATHER as five floats (heLight.weather / weather2): Wetness, Snow
                    // Amount (the generic ground response every lit surface already gets), and the
                    // three the Weather details panel sets for MATERIALS to read — Puddles and Snow
                    // Cover (0..1) and Puddle Size (metres, >= 0.5). What the weather material
                    // functions are built on.
    Season,         // the scene's SEASON (heLight.weather2.y, the Sky's Season slider): the cyclic value
                    // 0..4 (0 spring, 1 summer, 2 autumn, 3 winter), the two seasons it lies between
                    // (A, B as 0..3) with their Blend, and one weight per season (they sum to 1). A block
                    // nobody filled reads as summer. Its own node, not a Weather pin: a virtual texture
                    // bakes the season into its pages, the weather stays live on top (RvtSplit).

    // ── v5: baked constants, more parameter types, logic ──
    ConstBool,      // p[0] = 0/1 (baked literal) → float 0.0/1.0
    ParamVec2,      // named exposed parameter (s = name, p[0..1]) → HeParams .xy
    ParamVec4,      // named exposed parameter (s = name, p[0..3]) → HeParams .xyzw
    ParamBool,      // named exposed parameter (s = name, p[0] = 0/1) → HeParams .x
    // Logic — comparisons/booleans emit 0.0/1.0 floats; If selects branchlessly.
    If,             // (Cond, True, False) → mix(False, True, step(0.5, Cond))
    Greater,        // A > B  → 1/0
    Less,           // A < B  → 1/0
    GreaterEqual,   // A >= B → 1/0
    LessEqual,      // A <= B → 1/0
    Equal,          // |A-B| < eps → 1/0
    NotEqual,       // |A-B| >= eps → 1/0
    And,            // (A>0.5)&&(B>0.5) → 1/0
    Or,             // (A>0.5)||(B>0.5) → 1/0
    Not,            // A<=0.5 → 1/0

    // ── v6: procedural texture ──
    NoiseTexture,   // fbm(vUV*Scale) → grayscale RGB (Vec3) + Value (Float); drop-in to multiply for mottling

    // ── v7: editor ergonomics ──
    Reroute,        // vec4 pass-through pin for tidy link routing (no effect on the shader)

    // ── v8: compile-time permutations ──
    StaticSwitch,   // named COMPILE-TIME branch (s = name, p[0] = default on/off): codegen
                    // emits ONLY the taken input — the other branch is culled entirely.
                    // Material instances may override the value → their own permutation.

    // ── v9: surface features ──
    NormalMapSample,// tangent-space normal map → WORLD-space normal, using a screen-space
                    // cotangent frame (dFdx/dFdy of vWorldPos+vUV, Mikkelsen) — no vertex
                    // tangents needed. s = texture path (like TextureSample), p[0] = strength.

    // ── v10: landscape layers ──
    LandscapeLayerBlend, // one input per named layer, blended by the landscape's painted
                         // weightmap (RGBA8, channel k = layer k). s = '\n'-separated layer
                         // names (these become MaterialAsset::graphLayerNames, which is what
                         // the Landscape paint tool lists). Sampled at the RAW mesh UV — the
                         // weightmap spans the whole terrain, so per-layer detail tiling is
                         // authored with the UV node's Tiling instead of the terrain's.

    // ── v11: the widget under the pixel (docs/he-apps-plan.md D5, Schicht 1) ──
    // What a Surface material reads from the mesh, a UI material reads from the
    // ELEMENT it is drawn on. They take their numbers from one HeUI block, which
    // the UI pass fills per quad; outside MatDomain::UserInterface that block is
    // a compile-time constant (a 1x1 element, no radius, no state), so the same
    // node text compiles in both domains and no second binding exists to collide
    // with the deferred pin table.
    ElementSize,    // the element's rect in PIXELS → Size (Vec2), Width, Height
    ElementUV,      // 0..1 across the element (vUV, untiled) → UV (Vec2)
    RoundedRectSDF, // authored rounded box, centred on the element: signed distance
                    // in pixels (negative inside) + an antialiased Mask
    BorderDistance, // distance from the element's OWN rounded outline, in pixels,
                    // positive inside — the number a border/glow/inner edge wants
    ElementState,   // Hovered / Pressed / Focused / Disabled. 0..1, not 0/1: an
                    // element with a Transition (B8) hands over its BLEND, so a
                    // shipped "button glow" eases in without a single wire.
    Backdrop,       // What was drawn BEHIND this element, blurred: the frosted
                    // glass every modern dialog is made of. A UI-domain node in
                    // the strong sense — outside it there is no pass underneath
                    // to read, and it emits black instead of a sampler.

    // ── v12: foliage wind (Thema 80) ──
    // The environment wind (EnvironmentSettings::windDirection / windSpeed, the
    // numbers the weather system drives for the clouds) as a material input. It
    // rides in the spare .w channels of the lighting prefix — sunColor.w /
    // ambient.w = unit direction x/z, camPos.w = strength — which the WPO vertex
    // stage declares too, so both stages read it (HE::FillMaterialWind).
    Wind,           // → Direction (unit world vec3 the wind blows TOWARD, y = 0),
                    //   Strength (windSpeed), Vector (Direction * Strength)
    WindSway,       // ready-made foliage offset for World Position Offset: leans
                    // downwind, oscillates at Frequency (Hz) with a per-position
                    // phase, gusts drift downwind. Amount = metres per unit of
                    // strength. In the VERTEX stage Bend Height (object-space
                    // metres, 0 = off) fades the offset in from the mesh origin
                    // (squared, like a bending stem); the fragment stage has no
                    // object position and ignores it. Mask multiplies the result.

    // ── v13: texture arrays (Thema 158) ──
    // One heTexP slot holding MANY same-sized layers (TextureAsset::layers): a
    // sampler2DArray instead of a sampler2D. Five terrain layers × Albedo /
    // Normal / Mask fit the four-slot budget only this way — an array costs one
    // sampler however many slices it has. s = texture path, like Texture Sample.
    // Slice is rounded to the nearest layer and clamped to the array, the same
    // answer on every backend. An unconnected UV is the mesh UV (vUV).
    TextureArraySample,   // (UV, Slice) → RGB + A
    NormalMapArraySample, // (UV, Slice) → world-space N, like Normal Map; p[0] = strength

    // ── v14: texture bombing (Thema 158) ──
    // Breaks visible tiling WITHOUT another texture: the UV plane is cut into a
    // hex grid (Mikkelsen, "Practical Real-Time Hex-Tiling", JCGT 2022), every hex
    // reads the texture at its own random offset and rotation, and three hexes
    // blend per pixel. The randomness is an integer hash of the hex index, so all
    // five backends pick the same offset bit for bit; the reads use the gradients
    // of the UNBOMBED uv, so a hex seam never jumps a mip level. Same sampler
    // slots as the plain nodes (s = texture path, the array nodes add Slice).
    //   p[0] = Rotation (0..1 of ±180°; 0 = offsets only)
    //   p[1] = Blend sharpness (exponent of the hex weights, ≤ 0 → 7)
    //   p[2] = Seed (rounded to an integer)
    //   p[3] = Strength (normal nodes only, like Normal Map's p[0])
    // The Cell pin (last input) is the hex spacing in texture repeats
    // (kMatBombDefaultCell unwired), a pin so a parameter can tune it per layer.
    // The grid lives in p[0..2] + UV + Cell on all four nodes, so the Albedo /
    // Normal / Mask reads of one layer share it: equal params + equal sources =
    // the SAME hexes, emitted once (codegen memoizes the grid) — the normals stay
    // on the albedo.
    TextureBombSample,          // (UV, Cell) → RGB + A
    NormalMapBombSample,        // (UV, Cell) → world-space N
    TextureArrayBombSample,     // (UV, Slice, Cell) → RGB + A
    NormalMapArrayBombSample,   // (UV, Slice, Cell) → world-space N

    // ── v15: bombing cells as data (Thema 152, Schritt 8) ──
    // The hex grid of the nodes above WITHOUT a texture read: for the pixel's three
    // hexes, the blend weights and random numbers, so a PROCEDURAL pattern can be
    // bombed too — evaluate it once per hex with that hex's random offset, angle
    // or phase, blend the three results by the weights. A sum of sines repeats
    // exactly (the water's swell is one), and bombing is what breaks that up.
    //   inputs : UV (the hex grid lives on it, e.g. World Position xz), Cell (hex
    //            spacing in UV units, e.g. metres), Blend (exponent of the weights,
    //            clamped to 1..32: ~7 = sharp seams for a texture, ~1..2 = broad
    //            blends for a smooth signal)
    //   outputs: Weights (x,y,z = the three hexes, sum 1) and Random A, B, C (x,y,z
    //            = one number in [0,1) per hex each, independent of each other)
    //   p[0]   = Seed (rounded to an integer; another seed = another set of numbers)
    // The numbers come from the integer hash the bombing nodes use (pcg3d of the hex
    // index), so every backend picks the same ones bit for bit.
    BombCells,

    // ── v16: the rings on the water (Thema 179, Schritt 3) ──
    // The rings the water physics raised where a body went into or out of the surface
    // (heLight.waterRipples / waterRippleA / waterRippleB, which HE::FillMaterialWater
    // fills from IRenderer::GetWaterRipples), summed at one point. The engine water
    // subtracts Slope from its wave normal and adds Foam to its foam mask, so a crate
    // that lands on a lake leaves rings in the shader.
    //   input  : Position (world XZ in metres; unconnected = this fragment's world XZ)
    //   outputs: Height (metres), Slope (the height's gradient in world XZ, what a
    //            normal subtracts to lean with the ring) and Foam (0..1, white on the
    //            crest of a strong ring)
    // Without rings (a preview, a UI pass, a scene with no splash) all three are 0.
    // Fragment stage only: a World Position Offset body gets zeros, since the rings
    // are a normal-and-foam effect on a flat surface.
    WaterRipple,

    // ── v17: the sun (Thema 205, Schritt 3) ──
    // The scene's dominant directional light as a material input, read from the
    // lighting prefix every backend already fills (heLight.sunDir.xyz / sunColor.rgb:
    // RenderWorld::dominantDirectionalLight, so it dims at night and under cloud the
    // way the shadows do). heLitP lights a surface from the sun on its own; this is
    // for light it cannot see — the engine water's underside, where the sun shines
    // THROUGH the surface toward a camera below it.
    //   outputs: Direction (unit world vec3 TOWARD the sun), Color (radiance, colour
    //            times intensity)
    // A zero-filled block (UI pass) gives zeros; both stages declare the prefix.
    Sun,

    // ── v18: FBM with its gradient (Thema 235) ──
    // The integer-hash FBM (FBM Noise with p[0] = 1) and its analytic gradient, from the
    // same four hashes per octave: one evaluation where a slope by finite differences took
    // three (the engine water's chop, twelve FBMs a pixel).
    //   inputs : UV, Scale
    //   outputs: Value (as FBM Noise), dX and dY (the derivative of Value along UV·Scale,
    //            what (FBM(q + h·x) − FBM(q)) / h tends to as h shrinks)
    FbmGrad,

    // ── v19: the landscape's foliage set (Thema 327, Schritt 3) ──
    // A METADATA node, like the layer list of a Landscape Layer Blend: no pins, nothing
    // is emitted. s = the LandscapeFoliageLayer asset the material names for its terrain
    // (matFoliageSetIdToString; empty = none) → MaterialAsset::foliageSetId, which the
    // Landscape tool's Apply reads. It shades nothing and spawns nothing, so assigning
    // or changing the set never changes the shader text (no recompile, same pipeline).
    // The generator finds it by SCANNING the graph, not by walking from the Output: a
    // node without outputs is never reached by the demand-driven emit.
    LandscapeFoliage,

    // ── v20: mixed texture groups (Thema 233) ──
    // No inputs. Reads the landscape weightmap's third page (layers 8..11 = the shares of
    // texture group 0..3, TerrainPaint::enableGroupMix) at the fragment's terrain UV and
    // picks the TWO strongest groups: A = index of the strongest (0..3), B = index of the
    // second, Mix = A's weight in the pair (sA / (sA + sB), 1 where only one group has any).
    // The indices feed a texture array's Slice pin, so the material reads two groups' slices
    // per fragment instead of four. A map with no third page, or no shares at all, is group 0.
    LandscapeGroupPick,

    // ── v21: Runtime Virtual Texture read (Thema 333, MaterialGraph/RvtLookup.h) ──
    // The painted landscape material, read back from the page pool instead of being computed:
    // looks the fragment's world XZ up in the volume's page table and filters the three layers by
    // hand (texelFetch only, no sampler). Inputs: the volume's two parameter vectors A and B (see
    // RvtLookup.h; normally Param Vector4 nodes the engine fills). Outputs: Base Color, world Normal,
    // AO, Roughness, and Valid (0 where there is nothing to show). Engine-internal: the editor palette
    // does not list it, and only a backend with Capabilities::supportsRvt can draw a material that has it.
    RvtSample,

    // ── v22: RVT 2.0, the Runtime Virtual Texture as a material feature (Thema 335) ──
    // A pair of nodes that name one virtual texture (`s` = its name) and cut the material in two:
    // everything BEFORE the Write node is painted once into the page pool, everything AFTER the Read
    // node runs live per pixel. MaterialGraph/RvtSplit.h cuts the graph (one unlit page shader per
    // connected Write input) and hashes what a page depends on. Engine-internal until the global RVT
    // switch and the page driver exist (the editor palette does not list them yet).
    //
    // RvtWrite: a sink with no outputs, so the demand-driven emit never reaches it (like Landscape
    // Foliage); the split finds it by scanning. Inputs Base Color, Normal, Roughness, AO, and the
    // optional Specular, Height, Mask. p[0] = texels per metre of mip 0 (0 = the volume's own
    // setting), p[1] = layer occupancy bitmask for the page driver (bit k = input k is stored;
    // 0 = every connected input).
    RvtWrite,
    // RvtRead: no inputs. Outputs Base Color, Normal, Roughness, AO and Valid (0 where no page is
    // resident yet). Emits the shared heRvtSample lookup of RvtLookup.h, whose two volume vectors
    // are engine-filled parameters named by matRvtVolumeParamName.
    RvtRead,

    // ── v23: material quality (Thema 336) ──
    // No inputs; Level = the engine's material quality as a number: 0 Low, 1 Medium,
    // 2 High. It is a uniform (heLight.counts.y, written by HE::FillMaterialWind from
    // the quality settings), so a graph that feeds it into If / Greater / Smoothstep
    // really branches per quality: the expensive side is skipped, not computed and
    // discarded (If moves plain-arithmetic nodes into its branches). A pass that never
    // fills the lane (previews, UI, a backend that has not been taught) reads 2, High —
    // full quality, as every material rendered before this node existed.
    QualityLevel,

    // Screen-space derivative of the input along the screen's X / Y (GLSL dFdx / dFdy, HLSL ddx / ddy): how
    // much the value changes from this pixel to the next. Undefined in non-uniform control flow, so these
    // never move into an If's branch (branchPure leaves them out); in the tessellation domain stage, where
    // there is no pixel, they hand back 0. Node types are saved by number: these came in after QualityLevel (Thema 232 merged after 336).
    Ddx,
    Ddy,

    // ── v24: what the engine's generated surfaces hand a material (Thema 232) ──
    // Each reads what a generated mesh carries in its vertices and decodes it in ONE place, so a material
    // reads named values instead of a convention it would have to know. On any other mesh they read that
    // mesh's own normal and UV the same way, which is meaningless but harmless.
    //  * Water Surface — a landscape water sheet (WaterMesh.cpp): Shore (1 at the waterline, 0 from
    //    kShoreFadeDepth of water on), Depth (m, the same as metres), Slope (the ground's slope in world
    //    axes on a STREAM sheet; a still body's sheet carries its world UV there).
    //  * Particle — a particle band (Streak/Puff emitters, RenderExtractor): the quad's own UV, the
    //    particle's alpha over life and its fixed 0..1 seed.
    //  * Foam Band — the foam band round a water obstacle (WaterObstacle.h): Ring (0 at the obstacle .. 1
    //    at the foam's edge), Strength, Facing (1 into the current .. -1 downstream) and Flow (the current
    //    there, world XZ, times its share of full speed).
    WaterSurfaceData,
    ParticleData,
    FoamBandData,
};

// True for every node whose `s` is a texture path sampled through a heTexP slot
// (Texture Sample, Normal Map, their array and bombing variants).
inline bool matNodeSamplesTexture(MatNodeType t)
{
    switch (t)
    {
        case MatNodeType::TextureSample:          case MatNodeType::NormalMapSample:
        case MatNodeType::TextureArraySample:     case MatNodeType::NormalMapArraySample:
        case MatNodeType::TextureBombSample:      case MatNodeType::NormalMapBombSample:
        case MatNodeType::TextureArrayBombSample: case MatNodeType::NormalMapArrayBombSample:
            return true;
        default:
            return false;
    }
}

// Blend sharpness of a fresh bombing node (and of one saved with p[1] ≤ 0): the
// exponent the hex-tiling paper uses. Higher = narrower seams between hexes.
inline constexpr float kMatBombDefaultSharpness = 7.0f;
// Hex spacing of an unwired Cell pin, in texture repeats: two hexes per repeat
// keep a texture's larger features whole. The paper's fixed scale is 0.2887;
// smaller cells mean more variation and more seams.
inline constexpr float kMatBombDefaultCell = 0.5f;

// The bombing nodes (any of the four v14 types).
inline bool matNodeIsBombing(MatNodeType t)
{
    return t == MatNodeType::TextureBombSample || t == MatNodeType::NormalMapBombSample
        || t == MatNodeType::TextureArrayBombSample || t == MatNodeType::NormalMapArrayBombSample;
}

// Layers a single Landscape Layer Blend node can hold — one RGBA8 weightmap
// channel each, over three pages of four (TerrainComponent::layerWeights /
// layerWeights2 / layerWeights3). The pages travel in ONE texture, side by side
// (1:1, 2:1 or 3:1 by the texture's own size), so the twelve layers cost the same
// single heLandscapeWeights binding and sampler as four did — the SM 5.0 / Metal
// sampler budget is full (MaterialShaderLibrary).
inline constexpr int kMatMaxLandscapeLayers = 12;

// How many per-layer colours the CPU fold persists for the GI bounce
// (MaterialAsset::approxLayerColor, the MTRL tail, GiLandscape::layerColor).
// Kept at the original four so the asset format and the GPU structs stay as
// they are: a GI hit on a landscape weights layers 0..3 by their share of the
// paint, layers 4..7 only reach it through the flat layer average.
inline constexpr int kMatApproxLayerColors = 4;

// Split a LandscapeLayerBlend node's `s` into its layer names (newline separated,
// blanks dropped, capped at kMatMaxLandscapeLayers). Empty → one "Layer 1".
HE_API std::vector<std::string> matLandscapeLayerNames(const std::string& s);

// A Landscape Foliage node keeps its asset as a UUID in `s` (the packer rewrites only the
// refs it knows, so a path would dangle in a pak): 32 hex digits, hi then lo, "" for none.
// The parser takes upper or lower case and nothing else; malformed text is {} (= none).
HE_API std::string matFoliageSetIdToString(const HE::UUID& id);
HE_API HE::UUID    matFoliageSetIdFromString(const std::string& s);

// Material blend modes (Output node p[1]; → MaterialAsset::blendMode). They change which
// Output pins are meaningful — see matOutputPins:
//   Opaque      — no Opacity pin; alpha forced to 1.
//   Masked      — kMatOutputOpacityPin becomes OpacityMask: fragments below the cutoff
//                 (p[2]) discard. Stays in the OPAQUE pass (no sorting), hard-edged holes.
//   Translucent — kMatOutputOpacityPin is Opacity: drawn in the sorted alpha-blend pass.
enum class MatBlendMode : uint8_t { Opaque = 0, Masked = 1, Translucent = 2 };

// ── Material domain ──────────────────────────────────────────────────────────
// WHERE a material is allowed to be used, and therefore what it may compute.
//
// Surface is a material on geometry in the world: the full PBR set, lit by the
// scene, fogged with it, and available to the deferred G-buffer.
//
// UserInterface is a material on a WIDGET. The UI is drawn in screen space
// after the scene, so there is no lighting to be had, no world position to fog
// against and no G-buffer to write: the graph's colour IS the pixel. Anything
// else is not a style choice but a wrong answer — a lit material on a widget
// used to be shaded by a stand-in sun and fogged as if the pixel it sits on
// were that many world units away. So the domain forces the unlit tail,
// scene-dependent nodes are meaningless in it, and the editor offers UI
// materials only where a widget asks for one.
enum class MatDomain : uint8_t { Surface = 0, UserInterface = 1 };
HE_API const char* matDomainName(MatDomain d);

// Output-node input pin indices (see the Output entry in the node registry).
// Links are stored by pin INDEX, so these are part of the on-disk format: any
// reorder needs a kMatGraphVersion bump plus a remap in materialGraphFromJson.
enum : int {
    kMatOutputBaseColorPin = 0,
    kMatOutputMetallicPin  = 1,
    kMatOutputSpecularPin  = 2,
    kMatOutputRoughnessPin = 3,
    kMatOutputEmissivePin  = 4,
    kMatOutputOpacityPin   = 5,   // Opacity / OpacityMask, per blend mode
    kMatOutputNormalPin    = 6,
    kMatOutputAOPin        = 7,
    kMatOutputWPOPin       = 8,
    kMatOutputDisplacementPin = 9, // height along the normal, tessellation stages only
};

// GPU tessellation of a material whose Displacement pin is connected (Thema 207,
// docs/material-graph-tessellation-displacement-entwurf-2026-10-15.md). Lives on
// the Output node (optional JSON object "tess", written only when it differs from
// these defaults), so collaboration syncs it with the node. The values are baked
// into the generated displacement text, so a change is a new pipeline.
struct MatTessSettings
{
    float maxFactor       = 8.0f;  // tess factor near the camera, clamped to 1..kMatTessMaxFactor
    float fadeNear        = 5.0f;  // metres: full maxFactor up to here
    float fadeFar         = 40.0f; // metres: factor 1 from here on
    float maxDisplacement = 0.1f;  // metres: the height is clamped to ±this (the bounds contract)

    bool operator==(const MatTessSettings& o) const
    {
        return maxFactor == o.maxFactor && fadeNear == o.fadeNear && fadeFar == o.fadeFar
            && maxDisplacement == o.maxDisplacement;
    }
    bool operator!=(const MatTessSettings& o) const { return !(*this == o); }
};
// The D3D11 limit; Vulkan guarantees at least 64 (maxTessellationGenerationLevel).
inline constexpr float kMatTessMaxFactor = 64.0f;
// What the codegen bakes: maxFactor in 1..kMatTessMaxFactor, fadeNear >= 0,
// fadeFar > fadeNear, maxDisplacement >= 0; a non-finite field takes its default.
HE_API MatTessSettings matSanitizeTess(const MatTessSettings& t);

// Serialized graph format version. v2 inserted Specular at pin 2 and Ambient
// Occlusion at pin 7 of the Output node, shifting everything after them.
constexpr int kMatGraphVersion = 2;

// The translucent sort priority's range (MatGraphNode::sortPriority on the Output node).
constexpr int8_t kMatMinSortPriority = -8;
constexpr int8_t kMatMaxSortPriority = 8;

struct MatGraphNode
{
    int         id   = 0;
    MatNodeType type = MatNodeType::ConstFloat;
    float       p[4] = { 0, 0, 0, 0 }; // node params (const values / lit flag / fresnel power)
    std::string s;                     // string param (parameter name / function asset path)
    float       x = 0.0f, y = 0.0f;    // canvas position (editor-only, serialized for layout)
    // Param-node METADATA (meaningful on Param* nodes only; optional JSON keys "g"/"tt").
    // ParamFloat additionally uses p[1]/p[2] as slider min/max (min<max → slider UI).
    std::string group;                 // panel grouping header ("" = ungrouped)
    std::string tooltip;               // hover help shown next to the parameter
    MatTessSettings tess;              // Output node only (optional JSON key "tess")
    // Output node only (optional JSON key "sortPriority"): the translucent sort priority
    // (MaterialAsset::sortPriority). Blended draws sort by it first, then back to front.
    int             sortPriority = 0;
};

// One connection: output pin (srcNode, srcPin) → input pin (dstNode, dstPin).
// An input pin holds at most one link.
struct MatGraphLink
{
    int srcNode = 0, srcPin = 0;
    int dstNode = 0, dstPin = 0;
};

// Editor-only comment/group box drawn behind the nodes it frames. Purely cosmetic —
// never touches codegen — but serialized with the graph so layouts survive reloads.
// Ids share the graph's `nextId` counter with nodes (uniqueness, not meaning).
struct MatGraphComment
{
    int         id = 0;
    std::string text;                       // header label
    float       x = 0, y = 0;               // graph-space top-left
    float       w = 260.0f, h = 180.0f;     // graph-space size
};

// Static description of a node type (name, pins, defaults) — drives both the codegen and
// the editor UI (node palette, pin layout), so the two can never disagree. FunctionCall
// nodes have DYNAMIC pins (from the referenced function graph) — see matFunctionPins.
struct MatPinDesc  { const char* name; MatPinType type; float def; };
struct MatNodeDesc
{
    MatNodeType type;
    const char* name;       // display + serialization name
    const char* category;   // palette grouping
    std::vector<MatPinDesc> inputs;
    std::vector<MatPinDesc> outputs;
    int         paramCount; // how many of p[] the node uses (drives inline widgets)
};

struct HE_API MaterialGraph
{
    std::vector<MatGraphNode>    nodes;
    std::vector<MatGraphLink>    links;
    std::vector<MatGraphComment> comments; // editor-only group boxes (see MatGraphComment)
    int nextId = 1;

    // Returns the new node's id (NOT a reference — the nodes vector reallocates).
    int addNode(MatNodeType type, float x = 0, float y = 0);
    const MatGraphNode* findNode(int id) const;
    MatGraphNode*       findNode(int id);
    bool connect(int srcNode, int srcPin, int dstNode, int dstPin);
    void disconnectInput(int dstNode, int dstPin);
    void removeNode(int id); // the (material) Output node cannot be removed

    static MaterialGraph makeDefault();         // material: Output + ConstColor
    static MaterialGraph makeDefaultFunction(); // function: FnInput → FnOutput
};

// Node-type registry (the standard library). Stable lookup by enum or serialized name.
HE_API const std::vector<MatNodeDesc>& matNodeRegistry();
HE_API const MatNodeDesc&              matNodeDesc(MatNodeType type);
HE_API const MatNodeDesc*              matNodeDescByName(const std::string& name);

// The Output node's DISPLAYED input pins for a blend mode, plus the registry pin index
// each row maps to — those indices are exactly the kMatOutput*Pin constants above (named
// rather than spelled out here, so this comment cannot rot when a pin is inserted). They
// stay stable across modes so serialized links never break: Opaque hides
// kMatOutputOpacityPin, Masked renames it to OpacityMask.
HE_API void matOutputPins(int blendMode, std::vector<MatPinDesc>& pins, std::vector<int>& regIndex);

// What an unconnected FunctionCall input was worth before FnInput could carry a
// default (see the FnInput entry): one blanket number for every pin of every type.
// Still the answer for a function whose input declares none.
inline constexpr float kMatFnInputLegacyDefault = 0.5f;

// Interface pins of a FUNCTION graph: its FnInput nodes (sorted by id) become the call
// node's inputs, FnOutput nodes its outputs. Used by codegen and the editor canvas.
// The pin `def` is the FnInput's authored default (or kMatFnInputLegacyDefault).
// NOTE: pin NAMES point into fnGraph's node strings — it must outlive the result.
HE_API void matFunctionPins(const MaterialGraph& fnGraph,
                     std::vector<MatPinDesc>& inputs, std::vector<MatPinDesc>& outputs);

// Resolves a FunctionCall node's asset path to its graph (nullptr = unavailable; the
// call then emits its defaults). The editor backs this with the ContentManager; tests
// with a lambda. Returned pointer must stay valid for the duration of the generate call.
using MatFunctionLoader = std::function<const MaterialGraph*(const std::string& path)>;

// Best-effort CPU approximation of the Output node's BaseColor and Emissive pins,
// for consumers that need a per-instance CONSTANT (the GI ray kernels shade TLAS
// hits with per-instance colours — no material evaluation on the GPU hit).
//
// Two result forms per pin:
//   *Param non-empty — the pin connects (through Reroutes) directly to a Param
//     node: the caller resolves the CURRENT value from the material's param block
//     (live under editor slider drags, setMaterialParam and per-entity overrides;
//     the float[3] holds the node default as fallback).
//   *Param empty — the folded constant (Const*/Param nodes and pure component-wise
//     math: Add/Subtract/Multiply/Divide/Lerp/OneMinus/Saturate folded recursively;
//     Param values fold from the node defaults, i.e. fold-time snapshots).
// The procedural GENERATORS (Value Noise / FBM / Noise Texture / Checker) fold to
// their analytic MEAN rather than failing, so the common `Colour × Noise` mottling
// chain keeps the colour instead of collapsing the whole pin to white.
// Anything genuinely per-texel (textures, UV/time/view inputs …) still does not
// fold: BaseColor falls back to white, Emissive to black — the pre-approx look.
struct MatApproxSurface
{
    float       baseColor[3] = { 1.0f, 1.0f, 1.0f };
    float       emissive[3]  = { 0.0f, 0.0f, 0.0f };
    float       metallic     = 0.0f;  // scalar pins fold constants only (no live slot)
    float       roughness    = 0.5f;
    std::string baseColorParam; // non-empty = read the pin live from this param slot
    std::string emissiveParam;
    // BaseColor driven by a Landscape Layer Blend: each layer folded on its own,
    // in weightmap-channel order. layerCount = 0 → not layer-blended, baseColor is
    // the whole answer. A consumer that knows the terrain's PAINTED weights blends
    // these by them (a green-painted landscape then reflects green); one that does
    // not falls back to baseColor, which holds the flat average of the layers.
    float       layerColor[kMatMaxLandscapeLayers][3] = {};
    int         layerCount = 0;
    // A pin that shows a TEXTURE (MatGiTexture.h, indexed by MatGiPin): what the folds
    // above cannot carry. `slot` only says kNone / kMesh / "texturePath" here; the caller
    // that knows the material's slot lists turns the names into indices.
    // Exact for `texture * colour + colour` chains. Where a second texture or a
    // per-pixel input (Fresnel, noise over a texture ...) joins in, the main texture wins and
    // the other operand is left out: a wrong shade beats a white object.
    MatGiTexture tex[kMatGiPinCount];
    std::string  texPath[kMatGiPinCount];
    std::string  texParam[kMatGiPinCount];
    float        maskCutoff = 0.0f;   // > 0: the graph is Masked and tex[kMatGiMask] holds the mask
    std::string  metallicParam;       // the pin is a Float parameter: read it live from this slot
    std::string  roughnessParam;
    bool         metallicFolds  = true;   // false: the pin is linked and does not fold, metallic / roughness hold
    bool         roughnessFolds = true;   // their defaults, not an answer
};
// switchOverrides: a material INSTANCE's StaticSwitch permutation (name → on);
// the fold follows the TAKEN branch exactly like codegen. Null = node defaults.
HE_API MatApproxSurface matGraphApproxSurface(
    const MaterialGraph& g, const std::map<std::string, bool>* switchOverrides = nullptr);
// The fold with its names turned into indices of a material's slot lists. A texture the shader has no slot
// for (kMatMaxGraphTextures) is dropped, the flat fold then answers. true = there is anything in it.
HE_API bool matGiSurfaceOf(const MatApproxSurface& ap, const std::vector<std::string>& graphTexturePaths,
                           const std::vector<std::string>& graphParamNames, MatGiSurface& out);

// Widget kind of an exposed parameter — drives typed editors OUTSIDE the node
// canvas (central param panel, entity Details). Serialized per slot (1 byte) in
// MaterialAsset::graphParamTypes, parallel to graphParamNames.
enum class MatParamKind : uint8_t { Float = 0, Color = 1, Vec2 = 2, Vec4 = 3, Bool = 4 };

// How many of the vec4's components a param kind carries (rest stay 0).
inline int matParamKindComponents(MatParamKind k)
{
    switch (k) { case MatParamKind::Vec2: return 2; case MatParamKind::Color: return 3;
                 case MatParamKind::Vec4: return 4; default: return 1; } // Float/Bool → 1
}

// One exposed parameter slot (a vec4 in the HeParams UBO, in slot order).
struct MatParamSlot
{
    std::string  name;
    bool         isColor = false;             // color (xyz) vs scalar (x) — legacy proxy
    MatParamKind kind    = MatParamKind::Float; // full widget type (Float/Color/Vec2/Vec4/Bool)
    float        value[4] = { 0, 0, 0, 0 };
    // Metadata from the Param node: slider range (min<max → slider), panel group, tooltip.
    float        minV = 0.0f, maxV = 0.0f;
    std::string  group;
    std::string  tooltip;
};

struct MatShaderGen
{
    std::string               glsl;     // canonical fragment (→ MaterialAsset::customShaderFragGlsl)
    // Deferred G-buffer variant: SAME graph evaluation (byte-identical body and
    // attribute expressions), but the tail writes base/metallic/normal/roughness/
    // specular/emissive/AO into three MRT outputs (oGB0/oGB1/oGB2) instead of
    // calling heLitP — the lighting happens once, in the fullscreen resolve
    // (MaterialShaderLibrary::deferredResolve). Empty only when glsl is empty.
    // → MaterialAsset::customShaderGBufGlsl (derived, regenerated at load).
    std::string               glslGBuffer;
    std::vector<MatParamSlot> params;   // HeParams layout (→ MaterialAsset::shaderParamData)
    // Content-relative paths of the project textures referenced by Texture Sample nodes,
    // in slot order (heTexP0..heTexP3). → MaterialAsset::graphTexturePaths. Max 4.
    std::vector<std::string>  textures;
    // Bit k set = slot heTexPk is a sampler2DArray (a Texture Array Sample node), so the
    // renderer must bind an ARRAY view there. Also written into the GLSL itself (see
    // matGlslTextureArrayMask), which is where the backends read it from.
    uint32_t textureArrayMask = 0;
    // Static switches reached during codegen: name + the EFFECTIVE value baked into this
    // shader (node default, or the entry from generateFragment's override map).
    std::vector<std::pair<std::string, bool>> switches;
    // Blend mode baked from the Output node (→ MaterialAsset::blendMode; Translucent
    // routes the material into the sorted alpha-blend pass).
    uint8_t blendMode = 0;
    // Domain baked from the Output node (→ MaterialAsset::domain). See MatDomain:
    // a UI material is unlit by construction and never gets a G-buffer variant.
    uint8_t domain = 0;
    // Translucent sort priority baked from the Output node (→ MaterialAsset::sortPriority).
    int8_t sortPriority = 0;
    // World-Position-Offset vertex BODY (canonical GLSL statements ending in `vec3 heWpo`).
    // Empty when the WPO pin is unconnected → the standard vertex is used. The renderers
    // wrap it into their per-backend vertex template (MaterialShaderLibrary::customVertex).
    std::string vertexBody;
    // Displacement for the tessellation stages (pin kMatOutputDisplacementPin):
    //   "// heTess <maxFactor> <fadeNear> <fadeFar> <maxDisplacement>\n"
    //   <declarations the body needs: samplers, HeParams, helpers>
    //   "// heDispBody\n"
    //   <statements ending in `float heDisp = ...;`>
    // Empty when the pin is unconnected (or the domain is User Interface): no
    // tessellation, and every other output of this struct is byte-identical to a
    // graph without the pin. Texture slots and parameters are shared with the
    // fragment. matSplitDisplacement takes it apart; the renderers wrap it into
    // their domain-stage template (MaterialShaderLibrary::tessEval).
    // → MaterialAsset::customShaderDispGlsl.
    std::string displacementBody;
    // Landscape paint layers this material declares, in weightmap-channel order
    // (→ MaterialAsset::graphLayerNames). Non-empty makes it a LANDSCAPE material:
    // the Landscape tool lists exactly these as its paintable layers, so the
    // material — not the terrain — is the single source of truth for what a layer
    // means. Empty for every ordinary material.
    std::vector<std::string> layerNames;
    // The LandscapeFoliageLayer asset a Landscape Foliage node names (→ MaterialAsset::
    // foliageSetId); {} = none. Found by a scan of the top-level graph, lowest node id
    // wins when a graph holds more than one. Never touches the generated GLSL.
    HE::UUID foliageSetId{};
};

// Max project textures a single material graph may sample (fixed so the per-backend
// binding pins stay static).
inline constexpr int kMatMaxGraphTextures = 4;

// Which heTexP slots of a generated fragment are sampler2DArray (bit k = heTexPk).
// The codegen writes the mask as the line right after `#version` —
// "// heTexArrays <mask>" — and ONLY when it is non-zero, so every graph without an
// array node keeps its exact old text (and its cached pipelines). The renderers
// read it from MaterialAsset::customShaderFragGlsl, which travels verbatim into
// packed games, so the MTRL layout needs no new field. O(1): it looks at one
// fixed position. Hand-written GLSL without the line → 0 (all plain 2D).
HE_API uint32_t matGlslTextureArrayMask(const std::string& glsl);

// Take MatShaderGen::displacementBody apart: the tessellation settings of its
// first line, the declaration block and the statements. False for "" and for any
// text that is not in that form (the caller then draws without tessellation).
HE_API bool matSplitDisplacement(const std::string& disp, MatTessSettings& tess,
                                 std::string& declarations, std::string& statements);

// Does this generated GLSL (fragment body, or the WPO vertex body) read the engine
// clock — heLight.sunDir.w? Every node that moves with time (Time, Panner,
// Wind Sway, the engine water's waves) ends up there, including the ones that sit
// inside a called material function, so the answer comes from the text the GPU
// will run and not from walking the graph. The Material Editor asks it to decide
// whether its preview has to be redrawn every frame or only when something was
// edited.
HE_API bool matGlslUsesTime(const std::string& glsl);


// Generate shader + parameter layout. Always succeeds (unconnected inputs fall back to
// pin defaults; a missing Output node yields a magenta error shader; recursive function
// calls emit magenta instead of hanging). `switchOverrides` (name → on) replaces Static
// Switch node defaults at COMPILE time — each distinct combination yields a distinct
// shader source (its own pipeline-cache entry), which is the whole permutation system.
HE_API MatShaderGen generateFragment(const MaterialGraph& graph, const MatFunctionLoader& loader = {},
                              const std::map<std::string, bool>* switchOverrides = nullptr);

// Convenience wrapper (no function loader) — kept for existing callers/tests.
HE_API std::string generateFragmentGlsl(const MaterialGraph& graph);

// JSON (de)serialization — stored in MaterialAsset::nodeGraphJson /
// MaterialFunctionAsset::nodeGraphJson. Node types serialized by NAME.
HE_API std::string materialGraphToJson(const MaterialGraph& graph);
HE_API bool        materialGraphFromJson(const std::string& json, MaterialGraph& out);

// ── Item-level JSON ─────────────────────────────────────────────────────────
// One node / one comment, in EXACTLY the form materialGraphToJson() puts into
// the document's arrays — the document serializers are implemented on top of
// these. Collaboration addresses a single item at a time (CollabDocSync); a
// separate serializer for it would drift from the on-disk one. false = the JSON
// does not describe a usable item (an unknown node type), which callers skip.
//
// Links have no item form: they are already a 4-int object (GraphJson.h) and are
// identified by their endpoints, not by an id.
HE_API std::string matNodeToJson(const MatGraphNode& n);
HE_API bool        matNodeFromJson(const std::string& json, MatGraphNode& out);
HE_API std::string matCommentToJson(const MatGraphComment& c);
HE_API bool        matCommentFromJson(const std::string& json, MatGraphComment& out);
} // namespace HE
