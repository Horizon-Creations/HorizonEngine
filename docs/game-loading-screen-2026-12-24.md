# Loading picture for games, and what a start spends its time on (2026-12-24)

A started game showed a black window for 7 to 11 seconds (Vulkan, RTX 4070, warm pipeline cache). The splash that
existed was a small panel, off by default, and it was closed *before* the first frame, the worst part of the wait. Now
the project's picture fills the place of the game's window about 0.2 s after the process starts and stays until the game
is really there, and most of the wait is gone.

## How a project turns it on

Project Settings, General, Splash: "Show a splash while starting", "Splash style: Fills the game's window", a PNG
(at least as large as the screen; its edges are cut off on another screen shape), and an optional subtitle over the
bar. In `Config/ProjectSettings.json`: `game.splashEnabled`, `game.splashStyle` (`"panel"` or `"fullscreen"`),
`game.splashImage`, `game.splashSubtitle`. The export copies the picture to `data/Splash.png`; the style also
travels inside a game whose settings are compiled in. A project without the key keeps the panel.

A game that still builds its level holds the picture:

```lua
function M.onBeginPlay(self) Engine.Platform.App.holdLoadingScreen(true) end
-- while loading: Engine.Platform.App.setLoadingProgress(done / all)
-- at the end:    Engine.Platform.App.holdLoadingScreen(false)
```

## What happens at a start

1. The primary window is created hidden, black wherever nothing has been drawn (Decisions); a worker decodes the PNG
   meanwhile (90 ms for 4K, file and decoder only).
2. The splash opens over that window's place: the whole display if it goes fullscreen, else its exact client area.
3. The game's window is shown *behind* it without the focus, at its final size, owning it, so nothing appears or
   changes size later. Then the controllers are looked for (0.2 s) and the renderer starts; DLSS starts beside it.
4. The scene is read, then the workers read its assets while the physics world and the scripts come up. Behind a splash
   OnInit waits for them ("Loading the level", 10 s at most), and the first frame once more, 0.25 s at most, for what the
   scripts' first update put on.
5. Steps, pipelines, shaders and uploads move the bar (`HE::startupPulse`; repaint at most every 40 ms, 1.3 ms at 4K).
6. It goes after two frames in a row under 250 ms with no asset loading and no DLSS still starting (only if the game
   draws with DLSS: `StillComing`), or after ten seconds *and* ten frames. A script's hold comes on top, at most 60 s
   from there. The bar runs to its end first (0.15 s). It goes at once on an error box, on quit, and when closed.
7. The game's window takes the focus first, then the picture goes, then everything typed and clicked is thrown away.

## The table of start times

Every start logs one, game and editor, all backends: search the log for `[startup]`. Steps in order, ms since the process
started and ms taken; under each step its parts (`HE::StartupPart`: own time only, and how often). At the first
presented frame, and the rest when the start is over. Steps are named by `Application::Run` and `splashStatus()`; a new
part is one line where the work is done.

```
[startup] times until the first frame was presented: ms since the process started, ms taken
[startup]     442     509  Initialising renderer
[startup]                       141 Vulkan's device (1)
[startup]    1919     644  Frame 1
[startup]                       183 textures to the card (132)
```

## What the time went into, and what was done

Sturmwerft (exported, Vulkan, RTX 4070, window 2400x1350, hidden, warm caches). The guess was pipelines and shaders. It was
neither: 126 pipelines take 12 ms from the cache. Of the 6.5 s that frames 1 and 2 took in the start this was read from,
4.2 s went into **reading the package on the main thread**.

| What | before | now | how |
|---|---|---|---|
| Textures read a second time (175) | 2.7 s | 0 | An exported game frees a texture's bytes after its upload, and every mesh, material and graph slot uploaded a copy of its own: each use after the first read, decompressed and uploaded it again. Vulkan, D3D11 and D3D12 share one now (`SharedTexture`, `D3DSharedTextures.h`) |
| Assets read by the draw itself (195) | 1.5 s | 0 | The workers were reading the same ones. The start waits for them behind the picture (0.6 s for 400 to 650 assets, most of it beside the scripts and the physics). A material's graph textures, and the materials of a mesh that a script or the physics had loaded alone, were never requested at all; fixed in `ContentManager`, so later levels gain too |
| Physics world, 144 bodies | 0.75 s | 0.1 s | the mesh colliders are cut on all threads |
| Trees for ray tracing, 190 meshes | 0.39 s | 0.10 s | built on all threads (Vulkan) |
| Shaders, GLSL to SPIR-V | 0.28 s | 0.01 s | remembered in the user's folder, all backends (`SpirvCache.h`); new ones on all threads (Vulkan's warm-up) |

| Seven pairs, alternating (median, ms) | before | now |
|---|---|---|
| picture there, from process start | 165 | 186 |
| renderer | 594 | 472 |
| OnInit | 717 | 880 (with the level's assets) |
| frame 1 | 3007 | 765 |
| frame 2 | 1778 | about 40 |
| first frame presented, from `Run` (before: six logs) | 4860 | 2398 |
| **picture gone, from process start** | **6540** (6215 to 8743) | **3913** (3763 to 4728), 1.4 s of it only waiting for DLSS |
| textures on the card | 4026 MB | 1474 MB |

"Before" is the merged branch, where DLSS starts on its own thread already; with DLSS in front of everything the picture
went after 9.4 s. **These times are of a splash painted into memory** (`HE_SPLASH_LOG_ONLY`), because no window may open on
the PC they were measured on. Creating and showing its window comes on top.

The review measured five more pairs, with its fixes in: picture gone after 6517 ms (6155 to 8394) before and 3970 ms (3936 to
4426) now, frame 1 2865 and 640, frame 2 1710 and 36, OnInit 732 and 882, renderer 601 and 507, picture there 179 and 179.
Others were at work: a build beside one start of each engine, the card about 65 % busy before three of the ten starts. The
slowest new start is still 1.7 s faster than the fastest old one.

| Picture gone, from process start (s, two pairs each) | before | now |
|---|---|---|
| Vulkan, first start ever: pipeline, shader and DLSS caches empty | 9.9, 10.0 | 6.0, 5.9 (3.7 of it the renderer, which asks NVIDIA first) |
| D3D12, shader cache warm | 7.1, 7.8 | 4.2, 4.4 |
| D3D11, shader cache warm | 10.5, 10.2 | 7.4, 6.9 (4.4 of it the renderer: DLSS does not start beside the frames there) |

The review's pairs, on a PC that others were using as well: D3D12 10.2 and 8.5, 7.0 and 4.1, 12.2 and 5.9, 12.1 and 6.1;
D3D11 30.0 and 9.5, 13.2 and 7.5. In the first D3D12 pair it was the new build's first start in a new folder, so the driver's
own cache was probably empty (assumed, not looked into); the old engine was slow in it too.

OpenGL ran as well (picture gone at about 7 s, once, before the changes that are left for it below).

What is left, with what it would save:

- **1.4 s: the picture waits for DLSS**, because the switch to it was asked for "still behind the loading picture".
  NVIDIA's start takes 3.2 to 3.6 s on its thread. Without the wait (`GameApplication::StillComing`) the picture would go
  at about 2.5 s, and a second into the menu the swapchain is made again (15 to 190 ms) and the look changes from TAA to
  DLSS. Starting `slInit` in the first line of the start instead of with the device could save about 0.4 s of it.
- 0.35 s: the first uploads in frame 1 (1.5 GB). A transfer queue on a thread of its own; not small.
- 0.2 s: controllers. SDL wants them on the main thread; they could wait until the picture goes, but a script that asks
  in `onBeginPlay` would hear "none".
- 0.4 s: window system, window, Vulkan's instance and device: the system's and the driver's.
- After the start: GI reflection tiles read their textures from the package again, one a frame for about 130 frames, 5 to
  14 ms each (`GiSurfaceTable::loadTile`). Making the tile at the upload would end that.
- First start ever (empty caches): NVIDIA is asked in its own order then, 3.4 s in the renderer. The G-buffer SPIR-V
  could travel in the package (`MaterialShaderBake`): saves compiling about 40 shaders once, 0.3 s on one thread.
- OpenGL and Metal still upload one texture per use (OpenGL: 1.75 s of frame 1 in this game).

## Decisions

- **Black from the first moment** (`HE::blackUntilDrawn`, Windows): SDL fills black on the first erase of the process
  only; its hint for "always" is read when a window is created, cannot be taken back, and fills the whole window. So the
  engine puts its own window procedure in front that fills what comes up, and takes it out when the start is over. The
  splash keeps it for its life and paints itself again when it was wiped (`SplashScreen::exposed`). Going into fullscreen
  and out of it while the start runs is a change of size like any other: read, not seen. macOS: SDL's view is black by
  itself. X11 paints no background (what was there before stays for a moment, not white); Wayland shows no window before
  its first picture. Those three are read in SDL's sources only.
- **A project names no assets that come first.** The scene already lists what it needs, and all of it is read before the
  first frame in 0.6 s. A list by hand would save nothing and go stale.
- **Waiting for the assets happens behind a splash only.** Without one the level fills in over the first frames as before.
- **The panel gets the same repair** (editor and old projects): it stays over the first frame. The editor's window
  is shown and has the focus as before, the panel goes after that one frame, not after calm ones, because the
  editor may ask something in its first frames.
- **Not always on top.** The picture is owned by the game's window: above it, never above another program.
- **Borderless in this engine is a frameless window of the set size,** not the whole display. The picture takes the
  window's real rectangle in every mode, so it agrees with whatever the window does.
- **The player's saved window mode and resolution are used when the window is created** (`applyShippedConfig`), not
  switched to at the end of OnInit. This also holds for games without a splash.
- **Windows ghosting is switched off for the process** (`DisableProcessWindowsGhosting`) when the fullscreen form
  opens: single driver calls take longer than the 5 s Windows waits. A game that hangs later shows no "(Not
  Responding)" either. The editor's panel leaves it on.
- **What somebody loaded himself while the workers were reading it stays** (`pollAsyncResults`). The level is requested before
  the physics world and the scripts come up, so both happen; the late copy used to replace the asset and what a script had
  set on it.
- **The bar does not count waiting as work.** `startupPulse()` without a fraction means "one more piece done", so
  `awaitStreaming` never passes 0: on a slow disk the bar stood at the end of the step after 0.6 s.
- The first call of `setLoadingProgress` gives the bar to the game; engine steps no longer move it.
- **A script's message box or file dialog takes "always on top" off the panel** (`HE::splashBelowDialogs`), which
  would lie exactly over the box. The fullscreen form never had it.
- **Everything of the splash that touches its window keeps the engine's GL context** (`KeepGL` in `SplashScreen.cpp`).
  On Linux SDL draws a window surface through GL, without saying so, and leaves its own context current: the engine
  would build everything it has in the splash's context. OpenGL is the default backend there, editor included.
- **A size is asked for once.** A tiling window manager gives another one; asking again at every pipeline would cost
  0.1 s each on X11.
- **Vulkan: an opaque material drawn into the G-buffer gets no forward pipeline in the warm-up.** A player who switches the
  render path in the menu waits for them at the next draw instead.

## Handoff

- **Topic / step:** loading screen for games, second step: the start itself
- **Branch / commit:** claude/game-next from claude/game-loading-screen, with origin/release/0.9.0 (6a4df1331) and
  claude/dlss-start (1a8cadd5f; later commits of it are not in) merged; pushed: no
- **Files touched:** `src/HE_Core/src/Diagnostics/StartupTimes.cpp` (table), `src/HE_Core/src/Window/Window.cpp`
  (`blackUntilDrawn`), `src/HE_Core/src/Application/Application.cpp` (`Run`, `stepSplash`), `SplashScreen.cpp` (text, bar),
  `src/HE_Core/src/ContentManager/ContentManager.cpp` (`expandFrontier`, `loadUuidAsync`),
  `src/HE_Game/src/GameApplication.cpp` (`awaitStreaming`, `StillComing`), `src/HE_Scene/src/PhysicsWorld.cpp`
  (`initialize`), `src/HE_Tools/ShaderCompiler/SpirvCache.h`, `src/HE_Rendering/src/material/MaterialShaderLibrary.cpp`
  (`rememberSpirv`, `compileAhead`), `src/HE_Rendering/src/GiSurfaceTable.cpp` (`addNewMeshGiBvhs`), `VulkanRenderer.cpp`
  (`uploadTextureImage`, `freeTexture`, `drainMaterialWarmup`, `updateGiAccel`), `D3D_Shared/D3DSharedTextures.h`
- **Verified:** new `test_startup_times.cpp`, `test_spirv_cache.cpp` (damaged files, many threads equal one),
  `test_window_black.cpp` (a message-only window, never on a screen); extended `test_loading_screen_run.cpp` (bar full
  before the picture goes, waits for what is coming), `test_splash_screen.cpp`, `test_hpak.cpp` (graph textures, a mesh
  loaded alone), `test_gi_surface_table.cpp` (trees byte for byte), `test_physics.cpp` (41 colliders),
  `test_d3d_shader_cache.cpp`. Whole `he_tests` (Windows Release): 7082 cases, 0 failed; after it only the repaint of a
  wiped splash was added, and the splash, loading and window files ran again. The game's menu, looked at in captures on
  Vulkan (old and new engine), D3D11 and D3D12: all materials there. Vulkan validation: the same one warning before and
  after, no error. D3D12's debug layer: only the two failed pipelines the old engine has too (interface materials that
  blur what is behind them, tried as mesh materials in the warm-up; harmless). The editor starts, and an export compiled
  with its SDK builds.
- **Verified by the review:** whole `he_tests` with its fixes in: 7085 cases, 0 failed. The game dropped every mesh, material and texture while it ran and drew on (Vulkan with
  validation, D3D12 and D3D11 with their debug layers): no new message, all materials there again, everything released at
  the end. The black procedure of a hidden game's window, asked from outside: on from its creation, gone with the picture.
  Quitting after one, two and three frames (2.4 s in, not earlier) ends the process. Linux: engine, all its renderers and
  the game compile and link (GCC, WSL; the packaging step after it needs a checkout with LF scripts), and the splash,
  loading and start-time tests pass there, the one with a GL context on SDL's off-screen driver. On this Windows PC that
  one skips itself (no EGL).
- **Not verified: nobody has looked at the window.** That it is black and never white, the picture's own window, focus and
  mouse afterwards, Alt+Tab, taskbar, exclusive resolution, dragging while loading: all on SDL's dummy driver or read in
  its sources. One visible start of an exported game settles it. macOS: not built in this step; only one line was added
  to `MetalRenderer.mm`.
- **Known limits:** On Wayland windows have no positions: the picture is centred by the system, not laid over a windowed
  game exactly. A windowed game dragged by its title bar while it loads gets its picture back when it is let go. Alt+Tab
  during loading in an exclusive resolution leaves the desktop in that resolution until the game had the focus once.
  PNG only. The bar's shares are those of this game; another one's bar moves unevenly, but never back. A level that never
  stops streaming keeps the picture up to 10 s in OnInit and the splash's own 10 s after that.
- **Traps:** `HE_CAPTURE_FRAME` and `HE_PROFILE_CAPTURE` put DLSS in front of everything: never measure a start with them.
  `HE_VK_PIPELINE_CACHE_DIR`, `HE_DLSS_START_DIR`, `HE_SPIRV_CACHE_DIR` and `HE_D3D_SHADER_CACHE_DIR` keep a measurement out
  of the user's folder; `HE_SPIRV_CACHE=0` turns that cache off. When `runGlslang`'s options change, raise
  `spirvcache::kMagic`. Export into a fresh folder if a game from the old one is still listed: a Vulkan game that quits
  within seconds of its start sometimes stays as a dead process that locks its exe (mended on claude/dlss-start by b108bce61
  and 6d6b67912, not merged here yet). Run he_tests with TMP and APPDATA on
  F:. `SDL_Quit` forgets the hints: a second `Run` in one test without setting the video driver again opens real windows.
  The engine DLLs beside `he_tests.exe` are only refreshed when the exe links: after a change inside a DLL copy them there.
- **Pending:** the website's API page (`gen_reference.py` needs the website checkout; the bundled `he-docs.json` has
  the two functions by hand).
- **Next steps:** 1. Merge the later commits of claude/dlss-start (up to 19256409d: no conflict, tried in memory only).
  2. Start an exported game visibly once. 3. Export Sturmwerft with this branch's editor. 4. CI for macOS and Linux.
  5. From the list of what is left: share the textures on OpenGL and Metal, reflection tiles at the upload.
