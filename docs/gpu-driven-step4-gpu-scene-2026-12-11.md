# GPU-driven rendering, step 4: GPU scene data, incremental extraction (2026-12-11)

Topic 384, step 4 ("GPU-Szenendaten"). Metal first; the other backends keep drawing as before and pick up
the GPU tables on the PC (see Handoff).

## 1. What was slow

Scene d (100k static mesh entities, 25k with per-entity params, Mac M5, Metal), per frame before this step:

| Scope | ms |
|---|---|
| `Extract::meshes` (build 100k `RenderObject`s) | 5.6 |
| `out.clear()` (destroy them again, 25k param vectors) | 1.8 |
| `RenderExtractor::extract` total | 8.7 |

`HE_COOK_STATIC=1` changed nothing there (6.35 vs 6.50 ms): scene d's override entities are `Walk` rows, and
even Ready rows are rewritten into a freshly cleared array every frame.

## 2. What changed

* **Kept objects.** `RenderWorld::objects[0, meshObjectCount)` survives from one walk to the next
  (`RenderExtractor::extract`, the swap around `out.clear()`). `extractMeshes` compares every input it reads per
  entity against a snapshot (`HE::MeshSnap`: world matrix, mesh, LOD bias, shadow flags, material, param
  overrides, slot overrides, LOD current/levels/LOD0) and rebuilds only the slots that differ. Compared, not
  signalled: components are written by reference all over the engine.
* **Asset side:** `ContentManager::meshMaterialRevision()` moves on every load, register, replace and unload of a
  mesh or material and on every `getStaticMeshMutable` / `getMaterialMutable`. A move = full rebuild.
* **Order:** `out.objects` is now in pool order (the view's order reversed), so a spawn appends one slot and a
  destroy (entt swap-and-pop) refills one hole; every other slot stays. Hidden/inactive entities still shift the
  slots after them (filtered list).
* **Water** (materials whose waves follow the wind) is rebuilt every walk (`MeshSnap::always`).
* **Dirty list:** `RenderWorld::dirtyObjects` (slots rebuilt) / `objectsAllDirty`.
* **Cooked block superseded:** with the incremental walk on, the cooked static block is not used
  (it could not see raw writes; the walk does). `HE_EXTRACT_INCREMENTAL=0` brings both old paths back.
* **Verify mode:** `HE_EXTRACT_VERIFY=1` runs the full walk beside it every frame and logs each object that
  differs (`verifyMeshObjects`), counted in `RenderExtractor::verifyMismatchCount()`.
* **GPU tables** (`HorizonRendering/GpuScene.h`, `GpuSceneMirror`): one 144-byte `GpuInstance` per object
  (3x4 world + previous world, bounds, dense mesh/material id, flags, param index, section range, tile anchor
  for step 17), a param table (64 floats per entry, free list) and a section table. `update()` follows the dirty
  list and reports merged byte ranges. Metal (`MetalRenderer::UploadGpuScene`) copies only those ranges into
  private buffers through the upload ring and a blit, right after the frame's bound refine. Nothing reads the
  tables yet (step 7). Counter: `instanceUploadBytes` in the profiler JSON, `instanceUploadBytesTotal` in
  `he_perf_capture.py`'s CSV.

## 3. Measured (Mac M5, Metal, scene d, cam 0,25,90, warmup 300, 60 frames)

| | `HE_EXTRACT_INCREMENTAL=0` | default |
|---|---|---|
| `RenderExtractor::extract` p50 | 8.94 ms | 1.65 ms |
| `Extract::meshes` p50 | 6.42 ms | 1.05 ms |
| `Metal::GpuScene` p50 | 2.15 ms | 0.001 ms |
| instance upload | 20.8 MB / frame | **0 B** (60 frames) |
| fps | 6.27 | 6.30 (GPU-bound scene) |

The GPU timestamp of the `=0` run read 637 ms p50 against 165 ms with fps unchanged; the 20 MB blit each frame
lands in the timed span. Not chased further: it is the fallback path.

Pixel A/B, same binary, 21 witnesses, `=0` twice (control) against default: see §4. Verify mode in 9 witnesses
(shadow, decal, skin, preview, ssr, water, tile, rope, motion blur): 0 mismatches.

### Frametime, scenes a, b, d (after the follow-up commit)

`HE_EXTRACT_INCREMENTAL=0` now also skips the GPU tables, so it is the path before this step (plus pool order).
Alternating, two rounds, `--warmup 300 --frames 300` (d: 90), `--no-counters`. Another GPU load was on the
machine in round 1 (b and a swing by 20 fps between rounds on both sides); compare within a round.

| run | fps =0 / default | CPU ms p50 | GPU ms p50 | VRAM MB | `Extract::meshes` ms | full rebuilds in window |
|---|---|---|---|---|---|---|
| b round 2 | 65.3 / 66.6 | 8.82 / 8.49 | 18.5 / 18.1 | 1117 / 1117 | 0.93 / 0.15 | 0 |
| a round 2 | 55.2 / 54.8 | 17.7 / 17.8 | 20.9 / 21.2 | 2396 / 2366 | 0.00 / 0.00 | 0 |
| d round 1 | 2.66 / 2.70 | 375 / 382 | 378 / 386 | 1237 / 1256 | 6.27 / 1.16 | 1 |
| d round 2 | 2.62 / 2.60 | 392 / 395 | 395 / 400 | 1215 / 1256 | 6.40 / 1.13 | 1 |

GPU-bound everywhere, so fps does not move; the CPU gain is in `Extract::meshes`. The GPU tables cost
about 20 MB of VRAM in d (100k x 144 B + 25k param entries). The one full rebuild in each d window is the late
end of mesh streaming (asset revision), its upload is the 20.8 MB in that window; no other frame uploads.

## 4. Pixel A/B

Same binary, 21 witnesses, pixels with a channel difference above 2 (1280x720). `full` and `ctl` are two
runs with `HE_EXTRACT_INCREMENTAL=0`, `inc` is the default. The witnesses are not bit-stable from run to run
on this Mac (GI, temporal AA, the sky clock), so the control is the yardstick.

| witness | ctl | inc | witness | ctl | inc | witness | ctl | inc |
|---|---|---|---|---|---|---|---|---|
| base | 3534 | 1132 | fwd | 2970 | 182 | dof | 0 | 0 |
| fog | 4458 | 6070 | ssr | 14110 | 13867 | girefl | 28515 | 42101 |
| decal | 33807 | 38302 | water | 30440 | 26227 | skin | 6397 | 15208 |
| mb | 231 | 3731 | taa | 295 | 4428 | metalfx | 3624 | 435 |
| tile | 29646 | 28940 | inst | 3514 | 3244 | ortho | 2 | 0 |
| gizmo | 2 | 5 | shadow | 611 | 1376 | preview | 394 | 4254 |
| secondary | 1048 | 2006 | cook | 2043 | 2151 | rope | 938 | 2210 |

The four that sat above their control (skin, preview, taa, mb in an earlier run) were shot twice per side:
inc against inc differs as much as inc against full (skin 2139 vs 3724/955, preview 2203 vs 3480/1837, taa
4667 vs 1668/1142), max channel difference 23 to 60 on both sides. The object data is exact: verify mode
reports 0 mismatches in those scenes.

## 5. Vulkan (MoltenVK) and the rest of the Mac

`VulkanRenderer::uploadGpuScene` mirrors Metal: dirty ranges through the staging ring (`stageUpload` + `uploadCmd`) into
device-local storage buffers; a grown table's old buffer waits `k_maxFramesInFlight + 2` frames. Scene d, MoltenVK,
`=0` / default: `Extract::meshes` 6.52 / 1.11 ms, `Vulkan::GpuScene` 0 / 0.056 ms, fps 2.60 / 2.57 (GPU-bound),
upload in the window 0 / 20.8 MB (the one full rebuild at the end of streaming, then 0 per frame). VRAM reads 0 on
MoltenVK (no memory-budget query wired: open with the PC VRAM work). Pixel A/B against the build before (pinned sky):
base, secondary, shadow, skin, tile equal to the control; water on Vulkan differs as much between two runs of the
same build (44k px) as between the builds. Verify mode: 0 mismatches in those six.

**OpenGL 4.1** (the Mac's GL) has no storage buffers or compute: it keeps the CPU draw path and gets no GPU tables.
It uses the incremental walk like every backend.

**Bug found on the way:** a virtual texture page overwrote the kept objects' materials after the walk (Metal,
Vulkan, D3D11). The next normal walk would have kept them. Metal now saves the material and sections before the overwrite and puts them back after the page (`RenderSceneImage`),
with the memo moved aside meanwhile, so a page costs no full rebuild; a walk during the page starts over. Checked in the
real Präsi scene with `HE_RVT=1` (pool up, pages painted in the warmup) and `HE_EXTRACT_VERIFY=1`: 0 mismatches,
5 full rebuilds in 600 frames, all at load. Vulkan and D3D11 drop the memo instead (MoltenVK has no RVT here; D3D11
cannot be run on the Mac).

## 6. Extras table and view slots

* **Extras** (`GpuInstanceExtra`, 48 B, parallel to the instances): instance tint, landscape layer weights, dense
  weightmap texture id. Written only when they change. The spec's `shadowMeshAssetId` does not exist in the
  engine (no separate shadow mesh per object), so it has no column.
* **View slots:** the world previews (secondary editor viewports, slots 1 to 3, Metal and Vulkan) keep their
  snapshot RenderWorld per slot, so a viewport's second preview keeps the objects of its first (it was a fresh
  full walk per preview before). The main view keeps its own. The `HE_DUMP_SECONDARY` witness now renders slots 1,
  2, 3 and then 1 again, like the editor's four viewports. Its image equals the build before on Metal, Vulkan and
  GL 4.1 (0 differing pixels, control 0). Verify mode reports 0 mismatches.
* **One walk per frame:** `RenderExtractor::extract` runs 6 times per frame in the Präsi scene, but `Extract::meshes`
  only once (300 of 300 frames): the frame-reuse key already folds the cascade/SSAO/GI/decal walks into one.

## Open on Windows and the PC backends

D3D12, D3D11 and GL 4.3+ do not upload the GPU tables yet (copy `uploadGpuScene`); scene d not measured on the PC.

## Handoff

- **Topic / step:** 384, step 4 of 18 (Metal part; PC backends pending)
- **Branch / commit:** claude/project-thread-m36wtj (PR 261)
- **Done:** extraction keeps static objects and rebuilds only changed entities; GPU scene tables with dirty
  upload on Metal; verify mode; tests.
- **Files touched:** `src/HE_Rendering/src/RenderExtractor.cpp` (MeshSnap/MeshExtractMemo near the top,
  `extractMeshes` phase 1/2, `verifyMeshObjects`, `extract()` keep logic), `RenderWorld.h` (meshObjectCount,
  dirtyObjects), `GpuScene.h/.cpp`, `MetalRenderer.mm` (`UploadGpuScene`), `ContentManager.h/.cpp`
  (meshMaterialRevision), `EngineProfiler.*` (instanceUploadBytes).
- **Verified:** `test_extract_delta` (1000 frames of moves/spawns/destroys/visibility/material and param edits,
  every frame equal to the full walk; a deliberately broken compare is caught), `test_gpu_scene`, full ctest,
  scene d capture above, verify mode in 9 witnesses, pixel A/B.
- **Full-rebuild frequency (verified after the reversed-Z merge):** the real Präsi startup scene (tiles, water,
  107 objects), 300 frames: 0 full rebuilds, 0 bytes uploaded, extract 0.055 ms. Scene d: 1 in 300 (end of
  streaming). Witness dumps with `HE_EXTRACT_VERIFY=1` and `HE_SHOT_LOG` (new: editor output to a file): each
  RenderWorld rebuilds fully once at start (the second viewport its own), every later frame keeps; 0 mismatches
  in base, water, rope, tile, skin, inst, secondary, preview, taa.
- **Not verified:** the editor with 4 live viewports for many frames (the secondary witness is 2 viewports,
  8 frames). D3D11/D3D12/Vulkan/GL do not upload the tables yet (their drawing is unchanged and uses the
  kept objects like Metal). Editor with 4 live viewports only via the SECONDARY and PREVIEW witnesses.
- **Decisions taken:** compare inputs instead of entt signals (plan doc `perf-audit/extract-incremental-plan`,
  variant B); incremental supersedes the cooked block; pool order for `out.objects`.
- **Traps:** a full rebuild (asset revision moved, hidden toggled early in the list) restarts every previous
  matrix (shortcut comment in `GpuScene.cpp`); a backend that calls a `get*Mutable` every frame silently turns
  every frame into a full walk (look at `objectsAllDirty`).
- **Next steps:** 1. PC backends: `GpuSceneMirror` upload for Vulkan, D3D12, D3D11, GL 4.3+ (copy
  `UploadGpuScene`), measure scene d there. 2. Step 5 geometry pool gives real mesh ids for `meshIdOf`.
