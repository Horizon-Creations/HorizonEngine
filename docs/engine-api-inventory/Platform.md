# Engine::Platform — API inventory (Thema 360)

Everything that talks to the operating system: the application lifecycle, windows, menu bar, tray, notifications, clipboard, child processes, printing and hardware queries. Old rows `app.*`, `window.*`, `clipboard.*`, `hardware.*`, `print.*`, `process.*` are split by topic. No compatibility aliases are kept.

Conventions used below: main-window functions are free functions in `Window`; secondary windows are the handle `Engine::Platform::Window::Window` (obtained from `Window::open` or `Window::main()`). Sizes are `Vec2` in logical points everywhere. Getters are plain nouns or `is`/`has`. Permission-gated rows (files, processes) keep their gating; the permission model itself stays engine-internal.

## App

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.quit | quit() -> void, exec | Engine::Platform::App::quit | quit() -> void | Quit Application | keep (done, step 11) | In the editor stops play mode. Unbound host: warn once. |
| app.requestRedraw | requestRedraw() -> void, exec | Engine::Platform::App::requestRedraw | requestRedraw() -> void | Request Redraw | keep (done, step 11) | Silent no-op when unbound (games redraw every frame). |
| (new 2026-12-24) | | Engine::Platform::App::holdLoadingScreen | holdLoadingScreen(hold: bool) -> void | Hold Loading Screen | new | The splash of an exported game stays up although the game draws. Limit 60 s after the engine is ready. Silent when unbound (editor). docs/game-loading-screen-2026-12-24.md |
| (new 2026-12-24) | | Engine::Platform::App::setLoadingProgress | setLoadingProgress(progress: float) -> void | Set Loading Progress | new | 0..1 of the game's own loading, never back. Silent when unbound. |
| app.setAutostart | setAutostart(enabled: Bool) -> void, exec | Engine::Platform::App::setAutostart | setAutostart(enabled: bool) -> void | Set Start at Login | keep (done, step 11) | Needs the "Run other programs" permission (checked first, silent when denied). |
| app.autostart | autostart() -> enabled: Bool | Engine::Platform::App::isAutostartEnabled | isAutostartEnabled() -> bool | Starts at Login | rename (done, step 11) | Reads the OS registration. No permission check. |
| cpp:HE::api::settings::install | install(host: Host) -> void | (internal) HE::installSettingsHost | not public | n/a | remove | Host plumbing, not scripted. Stays in HE::. The player-settings store is now the Engine::Settings module (Settings.md); only this host plumbing stays internal. |
| cpp:HE::api::settings::uninstall | uninstall() -> void | (internal) HE::uninstallSettingsHost | not public | n/a | remove | Same group as install. Original proposal said "merge"; there is no public survivor, so internal. |
| cpp:HE::api::settings::installed | installed() -> bool | (internal) HE::hasSettingsHost | not public | n/a | remove | Host only. |
| cpp:HE::api::settings::values | values() -> const Values& | (internal) HE::settingsValues | not public | n/a | remove | Host only (camera rig reads it). Type Values becomes PlayerSettings internally. |
| cpp:HE::api::settings::set | set(v: const Values&) -> void | (internal) HE::setSettingsValues | not public | n/a | remove | Host/test only. |
| event:OnInit | onInit() exec, elem=false | Engine::Platform::App::onInit | onInit() -> void | On Init | keep (done, step 11) | Application (Game Instance) initialised. Semantics inferred, verify. |
| event:OnShutdown | onShutdown() exec, elem=false | Engine::Platform::App::onShutdown | onShutdown() -> void | On Shutdown | keep (done, step 11) | Application shutting down. Inferred, verify. |

## Window

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.setTitle | setTitle(title: String) -> void, exec | Engine::Platform::Window::Window::setTitle | Window.setTitle(title: String) -> void (main window: `Window::main().setTitle(t)`) | Set Window Title | merge (done, step 11) | Merge into window.setTitle (main window = id 0, identical behaviour). Ignored in editor; warn once unbound in game. |
| app.setSize | setSize(width: Int, height: Int) -> void, exec | Engine::Platform::Window::Window::setSize | Window.setSize(size: Vec2) -> void (main window via `Window::main()`) | Set Window Size | merge (done, step 11) | Merge into window.setSize. Unified on Vec2 logical points to match size(). width/height <= 0 refused with warning. |
| app.size | size() -> size: Vec2 | Engine::Platform::Window::Window::size | Window.size() -> Vec2 | Get Window Size | merge (done, step 11) | Merged as handle getter (main window via `Window::main()`). Logical points; (0,0) when unbound. |
| app.minimize | minimize() -> void, exec | Engine::Platform::Window::minimize | minimize() -> void | Minimize Window | keep (done, step 11) | Main window only. Moved from App. |
| app.maximize | maximize(maximized: Bool) -> void, exec | Engine::Platform::Window::setMaximized | setMaximized(maximized: bool) -> void | Maximize Window | rename (done, step 11) | false restores. Setter naming, pairs with isMaximized. |
| app.isMaximized | isMaximized() -> Bool | Engine::Platform::Window::isMaximized | isMaximized() -> bool | Is Window Maximized | keep (done, step 11) | Silent false when unbound (polled every frame). |
| app.setFullscreen | setFullscreen(fullscreen: Bool) -> void, exec | Engine::Settings::Display::setWindowMode | setWindowMode(mode: WindowMode) -> void | Set Window Mode | moved to Settings (done, step 4c) | Merged into `setWindowMode(WindowMode {Windowed, Borderless, Fullscreen})` (owner answer, Settings.md "Owner answers"). Player choice, applied at once, persisted by `Settings::save()`; the editor preview only remembers it. `Platform::Window` keeps no fullscreen function (the editor uses the HE-internal one). |
| app.isFullscreen | isFullscreen() -> Bool | Engine::Settings::Display::windowMode | windowMode() -> WindowMode | Get Window Mode | moved to Settings (done, step 4c) | Merged into `windowMode()`; "is fullscreen" is `windowMode() == WindowMode::Fullscreen`. Player's choice, else the application's own state. |
| window.open | open(title: String, width: Int, height: Int) -> window: Int | Engine::Platform::Window::open | open(title: String, size: Vec2) -> Window | Open Window | rename (done, step 11) | Returns handle Window; invalid handle (isValid() == false) when refused (editor, renderer without multi-window; today id 0). size <= 0 clamps to 640x480. |
| window.close | close(window: Int) -> void | Engine::Platform::Window::Window::close | Window.close() -> void | Close Window | rename (done, step 11) | Fires OnWindowClosed, destroys hung widgets. Closing the main window is refused with a warning (use App::quit). |
| window.setTitle | setTitle(window: Int, title: String) -> void | Engine::Platform::Window::Window::setTitle | Window.setTitle(title: String) -> void | Set Title Of Window | rename (done, step 11) | Survivor of window.setTitle / app.setTitle. |
| window.setSize | setSize(window: Int, width: Int, height: Int) -> void | Engine::Platform::Window::Window::setSize | Window.setSize(size: Vec2) -> void | Set Size Of Window | rename (done, step 11) | Survivor of window.setSize / app.setSize. Logical points, both positive. |
| window.show | show(window: Int, widget: Ref) -> void | Engine::Platform::Window::Window::show | Window.show(widget: Widget) -> void | Show Widget In Window | rename (done, step 11) | Real move; main window moves a widget back. Sets the window before showing (avoids one frame in the old window). |
| cpp:ScriptApi::showWidgetInWindow | showWidgetInWindow(world, widgetId: int, windowId: uint32_t) -> void | Engine::Platform::Window::Window::show | merge into Window.show(widget: Widget) | n/a | merge (done, step 11) | Internal helper behind window.show; no separate public function. Order setWidgetWindow then showWidget must be kept inside. |
| event:OnWindowClosed | onWindowClosed(Int) elem=true | Engine::Platform::Window::onWindowClosed | onWindowClosed(element: int, window: Window) -> void | On Window Closed | keep (done, step 11) | Payload typed as Window handle. Fires while the window exists; its widgets are already gone. |
| event:OnWindowFocusChanged | onWindowFocusChanged(Bool) elem=false | Engine::Platform::Window::onWindowFocusChanged | onWindowFocusChanged(focused: bool) -> void | On Window Focus Changed | keep (done, step 11) | Main window gained/lost OS focus. |

Handle `Engine::Platform::Window::Window`: methods `isValid()`, `close()`, `setTitle`, `setSize`, `size`, `show(Widget)`; `Window::main()` returns the main window (id 0, `close()` refused).

## Tray

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.showTray | showTray(tooltip: String) -> void | Engine::Platform::Tray::show | show(tooltip: String) -> void | Show Tray Icon | rename (done, step 11) | Again only updates the tooltip. Packaged app only; editor logs once. |
| app.hideTray | hideTray() -> void | Engine::Platform::Tray::hide | hide() -> void | Hide Tray Icon | rename (done, step 11) | Also removed on exit. |
| app.addTrayItem | addTrayItem(id: String, label: String) -> void | Engine::Platform::Tray::addItem | addItem(id: String, label: String) -> void | Add Tray Item | rename (done, step 11) | Empty id rejected; empty label uses id. |
| app.clearTrayMenu | clearTrayMenu() -> void | Engine::Platform::Tray::clearMenu | clearMenu() -> void | Clear Tray Menu | rename (done, step 11) | Keeps the icon. |
| event:OnTrayItem | onTrayItem(String) elem=true | Engine::Platform::Tray::onTrayItem | onTrayItem(element: int, id: String) -> void | On Tray Item | keep (done, step 11) | Delivers entry id, not label. |

## Menu

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.addMenu | addMenu(id: String, label: String) -> void | Engine::Platform::Menu::add | add(id: String, label: String) -> void | Add Menu | rename (done, step 11) | Drops the redundant "Menu" in the name. Same id twice = one menu. macOS: system bar. |
| app.addMenuItem | addMenuItem(menu: String, id: String, label: String, shortcut: String) -> void | Engine::Platform::Menu::addItem | addItem(menu: String, id: String, label: String, shortcut: String) -> void | Add Menu Item | rename (done, step 11) | Shortcut stays last, empty = none. Chord string like "Ctrl+Shift+S" (Ctrl = Command on macOS). Unparsable chord dropped with warning. |
| app.addMenuSeparator | addMenuSeparator(menu: String) -> void | Engine::Platform::Menu::addSeparator | addSeparator(menu: String) -> void | Add Menu Separator | rename (done, step 11) | |
| app.clearMenuBar | clearMenuBar() -> void | Engine::Platform::Menu::clear | clear() -> void | Clear Menu Bar | rename (done, step 11) | Rebuild menus by clear + add. |
| app.setMenuItemEnabled | setMenuItemEnabled(id: String, enabled: Bool) -> void | Engine::Platform::Menu::setItemEnabled | setItemEnabled(id: String, enabled: bool) -> void | Set Menu Item Enabled | rename (done, step 11) | By entry id. Disabled row blocks its shortcut. |
| app.setMenuItemChecked | setMenuItemChecked(id: String, checked: Bool) -> void | Engine::Platform::Menu::setItemChecked | setItemChecked(id: String, checked: bool) -> void | Set Menu Item Checked | rename (done, step 11) | Choosing a row does not toggle the mark. |
| app.menuItemEnabled | menuItemEnabled(id: String) -> Bool | Engine::Platform::Menu::isItemEnabled | isItemEnabled(id: String) -> bool | Is Menu Item Enabled | rename (done, step 11) | False for unknown id. |
| app.menuItemChecked | menuItemChecked(id: String) -> Bool | Engine::Platform::Menu::isItemChecked | isItemChecked(id: String) -> bool | Is Menu Item Checked | rename (done, step 11) | False for unknown id. |
| event:OnMenuItem | onMenuItem(String) elem=true | Engine::Platform::Menu::onMenuItem | onMenuItem(element: int, id: String) -> void | On Menu Item | keep (done, step 11) | Fires for clicks and shortcuts. |

## Notification

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| app.notify | notify(title: String, text: String) -> Bool | Engine::Platform::Notification::show | show(title: String, text: String) -> bool | Notify | rename (done, step 11) | True = system accepted it, not read. False + warning if unbound or both strings empty. macOS needs the packaged app. |
| app.notifyAvailable | notifyAvailable() -> Bool | Engine::Platform::Notification::isAvailable | isAvailable() -> bool | Notifications Available | rename (done, step 11) | False in editor preview and Linux without notify-send. |

## Clipboard

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| clipboard.getText | getText() -> String | Engine::Platform::Clipboard::text | text() -> String | Get Clipboard Text | rename (done, step 11) | Empty on failure or empty clipboard (indistinguishable; use hasText). |
| clipboard.setText | setText(text: String) -> void | Engine::Platform::Clipboard::setText | setText(text: String) -> void | Set Clipboard Text | keep (done, step 11) | Warns on failure. |
| clipboard.hasText | hasText() -> Bool | Engine::Platform::Clipboard::hasText | hasText() -> bool | Has Clipboard Text | keep (done, step 11) | |

## Process

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| process.run | run(exe: String, args: String[], timeoutSeconds: Float) -> ok, exitCode, out, err | Engine::Platform::Process::run | run(exe: String, args: String[], timeoutSeconds: float) -> ProcessResult | Run Program | keep (done, step 11) | Blocks the frame. timeoutSeconds <= 0 means 30 s default (not infinite). Permission "Run other programs". Struct ProcessResult{ok, exitCode, out, err} (HC keeps four result pins). |
| process.openUrl | openUrl(url: String) -> Bool | Engine::Platform::Process::openUrl | openUrl(url: String) -> bool | Open URL | keep (done, step 11) | SDL_OpenURL, no shell. Permission-gated. |
| process.which | which(exe: String) -> String | Engine::Platform::Process::which | which(exe: String) -> String | Find Program | keep (done, step 11) | Not permission-gated (runs nothing). |
| cpp:HE::api::perm::set | set(g: const Grants&) -> void | (internal) HE::perm::set | not public | n/a | remove | Permission host hook; stays in HE::. |
| cpp:HE::api::perm::get | get() -> const Grants& | (internal) HE::perm::get | not public | n/a | remove | Host hook stays internal; scripts read the grants through the new `Platform::Permissions` rows below (owner answer 81). |
| cpp:HE::api::perm::allowed | allowed(granted: bool, row: const char*) -> bool | (internal) HE::perm::allowed | not public | n/a | remove | Row argument (log text) must switch from old registry id to the new function path. |

## Permissions

Project permissions are readable from scripts (owner answer 81). Read-only; the permission model itself and the gating stay engine-internal (`HE::perm`).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::Platform::Permissions::isFilesGranted | n/a | Engine::Platform::Permissions::isFilesGranted | isFilesGranted() -> bool | Is File Access Granted | new (owner) (done, step 11) | "Files outside the project" granted. Reads `Grants` (HE::perm::get). |
| new:Engine::Platform::Permissions::isProcessesGranted | n/a | Engine::Platform::Permissions::isProcessesGranted | isProcessesGranted() -> bool | Is Process Access Granted | new (owner) (done, step 11) | "Run other programs" granted. |
| new:Engine::Platform::Permissions::isNetworkGranted | n/a | Engine::Platform::Permissions::isNetworkGranted | isNetworkGranted() -> bool | Is Network Access Granted | new (owner) (done, step 11) | Network permission granted. |

## Printing

NEW-SUBMODULE: Platform::Printing (no existing submodule fits printing).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| print.toPdf | toPdf(path: String, text: String, title: String) -> Bool | Engine::Platform::Printing::toPdf | toPdf(path: String, text: String, title: String) -> bool | Write PDF | rename (done, step 11) | NEW-SUBMODULE: Platform::Printing. Permission "Files outside the project" for every path. Courier 10pt A4 text-only, non-Latin-1 becomes '?'. |
| print.file | file(path: String) -> Bool | Engine::Platform::Printing::printFile | printFile(path: String) -> bool | Print File | rename (done, step 11) | NEW-SUBMODULE: Platform::Printing. Needs "Run other programs" (runs `lp`). True = handed over, not printed. Default printer only. |
| print.available | available() -> Bool | Engine::Platform::Printing::isAvailable | isAvailable() -> bool | Printing Available | rename (done, step 11) | NEW-SUBMODULE: Platform::Printing. Ungated; false on Windows. |

## Hardware

All read-only, pure, no permission. Missing values read as empty/0, never a guess. Overloads `gpuName()`/`gpuName(index)` and `displayName()`/`displayName(index)` are intended (active vs. by index).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| hardware.cpuName | cpuName() -> String | Engine::Platform::Hardware::cpuName | cpuName() -> String | Get CPU Name | keep (done, step 11) | |
| hardware.cpuCores | cpuCores() -> Int | Engine::Platform::Hardware::cpuCores | cpuCores() -> int | Get CPU Cores | keep (done, step 11) | Physical cores, 0 unknown. |
| hardware.cpuThreads | cpuThreads() -> Int | Engine::Platform::Hardware::cpuThreads | cpuThreads() -> int | Get CPU Threads | keep (done, step 11) | Logical processors. |
| hardware.cpuArch | cpuArch() -> String | Engine::Platform::Hardware::cpuArchitecture | cpuArchitecture() -> CpuArchitecture | Get CPU Architecture | rename (done, step 11) | Closed set x64/arm64/x86 verified in header docs. Enum CpuArchitecture. |
| hardware.ramTotalMB | ramTotalMB() -> Int | Engine::Platform::Hardware::ramTotalMB | ramTotalMB() -> int | Get RAM Total | keep (done, step 11) | Unit suffix kept. |
| hardware.ramFreeMB | ramFreeMB() -> Int | Engine::Platform::Hardware::ramFreeMB | ramFreeMB() -> int | Get RAM Free | keep (done, step 11) | Live read each call. |
| hardware.gpuName | gpuName() -> String | Engine::Platform::Hardware::gpuName | gpuName() -> String | Get GPU Name | keep (done, step 11) | Active renderer GPU. Overloaded with gpuName(index). |
| hardware.gpuVendor | gpuVendor() -> String | Engine::Platform::Hardware::gpuVendor | gpuVendor() -> GpuVendor | Get GPU Vendor | keep (done, step 11) | Enum GpuVendor; Unknown when empty. Handy for Upscaling availability checks. |
| hardware.gpuDriver | gpuDriver() -> String | Engine::Platform::Hardware::gpuDriver | gpuDriver() -> String | Get GPU Driver | keep (done, step 11) | |
| hardware.gpuVramMB | gpuVramMB() -> Int | Engine::Platform::Hardware::gpuVramMB | gpuVramMB() -> int | Get GPU Memory | keep (done, step 11) | 0 unknown. |
| hardware.graphicsApi | graphicsApi() -> String | Engine::Platform::Hardware::graphicsApi | graphicsApi() -> GraphicsApi | Get Graphics API | keep (done, step 11) | Enum GraphicsApi (six values verified in header docs). Stays here (not Rendering::Display) since it is a machine/backend fact. |
| hardware.osName | osName() -> String | Engine::Platform::Hardware::osName | osName() -> String | Get OS Name | keep (done, step 11) | Free text ("Windows 11"). No OperatingSystem enum (names carry versions). Platform::Environment is only OS env vars. |
| hardware.osVersion | osVersion() -> String | Engine::Platform::Hardware::osVersion | osVersion() -> String | Get OS Version | keep (done, step 11) | Superset of osName with build number. |
| hardware.displayWidth | displayWidth() -> Int | Engine::Platform::Hardware::displaySize | merge into displaySize() -> Vec2 | Get Display Size | merge (done, step 11) | Merged with displayHeight into `displaySize() -> Vec2` (pixels, current display; consistent with Window::size). `HardwareProperty::DisplayWidth` / `DisplayHeight` stay in the info enum (HardwareInfo.h). |
| hardware.displayHeight | displayHeight() -> Int | Engine::Platform::Hardware::displaySize | merge into displaySize() -> Vec2 | Get Display Size | merge (done, step 11) | Merged into `displaySize()`, see displayWidth. |
| hardware.displayRefreshHz | displayRefreshHz() -> Float | Engine::Platform::Hardware::displayRefreshRate | displayRefreshRate() -> float | Get Display Refresh Rate | rename (done, step 11) | Hertz, fractional, 0 unknown. |
| hardware.displayScale | displayScale() -> Float | Engine::Platform::Hardware::displayScale | displayScale() -> float | Get Display Scale | keep (done, step 11) | 1.0 = 100 %. 0 when display invalid. |
| hardware.displayName | displayName() -> String | Engine::Platform::Hardware::displayName | displayName() -> String | Get Display Name | keep (done, step 11) | Current display. Overloaded with displayName? No: by-index text is displayDescription. |
| hardware.hasBattery | hasBattery() -> Bool | Engine::Platform::Hardware::hasBattery | hasBattery() -> bool | Has Battery | keep (done, step 11) | |
| hardware.onBattery | onBattery() -> Bool | Engine::Platform::Hardware::isOnBattery | isOnBattery() -> bool | Is On Battery | rename (done, step 11) | Live read. |
| hardware.summary | summary() -> String | Engine::Platform::Hardware::summary | summary() -> String | Get Hardware Summary | keep (done, step 11) | Multi-line text for an about box. |
| hardware.displayNames | displayNames() -> String[] | Engine::Platform::Hardware::displayNames | displayNames() -> String[] | Display Names | keep (done, step 11) | displayCount() equals its length. |
| hardware.displayAt | displayAt(index: Int) -> String | Engine::Platform::Hardware::displayDescription | displayDescription(index: int) -> String | Get Display Description | rename (done, step 11) | Returns a description line, not just the name, so it must not share the name displayName. Empty past the end. Candidate DisplayInfo struct later. |
| hardware.setPreferredGpu | setPreferredGpu(id: String) -> Bool | Engine::Platform::Hardware::setPreferredGpu | setPreferredGpu(id: String) -> bool | Set Preferred GPU | keep (done, step 11) | Takes effect next start; empty id = default; false if id not in gpuIds() or save failed. |
| hardware.gpuNames | gpuNames() -> String[] | Engine::Platform::Hardware::gpuNames | gpuNames() -> String[] | GPU Names | keep (done, step 11) | Parallel to gpuIds(). |
| hardware.gpuIds | gpuIds() -> String[] | Engine::Platform::Hardware::gpuIds | gpuIds() -> String[] | GPU Ids | keep (done, step 11) | Stable ids like "10de:2786:0"; runtime strings, no enum. |
| hardware.gpuAt | gpuAt(index: Int) -> String | Engine::Platform::Hardware::gpuDescription | gpuDescription(index: int) -> String | Get GPU Description | rename (done, step 11) | Description line (name, VRAM, driver), mirror of displayDescription. Empty past the end. |
| hardware.gpuCount | gpuCount() -> Int | Engine::Platform::Hardware::gpuCount | gpuCount() -> int | Get GPU Count | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.activeGpuId | activeGpuId() -> String | Engine::Platform::Hardware::activeGpuId | activeGpuId() -> String | Get Active GPU Id | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.displayCount | displayCount() -> Int | Engine::Platform::Hardware::displayCount | displayCount() -> int | Get Display Count | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.currentDisplayIndex | currentDisplayIndex() -> Int | Engine::Platform::Hardware::currentDisplayIndex | currentDisplayIndex() -> int | Get Current Display Index | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.preferredGpu | preferredGpu() -> String | Engine::Platform::Hardware::preferredGpu | preferredGpu() -> String | Get Preferred GPU | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.gpuChoiceNote | gpuChoiceNote() -> String | Engine::Platform::Hardware::gpuChoiceNote | gpuChoiceNote() -> String | Get GPU Choice Note | keep (done, step 11) | Registered through a helper lambda (listed in prose below before step 11). |
| hardware.fields | fields() -> String[] | Engine::Platform::Hardware::HardwareProperty | merge into enum HardwareProperty | Hardware Fields | merge (done, step 11) | The enum replaces the string list. |
| hardware.value | value(field: String) -> String | Engine::Platform::Hardware::info | merge into info(property: HardwareProperty) -> String | Get Hardware Value | merge (done, step 11) | By-name twin of info; unknown names become impossible. |
| hardware.info | info(property: int) -> String | Engine::Platform::Hardware::info | info(property: HardwareProperty) -> String | Get Hardware Info | keep (done, step 11) | Survivor of fields/value/info. Enum already exists (HardwareInfo.h:181). Empty when unknown, bools "true"/"false". |
| hardware.recommendedPreset | recommendedPreset() -> String | Engine::Settings::Graphics::recommendedLevel | recommendedLevel() -> QualityLevel | Get Recommended Quality Preset | moved to Settings (done, step 4c) | MOVED to Settings::Graphics (it feeds quality; never returns Custom). See "Moved to other modules". |
| hardware.recommendedPresetReason | recommendedPresetReason() -> String | Engine::Settings::Graphics::recommendedLevelReason | recommendedLevelReason() -> String | Get Recommended Preset Reason | moved to Settings (done, step 4c) | MOVED with recommendedLevel. |

Additional registry rows that are not in the proposal list (registered through helper lambdas) and must still move unchanged: `hardware.gpuCount` -> `gpuCount() -> int`, `activeGpuId` -> `activeGpuId() -> String`, `displayCount` -> `displayCount() -> int`, `currentDisplayIndex` -> `currentDisplayIndex() -> int` (-1 unknown), `preferredGpu` -> `preferredGpu() -> String`, `gpuChoiceNote` -> `gpuChoiceNote() -> String`, all under `Engine::Platform::Hardware`.

## Moved to other modules

| Old id | New path | Reason |
|---|---|---|
| hardware.recommendedPreset | Engine::Settings::Graphics::recommendedLevel() -> QualityLevel | Result is a quality level and feeds the Graphics settings. |
| hardware.recommendedPresetReason | Engine::Settings::Graphics::recommendedLevelReason() -> String | Explains the recommendation above. |
| app.setFullscreen | Engine::Settings::Display::setWindowMode(mode: WindowMode) | The player's window mode (Windowed, Borderless, Fullscreen). |
| app.isFullscreen | Engine::Settings::Display::windowMode() -> WindowMode | Same. |

Not in the proposals but related: the player's VSync (`app.setVSync` / `app.vsync`) belongs to `Engine::Settings::Display` (see Settings.md), not inventoried here.

## New enums

- CpuArchitecture: X64, Arm64, X86
- GpuVendor: Nvidia, Amd, Intel, Apple, Unknown
- GraphicsApi: D3D11, D3D12, OpenGL, Vulkan, Metal, Software
- HardwareProperty (exists as engine:HardwareProperty): CpuName, CpuCores, CpuThreads, CpuArchitecture, RamTotalMB, RamFreeMB, GpuName, GpuVendor, GpuDriver, GpuVramMB, GraphicsApi, OsName, OsVersion, DisplayWidth, DisplayHeight, DisplayRefreshHz, DisplayScale, DisplayName, HasBattery, OnBattery
- QualityLevel (owned by Settings::Graphics, used by the moved rows): Low, Medium, High, Ultra, Custom
- New handle/struct types: Engine::Platform::Window::Window (handle), Engine::Platform::Process::ProcessResult {ok, exitCode, out, err}

## Handles (member functions)

- Window (`Engine::Platform::Window::Window`): `window.close()` <= `Window::close(window)`; `window.setTitle(title)` <= `Window::setTitle(window, title)`; `window.setSize(size)` <= `Window::setSize(window, width, height)`; `window.show(widget)` <= `Window::show(window, widget)`; plus `window.size()`, `window.isValid()`. Main window: `Window::main().setTitle(t)`, `.setSize(v)`, `.size()` (replaces app.setTitle/setSize/size). The free functions `minimize`, `setMaximized`, `isMaximized` stay main-window free functions (fullscreen is `Settings::Display::setWindowMode`); `Window::open(...)` returns the handle.

## Open questions for the owner

1. `onInit`/`onShutdown` and the Platform events live in their Platform submodules (owner answer "Where events live"). onInit/onShutdown semantics are inferred, not verified. **Recommendation:** keep them in Platform::App and verify the semantics against the application loop before implementing. (deferred, recommendation accepted)
2. `gpuVendor` Unknown mapping and `osName` as free text (no enum) are assumptions. **Recommendation:** keep as written and verify against `HardwareInfo` when implementing. (deferred, recommendation accepted)
