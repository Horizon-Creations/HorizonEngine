// A plant's local matrix from its 16-byte pose (FoliageStore::pose, gpu-driven step 8): xyz the position's float bits,
// w = yaw (low 16 bits, a full turn) | scale (high half). The same text as MaterialShaderLibrary::foliagePoseGlsl().
// Included by the *_foliage twins (the plain shader compiled with -DHE_FOLIAGE), the pose at location 3, instance rate.
layout(location = 3) in uvec4 aFolPose;
mat4 heFolLocal(uvec4 p) {
    float a = float(p.w & 0xFFFFu) * (6.2831853 / 65536.0);
    float s = unpackHalf2x16(p.w).y;
    float c = cos(a), n = sin(a);
    return mat4(vec4(c * s, 0.0, -n * s, 0.0), vec4(0.0, s, 0.0, 0.0), vec4(n * s, 0.0, c * s, 0.0),
                vec4(uintBitsToFloat(p.xyz), 1.0));
}
