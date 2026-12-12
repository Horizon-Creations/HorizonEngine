#version 450
// GI world-space G-buffer pre-pass (position + normal MRT, half-res). Rendered
// with the SAME camera/clip-fix as the scene pass (Metal aspect lesson: a
// mismatched camera misaligns the screen-space shadow mask → swimming).
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
#ifdef HE_FOLIAGE
#extension GL_GOOGLE_include_directive : require
#include "foliage_pose.glsl"
#endif

// Same 128-byte push-constant shape as the scene/ssao_pos passes:
// uMVP = kVulkanClipFix * proj * view * model, uModel = model.
layout(push_constant) uniform GiGBufPC {
    mat4 uMVP;
    mat4 uModel;
};

layout(location = 0) out vec3 vWorldPos;
layout(location = 1) out vec3 vNormal;

void main()
{
#ifdef HE_FOLIAGE
    mat4 L = heFolLocal(aFolPose);
    vec4 p = L * vec4(aPos, 1.0);
    vec3 n = mat3(L) * aNormal;
#else
    vec4 p = vec4(aPos, 1.0);
    vec3 n = aNormal;
#endif
    vWorldPos   = (uModel * p).xyz;
    vNormal     = mat3(uModel) * n;
    gl_Position = uMVP * p;
}
