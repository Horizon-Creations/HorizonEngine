#version 450
#extension GL_GOOGLE_include_directive : require
// AMD FSR 1 RCAS (topic 356): sharpens EASU's display-size output into the viewport image, before the UI. The constant
// is HE::Fsr1::rcas(rcasStops(AA Sharpness)), pushed per pass (the first uint4 of the EASU pass's 64-byte range).
layout(location=0) out vec4 outColor;
layout(set=0, binding=0) uniform sampler2D InputTex;
layout(push_constant) uniform Fsr1Con { uvec4 con0; } pc;
#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"
#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(InputTex, p, 0); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "ffx_fsr1.h"
void main()
{
    AF3 c;
    FsrRcasF(c.r, c.g, c.b, AU2(gl_FragCoord.xy), pc.con0);
    outColor = AF4(c, 1.0);
}
