# gpu-driven step 14: skinned meshes in the cluster path (2026-12-13)

Hive topic 384, step 14. Skinned meshes with a cluster DAG draw their cut (step 12's selection) in every pass that
draws them, on Metal and Vulkan/MoltenVK. GL 4.1 keeps drawing them whole (it has no cluster path, step 12).

## Data side (ce3e169e3)

- `SkeletalMeshAsset::clusters`: the DAG of the skeletal mesh (CHUNK_CLOD, the same chunk as a static mesh's). Loading
  hands it out only while it still fits the mesh (triangle and vertex count), as for static meshes.
- `ClusterBuild::build(const SkeletalMeshAsset&)` and `writeToFile` build it for skeletal meshes too.
- `HE::clusterVertexSources` (ClusterMesh.h): for every DAG vertex the source vertex it was quantized from (~0u when
  none). The simplifier keeps source vertices, so for a DAG built from the mesh every vertex finds one.

## Runtime

**One idea carries both backends:** `ClusterArena::ensureSkinned` writes the DAG's indices as the mesh's *own* vertex
indices (through `clusterVertexSources`). A cut is therefore the classic draw of the character with a different index
source: the posed copy of step 9, or vertex skinning, with the same vertex buffers. No extra posing, no vertices of
its own (the first version posed the DAG's 131k vertices per character as well: +1.7 ms at 16 characters on Metal).
Cluster spheres are unbounded (they hold the bind pose); a character is culled whole by its pose's box.

- Arena per backend, apart from the static one; one bucket per skinned object; a GPU-scene-shaped instance per object
  and frame (transform, pose box, casts-shadow); one selection for the camera, one over every shadow view.
- A DAG of another vertex count than the drawn mesh draws whole (a reimport not yet seen); more than 16 sections on
  Vulkan draws whole (`kClusterMaxSections`). A skeletal reimport clears the skinned arena (the invalidation loop).
- Both arenas now keep each section's source run (Vulkan's whole-section fallback for a full pool).

**Metal** (`MetalRenderer.mm`): `PrepareSkinGpu` fills `m_skinClu` and runs the camera selection
(`SelectSkinClusters`, the tail shared with the static sites: `ApplyClusterTables`, `DispatchClusterSelect`); the
shadow selection runs before the depth layers. Cut drawn in the camera pass (forward `EncodeSkinnedObjects`, new
`m_skinClusterPipeline` = vertexMainCluster + fragmentMain; deferred draws skinned meshes forward too), sun and local
shadow layers, velocity (`velocityVertexCluster` reads last frame's vertices at buffer 4: the static site binds its own
vertices there, the skinned one last frame's posed copy), SSAO (not the MRT form) and the GI pre-pass.

**GI BLAS refit (Metal, found by the measurement):** the posed characters' BLAS were built from scratch every frame:
`GIAccel` 24.3 ms of 26 ms at 16 dense characters. Now kept per entity and refit in place
(`MTLAccelerationStructureUsageRefit`), built again only for a new character or another index buffer/triangle count.

**Vulkan** (`VulkanRenderer.cpp`): `selectClusters` split into `buildClusterTables` + `dispatchClusterSelect`;
`prepareSkinClusters` / `selectSkinClusters` / `drawSkinCut` (binds the site's index pool, one indexed-indirect draw
per slot). `drawPosedSkins` takes the site (camera depth, GI G-buffer, reflection pre-pass, SSAO: camera; sun cascades,
local layers, GI skin cascades: shadow, view = index into `m_shadowViews`). The forward skinned colour pass and the
velocity pass find the object by entity and draw the cut per section. The written `firstInstance` is ignored there
(only `scene_instanced.vert` reads `gl_InstanceIndex`).

## Measured (M5, 1280x720, `HE_DUMP_SKINDENSE=192`: a bumpy tube of 98304 triangles, weights blended over y 1.2..1.8)

| | Metal | Vulkan (GI off, see traps) |
|---|---|---|
| classic vs cut, bent 0.5 deg/frame | 25 px > 16 (edges) | 45-80 px > 16 (edges, run noise 11 px) |
| coarse control `HE_CLUSTER_ERROR_PX=64` | 586 px, tube closed, no holes | 874 px |
| shadow-only control `HE_CLUSTER_SHADOW_PX=64` | (with camera) | 193 px, shadow edge only |
| TAA, bend 2 deg/frame: cut vs classic / control `HE_TAA_SKINVEL=0` | 25 / 225 px | 41 / 394 px |
| forward path classic vs cut / coarse | 31 / 548 px | not run |
| GPU, 16 characters near / far | 26.8 -> 26.3 / 26.2 -> 25.9 ms (before refit) | ~7.0 ms both, no measurable change |
| GPU, 16 characters far, refit | 26.2 -> **4.2 ms**, pixel-identical (0 px), GIShadow unchanged | no posed BLAS on Vulkan |

## Handoff

- **Topic / step:** 384, step 14 (Mac backends; PC gaps go to step 20).
- **Branch / commit:** `claude/project-thread-m36wtj` @ fbd315e26, e51e03a21 (Metal), the commit with this doc (Vulkan).
- **Verified:** the table above (`scripts/he_shot.py` + `pixel_shift_metric.py`, `HE_DUMP_GPUTIME`/`GPUPASSES`),
  `test_cluster_build.cpp` 7/7 (new: the skinned arena's indices are source vertices, its source runs, the fallback).
- **Not verified:** a skinned mesh with several sections; local (point/spot) shadow layers with a character (code shares
  the sun's path); the Vulkan whole-section fallback at runtime (no pool overflow in these scenes; its indices are
  unit-tested); real PC hardware.
- **Decisions taken:** the cut reuses the posed/skinned vertices (index remap) instead of posing DAG vertices; skinned
  objects stay out of the visibility buffer (step 13); GL 4.1 stays classic; the skinned BLAS is refit, never rebuilt
  periodically (trace time unchanged over 60 bent frames).
- **Traps:** on Vulkan with GI on, about one run in five shows a black square at the dense tube's top, in the classic
  path as well. Gone with GI off (0/6) and with step 9's `compositeSkinCsm` skipped (0/6); still there with the GI
  G-buffer's skinned draw skipped. Probably one NaN in the raw sun mask spread by the a-trous passes; the composite
  itself can only darken, so look at what feeds it (the skin cascades' layout transition into the compute read, the
  per-frame params; that image has no per-frame copy and its render pass's dependencies name only fragment stages,
  not the compute read). Rate: 4 of about 30 runs, then 0 of 20 (10 of them with a full barrier before the composite,
  10 without), so a barrier probe proves nothing yet. Witness: the command of row 1 with `RHI=Vulkan`, count black
  pixels near the tube over many runs.
- **Next steps:** 1. the Vulkan black square above (step 9's composite).  2. Step 15.  3. Step 20 PC gaps: D3D11/12 and
  GL 4.5 have no cluster path for skinned meshes either.
