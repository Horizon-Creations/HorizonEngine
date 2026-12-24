# Loading picture for games (2026-12-24)

A started game showed a black window for 7 to 11 seconds (Vulkan, RTX 4070, warm pipeline cache): renderer 3.6 to
4 s, OnInit 0.7 s, first frame 2.7 to 3.1 s, second frame 1.4 to 3.2 s. The splash that existed was a small panel,
off by default, and it was closed *before* the first frame, the worst part of the wait. Now the project's picture
fills the place of the game's window about 0.2 s after the process starts and stays until the game is really there.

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

1. The primary window is created hidden; a worker decodes the PNG meanwhile (90 ms for 4K, file and decoder only).
2. The splash opens over that window's place: the whole display if it goes fullscreen, else its exact client area.
3. The game's window is shown *behind* it without the focus, at its final size, owning it, so nothing appears or
   changes size later. Then the controllers are looked for (0.2 s, used to come first) and the renderer starts.
4. Steps, pipelines and shaders move the bar (`HE::startupPulse`; repaint at most every 40 ms, 1.3 ms at 4K).
5. It goes after two frames in a row under 250 ms with no asset loading, or after ten seconds *and* ten frames.
   A script's hold comes on top, at most 60 s from there. It goes at once on an error box, on quit, and when closed.
6. The game's window takes the focus first, then the picture goes, then everything typed and clicked is thrown away.

| Measured on the exported test game, Vulkan, hidden, 2560x1440 | before | now |
|---|---|---|
| picture presented, from process start | none | 184 to 236 ms (first start after copying the files: 0.4 to 1.0 s) |
| first frame presented, from `Run` | 5.6 to 6.0 s | 4.9 to 5.7 s (same work, noise of a busy PC) |
| picture closed, from process start | before the first frame | 5.0 to 5.9 s, 30 to 130 ms after the first frame |
| same with an empty pipeline cache | | first frame 10.3 s after `Run`, second +0.4 s, closed right after |
| D3D11 | | second frame alone 5.9 s; closed after it (15.8 s) |

**These times are of a splash painted into memory** (`HE_SPLASH_LOG_ONLY`), because no window may open on the PC they
were measured on. Creating and showing its window comes on top. The same log lines appear in every visible start of a
development export: `[startup] splash presented`, `app first frame presented`, `splash closed`.

## Decisions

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
- The first call of `setLoadingProgress` gives the bar to the game; engine steps no longer move it.
- **A script's message box or file dialog takes "always on top" off the panel** (`HE::splashBelowDialogs`), which
  would lie exactly over the box. The fullscreen form never had it.
- **Everything of the splash that touches its window keeps the engine's GL context** (`KeepGL` in `SplashScreen.cpp`).
  On Linux SDL draws a window surface through GL, without saying so, and leaves its own context current: the engine
  would build everything it has in the splash's context. OpenGL is the default backend there, editor included.
- **A size is asked for once.** A tiling window manager gives another one; asking again at every pipeline would cost
  0.1 s each on X11.

## Handoff

- **Topic / step:** loading screen for games, one step
- **Branch / commit:** claude/game-loading-screen from 932d2dbd1 (pushed: no)
- **Files touched:** `src/HE_Core/src/Application/SplashScreen.cpp` (layout, `SplashLife`, picture, pulse),
  `src/HE_Core/src/Application/Application.cpp` (`Run`, `stepSplash`, `closeSplash`, `splashTakesEvent`),
  `src/HE_Core/src/Window/Window.cpp` (`ShowBehind`, `InitGamepads`), `src/HE_Game/src/GameApplication.cpp`
  (start mode, `m_inputCovered`, host hooks), `src/HE_Editor/AppMetadataRows.cpp` (setting),
  `src/HE_Scene/src/EngineApi.cpp` (two rows)
- **Verified:** `test_splash_screen.cpp` (layout, life, painted pixels at 16:9, 21:9, 4:3, density 1 and 1.5) and
  `test_loading_screen_run.cpp` (a real `Application::Run` on SDL's dummy driver: up in frame 1 and 2, held, closed,
  follows the window, swallows keys). Exported game, hidden with `HE_SPLASH_LOG_ONLY=1`: Vulkan, OpenGL, D3D11, D3D12;
  held 2 s, held and forgotten (closed after 60 s), quit while held, saved mode "Windowed" over a fullscreen config.
  The four touched files compile with the release profile and carry no test-hook names.
  Pictures: `HE_UI_DUMP_DIR=<dir>` on the first test, `HE_SPLASH_DUMP=<file.bmp>` on a game. Whole `he_tests` (Windows
  Release, after the review): 7041 cases, 0 failed. `editor_help_audit.py --check`: clean.
- **Linux (WSL, GCC 15):** HorizonCore builds, both test files pass, and the engine's GL context is checked on a real GL
  4.5 context (SDL's off-screen driver; the same test fails without `KeepGL`). No visible window, X11 or Wayland, has run.
- **Not verified: the splash's window on SDL's Windows driver has never been looked at,** only on the dummy driver (`createWindow`,
  `ShowBehind`, the focus handover in `closeSplash`). It needs a person at the screen: that no black shows when the picture opens and when it
  goes; focus and captured mouse afterwards; Alt+Tab away and back; that the taskbar stays away; exclusive
  resolution; a window dragged while loading; whether the taskbar shows two buttons for that moment. The code for
  it follows SDL 3.2.14's Windows sources. Also from the sources only: a mouse button held while the picture goes
  (SDL would swallow the release, see `closeSplash`). macOS: not built. There a fullscreen window lives in its own space,
  and a covered Metal layer hands out no drawable for up to a second; the picture's window says it is not opaque so that
  the game's does not count as covered (`kOverTheGame`), which nobody has tried. Metal has no pulses.
- **Known limits:** On Wayland windows have no positions: the picture is centred by the system, not laid over a windowed
  game exactly. A windowed game dragged by its title bar while it loads gets its picture back when it is let go. Alt+Tab during loading in an exclusive resolution leaves the desktop in that resolution until the
  game had the focus once. PNG only. With an NVIDIA GPU the bar rests twice for 1.5 s, inside Streamline and
  `vkCreateDevice`.
- **Traps:** export into a fresh folder if a game from the old one is still listed: a Vulkan game that quits within
  seconds of its start sometimes stays as a dead process that locks its exe. The unchanged engine does it too.
  `deploy/Game` gets its engine library only when `HorizonGame` relinks. Run he_tests with TMP on F:. `SDL_Quit` forgets
  the hints: a second `Run` in one test without setting the video driver again opens real windows on the desktop.
- **Pending:** the website's API page (`gen_reference.py` needs the website checkout; the bundled `he-docs.json` has
  the two functions by hand).
- **Next steps:** 1. Start an exported game visibly once and go through the list above. 2. Set the picture in
  Sturmwerft and export it with this branch's editor. 3. CI for macOS and Linux.
