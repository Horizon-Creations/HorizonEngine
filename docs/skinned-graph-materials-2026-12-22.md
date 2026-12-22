# Skinned meshes with graph materials, and the clip import that folded characters up

Found with a scripted MetaHuman (83 joints, 9 material slots) brought in through Blender: the static copy looked right,
the skinned one was bald, chrome-black and collapsed as soon as a clip played.

## What was wrong

1. **Materials.** Every backend drew skeletal meshes with one built-in shader: base colour texture plus the material's
   metallic/roughness *factors*. No normal or roughness map, no alpha mask, no graph at all.
2. **Clip import.** `AnimationClipImporter` skipped every channel that was not LINEAR. Blender writes a joint that does not
   move as a two-key STEP channel, so only the moving joints got channels; the evaluator reads "no channel" as the identity
   and the rest of the skeleton fell onto its parents. An exporter that leaves such joints out hit the same.
3. **D3D11, D3D12, Vulkan: a character alone in view was not drawn.** `DrawScene` left early when no *static* mesh was visible.
4. **D3D12: a character without an animator was not drawn.** It carries one identity matrix; the other 127 slots of the
   palette kept whatever the buffer held.

## What changed

* `MaterialShaderLibrary::skinnedVertex(vertBody, backend)`: the skinned twin of the standard and the WPO vertex. The vertex
  is blended first, then the graph's body, the varyings and U run as before, so every material fragment pairs with it.
  Palette: b2 (HLSL), block `HeBones` (GL, UBO point 10), set 1 binding 0 (Vulkan, the existing bone ring), vertex buffers
  5/6/7 for ids/weights/palette (Metal).
* Each renderer sends a skinned draw through its existing graph-material draw (`skinDraw` in `drawDC` / `drawDC12` /
  `drawDCVk`, the way the landscape does with `lsDraw`; `bindGraphMaterial` on GL; a replay list on Metal). A material
  without a twin keeps the built-in skinned shader.
* Exported games: `MaterialShaderVariant::vertexSkinned` / `vertexSkinnedClustered`, baked for every backend, PSHD v5 (a new
  tail; v1..v4 paks still load and cross-compile the twin where they can).
* Clip import: STEP is kept as steps, CUBICSPLINE is baked at 30 Hz, and a joint path without a channel gets its node's own
  rest value. **Clips imported before need a re-import.**

## Handoff

- **Topic / step:** skinned graph materials + clip import, single step (direct request, no Hive topic)
- **Branch / commit:** claude/skinned-graph-materials @ 53e705895, merged into release/0.9.0 @ 32de5f7d0 (pushed: yes)
- **Done:** a character shows its full material, hair cards and lashes included, in the editor and in an exported game.
- **Files touched:** src/HE_Rendering/src/material/MaterialShaderLibrary.cpp:1202 (twin);
  src/HE_Rendering/src/Backends/OpenGL/OpenGLRenderer.cpp:14475; src/HE_Rendering/src/Backends/D3D11/D3D11Renderer.cpp:9318;
  src/HE_Rendering/src/Backends/D3D12/D3D12Renderer.cpp:15177; src/HE_Rendering/src/Backends/Vulkan/VulkanRenderer.cpp:13055;
  src/HE_Rendering/src/Backends/Metal/MetalRenderer.mm:17271; src/HE_Tools/src/AssetImporter/AnimationClipImporter.cpp:61
- **Verified (NN-WS03, RTX 4070, GL / Vulkan / D3D11 / D3D12):**
  - static copy against skinned character, same place and camera: mean difference 0.68-0.74 of 255 (old build on GL: 6.10;
    on D3D12 the character was missing). What is left sits on the shirt: the static copy casts a shadow on itself.
  - a graph character next to one with a plain (graphless) material and a clip: the plain one matches the old build (mean
    difference below 0.001), so the built-in path and the shared palette ring are unchanged.
  - main viewport with deferred + TAA draws both (still frame); no Vulkan validation or D3D12 debug-layer message about the
    new pipelines.
  - exported game on all four backends, skinned twin in use on each. Only GL logs that it came from the baked variant.
  - ctest, 420 tests: 417 passed at once. `test_material_graph` and `test_landscape_world_ui` hit a 170 s limit set for that run
    and pass without it (the first after its torn-tail offset was moved for PSHD v5); `sdk_example_project` passes in a
    vcvars shell. `scripts/water_shader_offline_check.py`: 27 passed (skinned twins through glslang, spirv-val, fxc).
- **Not verified:** the Metal renderer change is not compiled (no Mac here); only its generated MSL text and buffer pins are
  tested. The macOS CI job compiles both. Perf not measured. TAA motion
  vectors of a MOVING graph character were not looked at. A v4 pak was only decoded in a test, not played.
- **Decisions taken:** skinned meshes stay forward in a deferred frame, as before. A Displacement pin is ignored on them
  (untessellated). Translucent stays drawn as opaque, as before.
- **Pending:** skeletal meshes cast no shadow on any backend (ShadowPass walks `objects` only). The skinned twin is built on
  the first draw, the material warm-up does not include it, so the first character of a material can hitch.
- **Traps:** an additive BLEND-SPACE layer without a reference clip takes the identity as its reference, so rest channels add
  their full offset there (moving joints always did); name a reference clip. Clip layers use their own first pose and are fine.
  `scene_screenshot` ignores the RenderPath / AntiAliasing settings. `sdk_example_project` needs a vcvars shell.
- **Next steps:** 1. push, let macOS CI compile Metal.  2. skinned shadow casters.  3. morph targets (#381).
