# Rendering gaps found in the medieval village (2026-12-22)

Eight gaps seen while the reflections were fixed (`docs/gi-reflection-textures-2026-12-22.md`), closed one by one, one commit each.
ok = done and looked at, built = compiles and is tested, not seen on that backend.

| # | Gap | D3D12 | D3D11 | Vulkan | OpenGL | Metal |
|---|---|---|---|---|---|---|
| 1 | Bounced light is white for textured objects | ok | built | ok | built | CI only |
| 5 | D3D11 has no reflections | - | ok | - | - | - |
| 4 | Without ray tracing hardware every ray tries every object | ok | ok | ok | built | CI only |

## 1. The bounce has the objects' colour

A probe ray read one colour per object, and it was white for every textured material (4971 of 4971 objects in the village). It is
now the mean of the object's materials by area, textures and parameters included (`GiSurfaceTable::meanAlbedo`), so the
kernels did not change. Shade gets darker and warmer: the white bounce lit it too much.
`HE_GI_LOG_INSTANCES=200` on Vulkan / D3D11 prints the colours: 0 of 4971 are white now.

## 4. A tree over the instances for the software kernels

`GiInstanceTree` puts a tree behind the instances, in the same buffer: no new binding anywhere. All software kernels (shadow, probe,
reflection) walk it. An unmoved scene keeps its tree. `HE_GI_FORCE_SW=1` forces these kernels on D3D12, Vulkan and Metal.

Village, editor viewport 1211 x 641 facing the mirror, RTX 4070, ms:

| | reflections | sun shadow | probes |
|---|---|---|---|
| D3D12 before | 16.6 | 26.6 | 7.0 |
| D3D12 now | 2.9 | 5.9 | 1.8 |
| Vulkan before | 23.8 | 14.0 | 6.4 |
| Vulkan now | 3.0 | 1.8 | 2.1 |

## 5. Reflections on D3D11

They were switched off for costing a flat 22 ms: every ray tried every object. With the tree `GIRefl` is 2.9 ms in the exported village
(1080p, Low, a mirror in view), so the capability is on. The sky for rays that miss is baked as on D3D12, a face a frame, so a
mirror shows the clouds. Known rest: the instance buffers are made anew each frame.
