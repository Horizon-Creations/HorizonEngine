#!/usr/bin/env python3
"""he_vk_imagetests — Vulkan image tests on a software ICD (lavapipe) for CI.

Drives the deployed HorizonEditor's headless frame dump (HE_DUMP_* env vars,
see EditorApplication::dumpFrameHeadless) with HE_DUMP_RHI=Vulkan and judges
the pictures as A/B pairs taken in the SAME run — never against checked-in
reference images: lavapipe's output moves with the Mesa version and with the
code LLVM emits for the runner's CPU (docs/ci-software-vulkan-icd-analyse-
2026-10-03.md §4).

Usage:
    scripts/he_vk_imagetests.py --editor out/deploy/Editor/HorizonEditor \\
        --out vk-shots [--cases nebula,clustered,gi] [--timeout 900]

Per shot: a private HOME / HE_CONFIG_DIR (no config.json, no last project, no
remembered dialog state leaks between shots), the editor started with
HE_DUMP_PATH + HE_DUMP_QUIT=1, its stdout/stderr saved next to the BMP.

The verdict comes from the BMP, not from the exit code: the editor is known to
crash on the dump-quit teardown AFTER the file is written (he_shot.py). Exit
codes and run times are logged, and everything lands in metrics.json.

No PIL, no sips: the dump writer emits a 32-bit BGRA top-down BMP, read here
with struct (24-bit and bottom-up are handled too).

Exit code 0 = every selected case passed, 1 = a case failed, 2 = usage.
"""
import argparse, json, os, pathlib, re, shutil, struct, subprocess, sys, time

# The case headers and verdicts print box-drawing characters and arrows. On a Windows runner stdout is
# cp1252 and the first header raised UnicodeEncodeError (run 39532559913: the D3D11/D3D12 layer-mesh step
# died before it rendered anything). Write UTF-8 whatever the console says.
for _s in (sys.stdout, sys.stderr):
    if hasattr(_s, "reconfigure"):
        _s.reconfigure(encoding="utf-8", errors="replace")

# ── Cases ────────────────────────────────────────────────────────────────────
# Each case: shared HE_DUMP_* keys (`base`), then named variants that add keys
# (`dump`) or raw environment (`env`). `pairs` are the A/B comparisons;
# `min_mean` is the least mean |Δ| (8-bit steps, all channels) that counts as
# "the feature changed the picture"; None = report only. `require`/`forbid`
# are log witnesses checked on the named variant's log; `allow` lists the
# validation messages a variant may print (see ALLOWED_VALIDATION). `probes`
# name boxes (x, y as a fraction of the frame) whose mean colour must be led by
# one channel ("r"/"g"/"b") — for pictures where WHAT is drawn is the verdict.
# `samples` name boxes the same way (→ mean RGB) for verdicts a leading channel
# cannot express; `checks` are (description, predicate over those RGBs).
# `colors` are boxes whose mean must sit within COLOR_TOL of an exact (R, G, B)
# on every channel — for flat, unlit pixels (UI) where the value itself is known.
# `stripes` name boxes (x0, y0, x1, y1 as fractions of the frame) whose stripe
# energy (stripe_energy: mean |Δ luminance| between vertically adjacent pixels)
# must stay at or below a maximum — for pictures where a smooth surface must
# not break into horizontal bands.
#
# Thresholds sit at roughly half of what lavapipe measured (Mesa 25.2.8,
# runs 37112790557 / 37113763253 on 03.10.2026): nebula 13.1–13.4, clustered
# 2.97, GI 0.46. They separate "the feature drew" from "the feature is
# silently off on Vulkan" (A/B byte-identical), not one shade from another.
# Noise floor, same shot twice: clustered bit-identical across runs; GI
# max |Δ| 1 on 6 pixels (so GI's 0.46 is signal); nebula up to 1.4 between
# any two shots, also within one run (the star field moves), well under 5.0.
# Stripe verdict: the most stripe energy (8-bit luminance steps between
# vertically adjacent pixels, box mean) a `stripes` box may hold. Roughly 3x
# the clean picture's 0.64 and 2x below the striped one's 4.3 (gi_stripes).
STRIPE_MAX = 2.0

CASES = {
    # Nebula on the night sky (docs/nebula-backend-parity-analysis-2026-10-01.md).
    # Dome clouds at zero coverage: the volumetric march is the costliest thing
    # a CPU can be asked to draw and says nothing about the nebula.
    "nebula": {
        "base": {"SKYTEST": "1", "TOD": "0", "CLOUDMODE": "0", "COVERAGE": "0",
                 "NEBQUALITY": "2", "PITCH": "60"},
        "variants": {
            "off": {"dump": {"NEBULA": "0"}},
            "on":  {"dump": {"NEBULA": "0.6"}},
        },
        "pairs": [("off", "on", 5.0)],
        "forbid": {"on": ["falling back to the reduced sky.frag"]},
    },
    # Clustered forward lighting (docs/clustered-lighting-forward-plan-2026-10-01.md
    # §3.4): 16 point lights over a node-graph floor, from above at midnight.
    # HE_FORWARD_CLUSTER=0 keeps the 8-light window — fewer pools on the floor.
    "clustered": {
        "base": {"SKYTEST": "1", "MANYLIGHTS": "16", "TOD": "0", "CAMY": "207",
                 "CAMZ": "2", "PITCH": "-38", "CLOUDMODE": "0", "COVERAGE": "0"},
        "variants": {
            "window":    {"env": {"HE_FORWARD_CLUSTER": "0"}},
            "clustered": {},
            # REN-802/803: the old wait after every upload. The meshes now copy
            # through the deferred upload batch into device-local memory; drawn
            # with the batch submitted in front of the frame, the picture must
            # be the one the blocking path draws (this scene is bit-identical
            # from run to run, so the bound is near zero).
            "sync":      {"env": {"HE_VK_UPLOAD_SYNC": "1"}},
        },
        "pairs": [("window", "clustered", 1.5), ("sync", "clustered", None, 0.05)],
        "require": {"clustered": ["HE_DUMP_MANYLIGHTS witness scene added"],
                    "sync":      ["HE_VK_UPLOAD_SYNC"]},
    },
    # Deferred render path (Thema 150, docs/deferred-renderer-plan.md §10.11):
    # G-buffer pass → resolve (heLitP, the same code graph materials shade with)
    # → forward tail. The graph-material sphere must look the same both ways —
    # the first pair with a MAXIMUM (4th element): "deferred ≈ forward". The
    # G-buffer base-colour view (GBUFFER=1) is the negative control that the
    # resolve really ran: it replaces the lit sphere with its raw albedo.
    # Built-in materials are NOT comparable (plan §10.6: Vulkan's built-in
    # forward shader is a reduced copy, the resolve shades with heLitP), so the
    # scene is the graph sphere in front of the sky alone. Measured on an RTX
    # 4070 (Vulkan, validation on, 08.10.2026): forward vs deferred 0.0063,
    # deferred vs gbuffer 5.16. lavapipe (run 37767066003, llvmpipe/LLVM 20.1.2,
    # Mesa, 08.10.2026): forward vs deferred mean |Δ| 0.0223 (max 4, 0 % > 2),
    # deferred vs gbuffer 5.1681 (max 127, 14.3 % > 2) — both well inside the
    # bounds below, 0 validation messages; the bounds leave room for a software
    # rasteriser's own rounding, not for a missing light term.
    "deferred": {
        "base": {"SKYTEST": "1", "MATERIALTEST": "matte", "TOD": "0.45", "CLOUDMODE": "0",
                 "COVERAGE": "0", "AA": "0", "BLOOM": "0", "DOF": "0", "MOTIONBLUR": "0",
                 "SSR": "0", "GI": "0"},
        "variants": {
            "forward":  {"dump": {"RENDERPATH": "0"}},
            "deferred": {"dump": {"RENDERPATH": "1"}},
            "gbuffer":  {"dump": {"RENDERPATH": "1", "GBUFFER": "1"}},
        },
        "pairs": [("forward", "deferred", None, 1.0), ("deferred", "gbuffer", 2.0)],
        "require": {"deferred": ["HE_DUMP_MATERIALTEST sphere", "deferred path ready", "deferred frame ("],
                    "gbuffer":  ["deferred frame (", "G-buffer view 1"]},
        "forbid":  {"forward": ["deferred frame ("]},
    },
    # The clustered resolve: the 16 lights of the "clustered" case through the
    # deferred path. deferred ≈ forward (both clustered), and the 8-light window
    # resolve (HE_FORWARD_CLUSTER=0) must lose the pools beyond it — the same
    # A/B as "clustered", now on the resolve. RTX 4070 (08.10.2026): forward vs
    # deferred 0.0091, window vs deferred 2.80 ("clustered" there: 3.09). lavapipe
    # (run 37767066003, 08.10.2026): forward vs deferred 0.0434 (max 1, 0 % > 2),
    # window vs deferred 2.7911 (max 65, 17.8 % > 2) — both ok, 0 validation.
    "deferred_clustered": {
        "base": {"SKYTEST": "1", "MANYLIGHTS": "16", "TOD": "0", "CAMY": "207",
                 "CAMZ": "2", "PITCH": "-38", "CLOUDMODE": "0", "COVERAGE": "0",
                 "AA": "0", "BLOOM": "0", "SSR": "0"},
        "variants": {
            "forward":  {"dump": {"RENDERPATH": "0"}},
            "deferred": {"dump": {"RENDERPATH": "1"}},
            "window":   {"dump": {"RENDERPATH": "1"}, "env": {"HE_FORWARD_CLUSTER": "0"}},
        },
        "pairs": [("forward", "deferred", None, 1.0), ("window", "deferred", 1.5)],
        "require": {"deferred": ["HE_DUMP_MANYLIGHTS witness scene added", "clustered resolve"],
                    "window":   ["deferred frame (", "8-light resolve"]},
    },
    # SSR inside the deferred resolve (Thema 150 Schritt 5, docs/deferred-renderer-
    # plan.md §10.12, commit dfd1e7c2): the resolve composites the forward SSR
    # trace through heLitP's heSSRFwd stage. Built-in SSRTEST mirror floor + red
    # cube, no graph material, so this needs no other asset. REPORT ONLY: the
    # §10.12 table only has an RTX 4070 number, on a different scene (chrome graph
    # sphere, mean |Δ| 2.81-2.84) — not a bound to judge THIS scene against. Make
    # it a judged pair once a lavapipe number exists.
    "deferred_ssr": {
        "base": {"SKYTEST": "1", "SSRTEST": "1", "CAMY": "3.5", "CAMZ": "6", "PITCH": "-12",
                 "TOD": "0.45", "CLOUDMODE": "0", "COVERAGE": "0", "AA": "0", "BLOOM": "0",
                 "GI": "0", "SSAO": "0", "RENDERPATH": "1"},
        "variants": {
            "off": {"dump": {"SSR": "0"}},
            "on":  {"dump": {"SSR": "1"}},
        },
        "pairs": [("off", "on", None)],
        "require": {"off": ["HE_DUMP_SSRTEST witness scene added", "deferred path ready", "deferred frame ("],
                    "on":  ["HE_DUMP_SSRTEST witness scene added", "deferred path ready", "deferred frame ("]},
        # The SSR reflection prepass leaves one vertex input unconsumed; §10.12
        # saw it on the RTX 4070 forward run too, so it is not new to the deferred
        # path or to lavapipe specifically — allow it rather than guess it away.
        "allow": {"on": ["ssr_prepass_unconsumed"]},
    },
    # Decals in GB0 ahead of the deferred resolve (§10.12, commit 4c8c37ea): the
    # red decal patch must reach the G-buffer's base colour same as the final
    # deferred frame. REPORT ONLY, same reason as deferred_ssr: no lavapipe number
    # yet, only the RTX 4070's shadow/sun ratio table on a different camera.
    "deferred_decal": {
        "base": {"SKYTEST": "1", "DECALTEST": "1", "CAMY": "13", "CAMZ": "-1", "PITCH": "-65",
                 "TOD": "0.45", "CLOUDMODE": "0", "COVERAGE": "0", "AA": "0", "BLOOM": "0",
                 "GI": "0", "SSAO": "0", "RENDERPATH": "1"},
        "variants": {
            "deferred": {},
            "gbuffer":  {"dump": {"GBUFFER": "1"}},
        },
        "pairs": [("deferred", "gbuffer", None)],
        "require": {"deferred": ["HE_DUMP_DECALTEST witness scene added", "deferred path ready", "deferred frame ("],
                    "gbuffer":  ["deferred frame ("]},
    },
    # DDGI diffuse on the GI-reflections witness scene (graph-material cubes, one
    # emissive, on a mirror floor), with the reflections pinned OFF so the A/B is
    # the probe irradiance alone. "sw" forces the software BVH; on lavapipe "on"
    # takes the VK_KHR_ray_query path.
    #
    # Not the painted terrain of the GI doc §7.2 — that one has its own case
    # ("landscape", below), which judges the paint, not the GI.
    "gi": {
        "base": {"GIREFLTEST": "1", "GIREFL": "0", "SKYTEST": "1", "CAMY": "3", "CAMZ": "0",
                 "PITCH": "-12", "TOD": "0.4", "CLOUDMODE": "0", "COVERAGE": "0",
                 "FRAMES": "40"},
        "variants": {
            "off": {"dump": {"GI": "0"}},
            "on":  {"dump": {"GI": "1"}},
            "sw":  {"dump": {"GI": "1"}, "env": {"HE_GI_FORCE_SW": "1"}},
        },
        # hw vs sw is reported, not judged (min_mean None): the two paths are
        # expected to be NEAR each other (first run: max |Δ| of a few steps on a
        # handful of pixels), and "near" has no agreed bound yet.
        "pairs": [("off", "on", 0.3), ("on", "sw", None)],
        "require": {"on": ["GI probe grid", "GI hardware ray tracing available"],
                    "sw": ["GI probe grid", "software GI path forced"]},
    },
    # GI reflections on the same scene: the green and the glowing red cube should
    # appear in the mirror floor (docs/gi-reflections-plan.md). Still REPORT
    # ONLY as of Thema 191 step 6 (gi_refl.comp SW kernel + blur/mix landed):
    # the mirror FLOOR itself is a plain MaterialAsset, so it renders through
    # the built-in PBR shader and shows nothing (no giRefl cascade there on any
    # backend yet) — only the graph-material cubes change. First real (non-
    # byte-identical) measurement, RTX 4070 not lavapipe: off vs on mean |Δ|
    # 0.19, max 49, 3.7% of pixels changed by >2 steps — no validation layer
    # messages. No lavapipe number yet (CI's software ICD may differ from a
    # real GPU's numbers); make it a judged pair (min_mean) once CI reports
    # one, the same way "gi" above picked 0.3.
    "gi_refl": {
        "base": {"GIREFLTEST": "1", "GI": "1", "SKYTEST": "1", "CAMY": "3", "CAMZ": "0",
                 "PITCH": "-12", "TOD": "0.4", "CLOUDMODE": "0", "COVERAGE": "0",
                 "FRAMES": "40"},
        "variants": {
            "off": {"dump": {"GIREFL": "0"}},
            "on":  {"dump": {"GIREFL": "1"}},
        },
        "pairs": [("off", "on", None)],
        "require": {"on": ["HE_DUMP_GIREFLTEST witness scene added"]},
    },
    # Built-in (non-graph) materials only, several different ones in ONE frame:
    # the SSR witness's metallic mirror floor + rough red cube, and the sRGB
    # witness's two textured cubes (hasTexture=1, linear left / sRGB right).
    # Each draw's material block lives in its own slot of a per-frame ring
    # behind a dynamic UBO (Thema 144; it used to be vkCmdUpdateBuffer inside the
    # render pass). Strict: no validation message allowed. The samples catch the
    # failure validation cannot see — draws reading each other's slot: the cube
    # would lose its red, the floor its mirror, the textured pair its texture.
    "builtin": {
        "base": {"SKYTEST": "1", "SSRTEST": "1", "SRGBTEST": "1", "SSR": "0", "TOD": "0.5",
                 "CLOUDMODE": "0", "COVERAGE": "0", "CAMY": "3", "CAMZ": "2", "PITCH": "-12",
                 "FRAMES": "6"},
        "variants": {"scene": {}},
        "pairs": [],
        "require": {"scene": ["HE_DUMP_SSRTEST witness scene added",
                              "HE_DUMP_SRGBTEST linear/sRGB cube pair added"]},
        # (x, y) as fractions of the frame. Measured on an RTX 4070 (1280x720,
        # 05.10.2026): red (192,71,83), floor (102,171,216), left (148,160,173),
        # right (95,106,120). The checks are coarse on purpose (lavapipe shades
        # a little differently); they fail on a swapped block, not on a shade.
        "samples": {"scene": {"red": (0.50, 0.46), "floor": (0.50, 0.83),
                              "left": (0.36, 0.42), "right": (0.64, 0.42)}},
        "checks": {"scene": [
            ("red cube is red", lambda p: p["red"][0] > p["red"][1] + 60 and p["red"][0] > p["red"][2] + 60),
            ("mirror floor shows the blue sky", lambda p: p["floor"][2] > p["floor"][0] + 40),
            ("textured cubes are grey, not red", lambda p: all(abs(p[k][0] - p[k][1]) < 40 for k in ("left", "right"))),
            ("linear cube brighter than sRGB cube", lambda p: sum(p["left"]) > sum(p["right"]) + 45),
        ]},
    },
    # Painted terrain (Thema 143): a red field with a green disc in the middle and
    # a blue one bottom left, drawn by a Landscape Layer Blend graph that samples
    # the weightmap at material binding 14 (heLandscapeWeights). Before that row
    # was in the Vulkan material layout, lavapipe died with SIGSEGV in the first
    # draw (GI on or off) and NVIDIA drew the whole terrain red. Seen from straight
    # above; the probes are the verdict — an A/B cannot tell "painted" from
    # "unpainted", the colour under the disc can. Measured on an RTX 4070 (Vulkan,
    # 05.10.2026): the leading channel wins by 59 (green) / 37 (blue) / 85 (red)
    # steps with GI off, 87 / 41 / 101 with GI on; unpainted, all three read red.
    "landscape": {
        "base": {"LANDSCAPELAYERS": "1", "SKYTEST": "1", "CAMX": "0", "CAMY": "392",
                 "CAMZ": "0", "PITCH": "-89", "TOD": "0.4", "CLOUDMODE": "0",
                 "COVERAGE": "0"},
        "variants": {
            "gi_off": {"dump": {"GI": "0"}},
            "gi_on":  {"dump": {"GI": "1"}},
        },
        "pairs": [("gi_off", "gi_on", None)],
        "require": {"gi_off": ["HE_DUMP_LANDSCAPELAYERS witness landscape added",
                               "-> heLandscapeWeights bound"],
                    "gi_on":  ["HE_DUMP_LANDSCAPELAYERS witness landscape added",
                               "-> heLandscapeWeights bound"]},
        "probes": {v: [("green disc", 0.50, 0.50, "g"), ("blue disc", 0.32, 0.70, "b"),
                       ("red field", 0.50, 0.20, "r")] for v in ("gi_off", "gi_on")},
    },
    # Layer meshes on the instancing path (Thema 180 Schritt 5, docs/auto-landscape-material-2-instancing-2026-10-21.md):
    # the six preset meshes (tuft, pebble, rocks A/B/C, snow drift - engine FILES, loaded by the
    # witness) scattered over the Auto Landscape witness relief with the default terrain
    # material, seen from above. "off" has no layer; x4 and x16 scatter four and sixteen times
    # the preset density. The verdicts: the meshes are in the picture (off vs x4 differs), all
    # 16 level files came with their engine UUID (a mesh that is not resident is never culled
    # and a backend draws a fallback), the cluster path ran (the FoliageExtract line), and the
    # draw count does not follow the instance count: x16 carries ~4x the instances (triangles)
    # of x4 in the same number of draws (`flat`: draws may differ by at most the tolerance,
    # triangles must grow). Measured on Metal and OpenGL (macOS, 21.10.2026), top-down view:
    # draws 9 (off) / 20 (x4) / 20 (x16), triangles 78336 / 436732 / 1534532, identical on both
    # backends; off vs x4 mean |d| 1.7 (Metal) and 2.1 (GL), so 0.8 is about half. D3D12 counts
    # the shadow cascades in its draws (docs/foliage-instancing-lod-plan-2026-10-10.md 17.4),
    # which is why the verdict compares x4 with x16 and never with off.
    "layer_meshes": {
        "base": {"AUTOLAND": "builtin", "SKYTEST": "1", "CAMX": "-20", "CAMY": "345", "CAMZ": "0",
                 "PITCH": "-89", "YAW": "0", "TOD": "0.4", "CLOUDMODE": "0", "COVERAGE": "0",
                 "AA": "0", "RENDERPATH": "0"},
        "variants": {
            "off": {"dump": {}},
            "x4":  {"dump": {"AUTOLANDMESHES": "tuft,pebble,rocka,rockb,rockc,snowdrift",
                             "AUTOLANDMESHDENS": "4"}, "env": {"HE_FOLIAGE_STATS": "1"}},
            "x16": {"dump": {"AUTOLANDMESHES": "tuft,pebble,rocka,rockb,rockc,snowdrift",
                             "AUTOLANDMESHDENS": "16"}, "env": {"HE_FOLIAGE_STATS": "1"}},
        },
        "pairs": [("off", "x4", 0.8), ("x4", "x16", None)],
        "require": {v: ["HE_DUMP_AUTOLANDMESHES 6 layer(s), 16 of 16 level mesh(es) loaded with their engine UUID",
                        "FoliageExtract: 6 layer(s)"] for v in ("x4", "x16")},
        "forbid": {v: ["HE_DUMP_AUTOLANDMESHES 6 layer(s), 0 of", "cluster(s) for 0 of"] for v in ("x4", "x16")},
        "flat": [("x4", "x16", 2)],
    },
    # Black GI stripes (Thema 159, docs/gi-stripes-vulkan-d3d-ursache-2026-10-07.md):
    # the GI sun-shadow mask starts its rays at the GI G-buffer position + 5 cm
    # along the normal. While that position was RGBA16F, its ULP at y = 300
    # (0.25 m) swallowed the offset and every surface shadowed itself: dense
    # row stripes on the flat painted terrain, horizontal bands on the sphere.
    # The witness scenes sit at y = 300 on purpose — at y = 0 the bug is
    # invisible. Same view as scripts/gi-stripes-repro/cap159.ps1 -Scene layers.
    # Measured on an RTX 4070 (Vulkan, 07.10.2026), stripe energy terrain /
    # sphere: 5.22 / 5.58 before the fix (RGBA16F), 0.15 / 0.41 after; GI off
    # 0.00 / 0.58. The same numbers on OpenGL, D3D11 and D3D12 (4.34-6.11 before).
    # gi_off is the control that the boxes hold no stripes of their own.
    "gi_stripes": {
        "base": {"LANDSCAPELAYERS": "1", "MATERIALTEST": "1", "SKYTEST": "1",
                 "CAMX": "0", "CAMY": "306", "CAMZ": "20", "PITCH": "-20", "TOD": "0.35",
                 "CLOUDMODE": "0", "COVERAGE": "0", "CLOUDSHADOWS": "0", "SSAO": "0",
                 "AA": "0", "MOTIONBLUR": "0", "DOF": "0", "BLOOM": "0", "SSR": "0",
                 "RENDERPATH": "0", "FRAMES": "40"},
        "variants": {
            "gi_off": {"dump": {"GI": "0"}},
            "gi_on":  {"dump": {"GI": "1"}},
        },
        "pairs": [("gi_off", "gi_on", None)],
        "require": {"gi_off": ["HE_DUMP_LANDSCAPELAYERS witness landscape added",
                               "HE_DUMP_MATERIALTEST sphere"],
                    "gi_on":  ["HE_DUMP_LANDSCAPELAYERS witness landscape added",
                               "HE_DUMP_MATERIALTEST sphere", "GI probe grid"]},
        "stripes": {v: [("terrain", 0.08, 0.78, 0.92, 0.98, STRIPE_MAX),
                        ("sphere",  0.37, 0.17, 0.63, 0.47, STRIPE_MAX)] for v in ("gi_off", "gi_on")},
    },
    # Water Ripple node (Thema 179 Schritt 4, docs/water-physics-plan.md §14/§16): the
    # shipped Engine/Materials/Water.hasset on a 40 m plane (HE_DUMP_WATERTEST), one ring
    # of a crate's size at 0.8 s age written straight into the block (HE_DUMP_WATERRIPPLE,
    # no physics, no time advance — the same string twice is the same image). Steps 1-3
    # built the node and filled Metal/OpenGL; this step adds the three missing
    # FillMaterialWater calls (D3D11Renderer.cpp:6443, D3D12Renderer.cpp:10201,
    # VulkanRenderer.cpp:7755) — before them Vulkan bound sizeof(Lighting) bytes (the
    # ABI tail was already there) but never copied the block in, so the ring was computed
    # by the shader against a zeroed waterRipples.x (count 0) and the loop never ran: off
    # and on were byte-identical. "off" (no ring) is the same picture as before Schritt 3's
    # shader change touched this material (the branch is dead at count 0, §14.3's Mac
    # byte-identical control).
    #
    # Judged at half the measured number, the convention every other case here follows.
    # Measured on this exact case: RTX 4070 (real Vulkan, driver 1.4.341, 12.10.2026) off vs
    # on mean |Δ| 0.2445 (max 104, 51702 px, 2.6 % of pixels off by more than 2); lavapipe
    # (llvmpipe LLVM 20.1.2, Vulkan 1.4.318, CI run 38213877852 on ff3411bd) mean |Δ| 0.2451
    # (max 104, 51289 px, 2.603 %). Before the three FillMaterialWater calls of Schritt 4,
    # off and on were byte-identical (mean |Δ| 0), so 0.12 fails exactly when the ring is
    # gone, with a factor of two of room for the backend difference (19 to 400 px).
    "water_ripple": {
        "base": {"WATERTEST": "1", "SKYTEST": "1", "TOD": "0.4", "CAMY": "4", "CAMZ": "6",
                 "PITCH": "-25", "CLOUDMODE": "0", "COVERAGE": "0"},
        "variants": {
            "off": {},
            "on":  {"dump": {"WATERRIPPLE": "0,-3,0.8,1,0.8"}},
        },
        "pairs": [("off", "on", 0.12)],
        "require": {"off": ["HE_DUMP_WATERTEST engine water plane added"],
                    "on":  ["HE_DUMP_WATERTEST engine water plane added",
                            "HE_DUMP_WATERRIPPLE 1 ring(s)"]},
    },
    # Underwater (Thema 205 step 4, docs/underwater-look-acceptance-2026-10-15.md): the
    # bowl lake of scripts/underwater_look_shots.py (HE_DUMP_WATERLAKE=bowl, surface at
    # Y 302), camera 2 m under it. "floor" and "floor_off" are the view "floor" with the
    # caustic net on and off (UWCAUSTICS=0): the net is postfx_underwatercaustics.frag,
    # the pipeline Thema 185 step 4 added and step 2 of 205 rewrote. "up" is the view
    # "up": the underside of the surface, drawn by the Water material's underside branch
    # (205 step 3) — Snell's window (sky, bright) above the rim, total internal
    # reflection (water colour, dark) below it. These are the first Vulkan pictures of
    # either under the validation layer on CI; the hardware acceptance stays on NN-WS03.
    #
    # Measured on Metal (M5, 15.10.2026), not yet on lavapipe: floor on vs off mean |Δ|
    # 11.73; up window (0.45, 0.12) rgb (171, 190, 203) vs below the rim (0.50, 0.85)
    # (34, 99, 112). Vulkan draws this scene brighter (the floor nearly white, Thema 185
    # §8.1) and the net saturates there: 185's net measured 0.23 on Vulkan against 0.63
    # on GL. 1.5 was a third of 11.73 scaled by that factor — it failed when the net was
    # silently off (0), not when it was one shade weaker.
    #
    # Commit ae454c76 (27.10.2026, "gain 0.12 and a soft ceiling so the lines stop
    # clipping to white") deliberately dimmed the net — kGain 0.45->0.05/0.12, kMaxLine
    # 0.2 caps every line's brightness, kDark 0.6->0.3 — to fix lines that blew out to
    # white. That retuning lowered the real on/off delta on lavapipe to 0.8653, bit-for-bit
    # identical across three independent CI runs on three different commits since
    # (40591581239, 40559168721, 40534310520): this is the new deterministic baseline,
    # not flake. 0.5 keeps the same margin the old threshold had (a fraction of the
    # measured baseline) and still fails hard on a silently-disabled net (delta 0).
    # Re-tighten if the net is retuned again.
    "underwater": {
        "base": {"WATERLAKE": "bowl", "SKYTEST": "1", "TOD": "0.45", "COVERAGE": "0.2",
                 "CLOUDMODE": "0", "AA": "0", "BLOOM": "0", "RENDERPATH": "1",
                 "CAMX": "0", "CAMY": "300", "YAW": "180"},
        "variants": {
            "floor_off": {"dump": {"CAMZ": "28", "PITCH": "-20", "UWCAUSTICS": "0"},
                          "env": {"HE_SKY_TIME": "5"}},
            "floor":     {"dump": {"CAMZ": "28", "PITCH": "-20"}, "env": {"HE_SKY_TIME": "5"}},
            "up":        {"dump": {"CAMZ": "20", "PITCH": "35"}, "env": {"HE_SKY_TIME": "5"}},
        },
        "pairs": [("floor_off", "floor", 0.5)],
        "require": {v: ["HE_DUMP_WATERLAKE witness landscape added"]
                    for v in ("floor_off", "floor", "up")},
        "samples": {"up": {"window": (0.45, 0.12), "below_rim": (0.50, 0.85)}},
        "checks": {"up": [
            ("Snell's window is brighter than the reflection below the rim (Metal: rgb sum 557 vs 244)",
             lambda p: sum(p["window"]) > sum(p["below_rim"]) + 90),
        ]},
    },
    # Volumetric fog (Thema 225 step 5, docs/volumetric-fog-plan.md, docs/volumetric-fog-vulkan-2026-11-02.md):
    # the FOGTEST "slits" witness (a 14 m wall with three 1.2 m slits 14 m ahead of the camera at
    # (0, 3, -24) looking +Z, the low morning sun (TOD 0.3: toward +X +Z, 17 degrees up) behind it, so the
    # slits throw shafts through the fog toward the camera), density 0.03, Low grid (96 x 54 x 32 - the
    # CPU rasteriser pays per froxel), the clock pinned. This is the FIRST execution of the Vulkan
    # Inject/Integrate/Apply passes anywhere (written on a Mac without a Vulkan device), under the
    # validation layer: any message while the picture is made fails the case.
    #   m0         fogMode 0: the passes never run (log: no "volumetric fog frame" line).
    #   m1         fogMode 1, forward: Inject + Integrate + Apply + heApplyFogT's binding 34.
    #   m1_parity  fogMode 1 with HE_FOG_PARITY=1 (noise, bank, haze, sun and lights off): the volume
    #              must read like the analytic fog (plan §9). REPORT ONLY here: the FOGTEST boxes are
    #              built-in shaded, whose fog colour is the procedural sky, not the baked cube the
    #              volume reads - the parity gate of plan §9 is judged on graph-material pixels.
    #   m1_def     fogMode 1, deferred: the Apply split lands in the resolve's m_hdrLoadRP.
    # Judged: the volume changes the picture (m0 vs m1 mean |Δ| >= 0.5 steps - an unmeasured floor
    # chosen to fail only a SILENTLY OFF volume, byte-identical frames; re-tighten from the first
    # run's printed number) and the log witnesses. The shaft look is for the eye: the artifact
    # holds m0/m1/m1_parity/m1_def BMPs.
    "fog": {
        "base": {"FOGTEST": "slits", "SKYTEST": "1", "TOD": "0.3", "CLOUDMODE": "0", "COVERAGE": "0",
                 "CAMX": "0", "CAMY": "3", "CAMZ": "-24", "YAW": "180", "PITCH": "3",
                 "AA": "0", "BLOOM": "0", "RENDERPATH": "0",
                 "FOGDENSITY": "0.03", "FOGQUALITY": "0", "FRAMES": "12"},
        "variants": {
            "m0":        {"dump": {"FOGMODE": "0"}, "env": {"HE_SKY_TIME": "10"}},
            "m1":        {"dump": {"FOGMODE": "1"}, "env": {"HE_SKY_TIME": "10"}},
            "m1_parity": {"dump": {"FOGMODE": "1"}, "env": {"HE_SKY_TIME": "10", "HE_FOG_PARITY": "1"}},
            "m1_def":    {"dump": {"FOGMODE": "1", "RENDERPATH": "1"}, "env": {"HE_SKY_TIME": "10"}},
        },
        "pairs": [("m0", "m1", 0.5), ("m0", "m1_parity", None), ("m1", "m1_def", None)],
        "require": {v: ["HE_DUMP_FOGTEST witness scene added"] + ([] if v == "m0" else ["volumetric fog frame (grid 96x"])
                    for v in ("m0", "m1", "m1_parity", "m1_def")},
        "forbid": {"m0": ["volumetric fog frame"],
                   "m1": ["volumetric fog off"], "m1_parity": ["volumetric fog off"], "m1_def": ["volumetric fog off"]},
    },
    # UI Image widget (Thema 157): tile 12 of HE_DUMP_UITEST=image is an Image
    # element at x 60..300, y 590..700 of the 1280x720 frame showing a generated
    # picture (red top-left, green top-right, blue bottom-left, yellow bottom-
    # right) under a white tint. Before Vulkan's UI pass had a texture path it
    # drew the tint, a white quad: all three probes read (255,255,255) and lead
    # by 0 (RTX 4070, 07.10.2026). Yellow is not probed: its red leads green by
    # exactly PROBE_MARGIN. Exact colours (and the sRGB trap, Thema 107) are
    # scripts/ui-image-repro/ana157.py's job on hardware.
    "ui_image": {
        "base": {"UITEST": "image", "FRAMES": "16"},
        # "sync": the texture through the old blocking upload (REN-802), the
        # same picture as the deferred upload batch draws.
        "variants": {"image": {}, "sync": {"env": {"HE_VK_UPLOAD_SYNC": "1"}}},
        "pairs": [("sync", "image", None, 0.05)],
        "require": {"sync": ["HE_VK_UPLOAD_SYNC"]},
        "probes": {"image": [("red TL", 0.09375, 0.857, "r"), ("green TR", 0.1875, 0.857, "g"),
                             ("blue BL", 0.09375, 0.933, "b")]},
        # The witness texture is flagged sRGB; sampled through an _SRGB view it
        # reads (202,3,3) / (3,147,12) / (3,20,202) / (222,182,5) — the leads
        # above still pass, these do not (measured on the RTX 4070, 07.10.2026).
        "colors": {"image": [("red TL", 0.09375, 0.857, (230, 30, 30)),
                             ("green TR", 0.1875, 0.857, (30, 200, 60)),
                             ("blue BL", 0.09375, 0.933, (30, 80, 230)),
                             ("yellow BR", 0.1875, 0.933, (240, 220, 40))]},
    },
    # A material on a UI quad (Thema 342): HE_DUMP_UITEST=materials draws twelve
    # tiles, each a widget material. Tile 1 (x 60..300, y 80..190) fades from
    # black top-left to red top-right, green bottom-left and yellow bottom-right;
    # tile 2 (x 360..600) is a checker whose second square of the top row is
    # blue. Before Vulkan's UI pass read UIRenderObject::materialAssetId every
    # tile was its white tint (NN-WS03, 05.12.2026), and with the quad mirrored
    # top to bottom the red corner reads yellow: both fail the leads below.
    "ui_material": {
        "base": {"UITEST": "materials", "FRAMES": "16"},
        "variants": {"materials": {}},
        "pairs": [],
        "probes": {"materials": [("red TR", 0.21875, 0.132, "r"), ("green BL", 0.0586, 0.25, "g"),
                                 ("blue check", 0.328, 0.1236, "b")]},
        # The frosted tile (x 360..600, y 420..530): the blurred stripes behind it.
        # Without the backdrop snapshot the tile is the white default.
        "colors": {"materials": [("glass", 0.375, 0.66, (163, 164, 167))]},
    },
}

# Probe verdict: the named channel of the box mean must lead both others by at
# least this many 8-bit steps.
PROBE_MARGIN = 20
PROBE_RADIUS = 8  # box half-size in pixels
# Colour verdict: every channel within this many 8-bit steps of the expected value.
COLOR_TOL = 12

# Validation messages a case may print while its picture is made, by key:
# (regex, why it is tolerated). A case opts in per variant with "allow"; any
# other message between "frame dump armed" and "frame dumped" fails the case.
# Nebula and clustered allow nothing — the first lavapipe run (Mesa 25.2.8,
# Khronos layers 1.3.275) printed no message for them at all.
#
# Every entry is an open renderer bug found by this job (03.10.2026), not a
# layer quirk. Fix the bug, then delete the entry — the case turns strict.
#
# Fixed and deleted: "mat_ubo" (vkCmdUpdateBuffer + barrier for the built-in
# per-draw material block inside the scene render pass; Thema 144 — the block
# now sits in a per-frame ring behind a dynamic UBO, case "builtin" guards it),
# "gi_layout" (InvalidImageLayout once per frame with GI on: the SSAO blur
# target behind scene binding 3 stayed UNDEFINED because runSSAO never draws
# with GI on; Thema 145 — createSSAOTargets primes it to SHADER_READ_ONLY).
ALLOWED_VALIDATION = {
    # §10.12: the SSR reflection prepass pipeline leaves one vertex input
    # unconsumed; seen on the RTX 4070's forward run too, not new here.
    "ssr_prepass_unconsumed": [r"Vertex attribute at location 2 not consumed"],
}

LOG_MARK_ARMED  = "frame dump armed"
LOG_MARK_DUMPED = "frame dumped ("
RE_DEVICE       = re.compile(r"VulkanRenderer: device 0 of \d+: (.*)")
RE_VALIDATION   = re.compile(r"Vulkan validation: (.*)")
RE_COUNTERS     = re.compile(r"dump counters \S+ draws=(\d+) tris=(\d+)")


# ── BMP ──────────────────────────────────────────────────────────────────────
def read_bmp(path):
    """→ (width, height, bytes BGR per pixel, rows top-down)."""
    data = pathlib.Path(path).read_bytes()
    if data[:2] != b"BM":
        raise ValueError("not a BMP")
    off = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp not in (24, 32):
        raise ValueError(f"unsupported BMP depth {bpp}")
    px = bpp // 8
    stride = (w * px + 3) & ~3
    top_down = h < 0
    h = abs(h)
    out = bytearray(w * h * 3)
    for y in range(h):
        src_y = y if top_down else h - 1 - y
        row = data[off + src_y * stride: off + src_y * stride + w * px]
        if px == 3:
            out[y * w * 3:(y + 1) * w * 3] = row
        else:
            o = y * w * 3
            out[o + 0:o + w * 3:3] = row[0::4]
            out[o + 1:o + w * 3:3] = row[1::4]
            out[o + 2:o + w * 3:3] = row[2::4]
    return w, h, bytes(out)


def image_stats(pix):
    n = len(pix)
    mean = sum(pix) / n if n else 0.0
    return {"mean": round(mean, 3), "min": min(pix) if n else 0, "max": max(pix) if n else 0}


def diff_stats(a, b):
    """Mean |Δ| over all channels, the largest |Δ|, how many pixels differ at
    all, and the share of pixels with any channel off by more than 2."""
    total = over = changed = peak = 0
    for i in range(0, len(a), 3):
        d0 = abs(a[i] - b[i]); d1 = abs(a[i + 1] - b[i + 1]); d2 = abs(a[i + 2] - b[i + 2])
        m = max(d0, d1, d2)
        if m:
            total += d0 + d1 + d2
            changed += 1
            peak = max(peak, m)
            if m > 2:
                over += 1
    px = len(a) // 3
    return {"mean_abs": round(total / len(a), 4), "max_abs": peak, "px_changed": changed,
            "pct_px_over2": round(100.0 * over / px, 3)}


def probe_box(pix, w, h, fx, fy, r=PROBE_RADIUS):
    """Mean (R, G, B) of the (2r+1)² box around (fx·w, fy·h); pix is BGR."""
    cx = min(max(int(fx * w), r), w - 1 - r)
    cy = min(max(int(fy * h), r), h - 1 - r)
    acc = [0, 0, 0]
    for y in range(cy - r, cy + r + 1):
        o = (y * w + cx - r) * 3
        row = pix[o:o + (2 * r + 1) * 3]
        for c in range(3):
            acc[c] += sum(row[c::3])
    n = (2 * r + 1) ** 2
    b, g, rr = (round(v / n) for v in acc)
    return rr, g, b


def stripe_energy(pix, w, h, fx0, fy0, fx1, fy1):
    """Mean |Δ luminance| between vertically adjacent pixels in the box
    (fractions of the frame); luminance = mean of R, G, B. pix is BGR."""
    x0, x1 = int(fx0 * w), int(fx1 * w)
    y0, y1 = int(fy0 * h), int(fy1 * h)
    def lum_row(y):
        row = pix[(y * w + x0) * 3:(y * w + x1) * 3]
        return [row[i] + row[i + 1] + row[i + 2] for i in range(0, len(row), 3)]
    total, n = 0, 0
    prev = lum_row(y0)
    for y in range(y0 + 1, y1):
        cur = lum_row(y)
        total += sum(abs(a - b) for a, b in zip(cur, prev))
        n += len(cur)
        prev = cur
    return round(total / (3.0 * n), 3) if n else 0.0


def judge_probe(rgb, channel):
    """Lead of `channel` over the larger of the other two (negative = it loses)."""
    i = "rgb".index(channel)
    return rgb[i] - max(v for k, v in enumerate(rgb) if k != i)


# ── One shot ─────────────────────────────────────────────────────────────────
def run_shot(editor, outdir, name, dump_kv, env_kv, timeout, rhi="Vulkan"):
    bmp = outdir / f"{name}.bmp"
    log = outdir / f"{name}.log"
    home = outdir / "_homes" / name
    shutil.rmtree(home, ignore_errors=True)
    (home / "config").mkdir(parents=True)
    if bmp.exists():
        bmp.unlink()

    env = dict(os.environ)
    env["HOME"] = str(home)
    env["XDG_CONFIG_HOME"] = str(home / ".config")
    env["XDG_DATA_HOME"] = str(home / ".local" / "share")
    env["HE_CONFIG_DIR"] = str(home / "config")
    env.setdefault("HE_COLLAB_OFFLINE", "1")
    env.setdefault("HE_HIDDEN_WINDOW", "1")
    env.setdefault("HE_SKY_TIME", "10")
    env["HE_DUMP_RHI"] = rhi
    env["HE_DUMP_PATH"] = str(bmp)
    env["HE_DUMP_QUIT"] = "1"
    for k, v in dump_kv.items():
        env[f"HE_DUMP_{k}"] = v
    env.update(env_kv)

    t0 = time.monotonic()
    rc, timed_out = None, False
    with open(log, "wb") as lf:
        try:
            rc = subprocess.run([str(editor)], env=env, stdout=lf, stderr=subprocess.STDOUT,
                                cwd=str(pathlib.Path(editor).parent), timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            timed_out = True
    secs = round(time.monotonic() - t0, 1)

    text = log.read_text(errors="replace")
    res = {"name": name, "seconds": secs, "exit_code": rc, "timed_out": timed_out,
           "dump": dump_kv, "env": env_kv, "bmp": bmp.name, "log": log.name}
    m = RE_DEVICE.search(text)
    res["device"] = m.group(1).strip() if m else None
    # Validation messages while the picture is made — not the shutdown leak
    # list, which the dump-quit teardown prints after the BMP is written.
    a = text.find(LOG_MARK_ARMED)
    d = text.find(LOG_MARK_DUMPED)
    window = text[a if a >= 0 else 0: d if d >= 0 else len(text)]
    res["validation_in_dump"] = [v.strip() for v in RE_VALIDATION.findall(window)]
    res["validation_total"] = len(RE_VALIDATION.findall(text))
    res["dumped_line"] = LOG_MARK_DUMPED in text
    try:
        w, h, pix = read_bmp(bmp)
        res.update({"width": w, "height": h, "image": image_stats(pix)})
        res["_pix"] = pix
    except (OSError, ValueError, struct.error) as e:
        res["bmp_error"] = str(e)
    res["_log"] = text
    return res


def tail(text, n=60):
    return "\n".join(text.splitlines()[-n:])


# ── Main ─────────────────────────────────────────────────────────────────────
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--editor", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cases", default=",".join(CASES))
    ap.add_argument("--timeout", type=int, default=900, help="seconds per shot")
    ap.add_argument("--rhi", default="Vulkan",
                    help="backend to force (HE_DUMP_RHI): Vulkan (default), D3D11, D3D12. The cases are "
                         "backend-neutral picture and log verdicts; Vulkan-only checks (device name, "
                         "validation) need --require-device '' on the others")
    ap.add_argument("--require-device", default="llvmpipe",
                    help="substring the logged Vulkan device name must contain ('' = any)")
    args = ap.parse_args()

    editor = pathlib.Path(args.editor).resolve()
    if not editor.is_file():
        print(f"::error::editor not found: {editor}")
        return 2
    outdir = pathlib.Path(args.out).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    selected = [c.strip() for c in args.cases.split(",") if c.strip()]
    unknown = [c for c in selected if c not in CASES]
    if unknown:
        print(f"::error::unknown case(s): {', '.join(unknown)} (known: {', '.join(CASES)})")
        return 2

    print(f"he_vk_imagetests: editor {editor}")
    print(f"  SDL_VIDEO_DRIVER={os.environ.get('SDL_VIDEO_DRIVER', '(unset)')} "
          f"VK_DRIVER_FILES={os.environ.get('VK_DRIVER_FILES', '(unset)')} "
          f"DISPLAY={os.environ.get('DISPLAY', '(unset)')}")

    report = {"cases": {}, "failed": []}
    for case in selected:
        spec = CASES[case]
        print(f"\n── {case} " + "─" * (60 - len(case)), flush=True)
        shots, problems = {}, []
        for vname, v in spec["variants"].items():
            dump_kv = dict(spec["base"]); dump_kv.update(v.get("dump", {}))
            shot = run_shot(editor, outdir, f"{case}_{vname}", dump_kv, v.get("env", {}), args.timeout, args.rhi)
            shots[vname] = shot
            img = shot.get("image")
            print(f"  {vname:10s} {shot['seconds']:7.1f} s  exit={shot['exit_code']}"
                  f"{' TIMEOUT' if shot['timed_out'] else ''}  "
                  f"{'%dx%d' % (shot['width'], shot['height']) if img else 'NO IMAGE'}"
                  f"  mean={img['mean'] if img else '-'}  device={shot['device']}"
                  f"  validation(dump)={len(shot['validation_in_dump'])}"
                  f"/total={shot['validation_total']}", flush=True)
            for line in sorted(set(shot["validation_in_dump"]))[:10]:
                print(f"      validation: {line[:300]}")
            # The renderer's upload totals at shutdown (REN-802/803): uploads,
            # batches, oversize staging buffers, time in upload calls and waits.
            for line in shot["_log"].splitlines():
                if "VulkanRenderer: uploads" in line:
                    print(f"      {line.strip()[:300]}")
            if not img:
                problems.append(f"{vname}: no image ({shot.get('bmp_error', 'missing')})")
                print(f"  ── last log lines of {shot['log']} ──")
                print(tail(shot["_log"]))
                continue
            if args.require_device and (not shot["device"] or args.require_device not in shot["device"]):
                problems.append(f"{vname}: device '{shot['device']}' is not '{args.require_device}'")
            if img["min"] == img["max"]:
                problems.append(f"{vname}: image is one flat value ({img['min']})")
            allowed = [rx for key in spec.get("allow", {}).get(vname, [])
                       for rx in ALLOWED_VALIDATION[key]]
            unexpected = [v for v in shot["validation_in_dump"]
                          if not any(re.search(rx, v) for rx in allowed)]
            if unexpected:
                problems.append(f"{vname}: {len(unexpected)} validation message(s) while drawing")
            if shot["exit_code"] != 0:
                # Reported, not judged: the BMP is written before the teardown.
                print(f"::warning::{case}/{vname}: editor exit code {shot['exit_code']}"
                      f"{' (timeout)' if shot['timed_out'] else ''} after writing the image")
            for needle in spec.get("require", {}).get(vname, []):
                if needle not in shot["_log"]:
                    problems.append(f"{vname}: log lacks '{needle}'")
            for needle in spec.get("forbid", {}).get(vname, []):
                if needle in shot["_log"]:
                    problems.append(f"{vname}: log has '{needle}'")
            cm = RE_COUNTERS.findall(shot["_log"])
            if cm:
                shot["draws"], shot["tris"] = int(cm[-1][0]), int(cm[-1][1])
                print(f"      dump counters: draws={shot['draws']} tris={shot['tris']}")
            samples = spec.get("samples", {}).get(vname)
            if samples:
                p = {k: probe_box(shot["_pix"], shot["width"], shot["height"], fx, fy, r=4)
                     for k, (fx, fy) in samples.items()}
                shot["samples"] = p
                print("      samples: " + ", ".join(f"{k} {v}" for k, v in p.items()))
                for desc, ok in spec.get("checks", {}).get(vname, []):
                    if not ok(p):
                        problems.append(f"{vname}: sample check failed: {desc}")
            shot["probes"] = []
            for label, fx, fy, ch in spec.get("probes", {}).get(vname, []):
                rgb = probe_box(shot["_pix"], shot["width"], shot["height"], fx, fy)
                lead = judge_probe(rgb, ch)
                ok = lead >= PROBE_MARGIN
                shot["probes"].append({"label": label, "x": fx, "y": fy, "channel": ch,
                                       "rgb": rgb, "lead": lead, "ok": ok})
                print(f"      probe {label:12s} ({fx:.2f},{fy:.2f}) rgb={rgb} "
                      f"{ch} leads by {lead} → {'ok' if ok else 'FAIL'} (min {PROBE_MARGIN})")
                if not ok:
                    problems.append(f"{vname}: probe '{label}' rgb={rgb}, {ch} leads by {lead} < {PROBE_MARGIN}")
            for label, fx, fy, want in spec.get("colors", {}).get(vname, []):
                rgb = probe_box(shot["_pix"], shot["width"], shot["height"], fx, fy)
                off = max(abs(a - b) for a, b in zip(rgb, want))
                ok = off <= COLOR_TOL
                shot["probes"].append({"label": label, "x": fx, "y": fy, "want": list(want),
                                       "rgb": rgb, "off": off, "ok": ok})
                print(f"      color {label:12s} ({fx:.2f},{fy:.2f}) rgb={rgb} want {want} "
                      f"off by {off} → {'ok' if ok else 'FAIL'} (max {COLOR_TOL})")
                if not ok:
                    problems.append(f"{vname}: colour '{label}' rgb={rgb}, {off} off {want} > {COLOR_TOL}")
            shot["stripes"] = []
            for label, fx0, fy0, fx1, fy1, mx in spec.get("stripes", {}).get(vname, []):
                e = stripe_energy(shot["_pix"], shot["width"], shot["height"], fx0, fy0, fx1, fy1)
                ok = e <= mx
                shot["stripes"].append({"label": label, "box": [fx0, fy0, fx1, fy1],
                                        "energy": e, "max": mx, "ok": ok})
                print(f"      stripes {label:10s} ({fx0:.2f},{fy0:.2f})-({fx1:.2f},{fy1:.2f}) "
                      f"energy {e} → {'ok' if ok else 'FAIL'} (max {mx})")
                if not ok:
                    problems.append(f"{vname}: stripes in '{label}', energy {e} > {mx}")

        # `flat` (a, b, tolerance): b carries more triangles than a (more instances) in at most
        # `tolerance` more draws - the draw count follows the meshes in play, not the plants.
        for a, b, tol in spec.get("flat", []):
            sa, sb = shots.get(a, {}), shots.get(b, {})
            if "draws" not in sa or "draws" not in sb:
                problems.append(f"{a}/{b}: no 'dump counters' line to compare draws")
                continue
            ok = sb["draws"] <= sa["draws"] + tol and sb["tris"] > sa["tris"]
            print(f"  flat {a} -> {b}: draws {sa['draws']} -> {sb['draws']} (tolerance +{tol}), "
                  f"tris {sa['tris']} -> {sb['tris']} -> {'ok' if ok else 'FAIL'}")
            if not ok:
                problems.append(f"{a} -> {b}: draws {sa['draws']} -> {sb['draws']} (tolerance +{tol}), "
                                f"tris {sa['tris']} -> {sb['tris']}: the draw count follows the instances")

        pairs = []
        for pair in spec["pairs"]:
            # (a, b, min_mean) or (a, b, min_mean, max_mean): the optional 4th
            # element is the most the pair may differ — "B looks like A".
            a, b, min_mean = pair[0], pair[1], pair[2]
            max_mean = pair[3] if len(pair) > 3 else None
            sa, sb = shots.get(a), shots.get(b)
            if not (sa and sb and "_pix" in sa and "_pix" in sb):
                continue
            if (sa["width"], sa["height"]) != (sb["width"], sb["height"]):
                problems.append(f"{a}/{b}: size differs")
                continue
            ds = diff_stats(sa["_pix"], sb["_pix"])
            judged = min_mean is not None or max_mean is not None
            ok = (min_mean is None or ds["mean_abs"] >= min_mean) and \
                 (max_mean is None or ds["mean_abs"] <= max_mean)
            verdict = "report" if not judged else ("ok" if ok else "FAIL")
            if verdict == "FAIL":
                bound = f"< {min_mean}" if min_mean is not None and ds["mean_abs"] < min_mean else f"> {max_mean}"
                problems.append(f"{a} vs {b}: mean |Δ| {ds['mean_abs']} {bound}")
            pairs.append({"a": a, "b": b, "min_mean": min_mean, "max_mean": max_mean,
                          "verdict": verdict, **ds})
            limits = ", ".join(s for s in (f"min {min_mean}" if min_mean is not None else "",
                                           f"max {max_mean}" if max_mean is not None else "") if s)
            print(f"  {a} vs {b}: mean |Δ| {ds['mean_abs']}, max {ds['max_abs']}, "
                  f"{ds['px_changed']} px changed, px>2 {ds['pct_px_over2']} %"
                  f"  → {verdict}{f' ({limits})' if limits else ''}")

        for p in problems:
            print(f"::error::{case}: {p}")
        if problems:
            report["failed"].append(case)
        report["cases"][case] = {
            "ok": not problems, "problems": problems, "pairs": pairs,
            "shots": {k: {kk: vv for kk, vv in s.items() if not kk.startswith("_")}
                      for k, s in shots.items()},
        }

    shutil.rmtree(outdir / "_homes", ignore_errors=True)
    (outdir / "metrics.json").write_text(json.dumps(report, indent=2))
    print(f"\nhe_vk_imagetests: {len(selected) - len(report['failed'])}/{len(selected)} case(s) passed"
          f"{' — failed: ' + ', '.join(report['failed']) if report['failed'] else ''}")
    return 1 if report["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
