#version 450
#extension GL_KHR_shader_subgroup_quad : require

// The visibility resolve of one built-in cluster slot (gpu-driven step 13): gbuffer.frag's attributes, the surface rebuilt
// from the ID pass (vis_id.frag) instead of interpolated. A fullscreen triangle; pixels of other slots are discarded after
// the work, so their quad neighbours still take derivatives. MaterialShaderLibrary::visibilitySource (vulkan form) is the
// same rebuild for graph materials: the barycentrics, the quad loop and the vis set (here at set 2, the albedo at 3).

layout(location = 0) out vec4 oGB0;
layout(location = 1) out vec4 oGB1;
layout(location = 2) out vec4 oGB2;
layout(location = 3) out vec4 oGB3;

layout(set = 0, binding = 2) uniform MatUBO {
    vec4 baseColorMet;
    vec4 roughPad;      // x = roughness, y = opacity, z = hasTexture, w = noShadow
} mat_ubo;
layout(set = 0, binding = 0) uniform Frame {
    vec4  cameraPos;
    ivec4 lightCount;
    vec4  lightPos[8];
    vec4  lightDir[8];
    vec4  lightColor[8];
    vec4  lightParams[8];
    mat4  cascadeVP[3];
    vec4  cascadeSplits;
    vec4  cameraFwd;
    vec4  shadowBias;
    ivec4 shadowEnabled;
    vec4  sunDir;
    vec4  fog;
    vec4  viewport;
    vec4  giGridOrigin;
    vec4  giGridCounts;
    vec4  giParams;
} uf;
layout(set = 3, binding = 0) uniform sampler2D uAlbedo;

layout(set = 2, binding = 0) uniform usampler2D heVisId;
layout(std430, set = 2, binding = 1) readonly buffer HeVisCmds { uint d[]; } heVisCmd;
layout(std430, set = 2, binding = 2) readonly buffer HeVisIdx { uint i[]; } heVisIdx;
layout(std430, set = 2, binding = 3) readonly buffer HeVisVerts { float d[]; } heVisV;
layout(std430, set = 2, binding = 4) readonly buffer HeVisInst { mat4 m[]; } heVisInst;
layout(std140, set = 2, binding = 5) uniform HeVisR { vec4 color; vec2 size; uint slotStart; uint slotCap; } heVisR;

vec2 giOctEncode(vec3 n)
{
    vec2 p = n.xy * (1.0 / (abs(n.x) + abs(n.y) + abs(n.z)));
    vec2 signP = vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return (n.z <= 0.0) ? ((1.0 - abs(p.yx)) * signP) : p;
}

vec3 vNormal; vec2 vUV; float heVisFragZ;

void heVisSetup(uvec2 heId)
{
    uint c = (heId.x - 1u) * 5u;
    uint tri = heVisCmd.d[c + 2u] + heId.y * 3u;
    mat4 mvp = heVisInst.m[heVisCmd.d[c + 4u] * 2u], model = heVisInst.m[heVisCmd.d[c + 4u] * 2u + 1u];
    vec3 P[3]; vec3 N[3]; vec2 T[3]; vec4 C[3];
    for (int k = 0; k < 3; ++k) {
        int b = int(heVisIdx.i[tri + uint(k)]) * 8;
        P[k] = vec3(heVisV.d[b], heVisV.d[b + 1], heVisV.d[b + 2]);
        N[k] = vec3(heVisV.d[b + 3], heVisV.d[b + 4], heVisV.d[b + 5]);
        T[k] = vec2(heVisV.d[b + 6], heVisV.d[b + 7]);
        C[k] = mvp * vec4(P[k], 1.0);
    }
    vec2 ndc = vec2(gl_FragCoord.x / heVisR.size.x * 2.0 - 1.0, gl_FragCoord.y / heVisR.size.y * 2.0 - 1.0);
    vec3 invW = 1.0 / vec3(C[0].w, C[1].w, C[2].w);
    vec2 n0 = C[0].xy * invW.x, n1 = C[1].xy * invW.y, n2 = C[2].xy * invW.z;
    vec2 ea = n2 - n1, eb = n0 - n1;
    float invDet = 1.0 / (ea.x * eb.y - eb.x * ea.y);
    vec3 dx = vec3(n1.y - n2.y, n2.y - n0.y, n0.y - n1.y) * invDet * invW;
    vec3 dy = vec3(n2.x - n1.x, n0.x - n2.x, n1.x - n0.x) * invDet * invW;
    vec2 d = ndc - n0;
    float w = 1.0 / (invW.x + d.x * (dx.x + dx.y + dx.z) + d.y * (dy.x + dy.y + dy.z));
    vec3 l = w * vec3(invW.x + d.x * dx.x + d.y * dy.x, d.x * dx.y + d.y * dy.y, d.x * dx.z + d.y * dy.z);
    vNormal = mat3(model) * (N[0] * l.x + N[1] * l.y + N[2] * l.z);
    vUV     = T[0] * l.x + T[1] * l.y + T[2] * l.z;
    heVisFragZ = dot(vec3(C[0].z, C[1].z, C[2].z), l) / dot(vec3(C[0].w, C[1].w, C[2].w), l);
}

void main()
{
    const uvec2 heMine = texelFetch(heVisId, ivec2(gl_FragCoord.xy), 0).xy;
    // The quad's four IDs in one order every lane agrees on, so the loop stays quad-uniform (the sample's derivatives).
    const uvec2 heQ[4] = uvec2[4](subgroupQuadBroadcast(heMine, 0u), subgroupQuadBroadcast(heMine, 1u),
                                  subgroupQuadBroadcast(heMine, 2u), subgroupQuadBroadcast(heMine, 3u));
    vec3 base = vec3(0.0), N = vec3(0.0, 0.0, 1.0);
    float z = 0.0;
    for (uint q = 0u; q < 4u; ++q) {
        const uvec2 heId = heQ[q];
        if (heId.x == 0u || (q > 0u && heQ[0] == heId) || (q > 1u && heQ[1] == heId) || (q > 2u && heQ[2] == heId)) continue;
        heVisSetup(heId);
        vec3 b = (mat_ubo.roughPad.z > 0.5) ? texture(uAlbedo, vUV, uf.giParams.w).rgb * mat_ubo.baseColorMet.rgb
                                            : mat_ubo.baseColorMet.rgb;
        if (heId == heMine) { base = b; N = normalize(vNormal); z = heVisFragZ; }
    }
    oGB0 = vec4(base, clamp(mat_ubo.baseColorMet.a, 0.0, 1.0));
    oGB1 = vec4(giOctEncode(N) * 0.5 + 0.5, clamp(mat_ubo.roughPad.x, 0.0, 1.0), 0.5);
    oGB2 = vec4(0.0, 0.0, 0.0, 1.0);
    oGB3 = vec4(z, 0.0, 0.0, 0.0);
    uint heEntry = heMine.x - 1u;
    if (heMine.x == 0u || heEntry < heVisR.slotStart || heEntry >= heVisR.slotStart + heVisR.slotCap) discard;
}
