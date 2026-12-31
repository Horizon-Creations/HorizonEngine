#version 450
layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) flat in vec3 vEye;
layout(location = 0) out vec4 oPos;
layout(location = 1) out vec4 oNorm;
void main()
{
    oPos  = vec4(vWorldPos, 1.0); // a = 1 → valid geometry
    // Turned on a back face as the scene shaders turn it (heBack, MaterialGraph.cpp): the shadow kernel sends no ray from a
    // surface that faces away from the light, so a sunlit back would stay dark.
    vec3 N = normalize(vNormal), S = cross(dFdx(vWorldPos), dFdy(vWorldPos)), E = vEye - vWorldPos;
    if (abs(gl_FragCoord.w - 1.0) > 1e-5 && dot(N, E) < 0.0 &&dot(N, S) * dot(S, E) < 0.0) N = -N;
    oNorm = vec4(N, 0.0);
}
