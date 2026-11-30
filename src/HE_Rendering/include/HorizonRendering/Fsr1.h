#pragma once

#include <cstdint>
#include <string>

// AMD FidelityFX Super Resolution 1 (EASU upscale + RCAS sharpen), shared by every backend that upscales spatially
// (Hive topic 356, steps 3 / 7 / 11). AMD's own headers live in vendor/fidelityfx-fsr1 (MIT, pinned to a commit, see
// its README.he.md); this module gives the backends what they cannot get from a shader alone:
//   - the constant blocks, computed by AMD's FsrEasuCon / FsrRcasCon compiled for the CPU (A_CPU), so the four
//     backends upload bit-identical constants instead of each re-deriving them;
//   - the header text, embedded at configure time, for backends that compile shader strings at runtime (D3D11 / D3D12
//     through an include handler, OpenGL by prepending it). Vulkan compiles ffx_*.h from the vendor directory at build
//     time (glslc -I), Metal splices the text into the same GLSL and translates it to MSL at runtime (he::shaderc).
// Where FSR 1 sits: after the scene is anti-aliased at the render size, an EASU pass scales it to the display size and
// an RCAS pass sharpens it (AMD: EASU wants an anti-aliased, perceptual-space input; RCAS after it).
namespace HE::Fsr1
{
struct EasuConstants { uint32_t con0[4], con1[4], con2[4], con3[4]; };   // a cbuffer of 4 uint4, in that order
struct RcasConstants { uint32_t con0[4]; };                               // one uint4

// inputW/H: the rendered image's size inside its texture (the viewport), textureW/H: the texture's size,
// outputW/H: the display size the image is scaled to.
EasuConstants easu(float inputW, float inputH, float textureW, float textureH, float outputW, float outputH);
// AA Sharpness 0..1 (the editor's / FSR's) to RCAS: stops of reduction, 0 = AMD's maximum. Sharpness 1 = 0 stops,
// 0 = 2 stops (AMD's sample default is 0.2 stops, the engine's default sharpness 0.35 gives 1.3).
float         rcasStops(float sharpness01);
RcasConstants rcas(float stops);

// AMD's header text, NUL-terminated (ffx_a.h, ffx_fsr1.h), for a runtime include handler or to prepend.
const char* headerText(const char* name);   // "ffx_a.h" / "ffx_fsr1.h"; nullptr for any other name

// The whole EASU (easu) or RCAS fragment as Vulkan-flavoured GLSL with the headers spliced in where shaders/fsr1_*.frag
// #include them: what Metal hands he::shaderc (push constant → [[buffer(0)]], InputTex → texture/sampler 0, entry main0).
std::string glsl(bool easu);
}
