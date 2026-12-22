# GPU-driven foliage: per-plant cull and cluster DAGs (2026-12-13)

Topic 384 (GPU-driven rendering), done after step 14. Connor asked that foliage (trees) get the cluster path too, so
that culling and drawing cost less.

## What was measured first (Präsi x20, Metal, pinned view)

* Foliage costs 36.5 ms of GPU time. Meshes of 1200+ triangles account for 22.5 ms of that: 11.6 ms opaque, 10.8 ms masked.
* All 787,590 plants were already inside the camera frustum, so the per-plant sphere test saved no time here. It does
  cut the plants per shadow cascade (witness field: cascade 0 went from 4064 to 2061 plants).
* Occlusion culling is off by default in Präsi. That lever is not measured yet.

## What landed

| Commit | What |
|---|---|
| be66d9254 / 3854aa0f2 | Sphere test per plant in the foliage cull (Metal / Vulkan). Turn off with `HE_FOLIAGE_PLANT_CULL=0` |
| e4c66936f | Metal: an opaque level mesh with a DAG draws its 1 px cut. `foliageClusterKernel`, `DrawFoliageSlot` |
| a5b572d54 | Vulkan/MoltenVK: the same in `foliage_cluster.comp` / `drawFoliageSlot`, plus a fix for the Vulkan particle buffer overrun |

* `ClusterArena::ensureOwnVertices` remaps a static mesh's DAG indices onto the mesh's own vertices
  (`ClusterArena.cpp`). Each cluster then draws through the plain foliage pipelines, with the plant pose as its
  instance attribute.
* The kernel runs one thread group per (view, clustered slot). It tests each plant the cull appended against every
  cluster in its mesh, using the camera's 1 px metric in every view so shadows match what the camera sees, and the
  view's planes plus a 0.5 wind reserve. Each selected cluster gets its own list and indirect arguments.
* Masked materials (leaf cards) keep the whole mesh, because a coarser cut would thin the leaves out. Forcing them
  onto the path cost 0.6 ms in Präsi (84.0 → 84.6 ms), but that says little: a plant count per slot (camera view,
  frame 90) shows the trees there draw almost only as their LOD levels (28-34k tris, 10-88 plants, no DAG, the levels
  have their own ids) and impostor cards (32 tris, ~7k plants). The full 42k-tri trees did not appear at all. Whether a
  DAG should replace the LOD chain of a tree is open.
* Budget: 8M list entries per cull. Beyond that, the slots draw whole and a warning is logged once.
* `HE_FOLIAGE_DAG=0` turns it off. It is not named `HE_FOLIAGE_CLUSTERS`, because FoliageExtract already uses that
  name for the CPU clusters.

## Results (HE_GPU_CULL=1, DAGs on the five opaque props in the pfol copy)

| Backend | GPU off → on | Image (ground, rows ≥ 220) |
|---|---|---|
| Metal | 89.2 → 80.6 ms (shadow 41.3→39.2, SSAO 16.0→12.8, G-buffer 27.7→24.4 in the detailed run) | 5 px over 8/255 (max 23). Run against run: 0. 8 px control: 48 |
| Vulkan (MoltenVK) | 76.8 → 68.3 ms (shadow 33.0→30.7, SSAO 16.1→13.2, G-buffer 17.5→14.1) | 0 px over 3/255. 40 px control: 19 px over 8 |

Triangles in view: 8.52M → 2.14M.

**Vulkan particle fix:** `drawParticleBatches` grew its buffer through `uploadGiBuffer` with size 20 and a large
reserve. `uploadGiBuffer` only reallocates when the size grows, so the copy ran past the end of the old buffer.

* Without the GPU cull, every run crashed with SIGBUS.
* With the GPU cull, 10–15 % of runs ended in a device lost around frame 100.
* It now destroys the old buffer first. 24 of 24 runs were clean afterwards.

## Gaps (step 20 / PC)

* **D3D11, D3D12, GL 4.5:** no foliage cluster path (no GPU foliage cull port either).
* **GL 4.1 (macOS):** no compute shaders and no indirect draws, so there is no GPU foliage path at all. It stays on
  the CPU clusters.
* **MoltenVK:** multi-draw indirect is split on the CPU (no indirect count). A clustered slot is one
  `vkCmdDrawIndexedIndirect` with `drawCount = clusterCount`.

## Handoff

* **Verified:**
  * GPU A/B on Metal and Vulkan: the numbers above, from two runs each on Metal.
  * Ground image diffs: the numbers above, plus the region of largest difference on Metal, checked by eye with no
    visible artifact.
  * `tests/test_cluster_build.cpp`: `ensureOwnVertices` gives the same indices as `ensureSkinned`, no unbounded
    spheres, and nullptr without a DAG. 7 cases, 424 assertions.
  * Vulkan stability: 12 of 12 runs with the GPU cull on and 12 of 12 with it off.
* **Not verified:**
  * The overflow budget path.
  * Since verified: budget overflow (pixel-identical to DAG off on both backends), TAA in motion (no smearing,
    weak evidence: the spin pose is not deterministic), MoltenVK CPU encode +5 ms (GPU-bound, frame still ~8 ms faster).
  * Real D3D/Windows hardware.
* **Next steps:**
  1. Masked trees: build a DAG for the LOD levels too (or let the DAG replace the chain), then A/B with the
     `blendMode == 0` condition dropped. Until then they stay whole.
  2. Hi-Z occlusion for foliage: the foliage kernel reads no pyramid at all, and foliage is no phase-1 occluder.
     Not built, no ceiling measured (moved to step 18).
  3. Done (a4c5a5a7a): the Static Mesh tab has a Cluster LOD switch (Detail levels) that builds or drops the DAG and
     saves it in the asset; MeshImporter builds it by default when every material is opaque. Meshes imported before
     this keep no DAG until the switch is turned on (nothing is rewritten on open). A re-import applies the default again.
