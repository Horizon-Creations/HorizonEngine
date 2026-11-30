#include "HorizonRendering/Fsr1.h"

#include <algorithm>
#include <cstring>
#include <string>

// AMD's constant setup compiled for the CPU, exactly as ffx_fsr1.h documents ("define A_CPU before including").
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4100 4127 4189 4244 4245 4305 4456 4701)
#elif defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#define A_CPU 1
#include <math.h>   // ffx_a.h's CPU half calls fabs / cos / exp2 / floor unqualified (MSVC got them through other headers)
#include "ffx_a.h"
#include "ffx_fsr1.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

// Generated at configure time from vendor/fidelityfx-fsr1 (CMakeLists: he_fsr1).
namespace HE::Fsr1::detail
{
extern const char kFfxA[];
extern const char kFfxFsr1[];
}

namespace HE::Fsr1
{
EasuConstants easu(float inputW, float inputH, float textureW, float textureH, float outputW, float outputH)
{
    EasuConstants c{};
    FsrEasuCon(c.con0, c.con1, c.con2, c.con3, inputW, inputH, textureW, textureH, outputW, outputH);
    return c;
}

float rcasStops(float sharpness01)
{
    return 2.0f * (1.0f - std::clamp(sharpness01, 0.0f, 1.0f));
}

RcasConstants rcas(float stops)
{
    RcasConstants c{};
    FsrRcasCon(c.con0, std::max(stops, 0.0f));
    return c;
}

const char* headerText(const char* name)
{
    if (!name) return nullptr;
    if (std::strcmp(name, "ffx_a.h") == 0) return detail::kFfxA;
    if (std::strcmp(name, "ffx_fsr1.h") == 0) return detail::kFfxFsr1;
    return nullptr;
}

std::string glsl(bool easu)
{
    std::string s =
        "#version 450\n"
        "layout(location=0) out vec4 outColor;\n"
        "layout(set=0, binding=0) uniform sampler2D InputTex;\n";
    s += easu ? "layout(push_constant) uniform Fsr1Con { uvec4 con0, con1, con2, con3; } pc;\n"
              : "layout(push_constant) uniform Fsr1Con { uvec4 con0; } pc;\n";
    s += "#define A_GPU 1\n#define A_GLSL 1\n";
    s += detail::kFfxA;
    s += easu ? "\n#define FSR_EASU_F 1\n"
                "AF4 FsrEasuRF(AF2 p) { return textureGather(InputTex, p, 0); }\n"
                "AF4 FsrEasuGF(AF2 p) { return textureGather(InputTex, p, 1); }\n"
                "AF4 FsrEasuBF(AF2 p) { return textureGather(InputTex, p, 2); }\n"
              : "\n#define FSR_RCAS_F 1\n"
                "AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(InputTex, p, 0); }\n"
                "void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}\n";
    s += detail::kFfxFsr1;
    s += easu ? "\nvoid main() { AF3 c; FsrEasuF(c, AU2(gl_FragCoord.xy), pc.con0, pc.con1, pc.con2, pc.con3); outColor = AF4(c, 1.0); }\n"
              : "\nvoid main() { AF3 c; FsrRcasF(c.r, c.g, c.b, AU2(gl_FragCoord.xy), pc.con0); outColor = AF4(c, 1.0); }\n";
    return s;
}
}
