# Characters cast shadows with ray-traced GI on

Follow-up of `docs/skinned-shadow-casters-2026-12-22.md`. With GI on the sun's shadow is the ray mask alone, and its scene held
static meshes only: a character threw no sun shadow on any backend (Metal: none from the lamps in the mask either).

## Three routes, one picked

| | shape | cost per frame | what it touches |
|---|---|---|---|
| BLAS of the posed mesh | exact | skin every vertex and refit, per character; on GL and D3D11 on the CPU (172 000 triangles here) | five new skinning passes, two kinds of acceleration structure |
| raster cascades of the skinned casters, `min` with the mask | exact | cascade clears + one draw per character and cascade + a second shadow lookup per pixel | extra cascade layers on five backends, every shader that reads the mask, three places of Metal's lamp maps |
| **pieces of the figure in the ray scene** (picked) | follows the drawn surface in quarter steps of the bone weights | place a few hundred ready-made instances | the lists that exist, one mask bit |

The pieces were there already: `GiMirrorObjects` gave them to the reflections. Reasons for them:

- one shadow: same penumbra and filter as the static casters, sun and lamps alike, and Metal's skipped maps need nothing of their own
- holes in Masked materials (hair) come for free, the ray kernels test them
- the raster route leaves a fault that is there today: the mask is a screen-space picture and the GI pre-pass drew no
  characters, so a character's own pixels read the shadow of whatever is BEHIND it. With pieces the pre-pass can draw them with the
  pipelines it has, and what casts and what receives is the same surface

## How it works

- `GiMirrorObjects::collect(rw, cm, gi, mirrors)` runs when GI or reflections are on. In `figures()` the casting ones come
  first, so the shadow and the reflection list keep one numbering.
- `HE::GiSeen` per instance (`offsets.w`; GL `tint.w` = 2; hardware instance mask 0x04): **figure** = shadow and reflection rays,
  not the probes' (`gFigures = false` in the probe kernels). A character walking through the probe field would leave dark probes behind.
- `castsShadow` off: reflections only, as before. It still stands in the pre-pass and receives.
- The pre-pass draws `figures()` like the scene's objects (GL, D3D: `recordFigures`; Vulkan, Metal: a second `batchDepthRuns`).
- **Cut by weights, not by the strongest bone.** By the strongest bone a piece sticks out at a bent joint and shades the
  surface there: a dark patch on the shoulder. Now vertices with equal weights (in quarters) are a piece and its matrix is those bones' blend,
  which is what the vertex shader does. 529 pieces for a MetaHuman body instead of 82, so only within 15 m of the camera
  (`kFineRange`) and only with GI on; mirrors alone keep the 82.
- A piece has no material of its own. With one, every backend uploaded the figure's 4k base colour once per piece (with 82
  pieces already). Its object names the material instead, and a piece lists only the materials it has.
- D3D12 records a frame's BLAS builds together (`flushGiHwBuilds`) and lets them share buffers (`giChunkTake`). One submit, two waits and
  three committed resources per BLAS froze the frame in which a character first appears for 2.5 s; now that frame takes 0.8 s.
- A bone without a matrix rests (identity), as in the skinned draws; those pieces used to be left out of mirrors.

## Cost

RTX 4070, editor viewport 2000 x 1125, playing MetaHuman (172 000 triangles), median of three interleaved rounds, figures in GI against `HE_GI_MIRROR_EXTRAS=0`, ms:

| | GPU `GIShadow` | CPU instances + tree (`GiUpdateAccel`) | CPU `GIShadow` |
|---|---|---|---|
| D3D12, one figure near | 1.25 -> 1.88 | 0.01 -> 0.59 | 0.06 -> 0.36 |
| D3D12, twelve | 1.91 -> 3.04 | 0.01 -> 3.43 | 0.12 -> 2.06 |
| D3D11 (software rays), one | 0.06 -> 1.93 | 0.03 -> 0.42 | 0.01 -> 0.07 |

For scale: the raster sun cascades of the same scene cost 1.4 ms of GPU time for one figure and 18 ms for twelve. The CPU part grows with
the pieces near the camera: nothing culls or merges them. Do that when a crowd stands within 15 m.

Once per character, in the frame it first comes near (cutting it, its GPU meshes and BLASes): 0.5-0.9 s on all four, without the debug layer.

Known limit: weights in quarters leave a few faint grey spots where cloth lies close over cloth (shirt hem over shorts).

## Handoff

- **Topic / step:** skinned shadows with GI on, single step (no Hive topic)
- **Branch / commit:** `claude/skinned-gi-shadows`, worktree `F:\hwgishadow`, one commit on 390865ef5 (`claude/skinned-shadows`) (pushed: yes)
- **Done:** with GI on a posed character throws a shadow of its pose from the sun and the lamps on GL, Vulkan, D3D11 and D3D12;
  with Casts Shadow off none.
- **Files a reader must open:** `GiMirrorObjects.h/.cpp`; `updateGiAccel` and the GI pre-pass of each backend
  (`EncodeGIAccelBuild`, `EncodeGISwAccelBuild`, `EncodeGIShadowRays` on Metal); `HlslSources.h` (`gFigures`), `shaders/gi_scene.glsl`;
  `scripts/gen_gi_hw_hlsl.py` was run
- **Verified (NN-WS03, RTX 4070; GL, Vulkan, D3D11, D3D12)** against the editor of 390865ef5 (F:\hwshadowx\new), GI on
  unless said; difference = largest channel, of 255; scripts and pictures in `F:\hwgishadowx`:
  - a posed character (clip held, and playing) in the running editor: the shadow is the pose's (`final.png`, top row); Casts Shadow
    off: none (bottom row). Deferred and forward. Vulkan and D3D12 also with `HE_GI_FORCE_SW=1`.
  - static twin against the skinned character at rest in the same place: pixels off by more than 8 went from 8 825-9 441 to 618-698.
  - static scene with GI on: no pixel off by more than 2, which is the noise of two runs of the old editor. GI off, with and
    without characters: 0 differing pixels.
  - point and spot light with characters; characters in a mirror (textures right, and shaded where they stand in a cube's shadow; the
    old build lit them half, see the third reason above).
  - no Vulkan validation message, none of the D3D12 debug layer that the old build does not give too.
  - six DIFFERENT characters (copies of the asset with their own UUID, 3174 pieces) on Vulkan and D3D12 with validation: all cast.
  - ctest, 423 tests: 422 passed; `sdk_example_project` needs the compiler environment and passes with it. After the last change (D3D12
    BLAS buffers) the 24 GI, culling, shader and backend tests and the SDK one ran again, not the whole suite.
- **Not verified:** Metal is written and NOT compiled (no Mac here), hardware and software path. An exported game was not run (no new
  shader file to pack). Hair with holes was not looked at up close, that comes from the code.
- **Decisions taken:** figures farther than 100 m from the camera cast nothing (`kFigureRange`, it was the reflections' limit; the
  cascades reach 250 m). With GI off but reflections on figures stay mirror-only, so a mirror does not show their shadow on the
  ground. One picture changes there: a character without bone matrices was missing in mirrors and is now in them.
- **Pending / seen on the way, not done:** with GI on GL, D3D and Vulkan still render the sun cascades nobody reads for the sun
  (Metal skips them); Metal's software kernels show no plants, and figures only when they cast; every hardware BLAS on Metal is built with a
  wait, so a character's first frame there builds 529 of them one after the other.
- **Traps:** `HE_DUMP_PATH` dumps run before the first animation tick: every character in them stands in its bind pose. For a pose use the
  running editor: `HE_CAPTURE_FRAME` + `HE_CAPTURE_PATH` (PPM of the viewport) with `GlobalIlluminationEnabled` in the config.
  `config.json` settings other than `RHI` and `LastProjectPath` must stand in the `CustomConfig` array of Key/Value; at the top level they are
  ignored without a word (F:\hwshadowx\dump.py writes them there, so its `RP=` did nothing). `HE_GI_MIRROR_EXTRAS=0` takes the figures out of GI
  altogether, the A/B for all of this. F:\hwgishadowx\gi.py runs four backends side by side.
- **Next steps:** 1. let macOS CI compile Metal (`gh workflow run CI --ref claude/skinned-gi-shadows`; a push to a feature branch does not start it).  2. look at a character on a Mac with GI on.
