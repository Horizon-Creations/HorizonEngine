#!/usr/bin/env python3
"""validate_embedded_shaders — compile-check the shaders that the C++ build never sees.

Most D3D/GL shaders in this engine are string literals compiled at RUNTIME
(D3DCompile / glCompileShader). A green `cmake --build` therefore proves nothing
about them, and both backends respond to a compile failure by logging once and
disabling the feature for the whole session — so a broken shader looks like
"the toggle does nothing", not like an error.

That is not hypothetical: `kGiShadowCSHLSL` shipped with an `[unroll]` loop that
FXC rejects (X3511 + X3500), which silently killed the ENTIRE GI stack on both
D3D backends — including D3D12's DXR path, which sits behind the software
pipeline's success check. See docs/backend-parity-plan.md §1.1.

This script extracts those strings, reassembles them exactly as the call sites do,
and runs the real compilers over them.

    python scripts/validate_embedded_shaders.py [--hlsl-only|--glsl-only|--msl-only]
                                                [--no-msl] [--require-msl] [-v]

Exit code 0 = every shader compiled. Non-zero = at least one failed, or a shader
string exists that no job covers (see COVERAGE below).

COVERAGE: every extracted string must be reachable by at least one compile job.
When someone adds a new shader string, this script FAILS with "not covered by any
job" until the table below is extended. That is deliberate — a validator that
silently ignores new shaders is worse than none, because it reads as a pass.

Tool discovery: fxc.exe from the Windows SDK, glslangValidator from the Vulkan SDK,
`xcrun -sdk macosx metal` from Xcode. Override with FXC / GLSLANG_VALIDATOR / METAL
env vars. A missing tool SKIPS that part with a clear message rather than failing
(so non-Windows / no-Vulkan-SDK / non-Mac checkouts work).

MSL is the same story: MetalRenderer.mm hands its `R"MSL(...)MSL"` strings to
newLibraryWithSource at runtime and logs + disables the feature on failure, while
the macOS build compiles the .mm as plain Objective-C++. Covered: every R"MSL(
literal in MetalRenderer.mm (kSkyFuncMSL spliced in at //#SKYFUNC# the way
injectSkyMSL() does). NOT covered: the inline @R"(...)" NSString shaders and
kParticleMSL, which use an untagged raw string. The CMake build target passes
--no-msl (the toolchain is an optional Xcode 26 component a dev Mac may lack);
CI's macOS job runs `--msl-only --require-msl -v`, where a missing toolchain or
zero compiled shaders FAILS, and a deliberately broken snippet must be rejected
first so a compiler invocation that swallows errors cannot read as a pass.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
RENDER = REPO / "src" / "HE_Rendering" / "src" / "Backends"
SKY_SOURCE = REPO / "src" / "HE_Rendering" / "include" / "HorizonRendering" / "SkyShaderSource.h"
# The world-scale landscape (Thema 326): kLandscapeVS / kLandscapeFS, GLSL 4.10 like the sky.
LANDSCAPE_SOURCE = REPO / "src" / "HE_Rendering" / "include" / "HorizonRendering" / "LandscapeShaderSource.h"

HLSL_SOURCES = {
    "HlslSources.h": RENDER / "D3D_Shared" / "HlslSources.h",
    "D3D11Renderer.cpp": RENDER / "D3D11" / "D3D11Renderer.cpp",
    "D3D12Renderer.cpp": RENDER / "D3D12" / "D3D12Renderer.cpp",
    # kSkyVSCrossHLSL, the VS in front of the cross-compiled sky PS.
    "SkyShaderSource.h": SKY_SOURCE,
    # kLandscapeHLSL (Thema 326): the hand port of the landscape shaders, one source for D3D11 and D3D12 (VSMain, PSMain).
    "LandscapeShaderSource.h": LANDSCAPE_SOURCE,
    # kFsr1EasuHLSL / kFsr1RcasHLSL (topic 356): FSR 1 on D3D11 and D3D12; they #include AMD's headers (FSR1_DIR below).
    "Fsr1Hlsl.h": RENDER / "D3D_Shared" / "Fsr1Hlsl.h",
    "ClusterSelectHlsl.h": RENDER / "D3D_Shared" / "ClusterSelectHlsl.h",
}
# AMD's FSR 1 headers. The renderers hand them to D3DCompile through an include handler (Fsr1Hlsl.h), fxc finds them
# here; every HLSL job gets the /I, the other strings include nothing.
FSR1_DIR = REPO / "src" / "HE_Rendering" / "vendor" / "fidelityfx-fsr1"
# kSkyFS + kSkyFuncGLSL moved to SkyShaderSource.h (Thema 78, Schritt 3): the
# GL sky is also what Vulkan/D3D11/D3D12 compile, behind kSkyVulkanPrelude.
# OpenGLRenderer::ReversedZSource (OpenGLRenderer.cpp): standard and reversed-Z camera-depth prelude, kept in step by hand.
GL_REVERSED_Z_PRELUDES = [
    ("std", "#define heGlNdcZ(d) ((d) * 2.0 - 1.0)\n#define heGlIsFar(d) ((d) >= 1.0)\n#define HE_GL_NEAR_NDC_Z (-1.0)\n"),
    ("revz", "#define HE_REVERSED_Z 1\n#define heGlNdcZ(d) (d)\n#define heGlIsFar(d) ((d) <= 0.0)\n#define HE_GL_NEAR_NDC_Z 1.0\n"),
]
GLSL_SOURCES = [RENDER / "OpenGL" / "OpenGLRenderer.cpp", SKY_SOURCE, LANDSCAPE_SOURCE]
CLUSTER_SELECT_COMP = REPO / "src" / "HE_Rendering" / "shaders" / "cluster_select.comp"
MSL_SOURCE = RENDER / "Metal" / "MetalRenderer.mm"
# kGlCluster*SsboBinding — the SSBO bindings the clustered kUnlitFS build defines.
MATERIAL_LIB_H = REPO / "src" / "HE_Rendering" / "include" / "material" / "MaterialShaderLibrary.h"

# Strings that are NOT standalone shaders — they are spliced into others and have
# no entry point of their own. kGiHeightfieldHLSL/GLSL have no entry point either,
# but unlike the others they are only ever compiled as part of the extra GiShadowCS/GiReflCS
# variants below (D3D11Renderer.cpp:3626, OpenGLRenderer.cpp:6719/6721) — the plain
# kGiShadowCSHLSL/kGiShadowCS job below does NOT exercise them, so leaving them out
# of a compile job entirely (just marking them "covered") would be the same mistake
# this script exists to catch.
PRELUDES = {"kGiTraversalHLSL", "kHizTestHLSL","kSkyFuncHLSL", "kGiTraversalGLSL", "kSkyFuncGLSL",
            "kSkyVulkanPrelude", "kSkyFuncMSL", "kGiHeightfieldHLSL", "kGiHeightfieldGLSL",
            "kLandscapeVulkanVertexPrelude", "kLandscapeVulkanFragmentPrelude", "kFsr1ShimGLSL"}

# FSR 1 on GL (topic 356, OpenGLRenderer.cpp fsr1Source): kFsr1ShimGLSL + AMD's ffx_a.h at //#FSR1_PRE#, ffx_fsr1.h at
# //#FFX_FSR1#. The headers are FSR1_DIR's above, the vendor directory he_fsr1 embeds them from (Fsr1::headerText).

# What each call site prepends before compiling. Mirrors the C++ verbatim:
#   D3D11Renderer.cpp:2309  std::string(kSkyFuncHLSL) + kSceneHLSL
#   D3D11Renderer.cpp:2802  std::string(kSkyFuncHLSL) + kSkyPSHLSL
#   D3D12Renderer.cpp       std::string(kGiTraversalHLSL) + kGiShadowCSHLSL (no heightfield)
#   D3D11Renderer.cpp:1679  std::string(kGiTraversalHLSL) + kGiProbeCSHLSL
#   OpenGLRenderer.cpp:6719 header + kGiTraversalGLSL + kGiHeightfieldGLSL + kGiShadowCS
#   OpenGLRenderer.cpp:6721 header + kGiTraversalGLSL + kGiHeightfieldGLSL + kGiReflCS
# D3D11's OWN kGiShadowCSHLSL call (D3D11Renderer.cpp:3626) additionally splices
# kGiHeightfieldHLSL between the two — see EXTRA_HLSL_CHECKS below, it is not a
# plain single-prelude job like the others.
HLSL_PRELUDE_OF = {
    "kGiShadowCSHLSL": "kGiTraversalHLSL",
    "kGiProbeCSHLSL": "kGiTraversalHLSL",
    "kGiReflCSHLSL": "kGiTraversalHLSL",
    "kSkyPSHLSL": "kSkyFuncHLSL",
    "kSkyPSHLSL12": "kSkyFuncHLSL",  # D3D12Renderer.cpp:1564 — D3D12's own sky PS copy
    "kSceneHLSL": "kSkyFuncHLSL",
    "kInstCullHLSL": "kHizTestHLSL",
    "kClusterSelectHLSL": "kHizTestHLSL",
}
# GL's kGiShadowCS and kGiReflCS both carry the heightfield prelude (OpenGLRenderer.cpp's
# m_giShadowCSProgram/m_giReflCSProgram link lines) — kGiReflCS's own hfClosestHit call
# (Thema 326 step 16: reflections against the tile landscape) needs hfMarch/hfBilinear from
# kGiHeightfieldGLSL, same as the shadow kernel's hfAnyHit does.
GLSL_PRELUDE_OF = {
    "kGiShadowCS": ["kGiTraversalGLSL", "kGiHeightfieldGLSL"],
    "kGiProbeCS": "kGiTraversalGLSL",
    "kGiReflCS": ["kGiTraversalGLSL", "kGiHeightfieldGLSL"],
}

# Entry point -> HLSL profile. Taken from the `compile(..., "<entry>", "<profile>", ...)`
# call sites in D3D11Renderer.cpp / D3D12Renderer.cpp.
HLSL_ENTRY_PROFILE = {
    "GiGBufVS": "vs_5_0", "GiGBufVSInstanced": "vs_5_0", "GiGBufPS": "ps_5_0",
    "GiProbeCS": "cs_5_0", "GiShadowCS": "cs_5_0", "GiReflCS": "cs_5_0",
    "PSLine": "ps_5_0", "VSLine": "vs_5_0",
    "PSMain": "ps_5_0", "VSMain": "vs_5_0",
    "VSMainInstanced": "vs_5_0", "VSMainSkinned": "vs_5_0", "VSDepth": "vs_5_0",
    "VSDepthInstanced": "vs_5_0",
    "PSPos": "ps_5_0", "VSPos": "vs_5_0", "VSPosInstanced": "vs_5_0",
    "PSSky": "ps_5_0", "VSSky": "vs_5_0", "VSSkyCross": "vs_5_0",
    "SSAOMain": "ps_5_0", "SSAOBlurMain": "ps_5_0",
    "UIPSMain": "ps_5_0", "UIVSMain": "vs_5_0",
    "PSPreviewMesh": "ps_5_0", "PSPreviewSkinned": "ps_5_0",  # kWorldPreviewPSHLSL
    "VSVelocity": "vs_5_0", "PSVelocity": "ps_5_0",            # kTaaVelocityHLSL
    "GBufPS": "ps_5_0",  # D3D11 + D3D12 kSceneHLSL: deferred G-buffer, built-in materials (Thema 150)
    "main": "ps_5_0",  # the common case; exceptions below
}

# `main` is not always a pixel shader. Keyed by (string name, entry) so the
# exception is explicit rather than a name-suffix guess.
#   D3D12Renderer.cpp:1295 / :3040 / :4079  compile(kFSTriangleVS, "main", "vs_5_0", ...)
HLSL_PROFILE_OVERRIDE = {
    ("kFSTriangleVS", "main"): "vs_5_0",
    ("kInstCullHLSL", "main"): "cs_5_0",  # HlslSources.h, compiled by D3D12Renderer.cpp and D3D11Renderer.cpp as ("main", "cs_5_0")
    ("kHizReduceHLSL", "main"): "cs_5_0",  # HlslSources.h, the depth pyramid of both
    ("kClusterSelectHLSL", "main"): "cs_5_0", # ClusterSelectHlsl.h, the cluster LOD select, compiled the same way
    ("kFoliageCullHLSL12", "main"): "cs_5_0",  # the foliage cull (gpu-driven step 25), compiled the same way
    ("kFoliageClusterHLSL12", "main"): "cs_5_0",  # the foliage clusters' cut (gpu-driven step 34), compiled the same way
}

GLSL_STAGE_BY_SUFFIX = [("VS", "vert"), ("FS", "frag"), ("CS", "comp")]


# Every "@WORD@" token below is a call-site splice point: the real C++ inserts something
# (numbers, a function body) before compiling, so the literal between R"TAG(...)TAG" is not
# valid shader source by itself. A compiler only needs *something syntactically valid* of the
# right shape, so each dummy below is NOT the real C++ output, just a stand-in with the same
# arity / signature.
#   @TRAINS@ (Thema 185, kUnderwaterCausticsHLSL/FS/MSL): HE::causticsWaveTrainsList() splices
#   twelve numbers (dirDeg, speed, length, steepness x 3 trains) — twelve plausible floats.
#   @SURF@ (Thema 205, OpenGLRenderer.cpp:5953 kUnderwaterCausticsFS only): splices
#   HE::underwaterSurfaceFunctions(SurfaceLang::GLSL) (UnderwaterSurfaceShared.h), which
#   defines heTrain()/heSurfaceH() — the caustics code below it calls heSurfaceH(), so the
#   splice must at least define matching GLSL functions, not just vanish.
PLACEHOLDER_DUMMIES = {
    "@TRAINS@": "225.0, 2.1, 38.0, 0.28, 140.0, 1.7, 19.0, 0.2, 315.0, 1.3, 9.0, 0.14",
    "@SURF@": (
        "float heTrain(vec2 xz, float dirDeg, float speed, float len, float steep, vec4 wv, vec4 sp)"
        " { return steep * sin(dirDeg + speed * sp.z + len + wv.x + xz.x + xz.y); }\n"
        "float heSurfaceH(vec2 xz, float groundDepth, vec4 wv, vec4 sp)"
        " { return groundDepth * wv.y * sp.x + heTrain(xz, 0.0, 0.0, 1.0, 0.0, wv, sp); }\n"
    ),
}
# The same functions in HLSL spelling (the D3D fog and caustics shaders carry @SURF@ too).
SURF_DUMMY_HLSL = (
    "float heTrain(float2 xz, float dirDeg, float speed, float len, float steep, float4 wv, float4 sp)"
    " { return steep * sin(dirDeg + speed * sp.z + len + wv.x + xz.x + xz.y); }\n"
    "float heSurfaceH(float2 xz, float groundDepth, float4 wv, float4 sp)"
    " { return groundDepth * wv.y * sp.x + heTrain(xz, 0.0, 0.0, 1.0, 0.0, wv, sp); }\n"
)
# Any "@WORD@" still present after the splices above is a NEW placeholder this script does not
# know about yet — report it clearly instead of handing the compiler a literal '@' to choke on
# (that is how this script itself first caught @SURF@: a bare "ERROR: '@' : unexpected token"
# with no hint which token or which shader).
UNHANDLED_PLACEHOLDER_RE = re.compile(r"@[A-Za-z][A-Za-z0-9_]*@")


def string_macros(src: str) -> dict[str, str]:
    """`#define NAME \\` followed by C string literal lines (HE_CLUSTER_MSL...): their concatenated text."""
    macros = {}
    for m in re.finditer(r'^#define\s+([A-Z_][A-Z0-9_]*)\s*\\\n((?:[ \t]*"(?:[^"\\]|\\.)*"[ \t]*\\?\n)+)', src, re.M):
        pieces = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(2))
        macros[m.group(1)] = "".join(bytes(x, "utf-8").decode("unicode_escape") for x in pieces)
    return macros


def extract(path: Path, tag: str) -> dict[str, str]:
    """All `kName = R"TAG( ... )TAG";` literals in one file, call-site tokens spliced, and string macros between two
    raw pieces (`)TAG" HE_CLUSTER_MSL R"TAG(`) expanded the way the compiler concatenates them."""
    src = path.read_text(encoding="utf-8", errors="replace")
    macros = string_macros(src)
    pat = r'(k[A-Za-z0-9]*)\s*=\s*R"' + tag + r'\((.*?)\)' + tag + r'";'
    joint = re.compile(r'\)' + tag + r'"\s*((?:[A-Z_][A-Z0-9_]*\s*)*)R"' + tag + r'\(')
    strings = {}
    for m in re.finditer(pat, src, re.S):
        body = joint.sub(lambda j: "".join(macros.get(n, "") for n in j.group(1).split()), m.group(2))
        for token, dummy in PLACEHOLDER_DUMMIES.items():
            if token == "@SURF@" and tag == "HLSL":
                dummy = SURF_DUMMY_HLSL
            body = body.replace(token, dummy)
        strings[m.group(1)] = body
    return strings


def unhandled_placeholders(strings: dict[str, str]) -> list[str]:
    problems = []
    for name, body in strings.items():
        leftover = sorted(set(UNHANDLED_PLACEHOLDER_RE.findall(body)))
        if leftover:
            problems.append(f"{name}: unreplaced placeholder(s) {', '.join(leftover)} "
                             f"— extend PLACEHOLDER_DUMMIES")
    return problems


def find_tool(env_var: str, names: list[str], hints: list[str]) -> str | None:
    if (p := os.environ.get(env_var)) and Path(p).exists():
        return p
    for n in names:
        if (w := shutil.which(n)):
            return w
    for hint in hints:
        base = Path(os.path.expandvars(hint))
        if not base.is_dir():
            continue
        for n in names:
            hits = sorted(base.rglob(n), reverse=True)  # newest SDK first
            if hits:
                return str(hits[0])
    return None


def run(cmd: list[str]) -> tuple[bool, str]:
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    except Exception as e:  # tool vanished / not executable
        return False, f"could not run {cmd[0]}: {e}"
    out = (r.stdout or "") + (r.stderr or "")
    # X3557 "loop only executes for 0 iteration(s)": FXC compiled, but dropped a loop it read as out of bounds (a ternary's dead arm
    # with a negative index did it to the D3D12 foliage cull's level loop: every plant stayed on level 0).
    return r.returncode == 0 and "X3557" not in out, out


# Call sites that splice MORE than the one prelude HLSL_PRELUDE_OF knows about — compiled as
# an extra job on top of the normal single-prelude one, so the extra variant is not just
# assumed to compile because the shared base string's default form does.
#   D3D11Renderer.cpp:3626: only D3D11's own GiShadowCS wires the landscape height field in
#   (kGiTraversalHLSL + kGiHeightfieldHLSL + kGiShadowCSHLSL); D3D12's copy stays plain.
EXTRA_HLSL_CHECKS = [
    ("kGiShadowCSHLSL", ["kGiTraversalHLSL", "kGiHeightfieldHLSL"], "GiShadowCS", "cs_5_0",
     "D3D11 + heightfield"),
    # D3D11's forms of the shared strings (D3D11Renderer.cpp: ensureClusterSelect, kPosHLSL11, kGiGBufHLSL11).
    ("kClusterSelectHLSL", ["#define HE_D3D11 1\n", "kHizTestHLSL"], "main", "cs_5_0", "D3D11"),
    ("kSSAOPosHLSL", ["#define HE_INSTANCE_ID INSTANCEIX\n"], "VSPosInstanced", "vs_5_0", "D3D11"),
    ("kGiGBufHLSL", ["#define HE_INSTANCE_ID INSTANCEIX\n"], "GiGBufVSInstanced", "vs_5_0", "D3D11"),
]


def check_hlsl(tmp: Path, verbose: bool) -> tuple[int, int, list[str]]:
    fxc = find_tool("FXC", ["fxc.exe", "fxc"],
                    [r"%ProgramFiles(x86)%\Windows Kits\10\bin", r"%ProgramFiles%\Windows Kits\10\bin"])
    if not fxc:
        print("  fxc not found (Windows SDK) — HLSL check SKIPPED")
        return 0, 0, []

    strings: dict[str, str] = {}
    origin: dict[str, str] = {}
    for tag, path in HLSL_SOURCES.items():
        if not path.exists():
            print(f"  !! missing source: {path}")
            return 0, 1, [f"missing {path}"]
        for name, body in extract(path, "HLSL").items():
            # D3D11 and D3D12 keep private copies of scene/sky/etc. under the same
            # name — key by file so both are checked, not just the last one seen.
            strings[f"{tag}:{name}"] = body
            origin[f"{tag}:{name}"] = name

    jobs, covered, failures = [], set(), unhandled_placeholders(strings)
    for key, body in strings.items():
        name = origin[key]
        if name in PRELUDES:
            covered.add(key)
            continue
        pre_name = HLSL_PRELUDE_OF.get(name)
        pre = ""
        if pre_name:
            match = [v for k, v in strings.items() if origin[k] == pre_name]
            if not match:
                failures.append(f"{key}: prelude {pre_name} not found")
                continue
            pre = match[0]
        f = tmp / (key.replace(":", "__").replace(".", "_") + ".hlsl")
        f.write_text(pre + body, encoding="utf-8")
        for entry, profile in HLSL_ENTRY_PROFILE.items():
            if re.search(r"[\w>\]]\s+" + entry + r"\s*\(", body):
                jobs.append((key, f, entry, HLSL_PROFILE_OVERRIDE.get((name, entry), profile)))
                covered.add(key)

    for name, prelude_names, entry, profile, label in EXTRA_HLSL_CHECKS:
        match = [v for k, v in strings.items() if origin[k] == name]
        if not match:
            failures.append(f"{name} ({label}): shader not found")
            continue
        pre, missing = "", None
        for p in prelude_names:
            if p.startswith("#"):   # a define the renderer puts in front
                pre += p
                continue
            pmatch = [v for k, v in strings.items() if origin[k] == p]
            if not pmatch:
                missing = p
                break
            pre += pmatch[0]
        if missing:
            failures.append(f"{name} ({label}): prelude {missing} not found")
            continue
        f = tmp / (f"{name}__{label}".replace(" ", "_").replace("+", "and") + ".hlsl")
        f.write_text(pre + match[0], encoding="utf-8")
        jobs.append((f"{name} ({label})", f, entry, HLSL_PROFILE_OVERRIDE.get((name, entry), profile)))

    for key in strings:
        if key not in covered:
            failures.append(f"{key}: not covered by any job — extend HLSL_ENTRY_PROFILE")

    ok_n = 0
    for key, f, entry, profile in jobs:
        ok, out = run([fxc, "/nologo", "/T", profile, "/E", entry, "/I", str(FSR1_DIR), "/Fo", os.devnull, str(f)])
        if ok:
            ok_n += 1
            if verbose:
                print(f"  ok   {key:44s} {entry:16s} {profile}")
        else:
            errs = [l.strip() for l in out.splitlines() if "error X" in l]
            failures.append(f"{key} / {entry} ({profile}):\n      " + "\n      ".join(errs[:3]))
            print(f"  FAIL {key:44s} {entry:16s} {profile}")
    return ok_n, len(failures), failures


def check_glsl(tmp: Path, verbose: bool) -> tuple[int, int, list[str]]:
    gv = find_tool("GLSLANG_VALIDATOR", ["glslangValidator.exe", "glslangValidator"],
                   [r"%VULKAN_SDK%\Bin", r"%VULKAN_SDK%\bin", r"C:\VulkanSDK"])
    if not gv:
        print("  glslangValidator not found (Vulkan SDK) — GLSL check SKIPPED")
        return 0, 0, []
    strings: dict[str, str] = {}
    for path in GLSL_SOURCES:
        if not path.exists():
            return 0, 1, [f"missing {path}"]
        strings.update(extract(path, "GLSL"))
    # OpenGL's form of the cluster selection (CMake embeds the file, OpenGLRenderer::EnsureClusterSelect swaps the #version line).
    strings["kClusterSelectCS"] = "#define HE_GL 1\n" + CLUSTER_SELECT_COMP.read_text(encoding="utf-8").split("\n", 1)[1]
    skyfunc = strings.get("kSkyFuncGLSL", "")
    ok_n, failures = 0, unhandled_placeholders(strings)
    fsr1_headers = [FSR1_DIR / "ffx_a.h", FSR1_DIR / "ffx_fsr1.h"]
    if all(p.exists() for p in fsr1_headers):
        fsr1_pre = strings.get("kFsr1ShimGLSL", "") + fsr1_headers[0].read_text(encoding="utf-8", errors="replace")
        fsr1_body = fsr1_headers[1].read_text(encoding="utf-8", errors="replace")
    else:
        fsr1_pre = fsr1_body = ""
        failures.append(f"FSR 1 headers missing in {FSR1_DIR}")

    # The Vulkan/D3D build of the GL sky, assembled like BuildSkyFragmentGLSL450()
    # (SkyShaderSource.h) and checked with Vulkan semantics (-V). The HLSL that
    # D3D11/D3D12 compile is emitted from this at runtime by SPIRV-Cross, so it
    # has no string here; tests/test_sky_shader.cpp runs FXC on it.
    prelude, sky_fs = strings.get("kSkyVulkanPrelude"), strings.get("kSkyFS")
    marker = "//#SKYFUNC#"
    if prelude is None or sky_fs is None or marker not in sky_fs:
        failures.append("kSkyFS (Vulkan build): kSkyVulkanPrelude / kSkyFS / marker not found")
    else:
        f = tmp / "gl__kSkyFS_vulkan.frag"
        f.write_text(prelude + skyfunc + sky_fs.split(marker, 1)[1], encoding="utf-8")
        ok, out = run([gv, "-V", "-S", "frag", "-o", os.devnull, str(f)])
        if ok:
            ok_n += 1
            if verbose:
                print(f"  ok   {'kSkyFS (Vulkan build)':44s} frag")
        else:
            errs = [l.strip() for l in out.splitlines() if "ERROR:" in l]
            failures.append("kSkyFS (Vulkan build):\n      " + "\n      ".join(errs[:3]))
            print(f"  FAIL {'kSkyFS (Vulkan build)':44s} frag")

    # The Vulkan build of the world-scale landscape (Thema 326): each stage's prelude replaces the GL declarations above the
    # //#LANDSCAPE_BODY# marker, assembled like BuildLandscapeVertexGLSL450() / BuildLandscapeFragmentGLSL450()
    # (LandscapeShaderSource.h) and checked with Vulkan semantics (-V). Both stages are LINKED as a pair (-l), so a block or
    # interface that differs between the two fails here and not on a driver.
    ls_marker = "//#LANDSCAPE_BODY#"
    ls_parts = {}
    for stage, pre_name, body_name in (("vert", "kLandscapeVulkanVertexPrelude", "kLandscapeVS"),
                                       ("frag", "kLandscapeVulkanFragmentPrelude", "kLandscapeFS")):
        pre, body = strings.get(pre_name), strings.get(body_name)
        if pre is None or body is None or ls_marker not in body:
            failures.append(f"{body_name} (Vulkan build): {pre_name} / {body_name} / marker not found")
            continue
        f = tmp / f"gl__{body_name}_vulkan.{stage}"
        f.write_text(pre + body.split(ls_marker, 1)[1], encoding="utf-8")
        ls_parts[stage] = f
        ok, out = run([gv, "-V", "-S", stage, "-o", os.devnull, str(f)])
        if ok:
            ok_n += 1
            if verbose:
                print(f"  ok   {body_name + ' (Vulkan build)':44s} {stage}")
        else:
            errs = [l.strip() for l in out.splitlines() if "ERROR:" in l]
            failures.append(f"{body_name} (Vulkan build):\n      " + "\n      ".join(errs[:3]))
            print(f"  FAIL {body_name + ' (Vulkan build)':44s} {stage}")
    if len(ls_parts) == 2:
        ok, out = run([gv, "-V", "-l", str(ls_parts["vert"]), str(ls_parts["frag"])])
        if ok:
            ok_n += 1
            if verbose:
                print(f"  ok   {'kLandscapeVS+FS (Vulkan build)':44s} link")
        else:
            errs = [l.strip() for l in out.splitlines() if "ERROR:" in l]
            failures.append("kLandscapeVS+FS (Vulkan build, linked):\n      " + "\n      ".join(errs[:3]))
            print(f"  FAIL {'kLandscapeVS+FS (Vulkan build)':44s} link")

    # The clustered GL 4.3 build of the three scene programs (Thema 117
    # Nachzug), assembled like SceneStageSource() in OpenGLRenderer.cpp: the
    # "#version 410 core" line of BOTH stages becomes 4.30 + HE_CLUSTERED + the
    # SSBO bindings from MaterialShaderLibrary.h. Linked as a pair (-l), so a
    # stage mismatch fails here and not first on a GL 4.3 driver.
    lib_h = MATERIAL_LIB_H.read_text(encoding="utf-8", errors="replace") if MATERIAL_LIB_H.exists() else ""
    binds = {k: re.search(r"kGlCluster" + k + r"SsboBinding\s*=\s*(\d+)", lib_h) for k in ("Lights", "Grid", "Index")}
    unlit_fs = strings.get("kUnlitFS")
    if unlit_fs is None or not all(binds.values()):
        failures.append("kUnlitFS (clustered GL 4.30): kUnlitFS or kGlCluster*SsboBinding not found")
    elif "#ifdef HE_CLUSTERED" not in unlit_fs:
        failures.append("kUnlitFS (clustered GL 4.30): no HE_CLUSTERED branch — the job checks nothing")
    else:
        header = ("#version 430 core\n#define HE_CLUSTERED 1\n"
                  f"#define HE_CL_LIGHTS_BINDING {binds['Lights'].group(1)}\n"
                  f"#define HE_CL_GRID_BINDING {binds['Grid'].group(1)}\n"
                  f"#define HE_CL_INDEX_BINDING {binds['Index'].group(1)}\n")

        def clustered(src: str) -> str:
            return src.replace("#version 410 core\n", header, 1)

        fs = tmp / "gl__kUnlitFS_clustered.frag"
        fs.write_text(clustered(unlit_fs.replace("//#SKYFUNC#", skyfunc)), encoding="utf-8")
        for vs_name in ("kUnlitVS", "kSkinnedVS", "kInstancedVS"):
            label = f"{vs_name}+kUnlitFS (clustered GL 4.30)"
            vs_body = strings.get(vs_name)
            if vs_body is None:
                failures.append(f"{label}: {vs_name} not found")
                continue
            vs = tmp / f"gl__{vs_name}_clustered.vert"
            vs.write_text(clustered(vs_body), encoding="utf-8")
            ok, out = run([gv, "-l", str(vs), str(fs)])
            if ok:
                ok_n += 1
                if verbose:
                    print(f"  ok   {label:44s} link")
            else:
                errs = [l.strip() for l in out.splitlines() if "ERROR:" in l]
                failures.append(f"{label}:\n      " + "\n      ".join(errs[:3]))
                print(f"  FAIL {label:44s} link")

    for name, body in strings.items():
        if name in PRELUDES:
            continue
        stage = next((s for suf, s in GLSL_STAGE_BY_SUFFIX if name.endswith(suf)), None)
        if stage is None:
            failures.append(f"{name}: not covered — no VS/FS/CS suffix, extend GLSL_STAGE_BY_SUFFIX")
            continue
        pre_names = GLSL_PRELUDE_OF.get(name)
        if isinstance(pre_names, str):
            pre_names = [pre_names]
        src = "".join(strings.get(p, "") for p in pre_names) + body if pre_names else body
        src = src.replace("//#SKYFUNC#", skyfunc)          # injectSkyFunc (OpenGLRenderer.cpp:4095)
        src = src.replace("//#FSR1_PRE#", fsr1_pre).replace("//#FFX_FSR1#", fsr1_body)   # fsr1Source
        if "#version" not in src:
            src = "#version 430 core\n" + src               # the compute call sites' header
        # Camera-depth readers get OpenGLRenderer::ReversedZSource's prelude after #version: both variants are compiled.
        variants = [("", src)]
        if re.search(r"heGlNdcZ|heGlIsFar|HE_GL_NEAR_NDC_Z|HE_REVERSED_Z", src):
            eol = src.index("\n", src.index("#version")) + 1
            variants = [(f" {tag}", src[:eol] + pre + src[eol:]) for tag, pre in GL_REVERSED_Z_PRELUDES]
        for tag, vsrc in variants:
            f = tmp / f"gl__{name}{tag.strip()}.{stage}"
            f.write_text(vsrc, encoding="utf-8")
            ok, out = run([gv, "-S", stage, str(f)])
            if ok:
                ok_n += 1
                if verbose:
                    print(f"  ok   {name + tag:44s} {stage}")
            else:
                errs = [l.strip() for l in out.splitlines() if "ERROR:" in l]
                failures.append(f"{name}{tag} ({stage}):\n      " + "\n      ".join(errs[:3]))
                print(f"  FAIL {name + tag:44s} {stage}")
    return ok_n, len(failures), failures


def find_metal() -> tuple[list[str] | None, str]:
    """The metal compiler as an argv prefix plus its version line, or None and why."""
    if (p := os.environ.get("METAL")) and Path(p).exists():
        cmd = [p]
    elif shutil.which("xcrun"):
        cmd = ["xcrun", "-sdk", "macosx", "metal"]
    else:
        return None, "xcrun not found (no Xcode)"
    # Xcode 26 ships `metal` as a separate component: xcrun still resolves the shim,
    # but running it fails ("missing Metal Toolchain"). So probe by running it.
    ok, out = run(cmd + ["--version"])
    lines = out.strip().splitlines()
    if not ok:
        return None, lines[-1] if lines else "metal --version failed"
    return cmd, lines[0] if lines else "?"


def check_msl(tmp: Path, verbose: bool, require: bool) -> tuple[int, int, list[str]]:
    metal, info = find_metal()
    if not metal:
        if require:
            return 0, 1, [f"MSL check required but no metal compiler: {info}"]
        print(f"  metal compiler not available ({info}) — MSL check SKIPPED")
        return 0, 0, []
    print(f"  {' '.join(metal)}: {info}")
    if not MSL_SOURCE.exists():
        return 0, 1, [f"missing {MSL_SOURCE}"]

    def compile_msl(stem: str, src: str) -> tuple[bool, str]:
        f = tmp / f"mtl__{stem}.metal"
        f.write_text(src, encoding="utf-8")
        return run(metal + ["-c", str(f), "-o", str(tmp / f"mtl__{stem}.air")])

    # Negative control: if this compiles, a pass below proves nothing.
    ok, _ = compile_msl("negative_control",
                        "#include <metal_stdlib>\nkernel void k() { this_is_not_msl; }\n")
    if ok:
        return 0, 1, ["MSL negative control COMPILED — the metal invocation checks nothing"]
    print("  negative control rejected, as it must be")

    strings = extract(MSL_SOURCE, "MSL")
    strings.update(extract(LANDSCAPE_SOURCE, "MSL"))     # kLandscapeMSL, the hand port of the landscape GLSL
    skyfunc = strings.get("kSkyFuncMSL")
    marker = "//#SKYFUNC#"
    ok_n, failures = 0, unhandled_placeholders(strings)
    for name, body in strings.items():
        if name in PRELUDES:
            continue
        if marker in body:                                  # injectSkyMSL()
            if skyfunc is None:
                failures.append(f"{name}: kSkyFuncMSL not found for {marker}")
                continue
            body = body.replace(marker, skyfunc, 1)
        ok, out = compile_msl(name, body)
        if ok:
            ok_n += 1
            if verbose:
                print(f"  ok   {name:44s} metal")
        else:
            errs = [l.strip() for l in out.splitlines() if "error:" in l] or out.splitlines()[:3]
            failures.append(f"{name} (metal):\n      " + "\n      ".join(errs[:3]))
            print(f"  FAIL {name:44s} metal")
    if require and ok_n == 0 and not failures:
        failures.append("MSL check required but 0 shaders compiled")
    return ok_n, len(failures), failures


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hlsl-only", action="store_true")
    ap.add_argument("--glsl-only", action="store_true")
    ap.add_argument("--msl-only", action="store_true")
    ap.add_argument("--no-msl", action="store_true", help="skip the Metal part")
    ap.add_argument("--require-msl", action="store_true",
                    help="no metal compiler, or 0 compiled MSL shaders, is a failure")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    only = args.hlsl_only or args.glsl_only or args.msl_only

    total_ok, all_failures = 0, []
    with tempfile.TemporaryDirectory(prefix="he_shadercheck_") as td:
        tmp = Path(td)
        if not only or args.hlsl_only:
            print("HLSL (D3D11/D3D12, runtime-compiled via D3DCompile):")
            ok, _, f = check_hlsl(tmp, args.verbose)
            total_ok += ok
            all_failures += f
            print(f"  {ok} compiled, {len(f)} failed")
        if not only or args.glsl_only:
            print("GLSL (OpenGL, runtime-compiled via glCompileShader):")
            ok, _, f = check_glsl(tmp, args.verbose)
            total_ok += ok
            all_failures += f
            print(f"  {ok} compiled, {len(f)} failed")
        if (not only or args.msl_only) and not args.no_msl:
            print("MSL (Metal, runtime-compiled via newLibraryWithSource):")
            ok, _, f = check_msl(tmp, args.verbose, args.require_msl)
            total_ok += ok
            all_failures += f
            print(f"  {ok} compiled, {len(f)} failed")

    if all_failures:
        print(f"\n{len(all_failures)} PROBLEM(S) — these shaders would silently disable "
              f"their feature at runtime:\n")
        for f in all_failures:
            print(f"  * {f}")
        return 1
    print(f"\nAll {total_ok} embedded shaders compile.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
