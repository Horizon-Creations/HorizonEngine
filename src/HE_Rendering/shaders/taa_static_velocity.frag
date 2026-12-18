#version 450

// TAA static velocity (Hive 356 step 6), the Vulkan twin of D3D12's kTaaStaticVelHLSL: the camera's own motion of every
// pixel the scene depth holds, before the objects' velocity pass draws what moved of itself over it. The pixel's surface
// point is where the jittered raster put it (ndc from gl_FragCoord + the stored depth), carried by
//   now  = viewProjJit  * inverse(viewProjJit)   (identity in double),
//   prev = prevJitHere  * inverse(viewProjJit),
// so its motion is measured exactly as taa_velocity.vert/.frag measure a vertex: both matrices carry this frame's jitter,
// which cancels in the difference. Vulkan clip y points down like texture v: (ndcNow - ndcPrev) * 0.5 = uvNow - uvPrev.
// The sky (depth at the far value) is discarded and keeps the clear's zero.

layout(set = 0, binding = 0) uniform sampler2D uDepth;
layout(push_constant) uniform PushConstants {
    mat4 now;
    mat4 prev;
} pc;
layout(location = 0) out vec2 outVelocity;   // RG16F, uv units

void main()
{
    float d = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r;
    if (d <= 0.0) discard;   // reversed-Z: far is 0
    vec4 ndc  = vec4(gl_FragCoord.xy / vec2(textureSize(uDepth, 0)) * 2.0 - 1.0, d, 1.0);
    vec4 now  = pc.now * ndc;
    vec4 prev = pc.prev * ndc;
    outVelocity = (now.xy / max(now.w, 1e-6) - prev.xy / max(prev.w, 1e-6)) * 0.5;
}
