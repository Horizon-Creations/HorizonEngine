#version 450
#extension GL_GOOGLE_include_directive : require
// AMD FSR 1 EASU (topic 356): the anti-aliased, tonemapped render-size image scaled to the display size. AMD's own
// shader (vendor/fidelityfx-fsr1, glslc -I); the constants are HE::Fsr1::easu's, pushed per pass. The input texel
// grid and gl_FragCoord share Vulkan's top-left origin, so the image is neither flipped nor offset.
layout(location=0) out vec4 outColor;
layout(set=0, binding=0) uniform sampler2D InputTex;
layout(push_constant) uniform Fsr1Con { uvec4 con0, con1, con2, con3; } pc;
#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"
#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return textureGather(InputTex, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(InputTex, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(InputTex, p, 2); }
#include "ffx_fsr1.h"
void main()
{
    AF3 c;
    FsrEasuF(c, AU2(gl_FragCoord.xy), pc.con0, pc.con1, pc.con2, pc.con3);
    outColor = AF4(c, 1.0);
}
