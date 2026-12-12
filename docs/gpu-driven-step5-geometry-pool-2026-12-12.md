# GPU-driven step 5: the geometry pool (Mac backends)

Hive topic 384, step 5. Plan: `docs/gpu-driven-analyse-2026-12-08.md` (step 3, item 3 "Globaler Mesh-Pool").
Since 2026-12-11 the topic is built on the Mac only (Metal, Vulkan through MoltenVK, GL 4.1); the PC gaps go to
Hive step 2239 and the section "Open on Windows" below.

## 1. What changed

Every static mesh's vertices and indices now live in ONE vertex and ONE index buffer per backend, at offsets the
pool hands out. Before, each `GpuMesh` had two buffers of its own.

- `src/HE_Rendering/include/HorizonRendering/GeometryPool.h`: backend-free. `allocate(vbBytes, ibBytes)` returns a
  `Range` (vertex offset 32-byte aligned = one interleaved pos3+normal3+uv2 vertex, index offset 4-byte aligned).
  A full pool grows (doubling) instead of failing; the backend then makes bigger buffers with the old bytes.
  `release(range, frames)` + `tick()` per real frame: a range comes back only after the frames in flight.
  It sits on `HE::vkup::RangeAllocator` (coalescing first fit, already tested), which got `grow()`.
- `tests/test_geometry_pool.cpp`: disjoint aligned ranges across growth; release only after the frames in flight
  and neighbours merge; 60 s of sculpt-like churn (3 replacements per frame, 3600 frames) keeps the capacity flat
  after the warm-up.
- **Metal** (`MetalRenderer.mm`, `GeoUpload` / `GeoRelease` next to `RetireGIObject`): `GpuMesh` holds `geo`
  (its range) instead of `vertexBuf`/`indexBuf`, so every unconverted site failed to compile and was moved to
  `m_geoVB`/`m_geoIB` + offsets: shadow pass, depth prepass, GI G-buffer, forward and deferred geometry passes,
  translucent tail (`TPDraw::vbOffset`), water reflection pre-pass, outline/preview loops, material and mesh
  previews (`EncodeMeshPreview` takes the offsets), HW-RT BLAS (`vertexBufferOffset`/`indexBufferOffset`), the GI
  hit-normal table (`gpuAddress + offset`), the GI ground meshes, and sculpt invalidation (`GeoRelease`).
  Storage stays Shared, a deliberate deviation from the plan's "MTLHeap Private + Blit": the M-series memory is
  unified, a private copy would cost a staging blit per upload and buy nothing measurable (draw-time A/B and the
  load spike below are unchanged against per-mesh buffers).
  A grown buffer retires the old one through `RetireGIObject` (frames in flight still read it).
- **Vulkan** (`VulkanRenderer.cpp`, `createMeshBuffers` + `growGeoBuffer`): the same pool in two device-local
  buffers; a grow copies the old bytes on the GPU between two transfer barriers in the upload batch and retires the
  old buffer like a grown GPU-scene table. All eleven bind sites go through `bindMesh()`; the motion trails keep
  their own host-visible buffers (`geo` empty). HW-RT BLAS inputs are CPU copies already, untouched.
- **GL 4.1**: no change. Without base-vertex-free multi-draw and SSBOs a shared buffer buys nothing there; it stays
  on its own buffers (the plan's CPU fallback).

`HE_GEO_POOL_KB=<n>` starts both buffers at n KB, so any scene walks the grow path (the witness below).

## 2. Verified (M5, 2026-12-12, baseline = deploy of 8df814826)

| Check | Result |
|---|---|
| `test_geometry_pool` (+ `test_vulkan_upload_alloc`) | green; churn capacity flat after warm-up |
| Full ctest | 423/423 (one early full run had `test_gpu_scene` fail once under `-j 8` without output; not reproduced in 10 parallel repeats and four more full runs) |
| Metal pixel A/B (`he_shot`, `HE_SKY_TIME=30`): sections, instances, GI, tile world, tile world + GI, preview | 0 to 59k px at max 4, the same as base against base (8k to 54k px at max 3 to 4); tile/preview 0 px |
| Vulkan (MoltenVK) pixel A/B: sections, instances, GI, tile world | with sky base against base already 128k px (clouds); `NOSKY=1` sections: 532 px at max 1 |
| Grow path, `HE_GEO_POOL_KB=4`, sections `NOSKY=1` | Vulkan 164 px max 1, Metal 2745 px max 3 against base; real Präsi scene grows 12 times on both, 0 errors |
| Perf A/B Metal, 2 runs each (`he_perf_capture`, 300 frames) | Präsi 8.2 ms CPU / 5.7 to 6.1 ms GPU both; scene b 8.3 to 8.8 / 17.4 to 18.0 both; scene d 363 to 377 ms both (draw-bound); VRAM equal (1291 / 1130 / 1320 MB) |
| Präsi on Vulkan | 7.4 against 7.6 ms GPU p50, 0 errors |
| Many meshes, NOSKY, `HE_GEO_POOL_KB=4` (forced grows) against base: scene b (350 draws, 813 visible) and Präsi, Metal forward, Metal deferred, Vulkan | 0 px differ on all six |
| Same with GI + GI reflections on (Metal; the hit-normal table reads `gpuAddress + offset`) | 220 / 397 px (GI temporal noise, max 1 / 7); mirror spheres show the scene |
| `ctest -j 8 --repeat until-fail:10 -R "gpu_scene|extract_delta|geometry_pool"` + three more full runs | all green |

| Mesh table (`GpuMeshEntry`, 16 B per mesh id: first index, index count, base vertex, resident) with `HE_EXTRACT_VERIFY=1` + `HE_GEO_POOL_KB=4`, Präsi and scene b, Metal and Vulkan, 300 frames | 0 table and 0 scene-table mismatches; tile world with camera pan likewise |

| Cell unload release (`test_cell_runtime`, new case): cells 0 and 2 share a mesh, 1 and 3 have their own | leaving cell 0 releases nothing (cell 2 still names it); leaving cell 1 releases exactly its mesh, once |
| `vramUsedMB` on Vulkan (VK_EXT_memory_budget, MoltenVK offers it) | Präsi 2222 of 18186 MB device-local (was 0 = unknown); Metal already reported it |
| Load spike as the teleport stand-in (warmup 0, 240 frames, one run each; the first frames upload every mesh) | worst frame Präsi Metal 841 / 872 / 909 ms (base / pool / pool forced to grow), Vulkan 458 / 480 / 475; scene b Metal 514 / 537 / 542, Vulkan 776 / 535 / 520; p99 and frame sums alike. The spike is the load itself (shaders, parsing), the pool moves it within run noise |

Expected: the pool alone moves no draw count. It is what the indirect draws of the next steps need (one buffer
pair, a mesh = offsets).

Not verified: a sculpt drag in the live editor (the churn test covers the allocator, the release path is the same
as an invalidated mesh's); GL is unchanged.

## 3. Open on Windows

- The game's cell release is backend-free and runs there too; D3D12/D3D11/GL `vramUsedMB` stays the PC's (step 2 gate).
- D3D12 and D3D11 still give every mesh its own buffers; GL 4.5 likewise. To do on the PC: the same `GeometryPool`
  in a DEFAULT heap (D3D12, `CopyBufferRegion` for a grow) and a default buffer (D3D11), bind with offsets.
  Recorded in Hive step 2239.

## Handoff

- **Done:** pool + test, Metal and Vulkan converted, A/B above. GL 4.1 deliberately unchanged.
- **Where:** `GeometryPool.h`; Metal `GeoUpload`/`GeoRelease` (next to `RetireGIObject`), tick in the real-frame
  ageing block; Vulkan `growGeoBuffer`/`createMeshBuffers`, `bindMesh()`/`drawable()` in the header, tick after the
  retired meshes.
- **Mesh table:** `GpuSceneMirror` table `Meshes` (`GpuMeshEntry`), filled after `update()` by `resolveMeshes()`
  from the backend's mesh cache (never loads), `invalidateMesh()` on a sculpt eviction, `meshesMatch()` in verify
  mode. Uploaded like the other tables. Step 7's culling kernel writes indexed-indirect args from it. The
  invalidation path is covered by `test_gpu_scene` only; no live witness triggered a mesh eviction.
- **Lifecycle:** `CellRuntime` collects what an unloading cell's tree names (`collectAssetRefs`, LOD levels
  included) and, once streaming is quiet, hands what nothing in the world names any more to
  `ICellHost::releaseCellAssets`. The game (`GameApplication::releaseCellAssets`) unloads static meshes only, and
  only those that can come back (`ContentManager::canReload`: a mounted pak or the content walk has them; not engine
  built-ins, not runtime-generated ones); pinned ones refuse. It invalidates the mesh and its detail levels in the
  renderer: pool range back after the frames in flight, HW BLAS retired, GI `GiBlasStore::erase` (Vulkan/GL). Materials
  and textures stay: a staying mesh's own sections may name them, which the reference walk does not see. The
  editor's Play keeps everything (default): its edited scene shares the assets. A camera that never stops streaming
  defers the release (no churn while moving). Metal's mesh eviction now retires the BLAS and the mesh's own texture
  (the texture leaked before). Vulkan fills `vramUsedMB`/`vramBudgetMB` from VK_EXT_memory_budget.
- **LOD0 pins:** no CPU consumer (physics, navigation, picking, CPU occlusion) keeps a mesh pointer across frames
  without an entity naming it; they all read through the world, so the reference check is the residency rule.
  `acquireStaticMesh` stays for a future holder.
- **Game witness** (`HE_GAME_CAMTRAVEL=<m>`: the scene camera goes that far along +X and back in 40 s and logs
  VRAM, draws and cells every 5 s): four 100 m cells of Präsi props, cells 0 and 2 sharing a mesh. Metal and
  Vulkan alike: leaving cell 0 releases nothing, leaving cell 1 releases its 2 meshes, VRAM falls 12 MB
  (Metal 407.7 → 395.6) and comes back when the cell returns, every way out and back, no new error. Not verified:
  a picture. In this hand-made loose game folder no mesh draws (`visible=0/48`) with the pre-branch runtime
  (`deploy-before`) as well, so it is the folder's setup, not this change; the release itself is in the counts.
- **Arrival off the main thread:** a load worker now parses a static mesh's body too (`readStaticMeshBody` via
  `preparseMesh` beside `splitChunks`, `AsyncResult::mesh`); `parseAndRegisterAsset` only registers it. The mesh
  upload no longer loads its material and texture: Metal makes the base-color texture on the first editor preview
  (`MeshPreviewTexture`, no scene pass samples it), Vulkan and GL ask `ContentManager::peekMaterialRef`/
  `peekTextureRef` (resident or an async request, never a load; a path that failed once is not asked again) and
  try again in `resolveMesh` while `albedoPending`/`texturePending`. Witness, heavy cells (7 MB fir, island tree),
  camera out and back, Metal: worst frame 17.4 → 11.2 ms, median 8.4 ms, no `ContentManager::load` in a frame any
  more (before: 9.2 ms of it inside `RefineBounds`). Vulkan: `Vk::MeshUpload` ≤ 3.3 ms, `Vk::AlbedoUpload` ≤ 1.4 ms.
  What is left on arrival is not mesh work: Vulkan warms 2 material pipelines on first sight (7.4 ms, step 6) and
  the shadow cache re-renders when cells change (`ShadowPrepare` 4.8-10 ms on both; step 9/10's GPU-culled
  shadows). Not verified: a picture of the editor's mesh thumbnails after the lazy texture (same code, moved).
- **Next (step 6):** bindless + GPU material table; then step 7 draws indirect from the instance + mesh tables.
