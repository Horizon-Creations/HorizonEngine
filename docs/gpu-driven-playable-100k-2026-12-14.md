# GPU-driven: scene d (100k objects) from inside the field, and the SSAO pre-pass (2026-12-14)

Follow-up of `gpu-driven-step18-tools-quality-final-2026-12-13.md` after "still not really playable".

## The camera was outside the field

`he_perf_capture.py --cam` wrote only `config.json`; the editor restores the project's `Saved/EditorView.json` over it
(since 2026-11-26), so the perf runs of topic 384 on scene d looked from (15106, 4.5, 15106). The script now writes that
file as well (`scripts/he_perf_capture.py`, after `write_config`). Views below: `--cam 3,30,20,0.6,-0.3`, looked at
(houses, walls, props to the horizon, 27 488 of 100 000 objects visible).

## Where the time went (Metal, editor 2840x1528, detailed capture)

| Pass | ms |
|---|---|
| SSAO (tile mode: own position pre-pass = the scene rasterized a second time) | 20.2 |
| G-buffer | 27.6 |
| of which firs (4 546 mesh entities, no DAG, coarsest MLOD level 14.5k triangles, no impostor in the chain) | ~6 |
| of which built-in cubes/spheres | ~2 |
| of which DAG meshes (12.9 M triangles at 1 px) | ~20 |

## Fix: SSAO after the tile pass (commit 328db847e)

The tile pass resolves without SSAO and keeps its G-buffer (as with SSR); SSAO runs from the pass's own depth
(`EncodeSSAO(..., m_hdrDepth)`, the P5 reconstruction); `kAOCompositeFS` (MaterialShaderLibrary.cpp) subtracts
`(ambDiff*0.35 + ambSpec) * materialAO * (1-SSAO)`, fogged like the resolve, reverse-subtract onto the HDR. With SSR the
SSR composite keeps occluding its own ambSpec (ssr.w). Decals and reflections stay. Control: `HE_AO_AFTER_TILE=0`.

| Run (Metal) | before | after |
|---|---|---|
| Editor, GPU-driven, frame (no counters) | 46.7 ms, 21 fps | 28.4 ms, 35 fps |
| Editor, CPU path | 86 ms | 48.9 ms, 20 fps |
| Editor, GPU-driven, geometry detail 2 px (Medium) | - | 25.2 ms, 39 fps |
| Editor, GPU-driven, without the firs | - | 22.1 ms, 45 fps |
| Exported game 1280x720, GPU-driven (two rounds) | 49.8 / 49.8 ms | 29.9 / 30.0 ms, 33 fps |
| Exported game, CPU path (`HE_GPU_CULL=0 HE_CLUSTER_LOD=0`) | - | 45.5 ms, 22 fps |

Pictures (frame 330, same view): old vs new 16 of 1.5 M pixels > 32 (389 > 8); with SSR 19 > 32; SSAO's own effect in
this view is 1088 pixels > 8, and both paths show the same contact darkening (maps looked at). `x17_many` game: 0 > 32.
Full he_tests green (6940), `aoComposite` compiles on all four backends (test_material_graph "SSR shaders...").

## Tried and dropped

All sections of a mesh simplified as one (section as a protected attribute, clusters split per section): Cabin's root
3522 -> 112 triangles and the far floor of scene d 20.9 M -> 4.4 M, but the split clusters (150k -> 246k selected)
made the in-field view slower (48 -> 61 ms). Patch kept out of the tree.

## Handoff

- **Verified:** numbers above (Metal, editor and exported game, M5); pictures looked at; full he_tests.
- **Not verified:** Vulkan/MoltenVK has no tile mode (nothing changes there); its own SSAO pre-pass cost on scene d
  was not measured from inside the field.
- **Next steps, in order:**
  1. Re-measure Vulkan on scene d from inside the field (the step 18 Vulkan numbers share the camera error).
  2. Cabin/WoodShelter build per section with every vertex locked (materials alternate per log): far views pay 13 M
     triangles for them. A joint build only for sections that would be fully locked, with clusters kept whole per
     section, is the candidate; measure near and far.
  3. Mesh entities whose MLOD chain ends at thousands of triangles (cut-out trees) could end in the impostor card the
     foliage bake already makes; today only foliage layers use it.
  4. The DAG meshes' ~20 ms at 1 px (12.9 M triangles for 27k objects) is the remaining floor; Medium (2 px) gives 39 fps.
