# DLSS, Frame Generation and Reflex start beside the first frames

NVIDIA's Streamline takes 3 to 5 s to start, all of it in NVIDIA's code and until now all of it before the first
picture. Now it is asked in NVIDIA's order once per driver and GPU, its answer is remembered, and every later start
runs on a thread while the game already draws. Branch `claude/dlss-start`, on top of `claude/game-net`.

## How a start goes now (`Backends/Streamline/DlssStart.h`, `StreamlineDlss.cpp`)

| Plan | When | What happens |
|---|---|---|
| Off | GPU not NVIDIA's, `HE_DLSS=0`, no DLLs | nothing of Streamline is loaded |
| Ask | nothing remembered for this driver, GPU and Streamline; a run that takes pictures or measures; Frame Generation was on in this program's last session; a late start failed here before; D3D11 always | as before: Streamline first, everything waits; then the answer is remembered |
| Late | otherwise | the device is made from the remembered lists, `slInit` and the device call run on a thread. Frames asking for DLSS are drawn with TAA. At the start of a frame the renderer takes the result over, makes the swapchain again once and resets the history; the next frame is DLSS |

* The memory is one JSON file per API and GPU in the user folder, `dlssstart/`, beside the pipeline caches. Cut,
  damaged or foreign files are a miss: asked again, written again.
* The late start is outside NVIDIA's rule for Vulkan (device after `slInit`), so each one is on trial (`dlssstart::Trial`):
  noted in that file before the device is made, struck out after 60 frames on what the start left, or when the session
  ends in good order before that. Two that never got there: this driver is asked first from then on.
* Meanwhile the capabilities (menus, scripts) give the remembered answer; `Capabilities::dlssStarting` says so.
* Switches: `HE_DLSS_START=wait|late`, `HE_DLSS_START_DIR=<folder>` (tests), as before `HE_DLSS=0`, `HE_DLSS_FG=0`,
  `HE_DLSS_DEBUG=1`.

## Times (RTX 4070, exported games, hidden, five interleaved pairs, median; `F:/hwdlss/serie.txt`, `auswert.py`)

| ms | before | now |
|---|---|---|
| Sturmwerft, Vulkan: renderer ready / first picture | 3531 / 7554 | 592 / 3928 |
| Sturmwerft, Vulkan: first DLSS frame | 7513 | 6250 |
| small project, Vulkan: first picture / first DLSS frame | 4081 / 4047 | 1107 / 3413 |
| small project, D3D12: first picture / first DLSS frame | 4164 / 4120 | 1262 / 5460 |
| small project on the AMD chip, Vulkan: first picture | 2493 | 1121 |
| small project with `HE_DLSS=0` (control) | 1022 | 974 (paired difference -27, noise) |

On D3D12 DLSS itself comes 1.3 s later in a small project than it used to: its device call takes longer beside a
rendering main thread.

## The "1 of 8 never drew" on D3D12 was a torn log line, and three real faults behind it

* **The report itself was a measuring fault.** Run 0 of the stress series did draw with DLSS, at frame 2. The scripts
  read the redirected stdout, where INFO is buffered and WARN is not: a warning was written into the middle of the
  line (`DLSS 310.9.16 DLA[03:52:23.059] [ WARN]`, the rest on the next line) and the search missed it. Joining at
  frame 1 is right: with a cold shader cache the thread is through before the first `Render()`, and that is the earliest
  frame there is. Nothing in the upscale pass is decided once: game and editor push the anti-aliasing method every
  frame. Judge by `HorizonEngine.log`, not by redirected output. The log now has
  `[startup] Streamline: the first frame drawn with DLSS`, written after the dispatch, and a failed step is named.
* **Short video memory was taken for a failure (D3D12, Vulkan, D3D11).** `slEvaluateFeature` answers `eWarnOutOfVRAM`
  in place of `eOk` when the memory budget is used up; DLSS did draw. The engine threw the image away, showed the
  jittered scene without anti-aliasing and reset the history, every frame while memory was short. A second game
  beside this one is enough: 9 of 30 starts. Fixed in `evaluate`; Streamline's warning, repeated every frame, is logged once.
* **D3D12, the device lost while Streamline still starts:** the start went on on the dead device and crashed in NVIDIA's
  code. `joinStreamline` sees the loss, cancels and joins nothing. A loss exactly inside NVIDIA's device call can still crash.
* **Quitting in the first seconds left a process without a window**, holding its memory. Older than this work and
  independent of DLSS: the anti-cheat's integrity probe was waited for in a static destructor, after Windows had ended
  its thread. `~GameApplication` waits for it now, after the renderer has told the DLSS start to stop. 36 of 36 early quits hung before, 0 of 36 now.

## What the review found (same day; hidden runs, scripts in `F:/hwdlss/p`)

* **The trial ended too early.** The count of starts that never came back was cleared by the start's own thread, before the
  renderer had used anything of it. Killed right after `late start through`: 0 noted, 6 of 6, both APIs. A driver that
  crashes at the join or at the first DLSS image would have crashed on every start. Now 1, 2, then NVIDIA's order.
* **Frame Generation's flag was the whole machine's.** Any other game or the editor, ending without it, cleared it and the
  next session with it started late. Now by program, and noted when it is switched on.
* **Vulkan, FSR's frame generation running when DLSS joins:** the swapchain was made again under FSR's present thread
  (validation: `THREADING ERROR`, `VkQueue`, at the join's frame). It stays now, as on D3D12. The same message at *quitting* is
  older and still there: the engine waits for the device while FSR presents (old engine 3 of 7, `HE_DLSS=0` 2 of 7, late 1 of 7).
* **Under render scale the game's UI sat small in the top-left corner** (Vulkan, D3D12, D3D11 with FSR 1; any upscaler).
  Older than this work, Metal had it too (64b7ad23c). Fixed.
* **D3D12, resized in the last moments before quitting:** the process can end with 0xC0000005 in `sl.common.dll+0x6d8fc`,
  90 ms into `slShutdown`, in a thread of NVIDIA's (likely one that walks the module list while the shutdown unloads some).
  Not fixed, and probably more frequent with the late start: with a resize every 0.12 s to the end NVIDIA's order did it
  4 of 23 times (old engine 3 of 16, new one waiting 1 of 7), the late start 13 of 28; 0 of 6 when the last resize was 3 s
  before, 0 of 32 when quitting 1 to 40 frames after the join. The engine's own shutdown ran to its end in the logs looked
  at. `slFreeResources` (1 of 5) or waiting 0.3 s (3 of 5) before `slShutdown` is no cure.
* Looked for and not found: validation errors with resizes all through the start (Vulkan threading checks, D3D12 debug
  layer), black, jumping or ghosting frames at the switch (join-1 to join+30 at scale 1, join to join+3 at 0.5), DLSS-G's
  status late against waiting (0x0 both), a wrong answer remembered after a lost device, a refused start or changed lists,
  growing handles or private memory over 1500 frames (late against waiting, two pairs per API: +0 to +3 handles, -2 to +3 MB
  in either), a player's stored upscaler overwritten (by reading: only the setters in `PlayerSettings.cpp` write it).

## The wishes, one by one

| Wish | State | Proof |
|---|---|---|
| Streamline untouched without an NVIDIA GPU or with `HE_DLSS=0` | done | module list of the running process, Vulkan, D3D12, D3D11: no `sl.*` (`modul.txt`) |
| Try first whether it can start after the device | done | `F:/hwdlss/probe`: Vulkan picture byte for byte the same as in NVIDIA's order, no validation errors; D3D12 available |
| Remember the lists; first start as before | done | a missing and six damaged or foreign files: asked again and repaired (`d_*.log`); `tests/test_dlss_start.cpp` |
| Until then the engine's own method, one clean switch | done | native size, late against waiting: mean 0.05 to 0.12 of 255, two runs of the same kind 0.00 to 0.07, DLSS off 0.17 to 0.71. Render scale 0.5 (Vulkan editor): 0.25 against 0.07, off 0.56 and more; 0.06 % of the pixels differ by more than 8. Looked at in the review (0.12 against 0.04 to 0.06): soft one-step patches of the drifting cloud light and edges, a late start reaches the same frame at another time |
| The switch behind the loading picture | not here | the loading picture is on another branch. In Sturmwerft the switch is at frame 1 to 3; in a small game 2 to 4 s after the first picture |
| Frame Generation | half | the session after one with it waits as before. Forced late it loads and presents on both APIs; whether it *generates* is only visible for the window in front |
| What starts `nvngx_update.exe` | answered, cannot be avoided | below |
| XeSS, FSR the same way if above 0.1 s | left out | XeSS 45 ms, FSR 3 to 27 ms of the renderer's 590 (`teile.py`) |
| Capabilities asked before DLSS is there | done | logged before and after the join, both APIs: the same answer (`r_menue_*.log`); `test_upscaler_fallback.cpp` |
| Quitting while it starts | done | 16 of 16 in `slInit` and in the device call, D3D12 and Vulkan; the next start is normal |
| Device lost | done but for one gap | D3D12 with the device really removed: 12 runs without a crash (in `slInit`, in the device call, with the thread through and not joined yet); of those the 8 that were given time to end did so cleanly, like the runs without DLSS (`weg2.txt`, `letzte.txt`). Vulkan with a simulated loss: ends like any quit |
| Editor | done | Vulkan and D3D12: joins at frame 140 to 250, pictures as above |
| Early pictures of hidden runs unchanged | done | frame 3, old against new engine: 0.05 to 0.10 (Vulkan) and 0.03 to 0.11 (D3D12); old against old 0.07 and 0.12; DLSS off 0.55 and more |
| D3D11 | left on the old order | its device call beside a rendering main thread crashed once and hung once in two runs |

AMD pictures: D3D12 old against new 0.04 to 0.16, old against old 0.05 to 0.13. Vulkan 0.20 to 0.27 against 0.05 to 0.11.
That is the scatter of this setup and no change of the picture: with `HE_DLSS=0` two runs of the *old* engine are 0.14 to 0.23
apart, old against new 0.06 to 0.19. Where the scatter comes from was not looked for.

`nvngx_update.exe`: the signed `sl.interposer.dll` calls it in every `slInit`, whatever the flags say (`checkForOTA` in
NVIDIA's `pluginManager.cpp`; `eAllowOTA` only adds *optional* updates), on a detached thread. The driver's NGX starts
about ten more when it is asked for the features' requirements. `slInit` (1.3 to 1.5 s) does not wait for them, they
outlive it by 2 s and more (`updater.py`). Without changing NVIDIA's files or the registry there is no way around them;
now they run beside the frames.

## Handoff

- **Topic / step:** loading screen, section D (`F:/hwcppx/stadt_scratch/laden_zusatz.txt`)
- **Branch / commit:** `claude/dlss-start`, on top of `claude/game-net` (pushed: no). `claude/game-next` has merged the first
  two commits only; the later ones touch `StreamlineDlss.cpp`, `DlssStart.h`, `joinStreamline` in both renderers, `~GameApplication`
  and one line of `DrawScene` in D3D11, D3D12 and Vulkan (the UI's size).
- **Files:** `Backends/Streamline/DlssStart.h` (memory, plan, trial, thread), `StreamlineDlss.cpp` (`plan`, `startLate`, `takeOver`,
  `evaluate`), `D3D12Renderer.cpp:2195` and `VulkanRenderer.cpp:11590` (`joinStreamline`), `GameApplication.cpp:479` (`~GameApplication`).
- **Verified:** `beweis.py` on the final `HorizonEngine.dll`, Sturmwerft, by `HorizonEngine.log`: D3D12 20 of 20 starts draw with DLSS (10 with
  an empty shader cache: join at frame 1, drawn at 2; 10 warm: 2 and 3), Vulkan 10 of 10 (5 and 5). In 11 of the 30 video
  memory was short (one warning each, DLSS stays); before the fix all 11 such runs reported a failure, with up to 57 warnings.
  Tests: `test_dlss_start`, `test_upscaler_fallback`, `test_integrity` 23 of 23; the whole `he_tests` once: 7039 passed, 0 failed, 22 skipped (before the last commit, which only touches the game's exe).
- **Verified by the review, on its last build** (`F:/hwdlss/p/p16.py`, `p17.py`): 6 of 6 late starts draw with DLSS, 16 of 16 early quits
  clean, Sturmwerft and the editor on both APIs, AMD chip and `HE_DLSS=0` without Streamline, D3D11. The whole `he_tests` once: 7037 passed, 3 failed,
  22 skipped; the 3 are in `test_input_gamepad` (a controller was connected), 47 of 47 there with SDL's physical pad drivers off.
- **Not verified:** generated frames after a late start (the first session that switches it on is a late one); fullscreen and a
  visible window; a real Vulkan device loss; other NVIDIA GPUs and drivers.
- **Decisions taken:** picture and measuring runs wait, so old and new pictures stay comparable. D3D11 stays as it was.
- **Pending:** the switch behind the loading picture (`claude/game-next`: hold it until `dlssStarting` is false, or accept the switch).
- **Traps:** a game killed twice in its first seconds (task manager, a debugger) counts as two failed late starts: slow start until
  the driver changes, or delete `dlssstart/`. Never judge by redirected stdout. `GameApplication` is in the game's exe, not in `HorizonEngine.dll`: refresh both in a
  game copy. Sturmwerft on D3D12 logs `A4 material PSO creation failed` twice per start, before this work too.
- **Tools:** `F:/hwdlss`: `beweis.py` (does DLSS draw), `rest.py` (quit, early pictures, AMD), `mitlauf.py` (short memory),
  `stapel.py` (stacks of a hanging game), `temp_geraet_weg.diff` (removes the device on purpose; never commit).
