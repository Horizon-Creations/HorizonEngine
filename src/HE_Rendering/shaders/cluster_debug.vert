#version 450
// The Clusters / Cluster LOD view modes on Vulkan (gpu-driven step 18), Metal's clusterDebugVertex: one draw per camera
// cluster command, read as a non-indexed draw so gl_VertexIndex is the place in the index pool (firstVertex = the draw's
// firstIndex); cluster_select.comp wrote each pool triangle's cluster beside it (binding 3, only while the view is on).
struct GpuInstance
{
    vec4  world[3];
    vec4  prevWorld[3];
    float boundsMin[3]; uint meshId;
    float boundsMax[3]; uint materialId;
    uint  flags; int paramIndex; uint sectionFirst; uint sectionCountAnchor;
};
struct HeCluster
{
    vec4  cull; vec4 self; vec4 parent;
    float selfError; float parentError; uint firstIndex; uint triangles;
    uint  section; uint miss; uint page; uint level;
};
layout(std430, set = 0, binding = 0) readonly buffer Verts     { float verts[]; };   // 8 floats per vertex, position first
layout(std430, set = 0, binding = 1) readonly buffer Instances { GpuInstance inst[]; };
layout(std430, set = 0, binding = 2) readonly buffer Pool      { uint pool[]; };
layout(std430, set = 0, binding = 3) readonly buffer PoolClu   { uint poolClu[]; };
layout(std430, set = 0, binding = 4) readonly buffer Clusters  { HeCluster cl[]; };
layout(std430, set = 0, binding = 5) readonly buffer Cmds      { uint cmds[]; };
layout(push_constant) uniform P { mat4 viewProj; uint row; uint dynBase; uint instances; uint byLevel; } pc;
layout(location = 0) flat out vec3 vColor;

vec3 hue(float h) { return clamp(abs(fract(h + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0, 0.0, 1.0); }

void main()
{
    const uint at = uint(gl_VertexIndex);
    const uint i  = cmds[pc.row * 5u + 4u] % pc.instances;
    const mat4 model = transpose(mat4(inst[i].world[0], inst[i].world[1], inst[i].world[2], vec4(0.0, 0.0, 0.0, 1.0)));
    const uint v = pool[at] * 8u;
    gl_Position = pc.viewProj * (model * vec4(verts[v], verts[v + 1u], verts[v + 2u], 1.0));
    if (at < pc.dynBase) { vColor = vec3(0.5); return; }   // a full pool drew this section whole: no cluster to name
    const uint c = poolClu[(at - pc.dynBase) / 3u];
    if (pc.byLevel != 0u)
        vColor = hue(fract(1.33 - 0.1 * float(min(cl[c].level, 7u))));   // as Metal: 0 green ... 7+ blue
    else
    {
        uint h = c * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
        vColor = hue(float(h & 1023u) / 1024.0) * (0.55 + 0.45 * float((h >> 10) & 3u) / 3.0);
    }
}
