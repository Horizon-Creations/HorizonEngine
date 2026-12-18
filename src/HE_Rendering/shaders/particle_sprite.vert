#version 450
// ParticleGraph sprites (gpu-driven step 10): one instanced draw per emitter, the twin of
// HorizonRendering/ParticleShaderTemplates.h's GLSL/MSL. Its generated heParticleColor/heParticleAlpha
// are a mix() of the config's endpoints (HE::generateParticleShaderSource), here push constants.
layout(location = 0) in vec3  iPosition;
layout(location = 1) in float iSize;
layout(location = 2) in float iT01;
layout(push_constant) uniform P { mat4 viewProj; vec4 camRight; vec4 camUp; vec4 c0; vec4 c1; } pc;   // camRight.w: has texture
layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColorAlpha;
const vec2 kCorners[6] = vec2[](vec2(-0.5, -0.5), vec2(0.5, -0.5), vec2(0.5, 0.5),
                                vec2(-0.5, -0.5), vec2(0.5, 0.5),  vec2(-0.5, 0.5));
void main()
{
    vec2 corner  = kCorners[gl_VertexIndex % 6];
    vec3 world   = iPosition + (pc.camRight.xyz * corner.x + pc.camUp.xyz * corner.y) * iSize;
    gl_Position  = pc.viewProj * vec4(world, 1.0);
    vUV          = corner + vec2(0.5);
    vColorAlpha  = mix(pc.c0, pc.c1, clamp(iT01, 0.0, 1.0));
}
