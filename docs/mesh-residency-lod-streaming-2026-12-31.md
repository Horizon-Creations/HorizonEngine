# Mesh residency: heavy LOD levels on approach, meshes released with their scene (2026-12-31)

Opening a scene used to load every level of every LOD chain, and no scene change ever released a mesh. In Catania, whose
finest levels weigh 30 to 100 MB each, a few scenes in a row filled the memory.

## What it does

- **On approach.** A LOD level is *streamed* when it is neither the first nor the last level's mesh, belongs to a chain of three
  or more, is a file of its own (not `fromAsset`) and stores 4 MB or more. Opening a scene leaves it out. It is asked for
  a little before the camera enters its band, loads on the job pool, and the next coarser resident level is drawn until it is
  there. Five seconds after no entity wants it, it is unloaded, unless something else names it.
- **Scene change.** Editor (open, new) and game (level load, zones and cells) unload the meshes the new scene does not name.
  Meshes that exist only in memory and pinned ones stay. Textures and materials stay resident, on purpose.
- `HE_LOD_STREAM=0` turns the first part off. The headless dump (`HE_DUMP_PATH`) turns it off itself: it draws one frame.

## Measured (RTX 4070, D3D12, Release, editor, private bytes in GB)

| after opening | before | now | GPU dedicated before / now |
|---|---|---|---|
| start (Welt) | 7.6 | 8.1 | 3.6 / 4.2 |
| Schau_015 | 10.2 | 8.3 | 4.5 / 4.2 |
| Schau_016 | 16.4 | 12.4 | 6.2 / 5.5 |
| Schau_017 | 22.8 | 11.9 | 8.6 / 5.3 |
| Schau_018 | 26.7 | 10.8 | 9.2 / 4.9 |
| Bausteine | stopped, under 2 GB free | 17.2 | - / 8.2 |

`scene_open` itself: 1.0 to 1.7 s before, 0.1 s now. One run each; the start row differs by run-to-run noise.

`Bausteine` is not a mesh problem: its 398 meshes are 0.13 GB on disk, its 180 textures 1.47 GB, 1.14 GB of that normal maps
stored uncompressed. They stay in memory as CPU pixels and as GPU textures, which explains about half of what opening it adds; the rest is not traced.

Walking away from a place gives back only part of it: Schau_016 went from 6.7 GB far away to 12.5 at the peak and 10.2 after
the levels were unloaded (before: 9.7, 18.1, 17.1). The rest is textures loaded on approach and cluster arena leftovers.

Camera flight towards 0.7 GB of finest levels (Schau_016, 60 fps, `HE_FLYTHROUGH_STATS_ONLY=1`):

| | max frame | p99 | frames over 16.7 ms |
|---|---|---|---|
| whole flight, first approach included: before / now | 3364 / 1329 ms | 38 / 82 ms | 62 / 86 of 1921 |
| second approach only: before / now (two runs) | 169 / 237, 232 ms | 11 / 78, 81 ms | 11 / 32, 34 of 1201 |

The price is the second line: a level that comes back is uploaded again, about twenty frames of 20 to 80 ms for 12 meshes.

## Handoff

- **Branch:** `claude/mesh-residency`, on top of the branch of PR 261 (e6d8b22f2). No PR, not merged, not installed.
- **Files:** `LODSystem.h:20-54` (rules, thresholds), `LODSystem.cpp:40-110` (request, stand-in, release),
  `SceneSystems.cpp:363-398` (`collectLoadRefs`, `releaseUnusedMeshes`), `ClusterArena.cpp:135` (`restartsWithout`),
  `RenderExtractor.cpp` `settleLodRow`, `EditorApplication.cpp:15052, 15134`, `GameApplication.cpp:1704, 2070`.
- **Verified:** `tests/test_mesh_residency.cpp` (6 cases, meshes over 4 MB) and the changed level case in
  `test_cooked_static.cpp`. Full ctest: 429 of 431 in the parallel run; `test_landscape_world_ui` only hit its 300 s limit (all
  16 cases pass split in four, same times as the base), `sdk_example_project` needs the MSVC environment and passes there.
  An exported throw-away game with three level changes: D3D12, Vulkan and D3D11 all three, OpenGL two before its frame
  limit; meshes released and loaded again each time, clean exit, no Vulkan validation message. Pictures of the second approach
  (D3D12 editor, every fifth of 201 frames) against `HE_LOD_STREAM=0`: same picture far away and on arrival, for about two
  seconds in between the coarser level, never a missing or wrongly textured part.
- **Not verified:** Metal (`MetalRenderer.mm` has the same one-line change, not compiled here). Cell streaming in a running
  game was only covered by the existing tests. Frame times were measured on D3D12 only.
- **Decisions taken:** the first level is never streamed, collider, navmesh and slot names read it. Content whose first level is
  also its heaviest gains nothing on approach (Catania's trees are laid out like that): put a light mesh at distance 0 in
  front, as the `_F` parts do.
- **Traps:** a still from `scene_screenshot` shows what the last tick chose: with streaming on, that can be the stand-in. Take
  pictures with `HE_LOD_STREAM=0`. A level reimported while it is unloaded draws its old clusters until the next start
  (`shortcut:` comment at `restartsWithout`).
- **Next steps:** 1. Metal build and one picture on a Mac. 2. If the return hitches matter: upload through the copy queue over
  several frames, or hold levels longer while memory is plentiful (`kLevelReleaseSeconds`). 3. Textures are the next large
  block: normal maps in BC5 (a fourth of their size) and no CPU copy after the upload.
