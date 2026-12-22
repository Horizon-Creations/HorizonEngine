# Rendering gaps found in the medieval village (2026-12-22)

Eight gaps seen while the reflections were fixed (`docs/gi-reflection-textures-2026-12-22.md`), closed one by one, one commit each.
ok = done and looked at, built = compiles and is tested, not seen on that backend.

| # | Gap | D3D12 | D3D11 | Vulkan | OpenGL | Metal |
|---|---|---|---|---|---|---|
| 1 | Bounced light is white for textured objects | ok | ok | ok | ok | CI only |
| 2 | Ray-traced sun shadows of leaves are solid | ok | ok | ok | ok | CI only |
| 3 | The bounce does not know the tile landscape's ground | ok | ok | ok | ok | hardware kernels had it, software ones not |
| 4 | Without ray tracing hardware every ray tries every object | ok | ok | ok | ok | CI only |
| 5 | D3D11 has no reflections | - | ok | - | - | - |
| 6 | Grass and figures are missing in reflections | ok | ok | ok | ok | hardware only, CI only |
| 7 | Timber under the eaves mirrors the sky | ok | ok | ok | ok | CI only |
| 8 | Leafy shadow maps (GI off) only on D3D12 | ok | ok | ok | ok | CI only |

## 1. The bounce has the objects' colour

A probe ray read one colour per object, and it was white for every textured material (4971 of 4971 objects in the village). It is
now the mean of the object's materials by area, textures and parameters included (`GiSurfaceTable::meanAlbedo`), so the
kernels did not change. Shade gets darker and warmer: the white bounce lit it too much.
`HE_GI_LOG_INSTANCES=200` on Vulkan / D3D11 prints the colours: 0 of 4971 are white now.

## 2. Leafy shadows with GI on

The hole test of the reflections moved into the traversal all GI kernels share, so sun, lamp, probe and reflection rays pass through
Masked materials. On ray tracing hardware an instance is non-opaque only when one of its materials has holes, and the kernel
answers for its triangles (`GI_PROCEED`); that also replaced the reflections' "start again behind each hole" loop. The mask is read at
mip 0: a coarser one turns a card into all leaf or all hole.
Cost in the village (D3D12, mirror view): `GIShadow` 4.3 -> 4.5 ms with hardware, 5.9 -> 6.4 without.
Metal below macOS 13 has no mesh pointers and keeps solid leaves.

## 3. The ground bounces light

The probes march the tile landscape's height clipmap like the shadow and reflection kernels (one text for all three now) and take
its mean colour (`GiSurfaceTable::groundAlbedo`).

## The kernels' copies

- D3D: `kGiTraversalHLSL` + `kGiHeightfieldHLSL` + kernel. The three DXR files are GENERATED: `python scripts/gen_gi_hw_hlsl.py`.
- Vulkan: `gi_scene.glsl`, #included by the three kernels; the ray query variants are the same sources with `GI_HW_RT`.
- GL: `kGiTraversalGLSL` + `kGiHeightfieldGLSL` + kernel. Metal: `kGISWMSL`; hardware `kGIHitMSL` + kernel.

Reflection rays without ray tracing hardware go 1000 m now instead of 200 (`giReflRange`): far treetops no longer fade into the sky.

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

## 6. Grass and figures in reflections

The ray tracing scene is the shadow casters. Grass without a shadow, foliage clusters and skinned meshes were in no mirror.
`GiMirrorObjects` hands them to the REFLECTION kernels only, behind the scene's instances (`offsets.w` / instance mask 2; GL `tint.w` = 0):

- plants: small meshes that cast no shadow and the instances of foliage clusters, up to 60 m, the nearest 4096
- foliage is lit with an upward normal (`offsets.w` = 2), like the ground it stands on
- figures: one rigid static mesh per bone, placed by the bone's matrix, up to 100 m. No vertex work per frame; a joint overlaps
  instead of bending, which is not seen in a reflection

They shade nothing there (no any-hit ray meets them) and the probes and the sun shadow do not pay for them. `HE_GI_MIRROR_EXTRAS=0`
takes them out (the A/B). Cost facing the mirror on the plaza, three interleaved rounds: no GPU time (D3D12 0.29 ms, D3D11 2.95 ms either way), +0.7 ms CPU. The hardware kernels of the reflections skip the software tree. Metal: hardware ray tracing only.
Seen with a mirror in the meadow and three walking figures: D3D12 and Vulkan with and without ray tracing hardware, D3D11, OpenGL.
Found on the way: Vulkan built its top-level structure into one that was made for a smaller scene when the buffer still fitted.

## 7. No sky reflections where there is no sky

A rough surface reflected the sky cube whatever stood in front of it: timber under the eaves had a blue and yellow gradient. With GI
on, the probe field is now read along the reflected ray too: where its rays hit something (visibility atlas), the sky gives way to
the radiance from there (`heGIIrradianceAt`'s `spec`, `heGIOccludedSky`; the same lines in the four built-in scene shaders). Mirrors
(roughness below 0.1) keep the sky: the probes are too coarse for a picture, and mirrors are traced.

The bright dashes on thin window bars are NOT a reflection fault: they are there with reflections and GI off, too. They are bevels
narrower than a pixel that face the sky, hit by the pixel grid in places. The editor's screenshot renders one frame without temporal
anti-aliasing; in the viewport with TAA they are an even line. Nothing was changed for them (a normal-matched upsample and an edge-on
rule were tried, made no difference and were taken out again).

## 8. Leafy shadow maps on every backend

What D3D12 had (`docs/shadow-casters-masked-2026-12-22.md`) in D3D11, Vulkan, OpenGL and Metal: a Masked part of a caster is drawn with
the material's own mask (`MaterialShaderLibrary::resolveMaskedDepthShaders`), and shadow stand-ins with Masked materials work there too.
`HE_MASKED_SHADOWS=0` = solid, the A/B. One tree card on open ground, and the forest: the same shadows as on D3D12, no validation errors.
Vulkan: the shadow pass now draws from the material rings before `DrawScene`; whoever is first empties them (`m_matFrameOpen`).


## Handoff

- **Topic / step:** the eight rendering gaps of the medieval village, all eight
- **Branch / commit:** `claude/gi-rendering-gaps` (pushed; contains the merge of `claude/masked-shadows-d3d12`; NOT on `release/0.9.0`,
  which has the reflection textures only)
- **Done:** see the table
- **Files a reader must open:** `GiMirrorObjects.h`, `GiInstanceTree.h`, `GiSurfaceTable.h`; `HlslSources.h` (`kGiTraversalHLSL`),
  `shaders/gi_scene.glsl`, `scripts/gen_gi_hw_hlsl.py`; `updateGiAccel` / `EncodeGIAccelBuild` and the shadow pass of each backend;
  `MaterialShaderLibrary.cpp` (`heGIIrradianceAt`, `heGIOccludedSky`, `resolveMaskedDepthShaders`)
- **Verified:** full ctest (423, one source-count guard adjusted afterwards and run again), pictures on D3D12, Vulkan (both also with
  `HE_GI_FORCE_SW=1`), D3D11 and OpenGL, Vulkan validation layer
- **Not verified:** Metal at run time (CI compiles it, nobody has looked); lamp shadow layers with Masked casters; a graph material with
  moving vertices in the masked shadow pass; plants and figures in an exported game
- **Decisions taken:** plants and figures are seen by reflection rays only, they cost the shadow and probe rays nothing; foliage is lit
  with an upward normal in a reflection (the BLAS has no vertex normals, blade by blade it is dark and noisy); at most 4096 plants, the
  nearest to the CAMERA: about 14 m around it in a lawn of 6.5 plants per square metre, up to 60 m where they stand thinner
- **Pending / seen on the way, not done:** figures cast no sun shadow on any backend (`SkeletalMeshComponent::castsShadow` is read by
  nobody; `GiMirrorObjects`' pieces could be the casters); D3D11 draws ground in the shade a little darker and bluer than the other
  backends with GI off (it did before this branch); Metal's software kernels show no plants and figures; the GI pre-pass (and D3D12's
  SSAO one) draws Masked cards solid, so with GI on far tree cards get box-shaped sun shadows by day: the RECEIVER is wrong there,
  the rays do see the holes. It needs `resolveMaskedDepthShaders`' mask with position and normal behind it, as the shadow pass has
- **Traps:** the editor's screenshot is one frame without temporal anti-aliasing; `HE_MASKED_SHADOWS=0` also drops stand-ins with Masked
  materials, so an A/B in a forest compares two meshes: use one card on open ground; a mask that is a fine picture vanishes in the
  shadow map (its coarse mips average below the cutoff), that is what the stand-ins are for; `test_graph_instancing` counts source text
- **Next steps:** 1. look at it on a Mac. 2. shadows of figures.
