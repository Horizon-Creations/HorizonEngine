# One landscape system: what Windows was still missing (topic 355, 2026-11-29)

The owner's order: look at what happened in the topic and bring D3D11, D3D12, Vulkan and OpenGL above 4.1 up to it.
NN-WS03 (RTX 4070), Release, a private build tree (`C:\hw355b`). Pictures and numbers: `landscape-one-system-windows-backends-2026-11-29/`.

## What was missing, and what is there now

1. **The second RVT tier** (`a76b39244`, Metal only). D3D11, D3D12, Vulkan and OpenGL override `SetRvtTileGroundFar`, report
   `landscapeRvtFarTier` and split the patches the fine tier leaves with `HE::splitRvtTilePatchesFar` (`RvtTilePatches.h`, which
   also writes the `HE_RVT_TIER_LOG=1` line). On a 100 km world at 1.6 cm, 113 m up: fine 90 patches 6.24 km², far 40 patches
   27.79 km², material 117 patches, the same on all four. The ground with two tiers against `HE_RVT_FAR_TIER=0`: 0.19 levels
   mean on D3D11, D3D12 and Vulkan, 0.18 on OpenGL (the same run twice there: 0.00, with `HE_SKY_TIME=10`: its cloud shadows drift).
2. **The far image's bake on Vulkan** was written and off (`HE_VK_GROUND_IMAGE`). It is on: `landscapeGroundImage = landscapeRvt`.
3. **OpenGL had neither the far image under the material nor the ground image.** `landscapeFragmentSource` takes the far image on
   every backend now; `OpenGLLandscape::draw` binds it as the eleventh image (`heLsFarImage`, unit 36) and sets `uTile.w`;
   `DrawLandscape` draws the ground image (`rvtTileGround` without a slot) and reports `landscapeGroundImage`.
   The 40 km test world (`make_world.py`): 100 regions "painted from the material" in 89.9 s (D3D11), 113.9 s (Vulkan),
   93.4 s (OpenGL); the decoded images differ from D3D11's by at most 1 level (`far-baked-d3d11-vulkan-opengl.jpg`).
   Drawn from (38 000, 3 000, 38 000): `HE_LS_FAR` 0/1 changes 111 055 ground px on OpenGL, 108 428 on D3D11
   (`far-draw-opengl-d3d11.jpg`).
4. **Found on the way, Vulkan: a black lattice on the ground far from the origin** (the owner asked whether it is GI: no;
   it stays with GI, reflections, SSAO and RVT off, and goes with `HE_LANDSCAPE_PASSES=0`). It is the ground's own shadow in
   the sun's cascades: the caster bias measured on the Mac is too small on this GPU once float32 steps are 4 mm (beyond
   32 km). Dark ground pixels at 25 / 50 / 90 km: 0 / 6 969 / 15 124; with four times the bias 0 / 0 / 0. Vulkan shifts
   the cascade's clip depth by `4 x landscapeCasterClipBias` now (`VulkanRenderer.cpp`, the shadow pass);
   `HE_LANDSCAPE_CASTER_BIAS` is the factor for a witness (`vulkan-ground-shadow-lattice.jpg`).
5. **Skirts** (`962b9e3f2`, Metal only; second commit of this doc). The four backends report `landscapeSkirts`, so the
   relief level is on there too. One index buffer, the skirts' indices behind the grid's (`landscapeIndicesWithSkirts`), drawn
   by `forEachLandscapeSkirt` in every loop that draws a patch (`LandscapeRenderFrame.h`); `kLandscapeHLSL`'s `VSMain` reads a
   skirt from `SV_VertexID` like the MSL, `kLandscapeVS` (OpenGL, Vulkan: a grid vertex buffer) from i + 128 in the buffer
   `landscapeGridWithSkirts` makes. `landscape_gpu_check`, all four: 143 patches by distance, 21 by relief (17 with a
   skirt), 0 px differ, 0 px opened. That check opens no pixel without the skirts either, so the skirts are shown from 1 m
   under a flat ground: with them against `HE_LANDSCAPE_SKIRTS=0` 15 628 / 15 628 / 15 540 / 17 156 px differ (D3D11 / D3D12 /
   Vulkan / OpenGL), the same run twice 0 (`skirts-from-below-4-backends.jpg`).

**Not done: GI on a tile world with no mesh in the scene** (`c40517784`, Metal). On Metal the height clipmap is an instance of
the ray structure, so three early-outs were the change. D3D11, Vulkan and OpenGL trace the heightfield as a texture beside
the instance list, and every GI step there returns on `giInstanceCount == 0` (D3D11: `ensureGiAccel` ~3673, the probe
compute ~4283, the reflection kernel ~4474, `ensureGiProbeGrid` ~3920; the same shape in the other three). It needs a
"GI runs" flag apart from the instance count and node / triangle / instance buffers that are never empty, on each backend:
a step of its own. A scene with one mesh in it has the ground in its GI already.

## Handoff

- **Topic / step:** 355, the Windows catch-up after `e6765d942` (no step id: ordered by the owner in a conversation).
- **Branch / commit:** `claude/landscape-one-system`, the commit with this doc (pushed).
- **Done:** the tile ground's second RVT tier, the far image under the material and its bake from the material run on all
  four Windows backends; the Vulkan ground no longer shadows itself in a lattice far from the origin.
- **Files touched:** `RvtTilePatches.h` (`splitRvtTilePatchesFar`); `D3D11Renderer.cpp` ~9306, `D3D12Renderer.cpp` ~13948,
  `VulkanRenderer.cpp` ~11531, `OpenGLRenderer.cpp` ~12838 (the tier), their headers (`SetRvtTileGroundFar`);
  `OpenGLLandscape.cpp` ~383 (the eleventh image), `OpenGLLandscape.h` (`Shading::noFarImage`);
  `MaterialShaderLibrary.cpp` ~3465 (far image on every backend); `FarOriginPrecision.h` (`landscapeCasterClipBias`);
  `VulkanRenderer.cpp` ~8850 (the ground's caster bias), ~1407 (capability).
- **Verified:** the numbers above (hidden flights through `scripts/he_flythrough.py`, a copy of the owner's 100 km project
  converted with `HE_CONVERT_LANDSCAPE=1`). `landscape_gpu_check --only d3d11|d3d12|vulkan|gl` exit 0, also with
  `--hcells 512` (the open point of the geometry and fine-resolution handoffs). he_tests, the material / landscape / RVT /
  weather / shader / resolve files: 650 cases green (657 with the skirts, after the Mac's newer commits). Help audit green.
- **Not verified:** GPU time of the second tier on Windows (no per-pass run; the Mac's table is the only one). A camera in
  motion. Metal and OpenGL 4.1 with these changes (the far image is in their landscape text as before on Metal; a 4.1
  driver builds no landscape material). The full ctest. D3D under the debug layer.
- **Decisions taken:** Vulkan's ground bias is a clip-depth shift (the same everywhere in an orthographic cascade), four times
  the Mac's value; Metal and OpenGL keep theirs (OpenGL showed no lattice at 50 km).
- **Seen, not touched:** at the same pose the four backends do not draw the same picture: OpenGL draws cloud shadows on the
  tile ground and D3D11, D3D12 and Vulkan do not; the editor's ground grid is thin on D3D11 / OpenGL and thick and black on
  D3D12 / Vulkan (`rvt-far-tier-4-backends.jpg`). D3D11's frame work in these flights is 16-20 ms against 1.2-2 ms on the others.
- **Traps:** `far` is a macro of the Windows headers (a parameter of that name does not compile). A running
  `landscape_gpu_check` locks its exe: the next build fails at the link. `far_to_png.py` calls a `zstd` binary; with Python
  3.14 use `compression.zstd`.
- **Next steps:** 0. GI on a tile-only world on the four backends (above), and what `e54690303` did on Metal alone: a
  fragment that reports RVT pages is depth-tested first. 1. Measure the second tier's G-buffer time on D3D12 / Vulkan with
  `he_perf_capture.py --detailed`.
  2. Find why the ground's cascade depth is that noisy beyond 32 km (a caster drawn relative to the camera would need no
  bias factor). 3. Cloud shadows on the tile ground on D3D and Vulkan.
