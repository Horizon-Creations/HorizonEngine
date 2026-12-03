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

## Handoff

- **Topic / step:** Hive topic 361 (PR 221), Metal port + release merge
- **Branch / commit:** `feature/volumetric-clouds-scene-depth`, merge commit of this doc (pushed: yes)
- **Done:** Metal composites the 3D clouds over the opaque geometry like the other four backends;
  the branch contains release/0.8.0.
- **Files touched:**
  - `src/HE_Rendering/src/Backends/Metal/MetalRenderer.mm` — `cloudGeoFragment` (~6389), pipeline
    (~8256), `CloudsOverGeometryWanted` / `EncodeFogApplyAndReopen` (~14685), the seam `splitScene`
    in `EncodeScene` (~18186), depth store + two-encoder timer in `EncodeFrame` (~20688).
    `applyClouds3D`, `applyClouds3DReal`, `clouds3DLT` take `surfaceT` (MSL has no mutable global).
  - `src/HE_Rendering/include/HorizonRendering/SkyShaderSource.h` — `gCloudSurfaceT` from the
    rotation-only matrix (~2412); `surfaceHit` no longer `const` (GLSL 4.10).
  - `OpenGL/`, `Vulkan/`, `D3D11/`, `D3D12/` renderers — merge conflicts, seam order above.
  - `tests/test_sky_shader.cpp` — the WARP test builds its inverse from `HE::SkyViewProj`, eye far
    from the origin.
- **Verified (Metal, M5, `scripts/he_shot.py`, old = release build, new = this branch, `HE_SKY_TIME=10`):**
  - overcast from above (`MOUNTAINTEST=before LANDY=100 CAMY=700 CAMZ=300 PITCH=-45 COVERAGE=1`):
    terrain under the deck hidden, no seam; classic, realistic (`CLOUDSTYLE=1`) and `LOWRESCLOUDS=1`.
  - from below (`MOUNTAINTEST=after MTHEIGHT=220 MTRADIUS=100 LANDY=140 CAMY=160 CAMZ=500 PITCH=12`):
    the peak fades into the deck; same with `FOGMODE=1`.
  - fog on, from above: terrain hidden by the clouds (was a fog-coloured block before).
  - controls: `COVERAGE=0` and dome mode (`CLOUDMODE=0`) differ from the old build by 44 / 17 pixels
    (the noise between two builds).
  - `validate_embedded_shaders.py` (67 compile), `editor_help_audit.py --check`, `ctest`.
- **Not verified:**
  - D3D11, D3D12, Vulkan and OpenGL frame paths in a real scene after the merge (only compile on CI,
    the WARP shader test and lavapipe). Needs the Windows machine.
  - MSL offline (`xcrun metal` has no toolchain here); the editor compiled it at run time, CI checks it.
  - A Metal shot far from the world origin (the test landscape cannot be moved in x/z).
  - Transparent draws behind the deck on Metal (no witness scene with one).
- **Known limit (all backends, shared shader):** the march fades out at grazing angles
  (`horizon`, `kCloudElevFloor`), and the deck backdrop that replaces it in the sky is not drawn over
  surfaces. A camera inside the deck looking level still sees geometry at eye height
  (`LANDY=340 CAMY=356 PITCH=-2`: 0 pixels changed).
- **Decisions taken:** fog before clouds (see above). Metal splits the scene encoder once; twice only
  when a transparent draw lies behind the deck and fog is on.
- **Decisions suggested, not taken:** a distance-bounded march without the grazing fade for surface
  hits; it needs a matching fade on the sky side or the silhouette shows a seam.
- **Traps:** the three GL-family backends share `kSkyFS`, Metal is a hand-kept mirror: change both.
  Metal cannot sample the depth attachment in the encoder that writes it; the depth must be stored
  (`EncodeFrame`) whenever the seam passes run.
- **Next steps:** 1. Windows: one real scene per D3D11 / D3D12 / Vulkan with a mountain in the deck,
  with and without volumetric fog and FSR.  2. Decide on the grazing-angle limit.
