#version 450

// The visibility ID pass (gpu-driven step 13), behind scene_instanced.vert -DHE_VIS: per pixel the cluster draw's command
// + 1 and the triangle within it. The resolves (vis_resolve.frag, MaterialShaderLibrary::visibilitySource) rebuild the
// surface from these two.

layout(location = 3) flat in uint vCmd;
layout(location = 0) out uvec2 oId;

void main()
{
    oId = uvec2(vCmd, uint(gl_PrimitiveID));
}
