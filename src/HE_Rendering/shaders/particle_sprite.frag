#version 450
layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColorAlpha;
layout(set = 0, binding = 0) uniform sampler2D uTex;
layout(push_constant) uniform P { mat4 viewProj; vec4 camRight; vec4 camUp; vec4 c0; vec4 c1; } pc;
layout(location = 0) out vec4 outColor;
void main()
{
    bool  hasTex = pc.camRight.w > 0.5;
    vec4  texc   = hasTex ? texture(uTex, vUV) : vec4(1.0);
    // No texture → soft circular sprite, as on GL and Metal.
    float shape  = hasTex ? texc.a : smoothstep(1.0, 0.0, length(vUV * 2.0 - 1.0));
    vec4  result = vec4(vColorAlpha.rgb * texc.rgb, vColorAlpha.a * shape);
    if (result.a < 0.003) discard;
    outColor = result;
}
