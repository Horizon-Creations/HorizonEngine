#version 450

// The visibility resolve's vertex stage (gpu-driven step 13), Metal's vertexVisTile: a slot's tiles from the classify
// (vis_classify.comp) as quads, six vertices each; the fragment stage is vis_resolve.frag or a material's visibilitySource.

layout(std430, set = 2, binding = 7) readonly buffer Tiles { uint t[]; } tiles;
layout(std140, set = 2, binding = 5) uniform HeVisR { vec4 color; vec2 size; uint slotStart; uint slotCap; uint tileBase; } heVisR;

void main()
{
    const uint t = tiles.t[heVisR.tileBase + uint(gl_VertexIndex) / 6u];
    const uint k = uint(gl_VertexIndex) % 6u;
    const vec2 corner = vec2((k == 1u || k == 2u || k == 4u) ? 1.0 : 0.0, (k == 2u || k == 4u || k == 5u) ? 1.0 : 0.0);
    const vec2 px = min((vec2(t & 0xFFFFu, t >> 16u) + corner) * 16.0, heVisR.size);
    gl_Position = vec4(px / heVisR.size * 2.0 - 1.0, 0.0, 1.0);
}
