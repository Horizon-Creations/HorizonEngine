# Back faces are lit with their own side's normal (2026-12-31)

Every scene pipeline draws both sides of a triangle, but the shaders lit the back with the front's normal.
dot(N, V) was then negative, clamped to 0, Fresnel went to 1 and the face mirrored the sky: tree crowns seen
from below looked blue-grey. With ray-traced GI the backs were also dark, because the shadow and probe rays
started from the front's normal (even in materials that turned the normal themselves).

![Before and after, seen from behind (columns 1 to 3), GI on](back-face-normals-2026-12-31/wall-gi1-before-after.jpg)

## The rule

```glsl
vec3 S = cross(dFdx(P), dFdy(P)), E = camera - P;            // P = world position, N = vertex normal
if (abs(gl_FragCoord.w - 1.0) > 1e-5 && dot(N, E) < 0.0 && dot(N, S) * dot(S, E) < 0.0) N = -N;
```

The last part says: the triangle itself is seen from the side its normal does not point to. Both dot tests are needed.

* **Not the front-facing flag.** Meshes have no guaranteed winding (all scene pipelines are CULL_NONE for that
  reason), mirrored transforms turn it, and the window origin differs per backend. S appears twice in the rule, so
  its sign cancels. The witness has a mirrored and a reversed-winding column: they look like the plain back.
* **Not dot(N, E) alone.** Smooth normals of a closed coarse mesh lean past the outline; the front of such a facet
  would be turned and get a bright or dark rim.
* **Limit: nothing is turned under an orthographic camera** (clip w is 1 for every pixel; the first test). Its position is
  not where the view comes from, and the editor's axis views even draw what lies behind it: without this test
  fronts were turned there. V has the same fault in all shaders (it is `camera - P`), so surfaces in such a view
  can mirror the sky from the front as well. The cure for both is a view axis in the shaders' camera data.

## Where

| Path | What |
|---|---|
| Material graphs, `src/HE_Core/src/MaterialGraph/MaterialGraph.cpp` (`heBack`, `heFaced`, `normalFollowsMesh`) | one source for all backends, Metal included |
| Vulkan: `shaders/gbuffer.frag`, `scene.frag`, `world_preview.frag`, `gi_gbuf.frag` | built-in PBR, GI pre-pass, previews |
| `gi_gbuf.vert`, `gi_gbuf_instanced.vert` | camera position from the inverse MVP: the push constants are full (undefined for an orthographic camera, and not used there) |
| `HlslSources.h`, `D3D11Renderer.cpp`, `D3D12Renderer.cpp`, `OpenGLRenderer.cpp`, `MetalRenderer.mm` | the same places |

In a graph the normal is turned when the Normal pin is open or its chain reads the mesh's normal (Normal Map,
Normal (WS), also inside a material function), and in the Fresnel node. It is **not** turned for

* a world normal the author made up (a constant, "up" for grass): it is not a side of the mesh;
* a translucent graph whose normal chain reads View Direction (the water): it handles the side itself;
* the UI domain and vertex/displacement bodies.

The node **Normal (WS)** still returns the mesh's normal. Graphs compare it with the view direction; a turned value
would break the workaround of Catania (`rueckseite()`). That workaround stays valid: the turned normal is recognised
(`dot(n, vNormal) > 0` in `heFaced`) and not turned back.

`kReflPrepassFS` keeps the raw normal: reflect(I, N) is the same for N and -N.

## `MaterialAsset::doubleSided` was lost on save

It was in neither the reader nor the writer of the MTRL chunk. It is now the last byte of the chunk (after
`sortPriority`); a file without it loads as false. No renderer reads the flag yet, both sides are always drawn.

## Baked shaders have to be written again

* A project's materials get the fix without a save: the editor regenerates the shader from the graph at load.
* **Exported games have to be exported again**, their shaders are baked.
* The shipped engine materials were regenerated: `mat_gen` (DisplacementDemo, SeasonLeaves, WaterFoam, WaterSpray) and
  `landscape_tex_gen --material` (M_AutoLandscape, _Forest, _Grassland with `--seasons`; _Desert) / `--mix`.

## Handoff

- **Topic / step:** back-face lighting, one step, complete for perspective cameras; Metal is written but never compiled
- **Branch:** `claude/determined-neumann-33290b`, based on `release/0.9.0` (8fd89fd62)
- **Done:** under a perspective camera two-sided surfaces are lit from the side that is seen, on every backend.
  Orthographic views are as they were before (no normal is turned). `doubleSided` survives a save.
- **Verified** (NN-WS03, RTX 4070; pictures of the final build in `F:\hwbackx`: `after3`, `ctl3`, `oC`, the engine before
  the change in `before`, `ctlA`, `oA`):
  - Witness `HE_DUMP_LEAFTEST=below|wall` on Vulkan, D3D11, D3D12, OpenGL, forward and deferred, GI off and on: backs,
    mirrored backs and reversed-winding backs look like the front. The FRONT column has 0 changed pixels; of the eight
    closed spheres only the masked one changes, its inside is seen through its holes.
  - Landscape (mountain and auto material), skinned mesh, water from above and below: 0 changed pixels on all four.
  - Closed and instanced cubes: at most 1 changed pixel. 20,000 tiny foliage cubes: 23 (D3D) to 62 (Vulkan) of 921,600
    pixels. A cube has flat normals, so the rule can only fire on a real back face: those are back faces that win the
    depth test at a silhouette. They mirrored the sky before, now they have the box's colour or are in shadow.
  - Orthographic views (top and side of the mountain, a view over the leaf witness, with the world preview), GI off and
    on, four backends, 48 pictures: 0 changed pixels.
  - World preview (`HE_DUMP_SECONDARY=1`) on all four; OpenGL material and mesh thumbnails unchanged; Vulkan with
    validation on, GI off and on: no message. OpenGL skeletal preview: shader compiled and linked with glslangValidator only.
  - FXC over all node shaders: 111 s against 110 s before.
  - `he_tests`: all 7128 cases that run pass (22 are skipped by design).
- **Not verified:** **`MetalRenderer.mm` was not compiled or run** (no Mac here). The captures ran without the
  landscape's engine textures (not in this build's EngineContent), so the auto landscape diff shows it untextured.
  No AMD run. No capture of Catania itself.
- **Traps:** the derivative test must stand before any discard or branch. PR 261 (GPU-driven rendering) resolves a
  visibility buffer with a fullscreen draw where varyings are plain globals: there S has to come from the triangle, not
  from dFdx, and gl_FragCoord.w is 1, which switches the turn off without a word. `gi_gbuf*.vert` and the renderers
  conflict with this change.
- **Found, not changed:** `Water.hasset` ships a bake older than today's codegen (Sine in two parts, 95d7df007), so an
  exported game's water lacks what the editor shows. Running `mat_gen` fixes it. No test compares that file's bake.
- **Next steps:**
  1. Build on a Mac and run the witness there:
     `HE_DUMP_LEAFTEST=wall HE_DUMP_CAMY=6 HE_DUMP_CAMZ=6 HE_DUMP_PITCH=0` (seen from below: `below`, `CAMY=-9.5`,
     `CAMZ=0`, `PITCH=89`), plus `HE_DUMP_RHI`, `HE_DUMP_RENDERPATH=0|1`, `HE_DUMP_GI=0|1`, `HE_DUMP_PATH`.
  2. When PR 261 is merged: give its resolve the triangle's normal for S and drop the w test there, run the witness again.
  3. A view axis for orthographic cameras (see the limit above), for V and for this rule.
  4. Light that shines through leaves (transmission): backs are now lit like fronts, not lit from the other side.
