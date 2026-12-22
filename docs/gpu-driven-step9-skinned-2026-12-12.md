# gpu-driven step 9: skinned meshes (shadows, GPU skinning, GPU path), Mac backends

Topic 384, Hive step 2179. Before this step a skinned mesh was drawn only in the scene pass (bones in the vertex
stage): it cast no shadow on any backend, was missing from SSAO, the GI pre-pass and the ray-traced GI, and on Metal
had no velocity (TAA ghosting on a moving limb).

## What changed

**Metal (9a, c4b570c84).** `skinVertices` compute kernel poses every skinned mesh once a frame into a private buffer
(`SkinGpu`, `PrepareSkinGpu` right after the frame's walk; 32-byte static vertex layout). Every depth-like pass draws
the posed buffer through its static pipeline: sun cascades, point/spot atlas layers, SSAO, GI G-buffer pre-pass. The
velocity pass reads this and last frame's posed copy (`HE_TAA_SKINVEL=0` is the negative control). GI: one BLAS per
posed mesh per frame in `EncodeGIAccelBuild` (`m_skin.blas`, retired each frame).

**Vulkan/MoltenVK (9b).** `shaders/skin.comp` (same layout, ids clamped to 127) in `prepareSkinGpu`, before the shadow
map. `drawPosedSkins` draws the posed buffer in `drawDepthLayer` (cascades + local layers), the GI G-buffer, SSAO
(plain and reflection MRT pre-pass) and the decal depth. The skeletal vertex/bone buffers gained STORAGE usage.
MoltenVK has no `VK_KHR_ray_query`, so GI's sun mask is software rays that know no posed mesh. Decision: while GI is
on, the skinned casters get their **own cascades** (`m_skinCsm`, skinned meshes only, same cascade matrices), and
`shaders/gi_skin_shadow.comp` folds them into the raw sun mask right after the ray kernel: `min(raw, PCF)`, with
`shadowFactor()`'s cascade pick, bias and 3x3 PCF. The temporal/atrous passes then smooth it like the rays' result.
The full CSM stays full (fog volumes still sample it).

**GL 4.1.** No compute: `kSkinDepthVS` (bones in the vertex stage) draws the skinned casters into every cascade and
local layer in `renderDepthLayer`.

**Culling, all three.** `HE::posedSkinBounds` (`HorizonRendering/SkinBounds.h`): the bind box carried through every
palette entry (≤128) plus identity, times the transform. The skinned depth draws are culled per view with it; an
unknown bind box never culls. Test: `tests/test_skin_bounds.cpp`.

**Streaming.** A streamed skeletal mesh now registers only once its materials and their textures are resident, as
static meshes do since step 5 (`ContentManager::meshDepsReady` reads its MREF/MRFU/MSEC chunks; it is parsed on the
main thread). The backends' upload therefore finds them resident and loads nothing on the frame. Test: the skeletal
half of "an async mesh arrives parsed and with its materials" in `test_contentmanager.cpp` (fails with the gate off).

**Witness** (`EditorApplication.cpp`): `HE_DUMP_SKINTEST` column, `SKINFLOOR=1` floor + static control box,
`SKINCOUNT=N` columns (every other one bends the other way), `SKINLAMP=1` shadow-casting point light (shoot with
`DAYNIGHT=1 TOD=0`).

## Verified (M5)

- Sun shadow, `SKINFLOOR=1 TOD=15 DAYNIGHT=0 CAMX=3 CAMY=5 CAMZ=3 PITCH=-30 SKINTEST=1|3`, dark pixels in the column's
  shadow box (control box in brackets): Vulkan GI off 3774/3866 (762), Vulkan GI on 2727/2740 (701, before: 0),
  Metal GI on 2282/2286 (689). Side by side Vulkan GI on and Metal look alike. GL 4.1 GI off and on: shadow follows the pose.
- Point light at night, bent vs straight column: the shadow follows the pose on Metal, Vulkan and GL.
- `SKINCOUNT=3`: three posed copies of one mesh, each with its own pose and shadow, on all three backends.
- Static scenes unchanged: Vulkan ab10 `graph` and `gi` 0 px ≥3 against the 8e build.
- he_tests (landscape, material graph, reversed-Z, foliage, graph instancing, culling, skin, GI): 599/599.
- GPU time (`GPUTIME=300`, 1 vs 16 columns, GI off/on): Metal 5.33/5.50, 6.35/5.16 ms; Vulkan 7.22/6.83, 6.74/6.83 ms.
  All within run noise. The columns have 48 vertices each.

## Not verified

- Cost with real characters (10k+ vertices): the Metal per-frame BLAS rebuild and the Vulkan extra cascades grow with
  vertex count. Next measurement when a real character scene is in the witness set.
- Skinned meshes with several sections draw the whole index range into depth (same as the scene pass covers).

## PC gaps (Hive step 20)

- D3D11/D3D12: no skinned shadow casters, no compute skinning, no skinned GI pre-pass/SSAO.
- Vulkan on a PC with ray query: the skinned BLAS per frame (as on Metal) is not built; the skinned cascades in the GI
  mask cover it there too (same code path), but are untested on such hardware.
- GL 4.5: same code as 4.1 (`kSkinDepthVS`), not run on a PC.

## Handoff

- Code: `MetalRenderer.mm` (`PrepareSkinGpu`, shadow loop "Skinned meshes (step 9)"), `VulkanRenderer.cpp`
  (`prepareSkinGpu`, `drawPosedSkins`, `ensureSkinCsm`/`compositeSkinCsm`), `OpenGLRenderer.cpp` (`kSkinDepthVS`,
  `renderDepthLayer`), shaders `skin.comp`, `gi_skin_shadow.comp`.
- Watch out: `test_foliage_cluster.cpp` scans for `!obj.castsShadow` and needs `isCluster()` on the same line; the
  skinned loops name their object `so`.
- Next: step 10 (particle instance path on Vulkan; D3D parts go to step 20).
