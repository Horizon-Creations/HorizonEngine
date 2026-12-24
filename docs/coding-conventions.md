# Horizon Engine — Coding Conventions

> Settled during the 2026-07 rework (`docs/rework-audit-2026-07.md` §5, "Benennungs-
> Inkonsistenzen"). This file is the *decision record*: the audit found the same idea
> spelled three ways in one class, so the conventions below were picked and then applied
> mechanically. Read this before writing new code or starting a rename.

Every rule is grounded in a real place in this tree. Line numbers were verified on
2026-07-31; if one has drifted, grep for the quoted text.

---

## 1. Namespaces — `HE` for anything new

New types, functions and constants go in `namespace HE` (or a nested one such as
`HE::graph`, `HE::impl`, `HE::hccg`). `HE::Window`
(`src/HE_Core/include/Window/Window.h:11` + `:26`) is what the target state looks like.

The existing global-namespace stock migrates **gradually** — do not bulk-move it as a
side effect of unrelated work.

### Already moved

| Symbol | Now | Sites updated |
|---|---|---|
| `File`, `Folder` | `HE::File`, `HE::Folder` (`Diagnostics/DiagnosticsStructs.h`) | 53 call sites, 4 files |
| `ScriptLanguage`, `scriptLanguageFromPath` | `HE::…` (`Scripting/ScriptTypes.h`) | 59 call sites, 8 files |
| `toString`, `projectScriptLanguageFromString`, `cppIdentifier` | `HE::tools::…` (`HE_Tools/src/FileOps/ProjectManager.h`) | 12 call sites + 3 decls/3 defs, 3 files |

Notes on those three, because the *reasons* generalise:

- **`File`/`Folder` were the urgent ones.** Maximally generic names at global scope in a
  codebase where nearly every TU also sees `<filesystem>`. They are plain structs with no
  export decoration, so moving them broke no ABI.
- **`ScriptLanguage` was previously recorded here as "pinned to global scope on
  purpose".** That was reversed deliberately. The recorded hazard — "an
  `HE::ScriptLanguage` would silently shadow it for code inside `namespace HE`" — is an
  argument against *duplicating* it, not against *moving* it: the shadowing is only
  possible while both spellings exist, so relocating it is precisely what removes the
  hazard. The enum's *values* are what the `CHUNK_SLNG` byte and script instance ids
  bake in; the *name* reaches no file, so no user data moved. The rename was also
  self-verifying — with only one spelling in the tree, any missed call site is a hard
  compile error rather than a silent misbind.
- **Only `toString`/`cppIdentifier` moved out of `ProjectManager.h`, not the whole
  header.** They went to `HE::tools`, not plain `HE`, on purpose: a generic `toString`
  dropped into the broad `HE` namespace would just re-create a milder version of the same
  problem. `ProjectManager`, `ProjectData`, `ExportProfile`, `ProjectPreset` and
  `ProjectScriptLanguage` are specific enough to stay global for now.
  `projectScriptLanguageFromString` came along because it is `toString`'s documented
  inverse — splitting a documented pair across two namespaces is worse than either end
  state.

### Still outstanding at global scope

All four are **`HE_API`-exported** — i.e. `__declspec(dllexport)` on Windows,
`visibility("default")` elsewhere (`src/HE_Core/include/Types/Defines.h:5–10`). Moving
any of them changes its mangled name, and a hot-loaded `GameLogic` library resolves its
undefined symbols against the host at load time, so out-of-repo game code that touches
them would break at load, not at compile. **That is an API-break decision for the project
owner, not a cleanup** — do not fold it into a rename pass.

| Symbol | Declared at | Footprint |
|---|---|---|
| `ThreadPool` | `JobSystem/JobSystem.h:13` | 3 files, 14 hits |
| `EventBus` | `Events/EventBus.h:58` | 3 files, 40 hits |
| `Input` | `Application/Input.h:12` | 33 files, 119 hits |
| `Logger` | `Diagnostics/Logger.h:6` | 45 files, 478 `Logger::` call sites |

`ThreadPool` and `EventBus` are small enough to do in one sitting the moment the export
question is settled — they are blocked on the decision, not on the work. `Input` is the
one where the collision risk is already real rather than theoretical: `EditorCamera.h:20`
declares a *second* `struct Input` (nested, so it does not currently collide) purely
because the name was taken. `Logger` is the largest by an order of magnitude; if it ever
moves, consider introducing a logging macro first so the call sites stop naming the type
at all.

---

## 2. Data members — `m_`

Private data members use `m_`. **Not** a trailing `_`, **not** bare. The audit's poster
child was `HorizonWorld`, which had `registry_` sitting directly next to
`m_hierarchyDirty`; it now reads consistently
(`src/HE_Scene/include/HorizonScene/HorizonWorld.h:149` + `:151`).

**Public fields are left alone.** Commit `c993482` renamed private members only, because
a public field may belong to a serialised struct or to the game-facing API — renaming it
is an ABI/format change, not a style change. That distinction is the rule, not an
oversight.

Status: **all six modules are clean.** The only trailing-underscore declarations a grep
still finds anywhere in the first-party tree are `ddx_`/`ddy_` at
`src/HE_Rendering/src/Backends/D3D_Shared/HlslSources.h:213–214` — and those are HLSL
locals inside a shader string, not C++ members. See §7.

---

## 3. File-local statics in the editor — `s_`

Editor translation units use `s_` for file-local statics, not `g_` (e.g.
`src/HE_Editor/ContentBrowserPanel.cpp:53`, `static bool s_quietContentRefresh`).
First-party `src/HE_Editor` is now at **zero** `g_` identifiers.

> ⚠️ `grep -rn '\bg_' src/HE_Editor/` still returns ~890 hits. **Every one of them is in
> `src/HE_Editor/vendor/imgui`.** See §8.2 — that tree is off-limits.

---

## 4. Casing

- **Types**: `PascalCase`.
- **Methods**: `camelCase` by default (`EngineProfiler::beginScope`,
  `InputMapping::mapAction`).
- **The renderer backend surface is `PascalCase`** — the `IRenderer` virtuals and every
  backend override of them: `virtual void Initialize(...)`
  (`src/HE_Core/include/Renderer/IRenderer.h:81`), `SetGISettings` (`:195`). That part
  holds everywhere.
  **Backend *private helpers* are NOT settled, and the code does not follow one rule.**
  Counting the private member functions declared in each backend header:

  | Header | PascalCase | camelCase |
  |---|---:|---:|
  | `OpenGL/OpenGLRenderer.h` | 63 | 1 |
  | `Metal/MetalRenderer.h` | 69 | 6 |
  | `Vulkan/VulkanRenderer.h` | 4 | 77 |
  | `D3D11/D3D11Renderer.h`, `D3D12/D3D12Renderer.h` | 1 each | 0 |

  So Vulkan is camelCase and everything else is PascalCase, and even Vulkan is mixed
  (`DrawScene`, `EncodeShadowMap`, `BuildGIBlas`, `GetOrBuildMaterialPipeline` sit in its
  `private:` block). This file previously asserted "backend *private helpers* stay
  `camelCase`, `VulkanRenderer.h` shows the split cleanly" — that was true of one header
  out of five and is corrected here rather than acted on. Unifying means renaming 84
  methods (→ PascalCase) or 138 (→ camelCase) plus every call site, and three of the five
  backends **cannot be compiled on the machine this tree is developed on** (D3D11/D3D12
  are Windows-only, Vulkan needs an SDK) — and Vulkan alone holds 77 of the 84 camelCase
  declarations. A mechanical rename there is unverifiable short of CI. Per §8.6
  that is a reason not to start, not a reason to half-start. **Convention for NEW backend
  private helpers: match the file you are editing.**
- **The `Application` subclass surface is `PascalCase`** — the same reasoning that keeps
  the `IRenderer` virtuals PascalCase, applied to a second class. `Run`/`Quit` and the
  subclass hooks
  `GetConfig`/`OnInit`/`OnEvent`/`OnRender`/`OnShutdown`/`CreateRenderer`
  (`src/HE_Core/include/Application/Application.h:51–75`) sit right next to camelCase
  accessors — `window()`, `gameLoop()`, `setWorld()`, `isRunning()`, `setMaxFps()`
  (`:78–104`). That looks like drift, and it was flagged as such, but renaming it is a
  **source break for users**: `Application` is `HE_API`-exported, `Run` is what a game's
  `main()` calls (`src/HE_Game/src/main.cpp:7`), and the `On*` hooks are `override`n by
  out-of-repo game code that this repo cannot grep (§8.4). The accessors stay camelCase
  because they are *called* by subclasses, not overridden. (This bullet used to cite
  `VulkanRenderer.h` as the model of that split; see the table above for why that citation
  was withdrawn — the *overridden-vs-called* distinction is what carries the rule, not any
  backend header.)
- **Compile-time constants**: `k` + `PascalCase` (~204 in the tree), e.g.
  `kMatMaxGraphTextures` at `src/HE_Core/include/MaterialGraph/MaterialGraph.h:290`.

Deliberate non-conversions from the 2026-07 rework that are *not* naming decisions — the
`ScriptApi` → `HE::api` inversion, and the component (de)serialisation symmetry — are
recorded in `docs/rework-2026-07-deferrals.md`, which links back to this entry.

---

## 5. Acronyms stay upper-case — `GI`, not `Gi`

`GI`, `UI`, `UUID`, `SSAO`, `HDR`, `LOD` keep all their letters capitalised.

What triggered the rule: the same DDGI constant was spelled `kGIProbeSpacing` in the
Metal backend and `kGiProbeSpacing` in the GL/Vulkan/D3D ones. Class-scoped, so nothing
collided and nothing was broken — but four backends named one value two ways. Now
unified on `kGIProbeSpacing`
(`src/HE_Rendering/include/Backends/Metal/MetalRenderer.h:619`,
`.../OpenGL/OpenGLRenderer.h:696`, `.../Vulkan/VulkanRenderer.h:602`).

**Deferred, deliberately (1) — the Vulkan backend's private methods.** `VulkanRenderer.h`
still spells 16 private helpers `Gi`, not `GI`: `buildGiHwBlas`, `buildGiTlas`,
`createGiHwBuffer`, `createGiHwPipelines`, `createGiPipelines`, `createGiTargets`,
`destroyGiAccel`, `destroyGiHwBlas`, `destroyGiHwBuffer`, `destroyGiProbeAtlas`,
`destroyGiTargets`, `ensureGiProbeAtlas`, `ensureGiProbeGrid`, `runGi`,
`updateGiAccel`, `uploadGiBuffer`. These
are class-scoped, so nothing collides. They are left alone for the same reason the
private-helper *casing* is left alone in §4 — the Vulkan backend does not compile on the
machine this tree is developed on, so a mechanical rename there is unverifiable outside
CI. The rule above still governs anything **new**.

**Deferred, deliberately (2) — the CPU BVH family:** `HE::GiBvh`, `GiBvhNode`,
`GiBvhTriangle` (`src/HE_Rendering/include/HorizonRendering/GiBvh.h:40`, `:24`, `:34`) —
still `Gi`-spelled. Renaming the type wants the *file* renamed too, which drags in
`src/HE_Rendering/CMakeLists.txt:282`, `tests/CMakeLists.txt:70`, `tests/test_gi_bvh.cpp`
and eleven backend sources. Correct call, and the reason it is worth writing down: a
cosmetic rename whose blast radius reaches the build files is not cosmetic.

**Not deferred — simply not yet done, and the bulk of what is left.** The two entries
above are the *named* exceptions, but they are not the only violations, and this rule
should not be read as "everything else is clean". Roughly 25 further identifiers still
lowercase an acronym, including in files this rework itself created:

- `Ssao`: `SsaoKernel.{h,cpp}`, `kSsaoKernelSize`, `kSsaoNoiseTileSize`,
  `kSsaoNoiseCount`, and `m_uSsao*` across all five backends (~8 files).
- `Uuid`: `sceneUuidForPath`, `jsonToUuid`, `pathToUuid`, `startupSceneUuid`,
  `projectUuidBytes`, `levelScriptKeyForUuid` (~12 files in HE_Core / HE_Scene /
  HE_Game, several of them in public headers — so these are an API break, not a
  cosmetic edit).
- `Hdr` / `Lod`: `skyHdrPso`, `debugHdrPso`, `m_skinnedHdrPSO`, `newLod`.

These are listed rather than fixed because a sweep touching public headers belongs in
its own change with its own review, not tacked onto a naming pass. The rule above
governs anything **new**; when you touch one of these files for another reason,
renaming the identifiers you are already editing is welcome.

Watch the shader boundary either way — `kOctSize` at
`src/HE_Rendering/src/Backends/D3D_Shared/HlslSources.h:732` carries a "must match the
host's `kGIProbeOctSize`" comment, so host and shader move together or not at all (§7).

---

## 6. Comments — English, and say *why*

**Language: English.** Two German remnants are known and should be converted when the
surrounding code is next touched: `src/HE_Editor/EditorApplication.cpp:1118` and
`src/HE_Core/include/Diagnostics/GlobalState.h:64`. ("Möller-Trumbore" is a surname, not
a remnant.)

**House style: explain the reason, not the mechanics.** A comment that restates the code
is noise; a comment that records *why the code is shaped this way* — especially when the
shape came from a bug — is the thing that survives. The audit called this the codebase's
strongest asset. Keep it up. Two representative examples:

- `src/HE_Core/include/MaterialGraph/MaterialGraph.h:292–298` — explains why surplus
  material parameters are baked as literals, and states the bug that motivated it: the
  layout used to be clamped only *after* emission, so the generated shader read
  `heParams.v[16]` out of bounds.
- `src/HE_Core/include/UIWidget/UIElements.h:67–70` — explains the auto-size rule and
  closes with "this is why bumping FontSize used to clip the text — the box stayed
  200×30."

When you fix a bug, leave the *why* behind in a comment. When you delete code, don't
leave the comment that described it.

---

## 7. Not covered by any rename convention: external formats

Everything above governs **C++ identifiers**. Strings that reach a file the user keeps
are a **format**. Renaming a symbol is safe; renaming a format breaks user data, usually
silently, usually only noticed weeks later.

Treat as external:

- **Serialised type/node names.** `src/HE_Core/src/HorizonCode/HorizonCode.cpp:281–294`
  is a boxed warning above `nodeDisplayName`: node types are written to disk as their
  *display name*, so renaming one makes every saved graph containing it unreadable — the
  node is dropped on load and its links go with it. `"Array Add"` → `"Array Append"`
  already cost exactly that, and survives only via `kLegacyNodeNames` (`:801`). **If you
  rename a node, add the old string to that table in the same commit.**
- **JSON keys.** `Node::hasArg` (`src/HE_Core/include/HorizonCode/HorizonCode.h:182`) has
  a misleading name — on `EngineCall` nodes it means "isExec". It was deliberately *not*
  renamed in `c993482`, because it is also the JSON key at `HorizonCode.cpp:830` (write)
  and `:911` (read). The double meaning is resolved with local aliases at the use sites
  instead.
- **Persisted config keys.** `src/HE_Editor/EditorApplication.cpp:651–661`: the key
  `"KeepCPUAssetsInfoAcknoleged"` was misspelled. The C++ member was corrected; the read
  path still reads the old spelling first and feeds it in as the default for the new one,
  so users who already dismissed the dialog don't get it back. That fallback is load-
  bearing — the comment says so explicitly.
- **ImGui window titles.** The title string is the docking id in `imgui.ini`. Rename the
  *label* and pin the *id* after `###`: `src/HE_Editor/EditorUI.cpp:1363–1374` renames
  the panel to "Landscape" while keeping `###Quick Settings`, so saved layouts and
  `DockBuilderDockWindow("Quick Settings")` still resolve.
- **Even whitespace.** `src/HE_Core/include/GraphCommon/GraphJson.h:94–101`: some graph
  types dump compact, some pretty, and this is deliberately *not* unified — the
  incremental packer reuses pack entries by hashing the asset blob, so flipping a dump
  style would invalidate every affected asset in every project's pack cache.
- **Shader source strings.** Identifiers inside embedded GLSL/HLSL/MSL are not C++ and
  are not yours to restyle. `HlslSources.h:213–214` declares `ddx_`/`ddy_` inside the
  `kSSAOHLSL` raw string (`:180`) — those are the *only* trailing-underscore
  "members" a naive grep still finds anywhere in the first-party tree, and touching them
  would be editing a shader. Separately, uniform names are string-coupled across the
  host/shader boundary: renaming one means changing the shader text *and* the host lookup
  in the same commit.

**Rule of thumb:** if the string can reach a `.hescene`, `.hasset`, `.hpak`, `.heproj`,
`config.json` or `imgui.ini`, it is a format. Leave it, or migrate it with a compat read.

---

## 8. How to apply a rename safely in this repo

This is the part that repeatedly went wrong. Work the list.

1. **Grep the whole repo, not the module.** Tests, scripts, docs and CMake files bind to
   these names too — `src/HE_Rendering/CMakeLists.txt` and `tests/CMakeLists.txt` both
   list source files by name, so a file rename that stops at `src/` does not build:
   ```sh
   grep -rn '\bOldName\b' src tests scripts docs CopilotDocs \
     --include='*.h' --include='*.cpp' --include='*.mm' \
     --include='*.py' --include='*.md' --include='CMakeLists.txt' \
   | grep -v '/vendor/' | grep -v '/glm/'
   ```
   Two things about that command:
   - **Name the directories; do not grep `.`.** `.claude/worktrees/` holds full checkouts
     of *other branches* (git-excluded, so they are easy to forget). Hits in there are
     stale, must not be edited, and will make a finished rename look half-done — this
     happened while writing this file.
   - In zsh, quote the `--include` globs or the shell tries to expand them.

2. **Never edit vendored trees**, and expect them to pollute your greps with generic
   identifiers: `src/HE_Core/vendor`, `src/HE_Scene/vendor`, `src/HE_Editor/vendor`,
   `src/HE_Tools/vendor`, `src/HE_Rendering/glm`. The `g_` case in §3 is the cautionary
   example — 890 of 890 hits were vendored ImGui.

3. **Search for the name in strings, separately.** `grep -rn '"OldName"'` and check
   whether the hit reaches a file. If it does, go to §7: either don't rename, or rename
   *and* add the compat read in the same commit.

4. **Check whether it is exported.** `HE_API`, `HE_TOOLS_API`, `HE_GAME_API` mean
   out-of-repo game code or tooling may bind to the symbol even when the in-repo call
   sites are all visible. Renaming is then an API break — say so out loud rather than
   assuming the grep was complete.

5. **Syntax-check everything you touched** — do *not* run `cmake --build` or `ctest` for
   this; they serialise on the one shared build tree and take minutes:
   ```sh
   python3 scripts/he_syntax.py <file.cpp> [<file.mm> ...]
   ```
   Every file must print `OK`. A brand-new `.cpp` prints `NO-TARGET` (the build tree
   predates the `CMakeLists` edit) — check those by hand against the owning target's
   `build/.../flags.make`. Headers have no TU: pass a `.cpp` that includes them.

6. **All or nothing.** If a rename turns out larger or riskier than it looked, revert
   *that one rename* and record it as deferred with the reason. A partially applied
   rename — some call sites updated, some not, or the symbol renamed but its serialised
   twin left behind — is the worst possible outcome, worse than not starting.

---

## 9. Build profile and developer features: `HE_BUILD_PROFILE_*`, `HE_FEATURE_*`

Settled 2026-10-18 (Thema 211 step 2, survey `docs/export-sdk-compile-defs-2026-10-18.md` A.1).
An exported game built from the SDK must not *contain* developer code; a runtime flag can
only hide it. So the profile is a compile definition.

| Name | Where | Meaning |
|---|---|---|
| `HE_BUILD_PROFILE` = `dev` \| `release` | CMake cache, `cmake/HorizonBuildProfile.cmake` | the tree's profile, default `dev` |
| `he_target_build_profile(<t> [PUBLIC\|PRIVATE\|INTERFACE] [PROFILE p] [FEATURES N=0\|1 ...])` | same file | gives a target the definitions below |
| `HE_BUILD_PROFILE_DEV`, `HE_BUILD_PROFILE_RELEASE` | `src/HE_Core/include/Platform/BuildProfile.h` | always both defined, one is 1 |
| `HE_FEATURE_<NAME>` | same header | one switch per developer feature, 0 or 1 |
| `HE_DEV_ONLY(...)`, `HE_RELEASE_ONLY(...)` | same header | one statement only in that profile |
| `HE::kDevBuild`, `HE::kReleaseBuild`, `HE::kBuildProfileName` | same header | values, e.g. the start-up log |

**Why not `HE_PROFILE_DEV`** (the placeholder in the topic): `HE_PROFILE_*` already is the
profiler's family, as macros (`HE_PROFILE_SCOPE_N`, 92 uses) and as environment variables
(`HE_PROFILE_CAPTURE`). A grep for one would keep finding the other.

The features (default: 1 in dev, 0 in release), from survey A.1:

| Switch | Covers |
|---|---|
| `HE_FEATURE_DEV_HOTKEYS` | the game's V and F10 (today `HE_GAME_DEV_HOTKEYS` OR hcfg `devTools`) |
| `HE_FEATURE_PROFILER_CAPTURE` | F9 capture, `HE_PROFILE_*` / `HE_CAPTURE_*` / `HE_PERF_*` automation |
| `HE_FEATURE_TEST_HOOKS` | `HE_HIDDEN_WINDOW`, `HE_EXIT_AFTER_FRAMES`, `HE_DUMP_*`, `HE_BACKGROUND_FPS`, `HE_NO_SPLASH`, `HE_SPLASH_DUMP`, `HE_SPLASH_LOG_ONLY` |
| `HE_FEATURE_ENV_OVERRIDES` | `HE_CONFIG_DIR`, `HE_LOG`, `HE_PHYSICS_*`, `HE_PROPAGATE_FULL` |

Rules:

- **`#if`, never `#ifdef`.** Every macro is defined as 0 or 1; `#ifdef HE_BUILD_PROFILE_RELEASE`
  is true in dev too. A misspelt `#if HE_FEATURE_X` is silently 0 unless the target
  compiles with `-Wundef` (no target does yet). A block uses `#if HE_FEATURE_X` when one feature covers it and
  `#if HE_BUILD_PROFILE_DEV` only for dev code no switch describes. `if constexpr (HE::kDevBuild)`
  does not remove code: the discarded branch still has to compile.
- **One profile per link unit.** Dev code also lives in the engine libraries (F9 in
  `Application.cpp`, `HE_HIDDEN_WINDOW` in `Window.cpp`), so a release game needs
  release-built libraries. Decision: the SDK ships **one library set per profile**, each
  from its own build tree with `-DHE_BUILD_PROFILE=...` (like `HE_RUNTIME_FLAVOR`), not a
  runtime switch. An engine library gets the definitions `PUBLIC`, so whatever links it
  compiles its headers the same way. `PROFILE` other than the tree's is for isolated
  probes only (`tests/build_profile_probe.cpp`); with shared inline code it breaks the ODR.
- **No definitions means dev.** A target CMake never gave a profile compiles as a dev
  build and sets `HE_BUILD_PROFILE_DEFAULTED 1`. That keeps every tree from before the
  profile unchanged; the prebuilt runtimes, the editor, `he_tests` and the perf scripts
  that drive release-*optimised* binaries with `HE_HIDDEN_WINDOW` all stay dev builds.
  Apply the profile per target with `he_target_build_profile`, never with
  `add_compile_definitions` like `HE_PROFILING`: `tests/test_build_profile.cpp` pins this
  fallback with a probe that must receive no definitions.
- **A feature's default lives only in the header.** CMake only overrides
  (`FEATURES TEST_HOOKS=1`, e.g. a release build for image tests). A new switch: add it to
  `BuildProfile.h` *and* to `HE_BUILD_FEATURES` in the CMake module, which rejects
  unknown names at configure time.
- Not folded in yet: `HE_PROFILING` (the scope macros, a tree-wide option of its own
  today; whether release forces it off is step 3's call) and `HE_GAME_DEV_HOTKEYS`. Step 3
  replaces the latter and puts the existing dev code behind these switches.

Test: `tests/test_build_profile.cpp` (probes for dev, release, no call, and an override).
