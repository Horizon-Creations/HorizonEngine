# 3D clouds against the scene depth: Metal, and the merge with release/0.8.0 (2026-12-03)

PR 221 draws the 3D cloud deck over the opaque geometry: after opaque + sky, a full-screen pass
marches the deck only as far as the surface behind each pixel and blends the result over the HDR
colour (`rgb = L + dst * T`). A mountain that reaches into the deck now fades into it, and terrain
under an overcast deck is hidden from above. The PR had the pass on OpenGL, Vulkan, D3D11 and D3D12;
this step adds Metal and merges `release/0.8.0` into the branch.

Two things changed for all five backends while merging:

* **The sky matrix is rotation-only on release** (`HE::SkyViewProj`), so the point the pass unprojects
  from the depth is already camera-relative. The pass no longer subtracts the camera position, and
  D3D11/D3D12 hand it the sky's (TAA-jittered) matrix instead of the scene's.
* **Order at the seam:** fog Apply, transparent draws behind the deck, clouds over the geometry,
  FSR opaque snapshot, the other transparent draws. The Apply leaves the sky's clouds unfogged, so the
  clouds in front of a surface are laid over the fogged surface (witness: with volumetric fog on, the
  other order left the fog-coloured terrain standing in front of the clouds).

* **Overcast in front of a surface:** the march fades out at grazing angles (`horizon`), and the deck
  backdrop that stands in for it in the sky was skipped in front of surfaces. A far peak inside an
  overcast deck, seen from the ground, therefore stood clear in front of it. The backdrop now counts
  in front of a surface by the stretch of slab the ray crossed (full after one slab thickness).

## Handoff

- **Topic / step:** Hive topic 361 (PR 221), Metal port + release merge
- **Branch / commit:** `feature/volumetric-clouds-scene-depth`, merge commit `2e903d44a` + the follow-up commit of this doc (pushed: yes)
- **Done:** Metal composites the 3D clouds over the opaque geometry like the other four backends;
  the branch contains release/0.8.0.
- **Files touched:**
  - `src/HE_Rendering/src/Backends/Metal/MetalRenderer.mm` — `cloudGeoFragment` (~6389), pipeline
    (~8256), `CloudsOverGeometryWanted` / `EncodeFogApplyAndReopen` (~14685), the seam `splitScene`
    in `EncodeScene` (~18186), depth store + two-encoder timer in `EncodeFrame` (~20688).
    `applyClouds3D`, `applyClouds3DReal`, `clouds3DLT` take `surfaceT` (MSL has no mutable global).
  - `src/HE_Rendering/include/HorizonRendering/SkyShaderSource.h` — `gCloudSurfaceT` from the
    rotation-only matrix (~2412); `surfaceHit` no longer `const` (GLSL 4.10); `gap` in front of a
    surface (2x, mirrored 2x in `MetalRenderer.mm`).
  - `OpenGL/`, `Vulkan/`, `D3D11/`, `D3D12/` renderers — merge conflicts, seam order above.
  - `tests/test_sky_shader.cpp` — the WARP test builds its inverse from `HE::SkyViewProj`, eye far
    from the origin.
- **Verified (Metal, M5, `scripts/he_shot.py`, old = release build, new = this branch, `HE_SKY_TIME=10`):**
  - overcast from above (`MOUNTAINTEST=before LANDY=100 CAMY=700 CAMZ=300 PITCH=-45 COVERAGE=1`):
    terrain under the deck hidden, no seam; classic, realistic (`CLOUDSTYLE=1`) and `LOWRESCLOUDS=1`.
  - from below (`MOUNTAINTEST=after MTHEIGHT=220 MTRADIUS=100 LANDY=140 CAMY=160 CAMZ=500 PITCH=12`):
    the peak fades into the deck; same with `FOGMODE=1`. From far away (`CAMZ=1500 PITCH=4`) the
    peak sinks into the overcast (it stood clear before the `gap` change).
  - camera inside the deck, looking level (`LANDY=340 CAMY=356 CAMZ=500 PITCH=-2`): the terrain
    fades with distance, the nearest edge (380 m) stays faintly visible.
  - partial coverage from above (`COVERAGE=0.8`): the clouds cross the terrain's far half.
  - water over a floor under the deck (`WATERTEST=floor WATERSIZE=300`, camera above): hidden by the
    clouds; with `FOGMODE=1` the double encoder split runs without a Metal validation error.
  - fog on, from above: terrain hidden by the clouds (was a fog-coloured block before).
  - controls: `COVERAGE=0` and dome mode (`CLOUDMODE=0`) differ from the old build by 44 / 17 pixels
    (the noise between two builds).
  - `validate_embedded_shaders.py` (67 compile), `editor_help_audit.py --check`, full `ctest` (all passed).
- **Not verified:**
  - D3D11, D3D12, Vulkan and OpenGL frame paths in a real scene after the merge (only compile on CI,
    the WARP shader test and lavapipe). Needs the Windows machine.
  - MSL offline (`xcrun metal` has no toolchain here); the editor compiled it at run time, CI checks it.
  - A Metal shot far from the world origin (the test landscape cannot be moved in x/z).
  - The `gap` change on GL/Vulkan/D3D: GLSL validated, not rendered.
- **Known limit (all backends):** the pass discards sky pixels, so a transparent draw behind the deck
  with no opaque surface behind it (water without a bed) is not covered.
- **Decisions taken:** fog before clouds (see above). Metal splits the scene encoder once; twice only
  when a transparent draw lies behind the deck and fog is on.
- **Traps:** the three GL-family backends share `kSkyFS`, Metal is a hand-kept mirror: change both.
  Metal cannot sample the depth attachment in the encoder that writes it; the depth must be stored
  (`EncodeFrame`) whenever the seam passes run. `test_foliage_cluster` forbids a hand-written
  `localBounds.transformed(` in the renderers: use `HE::transparentBehindClouds(env, cam, bounds, model)`.
- **Next steps:** 1. Windows: one real scene per D3D11 / D3D12 / Vulkan with a mountain in the deck,
  with and without volumetric fog and FSR.
