# GPU-driven rendering, step 11: offline cluster build and the cluster mesh format (2026-12-12)

Spec: Hive topic 384, step 11 (analysis doc "Schritt 5"). Backend-independent (tools + content), built and tested on the
Mac. Nothing renders clusters yet: that is step 12.

## What it is

- **Format** `src/HE_Core/include/ContentManager/ClusterMesh.h` (+ `.cpp`): `HE::ClusterMesh` with groups (simplified
  sphere, error, DAG depth, page), clusters (group, `refined`, culling sphere, grid origin, per-axis bit widths,
  section, page + offset, counts) and pages of at most 128 KB. A group never straddles a page; pages are ordered
  coarsest level first, so every section's roots are in page 0. Per vertex: position on one mesh-wide grid
  (2^18 steps over the largest extent, 0.04 mm at 10 m), UV on one mesh-wide grid (1/16384), each stored with only the
  bits the cluster's own extent needs; octahedral normal 2 x 10 bits. Local indices 7 bit (at most 128 vertices). Shared vertices decode to
  identical floats in every cluster, so a cut has no cracks. `encode/decodeClusterMesh` (decode bounds-checks every
  index and range), `clusterMeshSource`, `ClusterMesh::selected` (the cut rule).
- **Chunk** `HAsset::CHUNK_CLOD`, optional tail chunk, no version bump. `StaticMeshAsset::clusters` holds it verbatim;
  `saveAsset` writes it back, so a re-save keeps it. The loader drops it (warning) when its source triangle/vertex
  counts no longer match the mesh (edited or reimported since). The packer copies it verbatim; the cooked (interleaved)
  form keeps the vertex count, so a packed DAG stays valid (tested).
- **Builder** `src/HE_Tools/src/MeshSimplify/ClusterBuild.{h,cpp}` (HorizonImporters, meshoptimizer's MIT demo
  `clusterlod.h`, include path in `src/HE_Tools/CMakeLists.txt`; nothing in HE_Core/HE_Game links meshoptimizer).
  Weld, then `clodBuild` per material section with the Nanite demo's setup (128 triangles, normals weighted, UV seams
  protected); positions shared by two sections are locked so sections meet without a crack.
- **Entry point** `asset_compiler --clusters <content_root> <mesh.hasset>...` writes the chunk into the mesh file.

## Verified (`tests/test_cluster_build.cpp`, 5 cases)

- Cut below every error = all 20480 source triangles at their grid positions, closed (0 open edges; the edge checker
  reports 3 for one removed triangle). Cuts at 5 thresholds closed and shrinking. Error and sphere monotonic along
  every `refined` link, depth >= 4. Two-section mesh: closed at 4 thresholds, pages coarsest-first.
- Two builds byte-identical; encode/decode round trip; truncated chunk refused.
- Written into a file, reloaded, re-saved, packed (cooked) and decoded from the pak; a mesh without the chunk loads as
  before; an edited mesh (one triangle less) gets no stale DAG.
- Size and time (icosphere with bumps, welded, release build, M5):

| Source triangles | DAG triangles | Clusters | Pages | Bytes | B / source triangle | Build |
|---|---|---|---|---|---|---|
| 1.31M | 2.62M | 21429 | 196 | 25.1 MB | **19.19** (target <= 20) | 1.6 s |
| 10.49M (two level-9 spheres, `HE_CLUSTER_BENCH=9 HE_CLUSTER_BENCH_COPIES=2`) | 20.96M | 171701 | 1427 | 186 MB | 17.70 | **13.1 s** (target < 60 s), 2.3 GB peak |

  A Debug build runs the size case on 328k triangles (the 1.3M generator is slow there); not timed, no Debug build here.
  The 20 B check is float-heavy third-party output: other compilers may land elsewhere (headroom 0.8 B).
- Real seamed meshes (Präsi foliage, disconnected leaf cards): FirA 70.6k triangles 36.6 B, island_tree_01_a 42.5k
  45.8 B, tree_small_02_a 42.7k 43.1 B per triangle (still smaller than their raw geometry chunks: 2.6 vs 4.3 MB). Cards
  simplify poorly (small clusters, sloppy fallback); foliage keeps its own path (step 8).
- he_tests cluster/contentmanager/auto_lod/hpak/asset-ref/meshlet/simplifier: 219 cases green.

## Not verified / decisions

- The spec's byte-aligned layout ("16-bit position relative to the cluster box") is replaced by per-cluster bit widths on a
  mesh-wide grid: the byte-aligned layout measured 25.8 B/triangle, and per-cluster boxes would crack.
- The whole DAG stays resident with the loaded mesh; step 16 splits pages into pak entries and streams them.
- No editor action yet (step 18 tools); a mesh gets clusters through `asset_compiler --clusters`.

## PC gaps (Hive step 20)

None of its own: format and builder are platform code. The Windows build of HorizonImporters (the demo include path,
`clusterlod.h` under MSVC) is not compiled here.

## Handoff

Step 11 done. Next (step 12, cluster LOD at runtime): upload `ClusterMesh` pages into the geometry pool, a per-view
compute pass that walks groups/clusters with `selected()`'s rule on a projected error (clusterlod.h's comment at
`clodBounds` gives the formula), and draws the surviving clusters indirect. Make a test mesh with
`asset_compiler --clusters`. The cut rule and the decode in `ClusterMesh.cpp` are the CPU reference for the shaders.
