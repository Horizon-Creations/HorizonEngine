# GPU-driven rendering, step 50: visibility buffer and software raster on PC

Result: **not ported, and off on Vulkan too.** On the RTX 4070 the visibility buffer is slower than or equal to the plain
cluster draw in all six views, and a software raster (tried on Vulkan with 64-bit atomics) cannot make that up. The ports to
D3D12, D3D11 and OpenGL, and the full software path, were therefore not built. This is a measured limit, not a finished port.

## Measured

Vulkan, RTX 4070, 1211x650, deferred, AA off, 200 frames a run, `mess.py` (no game, no Blender, no compiler running). Medians
over the runs, GPU p50 / p99 in ms; the delta is the median of the pairs (smallest..largest). Raw rows:
`docs/perf-audit/raw-gpu-driven-step50/runs.csv`, tags `Vaus/Vvis` and `Iaus*/Ivis*`.

| Scene, error | triangles | plain | `HE_VISBUFFER=1` | delta | pairs |
|---|---|---|---|---|---|
| village near, 1 px | 2.99 M | 2.49 / 3.19 | 2.85 / 4.05 | +0.36 [+0.24..+0.39] | 3 |
| the same, second series | 2.99 M | 2.65 / 4.04 | 2.84 / 4.30 | +0.20 [-0.04..+0.41] | 3 |
| 16 fields near, 1 px | 5.74 M | 3.67 / 3.91 | 3.85 / 4.09 | +0.18 [+0.07..+0.18] | 3 |
| the same, second series | 5.74 M | 3.76 / 5.06 | 3.76 / 4.10 | +0.00 [-0.04..+0.07] | 3 |
| 16 fields middle, 1 px | 1.00 M | 1.05 / 2.24 | 1.39 / 2.50 | +0.33 [+0.29..+0.74] | 3 |
| 64 fields middle, 1 px | 2.94 M | 2.18 / 2.38 | 2.25 / 2.41 | +0.07 [+0.05..+0.12] | 3 |
| village near, 0.25 px | 12.8 M | 7.25 / 7.50 | 7.56 / 7.86 | +0.31 [+0.31..+0.42] | 3 |
| 16 fields near, 0.25 px | 18.1 M | 9.27 / 9.56 | 9.54 / 9.86 | +0.28 [+0.27..+0.29] | 3 |

Why (one run each, per-pass timers, `VisId` is new): the G-buffer costs what its triangles cost, not its shading, and the ID pass
draws the same triangles.

| Scene, error | plain G-buffer | ID pass | classify + resolve |
|---|---|---|---|
| fields near, 1 px | 0.689 | 0.672 | 0.102 |
| fields near, 0.25 px | 2.130 | 2.298 | 0.104 |
| village near, 1 px | 0.731 | 0.603 | 0.239 |
| village near, 0.25 px | 1.567 | 1.663 | 0.269 |

## The software raster

The probe (`docs/perf-audit/raw-gpu-driven-step50/soft-raster-probe.patch`) rasterises every selected cluster whose sphere is under N
pixels into a 64-bit buffer, Metal's rule (`kVisSoftMSL`), and times the clear and the raster. It is a timing probe: the hardware
still drew everything, there is no merge pass, and no picture was compared.

| Scene, error | below | triangles in software | software ms | hardware ms, all |
|---|---|---|---|---|
| fields near, 1 px | 8 px | 1.67 of 5.74 M | 0.219 | 0.672 |
| | 32 px | 3.26 M | 0.347 | 0.673 |
| | all | 5.74 M | 1.451 | 0.676 |
| fields near, 0.25 px | 8 px | 11.4 of 18.1 M | 1.264 | 2.295 |
| | 32 px | 15.0 M | 1.649 | 2.298 |
| village near, 0.25 px | 8 px | 2.95 of 12.8 M | 0.407 | 1.656 |
| | 32 px | 8.75 M | 0.937 | 1.662 |
| village near, 1 px | 32 px | 1.55 of 2.99 M | 0.217 | 0.429 (another run: 0.603) |

If the hardware's time falls with its triangles (an assumption, not measured), software below 32 px plus the hardware's rest is
0.64 ms against 0.67 (fields, 1 px), 2.04 against 2.30 (fields, 0.25 px) and 1.47 against 1.66 (village, 0.25 px). Adding the
classify and resolve gives 0.74, 2.14 and 1.74 ms, against 0.69, 2.13 and 1.57 for the plain G-buffer draw, before any merge pass. So
even this estimate does not win anywhere. On the M5 it did not win either (step 13).

## Limits

* D3D11 has no 64-bit atomics in shader model 5; OpenGL has them only as an NVIDIA extension; D3D12 needs shader model 6.6.
* One card. The Radeon iGPU was not measured with the visibility buffer; a card with a weaker triangle front end may decide otherwise.
* It could win where the G-buffer shading is expensive and overdrawn (Metal's textured scene, step 13). Catania's is not.

## Handoff

- **Topic / step:** 384, step 50 (PC-G). **Branch:** `claude/project-thread-m36wtj`.
- **Done:** measurement, `VisId` timer (`VulkanRenderer.cpp`), the probe as a patch. Default stays off (`HE_VISBUFFER`).
- **Not done:** D3D12 / D3D11 / OpenGL ports, software raster as a feature, a picture of the software path.
- **Next, only if someone needs it:** measure again with a heavy, overdrawn graph material; port only on a clear win there.
