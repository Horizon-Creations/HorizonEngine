# Rendering gaps found in the medieval village (2026-12-22)

Eight gaps seen while the reflections were fixed (`docs/gi-reflection-textures-2026-12-22.md`), closed one by one, one commit each.
ok = done and looked at, built = compiles and is tested, not seen on that backend.

| # | Gap | D3D12 | D3D11 | Vulkan | OpenGL | Metal |
|---|---|---|---|---|---|---|
| 1 | Bounced light is white for textured objects | ok | built | ok | built | CI only |

## 1. The bounce has the objects' colour

A probe ray read one colour per object, and it was white for every textured material (4971 of 4971 objects in the village). It is
now the mean of the object's materials by area, textures and parameters included (`GiSurfaceTable::meanAlbedo`), so the
kernels did not change. Shade gets darker and warmer: the white bounce lit it too much.
`HE_GI_LOG_INSTANCES=200` on Vulkan / D3D11 prints the colours: 0 of 4971 are white now.
